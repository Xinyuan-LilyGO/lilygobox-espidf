/*
 * @Description: 根据构建配置创建设备 Provider 上下文
 */
#include "hal/device_provider_factory.h"

#include "sdkconfig.h"

#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4) && \
    (defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4) || \
        defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4_AIR))
#error "T-Glasses-P4 requires an exclusive board selection"
#elif defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4) && \
    !defined(CONFIG_SLAVE_IDF_TARGET_ESP32C5)
#error "T-Glasses-P4 requires the ESP32-C5 ESP-Hosted slave target"
#endif

#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4_AIR) && \
    defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4)
#error \
    "T-Display-P4-Air and T-Display-P4 are different devices; select only one"
#elif (defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4_AIR) ||        \
       (defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4) &&           \
           defined(CONFIG_LILYGO_DEVICE_DRIVER_DEVICE_VERSION_V2))) && \
    !defined(CONFIG_SLAVE_IDF_TARGET_ESP32C5)
#error "T-Display-P4 V2 and Air require the ESP32-C5 ESP-Hosted slave target"
#elif defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4) &&     \
    !defined(CONFIG_LILYGO_DEVICE_DRIVER_DEVICE_VERSION_V2) && \
    !defined(CONFIG_SLAVE_IDF_TARGET_ESP32C6)
#error "T-Display-P4 V1 requires the ESP32-C6 ESP-Hosted slave target"
#endif

#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
#include "hal/device/t_glasses_p4/device.h"
#elif defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4_AIR)
#include "hal/device/t_display_p4_air/device.h"
#elif defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4)
#include "hal/device/t_display_p4/device.h"
#endif

namespace lilygo_box::hal {

DeviceProviderContext CreateDeviceProviderContext() {
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
  auto device = std::make_unique<TGlassesP4Device>();
  DeviceProviderContext context;
  context.encoder = device.get();
  context.device = device.get();
  context.diagnostics = device.get();
  context.device_info = device.get();
  context.imu = device.get();
  context.audio = device.get();
  context.haptic = device.get();
  context.battery_management = device.get();
  context.camera = device.get();
  context.radio = device.get();
  context.rtc = device.get();
  context.wifi = device.get();
  context.storage = device.get();
  context.screen = std::move(device);
  // 不提供触摸屏、GPS、NFC、蜂窝网络、红外或键盘扩展接口。
  return context;
#elif defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4_AIR)
  auto device = std::make_unique<TDisplayP4AirDevice>();
#elif defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4)
  auto device = std::make_unique<TDisplayP4Device>();
#else
  return DeviceProviderContext();
#endif

#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4) || \
    defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4_AIR)
  DeviceProviderContext context;
  context.device = device.get();
  context.diagnostics = device.get();
  context.device_info = device.get();
  context.gps = device.get();
  context.imu = device.get();
  context.audio = device.get();
  context.haptic = device.get();
  context.battery_management = device.get();
  context.camera = device.get();
  context.radio = device.get();
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4)
  context.capabilities.supports_keyboard_expansion = true;
  context.capabilities.supported_radio_chips =
      radio::ChipMaskFor(radio::ChipType::kCc1101) |
      radio::ChipMaskFor(radio::ChipType::kNrf24l01);
  context.keyboard_expansion = device.get();
  context.nfc = device.get();
  context.rtc = device.get();
  context.ethernet = device.get();
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_DEVICE_VERSION_V2)
  context.otg = device.get();
#endif
#elif defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4_AIR)
  context.otg = device.get();
  context.rtc = device.get();
  context.nfc = device.get();
  context.infrared = device.get();
  context.cellular = device.get();
#endif
  context.wifi = device.get();
  context.storage = device.get();
  context.screen = std::move(device);
  return context;
#endif
}

}  // namespace lilygo_box::hal
