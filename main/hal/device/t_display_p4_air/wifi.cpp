/*
 * @Description: T-Display-P4-Air WiFi 协处理器板级适配
 */
#include "hal/device/t_display_p4_air/device.h"

namespace lilygo_box::hal {

HostedWifiController::Config TDisplayP4AirDevice::CreateWifiConfig(
    TDisplayP4AirDevice* self) {
  HostedWifiController::Config config;
  config.set_coprocessor_power = [self](bool enabled) {
    return self->driver_.SetEsp32c5ResetLevel(enabled);
  };
  config.is_hardware_ready = [self]() {
    return self->driver_.IsXl9535Ready();
  };
  config.scan_timeout_ms = 8000;
  config.use_tuned_dual_band_scan_time = false;
  config.enable_scan_state_recovery = false;
  config.power_off_immediately_while_initializing = true;
  return config;
}

bool TDisplayP4AirDevice::SetWifiEnabled(bool enabled) {
  return wifi_controller_.SetWifiEnabled(enabled);
}

bool TDisplayP4AirDevice::StartWifiScan() {
  return wifi_controller_.StartWifiScan();
}

bool TDisplayP4AirDevice::ReadWifiScanStatus(WifiScanStatus* status) {
  return wifi_controller_.ReadWifiScanStatus(status);
}

bool TDisplayP4AirDevice::ConnectWifi(const char* ssid, const char* password) {
  return wifi_controller_.ConnectWifi(ssid, password);
}

bool TDisplayP4AirDevice::CancelWifiConnection() {
  return wifi_controller_.CancelWifiConnection();
}

bool TDisplayP4AirDevice::RequestWifiInternetCheck() {
  return wifi_controller_.RequestWifiInternetCheck();
}

bool TDisplayP4AirDevice::StartWifiTimeTest() {
  return wifi_controller_.StartWifiTimeTest();
}

bool TDisplayP4AirDevice::StopWifiTimeTest() {
  return wifi_controller_.StopWifiTimeTest();
}

bool TDisplayP4AirDevice::ReadWifiStatus(WifiStatus* status) {
  return wifi_controller_.ReadWifiStatus(status);
}

void TDisplayP4AirDevice::RefreshWifiSignal() {
  wifi_controller_.RefreshWifiSignal();
}

}  // namespace lilygo_box::hal
