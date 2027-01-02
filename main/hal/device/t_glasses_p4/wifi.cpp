/*
 * @Description: T-Glasses-P4 WiFi 协处理器板级适配
 */
#include "hal/device/t_glasses_p4/device.h"

namespace lilygo_box::hal {

HostedWifiController::Config TGlassesP4Device::CreateWifiConfig(
    TGlassesP4Device* self) {
  HostedWifiController::Config config;
  config.set_coprocessor_power = [self](bool enabled) {
    if (enabled) {
      return self->driver_.SetEsp32c5PowerEnabled(true) &&
             self->driver_.SetEsp32c5ResetLevel(true);
    }
    const bool reset = self->driver_.SetEsp32c5ResetLevel(false);
    return self->driver_.SetEsp32c5PowerEnabled(false) && reset;
  };
  config.is_hardware_ready = [self]() {
    return self->driver_.IsBq25896Ready();
  };
  config.scan_timeout_ms = 30000;
  config.use_tuned_dual_band_scan_time = true;
  config.enable_scan_state_recovery = true;
  config.power_off_immediately_while_initializing = true;
  return config;
}

bool TGlassesP4Device::SetWifiEnabled(bool enabled) {
  return wifi_controller_.SetWifiEnabled(enabled);
}

bool TGlassesP4Device::StartWifiScan() {
  return wifi_controller_.StartWifiScan();
}

bool TGlassesP4Device::ReadWifiScanStatus(WifiScanStatus* status) {
  return wifi_controller_.ReadWifiScanStatus(status);
}

bool TGlassesP4Device::ConnectWifi(const char* ssid, const char* password) {
  return wifi_controller_.ConnectWifi(ssid, password);
}

bool TGlassesP4Device::CancelWifiConnection() {
  return wifi_controller_.CancelWifiConnection();
}

bool TGlassesP4Device::RequestWifiInternetCheck() {
  return wifi_controller_.RequestWifiInternetCheck();
}

bool TGlassesP4Device::StartWifiTimeTest() {
  return wifi_controller_.StartWifiTimeTest();
}

bool TGlassesP4Device::StopWifiTimeTest() {
  return wifi_controller_.StopWifiTimeTest();
}

bool TGlassesP4Device::ReadWifiStatus(WifiStatus* status) {
  return wifi_controller_.ReadWifiStatus(status);
}

void TGlassesP4Device::RefreshWifiSignal() {
  wifi_controller_.RefreshWifiSignal();
}

}  // namespace lilygo_box::hal
