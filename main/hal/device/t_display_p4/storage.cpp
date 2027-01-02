/*
 * @Description: T-Display-P4 SD 与 USB 存储实现
 */
#include <sys/stat.h>

#include "base/logger.h"
#include "hal/device/t_display_p4/device.h"
#include "hal/usb/usb_ncm_device.h"

namespace lilygo_box::hal {
namespace device = lilygo_device_driver::t_display_p4::device;

bool TDisplayP4Device::EnsureSdCardMounted() {
  if (IsSdCardMounted()) {
    return true;
  }

  const bool result = driver_.InitSdmmc(device::sd::kBasePath, SDMMC_FREQ_52M);
  if (!result) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__, "InitSdmmc failed\n");
    return false;
  }
  return IsSdCardMounted();
}

bool TDisplayP4Device::UnmountSdCard() { return driver_.DeinitSdmmc(); }

bool TDisplayP4Device::IsSdCardMounted() const {
  if (!driver_.IsSdmmcReady()) {
    return false;
  }
  struct stat info = {};
  return stat(device::sd::kBasePath, &info) == 0 && S_ISDIR(info.st_mode);
}

const char* TDisplayP4Device::SdCardBasePath() const {
  return device::sd::kBasePath;
}

bool TDisplayP4Device::StartUsbStorage() {
  // P4 V1 的 USB1 与 USB-NCM 共享高速 OTG PHY；当 USB1 已经连着电脑时，
  // 不得抢占 PHY 切到 USB Host，避免打开文件管理时把电脑有线连接/投屏踢断。
  if (usb_ncm_device::IsAttached()) {
    LogMessage(LogLevel::kInfo, __FILE__, __LINE__,
        "Skip USB Host MSC start while USB-NCM is attached to host PC\n");
    return false;
  }
  // V2 的 Type-A 供电由 OTG 设置独立控制，浏览文件不会改变用户选择。
  return usb_storage_manager_.Start();
}

bool TDisplayP4Device::StopUsbStorage() {
  return usb_storage_manager_.Stop();
}

void TDisplayP4Device::RequestStopUsbStorageIfIdle() {
  usb_storage_manager_.RequestStopIfIdle();
}

bool TDisplayP4Device::ReadUsbStorageSnapshot(
    UsbStorageSnapshot* snapshot) const {
  return usb_storage_manager_.ReadSnapshot(snapshot);
}

}  // namespace lilygo_box::hal
