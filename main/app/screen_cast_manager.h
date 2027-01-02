/*
 * @Description: Wi-Fi/USB 投屏接收管理器（独立二进制 TCP 流 + ESP32-P4 硬件 JPEG 双缓冲解码 + PCM 音频播放 + 触控回传）
 */
#pragma once

#include <cstddef>
#include <cstdint>

namespace lilygo_box::hal {
class AudioProvider;
}

namespace lilygo_box::app {

class AudioSessionManager;

enum class CastCodec : uint8_t {
  kMjpeg = 1,
  kH264 = 2,
  kPcmAudio = 16,
};

struct CastFrameView {
  const uint8_t* pixels = nullptr;
  uint32_t data_size = 0;
  uint16_t width = 0;
  uint16_t height = 0;
  uint16_t stride = 0;
  uint32_t sequence = 0;
  bool rotated_cw = false;
};

struct CastStatusSnapshot {
  bool supported = false;
  bool active = false;
  bool streaming = false;
  bool view_open = false;
  int rotation = 90;
  uint16_t port = 0;
  uint32_t frame_sequence = 0;
  uint16_t frame_width = 0;
  uint16_t frame_height = 0;
};

using CastStoppedCallback = void (*)(void* context);
using CastReadyCallback = void (*)(void* context);
using CastTouchCallback = void (*)(const char* action, float x, float y,
                                   void* context);

class ScreenCastManager {
 public:
  static ScreenCastManager& Instance();

  static bool IsSupportedOnCurrentDevice();

  void Initialize(AudioSessionManager* audio_session,
                  hal::AudioProvider* audio);

  void SetStoppedCallback(CastStoppedCallback callback, void* context);
  void SetReadyCallback(CastReadyCallback callback, void* context);
  void SetTouchCallback(CastTouchCallback callback, void* context);

  void SendTouchEvent(const char* action, float x, float y);

  bool Start(int max_width, int max_height, int rotation, uint16_t* out_port,
             char* out_token, size_t token_size);
  void SetRotation(int angle);
  void SetSuppressViewLifecycle(bool suppress);
  void Stop(bool notify_remote = false, bool request_close_view = false);

  void OnControlDisconnect();
  void OnViewOpened();
  void OnViewClosed();

  bool ConsumeOpenViewRequest();
  bool ConsumeCloseViewRequest();

  CastStatusSnapshot GetStatus() const;

  // 持有内部帧锁仅用于读取当前 front 缓冲指针与尺寸；调用方应在 LVGL 渲染完后解锁或拷贝。
  bool LockLatestFrame(CastFrameView* out_frame);
  void UnlockLatestFrame();

  static constexpr uint16_t kDefaultPort = 18466;
  static constexpr uint16_t kAudioUdpPortOffset = 1;
  static constexpr uint32_t kHeaderMagic = 0x4353474CU;    // "LGSC" LE
  static constexpr uint32_t kAudioUdpMagic = 0x4153474CU;  // "LGSA" LE

 private:
  ScreenCastManager() = default;
  static void ServerTaskEntry(void* arg);
  static void AudioRxTaskEntry(void* arg);
  static void AudioTaskEntry(void* arg);
  void RunServerTask();
  void RunAudioRxTask();
  void RunAudioTask();
  bool HandleClient(int client_fd);
  void HandleAudioPacket(uint16_t sample_rate_hz, const uint8_t* data,
                         size_t length);
  void StopAudioPlayback();
  bool RecvExact(int fd, uint8_t* buffer, size_t length);
  bool EnsureDecoderLocked(size_t input_capacity, size_t output_capacity);
  void FreeDecoderLocked();
};

}  // namespace lilygo_box::app
