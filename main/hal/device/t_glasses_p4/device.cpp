/*
 * @Description: T-Glasses-P4 板级初始化与硬件接口信息
 */
#include "hal/device/t_glasses_p4/device.h"

#include "base/logger.h"

namespace lilygo_box::hal {

TGlassesP4Device::TGlassesP4Device()
    : driver_(TGlassesP4BoardDriver::GetInstance()),
      tool_(std::make_unique<cpp_bus_driver::PlatformHal>()),
      haptic_controller_(CreateHapticCallbacks(this)),
      wifi_controller_(CreateWifiConfig(this)) {
  radio_.mutex = xSemaphoreCreateMutex();
  imu_.mutex = xSemaphoreCreateMutex();
}

bool TGlassesP4Device::InitDevice() {
  if (radio_.mutex == nullptr || imu_.mutex == nullptr) {
    return false;
  }
  if (!wifi_controller_.Initialize()) {
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
               "Initialize T-Glasses-P4 WiFi controller failed\n");
    return false;
  }
  // 使用异步并行初始化缩短开机时间，屏幕与 AW93307 在使用前各自等待就绪。
  if (!driver_.Init(TGlassesP4BoardDriver::InitMode::kAsync)) {
    LogMessage(
        LogLevel::kWarning, __FILE__, __LINE__,
        "T-Glasses-P4 initialization completed with peripheral errors\n");
  }
  if (!WaitForScreenReady() || !InitializePowerButton() ||
      !InitializeVolumeButtons()) {
    return false;
  }
  for (int elapsed = 0; elapsed < 3000 && !driver_.IsAw93307Ready();
       elapsed += 20) {
    vTaskDelay(pdMS_TO_TICKS(20));
  }
  // 空中校准会阻塞并清除旧手势，应在 LVGL 启动前完成，避免在持有界面锁的编码器读取回调中执行。
  if (!driver_.CalibrateAw93307()) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
               "AW93307 air calibration failed\n");
  }
  if (!SetBatteryCapacityMah(battery_capacity_mah_.load())) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
               "Apply BQ27220 battery capacity failed\n");
  }
  return true;
}

int TGlassesP4Device::ScreenWidth() const {
  return driver_.screen_info().width;
}
int TGlassesP4Device::ScreenHeight() const {
  return driver_.screen_info().height;
}
int TGlassesP4Device::ScreenBitsPerPixel() const {
  return driver_.screen_info().bits_per_pixel;
}

bool TGlassesP4Device::ReadDeviceInfo(DeviceInfo* info) {
  if (info == nullptr) return false;
  *info = DeviceInfo();
  const auto board = driver_.device_info();
  info->device_model_name = board.model.name;
  info->device_model_version = board.model.version;
  info->screen_type = board.screen.name;
  info->screen_width = board.screen.width;
  info->screen_height = board.screen.height;
  info->screen_bits_per_pixel = board.screen.bits_per_pixel;
  info->screen_pixel_format = board.screen.pixel_format;
  info->camera_name = board.camera.name;
  info->camera_pixel_format = board.camera.pixel_format;
  info->camera_bits_per_pixel = board.camera.bits_per_pixel;
  info->camera_buffer_count = board.camera.buffer_count;
  info->battery_charger_chip_name = "BQ25896";
  info->battery_fuel_gauge_chip_name = "BQ27220";
  info->battery_capacity_mah = battery_capacity_mah_.load();
  return true;
}

bool TGlassesP4Device::ReadDeviceDiagnostics(DeviceDiagnostics* diagnostics) {
  if (diagnostics == nullptr) return false;
  *diagnostics = DeviceDiagnostics();
  const bool battery =
      ReadBatteryManagementStatus(&diagnostics->battery_management);
  const bool imu = ReadImuStatus(&diagnostics->imu);
  return battery || imu;
}

}  // 命名空间 lilygo_box::hal
