/*
 * @Description: T-Glasses-P4 SD 与 USB 存储实现
 */
#include <sys/stat.h>

#include "base/logger.h"
#include "hal/device/t_glasses_p4/device.h"

namespace lilygo_box::hal {
namespace device = lilygo_device_driver::t_glasses_p4::device;

bool TGlassesP4Device::EnsureSdCardMounted() {
  if (IsSdCardMounted()) {
    return true;
  }

  // 优先使用四位 SDMMC，不兼容的存储卡或接线再尝试 SPI 模式。
  bool result = driver_.InitSdmmc(device::sd::kBasePath, SDMMC_FREQ_52M);
  if (!result && driver_.DeinitSdmmc()) {
  // SPI2 预留给 LR2021，SD 卡使用独立的 SPI 控制器。
    result = driver_.InitSdspi(device::sd::kBasePath, SPI3_HOST);
  }
  if (!result) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
               "SDMMC/SDSPI mount failed\n");
    return false;
  }
  return IsSdCardMounted();
}

bool TGlassesP4Device::UnmountSdCard() { return driver_.DeinitSdmmc(); }

bool TGlassesP4Device::IsSdCardMounted() const {
  if (!driver_.IsSdmmcReady()) {
    return false;
  }
  struct stat info = {};
  return stat(device::sd::kBasePath, &info) == 0 && S_ISDIR(info.st_mode);
}

const char* TGlassesP4Device::SdCardBasePath() const {
  return device::sd::kBasePath;
}

bool TGlassesP4Device::StartUsbStorage() {
  return usb_storage_manager_.Start();
}

bool TGlassesP4Device::StopUsbStorage() {
  // USB PHY 供电保持开启可避免 ESP32-P4 产生约 20 mA 的额外功耗。
  return usb_storage_manager_.Stop();
}

void TGlassesP4Device::RequestStopUsbStorageIfIdle() {
  usb_storage_manager_.RequestStopIfIdle();
}

bool TGlassesP4Device::ReadUsbStorageSnapshot(
    UsbStorageSnapshot* snapshot) const {
  return usb_storage_manager_.ReadSnapshot(snapshot);
}

}  // 命名空间 lilygo_box::hal
