/*
 * @Description: AW86224 触觉反馈公共控制器实现
 */
#include "hal/device/common/aw86224_haptic_controller.h"

#include <algorithm>
#include <utility>

#include "base/logger.h"
#include "base/task.h"
#include "cpp_bus_driver.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace lilygo_box::hal {
namespace {

constexpr uint32_t kHapticPlaybackTaskStackBytes = 4 * 1024;
constexpr UBaseType_t kHapticPlaybackTaskPriority = 3;
constexpr uint32_t kVibrationPreviewPlayMs = 10;
constexpr uint32_t kVibrationPreviewMinIntervalMs = 45;

}  // namespace

Aw86224HapticController::Aw86224HapticController(Callbacks callbacks)
    : callbacks_(std::move(callbacks)) {}

bool Aw86224HapticController::EnsureHardwareReady() {
  if (!callbacks_.ensure_ready || !callbacks_.ensure_ready()) {
    LogMessage(
        LogLevel::kWarning, __FILE__, __LINE__, "Aw86224 init retry failed\n");
    return false;
  }
  return true;
}

bool Aw86224HapticController::ReadWaveformCount(uint8_t* waveform_count) {
  if (waveform_count != nullptr) {
    *waveform_count = 0;
  }
  if (!EnsureHardwareReady()) {
    return false;
  }
  const auto info = cpp_bus_driver::Aw862xx::GetRamWaveformInfo(
      cpp_bus_driver::Aw862xx::RamWaveformLibrary::kRam12k041230_235);
  if (waveform_count != nullptr) {
    *waveform_count = info.waveform_count;
  }
  return info.waveform_count > 0;
}

bool Aw86224HapticController::PlayWaveform(uint8_t waveform_sequence_number,
    uint8_t loop_count, uint8_t gain, bool auto_brake) {
  waveform_sequence_number_.store(waveform_sequence_number);
  loop_count_.store(std::clamp<uint8_t>(loop_count, 1, 16));
  gain_.store(gain);
  auto_brake_.store(auto_brake);

  const uint32_t now_ms =
      static_cast<uint32_t>(xTaskGetTickCount() * portTICK_PERIOD_MS);
  const uint32_t last_preview_ms = last_preview_ms_.load();
  if (running_.load() ||
      now_ms - last_preview_ms < kVibrationPreviewMinIntervalMs) {
    return true;
  }
  last_preview_ms_.store(now_ms);

  bool expected = false;
  if (!running_.compare_exchange_strong(expected, true)) {
    return true;
  }

  const BaseType_t result = tasks::CreateDetached(PlaybackTaskEntry,
      "haptic_play", kHapticPlaybackTaskStackBytes, this,
      kHapticPlaybackTaskPriority);
  if (result != pdPASS) {
    running_.store(false);
    return false;
  }
  return true;
}

void Aw86224HapticController::PlaybackTaskEntry(void* context) {
  auto* self = static_cast<Aw86224HapticController*>(context);
  if (self != nullptr) {
    self->RunPlaybackTask();
  }
}

void Aw86224HapticController::RunPlaybackTask() {
  if (!EnsureHardwareReady()) {
    running_.store(false);
    return;
  }

  cpp_bus_driver::Aw862xx* chip =
      callbacks_.get_chip ? callbacks_.get_chip() : nullptr;
  if (chip == nullptr) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Aw86224 chip handle is null\n");
    running_.store(false);
    return;
  }

  const uint8_t sequence = waveform_sequence_number_.load();
  const uint8_t loop_count = loop_count_.load();
  const uint8_t gain = gain_.load();
  const bool auto_brake = auto_brake_.load();
  LogMessage(LogLevel::kDebug, __FILE__, __LINE__,
      "Aw86224 vibration playback: sequence=%u loop=%u gain=%u auto_brake=%u\n",
      static_cast<unsigned int>(sequence),
      static_cast<unsigned int>(loop_count), static_cast<unsigned int>(gain),
      static_cast<unsigned int>(auto_brake ? 1 : 0));

  const bool needs_configure = !ram_playback_configured_ ||
                               configured_sequence_number_ != sequence ||
                               configured_loop_count_ != loop_count ||
                               configured_auto_brake_ != auto_brake;
  if (needs_configure) {
    if (!chip->ConfigureRamPlaybackWaveform(
            sequence, loop_count - 1, gain, auto_brake)) {
      LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
          "Aw86224 ConfigureRamPlaybackWaveform failed, sequence=%u\n",
          static_cast<unsigned int>(sequence));
      if (callbacks_.set_standby) {
        callbacks_.set_standby();
      }
      running_.store(false);
      return;
    }
    ram_playback_configured_ = true;
    configured_sequence_number_ = sequence;
    configured_loop_count_ = loop_count;
    configured_auto_brake_ = auto_brake;
    configured_gain_ = gain;
  } else if (configured_gain_ != gain) {
    if (!chip->SetRrtModeGain(gain)) {
      LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
          "Aw86224 SetRrtModeGain failed, gain=%u\n",
          static_cast<unsigned int>(gain));
      running_.store(false);
      return;
    }
    configured_gain_ = gain;
  }

  if (!chip->StartRamPlaybackWaveform()) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Aw86224 StartRamPlaybackWaveform failed, sequence=%u\n",
        static_cast<unsigned int>(sequence));
    if (callbacks_.set_standby) {
      callbacks_.set_standby();
    }
    running_.store(false);
    return;
  }

  vTaskDelay(pdMS_TO_TICKS(kVibrationPreviewPlayMs));

  if (callbacks_.set_standby && !callbacks_.set_standby()) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Aw86224 standby failed, sequence=%u\n",
        static_cast<unsigned int>(sequence));
  }

  running_.store(false);
}

}  // namespace lilygo_box::hal
