/*
 * @Description: AI 语音对话桥接：管理 WSS 状态字幕与局域网双向 16kHz PCM 音频流
 */
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

#include "app/audio_session_manager.h"
#include "esp_afe_sr_iface.h"
#include "esp_http_server.h"
#include "freertos/FreeRTOS.h"
#include "freertos/stream_buffer.h"
#include "hal/providers/audio_provider.h"

namespace lilygo_box::app {

struct VoiceBridgeSnapshot {
  bool connected = false;
  bool active = false;
  std::string state = "standby";
  std::string mic_mode;
  std::string agent_name;
  std::string subtitle;
  uint32_t revision = 0;
};

class VoiceBridge {
 public:
  using SendActionFn = std::function<bool(const char* action)>;

  static VoiceBridge& Instance();

  void Initialize(AudioSessionManager* session_manager,
                  hal::AudioProvider* audio);
  void SetActionSender(SendActionFn sender);
  void SetControlConnected(bool connected);

  const char* StartSession(const char* agent_name, const char* initial_state);
  void StopSession();

  /**
   * @brief 同步桌面端的语音状态与智能体页面显示内容
   * @param state 会话状态，空值保留原状态
   * @param agent_name 智能体名称，空指针保留原名称
   * @param subtitle 字幕，空指针保留原字幕
   * @param mic_mode 麦克风按钮的显示状态，旧客户端缺省时按会话状态显示
   */
  void UpdateState(const char* state, const char* agent_name,
                   const char* subtitle, const char* mic_mode);

  void AttachAudioSocket(httpd_handle_t server, int fd);
  void OnAudioBinaryFrame(int fd, const uint8_t* data, size_t length);
  void OnAudioDisconnect(int fd);
  void OnControlDisconnect();

  bool RequestAction(const char* action);
  VoiceBridgeSnapshot ReadSnapshot() const;

  struct PsramStreamBuffer {
    StreamBufferHandle_t handle = nullptr;
    StaticStreamBuffer_t* control = nullptr;
    uint8_t* storage = nullptr;
  };

 private:
  VoiceBridge() = default;

  static void UplinkTaskEntry(void* context);
  static void DownlinkTaskEntry(void* context);
  static void AfeFetchTaskEntry(void* context);
  static void WsSendTaskEntry(void* context);
  void RunUplinkLoop();
  void RunDownlinkLoop();
  void RunAfeFetchLoop();
  void RunWsSendLoop();
  void PushUplinkPcm(const int16_t* samples, size_t sample_count);
  bool InitAfe();
  void DestroyAfe();

  mutable std::mutex mutex_;
  AudioSessionManager* session_manager_ = nullptr;
  hal::AudioProvider* audio_ = nullptr;
  SendActionFn action_sender_;
  httpd_handle_t server_ = nullptr;
  int audio_fd_ = -1;
  PsramStreamBuffer uplink_stream_;
  PsramStreamBuffer downlink_stream_;
  PsramStreamBuffer ref_stream_;
  const esp_afe_sr_iface_t* afe_handle_ = nullptr;
  esp_afe_sr_data_t* afe_data_ = nullptr;
  std::atomic<bool> running_{false};
  std::atomic<bool> uplink_done_{true};
  std::atomic<bool> downlink_done_{true};
  std::atomic<bool> afe_fetch_done_{true};
  std::atomic<bool> ws_send_done_{true};
  VoiceBridgeSnapshot snapshot_;
};

}  // namespace lilygo_box::app
