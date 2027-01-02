/*
 * @Description: Wi-Fi/USB 投屏接收管理器实现（视频硬件 JPEG 解码 + 独立音频流播放 + 触控回传）
 */
#include "app/screen_cast_manager.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>

#include "app/audio_session_manager.h"
#include "base/logger.h"
#include "base/task.h"
#include "hal/providers/audio_provider.h"

#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4) && \
    !defined(CONFIG_LILYGO_DEVICE_DRIVER_DEVICE_VERSION_V2)
#define LILYGO_CAST_ENABLED 1
#else
#define LILYGO_CAST_ENABLED 0
#endif

#if LILYGO_CAST_ENABLED
#include "driver/jpeg_decode.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/usb/usb_ncm_device.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#endif

namespace lilygo_box::app {

namespace {

#if LILYGO_CAST_ENABLED

constexpr size_t kTokenLength = 32;
constexpr size_t kHeaderSize = 20;
constexpr size_t kMaxJpegPayload = 384 * 1024;
constexpr size_t kMaxAudioPayload = 4096;
constexpr size_t kMaxOutputBytes = 1232 * 576 * 2 + 65536;  // ~1.48 MB per buffer
constexpr size_t kAudioRingBytes = 48 * 1024;       // ~1024 ms @ 24kHz mono 16-bit
constexpr size_t kAudioChunkBytes = 960;            // 20 ms @ 24kHz mono 16-bit
constexpr size_t kAudioPrebufferBytes = 5760;       // 120 ms 抗抖动预缓冲
constexpr size_t kAudioMaxBufferedBytes = 13440;    // 280 ms 延迟上限
constexpr size_t kAudioTrimTargetBytes = 8640;      // 180 ms 平滑裁剪目标

uint32_t ComputeTokenTag(const char* token, size_t len) {
  uint32_t h = 2166136261U;
  for (size_t i = 0; i < len; ++i) {
    h ^= static_cast<uint8_t>(token[i]);
    h *= 16777619U;
  }
  return h;
}

struct CastState {
  std::mutex mutex;
  std::mutex frame_mutex;
  std::mutex audio_ring_mutex;
  std::atomic<bool> stop_requested{false};
  std::atomic<bool> active{false};
  std::atomic<bool> streaming{false};
  std::atomic<bool> view_open{false};
  std::atomic<bool> suppress_view_lifecycle{false};
  std::atomic<int> rotation{90};
  std::atomic<bool> open_view_requested{false};
  std::atomic<bool> close_view_requested{false};

  bool wifi_ps_saved = false;
  wifi_ps_type_t saved_wifi_ps = WIFI_PS_MIN_MODEM;

  AudioSessionManager* audio_session = nullptr;
  hal::AudioProvider* audio = nullptr;
  std::atomic<bool> audio_stop_requested{false};
  std::atomic<uint32_t> audio_sample_rate{0};
  std::atomic<bool> audio_rx_task_running{false};
  std::atomic<bool> audio_task_running{false};
  int audio_udp_fd = -1;
  uint8_t* audio_ring = nullptr;
  size_t audio_ring_read = 0;
  size_t audio_ring_write = 0;
  size_t audio_ring_count = 0;
  bool audio_primed = false;

  std::atomic<bool> server_task_running{false};
  int listen_fd = -1;
  int client_fd = -1;
  char token[kTokenLength + 1] = {};
  uint32_t token_tag = 0;
  uint16_t port = ScreenCastManager::kDefaultPort;
  int max_width = 1232;
  int max_height = 568;

  jpeg_decoder_handle_t decoder = nullptr;
  uint8_t* input_buffer = nullptr;
  size_t input_capacity = 0;
  uint8_t* output_buffers[2] = {nullptr, nullptr};
  size_t output_capacity = 0;
  int front_index = 0;

  uint32_t frame_sequence = 0;
  uint16_t frame_width = 0;
  uint16_t frame_height = 0;
  uint16_t frame_stride = 0;
  uint32_t frame_data_size = 0;
  bool frame_rotated_cw = false;

  CastStoppedCallback stopped_callback = nullptr;
  void* stopped_context = nullptr;
  CastReadyCallback ready_callback = nullptr;
  void* ready_context = nullptr;
  CastTouchCallback touch_callback = nullptr;
  void* touch_context = nullptr;
};

CastState g_cast;

uint16_t ReadLe16(const uint8_t* p) {
  return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t ReadLe32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) |
         (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

void GenerateToken(char* out, size_t size) {
  static constexpr char kHex[] = "0123456789abcdef";
  uint8_t raw[16] = {};
  esp_fill_random(raw, sizeof(raw));
  size_t pos = 0;
  for (size_t i = 0; i < sizeof(raw) && pos + 2 < size; ++i) {
    out[pos++] = kHex[(raw[i] >> 4) & 0x0F];
    out[pos++] = kHex[raw[i] & 0x0F];
  }
  if (size > 0) out[pos < size ? pos : size - 1] = '\0';
}

int NormalizeCastRotation(int angle) {
  switch (angle) {
    case 0:
    case 90:
    case 180:
    case 270:
      return angle;
    default:
      return 90;
  }
}

void CloseSocketIfOpen(int* fd) {
  if (fd != nullptr && *fd >= 0) {
    shutdown(*fd, SHUT_RDWR);
    close(*fd);
    *fd = -1;
  }
}

#endif  // LILYGO_CAST_ENABLED

}  // namespace

ScreenCastManager& ScreenCastManager::Instance() {
  static ScreenCastManager instance;
  return instance;
}

bool ScreenCastManager::IsSupportedOnCurrentDevice() {
#if LILYGO_CAST_ENABLED
  return true;
#else
  return false;
#endif
}

void ScreenCastManager::Initialize(AudioSessionManager* audio_session,
                                   hal::AudioProvider* audio) {
#if LILYGO_CAST_ENABLED
  std::lock_guard<std::mutex> lock(g_cast.mutex);
  g_cast.audio_session = audio_session;
  g_cast.audio = audio;
  // 启动阶段片内 DMA 内存最充裕，预先创建常驻的硬件 JPEG 解码引擎（仅占 ~256B DMA 描述符），
  // 避免运行后半段因片内 DMA 碎片导致 jpeg_new_decoder_engine rxlink 分配失败。
  if (g_cast.decoder == nullptr) {
    jpeg_decode_engine_cfg_t eng_cfg = {
        .intr_priority = 0,
        .timeout_ms = 200,
    };
    const esp_err_t err = jpeg_new_decoder_engine(&eng_cfg, &g_cast.decoder);
    if (err != ESP_OK) {
      g_cast.decoder = nullptr;
      LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
          "Pre-init hardware JPEG decoder failed: %s\n", esp_err_to_name(err));
    }
  }
#else
  (void)audio_session;
  (void)audio;
#endif
}

void ScreenCastManager::SetStoppedCallback(CastStoppedCallback callback,
                                           void* context) {
#if LILYGO_CAST_ENABLED
  std::lock_guard<std::mutex> lock(g_cast.mutex);
  g_cast.stopped_callback = callback;
  g_cast.stopped_context = context;
#else
  (void)callback;
  (void)context;
#endif
}

void ScreenCastManager::SetReadyCallback(CastReadyCallback callback,
                                         void* context) {
#if LILYGO_CAST_ENABLED
  std::lock_guard<std::mutex> lock(g_cast.mutex);
  g_cast.ready_callback = callback;
  g_cast.ready_context = context;
#else
  (void)callback;
  (void)context;
#endif
}

void ScreenCastManager::SetTouchCallback(CastTouchCallback callback,
                                         void* context) {
#if LILYGO_CAST_ENABLED
  std::lock_guard<std::mutex> lock(g_cast.mutex);
  g_cast.touch_callback = callback;
  g_cast.touch_context = context;
#else
  (void)callback;
  (void)context;
#endif
}

void ScreenCastManager::SendTouchEvent(const char* action, float x, float y) {
#if LILYGO_CAST_ENABLED
  if (action == nullptr || !g_cast.streaming.load()) return;
  CastTouchCallback callback = nullptr;
  void* context = nullptr;
  {
    std::lock_guard<std::mutex> lock(g_cast.mutex);
    callback = g_cast.touch_callback;
    context = g_cast.touch_context;
  }
  if (callback != nullptr) {
    callback(action, std::clamp(x, -1.0f, 2.0f), std::clamp(y, -1.0f, 2.0f),
             context);
  }
#else
  (void)action;
  (void)x;
  (void)y;
#endif
}

bool ScreenCastManager::Start(int max_width, int max_height, int rotation,
                              uint16_t* out_port, char* out_token,
                              size_t token_size) {
#if !LILYGO_CAST_ENABLED
  (void)max_width;
  (void)max_height;
  (void)rotation;
  (void)out_port;
  (void)out_token;
  (void)token_size;
  return false;
#else
  if (out_token == nullptr || token_size < kTokenLength + 1) return false;
  Stop(false, false);

  std::lock_guard<std::mutex> lock(g_cast.mutex);
  if (!EnsureDecoderLocked(kMaxJpegPayload, kMaxOutputBytes)) {
    constexpr uint32_t kDmaInternal = MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL;
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "Cast start failed: unable to allocate hardware JPEG decoder/buffers "
        "(internal DMA free/largest=%zu/%zu, PSRAM free=%zu)\n",
        heap_caps_get_free_size(kDmaInternal),
        heap_caps_get_largest_free_block(kDmaInternal),
        heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    return false;
  }

  g_cast.max_width = max_width > 0 ? max_width : 1232;
  g_cast.max_height = max_height > 0 ? max_height : 568;
  g_cast.rotation.store(NormalizeCastRotation(rotation));
  g_cast.port = kDefaultPort;
  GenerateToken(g_cast.token, sizeof(g_cast.token));
  g_cast.token_tag = ComputeTokenTag(g_cast.token, kTokenLength);
  std::snprintf(out_token, token_size, "%s", g_cast.token);
  if (out_port != nullptr) *out_port = g_cast.port;

  // 仅通过 Wi-Fi 投屏时才需要临时关闭 Wi-Fi Modem 休眠；若已通过 USB-NCM 连接则不动 Wi-Fi 省电模式。
  if (!hal::usb_ncm_device::IsAttached()) {
    wifi_ps_type_t cur_ps = WIFI_PS_MIN_MODEM;
    if (esp_wifi_get_ps(&cur_ps) == ESP_OK) {
      g_cast.saved_wifi_ps = cur_ps;
      g_cast.wifi_ps_saved = true;
    }
    esp_wifi_set_ps(WIFI_PS_NONE);
  }

  g_cast.stop_requested.store(false);
  g_cast.streaming.store(false);
  g_cast.close_view_requested.store(false);
  if (!g_cast.view_open.load()) {
    g_cast.open_view_requested.store(true);
  }
  g_cast.active.store(true);

  {
    std::lock_guard<std::mutex> flock(g_cast.frame_mutex);
    g_cast.frame_sequence = 0;
    g_cast.frame_width = 0;
    g_cast.frame_height = 0;
    g_cast.frame_stride = 0;
    g_cast.frame_data_size = 0;
    g_cast.frame_rotated_cw = false;
  }

  g_cast.server_task_running.store(true);
  if (tasks::CreateDetached(&ScreenCastManager::ServerTaskEntry, "cast_rx",
          8192, this, 6, tasks::StackRegion::kPsram) != pdPASS) {
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "Cast start failed: unable to create cast_rx PSRAM task\n");
    g_cast.server_task_running.store(false);
    g_cast.active.store(false);
    g_cast.open_view_requested.store(false);
    if (g_cast.wifi_ps_saved) {
      esp_wifi_set_ps(g_cast.saved_wifi_ps);
      g_cast.wifi_ps_saved = false;
    }
    FreeDecoderLocked();
    return false;
  }
  g_cast.audio_rx_task_running.store(true);
  if (tasks::CreateDetached(&ScreenCastManager::AudioRxTaskEntry,
          "cast_aud_rx", 4096, this, 6, tasks::StackRegion::kPsram) != pdPASS) {
    g_cast.audio_rx_task_running.store(false);
  }
  LogMessage(LogLevel::kInfo, __FILE__, __LINE__,
      "Cast server started on port %u (audio UDP %u, %dx%d)\n",
      static_cast<unsigned>(g_cast.port),
      static_cast<unsigned>(g_cast.port + kAudioUdpPortOffset),
      g_cast.max_width, g_cast.max_height);
  return true;
#endif
}

void ScreenCastManager::SetRotation(int angle) {
#if LILYGO_CAST_ENABLED
  g_cast.rotation.store(NormalizeCastRotation(angle));
#else
  (void)angle;
#endif
}

void ScreenCastManager::SetSuppressViewLifecycle(bool suppress) {
#if LILYGO_CAST_ENABLED
  g_cast.suppress_view_lifecycle.store(suppress);
#else
  (void)suppress;
#endif
}

void ScreenCastManager::Stop(bool notify_remote, bool request_close_view) {
#if !LILYGO_CAST_ENABLED
  (void)notify_remote;
  (void)request_close_view;
  return;
#else
  CastStoppedCallback callback = nullptr;
  void* context = nullptr;
  const bool was_active = g_cast.active.exchange(false);
  g_cast.streaming.store(false);
  g_cast.stop_requested.store(true);
  g_cast.open_view_requested.store(false);
  if (request_close_view) {
    g_cast.close_view_requested.store(true);
  }

  {
    std::lock_guard<std::mutex> lock(g_cast.mutex);
    CloseSocketIfOpen(&g_cast.client_fd);
    CloseSocketIfOpen(&g_cast.listen_fd);
    CloseSocketIfOpen(&g_cast.audio_udp_fd);
    callback = g_cast.stopped_callback;
    context = g_cast.stopped_context;
  }

  for (int i = 0; i < 50; ++i) {
    if (!g_cast.server_task_running.load() &&
        !g_cast.audio_rx_task_running.load()) {
      break;
    }
    vTaskDelay(pdMS_TO_TICKS(10));
  }

  StopAudioPlayback();

  {
    std::lock_guard<std::mutex> flock(g_cast.frame_mutex);
    g_cast.frame_data_size = 0;
    g_cast.frame_width = 0;
    g_cast.frame_height = 0;
    g_cast.frame_stride = 0;
    g_cast.frame_rotated_cw = false;
  }
  {
    std::lock_guard<std::mutex> lock(g_cast.mutex);
    if (g_cast.wifi_ps_saved) {
      esp_wifi_set_ps(g_cast.saved_wifi_ps);
      g_cast.wifi_ps_saved = false;
    }
    if (!g_cast.server_task_running.load()) {
      FreeDecoderLocked();
    }
    g_cast.token[0] = '\0';
    g_cast.token_tag = 0;
  }

  if (was_active && notify_remote && callback != nullptr) {
    callback(context);
  }
#endif
}

void ScreenCastManager::OnControlDisconnect() {
  Stop(false, false);
}

void ScreenCastManager::OnViewOpened() {
#if LILYGO_CAST_ENABLED
  if (g_cast.suppress_view_lifecycle.load()) return;
  g_cast.view_open.store(true);
  if (g_cast.active.load()) return;
  CastReadyCallback callback = nullptr;
  void* context = nullptr;
  {
    std::lock_guard<std::mutex> lock(g_cast.mutex);
    callback = g_cast.ready_callback;
    context = g_cast.ready_context;
  }
  if (callback != nullptr) {
    callback(context);
  }
#endif
}

void ScreenCastManager::OnViewClosed() {
#if LILYGO_CAST_ENABLED
  if (g_cast.suppress_view_lifecycle.load()) return;
  g_cast.view_open.store(false);
  if (g_cast.active.load()) {
    Stop(true, false);
    return;
  }
  CastStoppedCallback callback = nullptr;
  void* context = nullptr;
  {
    std::lock_guard<std::mutex> lock(g_cast.mutex);
    callback = g_cast.stopped_callback;
    context = g_cast.stopped_context;
  }
  if (callback != nullptr) {
    callback(context);
  }
#endif
}

bool ScreenCastManager::ConsumeOpenViewRequest() {
#if LILYGO_CAST_ENABLED
  return g_cast.open_view_requested.exchange(false);
#else
  return false;
#endif
}

bool ScreenCastManager::ConsumeCloseViewRequest() {
#if LILYGO_CAST_ENABLED
  return g_cast.close_view_requested.exchange(false);
#else
  return false;
#endif
}

CastStatusSnapshot ScreenCastManager::GetStatus() const {
  CastStatusSnapshot snapshot;
#if LILYGO_CAST_ENABLED
  snapshot.supported = true;
  snapshot.active = g_cast.active.load();
  snapshot.streaming = g_cast.streaming.load();
  snapshot.view_open = g_cast.view_open.load();
  snapshot.rotation = g_cast.rotation.load();
  snapshot.port = g_cast.port;
  std::lock_guard<std::mutex> flock(g_cast.frame_mutex);
  snapshot.frame_sequence = g_cast.frame_sequence;
  snapshot.frame_width = g_cast.frame_width;
  snapshot.frame_height = g_cast.frame_height;
#endif
  return snapshot;
}

bool ScreenCastManager::LockLatestFrame(CastFrameView* out_frame) {
#if !LILYGO_CAST_ENABLED
  (void)out_frame;
  return false;
#else
  if (out_frame == nullptr) return false;
  g_cast.frame_mutex.lock();
  if (g_cast.frame_data_size == 0 ||
      g_cast.output_buffers[g_cast.front_index] == nullptr) {
    g_cast.frame_mutex.unlock();
    return false;
  }
  out_frame->pixels = g_cast.output_buffers[g_cast.front_index];
  out_frame->data_size = g_cast.frame_data_size;
  out_frame->width = g_cast.frame_width;
  out_frame->height = g_cast.frame_height;
  out_frame->stride = g_cast.frame_stride;
  out_frame->sequence = g_cast.frame_sequence;
  out_frame->rotated_cw = g_cast.frame_rotated_cw;
  return true;
#endif
}

void ScreenCastManager::UnlockLatestFrame() {
#if LILYGO_CAST_ENABLED
  g_cast.frame_mutex.unlock();
#endif
}

#if LILYGO_CAST_ENABLED

void ScreenCastManager::ServerTaskEntry(void* arg) {
  static_cast<ScreenCastManager*>(arg)->RunServerTask();
}

void ScreenCastManager::AudioRxTaskEntry(void* arg) {
  static_cast<ScreenCastManager*>(arg)->RunAudioRxTask();
}

void ScreenCastManager::AudioTaskEntry(void* arg) {
  static_cast<ScreenCastManager*>(arg)->RunAudioTask();
}

void ScreenCastManager::RunAudioRxTask() {
  int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (fd < 0) {
    g_cast.audio_rx_task_running.store(false);
    return;
  }
  int reuse = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
  int rcvbuf = 65536;
  setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
  timeval timeout = {.tv_sec = 0, .tv_usec = 200000};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

  sockaddr_in addr = {};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  addr.sin_port = htons(static_cast<uint16_t>(g_cast.port + kAudioUdpPortOffset));
  if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    close(fd);
    g_cast.audio_rx_task_running.store(false);
    return;
  }
  {
    std::lock_guard<std::mutex> lock(g_cast.mutex);
    g_cast.audio_udp_fd = fd;
  }

  uint8_t* pkt = static_cast<uint8_t*>(
      heap_caps_malloc(kHeaderSize + kMaxAudioPayload,
                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (pkt != nullptr) {
    while (!g_cast.stop_requested.load()) {
      const int n = recvfrom(fd, pkt, kHeaderSize + kMaxAudioPayload, 0,
                             nullptr, nullptr);
      if (n < static_cast<int>(kHeaderSize)) {
        if (g_cast.stop_requested.load()) break;
        continue;
      }
      const uint32_t magic = ReadLe32(pkt + 0);
      const uint32_t tag = ReadLe32(pkt + 4);
      const uint16_t rate = ReadLe16(pkt + 8);
      const uint32_t payload_size = ReadLe32(pkt + 12);
      if (magic != kAudioUdpMagic || tag != g_cast.token_tag ||
          payload_size < 2 || payload_size > kMaxAudioPayload ||
          static_cast<size_t>(n) < kHeaderSize + payload_size) {
        continue;
      }
      HandleAudioPacket(rate, pkt + kHeaderSize, payload_size);
    }
    heap_caps_free(pkt);
  }

  {
    std::lock_guard<std::mutex> lock(g_cast.mutex);
    CloseSocketIfOpen(&g_cast.audio_udp_fd);
  }
  g_cast.audio_rx_task_running.store(false);
}

void ScreenCastManager::HandleAudioPacket(uint16_t sample_rate_hz,
                                          const uint8_t* data, size_t length) {
  if (data == nullptr || length < 2 || (length & 1U) != 0) return;
  const uint32_t rate =
      (sample_rate_hz >= 8000 && sample_rate_hz <= 48000) ? sample_rate_hz
                                                          : 24000;

  if (g_cast.audio_task_running.load() &&
      g_cast.audio_sample_rate.load() != rate) {
    StopAudioPlayback();
  }

  if (!g_cast.audio_task_running.load()) {
    AudioSessionManager* session = nullptr;
    hal::AudioProvider* audio = nullptr;
    {
      std::lock_guard<std::mutex> lock(g_cast.mutex);
      session = g_cast.audio_session;
      audio = g_cast.audio;
    }
    if (session == nullptr || audio == nullptr) return;

    const hal::AudioStreamConfig cfg{
        .sample_rate_hz = rate,
        .channels = 1,
        .bits_per_sample = 16,
        .direction = hal::AudioStreamDirection::kPlaybackOnly,
    };
    if (session->AcquireCastAudio(cfg) != AudioFocusAcquireResult::kGranted) {
      return;
    }

    uint8_t* ring = static_cast<uint8_t*>(
        heap_caps_malloc(kAudioRingBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (ring == nullptr) {
      session->ReleaseCastAudio();
      return;
    }

    {
      std::lock_guard<std::mutex> rlock(g_cast.audio_ring_mutex);
      g_cast.audio_ring = ring;
      g_cast.audio_ring_read = 0;
      g_cast.audio_ring_write = 0;
      g_cast.audio_ring_count = 0;
      g_cast.audio_primed = false;
    }
    g_cast.audio_sample_rate.store(rate);
    g_cast.audio_stop_requested.store(false);
    g_cast.audio_task_running.store(true);
    if (tasks::CreateDetached(&ScreenCastManager::AudioTaskEntry,
            "cast_audio", 4096, this, 6, tasks::StackRegion::kPsram) !=
        pdPASS) {
      g_cast.audio_task_running.store(false);
      {
        std::lock_guard<std::mutex> rlock(g_cast.audio_ring_mutex);
        g_cast.audio_ring = nullptr;
      }
      heap_caps_free(ring);
      session->ReleaseCastAudio();
      return;
    }
    LogMessage(LogLevel::kInfo, __FILE__, __LINE__,
        "Cast audio playback started (%lu Hz mono UDP)\n",
        static_cast<unsigned long>(rate));
  }

  std::lock_guard<std::mutex> rlock(g_cast.audio_ring_mutex);
  if (g_cast.audio_ring == nullptr) return;
  if (length > kAudioRingBytes) return;

  // 若堆积超过延迟上限（280ms），平滑裁剪最旧的多余采样到 180ms（绝不清空整块缓冲）。
  if (g_cast.audio_ring_count + length > kAudioMaxBufferedBytes) {
    const size_t desired_keep =
        kAudioTrimTargetBytes > length ? (kAudioTrimTargetBytes - length) : 0;
    if (g_cast.audio_ring_count > desired_keep) {
      const size_t drop =
          (g_cast.audio_ring_count - desired_keep) & ~static_cast<size_t>(1);
      g_cast.audio_ring_read = (g_cast.audio_ring_read + drop) % kAudioRingBytes;
      g_cast.audio_ring_count -= drop;
    }
  }
  const size_t first = std::min(length, kAudioRingBytes - g_cast.audio_ring_write);
  std::memcpy(g_cast.audio_ring + g_cast.audio_ring_write, data, first);
  if (length > first) {
    std::memcpy(g_cast.audio_ring, data + first, length - first);
  }
  g_cast.audio_ring_write = (g_cast.audio_ring_write + length) % kAudioRingBytes;
  g_cast.audio_ring_count += length;
}

void ScreenCastManager::RunAudioTask() {
  int16_t pcm[kAudioChunkBytes / sizeof(int16_t)];
  int idle_ticks = 0;
  while (!g_cast.audio_stop_requested.load() && !g_cast.stop_requested.load()) {
    AudioSessionManager* session = nullptr;
    hal::AudioProvider* audio = nullptr;
    {
      std::lock_guard<std::mutex> lock(g_cast.mutex);
      session = g_cast.audio_session;
      audio = g_cast.audio;
    }
    // 若音频焦点已被 AI 语音 / CIT 抢占，立即退出播放任务，绝不向对方 16kHz 流混写 24kHz 数据。
    if (session == nullptr ||
        session->CurrentOwner() != AudioFocusOwner::kCastAudio) {
      break;
    }

    size_t popped = 0;
    {
      std::lock_guard<std::mutex> rlock(g_cast.audio_ring_mutex);
      if (g_cast.audio_ring == nullptr) break;
      if (!g_cast.audio_primed) {
        if (g_cast.audio_ring_count >= kAudioPrebufferBytes) {
          g_cast.audio_primed = true;
        }
      }
      if (g_cast.audio_primed) {
        if (g_cast.audio_ring_count >= kAudioChunkBytes) {
          auto* dst = reinterpret_cast<uint8_t*>(pcm);
          const size_t first =
              std::min(kAudioChunkBytes, kAudioRingBytes - g_cast.audio_ring_read);
          std::memcpy(dst, g_cast.audio_ring + g_cast.audio_ring_read, first);
          if (kAudioChunkBytes > first) {
            std::memcpy(dst + first, g_cast.audio_ring,
                        kAudioChunkBytes - first);
          }
          g_cast.audio_ring_read =
              (g_cast.audio_ring_read + kAudioChunkBytes) % kAudioRingBytes;
          g_cast.audio_ring_count -= kAudioChunkBytes;
          popped = kAudioChunkBytes;
        } else {
          // 短暂欠载：重新蓄水预缓冲，避免每隔 20ms 啪啪爆音。
          g_cast.audio_primed = false;
        }
      }
    }

    if (popped >= 2) {
      idle_ticks = 0;
      if (session->CurrentOwner() != AudioFocusOwner::kCastAudio) {
        break;
      }
      if (audio != nullptr) {
        audio->WriteSpeakerPcm(pcm, popped / sizeof(int16_t));
      }
    } else {
      vTaskDelay(pdMS_TO_TICKS(10));
      // 超过 1.5 秒无有效音频（如桌面静音或关闭同步声音），自动释放音频焦点。
      if (++idle_ticks >= 150) {
        break;
      }
    }
  }

  AudioSessionManager* session = nullptr;
  {
    std::lock_guard<std::mutex> lock(g_cast.mutex);
    session = g_cast.audio_session;
  }
  if (session != nullptr) {
    session->ReleaseCastAudio();
  }
  uint8_t* ring_to_free = nullptr;
  {
    std::lock_guard<std::mutex> rlock(g_cast.audio_ring_mutex);
    ring_to_free = g_cast.audio_ring;
    g_cast.audio_ring = nullptr;
    g_cast.audio_ring_read = 0;
    g_cast.audio_ring_write = 0;
    g_cast.audio_ring_count = 0;
    g_cast.audio_primed = false;
  }
  if (ring_to_free != nullptr) {
    heap_caps_free(ring_to_free);
  }
  g_cast.audio_sample_rate.store(0);
  g_cast.audio_task_running.store(false);
  LogMessage(LogLevel::kInfo, __FILE__, __LINE__,
      "Cast audio playback stopped\n");
}

void ScreenCastManager::StopAudioPlayback() {
  g_cast.audio_stop_requested.store(true);
  for (int i = 0; g_cast.audio_task_running.load() && i < 30; ++i) {
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

bool ScreenCastManager::EnsureDecoderLocked(size_t input_capacity,
                                            size_t output_capacity) {
  if (g_cast.decoder == nullptr) {
    jpeg_decode_engine_cfg_t eng_cfg = {
        .intr_priority = 0,
        .timeout_ms = 200,
    };
    if (jpeg_new_decoder_engine(&eng_cfg, &g_cast.decoder) != ESP_OK) {
      g_cast.decoder = nullptr;
      return false;
    }
  }
  if (g_cast.input_buffer == nullptr) {
    jpeg_decode_memory_alloc_cfg_t in_cfg = {
        .buffer_direction = JPEG_DEC_ALLOC_INPUT_BUFFER,
    };
    size_t allocated = 0;
    g_cast.input_buffer = static_cast<uint8_t*>(
        jpeg_alloc_decoder_mem(input_capacity, &in_cfg, &allocated));
    g_cast.input_capacity = g_cast.input_buffer != nullptr ? allocated : 0;
    if (g_cast.input_buffer == nullptr) {
      FreeDecoderLocked();
      return false;
    }
  }
  for (int i = 0; i < 2; ++i) {
    if (g_cast.output_buffers[i] == nullptr) {
      jpeg_decode_memory_alloc_cfg_t out_cfg = {
          .buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER,
      };
      size_t allocated = 0;
      g_cast.output_buffers[i] = static_cast<uint8_t*>(
          jpeg_alloc_decoder_mem(output_capacity, &out_cfg, &allocated));
      if (i == 0) g_cast.output_capacity = allocated;
      if (g_cast.output_buffers[i] == nullptr) {
        FreeDecoderLocked();
        return false;
      }
      g_cast.output_capacity = std::min(g_cast.output_capacity, allocated);
    }
  }
  return true;
}

void ScreenCastManager::FreeDecoderLocked() {
  // 仅释放 ~3.3MB 的 PSRAM 帧缓冲，保留已预分配的硬件 JPEG 解码引擎句柄（~256B DMA 描述符），
  // 避免反复销毁重建受片内 DMA 碎片影响。
  for (int i = 0; i < 2; ++i) {
    if (g_cast.output_buffers[i] != nullptr) {
      free(g_cast.output_buffers[i]);
      g_cast.output_buffers[i] = nullptr;
    }
  }
  g_cast.output_capacity = 0;
  if (g_cast.input_buffer != nullptr) {
    free(g_cast.input_buffer);
    g_cast.input_buffer = nullptr;
  }
  g_cast.input_capacity = 0;
}

bool ScreenCastManager::RecvExact(int fd, uint8_t* buffer, size_t length) {
  size_t received = 0;
  while (received < length && !g_cast.stop_requested.load()) {
    const int n = recv(fd, buffer + received, length - received, 0);
    if (n <= 0) return false;
    received += static_cast<size_t>(n);
  }
  return received == length;
}

void ScreenCastManager::RunServerTask() {
  int listen_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
  if (listen_fd < 0) {
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "Cast socket() failed: errno=%d\n", errno);
    g_cast.active.store(false);
    g_cast.server_task_running.store(false);
    return;
  }
  int reuse = 1;
  setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

  sockaddr_in addr = {};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  addr.sin_port = htons(g_cast.port);
  if (bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
      listen(listen_fd, 1) != 0) {
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "Cast bind/listen failed: errno=%d\n", errno);
    close(listen_fd);
    g_cast.active.store(false);
    g_cast.server_task_running.store(false);
    return;
  }

  {
    std::lock_guard<std::mutex> lock(g_cast.mutex);
    g_cast.listen_fd = listen_fd;
  }

  sockaddr_in client_addr = {};
  socklen_t client_len = sizeof(client_addr);
  const int client_fd =
      accept(listen_fd, reinterpret_cast<sockaddr*>(&client_addr), &client_len);
  if (client_fd >= 0 && !g_cast.stop_requested.load()) {
    int nodelay = 1;
    setsockopt(client_fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
    int rcvbuf = 131072;
    setsockopt(client_fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
    timeval timeout = {.tv_sec = 3, .tv_usec = 0};
    setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    {
      std::lock_guard<std::mutex> lock(g_cast.mutex);
      g_cast.client_fd = client_fd;
    }
    LogMessage(LogLevel::kInfo, __FILE__, __LINE__, "Cast client connected\n");
    HandleClient(client_fd);
    LogMessage(LogLevel::kInfo, __FILE__, __LINE__, "Cast client disconnected\n");
  }

  StopAudioPlayback();

  const bool unexpected = !g_cast.stop_requested.load();
  g_cast.stop_requested.store(true);

  CastStoppedCallback callback = nullptr;
  void* context = nullptr;
  const bool was_active = g_cast.active.exchange(false);
  g_cast.streaming.store(false);
  {
    std::lock_guard<std::mutex> lock(g_cast.mutex);
    CloseSocketIfOpen(&g_cast.client_fd);
    CloseSocketIfOpen(&g_cast.listen_fd);
    CloseSocketIfOpen(&g_cast.audio_udp_fd);
    if (g_cast.wifi_ps_saved) {
      esp_wifi_set_ps(g_cast.saved_wifi_ps);
      g_cast.wifi_ps_saved = false;
    }
    callback = g_cast.stopped_callback;
    context = g_cast.stopped_context;
  }
  g_cast.server_task_running.store(false);
  if (unexpected && was_active && callback != nullptr) {
    callback(context);
  }
}

bool ScreenCastManager::HandleClient(int client_fd) {
  uint8_t auth_token[kTokenLength] = {};
  if (!RecvExact(client_fd, auth_token, kTokenLength)) return false;
  char expected[kTokenLength + 1] = {};
  {
    std::lock_guard<std::mutex> lock(g_cast.mutex);
    std::memcpy(expected, g_cast.token, kTokenLength + 1);
  }
  if (std::memcmp(auth_token, expected, kTokenLength) != 0) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Cast client rejected: invalid token\n");
    return false;
  }

  uint8_t header[kHeaderSize] = {};
  const jpeg_decode_cfg_t decode_cfg = {
      .output_format = JPEG_DECODE_OUT_FORMAT_RGB565,
      .rgb_order = JPEG_DEC_RGB_ELEMENT_ORDER_BGR,
      .conv_std = JPEG_YUV_RGB_CONV_STD_BT601,
  };

  while (!g_cast.stop_requested.load()) {
    if (!RecvExact(client_fd, header, kHeaderSize)) return false;
    const uint32_t magic = ReadLe32(header);
    const uint8_t codec = header[4];
    const uint8_t flags = header[5];
    const uint16_t width = ReadLe16(header + 8);
    const uint16_t height = ReadLe16(header + 10);
    const uint32_t payload_size = ReadLe32(header + 12);
    const uint32_t seq = ReadLe32(header + 16);

    if (magic != kHeaderMagic) {
      LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
          "Cast invalid magic: 0x%lx\n", static_cast<unsigned long>(magic));
      return false;
    }

    if (codec == static_cast<uint8_t>(CastCodec::kPcmAudio)) {
      if (payload_size == 0 || payload_size > kMaxAudioPayload) {
        return false;
      }
      if (!RecvExact(client_fd, g_cast.input_buffer, payload_size)) {
        return false;
      }
      HandleAudioPacket(width, g_cast.input_buffer, payload_size);
      continue;
    }

    if (codec != static_cast<uint8_t>(CastCodec::kMjpeg) ||
        payload_size < 4 || payload_size > g_cast.input_capacity ||
        width == 0 || height == 0) {
      LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
          "Cast invalid frame header: magic=0x%lx codec=%u %ux%u size=%lu\n",
          static_cast<unsigned long>(magic), static_cast<unsigned>(codec),
          static_cast<unsigned>(width), static_cast<unsigned>(height),
          static_cast<unsigned long>(payload_size));
      return false;
    }

    if (!RecvExact(client_fd, g_cast.input_buffer, payload_size)) return false;

    jpeg_decode_picture_info_t info = {};
    if (jpeg_decoder_get_info(g_cast.input_buffer, payload_size, &info) != ESP_OK) {
      continue;
    }
    const uint32_t aligned_w = (info.width + 15U) & ~15U;
    const uint32_t aligned_h = (info.height + 15U) & ~15U;
    if (aligned_w == 0 || aligned_h == 0 ||
        aligned_w * aligned_h * 2U > g_cast.output_capacity) {
      continue;
    }

    const int back_index = 1 - g_cast.front_index;
    uint8_t* out_buf = g_cast.output_buffers[back_index];
    uint32_t out_size = 0;
    const esp_err_t err = jpeg_decoder_process(
        g_cast.decoder, &decode_cfg, g_cast.input_buffer, payload_size,
        out_buf, static_cast<uint32_t>(g_cast.output_capacity), &out_size);
    if (err != ESP_OK) {
      LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
          "Cast JPEG decode failed: %d\n", static_cast<int>(err));
      continue;
    }

    {
      std::lock_guard<std::mutex> flock(g_cast.frame_mutex);
      g_cast.front_index = back_index;
      g_cast.frame_width = static_cast<uint16_t>(info.width);
      g_cast.frame_height = static_cast<uint16_t>(info.height);
      g_cast.frame_stride = static_cast<uint16_t>(aligned_w * 2U);
      g_cast.frame_data_size = out_size;
      g_cast.frame_sequence = seq == 0 ? (g_cast.frame_sequence + 1) : seq;
      g_cast.frame_rotated_cw = (flags & 0x01U) != 0;
    }
    g_cast.streaming.store(true);
  }
  return true;
}

#endif  // LILYGO_CAST_ENABLED

}  // namespace lilygo_box::app
