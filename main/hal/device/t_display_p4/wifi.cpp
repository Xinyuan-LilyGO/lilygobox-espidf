/*
 * @Description: T-Display-P4 WiFi 协处理器板级适配
 */
#include "hal/device/t_display_p4/device.h"

namespace lilygo_box::hal {

HostedWifiController::Config TDisplayP4Device::CreateWifiConfig(
    TDisplayP4Device* self) {
  HostedWifiController::Config config;
  config.set_coprocessor_power = [self](bool enabled) {
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_DEVICE_VERSION_V2)
    return self->driver_.SetEsp32c5ResetLevel(enabled);
#else
    return self->driver_.SetEsp32c6ResetLevel(enabled);
#endif
  };
  config.is_hardware_ready = [self]() {
    return self->driver_.IsXl9535Ready();
  };
  config.sync_rtc_unix_time = [self](int64_t unix_time) {
    return self->WriteRtcUnixTime(unix_time);
  };
  config.scan_timeout_ms = 8000;
  config.use_tuned_dual_band_scan_time = false;
  config.enable_scan_state_recovery = false;
  config.power_off_immediately_while_initializing = false;
  return config;
}

bool TDisplayP4Device::SetWifiEnabled(bool enabled) {
  return wifi_controller_.SetWifiEnabled(enabled);
}

bool TDisplayP4Device::StartWifiScan() {
  return wifi_controller_.StartWifiScan();
}

bool TDisplayP4Device::ReadWifiScanStatus(WifiScanStatus* status) {
  return wifi_controller_.ReadWifiScanStatus(status);
}

bool TDisplayP4Device::ConnectWifi(const char* ssid, const char* password) {
  return wifi_controller_.ConnectWifi(ssid, password);
}

bool TDisplayP4Device::CancelWifiConnection() {
  return wifi_controller_.CancelWifiConnection();
}

bool TDisplayP4Device::RequestWifiInternetCheck() {
  return wifi_controller_.RequestWifiInternetCheck();
}

bool TDisplayP4Device::StartWifiTimeTest() {
  return wifi_controller_.StartWifiTimeTest();
}

bool TDisplayP4Device::StopWifiTimeTest() {
  return wifi_controller_.StopWifiTimeTest();
}

bool TDisplayP4Device::ReadWifiStatus(WifiStatus* status) {
  return wifi_controller_.ReadWifiStatus(status);
}

void TDisplayP4Device::RefreshWifiSignal() {
  wifi_controller_.RefreshWifiSignal();
}

}  // namespace lilygo_box::hal
