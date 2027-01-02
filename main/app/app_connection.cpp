/*
 * @Description: 提供持续局域网发现、首次授权、可信重连和跨线程安全的连接状态。
 */
#include "app/app_connection.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <vector>

#include "app/agent_chat.h"
#include "app/camera_snapshot.h"
#include "app/connection_tls.h"
#include "app/device_control.h"
#include "app/device_identity.h"
#include "app/firmware_update_manager.h"
#include "app/screen_cast_manager.h"
#include "app/storage/connection_storage.h"
#include "app/storage/display_storage.h"
#include "app/voice_bridge.h"
#include "base/logger.h"
#include "base/task.h"
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/providers/wifi_provider.h"
#include "hal/providers/device_info_provider.h"
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4) || \
    defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4_AIR) || \
    defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
#include "hal/usb/usb_ncm_device.h"
#endif
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "mbedtls/md.h"

namespace lilygo_box::app {
namespace {

constexpr int kDiscoveryPort = 18463;
constexpr int kWebSocketPort = 18464;
constexpr int64_t kConfirmMs = 60000;
constexpr int64_t kHeartbeatMs = 10000;
constexpr size_t kMaxMessageBytes = 1024;
char g_model_version[65] = {};

#if CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4
constexpr char kModel[] = "T-Glasses-P4";
#elif CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4_AIR
constexpr char kModel[] = "T-Display-P4-Air";
#else
constexpr char kModel[] = "T-Display-P4";
#endif

std::mutex g_mutex;
AppConnectionStatus g_status;
hal::WifiProvider* g_wifi = nullptr;
hal::CameraProvider* g_camera = nullptr;
bool g_initialized = false;
ConnectionPreferences g_preferences;
constexpr size_t kSessionCapacity = kAppCredentialCapacity + 1;
constexpr int64_t kSelectionWindowMs = 4000;
struct AppSession {
  int fd = -1;
  uint32_t session_id = 0;
  DeviceControlCommand control;
  bool control_pending = false;
  bool control_executing = false;
  bool control_completed = false;
  char control_error[32] = {};
  int64_t control_until = 0;
  char credential_id[65] = {};
  char client_id[65] = {};
  char name[49] = {};
  char challenge[65] = {};
  bool authenticating = false;
  bool authenticated = false;
  bool identity_pending = false;
  bool new_pairing = false;
  char pairing_pin[7] = {};
  bool pin_verified = false;
  unsigned pin_attempts = 0;
  int64_t next_pin_attempt = 0;
  bool close_requested = false;
  bool disconnect_requested = false;
  bool automatic = true;
  bool firmware_task_protocol = false;
  int64_t until = 0;
  int64_t last_seen = 0;
};
AppSession g_sessions[kSessionCapacity];
uint32_t g_next_session_id = 0;
uint32_t g_local_update_session_id = 0;
DeviceControlState g_control_state;
int g_active_fd = -1;
httpd_handle_t g_active_server = nullptr;
int g_pending_fd = -1;
int64_t g_selection_until = 0;
char g_last_active_credential_id[65] = {};
int64_t g_last_active_until_ms = 0;
// 仅保存本次运行的主动断开状态，不删除凭证或改变已保存的自动连接设置。
char g_paused_apps[kAppCredentialCapacity][65] = {};

/**
 * @brief 查找主动断开的应用标识槽位
 * @param id 授权公开标识
 * @return 已暂停槽位，未找到返回 nullptr
 */
char* PausedApp(const char* id) {
  for (auto& paused : g_paused_apps)
    if (std::strcmp(paused, id) == 0) return paused;
  return nullptr;
}

/**
 * @brief 读取单调递增的系统时间
 * @return 启动以来的毫秒数
 */
int64_t NowMs() { return esp_timer_get_time() / 1000; }

/**
 * @brief 安全读取 JSON 字符串字段
 * @param object JSON 对象
 * @param key 字段名称
 * @return 字段文本，字段缺失或类型错误时返回空字符串
 */
const char* StringField(const cJSON* object, const char* key) {
  const cJSON* value = cJSON_GetObjectItemCaseSensitive(object, key);
  return cJSON_IsString(value) ? value->valuestring : "";
}

/**
 * @brief 检查连接消息是否使用协议版本 1
 * @param object 收到的 JSON 对象
 * @return 版本匹配返回 true
 */
bool IsVersionOne(const cJSON* object) {
  const cJSON* value = cJSON_GetObjectItemCaseSensitive(object, "v");
  return cJSON_IsNumber(value) && value->valuedouble == 1;
}

/**
 * @brief 生成 256 位随机值并编码为小写十六进制
 * @param output 65 字节输出缓冲区，包含终止符
 */
void RandomHex(char (&output)[65]) {
  uint8_t random[32];
  esp_fill_random(random, sizeof(random));
  for (size_t i = 0; i < sizeof(random); ++i) {
    std::snprintf(output + i * 2, 3, "%02x", random[i]);
  }
}

/**
 * @brief 使用保存的授权密钥计算当前会话的 HMAC-SHA256 证明
 * @param session 当前独立握手会话
 * @param token 对应应用的授权密钥
 * @param role 证明方向，server 或 client
 * @param output 证明字符串输出缓冲区
 * @return 计算成功返回 true
 */
bool MakeProof(const AppSession& session, const char* token, const char* role,
    char (&output)[65]) {
  char input[160] = {};
  std::snprintf(input, sizeof(input), "%s|%s|%s", role, g_status.device_id,
      session.challenge);
  unsigned char digest[32] = {};
  const auto* algorithm = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  if (algorithm == nullptr ||
      mbedtls_md_hmac(algorithm, reinterpret_cast<const unsigned char*>(token),
          std::strlen(token), reinterpret_cast<const unsigned char*>(input),
          std::strlen(input), digest) != 0) {
    return false;
  }
  for (size_t i = 0; i < sizeof(digest); ++i) {
    std::snprintf(output + i * 2, 3, "%02x", digest[i]);
  }
  return true;
}

/**
 * @brief 比较长度固定的授权证明，避免逐字符提前返回
 * @param left 本地计算的 64 字符证明
 * @param right 收到的证明
 * @return 证明完全一致返回 true
 */
bool SameProof(const char* left, const char* right) {
  if (std::strlen(right) != 64) return false;
  unsigned char difference = 0;
  for (size_t i = 0; i < 64; ++i) difference |= left[i] ^ right[i];
  return difference == 0;
}

/**
 * @brief 在锁内按套接字查找独立会话
 * @param fd 套接字描述符
 * @return 会话地址，未找到时返回 nullptr
 */
AppSession* FindSession(int fd) {
  if (fd < 0) return nullptr;
  for (auto& session : g_sessions)
    if (session.fd == fd) return &session;
  return nullptr;
}

/**
 * @brief 按公开标识查找凭证优先级，禁止依赖客户端声明的名称
 * @param id 授权公开标识
 * @return 优先级索引，不存在时返回 count
 */
size_t CredentialIndex(const char* id) {
  for (size_t i = 0; i < g_preferences.count; ++i)
    if (std::strcmp(g_preferences.clients[i].id, id) == 0) return i;
  return g_preferences.count;
}

/**
 * @brief 按安装标识查找待更新的凭证，公开标识本身不授予连接权限
 * @param id 桌面应用的安装标识，旧客户端可为空
 * @return 已有槽位，未找到时返回 count
 */
size_t ClientCredentialIndex(const char* id) {
  if (!IsAppClientId(id)) return g_preferences.count;
  for (size_t i = 0; i < g_preferences.count; ++i)
    if (std::strcmp(g_preferences.clients[i].client_id, id) == 0) return i;
  return g_preferences.count;
}

bool SaveAppCredential(const char* client_id, const char* name,
                       bool enable_auto_connect, AppCredential* credential) {
  const size_t index = ClientCredentialIndex(client_id);
  const bool replacing = index < g_preferences.count;
  if (!replacing && g_preferences.count >= kAppCredentialCapacity) return false;
  auto updated = g_preferences;
  auto& client = updated.clients[index];
  RandomHex(client.token);
  std::snprintf(client.client_id, sizeof(client.client_id), "%s", client_id);
  std::snprintf(client.client_name, sizeof(client.client_name), "%s", name);
  for (char& character : client.client_name)
    if (character != '\0' && static_cast<unsigned char>(character) < 32)
      character = ' ';
  if (!MakeAppCredentialId(client.token, client.id)) return false;
  if (!replacing) ++updated.count;
  if (enable_auto_connect) updated.enabled = true;
  if (!UpdateConnectionPreferences(updated)) return false;
  if (replacing) {
    const char* previous_id = g_preferences.clients[index].id;
    if (auto* paused = PausedApp(previous_id)) paused[0] = '\0';
    for (auto& other : g_sessions)
      if (other.fd >= 0 &&
          std::strcmp(other.credential_id, previous_id) == 0)
        other.close_requested = true;
  }
  g_preferences = updated;
  *credential = client;
  return true;
}

void CompleteAppPairing(AppSession& session) {
  AppCredential credential;
  const bool saved = session.pin_verified && !session.close_requested &&
      g_preferences.enabled && NowMs() < session.until && g_active_fd < 0 &&
      SaveAppCredential(session.client_id, session.name, false, &credential);
  session.pairing_pin[0] = '\0';
  session.pin_verified = false;
  g_status.pending = false;
  g_pending_fd = -1;
  if (saved) {
    std::snprintf(session.credential_id, sizeof(session.credential_id), "%s",
                  credential.id);
    session.authenticated = true;
    session.new_pairing = true;
    session.until = NowMs() + kHeartbeatMs;
    g_active_fd = session.fd;
  } else {
    session.close_requested = true;
  }
}

/**
 * @brief 清理指定会话，保留授权和其他候选连接
 * @param session 待释放会话，调用方持有状态锁
 */
void ResetSession(AppSession& session) {
  if (session.fd < 0) return;
  if (session.fd == g_active_fd) {
    if (session.credential_id[0] != '\0') {
      std::snprintf(g_last_active_credential_id,
                    sizeof(g_last_active_credential_id), "%s",
                    session.credential_id);
      g_last_active_until_ms = NowMs() + 10000;
    }
    g_active_fd = -1;
    g_active_server = nullptr;
    ClearAgentChat();
    g_status.connected = false;
    if (g_pending_fd < 0) g_status.client_name[0] = '\0';
    g_selection_until = 0;
    LogMessage(LogLevel::kInfo, __FILE__, __LINE__, "App disconnected\n");
  }
  if (session.fd == g_pending_fd) {
    g_pending_fd = -1;
    g_status.pending = false;
  }
  session = {};
}

/**
 * @brief 在有限收集窗口后选择最高优先级的已认证应用，不抢占现有连接
 * @note 调用方持有状态锁；设备端统一仲裁，不能以网络到达顺序代替优先级
 */
void SelectCandidate() {
  if (g_active_fd >= 0 || g_pending_fd >= 0 || !g_preferences.enabled) return;
  AppSession* best = nullptr;
  size_t priority = g_preferences.count;
  for (auto& session : g_sessions) {
    if (session.fd < 0 || !session.authenticated || session.close_requested ||
        session.disconnect_requested ||
        PausedApp(session.credential_id) != nullptr ||
        NowMs() - session.last_seen > kHeartbeatMs)
      continue;
    const size_t index = CredentialIndex(session.credential_id);
    if (index < priority) {
      best = &session;
      priority = index;
    }
  }
  if (best == nullptr) {
    g_selection_until = 0;
    return;
  }
  const bool fast_resume =
      g_last_active_credential_id[0] != '\0' &&
      NowMs() <= g_last_active_until_ms &&
      std::strcmp(best->credential_id, g_last_active_credential_id) == 0;
  if (!fast_resume) {
    if (g_selection_until == 0) g_selection_until = NowMs() + kSelectionWindowMs;
    if (NowMs() < g_selection_until) return;
  }
  g_active_fd = best->fd;
  best->until = NowMs() + kHeartbeatMs;
  g_selection_until = 0;
  g_last_active_until_ms = 0;
  std::snprintf(
      g_status.client_name, sizeof(g_status.client_name), "%s", best->name);
  LogMessage(LogLevel::kInfo, __FILE__, __LINE__,
      "App selected by priority: %u\n", static_cast<unsigned>(priority + 1));
}

/**
 * @brief 创建包含协议版本和设备 ID 的响应对象
 * @param type 响应类型
 * @return 新的 JSON 对象，内存不足时返回 nullptr
 */
cJSON* Message(const char* type) {
  cJSON* message = cJSON_CreateObject();
  if (message != nullptr) {
    cJSON_AddNumberToObject(message, "v", 1);
    cJSON_AddStringToObject(message, "type", type);
    cJSON_AddStringToObject(message, "deviceId", g_status.device_id);
  }
  return message;
}

/**
 * @brief 将统一更新任务快照写入协议对象，远程任务不依赖应用会话存活
 * @param message 输出 JSON 对象
 */
void AddFirmwareTaskInfo(cJSON* message) {
  const auto snapshot = FirmwareUpdateManager::Instance().GetSnapshot();
  const char* stage = "idle";
  switch (snapshot.stage) {
    case FirmwareUpdateStage::kChecking: stage = "checking"; break;
    case FirmwareUpdateStage::kWaitingForNetwork: stage = "waitingForNetwork"; break;
    case FirmwareUpdateStage::kDownloadingWireless: stage = "downloadingWireless"; break;
    case FirmwareUpdateStage::kDownloadingMain: stage = "downloadingMain"; break;
    case FirmwareUpdateStage::kInstallingWireless: stage = "installingWireless"; break;
    case FirmwareUpdateStage::kReadyToInstall: stage = snapshot.busy ? "installing" : "readyToInstall"; break;
    case FirmwareUpdateStage::kRestarting: stage = "restarting"; break;
    case FirmwareUpdateStage::kPaused: stage = "paused"; break;
    case FirmwareUpdateStage::kFailed: stage = "failed"; break;
    case FirmwareUpdateStage::kUpdateAvailable: stage = "updateAvailable"; break;
    case FirmwareUpdateStage::kUpToDate: stage = "upToDate"; break;
    default: break;
  }
  if (snapshot.stage == FirmwareUpdateStage::kDownloadingMain ||
      snapshot.stage == FirmwareUpdateStage::kDownloadingWireless) {
    switch (snapshot.operation) {
      case FirmwareUpdateOperation::kVerifyingMain: stage = "verifyingMain"; break;
      case FirmwareUpdateOperation::kVerifyingWireless: stage = "verifyingWireless"; break;
      case FirmwareUpdateOperation::kPreparingInstall: stage = "preparingInstall"; break;
      default: break;
    }
  }
  if (snapshot.cancelled) stage = "cancelled";
  cJSON_AddStringToObject(message, "taskId", snapshot.task_id);
  cJSON_AddStringToObject(message, "source", snapshot.local_update ? "local" : "remote");
  cJSON_AddStringToObject(message, "stage", stage);
  cJSON_AddBoolToObject(message, "busy", snapshot.busy);
  cJSON_AddNumberToObject(message, "progress", snapshot.progress_percent);
  cJSON_AddNumberToObject(message, "receivedBytes", snapshot.received_bytes);
  cJSON_AddNumberToObject(message, "totalBytes", snapshot.total_bytes);
  cJSON_AddStringToObject(message, "message", snapshot.message);
  cJSON_AddBoolToObject(message, "mainCached", snapshot.main_cached);
  cJSON_AddBoolToObject(message, "wirelessCached", snapshot.wireless_cached);
  cJSON_AddBoolToObject(message, "integrityFailed",
      snapshot.failure_component != FirmwareUpdateFailureComponent::kNone);
  cJSON_AddBoolToObject(message, "manualUpdateRequired", snapshot.manual_update_required);
  cJSON_AddStringToObject(message, "failedComponent",
      snapshot.failure_component == FirmwareUpdateFailureComponent::kMain
          ? "main" : snapshot.failure_component == FirmwareUpdateFailureComponent::kWireless
          ? "wireless" : "");
  cJSON_AddStringToObject(message, "mainVersion", snapshot.main_target_version);
  cJSON_AddStringToObject(message, "wirelessVersion", snapshot.wireless_target_version);
}

bool IsUsbPeerAddress(uint32_t ipv4_net_order) {
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4) || \
    defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4_AIR) || \
    defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
  return hal::usb_ncm_device::IsUsbSubnet(ipv4_net_order);
#else
  (void)ipv4_net_order;
  return false;
#endif
}

bool IsFdOnUsbSubnet(int fd) {
  if (fd < 0) return false;
  sockaddr_storage peer = {};
  socklen_t len = sizeof(peer);
  if (getpeername(fd, reinterpret_cast<sockaddr*>(&peer), &len) != 0) {
    return false;
  }
  if (peer.ss_family == AF_INET) {
    const auto* sin = reinterpret_cast<const sockaddr_in*>(&peer);
    return IsUsbPeerAddress(sin->sin_addr.s_addr);
  }
  if (peer.ss_family == AF_INET6) {
    const auto* sin6 = reinterpret_cast<const sockaddr_in6*>(&peer);
    const uint32_t* w = sin6->sin6_addr.un.u32_addr;
    if (w[0] == 0 && w[1] == 0 && ntohl(w[2]) == 0x0000FFFFU) {
      return IsUsbPeerAddress(w[3]);
    }
  }
  return false;
}

/**
 * @brief 向响应写入设备信息、运行时间及更新任务快照
 * @param message 待补充的 JSON 对象
 */
void AddDeviceInfo(cJSON* message, int peer_fd = -1) {
  cJSON_AddNumberToObject(message, "firmwareTaskVersion", 1);
  if (peer_fd >= 0) {
    cJSON_AddStringToObject(message, "link",
                            IsFdOnUsbSubnet(peer_fd) ? "usb" : "wifi");
  }
  if (ScreenCastManager::IsSupportedOnCurrentDevice()) {
    const auto cast_status = ScreenCastManager::Instance().GetStatus();
    cJSON_AddNumberToObject(message, "castVersion", 1);
    cJSON_AddBoolToObject(message, "castActive", cast_status.active);
    cJSON_AddBoolToObject(message, "castViewOpen", cast_status.view_open);
  }
  cJSON* task = cJSON_AddObjectToObject(message, "firmwareTask");
  if (task != nullptr) AddFirmwareTaskInfo(task);
  cJSON_AddNumberToObject(message, "controlVersion", 1);
  char device_name[kMaxDeviceNameLength + 1] = {};
  CopyConfiguredDeviceName(device_name, sizeof(device_name));
  // 显示名称包含持久化用户名称或LilygoBox 与完整 MAC；型号字段保持独立。
  cJSON_AddStringToObject(message, "name",
                          device_name[0] == '\0' ? kModel : device_name);
  cJSON_AddStringToObject(message, "model", kModel);
  cJSON_AddStringToObject(message, "modelVersion", g_model_version);
  const FirmwareHardwareInfo hardware = FirmwareUpdateManager::ReadHardwareInfo();
  cJSON* chips = cJSON_AddObjectToObject(message, "chips");
  cJSON* main_chip = cJSON_AddObjectToObject(chips, "main");
  cJSON_AddStringToObject(main_chip, "model", hardware.main_model);
  cJSON_AddStringToObject(main_chip, "revision", hardware.main_revision);
  cJSON_AddStringToObject(main_chip, "revisionSource", "runtime");
  cJSON* wireless_chip = cJSON_AddObjectToObject(chips, "wireless");
  cJSON_AddStringToObject(wireless_chip, "model", hardware.wireless_model);
  cJSON_AddStringToObject(wireless_chip, "revision", hardware.wireless_revision);
  cJSON_AddStringToObject(wireless_chip, "revisionSource", "boardConfig");
  cJSON_AddStringToObject(message, "firmware",
                          esp_app_get_description()->version);
  char wireless_version[32] = {};
  if (FirmwareUpdateManager::ReadWirelessVersion(
          wireless_version, sizeof(wireless_version))) {
    cJSON_AddStringToObject(message, "wirelessFirmware", wireless_version);
  }
  cJSON_AddNumberToObject(message, "uptimeMs", static_cast<double>(NowMs()));
}

/**
 * @brief 发送 WebSocket 文本响应并释放 JSON 对象
 * @param request 当前 HTTPD 请求
 * @param message 待发送对象，调用后不再持有
 * @return ESP_OK 或发送错误码
 */
esp_err_t SendMessage(httpd_req_t* request, cJSON* message) {
  if (message == nullptr) return ESP_ERR_NO_MEM;
  char* data = cJSON_PrintUnformatted(message);
  cJSON_Delete(message);
  if (data == nullptr) return ESP_ERR_NO_MEM;
  httpd_ws_frame_t frame = {};
  frame.type = HTTPD_WS_TYPE_TEXT;
  frame.payload = reinterpret_cast<uint8_t*>(data);
  frame.len = std::strlen(data);
  const esp_err_t result = httpd_ws_send_frame(request, &frame);
  cJSON_free(data);
  return result;
}

struct AgentChatSendJob {
  uint32_t session_id;
  uint32_t request_id;
  char scope[sizeof(AgentChatInfo::scope)];
  char text[kAgentChatTextBytes + 1];
};

/**
 * @brief 从 HTTP 服务线程向指定套接字发送 JSON，调用后释放消息对象
 * @param server 当前 HTTPS 服务句柄
 * @param fd 目标 WebSocket 的套接字
 * @param message 调用方移交的 JSON 对象，允许为空
 * @return ESP_OK 或序列化、发送错误码
 */
esp_err_t SendServerMessage(httpd_handle_t server, int fd, cJSON* message) {
  if (message == nullptr) return ESP_ERR_NO_MEM;
  char* payload = cJSON_PrintUnformatted(message);
  cJSON_Delete(message);
  if (payload == nullptr) return ESP_ERR_NO_MEM;
  httpd_ws_frame_t frame = {};
  frame.type = HTTPD_WS_TYPE_TEXT;
  frame.payload = reinterpret_cast<uint8_t*>(payload);
  frame.len = std::strlen(payload);
  const auto result = httpd_ws_send_frame_async(server, fd, &frame);
  cJSON_free(payload);
  return result;
}

// 在 HTTP 服务线程接管发送任务，并重新确认连接和聊天会话仍然有效。
void SendCastStoppedOnServer(void*) {
  std::lock_guard<std::mutex> lock(g_mutex);
  const auto* session = FindSession(g_active_fd);
  if (g_active_server == nullptr || !g_status.connected || session == nullptr ||
      session->close_requested) {
    return;
  }
  cJSON* message = Message("cast.stopped");
  if (message != nullptr) {
    const auto cast_status = ScreenCastManager::Instance().GetStatus();
    cJSON_AddBoolToObject(message, "castViewOpen", cast_status.view_open);
    SendServerMessage(g_active_server, session->fd, message);
  }
}

void QueueCastStopped(void*) {
  httpd_handle_t server = nullptr;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    server = g_active_server;
  }
  if (server != nullptr) {
    httpd_queue_work(server, SendCastStoppedOnServer, nullptr);
  }
}

void SendCastReadyOnServer(void*) {
  std::lock_guard<std::mutex> lock(g_mutex);
  const auto* session = FindSession(g_active_fd);
  if (g_active_server == nullptr || !g_status.connected || session == nullptr ||
      session->close_requested) {
    return;
  }
  cJSON* message = Message("cast.ready");
  if (message != nullptr) {
    SendServerMessage(g_active_server, session->fd, message);
  }
}

void QueueCastReady(void*) {
  httpd_handle_t server = nullptr;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    server = g_active_server;
  }
  if (server != nullptr) {
    httpd_queue_work(server, SendCastReadyOnServer, nullptr);
  }
}

struct CastTouchSendJob {
  char action[8];
  float x;
  float y;
};

void SendCastTouchOnServer(void* context) {
  std::unique_ptr<CastTouchSendJob> job(
      static_cast<CastTouchSendJob*>(context));
  std::lock_guard<std::mutex> lock(g_mutex);
  const auto* session = FindSession(g_active_fd);
  if (g_active_server == nullptr || !g_status.connected || session == nullptr ||
      session->close_requested) {
    return;
  }
  cJSON* message = Message("cast.touch");
  if (message != nullptr) {
    cJSON_AddStringToObject(message, "action", job->action);
    cJSON_AddNumberToObject(message, "x", job->x);
    cJSON_AddNumberToObject(message, "y", job->y);
    SendServerMessage(g_active_server, session->fd, message);
  }
}

void QueueCastTouch(const char* action, float x, float y, void*) {
  if (action == nullptr) return;
  httpd_handle_t server = nullptr;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    server = g_active_server;
  }
  if (server == nullptr) return;
  auto* job = new (std::nothrow) CastTouchSendJob();
  if (job == nullptr) return;
  std::snprintf(job->action, sizeof(job->action), "%s", action);
  job->x = x;
  job->y = y;
  if (httpd_queue_work(server, SendCastTouchOnServer, job) != ESP_OK) {
    delete job;
  }
}

void SendAgentChatOnServer(void* context) {
  std::unique_ptr<AgentChatSendJob> job(static_cast<AgentChatSendJob*>(context));
  std::lock_guard<std::mutex> lock(g_mutex);
  const auto* session = FindSession(g_active_fd);
  if (g_active_server == nullptr || !g_status.connected || session == nullptr ||
      session->session_id != job->session_id || session->close_requested) {
    return;
  }
  const auto info = ReadAgentChatInfo();
  if (!info.can_send || std::strcmp(info.scope, job->scope) != 0) {
    SetAgentChatSendResult(job->request_id, false);
    return;
  }
  cJSON* message = Message("agent.chat.send");
  if (message == nullptr) {
    SetAgentChatSendResult(job->request_id, false);
    return;
  }
  cJSON_AddNumberToObject(message, "requestId", job->request_id);
  cJSON_AddStringToObject(message, "scope", job->scope);
  cJSON_AddStringToObject(message, "text", job->text);
  if (SendServerMessage(g_active_server, session->fd, message) != ESP_OK) {
    SetAgentChatSendResult(job->request_id, false);
  }
}

struct VoiceActionSendJob {
  uint32_t session_id;
  char action[32];
};

/**
 * @brief 在 HTTP 服务线程向原会话发送语音控制事件，避免重连后发送给新会话
 * @param context 入队时移交的 VoiceActionSendJob，执行完自动释放
 */
void SendVoiceActionOnServer(void* context) {
  std::unique_ptr<VoiceActionSendJob> job(static_cast<VoiceActionSendJob*>(context));
  std::lock_guard<std::mutex> lock(g_mutex);
  const auto* session = FindSession(g_active_fd);
  if (g_active_server == nullptr || !g_status.connected || session == nullptr ||
      session->session_id != job->session_id || session->close_requested) {
    return;
  }
  cJSON* message = Message("voice.action");
  if (message == nullptr) return;
  if (cJSON_AddStringToObject(message, "action", job->action) == nullptr) {
    cJSON_Delete(message);
    return;
  }
  const auto result = SendServerMessage(g_active_server, session->fd, message);
  if (result != ESP_OK) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Voice action send failed: %s\n", esp_err_to_name(result));
  }
}

/**
 * @brief 将板端语音操作排入控制连接所在的 HTTP 服务线程
 * @param action 非空、以 NUL 结尾的协议操作名，最多 31 字节
 * @return 成功入队返回 true，不代表桌面端已执行操作
 */
bool QueueVoiceAction(const char* action) {
  if (action == nullptr || action[0] == '\0' ||
      std::strlen(action) >= sizeof(VoiceActionSendJob::action)) {
    return false;
  }
  std::lock_guard<std::mutex> lock(g_mutex);
  const auto* session = FindSession(g_active_fd);
  if (g_active_server == nullptr || !g_status.connected || session == nullptr ||
      session->close_requested) {
    return false;
  }
  auto job = std::unique_ptr<VoiceActionSendJob>(new (std::nothrow)
      VoiceActionSendJob{.session_id = session->session_id, .action = {}});
  if (job == nullptr) return false;
  std::strcpy(job->action, action);
  if (httpd_queue_work(g_active_server, SendVoiceActionOnServer, job.get()) !=
      ESP_OK) {
    return false;
  }
  job.release();
  return true;
}

/**
 * @brief 在 HTTP 服务线程发送主动断开通知，再关闭套接字
 * @param context HTTP 服务句柄，生命周期由连接任务负责
 */
void SendRequestedDisconnects(void* context) {
  auto server = static_cast<httpd_handle_t>(context);
  for (size_t i = 0; i < kSessionCapacity; ++i) {
    int fd;
    char payload[128] = {};
    {
      std::lock_guard<std::mutex> lock(g_mutex);
      auto& session = g_sessions[i];
      if (session.fd < 0 || !session.disconnect_requested ||
          session.close_requested)
        continue;
      fd = session.fd;
      session.disconnect_requested = false;
      session.close_requested = true;
      std::snprintf(payload, sizeof(payload),
          "{\"v\":1,\"type\":\"disconnected\",\"deviceId\":\"%s\"}",
          g_status.device_id);
    }
    httpd_ws_frame_t frame = {};
    frame.type = HTTPD_WS_TYPE_TEXT;
    frame.payload = reinterpret_cast<uint8_t*>(payload);
    frame.len = std::strlen(payload);
    httpd_ws_send_frame_async(server, fd, &frame);
    httpd_sess_trigger_close(server, fd);
  }
}

/**
 * @brief 将固件更新管理器的实时状态推送给当前授权应用
 * @param context HTTP 服务句柄
 */
void SendFirmwareUpdateStatus(void* context) {
  auto server = static_cast<httpd_handle_t>(context);
  int fd = -1;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_active_fd >= 0 && g_status.connected) fd = g_active_fd;
  }
  if (fd < 0) return;
  const auto snapshot = FirmwareUpdateManager::Instance().GetSnapshot();
  bool task_protocol = false;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    const auto* session = FindSession(fd);
    task_protocol = session != nullptr && session->firmware_task_protocol;
  }
  if (!snapshot.local_update && !task_protocol) return;
  const char* stage = "idle";
  switch (snapshot.stage) {
    case FirmwareUpdateStage::kDownloadingWireless: stage = "downloadingWireless"; break;
    case FirmwareUpdateStage::kInstallingWireless: stage = "installingWireless"; break;
    case FirmwareUpdateStage::kDownloadingMain: stage = "downloadingMain"; break;
    case FirmwareUpdateStage::kReadyToInstall: stage = "readyToInstall"; break;
    case FirmwareUpdateStage::kRestarting: stage = "restarting"; break;
    case FirmwareUpdateStage::kFailed: stage = "failed"; break;
    default: break;
  }
  if (snapshot.stage == FirmwareUpdateStage::kDownloadingMain ||
      snapshot.stage == FirmwareUpdateStage::kDownloadingWireless) {
    switch (snapshot.operation) {
      case FirmwareUpdateOperation::kVerifyingWireless: stage = "verifyingWireless"; break;
      case FirmwareUpdateOperation::kVerifyingMain: stage = "verifyingMain"; break;
      case FirmwareUpdateOperation::kPreparingInstall: stage = "preparingInstall"; break;
      case FirmwareUpdateOperation::kNone: break;
    }
  }
  if (snapshot.cancelled) stage = "cancelled";
  std::lock_guard<std::mutex> lock(g_mutex);
  if (fd != g_active_fd || !g_status.connected) return;
  cJSON* message = Message(task_protocol ? "firmware.task.status" : "firmware.local.status");
  if (message == nullptr) return;
  if (task_protocol) {
    AddFirmwareTaskInfo(message);
  } else {
    cJSON_AddStringToObject(message, "stage", stage);
    cJSON_AddNumberToObject(message, "progress", snapshot.progress_percent);
    cJSON_AddNumberToObject(message, "receivedBytes", snapshot.received_bytes);
    cJSON_AddNumberToObject(message, "totalBytes", snapshot.total_bytes);
    cJSON_AddBoolToObject(message, "busy", snapshot.busy);
    cJSON_AddStringToObject(message, "message", snapshot.message);
    cJSON_AddBoolToObject(message, "integrityFailed",
        snapshot.failure_component != FirmwareUpdateFailureComponent::kNone);
    cJSON_AddBoolToObject(message, "manualUpdateRequired", snapshot.manual_update_required);
    cJSON_AddStringToObject(message, "failedComponent",
        snapshot.failure_component == FirmwareUpdateFailureComponent::kMain
            ? "main" : snapshot.failure_component == FirmwareUpdateFailureComponent::kWireless
            ? "wireless" : "");
  }
  char* payload = cJSON_PrintUnformatted(message);
  cJSON_Delete(message);
  if (payload == nullptr) return;
  httpd_ws_frame_t frame = {};
  frame.type = HTTPD_WS_TYPE_TEXT;
  frame.payload = reinterpret_cast<uint8_t*>(payload);
  frame.len = std::strlen(payload);
  httpd_ws_send_frame_async(server, fd, &frame);
  cJSON_free(payload);
}

/**
 * @brief 处理 HTTPD 会话关闭并释放底层套接字
 * @param fd 已关闭会话对应的文件描述符
 */
void SocketClosed(httpd_handle_t, int fd) {
  bool active_closed = false;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (fd == g_active_fd) active_closed = true;
    if (auto* session = FindSession(fd)) ResetSession(*session);
  }
  VoiceBridge::Instance().OnAudioDisconnect(fd);
  if (active_closed) {
    VoiceBridge::Instance().OnControlDisconnect();
    ScreenCastManager::Instance().OnControlDisconnect();
  }
  close(fd);
}

/**
 * @brief 将缓存状态附加到响应，不访问硬件或 LVGL
 * @param reply 目标响应对象
 */
void AddControlState(cJSON* reply) {
  const auto& source = g_control_state;
  cJSON* state = cJSON_AddObjectToObject(reply, "state");
  cJSON_AddBoolToObject(state, "ready", source.ready);
  cJSON* capabilities = cJSON_AddObjectToObject(state, "capabilities");
  cJSON_AddBoolToObject(capabilities, "identity", true);
  cJSON_AddStringToObject(state, "deviceName", source.device_name);
  cJSON_AddBoolToObject(capabilities, "screen", source.screen_supported);
  cJSON_AddBoolToObject(capabilities, "audio", source.audio_supported);
  cJSON_AddBoolToObject(capabilities, "haptic", source.haptic_supported);
  cJSON_AddBoolToObject(capabilities, "battery", source.battery_supported);
  cJSON_AddNumberToObject(state, "batteryCapacityMah",
                          source.battery_capacity_mah);
  cJSON_AddNumberToObject(state, "batteryCapacityMinimumMah",
                          source.battery_capacity_minimum_mah);
  cJSON_AddNumberToObject(state, "batteryCapacityMaximumMah",
                          source.battery_capacity_maximum_mah);
  cJSON_AddBoolToObject(state, "screenEnabled", source.screen_enabled);
  cJSON_AddBoolToObject(state, "screenUnlocked", source.screen_unlocked);
  cJSON_AddBoolToObject(state, "soundEnabled", source.sound_enabled);
  cJSON_AddBoolToObject(state, "hapticEnabled", source.haptic_enabled);
  cJSON_AddNumberToObject(state, "brightness", source.brightness);
  cJSON_AddNumberToObject(state, "rotation", source.rotation);
  cJSON_AddNumberToObject(state, "lockTimeoutSeconds", source.lock_timeout_seconds);
  cJSON_AddNumberToObject(state, "volume", source.volume);
  cJSON_AddNumberToObject(state, "hapticStrength", source.haptic_strength);
  if (g_wifi != nullptr) {
    hal::WifiStatus wifi_status;
    if (g_wifi->ReadWifiStatus(&wifi_status) && wifi_status.got_ip &&
        wifi_status.rssi >= -127 && wifi_status.rssi <= 0) {
      cJSON_AddNumberToObject(state, "wifiRssi", wifi_status.rssi);
    }
  }
  const auto& source_battery = source.battery;
  cJSON* battery = cJSON_AddObjectToObject(state, "battery");
  cJSON_AddBoolToObject(battery, "available",
                        source_battery.ready && source_battery.pack_present);
  if (source_battery.ready && source_battery.pack_present) {
    cJSON_AddBoolToObject(battery, "charging", source_battery.charging);
    cJSON_AddBoolToObject(battery, "full", source_battery.full_charged);
    cJSON_AddNumberToObject(battery, "percent", source_battery.charge_percent);
    cJSON_AddNumberToObject(battery, "voltageMv", source_battery.voltage_mv);
    cJSON_AddNumberToObject(battery, "currentMa", source_battery.current_ma);
    cJSON_AddNumberToObject(battery, "temperatureC",
                            source_battery.pack_temperature_c);
    // 不支持或无效的估算不发送数值，客户端明确显示未知。
    if (source_battery.health_percent > 0 &&
        source_battery.health_percent <= 100) {
      cJSON_AddNumberToObject(battery, "healthPercent",
                              source_battery.health_percent);
    }
    if (source_battery.capabilities.remaining_time) {
      if (source_battery.charging && !source_battery.full_charged &&
          source_battery.time_to_full_min > 0 &&
          source_battery.time_to_full_min < 43200) {
        cJSON_AddNumberToObject(battery, "timeToFullMinutes",
                                source_battery.time_to_full_min);
      }
      if (!source_battery.charging && source_battery.time_to_empty_min > 0 &&
          source_battery.time_to_empty_min < 43200) {
        cJSON_AddNumberToObject(battery, "timeToEmptyMinutes",
                                source_battery.time_to_empty_min);
      }
    }
  }
}

/**
 * @brief 严格校验单字段目标值，布尔开关与数值字段不能互相替代
 * @param input 客户端消息
 * @param command 已填写会话标识的命令输出
 * @return 合法且当前设备支持时返回 true
 */
bool ParseControlCommand(const cJSON* input, DeviceControlCommand* command) {
  const char* field = StringField(input, "field");
  const cJSON* value = cJSON_GetObjectItemCaseSensitive(input, "value");
  bool boolean = false;
  bool supported = false;
  int minimum = 0;
  int maximum = 100;
  if (std::strcmp(field, "deviceName") == 0) {
    if (!g_control_state.ready || !cJSON_IsString(value)) return false;
    const char* name = value->valuestring;
    const size_t length = std::strlen(name);
    if (length == 0 || length > kMaxDeviceNameLength) return false;
    bool has_content = false;
    for (size_t i = 0; i < length; ++i) {
      const auto c = static_cast<unsigned char>(name[i]);
      if (c < 0x20 || c == 0x7f) return false;
      if (c != ' ') has_content = true;
    }
    if (!has_content) return false;
    command->field = DeviceControlField::kDeviceName;
    std::snprintf(command->text, sizeof(command->text), "%s", name);
    return true;
  } else if (std::strcmp(field, "screenEnabled") == 0) {
    command->field = DeviceControlField::kScreenEnabled;
    boolean = true;
    supported = g_control_state.screen_supported;
  } else if (std::strcmp(field, "screenUnlocked") == 0) {
    command->field = DeviceControlField::kScreenUnlocked;
    boolean = true;
    supported = g_control_state.screen_supported;
  } else if (std::strcmp(field, "brightness") == 0) {
    command->field = DeviceControlField::kBrightness;
    minimum = 10;
    supported = g_control_state.screen_supported;
  } else if (std::strcmp(field, "rotation") == 0) {
    command->field = DeviceControlField::kRotation;
    maximum = 270;
    supported = g_control_state.screen_supported;
  } else if (std::strcmp(field, "lockTimeoutSeconds") == 0) {
    command->field = DeviceControlField::kLockTimeoutSeconds;
    maximum = 600;
    supported = g_control_state.screen_supported;
  } else if (std::strcmp(field, "soundEnabled") == 0) {
    command->field = DeviceControlField::kSoundEnabled;
    boolean = true;
    supported = g_control_state.audio_supported;
  } else if (std::strcmp(field, "volume") == 0) {
    command->field = DeviceControlField::kVolume;
    supported = g_control_state.audio_supported;
  } else if (std::strcmp(field, "hapticEnabled") == 0) {
    command->field = DeviceControlField::kHapticEnabled;
    boolean = true;
    supported = g_control_state.haptic_supported;
  } else if (std::strcmp(field, "hapticStrength") == 0) {
    command->field = DeviceControlField::kHapticStrength;
    supported = g_control_state.haptic_supported;
  } else if (std::strcmp(field, "batteryCapacityMah") == 0) {
    command->field = DeviceControlField::kBatteryCapacityMah;
    minimum = g_control_state.battery_capacity_minimum_mah;
    maximum = g_control_state.battery_capacity_maximum_mah;
    supported = g_control_state.battery_supported;
  } else {
    return false;
  }
  if (!g_control_state.ready || !supported) return false;
  if (boolean) {
    if (!cJSON_IsBool(value)) return false;
    command->value = cJSON_IsTrue(value) ? 1 : 0;
  } else {
    if (!cJSON_IsNumber(value) || value->valuedouble < minimum ||
        value->valuedouble > maximum || value->valuedouble != value->valueint) {
      return false;
    }
    command->value = value->valueint;
    if (command->field == DeviceControlField::kLockTimeoutSeconds &&
        !IsDisplayLockTimeoutSupported(command->value)) return false;
    if (command->field == DeviceControlField::kRotation &&
        command->value % 90 != 0)
      return false;
  }
  return true;
}

bool ParseOpenPageCommand(const cJSON* input, const char* json, size_t length,
                          DeviceControlCommand* command) {
  if (std::strcmp(StringField(input, "field"), "openPage") != 0) return false;
  const char* page = StringField(input, "value");
  if (page[0] == '\0' || std::strlen(page) >= sizeof(command->text) ||
      std::memchr(json, '\0', length))
    return false;
  while (const char* escape = std::strchr(json, '\\')) {
    if (std::strncmp(escape, "\\u0000", 6) == 0) return false;
    if (escape[1] == '\0') break;
    json = escape + 2;
  }
  command->field = DeviceControlField::kOpenPage;
  std::snprintf(command->text, sizeof(command->text), "%s", page);
  return true;
}

cJSON* WaitingForPin() {
  auto* reply = Message("waiting");
  cJSON_AddBoolToObject(reply, "awaitingApproval", true);
  cJSON_AddBoolToObject(reply, "pinRequired", true);
  return reply;
}

cJSON* AppReadyMessage(const AppSession& session, size_t index) {
  auto* reply = Message("ready");
  AddDeviceInfo(reply, session.fd);
  cJSON_AddNumberToObject(reply, "agentChatVersion", 1);
  AddControlState(reply);
  if (session.new_pairing && !cJSON_AddStringToObject(
          reply, "pairingToken", g_preferences.clients[index].token)) {
    cJSON_Delete(reply);
    return nullptr;
  }
  return reply;
}

void MarkAppReady(AppSession& session, httpd_handle_t server) {
  if (!g_status.connected)
    LogMessage(LogLevel::kInfo, __FILE__, __LINE__,
        "Connected: client=%s\n", session.name);
  g_status.connected = true;
  g_active_server = server;
  session.new_pairing = false;
  VoiceBridge::Instance().SetControlConnected(true);
}

void SendPairingReady(void* context) {
  auto server = static_cast<httpd_handle_t>(context);
  cJSON* reply;
  int fd;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    const auto* session = FindSession(g_active_fd);
    if (session == nullptr || session->close_requested || !session->new_pairing)
      return;
    const size_t index = CredentialIndex(session->credential_id);
    if (index == g_preferences.count) return;
    fd = session->fd;
    reply = AppReadyMessage(*session, index);
  }
  if (SendServerMessage(server, fd, reply) != ESP_OK) return;
  std::lock_guard<std::mutex> lock(g_mutex);
  auto* session = FindSession(fd);
  if (session != nullptr && g_active_fd == fd && !session->close_requested)
    MarkAppReady(*session, server);
}

void AuthenticateSavedApp(AppSession& session, const AppCredential& credential) {
  session.identity_pending = credential.client_id[0] == '\0' &&
      IsAppClientId(session.client_id) &&
      ClientCredentialIndex(session.client_id) == g_preferences.count;
  if (auto* paused = PausedApp(session.credential_id)) paused[0] = '\0';
  session.authenticated = true;
  session.until = NowMs() + kConfirmMs;
}

/**
 * @brief 接收授权与控制消息；硬件控制仅入队，结果由客户端轮询领取
 * @param request WebSocket 请求
 * @return 消息处理结果
 */
esp_err_t WebSocketHandler(httpd_req_t* request) {
  const int fd = httpd_req_to_sockfd(request);
  if (request->method == HTTP_GET) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_preferences.enabled) return ESP_FAIL;
    for (auto& session : g_sessions) {
      if (session.fd >= 0) continue;
      session = {};
      session.fd = fd;
      session.session_id = ++g_next_session_id;
      session.last_seen = NowMs();
      session.until = NowMs() + 10000;
      return ESP_OK;
    }
    return ESP_FAIL;
  }
  httpd_ws_frame_t frame = {};
  if (httpd_ws_recv_frame(request, &frame, 0) != ESP_OK ||
      frame.type != HTTPD_WS_TYPE_TEXT || frame.len == 0 ||
      frame.len > kMaxMessageBytes || !frame.final)
    return ESP_FAIL;
  char buffer[kMaxMessageBytes + 1] = {};
  frame.payload = reinterpret_cast<uint8_t*>(buffer);
  if (httpd_ws_recv_frame(request, &frame, frame.len) != ESP_OK)
    return ESP_FAIL;
  cJSON* input = cJSON_ParseWithLength(buffer, frame.len);
  if (!cJSON_IsObject(input) || !IsVersionOne(input)) {
    cJSON_Delete(input);
    return ESP_FAIL;
  }
  if (std::strcmp(StringField(input, "type"), "hello") == 0) {
    const auto* pairing_version =
        cJSON_GetObjectItemCaseSensitive(input, "pairingVersion");
    if (!cJSON_IsNumber(pairing_version) || pairing_version->valuedouble != 2) {
      // 旧客户端没有多授权标识，不能误报为凭证被删除或重复创建授权。
      cJSON_Delete(input);
      LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
          "App pairing protocol is outdated; update the desktop app\n");
      SendMessage(request, Message("upgrade_required"));
      return ESP_FAIL;
    }
  }
  cJSON* reply = nullptr;
  bool ready_reply = false;
  bool rejected = false;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    AppSession* session = FindSession(fd);
    if (session == nullptr || session->close_requested ||
        !g_preferences.enabled) {
      cJSON_Delete(input);
      return ESP_FAIL;
    }
    const char* type = StringField(input, "type");
    if (std::strcmp(type, "firmware.local.start") == 0 &&
        fd == g_active_fd && g_status.connected) {
      const char* main_url = StringField(input, "mainUrl");
      const char* wireless_url = StringField(input, "wirelessUrl");
      const char* main_version = StringField(input, "mainVersion");
      const char* wireless_version = StringField(input, "wirelessVersion");
      const char* main_sha256 = StringField(input, "mainSha256");
      const char* wireless_sha256 = StringField(input, "wirelessSha256");
      const cJSON* main_size = cJSON_GetObjectItemCaseSensitive(input, "mainSize");
      const cJSON* wireless_size = cJSON_GetObjectItemCaseSensitive(input, "wirelessSize");
      const bool accepted = g_local_update_session_id == 0 &&
          cJSON_IsNumber(main_size) && cJSON_IsNumber(wireless_size) &&
          main_size->valueint > 0 && wireless_size->valueint > 0 &&
          FirmwareUpdateManager::Instance().StartLocalUpdate(
              main_url, wireless_url, main_version, wireless_version,
              static_cast<size_t>(main_size->valueint), static_cast<size_t>(wireless_size->valueint),
              main_sha256, wireless_sha256,
              !cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(input, "reuseCache")));
      if (accepted) g_local_update_session_id = session->session_id;
      reply = Message(accepted ? "firmware.local.started"
                               : "firmware.local.rejected");
      cJSON_AddStringToObject(reply, "requestId", StringField(input, "requestId"));
      if (accepted) {
        const auto snapshot = FirmwareUpdateManager::Instance().GetSnapshot();
        cJSON_AddStringToObject(reply, "taskId", snapshot.task_id);
      }
    } else if (std::strcmp(type, "firmware.task.get") == 0 &&
               fd == g_active_fd && g_status.connected && session->firmware_task_protocol) {
      reply = Message("firmware.task.status");
      AddFirmwareTaskInfo(reply);
    } else if ((std::strcmp(type, "firmware.task.cancel") == 0 ||
                   std::strcmp(type, "firmware.task.install") == 0) &&
               fd == g_active_fd && g_status.connected && session->firmware_task_protocol) {
      const auto snapshot = FirmwareUpdateManager::Instance().GetSnapshot();
      const char* task_id = StringField(input, "taskId");
      const bool cancel = std::strcmp(type, "firmware.task.cancel") == 0;
      const bool matches = task_id[0] != '\0' &&
          std::strcmp(task_id, snapshot.task_id) == 0 &&
          (!snapshot.local_update || session->session_id == g_local_update_session_id);
      const bool accepted = matches && (cancel
          ? FirmwareUpdateManager::Instance().Cancel(task_id)
          : FirmwareUpdateManager::Instance().InstallAndRestart(task_id));
      reply = Message(cancel ? "firmware.task.cancel.result" : "firmware.task.install.result");
      cJSON_AddStringToObject(reply, "taskId", task_id);
      cJSON_AddBoolToObject(reply, "ok", accepted);
    } else if (std::strcmp(type, "firmware.local.cancel") == 0 &&
               fd == g_active_fd && g_status.connected) {
      const bool accepted = session->session_id == g_local_update_session_id &&
          FirmwareUpdateManager::Instance().CancelLocalUpdate();
      reply = Message(accepted ? "firmware.local.cancelled"
                               : "firmware.local.cancel.rejected");
    } else if (std::strcmp(type, "firmware.local.install") == 0 &&
               fd == g_active_fd && g_status.connected) {
      const bool accepted = session->session_id == g_local_update_session_id &&
          FirmwareUpdateManager::Instance().InstallAndRestart();
      reply = Message(accepted ? "firmware.local.install.started"
                               : "firmware.local.install.rejected");
    } else if (session->disconnect_requested) {
      session->disconnect_requested = false;
      reply = Message("disconnected");
      rejected = true;
    } else if (std::strcmp(type, "hello") == 0 && session->name[0] == '\0') {
      const cJSON* task_version = cJSON_GetObjectItemCaseSensitive(input, "firmwareTaskVersion");
      session->firmware_task_protocol = cJSON_IsNumber(task_version) && task_version->valueint == 1;
      const char* name = StringField(input, "clientName");
      const char* client_id = StringField(input, "clientId");
      if (!cJSON_HasObjectItem(input, "clientName")) name = StringField(input, "appName");
      if (!cJSON_HasObjectItem(input, "clientId")) client_id = StringField(input, "appId");
      if (std::strlen(name) == 0 || std::strlen(name) > 48 ||
          ((cJSON_HasObjectItem(input, "clientId") || cJSON_HasObjectItem(input, "appId")) &&
              !IsAppClientId(client_id)) ||
          std::strcmp(StringField(input, "deviceId"), g_status.device_id) !=
              0) {
        cJSON_Delete(input);
        return ESP_FAIL;
      }
      std::snprintf(session->name, sizeof(session->name), "%s", name);
      std::snprintf(session->client_id, sizeof(session->client_id), "%s", client_id);
      for (char& c : session->name)
        if (c != '\0' && static_cast<unsigned char>(c) < 32) c = ' ';
      session->automatic =
          !cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(input, "automatic"));
      const bool resume =
          cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(input, "resume"));
      const char* token = StringField(input, "pairingToken");
      char token_id[65] = {};
      const bool token_valid = MakeAppCredentialId(token, token_id) &&
          CredentialIndex(token_id) < g_preferences.count;
      const char* id = token_valid ? token_id : StringField(input, "pairingId");
      const size_t index = CredentialIndex(id);
      const AppSession* active_session = FindSession(g_active_fd);
      // 同一已配对桌面端在 Wi-Fi 与 USB 之间切换链路时，允许新连接进入认证流程，
      // 仅在通过令牌或 HMAC 加密认证后才接管旧会话，避免切换瞬间误报 busy。
      const bool same_active_app =
          active_session != nullptr && active_session->fd != fd &&
          (resume || token_valid) &&
          std::strcmp(active_session->credential_id, id) == 0;
      if (resume && std::strlen(id) != 64) {
        reply = Message("upgrade_required");
        rejected = true;
      } else if (resume && index == g_preferences.count) {
        reply = Message("authorization_revoked");
        rejected = true;
      } else if ((g_active_fd >= 0 && !same_active_app) ||
                 (!resume && !token_valid && g_pending_fd >= 0)) {
        reply = Message("busy");
        rejected = true;
      } else if (resume || token_valid) {
        bool duplicate = false;
        for (const auto& other : g_sessions)
          if (other.fd >= 0 && other.fd != fd && other.fd != g_active_fd &&
              std::strcmp(other.credential_id, id) == 0)
            duplicate = true;
        if (duplicate) {
          reply = Message("busy");
          rejected = true;
        } else if (token_valid && session->automatic && PausedApp(id) != nullptr) {
          reply = Message("disconnected");
          rejected = true;
        } else {
          std::snprintf(
              session->credential_id, sizeof(session->credential_id), "%s", id);
          // 名称使用已授权记录，重连不能静默改名。
          std::snprintf(session->name, sizeof(session->name), "%s",
              g_preferences.clients[index].client_name);
          if (token_valid) {
            if (same_active_app) {
              const int old_fd = g_active_fd;
              if (auto* old_session = FindSession(old_fd)) {
                ResetSession(*old_session);
              }
              httpd_sess_trigger_close(request->handle, old_fd);
            }
            AuthenticateSavedApp(*session, g_preferences.clients[index]);
            SelectCandidate();
            if (fd == g_active_fd) {
              reply = AppReadyMessage(*session, index);
              ready_reply = true;
            } else {
              reply = Message("queued");
            }
          } else {
            RandomHex(session->challenge);
            char proof[65] = {};
            if (!MakeProof(*session, g_preferences.clients[index].token, "server",
                    proof)) {
              cJSON_Delete(input);
              return ESP_FAIL;
            }
            session->authenticating = true;
            reply = Message("challenge");
            cJSON_AddStringToObject(reply, "challenge", session->challenge);
            cJSON_AddStringToObject(reply, "proof", proof);
          }
        }
      } else if (g_preferences.count >= kAppCredentialCapacity &&
                 ClientCredentialIndex(session->client_id) == g_preferences.count) {
        reply = Message("pairing_full");
        rejected = true;
      } else {
        g_pending_fd = fd;
        ++g_status.request_id;
        std::snprintf(session->pairing_pin, sizeof(session->pairing_pin), "%06u",
            static_cast<unsigned>(esp_random() % 1000000));
        g_status.pending = true;
        std::snprintf(g_status.client_name, sizeof(g_status.client_name), "%s",
            session->name);
        session->until = NowMs() + kConfirmMs;
        reply = WaitingForPin();
        LogMessage(LogLevel::kInfo, __FILE__, __LINE__,
            "New app requests approval: %s\n", session->name);
      }
    } else if ((std::strcmp(type, "pairPin") == 0 || std::strcmp(type, "pin") == 0) &&
               fd == g_pending_fd && NowMs() < session->until) {
      if (session->pin_verified) {
        reply = WaitingForPin();
      } else if (std::strcmp(StringField(input, "pin"), session->pairing_pin) ==
                 0) {
        session->pin_verified = true;
      } else if (++session->pin_attempts >= 5) {
        g_status.pending = false;
        g_status.pairing_pin[0] = '\0';
        g_pending_fd = -1;
        session->pairing_pin[0] = '\0';
        session->close_requested = true;
        reply = Message("rejected");
        cJSON_AddStringToObject(reply, "error", "too_many_attempts");
      } else {
        reply = WaitingForPin();
        cJSON_AddStringToObject(reply, "error", "invalid_pin");
      }
    } else if (std::strcmp(type, "authenticate") == 0 &&
               session->authenticating) {
      const size_t index = CredentialIndex(session->credential_id);
      char proof[65] = {};
      session->authenticating = false;
      if (index == g_preferences.count ||
          !MakeProof(
              *session, g_preferences.clients[index].token, "client", proof) ||
          !SameProof(proof, StringField(input, "proof"))) {
        reply = Message("authorization_revoked");
        rejected = true;
      } else if (session->automatic &&
                 PausedApp(session->credential_id) != nullptr) {
        reply = Message("disconnected");
        rejected = true;
      } else {
        if (g_active_fd >= 0 && g_active_fd != fd) {
          auto* old_session = FindSession(g_active_fd);
          if (old_session != nullptr &&
              std::strcmp(old_session->credential_id, session->credential_id) ==
                  0) {
            const int old_fd = g_active_fd;
            ResetSession(*old_session);
            httpd_sess_trigger_close(request->handle, old_fd);
          }
        }
        AuthenticateSavedApp(*session, g_preferences.clients[index]);
        SelectCandidate();
        if (fd == g_active_fd) {
          reply = AppReadyMessage(*session, index);
          ready_reply = true;
        } else {
          reply = Message("queued");
        }
      }
    } else if (std::strcmp(type, "poll") == 0 &&
               (fd == g_pending_fd || session->authenticated)) {
      SelectCandidate();
      if (fd == g_active_fd) {
        const size_t index = CredentialIndex(session->credential_id);
        if (index == g_preferences.count) {
          cJSON_Delete(input);
          return ESP_FAIL;
        }
        reply = AppReadyMessage(*session, index);
        if (reply == nullptr) {
          cJSON_Delete(input);
          return ESP_ERR_NO_MEM;
        }
        ready_reply = true;
      } else if (g_active_fd >= 0) {
        reply = Message("busy");
        rejected = true;
      } else {
        reply = fd == g_pending_fd ? WaitingForPin() : Message("queued");
      }
    } else if (std::strcmp(type, "ping") == 0 && fd == g_active_fd &&
               g_status.connected) {
      reply = Message("pong");
      AddDeviceInfo(reply, fd);
      AddControlState(reply);
    } else if (std::strcmp(type, "state.get") == 0 && fd == g_active_fd &&
               g_status.connected) {
      reply = Message("state");
      AddDeviceInfo(reply, fd);
      AddControlState(reply);
    } else if ((std::strcmp(type, "device.control") == 0 ||
                std::strcmp(type, "control.set") == 0 ||
                std::strcmp(type, "control.poll") == 0) &&
               fd == g_active_fd && g_status.connected) {
      const bool open_page = std::strcmp(type, "device.control") == 0;
      const cJSON* id = cJSON_GetObjectItemCaseSensitive(input, "requestId");
      const bool valid_id = cJSON_IsNumber(id) && id->valuedouble >= 1 &&
                            id->valuedouble <= INT32_MAX &&
                            id->valuedouble == id->valueint;
      int request_id = valid_id ? id->valueint : 0;
      if (!open_page && !valid_id) {
        cJSON_Delete(input);
        return ESP_FAIL;
      }
      if (open_page && id == nullptr && session->control.request_id < INT32_MAX)
        request_id = session->control.request_id + 1;
      DeviceControlCommand command;
      command.session_id = session->session_id;
      command.request_id = request_id;
      const char* error = nullptr;
      if (open_page && !ParseOpenPageCommand(input, buffer, frame.len, &command)) {
        error = "invalid_value";
      } else if (request_id == 0) {
        error = "invalid_request";
      } else if ((open_page || std::strcmp(type, "control.set") == 0) &&
                 request_id != session->control.request_id) {
        if (session->control_pending || session->control_executing) {
          error = "busy";
        } else if (request_id <= session->control.request_id) {
          error = "stale_request";
        } else if (!open_page && !ParseControlCommand(input, &command)) {
          error = "invalid_or_unsupported";
        } else {
          session->control = command;
          session->control_pending = true;
          session->control_completed = false;
          session->control_until = NowMs() + 5000;
          session->control_error[0] = '\0';
        }
      } else if (request_id != session->control.request_id ||
                 (open_page && (session->control.field != DeviceControlField::kOpenPage ||
                                std::strcmp(session->control.text, command.text) != 0))) {
        error = "unknown_request";
      }
      const bool completed = error != nullptr || session->control_completed;
      reply = Message(open_page ? "device.control.ack"
                                : completed ? "control.result" : "control.queued");
      if (valid_id || (request_id != 0 && error == nullptr))
        cJSON_AddNumberToObject(reply, "requestId", request_id);
      if (open_page && !completed) {
        cJSON_AddBoolToObject(reply, "ok", true);
        cJSON_AddBoolToObject(reply, "queued", true);
      }
      if (completed) {
        if (error == nullptr) error = session->control_error;
        cJSON_AddBoolToObject(reply, "ok", error[0] == '\0');
        cJSON_AddStringToObject(reply, "error", error);
        AddControlState(reply);
      }
    } else if (std::strncmp(type, "agent.chat.", 11) == 0 &&
               fd == g_active_fd && g_status.connected) {
      if (std::strcmp(type, "agent.chat.begin") == 0) {
        BeginAgentChat(StringField(input, "scope"), StringField(input, "title"),
            cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(input, "canSend")));
      } else if (std::strcmp(type, "agent.chat.entry") == 0) {
        AppendAgentChatMessage(
            cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(input, "outgoing")),
            StringField(input, "text"), StringField(input, "error"));
      } else if (std::strcmp(type, "agent.chat.end") == 0) {
        PublishAgentChat();
      } else if (std::strcmp(type, "agent.chat.result") == 0) {
        const auto* id = cJSON_GetObjectItemCaseSensitive(input, "requestId");
        if (cJSON_IsNumber(id) && id->valueint > 0) {
          SetAgentChatSendResult(static_cast<uint32_t>(id->valueint),
              cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(input, "ok")));
        }
      }
    } else if (std::strcmp(type, "cast.start") == 0 && fd == g_active_fd &&
               g_status.connected) {
      reply = Message("cast.started");
      if (!ScreenCastManager::IsSupportedOnCurrentDevice()) {
        cJSON_AddBoolToObject(reply, "ok", false);
        cJSON_AddStringToObject(reply, "error", "unsupported");
      } else {
        const cJSON* rot_item =
            cJSON_GetObjectItemCaseSensitive(input, "rotation");
        int target_rot = 90;
        if (cJSON_IsNumber(rot_item)) {
          const int v = rot_item->valueint;
          if (v == 0 || v == 90 || v == 180 || v == 270) target_rot = v;
        }
        const bool landscape = (target_rot == 90 || target_rot == 270);
        const int screen_w = landscape ? 1232 : 568;
        const int screen_h = landscape ? 568 : 1232;
        uint16_t port = 0;
        char token[33] = {};
        const bool ok = ScreenCastManager::Instance().Start(
            screen_w, screen_h, target_rot, &port, token, sizeof(token));
        cJSON_AddBoolToObject(reply, "ok", ok);
        if (ok) {
          cJSON_AddNumberToObject(reply, "port", port);
          cJSON_AddStringToObject(reply, "token", token);
          cJSON_AddNumberToObject(reply, "screenWidth", screen_w);
          cJSON_AddNumberToObject(reply, "screenHeight", screen_h);
          cJSON_AddNumberToObject(reply, "rotation", target_rot);
          cJSON_AddStringToObject(reply, "codec", "mjpeg");
        } else {
          cJSON_AddStringToObject(reply, "error", "start_failed");
        }
      }
    } else if (std::strcmp(type, "cast.config") == 0 && fd == g_active_fd &&
               g_status.connected) {
      reply = Message("cast.config.ack");
      if (!ScreenCastManager::IsSupportedOnCurrentDevice()) {
        cJSON_AddBoolToObject(reply, "ok", false);
      } else {
        const cJSON* rot_item =
            cJSON_GetObjectItemCaseSensitive(input, "rotation");
        if (cJSON_IsNumber(rot_item)) {
          const int v = rot_item->valueint;
          const int target_rot =
              (v == 0 || v == 90 || v == 180 || v == 270) ? v : 90;
          const bool landscape = (target_rot == 90 || target_rot == 270);
          ScreenCastManager::Instance().SetRotation(target_rot);
          cJSON_AddNumberToObject(reply, "rotation", target_rot);
          cJSON_AddNumberToObject(reply, "screenWidth", landscape ? 1232 : 568);
          cJSON_AddNumberToObject(reply, "screenHeight",
                                  landscape ? 568 : 1232);
        }
        cJSON_AddBoolToObject(reply, "ok", true);
      }
    } else if (std::strcmp(type, "cast.stop") == 0 && fd == g_active_fd &&
               g_status.connected) {
      ScreenCastManager::Instance().Stop(false, false);
      reply = Message("cast.stopped");
      cJSON_AddBoolToObject(reply, "ok", true);
      cJSON_AddBoolToObject(reply, "castViewOpen",
                            ScreenCastManager::Instance().GetStatus().view_open);
    } else if (std::strcmp(type, "voice.session.start") == 0 &&
               fd == g_active_fd && g_status.connected) {
      const cJSON* agent_name =
          cJSON_GetObjectItemCaseSensitive(input, "agentName");
      const cJSON* state = cJSON_GetObjectItemCaseSensitive(input, "state");
      const char* err = VoiceBridge::Instance().StartSession(
          cJSON_IsString(agent_name) ? agent_name->valuestring : nullptr,
          cJSON_IsString(state) ? state->valuestring : nullptr);
      reply = Message("voice.session.ack");
      cJSON_AddBoolToObject(reply, "ok", err == nullptr);
      if (err != nullptr) cJSON_AddStringToObject(reply, "error", err);
    } else if (std::strcmp(type, "voice.session.stop") == 0 &&
               fd == g_active_fd && g_status.connected) {
      VoiceBridge::Instance().StopSession();
      reply = Message("voice.session.ack");
      cJSON_AddBoolToObject(reply, "ok", true);
    } else if (std::strcmp(type, "voice.state") == 0 && fd == g_active_fd &&
               g_status.connected) {
      const cJSON* state = cJSON_GetObjectItemCaseSensitive(input, "state");
      const cJSON* agent_name =
          cJSON_GetObjectItemCaseSensitive(input, "agentName");
      const cJSON* subtitle =
          cJSON_GetObjectItemCaseSensitive(input, "subtitle");
      const cJSON* mic_mode = cJSON_GetObjectItemCaseSensitive(input, "micMode");
      VoiceBridge::Instance().UpdateState(
          cJSON_IsString(state) ? state->valuestring : nullptr,
          cJSON_IsString(agent_name) ? agent_name->valuestring : nullptr,
          cJSON_IsString(subtitle) ? subtitle->valuestring : nullptr,
          cJSON_IsString(mic_mode) ? mic_mode->valuestring : nullptr);
    } else {
      cJSON_Delete(input);
      return ESP_FAIL;
    }
    session->last_seen = NowMs();
    if (rejected) session->close_requested = true;
  }
  cJSON_Delete(input);
  const esp_err_t result =
      reply == nullptr ? ESP_OK : SendMessage(request, reply);
  if (result == ESP_OK && ready_reply) {
    std::lock_guard<std::mutex> lock(g_mutex);
    auto* session = FindSession(fd);
    if (session != nullptr && fd == g_active_fd && !session->close_requested) {
      MarkAppReady(*session, request->handle);
    }
  }
  return rejected ? ESP_FAIL : result;
}

/**
 * @brief 自动连接开启且空闲时响应合法的 UDP 发现请求
 * @param socket_fd 发现服务的 UDP 套接字
 */
void ReplyToDiscovery(int socket_fd) {
  char buffer[513] = {};
  sockaddr_in sender = {};
  socklen_t sender_size = sizeof(sender);
  const int size = recvfrom(socket_fd, buffer, sizeof(buffer) - 1, 0,
      reinterpret_cast<sockaddr*>(&sender), &sender_size);
  if (size <= 0) return;
  cJSON* input = cJSON_ParseWithLength(buffer, size);
  if (!cJSON_IsObject(input) || !IsVersionOne(input) ||
      std::strcmp(StringField(input, "type"), "lilygobox.discover") != 0) {
    cJSON_Delete(input);
    return;
  }
  const char* nonce = StringField(input, "nonce");
  if (std::strlen(nonce) < 8 || std::strlen(nonce) > 64) {
    cJSON_Delete(input);
    return;
  }
  cJSON* reply = nullptr;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_preferences.enabled) {
      reply = Message("lilygobox.device");
      AddDeviceInfo(reply);
      cJSON_AddStringToObject(reply, "nonce", nonce);
      cJSON_AddNumberToObject(reply, "port", kWebSocketPort);
      cJSON_AddStringToObject(reply, "transport", "wss");
      cJSON_AddStringToObject(
          reply, "link",
          IsUsbPeerAddress(sender.sin_addr.s_addr) ? "usb" : "wifi");
      cJSON_AddBoolToObject(reply, "paired", g_preferences.count != 0);
    }
  }
  cJSON_Delete(input);
  if (reply == nullptr) return;
  char* encoded = cJSON_PrintUnformatted(reply);
  cJSON_Delete(reply);
  if (encoded != nullptr) {
    sendto(socket_fd, encoded, std::strlen(encoded), 0,
        reinterpret_cast<sockaddr*>(&sender), sender_size);
    cJSON_free(encoded);
  }
}

/**
 * @brief 监视网络变化、维护发现服务并清理超时会话
 */
void ConnectionTask(void*) {
  httpd_handle_t server = nullptr;
  int discovery_socket = -1;
  uint32_t wifi_generation = 0;
  uint32_t wifi_address = 0;
  bool prev_usb_ready = false;
  int64_t last_firmware_status_ms = 0;
  while (true) {
    hal::WifiStatus wifi;
    const bool wifi_ready = g_wifi->ReadWifiStatus(&wifi) && wifi.got_ip;
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4) || \
    defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4_AIR) || \
    defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
    const bool usb_ready = hal::usb_ncm_device::IsAttached();
    const uint32_t usb_ip = hal::usb_ncm_device::IpAddress();
#else
    const bool usb_ready = false;
    const uint32_t usb_ip = 0;
#endif
    if (prev_usb_ready && !usb_ready && server != nullptr) {
      int stale_usb_fd = -1;
      {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_active_fd >= 0 && IsFdOnUsbSubnet(g_active_fd)) {
          stale_usb_fd = g_active_fd;
        }
      }
      if (stale_usb_fd >= 0) {
        // 拔掉 USB1 线时立即关闭僵死 USB 会话，让桌面端毫秒级回退 Wi-Fi 而不是等 15 秒心跳超时。
        httpd_sess_trigger_close(server, stale_usb_fd);
      }
    }
    prev_usb_ready = usb_ready;
    const bool network_ready = wifi_ready || usb_ready;
    const bool wifi_changed =
        wifi_ready &&
        (wifi_generation != wifi.connection_generation ||
         wifi_address != wifi.ip_address);
    if (server != nullptr && (!network_ready || (!usb_ready && wifi_changed))) {
      // 不持有状态锁等待 HTTP 服务停止，避免关闭回调死锁。
      httpd_ssl_stop(server);
      server = nullptr;
      if (discovery_socket >= 0) close(discovery_socket);
      discovery_socket = -1;
      std::lock_guard<std::mutex> lock(g_mutex);
      for (auto& session : g_sessions) ResetSession(session);
      LogMessage(LogLevel::kInfo, __FILE__, __LINE__,
          "Network changed; waiting to restore local service\n");
    }
    if (wifi_ready) {
      wifi_generation = wifi.connection_generation;
      wifi_address = wifi.ip_address;
    }
    if (network_ready && server == nullptr) {
      httpd_ssl_config_t tls = HTTPD_SSL_CONFIG_DEFAULT();
      auto& config = tls.httpd;
#if CONFIG_SPIRAM
      // HTTPS 的 10 KB 任务栈使用 PSRAM，保留内部连续内存供以太网和 SDIO DMA 使用。
      config.task_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
#endif
      tls.port_secure = kWebSocketPort;
      tls.tls_handshake_timeout_ms = 3000;
      config.ctrl_port = 18465;
      config.max_open_sockets = kSessionCapacity;
      // 保留当前会话，避免候选应用挤掉已连接应用；握手由服务任务串行处理。
      config.lru_purge_enable = false;
      config.recv_wait_timeout = 2;
      config.send_wait_timeout = 2;
      config.close_fn = SocketClosed;
      if (ConfigureConnectionTls(&tls)) {
        const esp_err_t result = httpd_ssl_start(&server, &tls);
        if (result == ESP_OK) {
          httpd_uri_t endpoint = {};
          endpoint.uri = "/api/v1/ws";
          endpoint.method = HTTP_GET;
          endpoint.handler = WebSocketHandler;
          endpoint.is_websocket = true;
          if (httpd_register_uri_handler(server, &endpoint) != ESP_OK) {
            httpd_ssl_stop(server);
            server = nullptr;
          } else {
            VoiceBridge::Instance().SetActionSender(QueueVoiceAction);
            ScreenCastManager::Instance().SetStoppedCallback(
                QueueCastStopped, nullptr);
            ScreenCastManager::Instance().SetReadyCallback(
                QueueCastReady, nullptr);
            ScreenCastManager::Instance().SetTouchCallback(
                QueueCastTouch, nullptr);
            httpd_uri_t audio_endpoint = {};
            audio_endpoint.uri = "/api/v1/audio";
            audio_endpoint.method = HTTP_GET;
            audio_endpoint.is_websocket = true;
            audio_endpoint.handler = [](httpd_req_t* req) -> esp_err_t {
              if (req->method == HTTP_GET) {
                std::lock_guard<std::mutex> lock(g_mutex);
                if (g_active_fd < 0 || !g_status.connected) return ESP_FAIL;
                VoiceBridge::Instance().AttachAudioSocket(
                    req->handle, httpd_req_to_sockfd(req));
                return ESP_OK;
              }
              httpd_ws_frame_t frame = {};
              if (httpd_ws_recv_frame(req, &frame, 0) != ESP_OK) {
                return ESP_FAIL;
              }
              if (frame.len == 0) return ESP_OK;
              if (frame.len > 4096) return ESP_FAIL;
              std::array<uint8_t, 4096> buf{};
              frame.payload = buf.data();
              if (httpd_ws_recv_frame(req, &frame, frame.len) != ESP_OK) {
                return ESP_FAIL;
              }
              if (frame.type == HTTPD_WS_TYPE_BINARY) {
                VoiceBridge::Instance().OnAudioBinaryFrame(
                    httpd_req_to_sockfd(req), buf.data(), frame.len);
              }
              return ESP_OK;
            };
            httpd_register_uri_handler(server, &audio_endpoint);
            httpd_uri_t snapshot_endpoint = {};
            snapshot_endpoint.uri = "/api/v1/camera/snapshot";
            snapshot_endpoint.method = HTTP_GET;
            snapshot_endpoint.is_websocket = false;
            snapshot_endpoint.handler = [](httpd_req_t* req) -> esp_err_t {
              hal::CameraProvider* camera = nullptr;
              bool connected = false;
              {
                std::lock_guard<std::mutex> lock(g_mutex);
                camera = g_camera;
                connected = g_status.connected && g_active_fd >= 0;
              }
              if (!connected) {
                httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Not connected");
                return ESP_OK;
              }
              if (camera == nullptr) {
                httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                    "Camera unavailable");
                return ESP_OK;
              }
              const TickType_t snap_start = xTaskGetTickCount();
              std::vector<uint8_t> jpeg;
              uint32_t width = 0;
              uint32_t height = 0;
              if (!CaptureCameraSnapshotJpeg(camera, &jpeg, &width, &height) ||
                  jpeg.empty()) {
                httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                    "Snapshot failed");
                return ESP_OK;
              }
              char width_hdr[16] = {};
              char height_hdr[16] = {};
              std::snprintf(width_hdr, sizeof(width_hdr), "%lu",
                            static_cast<unsigned long>(width));
              std::snprintf(height_hdr, sizeof(height_hdr), "%lu",
                            static_cast<unsigned long>(height));
              httpd_resp_set_type(req, "image/jpeg");
              httpd_resp_set_hdr(req, "X-Image-Width", width_hdr);
              httpd_resp_set_hdr(req, "X-Image-Height", height_hdr);
              httpd_resp_send(req, reinterpret_cast<const char*>(jpeg.data()),
                              static_cast<ssize_t>(jpeg.size()));
              LogMessage(LogLevel::kDebug, __FILE__, __LINE__,
                  "Camera snapshot %lux%lu jpeg=%zuB total=%lums\n",
                  static_cast<unsigned long>(width),
                  static_cast<unsigned long>(height), jpeg.size(),
                  static_cast<unsigned long>(
                      pdTICKS_TO_MS(xTaskGetTickCount() - snap_start)));
              return ESP_OK;
            };
            httpd_register_uri_handler(server, &snapshot_endpoint);
          }
        } else if (result == ESP_ERR_HTTPD_TASK) {
          // SDK 在任务创建失败时没有输出原因，仅补充这一条缺失的错误。
          LogMessage(LogLevel::kError, __FILE__, __LINE__,
              "HTTPS service task creation failed: %s (stack=%u bytes, caps=0x%X)\n",
              esp_err_to_name(result), static_cast<unsigned>(config.stack_size),
              static_cast<unsigned>(config.task_caps));
        }
      }
      if (server != nullptr) {
        discovery_socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        sockaddr_in address = {};
        address.sin_family = AF_INET;
        address.sin_port = htons(kDiscoveryPort);
        address.sin_addr.s_addr = htonl(INADDR_ANY);
        timeval timeout = {.tv_sec = 0, .tv_usec = 100000};
        if (discovery_socket < 0 ||
            setsockopt(discovery_socket, SOL_SOCKET, SO_RCVTIMEO, &timeout,
                sizeof(timeout)) != 0 ||
            bind(discovery_socket, reinterpret_cast<sockaddr*>(&address),
                sizeof(address)) != 0) {
          if (discovery_socket >= 0) close(discovery_socket);
          discovery_socket = -1;
          httpd_ssl_stop(server);
          server = nullptr;
        } else {
          if (wifi_ready) {
            wifi_generation = wifi.connection_generation;
            wifi_address = wifi.ip_address;
          }
          LogMessage(LogLevel::kInfo, __FILE__, __LINE__,
              "Local discovery and encrypted WebSocket ready (%s)\n",
              usb_ready && wifi_ready ? "USB+Wi-Fi"
                                      : (usb_ready ? "USB" : "Wi-Fi"));
        }
      }
    }
    int close_fds[kSessionCapacity];
    size_t close_count = 0;
    bool notify_disconnect = false;
    bool cancel_local_update = false;
    bool notify_pairing_ready = false;
    {
      std::lock_guard<std::mutex> lock(g_mutex);
      g_status.network_ready = network_ready;
      g_status.service_ready = server != nullptr && discovery_socket >= 0;
      const uint32_t display_ip =
          (usb_ready && (!wifi_ready || IsFdOnUsbSubnet(g_active_fd)))
              ? usb_ip
              : (wifi_ready ? wifi.ip_address : usb_ip);
      if (network_ready && display_ip != 0) {
        in_addr ip = {.s_addr = display_ip};
        inet_ntop(AF_INET, &ip, g_status.address, sizeof(g_status.address));
      } else {
        g_status.address[0] = '\0';
      }
      auto* pending = FindSession(g_pending_fd);
      if (pending != nullptr && pending->pin_verified) CompleteAppPairing(*pending);
      SelectCandidate();
      const auto* active = FindSession(g_active_fd);
      notify_pairing_ready = active != nullptr && active->new_pairing;
      for (auto& session : g_sessions) {
        if (session.fd >= 0 && session.authenticated && session.identity_pending) {
          session.identity_pending = false;
          const size_t index = CredentialIndex(session.credential_id);
          // 延迟期间授权可能已被删除或绑定，持锁重新检查后再保存。
          if (index < g_preferences.count &&
              g_preferences.clients[index].client_id[0] == '\0' &&
              ClientCredentialIndex(session.client_id) == g_preferences.count) {
            auto updated = g_preferences;
            std::snprintf(updated.clients[index].client_id,
                sizeof(updated.clients[index].client_id), "%s", session.client_id);
            if (UpdateConnectionPreferences(updated)) {
              g_preferences = updated;
            } else {
              LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
                  "Save app installation identity failed\n");
            }
          }
        }
        if (session.fd >= 0 && session.disconnect_requested &&
            !session.close_requested)
          notify_disconnect = true;
        if (session.fd >= 0 &&
            (session.close_requested ||
                (session.fd != g_pending_fd && NowMs() - session.last_seen > kHeartbeatMs) ||
                (!(session.fd == g_active_fd && g_status.connected) &&
                    NowMs() >= session.until))) {
          close_fds[close_count++] = session.fd;
          session.close_requested = true;
        }
      }
      if (g_local_update_session_id != 0) {
        bool owner_connected = false;
        for (const auto& session : g_sessions) {
          if (session.session_id == g_local_update_session_id &&
              session.fd >= 0 && session.fd == g_active_fd &&
              session.authenticated && g_status.connected &&
              !session.close_requested && !session.disconnect_requested &&
              NowMs() - session.last_seen <= kHeartbeatMs) {
            owner_connected = true;
            break;
          }
        }
        if (!FirmwareUpdateManager::Instance().IsLocalUpdateActive()) {
          g_local_update_session_id = 0;
        } else if (!owner_connected) {
          cancel_local_update = true;
        }
      }
    }
    /**
     * @brief 在连接状态锁外取消失联应用的更新，避免网络关闭和文件清理阻塞会话锁
     * @note 会话编号保留到更新结束，防止重连或套接字复用接管旧更新；安装阶段不取消
     */
    if (cancel_local_update) {
      FirmwareUpdateManager::Instance().CancelLocalUpdate();
    }
    if (notify_disconnect && server != nullptr)
      httpd_queue_work(server, SendRequestedDisconnects, server);
    if (notify_pairing_ready && server != nullptr)
      httpd_queue_work(server, SendPairingReady, server);
    for (size_t i = 0; i < close_count && server != nullptr; ++i)
      httpd_sess_trigger_close(server, close_fds[i]);
    if (discovery_socket >= 0) ReplyToDiscovery(discovery_socket);
    if (server != nullptr && NowMs() - last_firmware_status_ms >= 500) {
      httpd_queue_work(server, SendFirmwareUpdateStatus, server);
      last_firmware_status_ms = NowMs();
    }
    vTaskDelay(pdMS_TO_TICKS(server == nullptr ? 1000 : 100));
  }
}

}  // namespace

/**
 * @brief 启动局域网连接服务并恢复已保存的自动连接偏好
 * @param wifi 设备 Wi-Fi 状态接口
 * @return 服务任务创建成功返回 true
 */
bool InitializeAppConnection(hal::WifiProvider* wifi,
                             hal::DeviceInfoProvider* device_info,
                             hal::CameraProvider* camera) {
  hal::DeviceInfo info;
  if (device_info != nullptr && device_info->ReadDeviceInfo(&info) &&
      info.device_model_version != nullptr) {
    const char* model_version = info.device_model_version;
    if (model_version[0] == 'v') ++model_version;
    std::snprintf(g_model_version, sizeof(g_model_version), "%s",
                  model_version);
  }

  if (wifi == nullptr) return false;
  std::lock_guard<std::mutex> lock(g_mutex);
  g_camera = camera;
  if (g_initialized) return true;
  uint8_t mac[6] = {};
  if (esp_efuse_mac_get_default(mac) != ESP_OK) return false;
  std::snprintf(g_status.device_id, sizeof(g_status.device_id),
      "%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4],
      mac[5]);
  g_wifi = wifi;
  if (!ReadConnectionPreferences(&g_preferences)) return false;
  LogMessage(LogLevel::kInfo, __FILE__, __LINE__,
      "Device=%s auto-connect=%d paired=%d\n", g_status.device_id,
      g_preferences.enabled, g_preferences.count != 0);
  g_initialized = tasks::CreateInternal(ConnectionTask, "app_connection", 10240, nullptr,
                      3, nullptr) == pdPASS;
  return g_initialized;
}

/**
 * @brief 在状态锁保护下读取连接状态，供 UI 线程刷新
 * @return 包含网络、配对和会话状态的快照
 */
AppConnectionStatus ReadAppConnectionStatus() {
  std::lock_guard<std::mutex> lock(g_mutex);
  AppConnectionStatus status = g_status;
  if (const auto* pending = FindSession(g_pending_fd);
      status.pending && pending != nullptr && !pending->close_requested) {
    std::memcpy(status.pairing_pin, pending->pairing_pin, sizeof(status.pairing_pin));
  } else {
    status.pending = false;
  }
  status.auto_connect = g_preferences.enabled;
  status.paired = g_preferences.count != 0;
  status.discovering =
      status.service_ready && status.auto_connect && g_active_fd < 0;
  return status;
}

bool SendAgentChatText(uint32_t request_id, const char* scope,
                       const char* text) {
  if (scope == nullptr || text == nullptr || scope[0] == '\0' ||
      text[0] == '\0' || std::strlen(scope) >= sizeof(AgentChatInfo::scope) ||
      std::strlen(text) > kAgentChatTextBytes) {
    return false;
  }
  std::lock_guard<std::mutex> lock(g_mutex);
  const auto* session = FindSession(g_active_fd);
  if (g_active_server == nullptr || !g_status.connected || session == nullptr ||
      session->close_requested) {
    return false;
  }
  auto job = std::unique_ptr<AgentChatSendJob>(new (std::nothrow)
      AgentChatSendJob{.session_id = session->session_id,
                       .request_id = request_id, .scope = {}, .text = {}});
  if (job == nullptr) return false;
  std::strcpy(job->scope, scope);
  std::strcpy(job->text, text);
  if (httpd_queue_work(g_active_server, SendAgentChatOnServer, job.get()) !=
      ESP_OK) {
    return false;
  }
  job.release();
  return true;
}

/**
 * @brief 保存自动连接偏好，网络未就绪时等待；关闭时断开会话但保留授权
 * @param enabled 是否允许发现和建立连接
 * @return 配置持久化成功返回 true，保存失败返回 false
 */
bool SetAppAutoConnect(bool enabled) {
  std::lock_guard<std::mutex> lock(g_mutex);
  // 用户可先开启偏好；连接任务会在 WLAN 获得地址后自动启动发现服务。
  auto updated = g_preferences;
  updated.enabled = enabled;
  const bool saved = UpdateConnectionPreferences(updated);
  if (saved) {
    g_preferences = updated;
    if (enabled) std::memset(g_paused_apps, 0, sizeof(g_paused_apps));
    if (!enabled) {
      for (auto& session : g_sessions)
        if (session.fd >= 0) session.close_requested = true;
      g_status.pending = false;
    }
  }
  LogMessage(saved ? LogLevel::kInfo : LogLevel::kWarning, __FILE__, __LINE__,
      "Auto-connect=%d saved=%d\n", enabled, saved);
  if (enabled && !g_status.network_ready) {
    LogMessage(LogLevel::kInfo, __FILE__, __LINE__,
        "App auto-connect remains enabled; waiting for WLAN\n");
  }
  return saved;
}

bool RegisterBlePairedApp(const char* app_id, const char* app_name,
                          char (&pairing_token)[65]) {
  pairing_token[0] = '\0';
  if (!IsAppClientId(app_id) || app_name == nullptr || app_name[0] == '\0' ||
      std::strlen(app_name) >= sizeof(AppCredential::client_name)) return false;
  std::lock_guard<std::mutex> lock(g_mutex);
  AppCredential credential;
  if (!g_initialized || !SaveAppCredential(app_id, app_name, true, &credential))
    return false;
  std::memcpy(pairing_token, credential.token, sizeof(pairing_token));
  return true;
}

void CancelAppConnection(uint32_t request_id) {
  std::lock_guard<std::mutex> lock(g_mutex);
  auto* session = FindSession(g_pending_fd);
  if (!g_status.pending || g_status.request_id != request_id ||
      session == nullptr || NowMs() >= session->until ||
      session->close_requested)
    return;
  g_status.pending = false;
  g_pending_fd = -1;
  session->pairing_pin[0] = '\0';
  session->close_requested = true;
}

/**
 * @brief 返回有序应用名称与当前连接标记，密钥不会传到界面
 * @return 授权列表快照
 */
AuthorizedApps ReadAuthorizedApps() {
  std::lock_guard<std::mutex> lock(g_mutex);
  AuthorizedApps result;
  result.count = g_preferences.count;
  const auto* active = FindSession(g_active_fd);
  for (size_t i = 0; i < result.count; ++i) {
    const auto& source = g_preferences.clients[i];
    auto& target = result.clients[i];
    std::snprintf(target.id, sizeof(target.id), "%s", source.id);
    std::snprintf(target.name, sizeof(target.name), "%s", source.client_name);
    target.connected = active != nullptr && !active->close_requested &&
                       g_status.connected &&
                       std::strcmp(active->credential_id, source.id) == 0;
  }
  return result;
}

/**
 * @brief 调整指定应用的优先级并持久保存，不打断正在使用的会话
 * @param id 授权公开标识
 * @param position 目标位置，从零开始
 * @return 保存成功返回 true
 */
bool MoveAppCredential(const char* id, size_t position) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (id == nullptr) return false;
  const size_t from = CredentialIndex(id);
  if (from >= g_preferences.count || position >= g_preferences.count)
    return false;
  auto updated = g_preferences;
  const auto moving = updated.clients[from];
  if (from < position)
    for (size_t i = from; i < position; ++i)
      updated.clients[i] = updated.clients[i + 1];
  else
    for (size_t i = from; i > position; --i)
      updated.clients[i] = updated.clients[i - 1];
  updated.clients[position] = moving;
  if (!UpdateConnectionPreferences(updated)) return false;
  g_preferences = updated;
  LogMessage(LogLevel::kInfo, __FILE__, __LINE__, "App priority updated\n");
  return true;
}

/**
 * @brief 请求断开指定应用，保留凭证并禁止其后台立即重连
 * @param id 授权公开标识
 * @return 已提交请求返回 true
 */
bool DisconnectApp(const char* id) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (id == nullptr || CredentialIndex(id) >= g_preferences.count) return false;
  auto* session = FindSession(g_active_fd);
  if (session == nullptr || session->close_requested ||
      std::strcmp(session->credential_id, id) != 0)
    return false;
  if (PausedApp(id) == nullptr) {
    for (auto& paused : g_paused_apps) {
      if (paused[0] != '\0') continue;
      std::snprintf(paused, sizeof(paused), "%s", id);
      break;
    }
  }
  session->disconnect_requested = true;
  LogMessage(LogLevel::kInfo, __FILE__, __LINE__,
      "App manually disconnected; authorization retained\n");
  return true;
}

/**
 * @brief 持久删除指定授权后关闭其活动及候选连接，保存失败时保留连接
 * @param id 授权公开标识
 * @return 删除保存成功返回 true
 */
bool RemoveAppCredential(const char* id) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (id == nullptr) return false;
  const size_t index = CredentialIndex(id);
  if (index >= g_preferences.count) return false;
  char removed_id[65] = {};
  std::snprintf(removed_id, sizeof(removed_id), "%s", id);
  auto updated = g_preferences;
  for (size_t i = index + 1; i < updated.count; ++i)
    updated.clients[i - 1] = updated.clients[i];
  updated.clients[--updated.count] = {};
  if (!UpdateConnectionPreferences(updated)) return false;
  g_preferences = updated;
  if (auto* paused = PausedApp(removed_id)) paused[0] = '\0';
  for (auto& session : g_sessions)
    if (session.fd >= 0 && std::strcmp(session.credential_id, removed_id) == 0)
      session.close_requested = true;
  LogMessage(
      LogLevel::kInfo, __FILE__, __LINE__, "App authorization removed\n");
  return true;
}

bool TakeDeviceControlCommand(bool screen_task, DeviceControlCommand* command) {
  if (command == nullptr) return false;
  std::lock_guard<std::mutex> lock(g_mutex);
  auto* session = FindSession(g_active_fd);
  if (session == nullptr || !g_status.connected || !g_preferences.enabled ||
      session->close_requested || session->disconnect_requested ||
      !session->control_pending)
    return false;
  if (NowMs() > session->control_until) {
    session->control_pending = false;
    session->control_completed = true;
    std::snprintf(session->control_error, sizeof(session->control_error),
                  "expired");
    return false;
  }
  if (screen_task !=
      (session->control.field == DeviceControlField::kScreenEnabled ||
       session->control.field == DeviceControlField::kScreenUnlocked ||
       session->control.field == DeviceControlField::kOpenPage))
    return false;
  *command = session->control;
  session->control_pending = false;
  session->control_executing = true;
  return true;
}

void CompleteDeviceControlCommand(const DeviceControlCommand& command,
                                  const char* error) {
  std::lock_guard<std::mutex> lock(g_mutex);
  auto* session = FindSession(g_active_fd);
  if (session == nullptr || session->session_id != command.session_id ||
      session->control.request_id != command.request_id)
    return;
  session->control_executing = false;
  session->control_completed = true;
  std::snprintf(session->control_error, sizeof(session->control_error), "%s",
                error);
}

void PublishDeviceControlState(const DeviceControlState& state) {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_control_state = state;
}

}  // namespace lilygo_box::app
