#include "app/ble_provisioning.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include "app/app_connection.h"
#include "app/device_identity.h"
#include "app/storage/wifi_storage.h"
#include "app/wifi_manager.h"
#include "base/task.h"
#include "cJSON.h"
#include "esp_hosted.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif_ip_addr.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/semphr.h"
#include "hal/providers/device_info_provider.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

namespace lilygo_box::app {
namespace {

constexpr char kTag[] = "ble_provisioning";
constexpr size_t kMaxCommandBytes = 768;
constexpr size_t kMaxPendingCommands = 4;
constexpr int64_t kStartupTimeoutUs = 25 * 1000000;
constexpr int64_t kScanTimeoutUs = 30 * 1000000;
constexpr int64_t kConnectTimeoutUs = 30 * 1000000;
constexpr int64_t kCloseDelayUs = 2 * 1000000;
constexpr int64_t kApprovalTimeoutUs = 90 * 1000000;
constexpr int64_t kRejectDisconnectDelayUs = 200000;
constexpr int64_t kStartupRetryUs = 5 * 1000000;
constexpr uint32_t kActivePollMs = 80;
constexpr uint32_t kOfflinePollMs = 500;

constexpr ble_uuid128_t ProvisioningUuid(uint8_t number) {
  return BLE_UUID128_INIT(0x01, 0x00, 0x00, 0x58, 0x4f, 0x42, 0x4f, 0x47,
      0x59, 0x4c, 0x49, 0x4c, number, 0x00, 0x6c, 0x7a);
}

constexpr auto kServiceUuid = ProvisioningUuid(1);
constexpr auto kInfoUuid = ProvisioningUuid(2);
constexpr auto kCommandUuid = ProvisioningUuid(3);
constexpr auto kScanUuid = ProvisioningUuid(4);
constexpr auto kStatusUuid = ProvisioningUuid(5);

enum class CommandType { kScan, kConnect, kStatus, kPair, kInvalid };
enum class Operation { kIdle, kScanPending, kScan, kStream, kConnect, kClosing };
enum class Approval { kRequired, kWaiting, kApproved, kRejected, kDisconnecting };

struct Command {
  CommandType type = CommandType::kInvalid;
  std::string ssid;
  std::string password;
  std::string pin;
  std::string app_id;
  std::string app_name;
};

struct Window {
  bool wifi_start_requested = false;
  bool host_running = false;
  bool controller_initialized = false;
  bool controller_enabled = false;
  int64_t startup_deadline = 0;
  int64_t deadline = 0;
  Operation operation = Operation::kIdle;
  uint32_t wifi_generation = 0;
  uint32_t peer_session = 0;
  uint32_t connect_peer_session = 0;
  uint32_t scan_generation = 0;
  size_t scan_index = 0;
  int64_t next_scan_notification = 0;
  hal::WifiScanStatus scan;
  Command connect;
};

hal::WifiProvider* g_wifi = nullptr;
TaskHandle_t g_worker = nullptr;
StaticSemaphore_t g_host_stopped_storage;
SemaphoreHandle_t g_host_stopped = nullptr;
std::atomic<bool> g_auto_started{false};
std::atomic<bool> g_wifi_shutdown{false};
std::atomic<bool> g_active{false};
std::atomic<bool> g_approval_available{false};
std::atomic<bool> g_ready{false};
std::atomic<bool> g_host_error{false};
std::atomic<bool> g_device_name_changed{false};
std::mutex g_lifecycle_mutex;
std::mutex g_data_mutex;
Window g_window;
int64_t g_retry_at = 0;
bool g_wifi_was_stopped = false;
uint16_t g_peer = BLE_HS_CONN_HANDLE_NONE;
uint32_t g_next_session = 0;
uint32_t g_peer_session = 0;
Approval g_approval = Approval::kRequired;
int64_t g_approval_deadline = 0;
char g_approval_pin[7]{};
int g_pin_attempts = 0;
std::deque<Command> g_commands;
std::string g_rx;
std::string g_status = R"({"state":"idle"})";
std::string g_scan = R"({"type":"scan_done","count":0})";
std::string g_model;
std::string g_model_version;
char g_id[13];
char g_adv_name[kMaxDeviceNameLength + 1];
char g_fallback_name[sizeof(g_adv_name)];
uint16_t g_scan_handle = 0;
uint16_t g_status_handle = 0;
bool g_scan_subscribed = false;
bool g_status_subscribed = false;

using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;

Json NewJson() { return Json(cJSON_CreateObject(), cJSON_Delete); }

std::string Encode(const Json& json) {
  std::unique_ptr<char, decltype(&cJSON_free)> encoded(
      cJSON_PrintUnformatted(json.get()), cJSON_free);
  return encoded ? encoded.get() : "{}";
}

bool HasIp(const hal::WifiStatus& status) {
  return status.got_ip && status.ip_address != 0;
}

bool IsProvisioningActive() {
  return g_active.load() && !g_wifi_shutdown.load();
}

size_t ScanResponseNameLength(const char* name) {
  if (name == nullptr) return 0;
  const size_t length = std::strlen(name);
  size_t offset = 0;
  while (offset < length && offset < 29) {
    const unsigned char first = static_cast<unsigned char>(name[offset]);
    size_t codepoint_length = 1;
    if ((first & 0x80) == 0) {
      codepoint_length = 1;
    } else if ((first & 0xe0) == 0xc0) {
      codepoint_length = 2;
    } else if ((first & 0xf0) == 0xe0) {
      codepoint_length = 3;
    } else if ((first & 0xf8) == 0xf0) {
      codepoint_length = 4;
    } else {
      break;
    }
    if (offset + codepoint_length > length || offset + codepoint_length > 29) {
      break;
    }
    bool valid = true;
    for (size_t index = 1; index < codepoint_length; ++index) {
      const unsigned char continuation = static_cast<unsigned char>(
          name[offset + index]);
      if ((continuation & 0xc0) != 0x80) {
        valid = false;
        break;
      }
    }
    if (!valid) break;
    offset += codepoint_length;
  }
  return offset;
}

void CopyGapDeviceName(const char* name, char* output, size_t capacity) {
  if (output == nullptr || capacity == 0) return;
  const size_t max_length = capacity - 1;
  const size_t length = std::min(ScanResponseNameLength(name), max_length);
  std::memcpy(output, name, length);
  output[length] = '\0';
}

void UpdateConfiguredDeviceName() {
  char configured_name[sizeof(g_adv_name)] = {};
  CopyConfiguredDeviceName(configured_name, sizeof(configured_name));
  const char* name = configured_name[0] != '\0' ? configured_name : g_fallback_name;
  std::snprintf(g_adv_name, sizeof(g_adv_name), "%s", name);
  if (g_window.host_running) {
    char gap_name[CONFIG_BT_NIMBLE_GAP_DEVICE_NAME_MAX_LEN + 1] = {};
    CopyGapDeviceName(g_adv_name, gap_name, sizeof(gap_name));
    if (ble_svc_gap_device_name_set(gap_name) != 0) {
      g_host_error.store(true);
      return;
    }
    ble_hs_adv_fields response{};
    response.name = reinterpret_cast<const uint8_t*>(g_adv_name);
    response.name_len = ScanResponseNameLength(g_adv_name);
    response.name_is_complete = response.name_len == std::strlen(g_adv_name);
    if (ble_gap_adv_rsp_set_fields(&response) != 0) {
      g_host_error.store(true);
    }
  }
}

void ClearPeerLocked() {
  g_peer = BLE_HS_CONN_HANDLE_NONE;
  g_peer_session = 0;
  g_approval = Approval::kRequired;
  g_approval_deadline = 0;
  g_approval_pin[0] = '\0';
  g_pin_attempts = 0;
  g_rx.clear();
  g_commands.clear();
  g_scan_subscribed = g_status_subscribed = false;
  g_status = R"({"state":"idle"})";
  g_scan = R"({"type":"scan_done","count":0})";
}

std::string IpString(const hal::WifiStatus& status) {
  if (!HasIp(status)) return {};
  const esp_ip4_addr_t ip{status.ip_address};
  char text[16];
  std::snprintf(text, sizeof(text), IPSTR, IP2STR(&ip));
  return text;
}

std::string DeviceInfoJson() {
  hal::WifiStatus status;
  g_wifi->ReadWifiStatus(&status);
  char device_name[kMaxDeviceNameLength + 1];
  CopyConfiguredDeviceName(device_name, sizeof(device_name));
  const auto json = NewJson();
  cJSON_AddStringToObject(json.get(), "id", g_id);
  cJSON_AddStringToObject(json.get(), "name", device_name);
  cJSON_AddStringToObject(json.get(), "model", g_model.c_str());
  cJSON_AddStringToObject(json.get(), "modelVersion", g_model_version.c_str());
  cJSON_AddBoolToObject(json.get(), "wifiConnected", HasIp(status));
  cJSON_AddStringToObject(json.get(), "ssid", HasIp(status) ? status.ssid : "");
  cJSON_AddStringToObject(json.get(), "ip", IpString(status).c_str());
  return Encode(json);
}

Command DecodeCommand(const cJSON* json) {
  Command command;
  const char* type = cJSON_GetStringValue(
      cJSON_GetObjectItemCaseSensitive(json, "cmd"));
  if (type == nullptr) return command;
  if (std::strcmp(type, "scan") == 0) {
    command.type = CommandType::kScan;
  } else if (std::strcmp(type, "status") == 0) {
    command.type = CommandType::kStatus;
  } else if (std::strcmp(type, "pair") == 0) {
    command.type = CommandType::kPair;
    const char* pin = cJSON_GetStringValue(
        cJSON_GetObjectItemCaseSensitive(json, "pin"));
    if (pin != nullptr) command.pin = pin;
  } else if (std::strcmp(type, "connect") == 0) {
    const char* ssid = cJSON_GetStringValue(
        cJSON_GetObjectItemCaseSensitive(json, "ssid"));
    const char* password = cJSON_GetStringValue(
        cJSON_GetObjectItemCaseSensitive(json, "password"));
    const auto* app_id_field = cJSON_GetObjectItemCaseSensitive(json, "appId");
    const char* app_id = cJSON_GetStringValue(app_id_field);
    const auto* app_name_field = cJSON_GetObjectItemCaseSensitive(json, "appName");
    const char* app_name = cJSON_GetStringValue(app_name_field);
    if ((app_id_field != nullptr && !IsAppClientId(app_id)) ||
        (app_name_field != nullptr && (app_name == nullptr || app_name[0] == '\0' ||
            std::strlen(app_name) >= sizeof(AppCredential::client_name)))) {
      return command;
    }
    if (ssid != nullptr && ssid[0] != '\0' &&
        std::strlen(ssid) <= hal::kWifiSsidMaxLength && password != nullptr &&
        std::strlen(password) <= hal::kWifiPasswordMaxLength) {
      command.type = CommandType::kConnect;
      command.ssid = ssid;
      command.password = password;
      if (app_id != nullptr) {
        command.app_id = app_id;
        command.app_name = app_name != nullptr ? app_name : "LilygoBox app";
      }
    }
  }
  return command;
}

bool QueueCommand(const std::string& text, bool delimited) {
  if (text.find_first_not_of(" \t\r") == std::string::npos) return true;
  const Json json(cJSON_ParseWithOpts(text.c_str(), nullptr, true), cJSON_Delete);
  if (!json && !delimited) return false;
  if (g_commands.size() == kMaxPendingCommands) return false;
  g_commands.push_back(json ? DecodeCommand(json.get()) : Command{});
  return true;
}

int ReceiveCommand(uint16_t peer, os_mbuf* buffer) {
  std::lock_guard<std::mutex> lock(g_data_mutex);
  if (peer != g_peer || g_approval == Approval::kRejected ||
      g_approval == Approval::kDisconnecting) {
    return BLE_ATT_ERR_UNLIKELY;
  }
  const size_t size = OS_MBUF_PKTLEN(buffer);
  if (size > kMaxCommandBytes - g_rx.size()) {
    g_rx.clear();
    return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
  }
  std::string bytes(size, '\0');
  if (ble_hs_mbuf_to_flat(buffer, bytes.data(), size, nullptr) != 0 ||
      bytes.find('\0') != std::string::npos) {
    g_rx.clear();
    return BLE_ATT_ERR_UNLIKELY;
  }
  g_rx += bytes;
  if (g_commands.size() < kMaxPendingCommands && QueueCommand(g_rx, false)) {
    g_rx.clear();
    return 0;
  }
  size_t newline;
  while ((newline = g_rx.find('\n')) != std::string::npos) {
    const bool queued = QueueCommand(g_rx.substr(0, newline), true);
    g_rx.erase(0, newline + 1);
    if (!queued) {
      g_rx.clear();
      return BLE_ATT_ERR_INSUFFICIENT_RES;
    }
  }
  if (g_commands.size() == kMaxPendingCommands && !g_rx.empty()) {
    g_rx.clear();
    return BLE_ATT_ERR_INSUFFICIENT_RES;
  }
  if (QueueCommand(g_rx, false)) g_rx.clear();
  return 0;
}

int GattAccess(uint16_t peer, uint16_t, ble_gatt_access_ctxt* context, void*) {
  if (!IsProvisioningActive()) return BLE_ATT_ERR_UNLIKELY;
  const auto* uuid = context->chr->uuid;
  if (context->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
    return ReceiveCommand(peer, context->om);
  }
  std::string value;
  if (ble_uuid_cmp(uuid, &kInfoUuid.u) == 0) {
    value = DeviceInfoJson();
  } else {
    std::lock_guard<std::mutex> lock(g_data_mutex);
    if (peer != g_peer) return BLE_ATT_ERR_UNLIKELY;
    value = ble_uuid_cmp(uuid, &kScanUuid.u) == 0 ? g_scan : g_status;
  }
  return os_mbuf_append(context->om, value.data(), value.size()) == 0
             ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

constexpr ble_gatt_chr_def Characteristic(const ble_uuid128_t& uuid,
    ble_gatt_chr_flags flags, uint16_t* handle = nullptr) {
  ble_gatt_chr_def characteristic{};
  characteristic.uuid = &uuid.u;
  characteristic.access_cb = GattAccess;
  characteristic.flags = flags;
  characteristic.val_handle = handle;
  return characteristic;
}

constexpr ble_gatt_chr_def kCharacteristics[] = {
    Characteristic(kInfoUuid, BLE_GATT_CHR_F_READ),
    Characteristic(kCommandUuid, BLE_GATT_CHR_F_WRITE |
        BLE_GATT_CHR_F_WRITE_NO_RSP),
    Characteristic(kScanUuid, BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY,
        &g_scan_handle),
    Characteristic(kStatusUuid, BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY,
        &g_status_handle),
    {},
};

const ble_gatt_svc_def kServices[] = {
    {.type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &kServiceUuid.u,
        .includes = nullptr, .characteristics = kCharacteristics},
    {},
};

int Advertise();

int GapEvent(ble_gap_event* event, void*) {
  switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
      if (event->connect.status == 0) {
        std::lock_guard<std::mutex> lock(g_data_mutex);
        if (++g_next_session == 0) ++g_next_session;
        g_peer_session = g_next_session;
        g_peer = event->connect.conn_handle;
        break;
      }
      if (Advertise() != 0) g_host_error.store(true);
      break;
    case BLE_GAP_EVENT_DISCONNECT: {
      {
        std::lock_guard<std::mutex> lock(g_data_mutex);
        ClearPeerLocked();
      }
      if (Advertise() != 0) g_host_error.store(true);
      break;
    }
    case BLE_GAP_EVENT_SUBSCRIBE: {
      std::lock_guard<std::mutex> lock(g_data_mutex);
      if (event->subscribe.attr_handle == g_scan_handle) {
        g_scan_subscribed = event->subscribe.cur_notify;
      } else if (event->subscribe.attr_handle == g_status_handle) {
        g_status_subscribed = event->subscribe.cur_notify;
      }
      break;
    }
    default:
      break;
  }
  return 0;
}

int Advertise() {
  if (!IsProvisioningActive()) return 0;
  uint8_t address_type = 0;
  int result = ble_hs_id_infer_auto(0, &address_type);
  if (result != 0) return result;
  ble_hs_adv_fields fields{};
  fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
  fields.uuids128 = &kServiceUuid;
  fields.num_uuids128 = 1;
  fields.uuids128_is_complete = 1;
  result = ble_gap_adv_set_fields(&fields);
  if (result != 0) return result;
  ble_hs_adv_fields response{};
  response.name = reinterpret_cast<const uint8_t*>(g_adv_name);
  response.name_len = ScanResponseNameLength(g_adv_name);
  response.name_is_complete = response.name_len == std::strlen(g_adv_name);
  result = ble_gap_adv_rsp_set_fields(&response);
  if (result != 0) return result;
  ble_gap_adv_params params{};
  params.conn_mode = BLE_GAP_CONN_MODE_UND;
  params.disc_mode = BLE_GAP_DISC_MODE_GEN;
  return ble_gap_adv_start(address_type, nullptr, BLE_HS_FOREVER, &params,
      GapEvent, nullptr);
}

void OnHostSync() {
  const int result = ble_hs_util_ensure_addr(0);
  if (result != 0 || Advertise() != 0) {
    g_host_error.store(true);
  } else {
    g_ready.store(true);
  }
}

void HostTask(void*) {
  nimble_port_run();
  xSemaphoreGive(g_host_stopped);
  vTaskDelete(nullptr);
}

bool StartHost() {
  if (esp_hosted_bt_controller_init() != ESP_OK) return false;
  g_window.controller_initialized = true;
  if (esp_hosted_bt_controller_enable() != ESP_OK) return false;
  g_window.controller_enabled = true;
  if (nimble_port_init() != ESP_OK) return false;
  ble_hs_cfg.sync_cb = OnHostSync;
  ble_hs_cfg.reset_cb = [](int) { g_host_error.store(true); };
  ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
  ble_hs_cfg.sm_bonding = 0;
  ble_svc_gap_init();
  ble_svc_gatt_init();
  char gap_name[CONFIG_BT_NIMBLE_GAP_DEVICE_NAME_MAX_LEN + 1] = {};
  CopyGapDeviceName(g_adv_name, gap_name, sizeof(gap_name));
  if (ble_att_set_preferred_mtu(512) != 0 ||
      ble_svc_gap_device_name_set(gap_name) != 0 ||
      ble_gatts_count_cfg(kServices) != 0 || ble_gatts_add_svcs(kServices) != 0 ||
      tasks::CreateInternal(HostTask, "ble_prov_host", 4096, nullptr, 5,
          nullptr) != pdPASS) {
    nimble_port_deinit();
    return false;
  }
  g_window.host_running = true;
  return true;
}

void CloseWindow() {
  if (g_window.host_running) {
    if (nimble_port_stop() != 0) {
      ESP_LOGW(kTag, "Could not stop NimBLE host");
      g_host_error.store(true);
      return;
    }
    xSemaphoreTake(g_host_stopped, portMAX_DELAY);
  }
  if (g_window.controller_enabled &&
      esp_hosted_bt_controller_disable() != ESP_OK) {
    ESP_LOGW(kTag, "Could not disable Hosted Bluetooth controller");
  }
  if (g_window.controller_initialized &&
      esp_hosted_bt_controller_deinit(false) != ESP_OK) {
    ESP_LOGW(kTag, "Could not deinitialize Hosted Bluetooth controller");
  }
  if (g_window.host_running && nimble_port_deinit() != ESP_OK) {
    ESP_LOGW(kTag, "Could not deinitialize NimBLE host");
  }
  if (g_window.operation == Operation::kConnect) {
    g_wifi->CancelWifiConnection();
  }
  g_window = {};
  g_ready.store(false);
  g_host_error.store(false);
  std::lock_guard<std::mutex> lock(g_data_mutex);
  ClearPeerLocked();
}

void Notify(uint16_t handle, const std::string& value, uint32_t session) {
  uint16_t peer;
  {
    std::lock_guard<std::mutex> lock(g_data_mutex);
    if (session != g_peer_session ||
        !(handle == g_scan_handle
                ? g_scan_subscribed && g_approval == Approval::kApproved
                : g_status_subscribed)) {
      return;
    }
    peer = g_peer;
  }
  const uint16_t mtu = ble_att_mtu(peer);
  if (mtu <= 3) return;
  const size_t payload_size = mtu - 3;
  const auto wire_value = value.size() > payload_size ? value + '\n' : value;
  for (size_t offset = 0; offset < wire_value.size(); offset += payload_size) {
    auto* buffer = ble_hs_mbuf_from_flat(wire_value.data() + offset,
        std::min(payload_size, wire_value.size() - offset));
    if (buffer == nullptr || ble_gatts_notify_custom(peer, handle, buffer) != 0) {
      return;
    }
  }
}

void PublishStatus(const char* state, const char* ssid = nullptr,
    const char* ip = nullptr, const char* error = nullptr,
    const char* pairing_token = nullptr) {
  const auto json = NewJson();
  cJSON_AddStringToObject(json.get(), "state", state);
  if (ssid != nullptr) cJSON_AddStringToObject(json.get(), "ssid", ssid);
  if (ip != nullptr) cJSON_AddStringToObject(json.get(), "ip", ip);
  if (error != nullptr) cJSON_AddStringToObject(json.get(), "error", error);
  if (pairing_token != nullptr && pairing_token[0] != '\0') {
    cJSON_AddStringToObject(json.get(), "pairingToken", pairing_token);
    cJSON_AddStringToObject(json.get(), "deviceId", g_id);
  }
  const std::string value = Encode(json);
  {
    std::lock_guard<std::mutex> lock(g_data_mutex);
    if (g_window.peer_session != g_peer_session) return;
    g_status = value;
  }
  Notify(g_status_handle, value, g_window.peer_session);
}

void PublishScanSummary(const char* type, size_t count) {
  const auto json = NewJson();
  cJSON_AddStringToObject(json.get(), "type", type);
  cJSON_AddNumberToObject(json.get(), "count", count);
  const std::string value = Encode(json);
  {
    std::lock_guard<std::mutex> lock(g_data_mutex);
    if (g_window.peer_session != g_peer_session) return;
    g_scan = value;
  }
  if (std::strcmp(type, "scanning") != 0) {
    Notify(g_scan_handle, value, g_window.peer_session);
  }
}

void FinishScan(const char* error) {
  PublishScanSummary("scan_done",
      error == nullptr ? g_window.scan.network_count : 0);
  PublishStatus(error == nullptr ? "idle" : "failed", nullptr, nullptr, error);
  g_window.operation = Operation::kIdle;
}

void PollPeer(int64_t now, const hal::WifiStatus& wifi) {
  bool peer_changed = false;
  bool rejected = false;
  uint16_t disconnect_peer = BLE_HS_CONN_HANDLE_NONE;
  {
    std::lock_guard<std::mutex> lock(g_data_mutex);
    peer_changed = g_window.peer_session != g_peer_session;
    g_window.peer_session = g_peer_session;
    if (g_approval == Approval::kRejected ||
        (g_approval == Approval::kWaiting && now >= g_approval_deadline)) {
      rejected = true;
      g_approval_pin[0] = '\0';
      g_pin_attempts = 0;
      g_approval = Approval::kDisconnecting;
      g_approval_deadline = now + kRejectDisconnectDelayUs;
      g_commands.clear();
      g_rx.clear();
    } else if (g_approval == Approval::kDisconnecting &&
               now >= g_approval_deadline) {
      disconnect_peer = g_peer;
    }
  }
  if (peer_changed) {
    SetWifiAutoConnectPaused(false);
  }
  if (peer_changed && g_window.operation != Operation::kClosing &&
      !(g_window.operation == Operation::kConnect && HasIp(wifi))) {
    if (g_window.operation == Operation::kConnect) {
      g_wifi->CancelWifiConnection();
      g_window.connect = {};
    }
    g_window.operation = Operation::kIdle;
  }
  if (rejected) PublishStatus("failed", nullptr, nullptr, "rejected");
  if (disconnect_peer != BLE_HS_CONN_HANDLE_NONE) {
    ble_gap_terminate(disconnect_peer, BLE_ERR_REM_USER_CONN_TERM);
  }
}

void ProcessCommand(int64_t now, const hal::WifiStatus& wifi) {
  Command command;
  std::string status;
  bool request_approval = false;
  bool approval_pending = false;
  {
    std::lock_guard<std::mutex> lock(g_data_mutex);
    if (g_window.peer_session != g_peer_session || g_peer_session == 0 ||
        g_approval == Approval::kRejected ||
        g_approval == Approval::kDisconnecting) {
      return;
    }
    approval_pending = g_approval == Approval::kWaiting;
    const auto next = g_window.operation == Operation::kIdle && !approval_pending
        ? g_commands.begin()
        : std::find_if(g_commands.begin(), g_commands.end(),
              [approval_pending](const Command& pending) {
                return pending.type == CommandType::kStatus ||
                    (approval_pending && pending.type == CommandType::kPair);
              });
    if (next == g_commands.end()) return;
    if (g_approval == Approval::kRequired &&
        (next->type == CommandType::kScan || next->type == CommandType::kConnect)) {
      g_approval = Approval::kWaiting;
      g_approval_deadline = now + kApprovalTimeoutUs;
      std::snprintf(g_approval_pin, sizeof(g_approval_pin), "%06u",
          static_cast<unsigned>(esp_random() % 1000000));
      g_pin_attempts = 0;
      request_approval = true;
    } else {
      command = std::move(*next);
      g_commands.erase(next);
      status = g_status;
    }
  }
  if (request_approval) {
    PublishStatus("awaiting_approval");
    return;
  }
  switch (command.type) {
    case CommandType::kPair: {
      bool invalid_pin = false;
      {
        std::lock_guard<std::mutex> lock(g_data_mutex);
        if (g_window.peer_session != g_peer_session ||
            g_approval != Approval::kWaiting ||
            esp_timer_get_time() >= g_approval_deadline) {
          break;
        }
        if (command.pin == g_approval_pin) {
          g_approval = Approval::kApproved;
          SetWifiAutoConnectPaused(true);
        } else if (++g_pin_attempts >= 5) {
          g_approval = Approval::kRejected;
        } else {
          invalid_pin = true;
        }
        if (g_approval != Approval::kWaiting) {
          g_approval_pin[0] = '\0';
          g_pin_attempts = 0;
        }
      }
      if (invalid_pin) {
        PublishStatus("awaiting_approval", nullptr, nullptr, "invalid_pin");
      } else {
        xTaskNotifyGive(g_worker);
      }
      break;
    }
    case CommandType::kStatus:
      if (!approval_pending && g_window.operation == Operation::kIdle &&
          HasIp(wifi)) {
        PublishStatus("connected", wifi.ssid, IpString(wifi).c_str());
      } else {
        Notify(g_status_handle, status, g_window.peer_session);
      }
      break;
    case CommandType::kScan:
      SetWifiAutoConnectPaused(true);
      if (wifi.time_test_running) {
        FinishScan("scan_unavailable");
      } else if (!wifi.connect_task_running &&
                 BeginWifiScan(g_wifi, &g_window.scan_generation)) {
        PublishScanSummary("scanning", 0);
        PublishStatus("scanning");
        g_window.operation = Operation::kScan;
        g_window.deadline = now + kScanTimeoutUs;
      } else {
        if (wifi.connect_task_running) {
          g_wifi->CancelWifiConnection();
        }
        PublishScanSummary("scanning", 0);
        PublishStatus("scanning");
        g_window.operation = Operation::kScanPending;
        g_window.deadline = now + 3000000;
      }
      break;
    case CommandType::kConnect:
      PublishStatus("connecting", command.ssid.c_str());
      if (wifi.time_test_running ||
          !g_wifi->ConnectWifi(command.ssid.c_str(), command.password.c_str())) {
        PublishStatus("failed", command.ssid.c_str(), nullptr,
            "connect_unavailable");
      } else {
        g_window.connect = std::move(command);
        g_window.connect_peer_session = g_window.peer_session;
        g_window.wifi_generation = wifi.connection_generation;
        g_window.operation = Operation::kConnect;
        g_window.deadline = now + kConnectTimeoutUs;
      }
      break;
    case CommandType::kInvalid:
      PublishStatus("failed", nullptr, nullptr, "invalid_command");
      break;
  }
}

void PollWindow(int64_t now, const hal::WifiStatus& wifi) {
  PollPeer(now, wifi);
  if (g_window.operation == Operation::kClosing && !HasIp(wifi)) {
    g_window.operation = Operation::kIdle;
  }
  const bool connect_completed = g_window.operation == Operation::kConnect &&
      HasIp(wifi) && wifi.connection_generation != g_window.wifi_generation;
  if ((g_window.operation == Operation::kIdle && HasIp(wifi)) ||
      connect_completed) {
    const char* error = nullptr;
    const bool provisioned = g_window.operation == Operation::kConnect &&
        wifi.connection_generation != g_window.wifi_generation &&
        g_window.connect.ssid == wifi.ssid;
    if (provisioned && !SaveProvisionedWifiNetwork(g_window.connect.ssid.c_str(),
          g_window.connect.password.c_str(), wifi)) {
      error = "save_failed";
    }
    bool approval_in_progress;
    bool register_app;
    {
      std::lock_guard<std::mutex> lock(g_data_mutex);
      approval_in_progress = g_approval == Approval::kWaiting ||
          g_approval == Approval::kRejected ||
          g_approval == Approval::kDisconnecting;
      register_app = provisioned && error == nullptr &&
          !g_window.connect.app_id.empty() && g_approval == Approval::kApproved &&
          g_window.connect_peer_session == g_peer_session;
    }
    char pairing_token[65] = {};
    if (register_app && !RegisterBlePairedApp(g_window.connect.app_id.c_str(),
          g_window.connect.app_name.c_str(), pairing_token)) {
      error = "app_pairing_failed";
    }
    g_window.connect = {};
    if (!approval_in_progress) {
      PublishStatus("connected", wifi.ssid, IpString(wifi).c_str(),
          error, pairing_token);
    }
    g_window.operation = Operation::kClosing;
    g_window.deadline = esp_timer_get_time() + kCloseDelayUs;
  }

  switch (g_window.operation) {
    case Operation::kScanPending:
      if (!wifi.connect_task_running &&
          BeginWifiScan(g_wifi, &g_window.scan_generation)) {
        g_window.operation = Operation::kScan;
        g_window.deadline = now + kScanTimeoutUs;
      } else if (now >= g_window.deadline) {
        FinishScan("scan_unavailable");
      }
      break;
    case Operation::kScan:
      if (g_wifi->ReadWifiScanStatus(&g_window.scan) &&
          !g_window.scan.scan_running &&
          g_window.scan.generation != g_window.scan_generation) {
        if (g_window.scan.scan_failed) {
          FinishScan("scan_failed");
        } else {
          g_window.scan_index = 0;
          g_window.next_scan_notification = now;
          g_window.operation = Operation::kStream;
        }
      } else if (now >= g_window.deadline) {
        FinishScan("scan_timeout");
      }
      break;
    case Operation::kStream:
      if (g_window.scan_index == g_window.scan.network_count) {
        FinishScan(nullptr);
      } else if (now >= g_window.next_scan_notification) {
        const auto& ap = g_window.scan.networks[g_window.scan_index++];
        const auto json = NewJson();
        cJSON_AddStringToObject(json.get(), "type", "ap");
        cJSON_AddStringToObject(json.get(), "ssid", ap.ssid);
        cJSON_AddNumberToObject(json.get(), "rssi", ap.rssi);
        cJSON_AddBoolToObject(json.get(), "secure", ap.secure);
        Notify(g_scan_handle, Encode(json), g_window.peer_session);
        g_window.next_scan_notification = now + 80000;
      }
      break;
    case Operation::kConnect:
      if (now >= g_window.deadline || !wifi.connect_task_running) {
        const bool timeout = now >= g_window.deadline;
        if (timeout) g_wifi->CancelWifiConnection();
        PublishStatus("failed", g_window.connect.ssid.c_str(), nullptr,
            timeout ? "connect_timeout" : "connection_failed");
        g_window.connect = {};
        g_window.operation = Operation::kIdle;
      }
      break;
    case Operation::kClosing:
      if (now >= g_window.deadline) g_active.store(false);
      break;
    case Operation::kIdle:
      break;
  }
  if (IsProvisioningActive()) ProcessCommand(now, wifi);
}

void ProvisioningTask(void*) {
  for (;;) {
    TickType_t wait = portMAX_DELAY;
    {
      std::lock_guard<std::mutex> lock(g_lifecycle_mutex);
      const auto preferences = GetWifiPreferences();
      if (g_auto_started.load() && preferences.auto_ble_provisioning) {
        wait = pdMS_TO_TICKS(kOfflinePollMs);
        const int64_t now = esp_timer_get_time();
        hal::WifiStatus wifi;
        g_wifi->ReadWifiStatus(&wifi);
        if (g_wifi_shutdown.load() && preferences.enabled_requested) {
          if (!wifi.driver_initialized) {
            g_wifi_was_stopped = true;
          } else if (g_wifi_was_stopped && !wifi.init_task_running) {
            g_wifi_shutdown.store(false);
          }
        }
        if (!g_wifi_shutdown.load() && !g_window.wifi_start_requested &&
            !HasIp(wifi) && now >= g_retry_at) {
          g_active.store(true);
          g_window.wifi_start_requested = true;
          g_window.startup_deadline = now + kStartupTimeoutUs;
          if (!wifi.driver_initialized && !wifi.init_task_running &&
              !g_wifi->SetWifiEnabled(true)) {
            g_host_error.store(true);
          }
        }
        if (IsProvisioningActive()) {
          wait = pdMS_TO_TICKS(kActivePollMs);
          if (g_device_name_changed.exchange(false)) {
            UpdateConfiguredDeviceName();
          }
          if ((g_window.host_running && !wifi.driver_initialized) ||
              (!g_ready.load() && now >= g_window.startup_deadline)) {
            g_host_error.store(true);
          }
          if (!g_host_error.load() && !g_window.host_running &&
              wifi.driver_initialized && !wifi.init_task_running && !StartHost()) {
            g_host_error.store(true);
          }
          if (g_host_error.load()) {
            ESP_LOGW(kTag, "Provisioning window unavailable");
            g_active.store(false);
            g_retry_at = now + kStartupRetryUs;
          } else if (g_ready.load()) {
            PollWindow(now, wifi);
          }
        }
      } else {
        g_active.store(false);
      }
      if (!IsProvisioningActive() && g_window.wifi_start_requested) {
        CloseWindow();
        if (g_window.wifi_start_requested) wait = pdMS_TO_TICKS(kActivePollMs);
      }
    }
    ulTaskNotifyTake(pdTRUE, wait);
  }
}

}  // namespace

bool InitializeBleProvisioning(hal::WifiProvider* wifi,
    hal::DeviceInfoProvider* device_info) {
  uint8_t mac[6]{};
  if (wifi == nullptr || esp_efuse_mac_get_default(mac) != ESP_OK) return false;
  std::snprintf(g_id, sizeof(g_id), "%02x%02x%02x%02x%02x%02x",
      mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  std::snprintf(g_fallback_name, sizeof(g_fallback_name), "LilygoBox-%02X%02X",
      mac[4], mac[5]);
  UpdateConfiguredDeviceName();
  hal::DeviceInfo info;
  if (device_info != nullptr && device_info->ReadDeviceInfo(&info)) {
    if (info.device_model_name != nullptr) g_model = info.device_model_name;
    if (info.device_model_version != nullptr) {
      const char* version = info.device_model_version;
      g_model_version = version[0] == 'v' ? version + 1 : version;
    }
  }
  g_wifi = wifi;
  g_host_stopped = xSemaphoreCreateBinaryStatic(&g_host_stopped_storage);
  return tasks::CreateInternal(ProvisioningTask, "ble_prov", 6144, nullptr,
      3, &g_worker) == pdPASS;
}

void StartAutoBleProvisioning() {
  if (g_worker == nullptr) return;
  g_wifi_shutdown.store(false);
  g_auto_started.store(true);
  xTaskNotifyGive(g_worker);
}

void SetAutoBleProvisioningEnabled(bool enabled) {
  std::lock_guard<std::mutex> lock(g_lifecycle_mutex);
  WifiPreferences preferences = GetWifiPreferences();
  preferences.auto_ble_provisioning = enabled;
  if (!UpdateWifiPreferences(preferences)) {
    ESP_LOGW(kTag, "Could not persist automatic BLE provisioning preference");
  }
  if (GetWifiPreferences().auto_ble_provisioning) {
    g_retry_at = 0;
    StartAutoBleProvisioning();
  } else {
    g_active.store(false);
    if (g_worker != nullptr) xTaskNotifyGive(g_worker);
  }
}

bool IsBleProvisioningClientApproved() {
  std::lock_guard<std::mutex> lock(g_data_mutex);
  return IsProvisioningActive() && g_approval == Approval::kApproved;
}

bool IsBleProvisioningActive() { return IsProvisioningActive(); }

void NotifyBleProvisioningDeviceNameChanged() {
  g_device_name_changed.store(true);
  if (g_worker != nullptr) xTaskNotifyGive(g_worker);
}

uint32_t ReadBleProvisioningApprovalRequest(char* pin_output, size_t pin_capacity) {
  std::lock_guard<std::mutex> lock(g_data_mutex);
  const uint32_t request_id = IsProvisioningActive() && g_approval == Approval::kWaiting
      ? g_peer_session : 0;
  if (pin_output != nullptr && pin_capacity > 0) {
    std::snprintf(pin_output, pin_capacity, "%s", request_id != 0 ? g_approval_pin : "");
  }
  return request_id;
}

void SetBleProvisioningApprovalAvailable(bool available) {
  g_approval_available.store(available);
}

void ConfirmBleProvisioning(uint32_t request_id, bool allow) {
  {
    std::lock_guard<std::mutex> lock(g_data_mutex);
    if (request_id == 0 || request_id != g_peer_session ||
        g_approval != Approval::kWaiting || !IsProvisioningActive()) {
      return;
    }
    const bool approved = allow && g_approval_available.load() &&
        esp_timer_get_time() < g_approval_deadline;
    g_approval = approved ? Approval::kApproved : Approval::kRejected;
    g_approval_pin[0] = '\0';
    g_pin_attempts = 0;
  }
  xTaskNotifyGive(g_worker);
}

void StopBleProvisioningForWifiShutdown() {
  std::lock_guard<std::mutex> lock(g_lifecycle_mutex);
  g_wifi_shutdown.store(true);
  g_wifi_was_stopped = false;
  g_active.store(false);
  if (g_window.wifi_start_requested) CloseWindow();
  if (g_worker != nullptr) xTaskNotifyGive(g_worker);
}

}  // namespace lilygo_box::app
