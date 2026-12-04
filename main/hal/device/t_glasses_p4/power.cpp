/*
 * @Description: T-Glasses-P4 按键、屏幕息屏与关机深度睡眠控制
 */
#include "base/logger.h"
#include "esp_attr.h"
#include "esp_sleep.h"
#include "hal/device/t_glasses_p4/device.h"

namespace lilygo_box::hal {
namespace gpio = lilygo_device_driver::t_glasses_p4::gpio;
namespace {

constexpr uint64_t kPowerOffMonitorWakeIntervalUs = 5ULL * 1000 * 1000;
constexpr uint32_t kPowerOffStartupHoldMs = 2000;
constexpr uint32_t kPowerOffButtonPollMs = 20;
constexpr uint32_t kPowerOffButtonReleaseTimeoutMs = 3000;
// 仅在深度睡眠期间保留，用于插入 USB 后显示充电页面。
RTC_DATA_ATTR bool g_power_off_external_power_present = false;

}  // 匿名命名空间

bool TGlassesP4Device::InitializePowerButton() {
  if (power_button_initialized_) return true;
  power_button_initialized_ =
      tool_ != nullptr &&
      tool_->SetGpioMode(gpio::button::kPower,
                         cpp_bus_driver::PlatformHal::GpioMode::kInput,
                         cpp_bus_driver::PlatformHal::GpioStatus::kPullup);
  return power_button_initialized_;
}

bool TGlassesP4Device::InitializeVolumeButtons() {
  if (volume_buttons_initialized_) return true;
  volume_buttons_initialized_ =
      tool_ != nullptr &&
      tool_->SetGpioMode(gpio::button::kEsp32p4Boot,
                         cpp_bus_driver::PlatformHal::GpioMode::kInput,
                         cpp_bus_driver::PlatformHal::GpioStatus::kPullup) &&
      tool_->SetGpioMode(gpio::button::kKey,
                         cpp_bus_driver::PlatformHal::GpioMode::kInput,
                         cpp_bus_driver::PlatformHal::GpioStatus::kPullup);
  return volume_buttons_initialized_;
}

bool TGlassesP4Device::ReadPowerButtonPressed(bool* pressed) {
  if (pressed == nullptr || !power_button_initialized_ || tool_ == nullptr) {
    return false;
  }
  // 应用层已有消抖和长按逻辑，负责短按锁屏、唤醒及长按电源菜单；此处仅提供低电平有效的 GPIO 状态。
  *pressed = !tool_->GpioRead(gpio::button::kPower);
  return true;
}

bool TGlassesP4Device::ReadVolumeUpButtonPressed(bool* pressed) {
  if (pressed == nullptr || !volume_buttons_initialized_ || tool_ == nullptr) {
    return false;
  }
  *pressed = !tool_->GpioRead(gpio::button::kEsp32p4Boot);
  return true;
}

bool TGlassesP4Device::ReadVolumeDownButtonPressed(bool* pressed) {
  if (pressed == nullptr || !volume_buttons_initialized_ || tool_ == nullptr) {
    return false;
  }
  *pressed = !tool_->GpioRead(gpio::button::kKey);
  return true;
}

bool TGlassesP4Device::IsPowerButtonHeldForStartup() {
  bool pressed = false;
  if (!InitializePowerButton() || !ReadPowerButtonPressed(&pressed) ||
      !pressed) {
    return false;
  }
  for (uint32_t elapsed = 0; elapsed < kPowerOffStartupHoldMs;
       elapsed += kPowerOffButtonPollMs) {
    vTaskDelay(pdMS_TO_TICKS(kPowerOffButtonPollMs));
    if (!ReadPowerButtonPressed(&pressed) || !pressed) return false;
  }
  return true;
}

void TGlassesP4Device::WaitForPowerButtonRelease() {
  bool pressed = false;
  for (uint32_t elapsed = 0; elapsed < kPowerOffButtonReleaseTimeoutMs;
       elapsed += kPowerOffButtonPollMs) {
    if (!ReadPowerButtonPressed(&pressed) || !pressed) return;
    vTaskDelay(pdMS_TO_TICKS(kPowerOffButtonPollMs));
  }
}

bool TGlassesP4Device::ConfigurePowerOffWakeSources() {
  return esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL) == ESP_OK &&
         esp_sleep_enable_timer_wakeup(kPowerOffMonitorWakeIntervalUs) ==
             ESP_OK &&
         esp_deep_sleep_enable_gpio_wakeup(uint64_t{1} << gpio::button::kPower,
                                           ESP_GPIO_WAKEUP_GPIO_LOW) == ESP_OK;
}

bool TGlassesP4Device::ConfigureDeepSleepGpioIsolation() {
  bool result = driver_.SetEsp32c5ResetLevel(false);
  result &= driver_.SetEsp32c5PowerEnabled(false);
  result &= driver_.SetAudioPowerEnabled(false);
  // 严禁在软件中主动关闭 3.3V，避免 I2C 上拉失电后残压导致总线从设备锁死；3.3V 由电源芯片统一关断。
  esp_sleep_config_gpio_isolate();
  esp_sleep_enable_gpio_switch(true);
  return result;
}

PowerOffBootAction TGlassesP4Device::PreparePowerOffDeepSleep() {
  WaitForPowerButtonRelease();
  if (!ConfigurePowerOffWakeSources()) return PowerOffBootAction::kFailed;
  bool sleep_prepared = driver_.PrepareMinimalDriversForPowerOff();
  sleep_prepared &= ConfigureDeepSleepGpioIsolation();
  if (!sleep_prepared)
    return PowerOffBootAction::kFailed;
  return PowerOffBootAction::kEnterDeepSleep;
}

PowerOffBootAction TGlassesP4Device::PreparePowerOffShippingMode() {
  WaitForPowerButtonRelease();
  if (!ConfigurePowerOffWakeSources()) return PowerOffBootAction::kFailed;
  if (driver_.chip().bq25896 != nullptr) {
    driver_.chip().bq25896->EnterShipMode(
        cpp_bus_driver::Bq2589x::BatfetTurnOffDelay::kImmediate);
  }
  bool sleep_prepared = driver_.PrepareMinimalDriversForPowerOff();
  sleep_prepared &= ConfigureDeepSleepGpioIsolation();
  if (!sleep_prepared)
    return PowerOffBootAction::kFailed;
  return PowerOffBootAction::kEnterDeepSleep;
}

PowerOffBootAction TGlassesP4Device::ResolvePowerOffBoot(
    bool power_off_requested) {
  if (!driver_.InitMinimal() || !InitializePowerButton()) {
    return PowerOffBootAction::kFailed;
  }
  if (!power_off_requested) {
    g_power_off_external_power_present = false;
    return PowerOffBootAction::kContinueStartup;
  }
  if (IsPowerButtonHeldForStartup()) {
    g_power_off_external_power_present = false;
    return PowerOffBootAction::kContinueStartup;
  }
  cpp_bus_driver::Bq2589x::ChipStatus charger;
  if (!driver_.chip().bq25896->GetChipStatus(charger)) {
    return PowerOffBootAction::kFailed;
  }
  if (!charger.power_good) {
    g_power_off_external_power_present = false;
    return PreparePowerOffShippingMode();
  }
  const auto cause = esp_sleep_get_wakeup_cause();
  const bool button_wakeup = cause == ESP_SLEEP_WAKEUP_GPIO &&
                             (esp_sleep_get_gpio_wakeup_status() &
                              (uint64_t{1} << gpio::button::kPower)) != 0;
  const bool show_charging =
      charger.power_good && (!g_power_off_external_power_present ||
                             button_wakeup || cause != ESP_SLEEP_WAKEUP_TIMER);
  g_power_off_external_power_present = charger.power_good;
  if (show_charging) return PowerOffBootAction::kShowChargingScreen;
  return PreparePowerOffDeepSleep();
}

PowerOffAction TGlassesP4Device::RequestPowerOff() {
  return RequestPowerOffInternal(true);
}

PowerOffAction TGlassesP4Device::RequestPowerOffFromChargingScreen() {
  return RequestPowerOffInternal(false);
}

PowerOffAction TGlassesP4Device::RequestPowerOffInternal(
    bool prepare_device_services) {
  if (!driver_.IsBq25896Ready()) return PowerOffAction::kFailed;
  cpp_bus_driver::Bq2589x::ChipStatus charger;
  if (!driver_.chip().bq25896->GetChipStatus(charger))
    return PowerOffAction::kFailed;
  WaitForPowerButtonRelease();
  if (!ConfigurePowerOffWakeSources()) return PowerOffAction::kFailed;
  if (prepare_device_services && !PrepareForPowerOff())
    return PowerOffAction::kFailed;
  g_power_off_external_power_present = charger.power_good;
  if (prepare_device_services && charger.power_good) {
    return PowerOffAction::kShowChargingScreen;
  }
  if (!driver_.PrepareDriversForPowerOff()) {
    return PowerOffAction::kFailed;
  }
  if (!driver_.InitPower() || !driver_.InitBq25896()) {
    bool sleep_prepared = driver_.PrepareMinimalDriversForPowerOff();
    sleep_prepared &= ConfigureDeepSleepGpioIsolation();
    return sleep_prepared ? PowerOffAction::kEnterDeepSleep
                          : PowerOffAction::kFailed;
  }
  cpp_bus_driver::Bq2589x::ChipStatus final_charger;
  if (driver_.chip().bq25896->GetChipStatus(final_charger)) {
    charger = final_charger;
  }
  g_power_off_external_power_present = charger.power_good;
  if (!charger.power_good) {
    // 电源键已连接 BQ25896 QON；无外接供电时进入运输模式切断 BATFET（看门狗已在驱动初始化关闭）。
    driver_.chip().bq25896->EnterShipMode(
        cpp_bus_driver::Bq2589x::BatfetTurnOffDelay::kImmediate);
  }
  if (!driver_.PrepareMinimalDriversForPowerOff() ||
      !ConfigureDeepSleepGpioIsolation()) {
    return PowerOffAction::kFailed;
  }
  return PowerOffAction::kEnterDeepSleep;
}

bool TGlassesP4Device::CutBatteryPowerForShutdown() {
  using cpp_bus_driver::Bq2589x;
  const bool temporary_init = !driver_.IsBq25896Ready();
  const bool ready = !temporary_init ||
                     (driver_.InitPower() && driver_.InitBq25896());
  bool result = ready && driver_.chip().bq25896->EnterShipMode(
                             Bq2589x::BatfetTurnOffDelay::kImmediate);
  if (result) {
    // 若当前仍插着 USB，等待拔除 USB 后在无 VBUS 状态下再次下发立即断开 BATFET，
    // 防止部分硬件/时序下拔出 USB 后 BAT 仍保持导通导致电池被深睡眠耗尽。
    Bq2589x::ChipStatus charger;
    while (driver_.chip().bq25896->GetChipStatus(charger) &&
           charger.power_good) {
      vTaskDelay(pdMS_TO_TICKS(200));
    }
    result = driver_.chip().bq25896->EnterShipMode(
        Bq2589x::BatfetTurnOffDelay::kImmediate);
  }
  if (temporary_init) {
    result &= driver_.DeinitBq25896();
    result &= driver_.DeinitPower();
    result &= ConfigureDeepSleepGpioIsolation();
  }
  return result;
}

bool TGlassesP4Device::EnterDeviceSleep(bool deep_sleep) {
  if (!deep_sleep) {
    if (!WaitForScreenReady() ||
        !driver_.chip().s023msafjf10111e1->SetBrightnessGain(0))
      return false;
  // AVDD1 与摄像头及其外部时钟共用，不能通过断电重启切换。
    screen_sleeping_ = true;
    return true;
  }
  if (!PrepareForPowerOff() || !driver_.PrepareDriversForPowerOff() ||
      !ConfigureDeepSleepGpioIsolation())
    return false;
  return true;
}

bool TGlassesP4Device::ExitDeviceSleep(bool deep_sleep) {
  if (deep_sleep || !WaitForScreenReady()) return false;
  if (!driver_.chip().s023msafjf10111e1->SetBrightnessGain(
          (brightness_percent_ * 256 + 50) / 100))
    return false;
  screen_sleeping_ = false;
  return true;
}

bool TGlassesP4Device::PrepareForPowerOff() {
  bool result = true;
  if (speaker_.running.load()) {
    if (speaker_.playback_kind.load() ==
        SpeakerState::PlaybackKind::kAudioFile) {
      result &= StopAudioFile();
    } else {
      speaker_.stop_requested.store(true);
      speaker_.loop_enabled.store(false);
    }
  }
  speaker_.tone_overlay_stop_requested.store(true);
  speaker_.tone_overlay_loop_enabled.store(false);
  if (microphone_.running.load() || microphone_.adc_to_dac_enabled.load()) {
    result &= StopMicrophone();
  }
  CloseAudioStream();
  if (camera_preview_.task_active.load() ||
      camera_preview_.initialized.load()) {
    result &= StopCameraPreview();
  }
  if (radio_.active || radio_.transmitting) result &= DeactivateRadio();
  result &= SetImuEnabled(false);
  result &= SetWifiEnabled(false);
  result &= StopUsbStorage();
  result &= WaitForPowerOffTasks();
  return result;
}

bool TGlassesP4Device::WaitForPowerOffTasks() {
  for (int elapsed = 0; elapsed < kPowerOffTaskTimeoutMs;
       elapsed += kPowerOffTaskPollMs) {
    if (!speaker_.running.load() && !speaker_.tone_overlay_running.load() &&
        !audio_tone_active_.load() && !haptic_.running.load() &&
        !microphone_.running.load() && !camera_preview_.task_active.load() &&
        !wifi_.init_task_running.load() && !wifi_.scan_task_running.load() &&
        !wifi_.connect_task_running.load()) {
      return true;
    }
    vTaskDelay(pdMS_TO_TICKS(kPowerOffTaskPollMs));
  }
  return false;
}

}  // 命名空间 lilygo_box::hal
