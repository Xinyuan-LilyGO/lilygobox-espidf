/*
 * @Description: AI 语音对话桥接实现：双向 16kHz PCM 流与焦点安全释放
 */
#include "app/voice_bridge.h"

#include <algorithm>
#include <array>
#include <cstring>

#include "base/logger.h"
#include "base/task.h"
#include "freertos/task.h"

namespace lilygo_box::app {
namespace {

constexpr uint32_t kVoiceSampleRateHz = 16000;
constexpr uint8_t kVoiceChannels = 1;
constexpr uint8_t kVoiceBitsPerSample = 16;
constexpr size_t kFrameSamples = 320;  // 20 ms @ 16 kHz
constexpr size_t kFrameBytes = kFrameSamples * sizeof(int16_t);
constexpr size_t kDownlinkBufferBytes = 16 * 1024;
constexpr uint32_t kVoiceTaskStackBytes = 6 * 1024;
constexpr UBaseType_t kVoiceTaskPriority = 5;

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
    if (downlink_stream_ == nullptr) {
      downlink_stream_ = xStreamBufferCreate(kDownlinkBufferBytes, kFrameBytes);
    } else {
      xStreamBufferReset(downlink_stream_);
    }
    if (downlink_stream_ == nullptr) {
      manager->ReleaseAiVoice();
      return "busy_hardware";
    }
    running_.store(true);
    uplink_done_.store(false);
    downlink_done_.store(false);
    snapshot_.active = true;
    snapshot_.state = (initial_state != nullptr && initial_state[0] != '\0')
                          ? initial_state
                          : "listening";
    if (agent_name != nullptr) snapshot_.agent_name = agent_name;
    ++snapshot_.revision;
  }

  if (tasks::CreateInternal(UplinkTaskEntry, "ai_uplink", kVoiceTaskStackBytes,
                            this, kVoiceTaskPriority, nullptr) != pdPASS) {
    uplink_done_.store(true);
    StopSession();
    return "busy_hardware";
  }
  if (tasks::CreateInternal(DownlinkTaskEntry, "ai_downlink",
                            kVoiceTaskStackBytes, this, kVoiceTaskPriority,
                            nullptr) != pdPASS) {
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
  for (int i = 0; i < 40 && (!uplink_done_.load() || !downlink_done_.load());
       ++i) {
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (downlink_stream_ != nullptr) {
      xStreamBufferReset(downlink_stream_);
    }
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
    stream = downlink_stream_;
  }
  if (stream != nullptr) {
    xStreamBufferSend(stream, data, length, 0);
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
  vTaskDelete(nullptr);
}

void VoiceBridge::DownlinkTaskEntry(void* context) {
  static_cast<VoiceBridge*>(context)->RunDownlinkLoop();
  vTaskDelete(nullptr);
}

void VoiceBridge::RunUplinkLoop() {
  std::array<int16_t, kFrameSamples> pcm{};
  while (running_.load()) {
    hal::AudioProvider* audio = nullptr;
    httpd_handle_t server = nullptr;
    int fd = -1;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      audio = audio_;
      server = server_;
      fd = audio_fd_;
    }
    if (audio == nullptr) break;
    const size_t read_samples = audio->ReadMicPcm(pcm.data(), pcm.size());
    if (read_samples > 0 && server != nullptr && fd >= 0) {
      httpd_ws_frame_t frame = {};
      frame.type = HTTPD_WS_TYPE_BINARY;
      frame.payload = reinterpret_cast<uint8_t*>(pcm.data());
      frame.len = read_samples * sizeof(int16_t);
      httpd_ws_send_frame_async(server, fd, &frame);
    } else {
      vTaskDelay(pdMS_TO_TICKS(10));
    }
  }
  uplink_done_.store(true);
}

void VoiceBridge::RunDownlinkLoop() {
  std::array<int16_t, kFrameSamples> pcm{};
  while (running_.load()) {
    StreamBufferHandle_t stream = nullptr;
    hal::AudioProvider* audio = nullptr;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stream = downlink_stream_;
      audio = audio_;
    }
    if (stream == nullptr || audio == nullptr) break;
    const size_t bytes =
        xStreamBufferReceive(stream, pcm.data(), kFrameBytes, pdMS_TO_TICKS(20));
    if (bytes >= sizeof(int16_t)) {
      audio->WriteSpeakerPcm(pcm.data(), bytes / sizeof(int16_t));
    }
  }
  downlink_done_.store(true);
}

}  // namespace lilygo_box::app
