/*
 * @Description: AI 语音对话桥接实现：双向 16kHz PCM 流与焦点安全释放
 */
#include "app/voice_bridge.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

#include "base/logger.h"
#include "base/task.h"
#include "esp_afe_config.h"
#include "esp_afe_sr_models.h"
#include "esp_heap_caps.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"

namespace lilygo_box::app {
namespace {

constexpr uint32_t kVoiceSampleRateHz = 16000;
constexpr uint8_t kVoiceChannels = 1;
constexpr uint8_t kVoiceBitsPerSample = 16;
constexpr size_t kFrameSamples = 320;  // 20 ms @ 16 kHz
constexpr size_t kFrameBytes = kFrameSamples * sizeof(int16_t);
constexpr size_t kUplinkBufferBytes = 16 * 1024;
constexpr size_t kDownlinkBufferBytes = 96 * 1024;
constexpr size_t kMaxRefBufferedBytes = kFrameBytes * 5;  // ~100 ms cap
constexpr size_t kRefBufferBytes = kMaxRefBufferedBytes + 1;
constexpr uint32_t kVoiceTaskStackBytes = 12 * 1024;
constexpr UBaseType_t kVoiceWsSendPriority = 4;
constexpr UBaseType_t kVoiceUplinkPriority = 5;
constexpr UBaseType_t kVoiceAudioPriority = 6;
constexpr UBaseType_t kVoiceDownlinkPriority = 7;

bool CreatePsramStreamBuffer(
    VoiceBridge::PsramStreamBuffer* buf, size_t size_bytes,
    size_t trigger_level) {
  if (buf == nullptr || size_bytes == 0) return false;
  if (buf->handle != nullptr) {
    xStreamBufferReset(buf->handle);
    return true;
  }
  buf->control = static_cast<StaticStreamBuffer_t*>(heap_caps_malloc(
      sizeof(StaticStreamBuffer_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  buf->storage = static_cast<uint8_t*>(
      heap_caps_malloc(size_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (buf->control == nullptr || buf->storage == nullptr) {
    heap_caps_free(buf->storage);
    heap_caps_free(buf->control);
    buf->storage = nullptr;
    buf->control = nullptr;
    return false;
  }
  buf->handle = xStreamBufferCreateStatic(
      size_bytes, trigger_level, buf->storage, buf->control);
  if (buf->handle == nullptr) {
    heap_caps_free(buf->storage);
    heap_caps_free(buf->control);
    buf->storage = nullptr;
    buf->control = nullptr;
    return false;
  }
  return true;
}

void DestroyPsramStreamBuffer(VoiceBridge::PsramStreamBuffer* buf) {
  if (buf == nullptr) return;
  if (buf->handle != nullptr) {
    vStreamBufferDelete(buf->handle);
    buf->handle = nullptr;
  }
  if (buf->storage != nullptr) {
    heap_caps_free(buf->storage);
    buf->storage = nullptr;
  }
  if (buf->control != nullptr) {
    heap_caps_free(buf->control);
    buf->control = nullptr;
  }
}

void SendUplinkPcmFrame(httpd_handle_t server, int fd, const int16_t* samples,
                        size_t sample_count) {
  if (server == nullptr || fd < 0 || samples == nullptr || sample_count == 0) {
    return;
  }
  httpd_ws_frame_t frame = {};
  frame.type = HTTPD_WS_TYPE_BINARY;
  frame.payload = reinterpret_cast<uint8_t*>(const_cast<int16_t*>(samples));
  frame.len = sample_count * sizeof(int16_t);
  httpd_ws_send_frame_async(server, fd, &frame);
}

}  // namespace

VoiceBridge& VoiceBridge::Instance() {
  static VoiceBridge instance;
  return instance;
}

void VoiceBridge::Initialize(AudioSessionManager* session_manager,
                             hal::AudioProvider* audio) {
  std::lock_guard<std::mutex> lock(mutex_);
  session_manager_ = session_manager;
  audio_ = audio;
}

void VoiceBridge::SetActionSender(SendActionFn sender) {
  std::lock_guard<std::mutex> lock(mutex_);
  action_sender_ = std::move(sender);
}

void VoiceBridge::SetControlConnected(bool connected) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (snapshot_.connected == connected) return;
  snapshot_.connected = connected;
  if (!connected) {
    snapshot_.active = false;
    snapshot_.mic_mode.clear();
    snapshot_.state = "standby";
    snapshot_.subtitle.clear();
  }
  ++snapshot_.revision;
}

const char* VoiceBridge::StartSession(const char* agent_name,
                                      const char* initial_state) {
  AudioSessionManager* manager = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (running_.load()) {
      if (agent_name != nullptr) snapshot_.agent_name = agent_name;
      if (initial_state != nullptr && initial_state[0] != '\0') {
        snapshot_.state = initial_state;
      }
      snapshot_.active = true;
      ++snapshot_.revision;
      return nullptr;
    }
    manager = session_manager_;
  }
  if (manager == nullptr) return "unsupported";

  const hal::AudioStreamConfig config{
      .sample_rate_hz = kVoiceSampleRateHz,
      .channels = kVoiceChannels,
      .bits_per_sample = kVoiceBitsPerSample,
      .direction = hal::AudioStreamDirection::kDuplex,
  };
  const auto acquired = manager->AcquireAiVoice(config);
  if (acquired == AudioFocusAcquireResult::kBusyCit) return "busy_cit";
  if (acquired == AudioFocusAcquireResult::kUnsupported) return "unsupported";
  if (acquired != AudioFocusAcquireResult::kGranted) return "busy_hardware";

  {
    std::lock_guard<std::mutex> lock(mutex_);
    const bool use_software_reference =
        audio_ != nullptr && !audio_->SupportsMicReferenceCapture();
    if (!CreatePsramStreamBuffer(&uplink_stream_, kUplinkBufferBytes,
                                 kFrameBytes) ||
        !CreatePsramStreamBuffer(&downlink_stream_, kDownlinkBufferBytes,
                                 kFrameBytes) ||
        (use_software_reference &&
         !CreatePsramStreamBuffer(&ref_stream_, kRefBufferBytes, 1))) {
      DestroyPsramStreamBuffer(&uplink_stream_);
      DestroyPsramStreamBuffer(&downlink_stream_);
      DestroyPsramStreamBuffer(&ref_stream_);
      manager->ReleaseAiVoice();
      return "busy_hardware";
    }
    const bool afe_ready = InitAfe();
    running_.store(true);
    uplink_done_.store(false);
    downlink_done_.store(false);
    afe_fetch_done_.store(!afe_ready);
    ws_send_done_.store(false);
    snapshot_.active = true;
    snapshot_.state = (initial_state != nullptr && initial_state[0] != '\0')
                          ? initial_state
                          : "listening";
    if (agent_name != nullptr) snapshot_.agent_name = agent_name;
    ++snapshot_.revision;
  }

  if (afe_data_ != nullptr &&
      tasks::CreateDetached(AfeFetchTaskEntry, "ai_afe_fetch",
                            kVoiceTaskStackBytes, this, kVoiceAudioPriority,
                            tasks::StackRegion::kPsram) != pdPASS) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Failed to create ai_afe_fetch task, falling back to raw mic\n");
    afe_fetch_done_.store(true);
    DestroyAfe();
  }
  if (tasks::CreateDetached(WsSendTaskEntry, "ai_ws_send",
                            kVoiceTaskStackBytes, this, kVoiceWsSendPriority,
                            tasks::StackRegion::kPsram) != pdPASS) {
    ws_send_done_.store(true);
    StopSession();
    return "busy_hardware";
  }
  if (tasks::CreateDetached(UplinkTaskEntry, "ai_uplink", kVoiceTaskStackBytes,
                            this, kVoiceUplinkPriority,
                            tasks::StackRegion::kPsram) != pdPASS) {
    uplink_done_.store(true);
    StopSession();
    return "busy_hardware";
  }
  if (tasks::CreateDetached(DownlinkTaskEntry, "ai_downlink",
                            kVoiceTaskStackBytes, this,
                            kVoiceDownlinkPriority,
                            tasks::StackRegion::kPsram) != pdPASS) {
    downlink_done_.store(true);
    StopSession();
    return "busy_hardware";
  }
  return nullptr;
}

void VoiceBridge::StopSession() {
  AudioSessionManager* manager = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    running_.store(false);
    snapshot_.active = false;
    snapshot_.state = "standby";
    ++snapshot_.revision;
    manager = session_manager_;
  }
  for (int i = 0; i < 200 && (!uplink_done_.load() || !downlink_done_.load() ||
                                !afe_fetch_done_.load() ||
                                !ws_send_done_.load());
       ++i) {
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (uplink_stream_.handle != nullptr && uplink_done_.load() &&
        afe_fetch_done_.load() && ws_send_done_.load()) {
      DestroyPsramStreamBuffer(&uplink_stream_);
    } else if (uplink_stream_.handle != nullptr) {
      xStreamBufferReset(uplink_stream_.handle);
    }
    if (downlink_stream_.handle != nullptr && uplink_done_.load() &&
        downlink_done_.load()) {
      DestroyPsramStreamBuffer(&downlink_stream_);
    } else if (downlink_stream_.handle != nullptr) {
      xStreamBufferReset(downlink_stream_.handle);
    }
    if (ref_stream_.handle != nullptr && uplink_done_.load() &&
        downlink_done_.load()) {
      DestroyPsramStreamBuffer(&ref_stream_);
    } else if (ref_stream_.handle != nullptr) {
      xStreamBufferReset(ref_stream_.handle);
    }
  }
  if (uplink_done_.load() && afe_fetch_done_.load()) {
    DestroyAfe();
  }
  if (manager != nullptr) {
    manager->ReleaseAiVoice();
  }
}

void VoiceBridge::UpdateState(const char* state, const char* agent_name,
                              const char* subtitle, const char* mic_mode) {
  std::lock_guard<std::mutex> lock(mutex_);
  bool changed = false;
  if (state != nullptr && state[0] != '\0' && snapshot_.state != state) {
    snapshot_.state = state;
    changed = true;
  }
  if (agent_name != nullptr && snapshot_.agent_name != agent_name) {
    snapshot_.agent_name = agent_name;
    changed = true;
  }
  if (subtitle != nullptr && snapshot_.subtitle != subtitle) {
    snapshot_.subtitle = subtitle;
    changed = true;
  }
  const char* mode = mic_mode != nullptr ? mic_mode : "";
  if (snapshot_.mic_mode != mode) {
    snapshot_.mic_mode = mode;
    changed = true;
  }
  if (changed) ++snapshot_.revision;
}

void VoiceBridge::AttachAudioSocket(httpd_handle_t server, int fd) {
  std::lock_guard<std::mutex> lock(mutex_);
  server_ = server;
  audio_fd_ = fd;
}

void VoiceBridge::OnAudioBinaryFrame(int fd, const uint8_t* data,
                                     size_t length) {
  StreamBufferHandle_t stream = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (fd != audio_fd_ || !running_.load() || data == nullptr || length == 0) {
      return;
    }
    stream = downlink_stream_.handle;
  }
  if (stream != nullptr) {
    // 始终按整帧偶数写入：StreamBuffer 容量为 N-1（奇数），部分写入会破坏 16-bit PCM 字节对齐。
    const size_t aligned_len = length & ~size_t{1};
    if (aligned_len == 0 ||
        xStreamBufferSpacesAvailable(stream) < aligned_len) {
      return;
    }
    xStreamBufferSend(stream, data, aligned_len, 0);
  }
}

void VoiceBridge::OnAudioDisconnect(int fd) {
  bool should_stop = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (fd == audio_fd_) {
      audio_fd_ = -1;
      should_stop = running_.load();
    }
  }
  if (should_stop) StopSession();
}

void VoiceBridge::OnControlDisconnect() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    audio_fd_ = -1;
    snapshot_.connected = false;
    snapshot_.mic_mode.clear();
    snapshot_.active = false;
    snapshot_.state = "standby";
    snapshot_.subtitle.clear();
    ++snapshot_.revision;
  }
  StopSession();
}

bool VoiceBridge::RequestAction(const char* action) {
  SendActionFn sender;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!snapshot_.connected || !action_sender_) return false;
    sender = action_sender_;
  }
  return sender(action);
}

VoiceBridgeSnapshot VoiceBridge::ReadSnapshot() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return snapshot_;
}

void VoiceBridge::UplinkTaskEntry(void* context) {
  static_cast<VoiceBridge*>(context)->RunUplinkLoop();
}

void VoiceBridge::DownlinkTaskEntry(void* context) {
  static_cast<VoiceBridge*>(context)->RunDownlinkLoop();
}

void VoiceBridge::AfeFetchTaskEntry(void* context) {
  static_cast<VoiceBridge*>(context)->RunAfeFetchLoop();
}

void VoiceBridge::WsSendTaskEntry(void* context) {
  static_cast<VoiceBridge*>(context)->RunWsSendLoop();
}

void VoiceBridge::PushUplinkPcm(const int16_t* samples, size_t sample_count) {
  if (samples == nullptr || sample_count == 0) return;
  StreamBufferHandle_t stream = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stream = uplink_stream_.handle;
  }
  if (stream == nullptr) return;
  const size_t bytes = sample_count * sizeof(int16_t);
  if (xStreamBufferSpacesAvailable(stream) < bytes) {
    return;
  }
  xStreamBufferSend(stream, samples, bytes, 0);
}

bool VoiceBridge::InitAfe() {
  if (afe_data_ != nullptr) {
    return true;
  }
  afe_config_t* config =
      afe_config_init("MR", nullptr, AFE_TYPE_VC, AFE_MODE_LOW_COST);
  if (config == nullptr) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "afe_config_init failed, falling back to raw mic\n");
    return false;
  }
  config->aec_init = true;
  config->aec_mode = AEC_MODE_FD_LOW_COST;
  config->aec_nlp_level = AEC_NLP_LEVEL_NORMAL;
  config->ns_init = true;
  config->vad_init = false;
  config->wakenet_init = false;
  config->se_init = false;
  config->agc_init = false;
  config->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;
  config->afe_ringbuf_size = 16;
  config->afe_perferred_core = 1;
  config->afe_perferred_priority = kVoiceAudioPriority;

  const esp_afe_sr_iface_t* handle = esp_afe_handle_from_config(config);
  esp_afe_sr_data_t* data =
      handle != nullptr ? handle->create_from_config(config) : nullptr;
  afe_config_free(config);
  if (handle == nullptr || data == nullptr) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "ESP-SR AFE init failed, falling back to raw mic\n");
    return false;
  }
  afe_handle_ = handle;
  afe_data_ = data;
  LogMessage(LogLevel::kInfo, __FILE__, __LINE__,
      "ESP-SR AFE initialized: feed_chunk=%d, channels=%d\n",
      handle->get_feed_chunksize(data), handle->get_feed_channel_num(data));
  return true;
}

void VoiceBridge::DestroyAfe() {
  const esp_afe_sr_iface_t* handle = nullptr;
  esp_afe_sr_data_t* data = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    handle = afe_handle_;
    data = afe_data_;
    afe_handle_ = nullptr;
    afe_data_ = nullptr;
  }
  if (handle != nullptr && data != nullptr) {
    handle->destroy(data);
  }
}

void VoiceBridge::RunUplinkLoop() {
  const esp_afe_sr_iface_t* afe_handle = nullptr;
  esp_afe_sr_data_t* afe_data = nullptr;
  StreamBufferHandle_t ref_stream = nullptr;
  hal::AudioProvider* afe_audio = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    afe_handle = afe_handle_;
    afe_data = afe_data_;
    ref_stream = ref_stream_.handle;
    afe_audio = audio_;
  }

  if (afe_handle != nullptr && afe_data != nullptr && afe_audio != nullptr) {
    const int chunk_samples = afe_handle->get_feed_chunksize(afe_data);
    const int channels = afe_handle->get_feed_channel_num(afe_data);
    if (chunk_samples > 0 && channels == 2) {
      const bool hardware_reference = afe_audio->SupportsMicReferenceCapture();
      const size_t frames = static_cast<size_t>(chunk_samples);
      std::vector<int16_t> mic_buf(hardware_reference ? 0 : frames);
      std::vector<int16_t> ref_buf(hardware_reference ? 0 : frames);
      std::vector<int16_t> feed_buf(frames * channels);
      while (running_.load()) {
        const size_t read_frames = hardware_reference
            ? afe_audio->ReadMicWithReferencePcm(feed_buf.data(), frames)
            : afe_audio->ReadMicPcm(mic_buf.data(), frames);
        if (read_frames < frames) {
          vTaskDelay(pdMS_TO_TICKS(10));
          continue;
        }
        if (!hardware_reference) {
          std::fill(ref_buf.begin(), ref_buf.end(), 0);
          if (ref_stream != nullptr) {
            xStreamBufferReceive(ref_stream, ref_buf.data(),
                ref_buf.size() * sizeof(int16_t), 0);
          }
          for (size_t frame = 0; frame < frames; ++frame) {
            feed_buf[frame * channels] = mic_buf[frame];
            feed_buf[frame * channels + 1] = ref_buf[frame];
          }
        }
        afe_handle->feed(afe_data, feed_buf.data());
      }
      uplink_done_.store(true);
      return;
    }
  }

  std::array<int16_t, kFrameSamples> pcm{};
  while (running_.load()) {
    hal::AudioProvider* audio = nullptr;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      audio = audio_;
    }
    if (audio == nullptr) break;
    const size_t read_samples = audio->ReadMicPcm(pcm.data(), pcm.size());
    if (read_samples > 0) {
      PushUplinkPcm(pcm.data(), read_samples);
    } else {
      vTaskDelay(pdMS_TO_TICKS(10));
    }
  }
  uplink_done_.store(true);
}

void VoiceBridge::RunAfeFetchLoop() {
  const esp_afe_sr_iface_t* afe_handle = nullptr;
  esp_afe_sr_data_t* afe_data = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    afe_handle = afe_handle_;
    afe_data = afe_data_;
  }
  while (running_.load() && afe_handle != nullptr && afe_data != nullptr) {
    afe_fetch_result_t* res =
        afe_handle->fetch_with_delay(afe_data, pdMS_TO_TICKS(50));
    if (res == nullptr || res->ret_value == ESP_FAIL ||
        res->data == nullptr || res->data_size <= 0) {
      continue;
    }
    PushUplinkPcm(res->data,
        static_cast<size_t>(res->data_size) / sizeof(int16_t));
  }
  afe_fetch_done_.store(true);
}

void VoiceBridge::RunWsSendLoop() {
  std::array<int16_t, kFrameSamples> pcm{};
  while (running_.load()) {
    StreamBufferHandle_t stream = nullptr;
    httpd_handle_t server = nullptr;
    int fd = -1;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stream = uplink_stream_.handle;
      server = server_;
      fd = audio_fd_;
    }
    if (stream == nullptr) break;
    const size_t bytes =
        xStreamBufferReceive(stream, pcm.data(), kFrameBytes, pdMS_TO_TICKS(20));
    if (bytes >= sizeof(int16_t)) {
      SendUplinkPcmFrame(server, fd, pcm.data(), bytes / sizeof(int16_t));
    }
  }
  ws_send_done_.store(true);
}

void VoiceBridge::RunDownlinkLoop() {
  std::array<int16_t, kFrameSamples> pcm{};
  std::array<int16_t, kFrameSamples> silence{};
  while (running_.load()) {
    StreamBufferHandle_t stream = nullptr;
    StreamBufferHandle_t ref_stream = nullptr;
    hal::AudioProvider* audio = nullptr;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stream = downlink_stream_.handle;
      ref_stream = ref_stream_.handle;
      audio = audio_;
    }
    if (stream == nullptr || audio == nullptr) break;
    const size_t bytes =
        xStreamBufferReceive(stream, pcm.data(), kFrameBytes, 0);
    const bool has_pcm = bytes >= sizeof(int16_t);
    const size_t sample_count =
        has_pcm ? bytes / sizeof(int16_t) : kFrameSamples / 2;
    const int16_t* samples = has_pcm ? pcm.data() : silence.data();
    const TickType_t before = xTaskGetTickCount();
    const bool played = audio->SpeakerEnabled() &&
                        audio->WriteSpeakerPcm(samples, sample_count);
    const size_t ref_bytes = sample_count * sizeof(int16_t);
    if (ref_stream != nullptr &&
        xStreamBufferSpacesAvailable(ref_stream) >= ref_bytes) {
      xStreamBufferSend(ref_stream, played ? samples : silence.data(),
                        ref_bytes, 0);
    }
    if ((!has_pcm || !played) && xTaskGetTickCount() == before) {
      const TickType_t frame_ticks =
          pdMS_TO_TICKS(sample_count * 1000 / kVoiceSampleRateHz);
      vTaskDelay(std::max<TickType_t>(1, frame_ticks));
    }
  }
  downlink_done_.store(true);
}

}  // namespace lilygo_box::app
