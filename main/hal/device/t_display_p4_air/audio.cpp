/*
 * @Description: T-Display-P4-Air 音频硬件实现
 */
#include <unistd.h>

#include <algorithm>
#include <array>
#include <climits>
#include <cstdint>
#include <cstdio>

#include "audio/new_notification_010_c2_b16_s44100.h"
#include "base/logger.h"
#include "base/task.h"
#include "esp_codec_dev.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/device/common/camera_utils.h"
#include "hal/device/t_display_p4_air/device.h"

namespace lilygo_box::hal {
namespace device = lilygo_device_driver::t_display_p4_air::device;
namespace {

constexpr size_t kSpeakerPlaybackChunkBytes = 4096;
constexpr uint32_t kSpeakerPlaybackTaskStackBytes = 4 * 1024;
constexpr uint32_t kAudioFilePlaybackTaskStackBytes = 8 * 1024;
constexpr UBaseType_t kSpeakerPlaybackTaskPriority = 6;
constexpr uint32_t kPausedAudioReadyTimeoutMs = 1000;
constexpr uint32_t kPausedAudioReadyPollMs = 10;
constexpr uint32_t kSpeakerPlaybackSampleRateHz = 44100;
constexpr uint8_t kSpeakerPlaybackChannelCount = 2;
constexpr uint8_t kSpeakerPlaybackBitsPerSample = 16;
constexpr uint32_t kMicrophoneCaptureTaskStackBytes = 4 * 1024;
constexpr UBaseType_t kMicrophoneCaptureTaskPriority = 3;
constexpr size_t kMicrophoneReadSampleCount = 128;
constexpr uint32_t kMicrophoneReadRetryDelayMs = 10;
constexpr int kMicrophoneAverageFullScale = 1000;
constexpr int kMicrophonePeakFullScale = 4000;
constexpr int kMicrophoneLevelRiseDivisor = 4;
constexpr int kMicrophoneLevelFallDivisor = 8;
static_assert(
    kSpeakerPlaybackTaskPriority > camera_utils::kPreviewTaskPriority);

}  // namespace

bool TDisplayP4AirDevice::PlaySpeakerTone(size_t* bytes_written) {
  if (bytes_written != nullptr) {
    *bytes_written = 0;
  }

  if (!Configure(kSpeakerPlaybackSampleRateHz, kSpeakerPlaybackChannelCount,
          kSpeakerPlaybackBitsPerSample)) {
    LogMessage(
        LogLevel::kWarning, __FILE__, __LINE__, "Audio codec is unavailable\n");
    return false;
  }

  const auto* audio_data = reinterpret_cast<const uint8_t*>(c2_b16_s44100);
  const size_t audio_size = sizeof(c2_b16_s44100);
  speaker_.total_bytes.store(audio_size);
  const size_t frame_size =
      (kSpeakerPlaybackBitsPerSample / 8) * kSpeakerPlaybackChannelCount;
  const size_t duration_ms =
      ((audio_size / frame_size) * 1000U) / kSpeakerPlaybackSampleRateHz;

  LogMessage(LogLevel::kDebug, __FILE__, __LINE__,
      "Speaker playback: bytes=%u, sample_rate=%u, channels=%u, "
      "duration=%u ms\n",
      static_cast<unsigned int>(audio_size),
      static_cast<unsigned int>(kSpeakerPlaybackSampleRateHz),
      static_cast<unsigned int>(kSpeakerPlaybackChannelCount),
      static_cast<unsigned int>(duration_ms));

  size_t total_written = 0;
  while (total_written < audio_size && !speaker_.stop_requested.load() &&
         !speaker_.tone_overlay_stop_requested.load()) {
    const size_t write_size =
        std::min(kSpeakerPlaybackChunkBytes, audio_size - total_written);
    const int write_result =
        esp_codec_dev_write(driver_.es8390_output_codec_dev(),
            const_cast<uint8_t*>(audio_data + total_written),
            static_cast<int>(write_size));
    const size_t written = write_result == ESP_CODEC_DEV_OK ? write_size : 0;
    if (written == 0) {
      LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
          "Audio PCM write failed, written=%u/%u\n",
          static_cast<unsigned int>(total_written),
          static_cast<unsigned int>(audio_size));
      return false;
    }
    total_written += written;
    if (bytes_written != nullptr) {
      *bytes_written = total_written;
    }
    speaker_.bytes_written.store(total_written);
  }

  return true;
}

bool TDisplayP4AirDevice::StartSpeakerTone() {
  if (audio_stream_active_.load()) {
    return false;
  }
  if (speaker_.running.load()) {
    return StartPausedAudioSpeakerTone(false);
  }

  if (!TryAcquireAuxiliaryAudioOutput(AuxiliaryAudioOutput::kSpeakerTone)) {
    return false;
  }

  bool expected = false;
  if (!speaker_.running.compare_exchange_strong(expected, true)) {
    ReleaseAuxiliaryAudioOutput(AuxiliaryAudioOutput::kSpeakerTone);
    return false;
  }

  speaker_.completed.store(false);
  speaker_.success.store(false);
  speaker_.bytes_written.store(0);
  speaker_.total_bytes.store(sizeof(c2_b16_s44100));
  speaker_.loop_enabled.store(false);
  speaker_.stop_requested.store(false);
  speaker_.paused.store(false);
  speaker_.playback_kind.store(SpeakerState::PlaybackKind::kTone);

  const BaseType_t result = tasks::CreateInternal(SpeakerPlaybackTaskEntry,
      "speaker_play", kSpeakerPlaybackTaskStackBytes, this,
      kSpeakerPlaybackTaskPriority, nullptr);
  if (result != pdPASS) {
    speaker_.running.store(false);
    speaker_.completed.store(true);
    speaker_.playback_kind.store(SpeakerState::PlaybackKind::kNone);
    ReleaseAuxiliaryAudioOutput(AuxiliaryAudioOutput::kSpeakerTone);
    return false;
  }

  return true;
}

bool TDisplayP4AirDevice::StartSpeakerToneLoop() {
  if (audio_stream_active_.load()) {
    return false;
  }
  if (speaker_.tone_overlay_running.load()) {
    return speaker_.tone_overlay_loop_enabled.load();
  }
  if (speaker_.running.load()) {
    if (speaker_.playback_kind.load() ==
        SpeakerState::PlaybackKind::kToneLoop) {
      return true;
    }
    return StartPausedAudioSpeakerTone(true);
  }
  if (!TryAcquireAuxiliaryAudioOutput(AuxiliaryAudioOutput::kSpeakerTone)) {
    return false;
  }
  speaker_.loop_enabled.store(true);
  speaker_.stop_requested.store(false);

  bool expected = false;
  if (!speaker_.running.compare_exchange_strong(expected, true)) {
    ReleaseAuxiliaryAudioOutput(AuxiliaryAudioOutput::kSpeakerTone);
    return speaker_.playback_kind.load() ==
           SpeakerState::PlaybackKind::kToneLoop;
  }

  speaker_.completed.store(false);
  speaker_.success.store(false);
  speaker_.bytes_written.store(0);
  speaker_.total_bytes.store(sizeof(c2_b16_s44100));
  speaker_.paused.store(false);
  speaker_.playback_kind.store(SpeakerState::PlaybackKind::kToneLoop);

  const BaseType_t result = tasks::CreateInternal(SpeakerPlaybackTaskEntry,
      "speaker_loop", kSpeakerPlaybackTaskStackBytes, this,
      kSpeakerPlaybackTaskPriority, nullptr);
  if (result != pdPASS) {
    speaker_.running.store(false);
    speaker_.completed.store(true);
    speaker_.loop_enabled.store(false);
    speaker_.playback_kind.store(SpeakerState::PlaybackKind::kNone);
    ReleaseAuxiliaryAudioOutput(AuxiliaryAudioOutput::kSpeakerTone);
    return false;
  }

  return true;
}

bool TDisplayP4AirDevice::StopSpeakerToneLoop() {
  if (speaker_.tone_overlay_running.load() &&
      speaker_.tone_overlay_loop_enabled.load()) {
    speaker_.tone_overlay_stop_requested.store(true);
    speaker_.tone_overlay_loop_enabled.store(false);
    return true;
  }
  if (speaker_.playback_kind.load() != SpeakerState::PlaybackKind::kToneLoop) {
    return false;
  }
  speaker_.stop_requested.store(true);
  speaker_.loop_enabled.store(false);
  return true;
}

bool TDisplayP4AirDevice::SetSpeakerVolumePercent(int percent) {
  const int clamped_percent = std::clamp(percent, 0, 100);
  if (speaker_.volume_percent.load() == clamped_percent) {
    return true;
  }

  const bool audio_active =
      speaker_.running.load() || microphone_.running.load() ||
      audio_stream_active_.load();
  if (!audio_active) {
    // 音频未运行时只缓存音量，下一次启用编解码器时会自动恢复。
    speaker_.volume_percent.store(clamped_percent);
    return true;
  }

  if (!driver_.IsEs8390Ready() && !driver_.InitEs8390()) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__, "ES8390 init failed\n");
    return false;
  }
  if (!driver_.SetEs8390OperatingMode(
          TDisplayP4AirBoardDriver::Es8390OperatingMode::kActive)) {
    return false;
  }
  const bool result =
      esp_codec_dev_set_out_vol(driver_.es8390_output_codec_dev(),
          clamped_percent) == ESP_CODEC_DEV_OK;
  if (result) {
    speaker_.volume_percent.store(clamped_percent);
  }
  return result;
}

bool TDisplayP4AirDevice::ReadSpeakerToneStatus(SpeakerStatus* status) {
  if (status == nullptr) {
    return false;
  }

  const SpeakerState::PlaybackKind playback_kind =
      speaker_.playback_kind.load();
  const bool audio_file_running =
      playback_kind == SpeakerState::PlaybackKind::kAudioFile;
  status->running = speaker_.tone_overlay_running.load() ||
                    (speaker_.running.load() && !audio_file_running);
  status->completed = speaker_.completed.load();
  status->success = speaker_.success.load();
  status->bytes_written = speaker_.bytes_written.load();
  status->total_bytes = speaker_.total_bytes.load();
  return true;
}

bool TDisplayP4AirDevice::StartAudioFile(
    const char* path, uint32_t duration_ms) {
  if (path == nullptr || path[0] == '\0') {
    return false;
  }
  const AuxiliaryAudioOutput auxiliary_output =
      speaker_.auxiliary_output.load();
  if (auxiliary_output == AuxiliaryAudioOutput::kMicrophoneLoopback ||
      speaker_.tone_overlay_running.load() ||
      audio_stream_active_.load()) {
    return false;
  }
  if (speaker_.running.load()) {
    speaker_.stop_requested.store(true);
    speaker_.paused.store(false);
    for (int retry = 0; retry < 100 && speaker_.running.load(); ++retry) {
      vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (speaker_.running.load()) {
      return false;
    }
  }
  if (speaker_.auxiliary_output.load() != AuxiliaryAudioOutput::kNone) {
    return false;
  }

  bool expected = false;
  if (!speaker_.running.compare_exchange_strong(expected, true)) {
    return false;
  }
  if (speaker_.auxiliary_output.load() != AuxiliaryAudioOutput::kNone ||
      audio_stream_active_.load()) {
    speaker_.running.store(false);
    return false;
  }
  std::snprintf(
      speaker_.audio_file_path, sizeof(speaker_.audio_file_path), "%s", path);
  speaker_.loop_enabled.store(false);
  speaker_.stop_requested.store(false);
  speaker_.paused.store(false);
  speaker_.elapsed_ms.store(0);
  speaker_.duration_ms.store(duration_ms);
  speaker_.seek_requested.store(false);
  speaker_.seek_position_ms.store(0);
  speaker_.file_state.store(AudioFilePlaybackState::kPlaying);
  speaker_.playback_kind.store(SpeakerState::PlaybackKind::kAudioFile);

  const BaseType_t result = tasks::CreateDetached(AudioFilePlaybackTaskEntry,
      "audio_file", kAudioFilePlaybackTaskStackBytes, this,
      kSpeakerPlaybackTaskPriority, tasks::StackRegion::kPsram);
  if (result != pdPASS) {
    speaker_.running.store(false);
    speaker_.file_state.store(AudioFilePlaybackState::kError);
    speaker_.playback_kind.store(SpeakerState::PlaybackKind::kNone);
    return false;
  }
  return true;
}

bool TDisplayP4AirDevice::PauseAudioFile() {
  if (!speaker_.running.load() ||
      speaker_.playback_kind.load() != SpeakerState::PlaybackKind::kAudioFile ||
      speaker_.file_state.load() != AudioFilePlaybackState::kPlaying) {
    return false;
  }
  speaker_.pause_acknowledged.store(false);
  speaker_.paused.store(true);
  speaker_.file_state.store(AudioFilePlaybackState::kPaused);
  return true;
}

bool TDisplayP4AirDevice::ResumeAudioFile() {
  if (!speaker_.running.load() ||
      speaker_.playback_kind.load() != SpeakerState::PlaybackKind::kAudioFile ||
      speaker_.auxiliary_output.load() != AuxiliaryAudioOutput::kNone ||
      audio_stream_active_.load() ||
      speaker_.file_state.load() != AudioFilePlaybackState::kPaused) {
    return false;
  }
  speaker_.paused.store(false);
  speaker_.file_state.store(AudioFilePlaybackState::kPlaying);
  return true;
}

bool TDisplayP4AirDevice::SeekAudioFile(uint32_t position_ms) {
  if (!speaker_.running.load() ||
      speaker_.playback_kind.load() != SpeakerState::PlaybackKind::kAudioFile) {
    return false;
  }
  const uint32_t duration_ms = speaker_.duration_ms.load();
  if (duration_ms == 0) {
    return false;
  }
  const uint32_t clamped_position_ms = std::min(position_ms, duration_ms);
  speaker_.seek_position_ms.store(clamped_position_ms);
  speaker_.seek_requested.store(true);
  speaker_.elapsed_ms.store(clamped_position_ms);
  return true;
}

bool TDisplayP4AirDevice::StopAudioFile() {
  if (speaker_.playback_kind.load() != SpeakerState::PlaybackKind::kAudioFile) {
    return false;
  }
  speaker_.stop_requested.store(true);
  if (!speaker_.tone_overlay_running.load()) {
    speaker_.paused.store(false);
  }
  for (int i = 0; i < 100 && speaker_.running.load(); ++i) {
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  speaker_.file_state.store(AudioFilePlaybackState::kStopped);
  return true;
}

bool TDisplayP4AirDevice::ReadAudioFileStatus(AudioFilePlaybackStatus* status) {
  if (status == nullptr) {
    return false;
  }
  status->state = speaker_.file_state.load();
  status->elapsed_ms = speaker_.elapsed_ms.load();
  status->duration_ms = speaker_.duration_ms.load();
  return true;
}

void TDisplayP4AirDevice::SpeakerPlaybackTaskEntry(void* context) {
  auto* self = static_cast<TDisplayP4AirDevice*>(context);
  if (self != nullptr) {
    self->RunSpeakerPlaybackTask();
  }
  vTaskDelete(nullptr);
}

void TDisplayP4AirDevice::AudioFilePlaybackTaskEntry(void* context) {
  auto* self = static_cast<TDisplayP4AirDevice*>(context);
  if (self != nullptr) {
    self->RunSpeakerPlaybackTask();
  }
}

void TDisplayP4AirDevice::PausedAudioSpeakerToneTaskEntry(void* context) {
  auto* self = static_cast<TDisplayP4AirDevice*>(context);
  if (self != nullptr) {
    self->RunPausedAudioSpeakerToneTask();
  }
  vTaskDelete(nullptr);
}

void TDisplayP4AirDevice::RunSpeakerPlaybackTask() {
  if (speaker_.playback_kind.load() == SpeakerState::PlaybackKind::kAudioFile) {
    const audio::Mp3PlaybackResult result =
        audio::PlayMp3File(speaker_.audio_file_path, this);
    const bool completed = result == audio::Mp3PlaybackResult::kCompleted;
    const bool stopped = result == audio::Mp3PlaybackResult::kStopped;
    speaker_.paused.store(false);
    speaker_.stop_requested.store(false);
    speaker_.seek_requested.store(false);
    speaker_.file_state.store(completed
                                  ? AudioFilePlaybackState::kCompleted
                                  : (stopped ? AudioFilePlaybackState::kStopped
                                             : AudioFilePlaybackState::kError));
    speaker_.playback_kind.store(SpeakerState::PlaybackKind::kNone);
    speaker_.running.store(false);
    UpdateAudioCodecOperatingMode();
    return;
  }

  size_t bytes_written = 0;
  bool played = false;
  do {
    size_t current_written = 0;
    played = PlaySpeakerTone(&current_written) || played;
    bytes_written += current_written;
    speaker_.bytes_written.store(bytes_written);
  } while (speaker_.loop_enabled.load() && !speaker_.stop_requested.load());
  speaker_.success.store(played);
  speaker_.completed.store(true);
  speaker_.loop_enabled.store(false);
  speaker_.stop_requested.store(false);
  speaker_.playback_kind.store(SpeakerState::PlaybackKind::kNone);
  ReleaseAuxiliaryAudioOutput(AuxiliaryAudioOutput::kSpeakerTone);
  speaker_.running.store(false);
  UpdateAudioCodecOperatingMode();
}

bool TDisplayP4AirDevice::StartPausedAudioSpeakerTone(bool loop_enabled) {
  if (speaker_.playback_kind.load() != SpeakerState::PlaybackKind::kAudioFile ||
      speaker_.file_state.load() != AudioFilePlaybackState::kPaused) {
    return false;
  }

  if (!TryAcquireAuxiliaryAudioOutput(AuxiliaryAudioOutput::kSpeakerTone)) {
    return false;
  }

  bool expected = false;
  if (!speaker_.tone_overlay_running.compare_exchange_strong(expected, true)) {
    ReleaseAuxiliaryAudioOutput(AuxiliaryAudioOutput::kSpeakerTone);
    return false;
  }
  speaker_.tone_overlay_loop_enabled.store(loop_enabled);
  speaker_.tone_overlay_stop_requested.store(false);
  speaker_.completed.store(false);
  speaker_.success.store(false);
  speaker_.bytes_written.store(0);
  speaker_.total_bytes.store(sizeof(c2_b16_s44100));

  const BaseType_t result = tasks::CreateInternal(PausedAudioSpeakerToneTaskEntry,
      "speaker_overlay", kSpeakerPlaybackTaskStackBytes, this,
      kSpeakerPlaybackTaskPriority, nullptr);
  if (result != pdPASS) {
    speaker_.tone_overlay_loop_enabled.store(false);
    speaker_.tone_overlay_running.store(false);
    speaker_.completed.store(true);
    ReleaseAuxiliaryAudioOutput(AuxiliaryAudioOutput::kSpeakerTone);
    return false;
  }
  return true;
}

void TDisplayP4AirDevice::RunPausedAudioSpeakerToneTask() {
  const bool pause_ready = WaitForPausedAudioFile();

  const uint32_t paused_sample_rate_hz = speaker_.sample_rate_hz.load();
  size_t total_bytes_written = 0;
  bool played = false;
  if (pause_ready && !speaker_.tone_overlay_stop_requested.load() &&
      !speaker_.stop_requested.load()) {
    do {
      size_t bytes_written = 0;
      played = PlaySpeakerTone(&bytes_written) || played;
      total_bytes_written += bytes_written;
      speaker_.bytes_written.store(total_bytes_written);
    } while (speaker_.tone_overlay_loop_enabled.load() &&
             !speaker_.tone_overlay_stop_requested.load() &&
             !speaker_.stop_requested.load());
  }
  const bool output_restored =
      !pause_ready ||
      Configure(paused_sample_rate_hz, kSpeakerPlaybackChannelCount,
          kSpeakerPlaybackBitsPerSample);
  speaker_.bytes_written.store(total_bytes_written);
  speaker_.success.store(played && output_restored);
  speaker_.completed.store(true);
  speaker_.tone_overlay_loop_enabled.store(false);
  speaker_.tone_overlay_stop_requested.store(false);
  speaker_.tone_overlay_running.store(false);
  ReleaseAuxiliaryAudioOutput(AuxiliaryAudioOutput::kSpeakerTone);
  if (speaker_.stop_requested.load()) {
    speaker_.paused.store(false);
  }
}

bool TDisplayP4AirDevice::TryAcquireAuxiliaryAudioOutput(
    AuxiliaryAudioOutput output) {
  AuxiliaryAudioOutput expected = AuxiliaryAudioOutput::kNone;
  return output != AuxiliaryAudioOutput::kNone &&
         speaker_.auxiliary_output.compare_exchange_strong(expected, output);
}

void TDisplayP4AirDevice::ReleaseAuxiliaryAudioOutput(
    AuxiliaryAudioOutput output) {
  speaker_.auxiliary_output.compare_exchange_strong(
      output, AuxiliaryAudioOutput::kNone);
}

bool TDisplayP4AirDevice::WaitForPausedAudioFile() {
  for (uint32_t elapsed_ms = 0; elapsed_ms < kPausedAudioReadyTimeoutMs;
      elapsed_ms += kPausedAudioReadyPollMs) {
    if (!speaker_.running.load() || !speaker_.paused.load() ||
        speaker_.stop_requested.load() ||
        speaker_.playback_kind.load() !=
            SpeakerState::PlaybackKind::kAudioFile ||
        speaker_.file_state.load() != AudioFilePlaybackState::kPaused) {
      return false;
    }
    if (speaker_.pause_acknowledged.load()) {
      return true;
    }
    vTaskDelay(pdMS_TO_TICKS(kPausedAudioReadyPollMs));
  }
  return speaker_.running.load() && speaker_.paused.load() &&
         !speaker_.stop_requested.load() &&
         speaker_.playback_kind.load() ==
             SpeakerState::PlaybackKind::kAudioFile &&
         speaker_.file_state.load() == AudioFilePlaybackState::kPaused &&
         speaker_.pause_acknowledged.load();
}

bool TDisplayP4AirDevice::UpdateAudioCodecOperatingMode() {
  const bool audio_active =
      speaker_.running.load() || microphone_.running.load() ||
      audio_stream_active_.load();
  const auto mode = audio_active
                        ? TDisplayP4AirBoardDriver::Es8390OperatingMode::kActive
                        : TDisplayP4AirBoardDriver::Es8390OperatingMode::kSleep;
  const bool mode_set = driver_.SetEs8390OperatingMode(mode);
  if (!mode_set || !audio_active) {
    speaker_.sample_rate_hz.store(0);
    return mode_set;
  }
  if (speaker_.sample_rate_hz.load() == 0) {
    speaker_.sample_rate_hz.store(device::es8390::kSampleRate);
  }
  return esp_codec_dev_set_out_vol(driver_.es8390_output_codec_dev(),
             speaker_.volume_percent.load()) == ESP_CODEC_DEV_OK;
}

bool TDisplayP4AirDevice::Configure(
    uint32_t sample_rate_hz, uint8_t channel_count, uint8_t bits_per_sample) {
  if ((channel_count != 1 && channel_count != 2) ||
      bits_per_sample != kSpeakerPlaybackBitsPerSample || sample_rate_hz == 0) {
    return false;
  }
  if (!driver_.IsEs8390Ready()) {
    speaker_.sample_rate_hz.store(0);
    if (!driver_.InitEs8390()) return false;
  }
  if (!UpdateAudioCodecOperatingMode()) {
    return false;
  }
  esp_codec_dev_handle_t output = driver_.es8390_output_codec_dev();
  esp_codec_dev_handle_t input = driver_.es8390_input_codec_dev();
  if (output == nullptr || input == nullptr) {
    return false;
  }
  if (speaker_.sample_rate_hz.load() == sample_rate_hz) {
    return true;
  }

  esp_codec_dev_sample_info_t sample_info = {
      .bits_per_sample = bits_per_sample,
      .channel = channel_count,
      .channel_mask = static_cast<uint16_t>(
          channel_count == 1 ? ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0)
                             : ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0) |
                                   ESP_CODEC_DEV_MAKE_CHANNEL_MASK(1)),
      .sample_rate = sample_rate_hz,
      .mclk_multiple = device::es8390::kMclkMultiple,
  };
  if (esp_codec_dev_close(input) != ESP_CODEC_DEV_OK ||
      esp_codec_dev_close(output) != ESP_CODEC_DEV_OK ||
      esp_codec_dev_open(output, &sample_info) != ESP_CODEC_DEV_OK ||
      esp_codec_dev_open(input, &sample_info) != ESP_CODEC_DEV_OK) {
    driver_.SetEs8390OperatingMode(
        TDisplayP4AirBoardDriver::Es8390OperatingMode::kSleep);
    speaker_.sample_rate_hz.store(0);
    return false;
  }
  speaker_.sample_rate_hz.store(sample_rate_hz);
  return true;
}

bool TDisplayP4AirDevice::WaitUntilReady() {
  const uint32_t paused_sample_rate_hz = speaker_.sample_rate_hz.load();
  if (speaker_.paused.load() && !speaker_.stop_requested.load()) {
    speaker_.pause_acknowledged.store(true);
  }
  while (speaker_.paused.load() && !speaker_.stop_requested.load()) {
    vTaskDelay(pdMS_TO_TICKS(20));
  }
  speaker_.pause_acknowledged.store(false);
  if (speaker_.stop_requested.load()) {
    return false;
  }
  if (paused_sample_rate_hz != 0 &&
      speaker_.sample_rate_hz.load() != paused_sample_rate_hz &&
      !Configure(paused_sample_rate_hz, kSpeakerPlaybackChannelCount,
                 kSpeakerPlaybackBitsPerSample)) {
    return false;
  }
  return true;
}

bool TDisplayP4AirDevice::TakeSeekRequest(uint32_t* position_ms) {
  if (position_ms == nullptr || !speaker_.seek_requested.exchange(false)) {
    return false;
  }
  *position_ms = speaker_.seek_position_ms.load();
  return true;
}

bool TDisplayP4AirDevice::Write(const uint8_t* data, size_t size) {
  if (data == nullptr || size == 0) {
    return false;
  }
  if (!driver_.IsEs8390Ready() ||
      driver_.es8390_output_codec_dev() == nullptr) {
    return false;
  }
  size_t total_written = 0;
  while (total_written < size) {
    if (!WaitUntilReady()) {
      return false;
    }
    const size_t write_size =
        std::min(kSpeakerPlaybackChunkBytes, size - total_written);
    const int write_result =
        esp_codec_dev_write(driver_.es8390_output_codec_dev(),
            const_cast<uint8_t*>(data + total_written),
            static_cast<int>(write_size));
    const size_t written = write_result == ESP_CODEC_DEV_OK ? write_size : 0;
    if (written == 0) {
      return false;
    }
    total_written += written;
  }
  return true;
}

void TDisplayP4AirDevice::UpdateProgress(uint32_t elapsed_ms) {
  const uint32_t duration_ms = speaker_.duration_ms.load();
  speaker_.elapsed_ms.store(
      duration_ms == 0 ? elapsed_ms : std::min(elapsed_ms, duration_ms));
}

bool TDisplayP4AirDevice::StartMicrophone() {
  if (audio_stream_active_.load()) {
    return false;
  }
  bool expected = false;
  if (!microphone_.running.compare_exchange_strong(expected, true)) {
    return !microphone_.stop_requested.load();
  }

  microphone_.stop_requested.store(false);
  microphone_.level_percent.store(0);
  microphone_.peak_sample.store(0);
  microphone_.bytes_read.store(0);
  if (!SetAudioAdcToDac(false)) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Failed to activate the microphone capture path\n");
    microphone_.running.store(false);
    UpdateAudioCodecOperatingMode();
    return false;
  }

  const BaseType_t result = tasks::CreateInternal(MicrophoneCaptureTaskEntry,
      "mic_capture", kMicrophoneCaptureTaskStackBytes, this,
      kMicrophoneCaptureTaskPriority, nullptr);
  if (result != pdPASS) {
    microphone_.running.store(false);
    microphone_.stop_requested.store(true);
    UpdateAudioCodecOperatingMode();
    return false;
  }

  return true;
}

bool TDisplayP4AirDevice::StopMicrophone() {
  microphone_.stop_requested.store(true);
  microphone_.level_percent.store(0);
  microphone_.peak_sample.store(0);
  if (!driver_.IsEs8390Ready()) {
    microphone_.adc_to_dac_enabled.store(false);
    ReleaseAuxiliaryAudioOutput(AuxiliaryAudioOutput::kMicrophoneLoopback);
    return true;
  }
  return SetAudioAdcToDac(false);
}

bool TDisplayP4AirDevice::SetAudioAdcToDac(bool enable) {
  if (enable && audio_stream_active_.load()) {
    return false;
  }
  if (enable && microphone_.adc_to_dac_enabled.load()) {
    return true;
  }
  if (enable && !microphone_.running.load()) {
    return false;
  }

  if (enable) {
    if (!TryAcquireAuxiliaryAudioOutput(
            AuxiliaryAudioOutput::kMicrophoneLoopback)) {
      return false;
    }
    if (speaker_.running.load() && !WaitForPausedAudioFile()) {
      ReleaseAuxiliaryAudioOutput(AuxiliaryAudioOutput::kMicrophoneLoopback);
      return false;
    }
  }

  const bool previous_enabled = microphone_.adc_to_dac_enabled.exchange(enable);
  const bool codec_ready = driver_.IsEs8390Ready() || driver_.InitEs8390();
  if (!UpdateAudioCodecOperatingMode() || !codec_ready) {
    microphone_.adc_to_dac_enabled.store(previous_enabled);
    if (enable) {
      ReleaseAuxiliaryAudioOutput(AuxiliaryAudioOutput::kMicrophoneLoopback);
    }
    UpdateAudioCodecOperatingMode();
    return false;
  }

  if (!enable) {
    ReleaseAuxiliaryAudioOutput(AuxiliaryAudioOutput::kMicrophoneLoopback);
  }

  return true;
}

bool TDisplayP4AirDevice::ReadMicrophoneStatus(MicrophoneStatus* status) {
  if (status == nullptr) {
    return false;
  }

  status->running = microphone_.running.load();
  status->adc_to_dac_enabled = microphone_.adc_to_dac_enabled.load();
  status->level_percent = microphone_.level_percent.load();
  status->peak_sample = microphone_.peak_sample.load();
  status->bytes_read = microphone_.bytes_read.load();
  return true;
}

void TDisplayP4AirDevice::MicrophoneCaptureTaskEntry(void* context) {
  auto* self = static_cast<TDisplayP4AirDevice*>(context);
  if (self != nullptr) {
    self->RunMicrophoneCaptureTask();
  }
  vTaskDelete(nullptr);
}

void TDisplayP4AirDevice::RunMicrophoneCaptureTask() {
  std::array<int16_t, kMicrophoneReadSampleCount> samples = {};
  while (!microphone_.stop_requested.load()) {
    const size_t requested_bytes = samples.size() * sizeof(samples[0]);
    const int read_result = esp_codec_dev_read(driver_.es8390_input_codec_dev(),
        samples.data(), static_cast<int>(requested_bytes));
    const size_t read_bytes =
        read_result == ESP_CODEC_DEV_OK ? requested_bytes : 0;
    if (read_bytes > 0) {
      microphone_.bytes_read.fetch_add(read_bytes);

      int peak_sample = 0;
      int64_t absolute_sum = 0;
      const size_t sample_count = read_bytes / sizeof(samples[0]);
      for (size_t i = 0; i < sample_count && i < samples.size(); ++i) {
        const int sample = samples[i];
        const int absolute_sample = sample < 0 ? -sample : sample;
        absolute_sum += absolute_sample;
        peak_sample = std::max(peak_sample, absolute_sample);
      }

      const int average_sample =
          sample_count == 0 ? 0 : absolute_sum / static_cast<int>(sample_count);
      const int average_level_percent =
          std::min(100, (average_sample * 100) / kMicrophoneAverageFullScale);
      const int peak_level_percent =
          std::min(100, (peak_sample * 100) / kMicrophonePeakFullScale);
      const int target_level_percent =
          std::max(average_level_percent, peak_level_percent);
      const int current_level_percent = microphone_.level_percent.load();
      const int difference = target_level_percent - current_level_percent;
      const int divisor = difference > 0 ? kMicrophoneLevelRiseDivisor
                                         : kMicrophoneLevelFallDivisor;
      int level_percent = current_level_percent + difference / divisor;
      if (level_percent == current_level_percent && difference != 0) {
        level_percent += difference > 0 ? 1 : -1;
      }
      microphone_.peak_sample.store(peak_sample);
      microphone_.level_percent.store(level_percent);

      if (microphone_.adc_to_dac_enabled.load()) {
        const auto* pcm_data = reinterpret_cast<const uint8_t*>(samples.data());
        size_t written_bytes = 0;
        while (written_bytes < read_bytes &&
               microphone_.adc_to_dac_enabled.load() &&
               !microphone_.stop_requested.load()) {
          const int write_result =
              esp_codec_dev_write(driver_.es8390_output_codec_dev(),
                  const_cast<uint8_t*>(pcm_data + written_bytes),
                  static_cast<int>(read_bytes - written_bytes));
          const size_t written =
              write_result == ESP_CODEC_DEV_OK ? read_bytes - written_bytes : 0;
          if (written == 0) {
            LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
                "Microphone PCM loopback write failed\n");
            microphone_.adc_to_dac_enabled.store(false);
            ReleaseAuxiliaryAudioOutput(
                AuxiliaryAudioOutput::kMicrophoneLoopback);
            UpdateAudioCodecOperatingMode();
            break;
          }
          written_bytes += written;
        }
      }
    } else {
      vTaskDelay(pdMS_TO_TICKS(kMicrophoneReadRetryDelayMs));
    }
  }

  microphone_.adc_to_dac_enabled.store(false);
  ReleaseAuxiliaryAudioOutput(AuxiliaryAudioOutput::kMicrophoneLoopback);
  microphone_.level_percent.store(0);
  microphone_.peak_sample.store(0);
  microphone_.running.store(false);
  UpdateAudioCodecOperatingMode();
}

bool TDisplayP4AirDevice::OpenAudioStream(const AudioStreamConfig& config) {
  if (config.channels != 1 ||
      config.bits_per_sample != kSpeakerPlaybackBitsPerSample ||
      config.sample_rate_hz == 0) {
    return false;
  }
  if (microphone_.running.load()) {
    StopMicrophone();
    for (int retry = 0; retry < 50 && microphone_.running.load(); ++retry) {
      vTaskDelay(pdMS_TO_TICKS(10));
    }
  }
  if (speaker_.tone_overlay_running.load()) {
    speaker_.tone_overlay_stop_requested.store(true);
    speaker_.tone_overlay_loop_enabled.store(false);
    for (int retry = 0; retry < 50 && speaker_.tone_overlay_running.load();
         ++retry) {
      vTaskDelay(pdMS_TO_TICKS(10));
    }
  }
  if (speaker_.running.load() &&
      speaker_.playback_kind.load() != SpeakerState::PlaybackKind::kAudioFile) {
    speaker_.stop_requested.store(true);
    speaker_.loop_enabled.store(false);
    for (int retry = 0; retry < 50 && speaker_.running.load(); ++retry) {
      vTaskDelay(pdMS_TO_TICKS(10));
    }
  }
  if (speaker_.running.load() &&
      speaker_.playback_kind.load() == SpeakerState::PlaybackKind::kAudioFile &&
      speaker_.paused.load()) {
    WaitForPausedAudioFile();
  }
  audio_stream_active_.store(true);
  if (!Configure(config.sample_rate_hz, kSpeakerPlaybackChannelCount,
                 config.bits_per_sample)) {
    CloseAudioStream();
    return false;
  }
  return true;
}

void TDisplayP4AirDevice::CloseAudioStream() {
  audio_stream_active_.store(false);
  UpdateAudioCodecOperatingMode();
}

size_t TDisplayP4AirDevice::ReadMicPcm(int16_t* mono_samples,
                                       size_t max_samples) {
  if (mono_samples == nullptr || max_samples == 0 ||
      driver_.es8390_input_codec_dev() == nullptr) {
    return 0;
  }
  size_t total = 0;
  std::array<int16_t, 512> stereo{};
  while (total < max_samples) {
    const size_t frames = std::min(max_samples - total, stereo.size() / 2);
    const size_t bytes = frames * 2 * sizeof(int16_t);
    if (esp_codec_dev_read(driver_.es8390_input_codec_dev(), stereo.data(),
                           static_cast<int>(bytes)) != ESP_CODEC_DEV_OK) {
      break;
    }
    for (size_t i = 0; i < frames; ++i) {
      mono_samples[total + i] = stereo[i * 2];
    }
    total += frames;
  }
  return total;
}

size_t TDisplayP4AirDevice::ReadMicWithReferencePcm(
    int16_t* interleaved_mic_ref, size_t max_frames) {
  constexpr size_t kBytesPerFrame = 2 * sizeof(int16_t);
  auto input = driver_.es8390_input_codec_dev();
  if (input == nullptr || interleaved_mic_ref == nullptr || max_frames == 0 ||
      max_frames > static_cast<size_t>(INT_MAX) / kBytesPerFrame) {
    return 0;
  }
  const int bytes = static_cast<int>(max_frames * kBytesPerFrame);
  return esp_codec_dev_read(input, interleaved_mic_ref, bytes) == ESP_CODEC_DEV_OK
             ? max_frames
             : 0;
}

bool TDisplayP4AirDevice::WriteSpeakerPcm(const int16_t* mono_samples,
                                          size_t sample_count) {
  if (mono_samples == nullptr || sample_count == 0) return false;
  if (!SpeakerEnabled()) return true;
  if (driver_.es8390_output_codec_dev() == nullptr) return false;
  std::array<int16_t, 512> stereo{};
  size_t offset = 0;
  while (offset < sample_count) {
    const size_t frames = std::min(sample_count - offset, stereo.size() / 2);
    for (size_t i = 0; i < frames; ++i) {
      const int16_t sample = mono_samples[offset + i];
      stereo[i * 2] = sample;
      stereo[i * 2 + 1] = sample;
    }
    const size_t bytes = frames * 2 * sizeof(int16_t);
    if (esp_codec_dev_write(driver_.es8390_output_codec_dev(), stereo.data(),
                            static_cast<int>(bytes)) != ESP_CODEC_DEV_OK) {
      return false;
    }
    offset += frames;
  }
  return true;
}

}  // namespace lilygo_box::hal
