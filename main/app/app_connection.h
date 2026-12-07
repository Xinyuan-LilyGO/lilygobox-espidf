/*
 * @Description: 管理 LilygoBox 应用的局域网连接验证、设备确认及心跳状态。
 */
#pragma once

#include <cstdint>

#include "app/storage/connection_storage.h"

namespace lilygo_box::hal {
class WifiProvider;
class DeviceInfoProvider;
class CameraProvider;
}

namespace lilygo_box::app {

struct AppConnectionStatus {
  bool network_ready = false;
  bool service_ready = false;
  bool discovering = false;
  bool pending = false;
  bool connected = false;
  bool auto_connect = false;
  bool paired = false;
  uint32_t request_id = 0;
  char device_id[32] = {};
  char address[16] = {};
  char client_name[49] = {};
  char pairing_pin[7] = {};
};

struct AuthorizedApp {
  char id[65] = {};
  char name[49] = {};
  bool connected = false;
};

struct AuthorizedApps {
  size_t count = 0;
  AuthorizedApp clients[kAppCredentialCapacity] = {};
};

// 已授权应用凭随机令牌恢复加密控制连接；新客户端必须在设备上确认。
/**
 * @brief 启动局域网连接服务并恢复已保存的自动连接偏好
 * @param wifi 设备 Wi-Fi 状态接口
 * @return 服务任务创建成功返回 true
 */
bool InitializeAppConnection(hal::WifiProvider* wifi,
                             hal::DeviceInfoProvider* device_info = nullptr,
                             hal::CameraProvider* camera = nullptr);

/**
 * @brief 在状态锁保护下读取连接状态，供 UI 线程刷新
 * @return 包含网络、配对和会话状态的快照
 */
AppConnectionStatus ReadAppConnectionStatus();

/**
 * @brief 将板端输入的文本排入 HTTP 服务线程，发给当前连接的桌面端
 * @param request_id 用于匹配异步回执，本次待确认请求使用 1 到 INT32_MAX 内的唯一编号
 * @param scope 当前聊天快照的会话标识，非空，以 NUL 结尾，最多 95 字节
 * @param text 非空 UTF-8 正文，以 NUL 结尾，最多 kAgentChatTextBytes 字节
 * @return 成功入队返回 true，不代表桌面端已受理；使用 ReadAgentChatSendResult 查询结果
 */
bool SendAgentChatText(uint32_t request_id, const char* scope,
                       const char* text);

/**
 * @brief 保存自动连接偏好，网络未就绪时等待；关闭时断开会话但保留授权
 * @param enabled 是否允许发现和建立连接
 * @return 配置持久化成功返回 true，保存失败返回 false
 */
bool SetAppAutoConnect(bool enabled);

bool RegisterBlePairedApp(const char* app_id, const char* app_name,
                          char (&pairing_token)[65]);

/**
 * @brief 读取按优先级排列的授权应用和实时连接标记，不向界面暴露密钥
 * @return 已授权应用快照
 */
AuthorizedApps ReadAuthorizedApps();

/**
 * @brief 将指定应用移动到目标优先级并持久保存，不打断当前连接
 * @param id 应用授权的公开标识
 * @param position 从零开始的目标位置
 * @return 排序保存成功返回 true
 */
bool MoveAppCredential(const char* id, size_t position);

/**
 * @brief 持久删除应用授权并断开其连接，保存失败则保留授权和连接
 * @param id 应用授权的公开标识
 * @return 删除保存成功返回 true
 */
bool RemoveAppCredential(const char* id);

/**
 * @brief 主动断开应用并保留授权，暂停该应用自动重连直至再次手动连接
 * @param id 授权公开标识
 * @return 已提交断开请求返回 true
 */
bool DisconnectApp(const char* id);

/**
 * @brief 取消首次连接配对，只接受仍有效的请求编号
 * @param request_id 待确认请求的唯一编号
 */
void CancelAppConnection(uint32_t request_id);

}  // namespace lilygo_box::app
