/*
 * @Description: T-Display-P4-Air 电源与 OTG 硬件实现
 */
#include <cstdint>

#include "base/logger.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_err.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/device/t_display_p4_air/device.h"

namespace lilygo_box::hal {
namespace gpio = lilygo_device_driver::t_display_p4_air::gpio;
namespace {

// 关机充电状态每 5 秒短暂唤醒一次，仅用于检查 USB 是否已经拔出。
constexpr uint64_t kPowerOffMonitorWakeIntervalUs = 5ULL * 1000 * 1000;
constexpr uint32_t kPowerOffStartupHoldMs = 2 * 1000;
constexpr uint32_t kPowerOffButtonPollMs = 20;
constexpr uint32_t kPowerOffButtonReleaseTimeoutMs = 3000;
constexpr uint32_t kPowerOffRtcMagic = 0x504F4646;  // "POFF"

// RTC 内存只跨越深度睡眠保留，用于避免每次 5 秒巡检都点亮充电界面。
RTC_DATA_ATTR uint32_t g_power_off_rtc_magic = 0;
RTC_DATA_ATTR bool g_power_off_charging_screen_pending = false;

}  // namespace

bool TDisplayP4AirDevice::InitializePowerButton() {
  if (power_button_initialized_) {
    return true;
  }
  if (tool_ == nullptr) {
    return false;
  }

  power_button_initialized_ = tool_->SetGpioMode(gpio::button::kPower,
      cpp_bus_driver::PlatformHal::GpioMode::kInput,
      cpp_bus_driver::PlatformHal::GpioStatus::kPullup);
  return power_button_initialized_;
}

bool TDisplayP4AirDevice::InitializeVolumeButtons() {
  if (volume_buttons_initialized_) {
    return true;
  }
  if (tool_ == nullptr) {
    return false;
  }

  volume_buttons_initialized_ =
      tool_->SetGpioMode(gpio::button::kEsp32p4Boot,
          cpp_bus_driver::PlatformHal::GpioMode::kInput,
          cpp_bus_driver::PlatformHal::GpioStatus::kPullup) &&
      tool_->SetGpioMode(gpio::button::kKey,
          cpp_bus_driver::PlatformHal::GpioMode::kInput,
          cpp_bus_driver::PlatformHal::GpioStatus::kPullup);
  return volume_buttons_initialized_;
}

bool TDisplayP4AirDevice::IsPowerButtonHeldForStartup() {
  if (!InitializePowerButton()) {
    return false;
  }

  bool pressed = false;
  if (!ReadPowerButtonPressed(&pressed) || !pressed) {
    return false;
  }

  uint32_t held_ms = 0;
  while (held_ms < kPowerOffStartupHoldMs) {
    vTaskDelay(pdMS_TO_TICKS(kPowerOffButtonPollMs));
    held_ms += kPowerOffButtonPollMs;
    if (!ReadPowerButtonPressed(&pressed) || !pressed) {
      return false;
    }
  }
  return true;
}

void TDisplayP4AirDevice::WaitForPowerButtonRelease() {
  if (!InitializePowerButton()) {
    return;
  }

  bool pressed = false;
  for (uint32_t waited_ms = 0; waited_ms < kPowerOffButtonReleaseTimeoutMs;
      waited_ms += kPowerOffButtonPollMs) {
    if (!ReadPowerButtonPressed(&pressed) || !pressed) {
      return;
    }
    vTaskDelay(pdMS_TO_TICKS(kPowerOffButtonPollMs));
  }
  LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
      "Power button remained pressed before power-off deep sleep\n");
}

/**
 * @brief 配置外设信号 GPIO 的睡眠高阻隔离（保持 3.3V 不在软件中关闭）
 * @return 睡眠引脚配置成功返回 true
 */
bool TDisplayP4AirDevice::ConfigureDeepSleepGpioIsolation() {
  // 严禁在软件中关闭外设 3.3V，防止降压后出现 ~1V 残压导致共享 I2C 从设备锁死；
  // 3.3V 断电统一由电源芯片（AXP517 运输模式）负责，此处仅配置深睡眠 GPIO 高阻隔离。
  esp_sleep_config_gpio_isolate();
  esp_sleep_enable_gpio_switch(true);
  return true;
}

bool TDisplayP4AirDevice::ConfigurePowerOffWakeSources() {
  const esp_err_t disable_result =
      esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
  if (disable_result != ESP_OK) {
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "Disable previous sleep wake sources failed: %s (%#X)\n",
        esp_err_to_name(disable_result), static_cast<unsigned>(disable_result));
    return false;
  }

  const esp_err_t timer_result =
      esp_sleep_enable_timer_wakeup(kPowerOffMonitorWakeIntervalUs);
  if (timer_result != ESP_OK) {
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "Enable power-off timer wakeup failed: %s (%#X)\n",
        esp_err_to_name(timer_result), static_cast<unsigned>(timer_result));
    return false;
  }

  const uint64_t power_button_mask =
      uint64_t{1} << static_cast<unsigned>(gpio::button::kPower);
  const esp_err_t gpio_result = esp_deep_sleep_enable_gpio_wakeup(
      power_button_mask, ESP_GPIO_WAKEUP_GPIO_LOW);
  if (gpio_result != ESP_OK) {
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "Enable power button deep-sleep wakeup failed: %s (%#X)\n",
        esp_err_to_name(gpio_result), static_cast<unsigned>(gpio_result));
    return false;
  }
  return true;
}

PowerOffBootAction TDisplayP4AirDevice::PreparePowerOffDeepSleep() {
  WaitForPowerButtonRelease();
  if (!ConfigurePowerOffWakeSources()) {
    return PowerOffBootAction::kFailed;
  }
  bool sleep_prepared = driver_.PrepareMinimalDriversForPowerOff();
  sleep_prepared &= ConfigureDeepSleepGpioIsolation();
  if (!sleep_prepared) {
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "Prepare minimal power management path and GPIO isolation failed\n");
  }
  return PowerOffBootAction::kEnterDeepSleep;
}

PowerOffBootAction TDisplayP4AirDevice::PreparePowerOffShippingMode() {
  WaitForPowerButtonRelease();
  if (!ConfigurePowerOffWakeSources()) {
    return PowerOffBootAction::kFailed;
  }
  const bool shipping_mode_enabled =
      driver_.IsAxp517Ready() && driver_.chip().axp517 != nullptr &&
      driver_.chip().axp517->SetShippingModeEnable(true);
  bool sleep_prepared = driver_.PrepareMinimalDriversForPowerOff();
  sleep_prepared &= ConfigureDeepSleepGpioIsolation();
  if (!shipping_mode_enabled) {
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "Enter AXP517 shipping mode failed; retrying after timer wakeup\n");
  }
  if (!sleep_prepared) {
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "Prepare AXP517 shipping-mode path failed\n");
  }
  return PowerOffBootAction::kEnterDeepSleep;
}

bool TDisplayP4AirDevice::ReadPowerButtonPressed(bool* pressed) {
  if (pressed == nullptr || !power_button_initialized_ || tool_ == nullptr) {
    return false;
  }

  // 电源键使用上拉输入，按下时把 GPIO 拉低。
  *pressed = !tool_->GpioRead(gpio::button::kPower);
  return true;
}

bool TDisplayP4AirDevice::ReadVolumeUpButtonPressed(bool* pressed) {
  if (pressed == nullptr || !volume_buttons_initialized_ || tool_ == nullptr) {
    return false;
  }

  // BOOT 音量加按键使用上拉输入，按下时把 GPIO 拉低。
  *pressed = !tool_->GpioRead(gpio::button::kEsp32p4Boot);
  return true;
}

bool TDisplayP4AirDevice::ReadVolumeDownButtonPressed(bool* pressed) {
  if (pressed == nullptr || !volume_buttons_initialized_ || tool_ == nullptr) {
    return false;
  }

  // KEY1 音量减按键使用上拉输入，按下时把 GPIO 拉低。
  *pressed = !tool_->GpioRead(gpio::button::kKey);
  return true;
}

PowerOffBootAction TDisplayP4AirDevice::ResolvePowerOffBoot(
    bool power_off_requested) {
  if (!driver_.InitMinimal() || !InitializePowerButton() ||
      !driver_.IsAxp517Ready() || driver_.chip().axp517 == nullptr) {
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "Initialize AXP517 power-off boot path failed\n");
    return PowerOffBootAction::kFailed;
  }

  auto& axp517 = *driver_.chip().axp517;
  cpp_bus_driver::Axp517::Status chip_status0;
  if (!axp517.GetStatus(chip_status0)) {
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "Read AXP517 VBUS status during power-off boot failed\n");
    driver_.PrepareMinimalDriversForPowerOff();
    return PowerOffBootAction::kFailed;
  }

  cpp_bus_driver::Axp517::InterruptStatus irq_status;
  const bool irq_ready = axp517.GetInterruptStatus(irq_status);
  const bool axp_long_press =
      irq_ready &&
      irq_status.Has(cpp_bus_driver::Axp517::Irq::kPowerKeyLongPress);
  const bool axp_short_press =
      irq_ready &&
      irq_status.Has(cpp_bus_driver::Axp517::Irq::kPowerKeyShortPress);
  const bool vbus_inserted =
      irq_ready && irq_status.Has(cpp_bus_driver::Axp517::Irq::kVbusInserted);
  if (!axp517.ClearAllIrqs()) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Clear AXP517 power-off boot IRQ flags failed\n");
  }

  const bool external_power_present = chip_status0.vbus_good;
  const esp_sleep_wakeup_cause_t wakeup_cause = esp_sleep_get_wakeup_cause();
  const uint64_t power_button_mask =
      uint64_t{1} << static_cast<unsigned>(gpio::button::kPower);
  const bool power_button_wakeup =
      wakeup_cause == ESP_SLEEP_WAKEUP_GPIO &&
      (esp_sleep_get_gpio_wakeup_status() & power_button_mask) != 0;
  const esp_reset_reason_t reset_reason = esp_reset_reason();
  const bool usb_power_on = !power_off_requested && external_power_present &&
                            reset_reason == ESP_RST_POWERON && vbus_inserted;

  LogMessage(LogLevel::kInfo, __FILE__, __LINE__,
      "Resolve Air power-off boot: requested=%d, reset=%d, wakeup=%d, "
      "vbus=%d, button=%d, usb_insert=%d\n",
      power_off_requested ? 1 : 0, static_cast<int>(reset_reason),
      static_cast<int>(wakeup_cause), external_power_present ? 1 : 0,
      power_button_wakeup ? 1 : 0, vbus_inserted ? 1 : 0);

  if (!power_off_requested && !usb_power_on) {
    g_power_off_rtc_magic = 0;
    g_power_off_charging_screen_pending = false;
    return PowerOffBootAction::kContinueStartup;
  }

  // 定时器与按键可能同时触发，开机长按应在所有唤醒原因之前取得优先级。
  if (axp_long_press || IsPowerButtonHeldForStartup()) {
    g_power_off_rtc_magic = 0;
    g_power_off_charging_screen_pending = false;
    LogMessage(LogLevel::kInfo, __FILE__, __LINE__,
        "Long power-button press accepted; continuing normal startup\n");
    return PowerOffBootAction::kContinueStartup;
  }

  if (!external_power_present) {
    g_power_off_rtc_magic = kPowerOffRtcMagic;
    g_power_off_charging_screen_pending = true;
    return PreparePowerOffShippingMode();
  }

  if (usb_power_on || power_button_wakeup || axp_short_press) {
    g_power_off_rtc_magic = kPowerOffRtcMagic;
    g_power_off_charging_screen_pending = false;
    return PowerOffBootAction::kShowChargingScreen;
  }

  if (wakeup_cause == ESP_SLEEP_WAKEUP_TIMER) {
    if (g_power_off_rtc_magic == kPowerOffRtcMagic &&
        g_power_off_charging_screen_pending) {
      g_power_off_charging_screen_pending = false;
      return PowerOffBootAction::kShowChargingScreen;
    }
    return PreparePowerOffDeepSleep();
  }

  g_power_off_rtc_magic = kPowerOffRtcMagic;
  g_power_off_charging_screen_pending = false;
  return PowerOffBootAction::kShowChargingScreen;
}

PowerOffAction TDisplayP4AirDevice::RequestPowerOff() {
  return RequestPowerOffInternal(true);
}

PowerOffAction TDisplayP4AirDevice::RequestPowerOffFromChargingScreen() {
  return RequestPowerOffInternal(false);
}

PowerOffAction TDisplayP4AirDevice::RequestPowerOffInternal(
    bool prepare_device_services) {
  if (!driver_.IsAxp517Ready() || driver_.chip().axp517 == nullptr) {
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "Power off through AXP517 failed: device unavailable\n");
    return PowerOffAction::kFailed;
  }

  auto& axp517 = *driver_.chip().axp517;
  cpp_bus_driver::Axp517::Status chip_status0;
  if (!axp517.GetStatus(chip_status0)) {
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "Read AXP517 VBUS status before power off failed\n");
    return PowerOffAction::kFailed;
  }
  bool external_power_present = chip_status0.vbus_good;

  // 先准备两种唤醒源，避免 USB 在外设关闭期间插入时落入运输模式等待死区。
  WaitForPowerButtonRelease();
  if (!ConfigurePowerOffWakeSources()) {
    return PowerOffAction::kFailed;
  }
  if (!axp517.ClearAllIrqs()) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Clear AXP517 IRQ flags before power off failed\n");
  }

  if (prepare_device_services && !PrepareForPowerOff()) {
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "Prepare Air device for power off failed\n");
    // 不再访问可能仍由应用任务占用的硬件，定时唤醒后重新处理关机状态。
    g_power_off_rtc_magic = kPowerOffRtcMagic;
    g_power_off_charging_screen_pending = true;
    return PowerOffAction::kEnterDeepSleep;
  }

  cpp_bus_driver::Axp517::Status pre_hardware_shutdown_status0;
  if (axp517.GetStatus(pre_hardware_shutdown_status0)) {
    external_power_present = pre_hardware_shutdown_status0.vbus_good;
  } else {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Re-read AXP517 VBUS status before hardware shutdown failed; "
        "using previous state\n");
  }

  if (prepare_device_services && external_power_present) {
    g_power_off_rtc_magic = kPowerOffRtcMagic;
    g_power_off_charging_screen_pending = false;
    return PowerOffAction::kShowChargingScreen;
  }

  if (!driver_.PrepareDriversForPowerOff()) {
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "Prepare Air board hardware for power off failed\n");
    // 不再访问可能仍由初始化任务占用的硬件，定时唤醒后重新处理关机状态。
    g_power_off_rtc_magic = kPowerOffRtcMagic;
    g_power_off_charging_screen_pending = true;
    return PowerOffAction::kEnterDeepSleep;
  }

  // 完整清理已释放 AXP517 与 XL9535，但保留外设 3.3V。重新建立最小
  // 电源管理路径后才能读取供电状态和请求运输模式，最后统一隔离断电。
  if (!driver_.InitPower() || !driver_.InitAxp517()) {
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "Restore Air power management path after hardware shutdown failed\n");
    bool sleep_prepared = driver_.PrepareMinimalDriversForPowerOff();
    sleep_prepared &= ConfigureDeepSleepGpioIsolation();
    if (!sleep_prepared) {
      LogMessage(LogLevel::kError, __FILE__, __LINE__,
          "Clean up power management path and isolate GPIOs failed\n");
    }
    g_power_off_rtc_magic = kPowerOffRtcMagic;
    g_power_off_charging_screen_pending = true;
    return PowerOffAction::kEnterDeepSleep;
  }

  cpp_bus_driver::Axp517::Status final_chip_status0;
  if (axp517.GetStatus(final_chip_status0)) {
    external_power_present = final_chip_status0.vbus_good;
  } else {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Re-read AXP517 VBUS status after hardware shutdown failed; "
        "using previous state\n");
  }

  if (external_power_present) {
    if (g_power_off_rtc_magic != kPowerOffRtcMagic) {
      g_power_off_rtc_magic = kPowerOffRtcMagic;
      g_power_off_charging_screen_pending = true;
    }
    LogMessage(LogLevel::kInfo, __FILE__, __LINE__,
        "External power present; entering power-off charging deep sleep\n");
    bool sleep_prepared = driver_.PrepareMinimalDriversForPowerOff();
    sleep_prepared &= ConfigureDeepSleepGpioIsolation();
    if (!sleep_prepared) {
      LogMessage(LogLevel::kError, __FILE__, __LINE__,
          "Prepare power management path and GPIO isolation failed\n");
    }
    return PowerOffAction::kEnterDeepSleep;
  }

  // 若运输模式执行瞬间 USB 插入导致未断电，下次定时唤醒应显示充电页。
  g_power_off_rtc_magic = kPowerOffRtcMagic;
  g_power_off_charging_screen_pending = true;
  LogMessage(LogLevel::kInfo, __FILE__, __LINE__,
      "Battery-only power off; entering AXP517 shipping mode\n");
  const bool shipping_mode_enabled = axp517.SetShippingModeEnable(true);
  bool sleep_prepared = driver_.PrepareMinimalDriversForPowerOff();
  sleep_prepared &= ConfigureDeepSleepGpioIsolation();
  if (!shipping_mode_enabled) {
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "Enter AXP517 shipping mode failed; retrying after timer wakeup\n");
  }
  if (!sleep_prepared) {
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "Prepare power management path after shipping-mode request failed\n");
  }
  // 正常情况下 BATFET 会立即断开；深度睡眠是 USB 同时插入时的安全后备。
  return PowerOffAction::kEnterDeepSleep;
}

bool TDisplayP4AirDevice::CutBatteryPowerForShutdown() {
  const bool temporary_init = !driver_.IsAxp517Ready();
  bool ready = !temporary_init;
  if (temporary_init && driver_.InitPower()) {
    // 3.3V 刚由深睡眠隔离恢复上电，等待 I2C 上拉稳定后再访问 AXP517。
    vTaskDelay(pdMS_TO_TICKS(50));
    ready = driver_.InitAxp517();
  }
  bool result = ready && driver_.chip().axp517->SetShippingModeEnable(true);
  if (result) {
    // 若当前仍接有外部供电，等待拔除后再下发运输模式，确保无 VBUS 时彻底切断电池供电。
    cpp_bus_driver::Axp517::Status status;
    while (driver_.chip().axp517->GetStatus(status) && status.vbus_good) {
      vTaskDelay(pdMS_TO_TICKS(200));
    }
    result = driver_.chip().axp517->SetShippingModeEnable(true);
  }
  if (temporary_init) {
    result &= driver_.DeinitAxp517();
    result &= driver_.DeinitPower();
    result &= ConfigureDeepSleepGpioIsolation();
  }
  return result;
}

bool TDisplayP4AirDevice::SetOtgPowerEnabled(bool enabled) {
  if (otg_.mutex == nullptr ||
      xSemaphoreTake(otg_.mutex, pdMS_TO_TICKS(kOtgMutexTimeoutMs)) != pdTRUE) {
    return false;
  }

  auto* axp517 =
      driver_.IsAxp517Ready() ? driver_.chip().axp517.get() : nullptr;
  bool result = axp517 != nullptr || !enabled;
  if (axp517 == nullptr) {
    otg_.source_role_enabled = false;
    otg_.power_output_enabled = false;
  } else if (!enabled) {
    otg_.source_role_enabled = false;
    result = SetOtgPowerOutputEnabledLocked(false);
    result &= axp517->SetVbusDetectEnable(true);
    result &= axp517->SetTypeCRole(cpp_bus_driver::Axp517::TypeCRole::kSink);
  } else {
    bool external_power_present = false;
    result = ReadExternalPowerPresentLocked(&external_power_present);
    if (result && external_power_present) {
      otg_.source_role_enabled = false;
      bool safe_state_result = SetOtgPowerOutputEnabledLocked(false);
      safe_state_result &=
          axp517->SetTypeCRole(cpp_bus_driver::Axp517::TypeCRole::kSink);
      if (!safe_state_result) {
        LogMessage(LogLevel::kError, __FILE__, __LINE__,
            "Keep OTG disabled while external power is present failed\n");
      }
      result = false;
    } else if (result) {
      result = SetOtgPowerOutputEnabledLocked(false);
      result &= axp517->SetVbusDetectEnable(true);
      result &=
          axp517->SetTypeCRole(cpp_bus_driver::Axp517::TypeCRole::kDualRole);
      if (result) {
        otg_.source_role_enabled = true;
        result = UpdateOtgPowerStateLocked();
      } else {
        otg_.source_role_enabled = false;
        SetOtgPowerOutputEnabledLocked(false);
        axp517->SetTypeCRole(cpp_bus_driver::Axp517::TypeCRole::kSink);
      }
    }
  }

  xSemaphoreGive(otg_.mutex);
  return result;
}

bool TDisplayP4AirDevice::UpdateOtgPowerState() {
  if (otg_.mutex == nullptr ||
      xSemaphoreTake(otg_.mutex, pdMS_TO_TICKS(kOtgMutexTimeoutMs)) != pdTRUE) {
    return false;
  }
  const bool result = driver_.IsAxp517Ready() &&
                      driver_.chip().axp517 != nullptr &&
                      UpdateOtgPowerStateLocked();
  xSemaphoreGive(otg_.mutex);
  return result;
}

bool TDisplayP4AirDevice::ReadExternalPowerPresent(bool* present) {
  if (present == nullptr || otg_.mutex == nullptr ||
      xSemaphoreTake(otg_.mutex, pdMS_TO_TICKS(kOtgMutexTimeoutMs)) != pdTRUE) {
    return false;
  }
  const bool result = driver_.IsAxp517Ready() &&
                      driver_.chip().axp517 != nullptr &&
                      ReadExternalPowerPresentLocked(present);
  xSemaphoreGive(otg_.mutex);
  return result;
}

bool TDisplayP4AirDevice::SetOtgPowerOutputEnabledLocked(bool enabled) {
  auto* axp517 = driver_.chip().axp517.get();
  if (axp517 == nullptr) {
    return false;
  }
  if (otg_.power_output_enabled == enabled) {
    return true;
  }

  if (enabled) {
    if (!axp517->SetBoostEnable(true) || !axp517->SetRbfetForceEnable(true)) {
      axp517->SetRbfetForceEnable(false);
      axp517->SetBoostEnable(false);
      otg_.power_output_enabled = false;
      return false;
    }
  } else {
    bool result = axp517->SetRbfetForceEnable(false);
    result &= axp517->SetBoostEnable(false);
    if (!result) {
      return false;
    }
  }

  otg_.power_output_enabled = enabled;
  LogMessage(LogLevel::kInfo, __FILE__, __LINE__,
      enabled ? "OTG reverse-power output enabled\n"
              : "OTG reverse-power output disabled\n");
  return true;
}

bool TDisplayP4AirDevice::ReadExternalPowerPresentLocked(bool* present) {
  auto* axp517 = driver_.chip().axp517.get();
  if (axp517 == nullptr) {
    return false;
  }
  cpp_bus_driver::Axp517::CcStatus connection_status;
  cpp_bus_driver::Axp517::Status chip_status;
  if (!axp517->GetCcStatus(connection_status) ||
      !axp517->GetStatus(chip_status)) {
    return false;
  }
  *present = connection_status.sink_attached ||
             (!otg_.power_output_enabled && chip_status.vbus_good);
  return true;
}

bool TDisplayP4AirDevice::UpdateOtgPowerStateLocked() {
  auto* axp517 = driver_.chip().axp517.get();
  if (axp517 == nullptr) {
    return false;
  }
  if (!otg_.source_role_enabled) {
    return SetOtgPowerOutputEnabledLocked(false);
  }

  cpp_bus_driver::Axp517::CcStatus connection_status;
  cpp_bus_driver::Axp517::Status chip_status;
  if (!axp517->GetCcStatus(connection_status) ||
      !axp517->GetStatus(chip_status)) {
    return false;
  }
  const bool external_power_present =
      connection_status.sink_attached ||
      (!otg_.power_output_enabled && chip_status.vbus_good);
  if (external_power_present) {
    otg_.source_role_enabled = false;
    bool result = SetOtgPowerOutputEnabledLocked(false);
    result &= axp517->SetTypeCRole(cpp_bus_driver::Axp517::TypeCRole::kSink);
    return result;
  }
  if (connection_status.looking_for_connection) {
    return SetOtgPowerOutputEnabledLocked(false);
  }
  if (connection_status.source_attached) {
    return SetOtgPowerOutputEnabledLocked(true);
  }
  if (!SetOtgPowerOutputEnabledLocked(false)) {
    return false;
  }
  return axp517->SetTypeCRole(cpp_bus_driver::Axp517::TypeCRole::kDualRole);
}

bool TDisplayP4AirDevice::EnterDeviceSleep(bool deep_sleep) {
  if (!deep_sleep && !WaitForScreenReady()) {
    return false;
  }
  if (!deep_sleep) {
    consecutive_touch_bus_errors_ = 0;
    touch_gesture_wake_enabled_ = SetTouchGestureWakeEnabled(true);
    if (!touch_gesture_wake_enabled_) {
      LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
          "Enable sleeping touch gesture failed; polling and retry required\n");
    }
    const bool screen_slept = driver_.SetScreenSleep(true);
    if (!screen_slept && touch_gesture_wake_enabled_) {
      SetTouchGestureWakeEnabled(false);
      touch_gesture_wake_enabled_ = false;
    }
    return screen_slept;
  }

  const bool prepared = PrepareForPowerOff();
  if (!prepared) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Prepare device for power off failed\n");
    return false;
  }
  if (!driver_.PrepareDriversForPowerOff()) {
    return false;
  }
  // 完整清理已经包含最小电源管理路径释放，此处只做最终隔离断电。
  return ConfigureDeepSleepGpioIsolation();
}

bool TDisplayP4AirDevice::ExitDeviceSleep(bool deep_sleep) {
  if (deep_sleep) {
    return false;
  }
  const bool result = driver_.SetScreenSleep(false);
  if (!result) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Wake device from chip sleep failed\n");
    return false;
  }
  // 每次亮屏都退出实际触摸芯片的手势模式，软件标志失效时也必须恢复坐标上报。
  const bool gesture_disabled = SetTouchGestureWakeEnabled(false);
  LogMessage(gesture_disabled ? LogLevel::kDebug : LogLevel::kWarning,
      __FILE__, __LINE__, "Exit touch gesture wake mode: %s\n",
      gesture_disabled ? "success" : "failed");
  touch_gesture_wake_enabled_ = false;
  consecutive_touch_bus_errors_ = 0;
  return WaitForScreenReady();
}

bool TDisplayP4AirDevice::PrepareForPowerOff() {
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
  if (microphone_.running.load() || microphone_.adc_to_dac_enabled.load()) {
    result &= StopMicrophone();
  }
  if (camera_preview_.task_active.load() ||
      camera_preview_.initialized.load()) {
    result &= StopCameraPreview();
  }
  if (radio_.active || radio_.transmitting) {
    result &= DeactivateRadio();
  }
  result &= SetNfcPollingEnabled(false);
  result &= SetInfraredReceiverEnabled(false);
  result &= SetCellularEnabled(false);
  result &= SetGpsEnabled(false);
  result &= SetImuEnabled(false);
  result &= SetWifiEnabled(false);
  result &= SetOtgPowerEnabled(false);
  result &= StopUsbStorage();
  result &= WaitForPowerOffTasks();
  return result;
}

bool TDisplayP4AirDevice::WaitForPowerOffTasks() {
  for (int elapsed_ms = 0; elapsed_ms < kPowerOffTaskTimeoutMs;
      elapsed_ms += kPowerOffTaskPollMs) {
    const bool tasks_running =
        speaker_.running.load() || haptic_.running.load() ||
        microphone_.running.load() || camera_preview_.task_active.load() ||
        nfc_.task_active.load() || cellular_.task_active.load() ||
        wifi_.init_task_running.load() || wifi_.scan_task_running.load() ||
        wifi_.connect_task_running.load();
    if (!tasks_running) {
      return true;
    }
    vTaskDelay(pdMS_TO_TICKS(kPowerOffTaskPollMs));
  }
  return false;
}

}  // namespace lilygo_box::hal
