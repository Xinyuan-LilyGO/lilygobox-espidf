/*
 * @Description: 整机测试项目目录与测试状态文本实现
 */
#include "app/cit_catalog.h"

#include "sdkconfig.h"

namespace lilygo_box::app {
namespace {

constexpr CitTestEntry kCitTestEntries[] = {
    {.id = "version",
        .name = "Version Info Test",
        .status = CitTestStatus::kPending},
#if !defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
    {.id = "touch", .name = "Touch Test", .status = CitTestStatus::kPending},
#endif
    {.id = "screen",
        .name = "Screen Color Test",
        .status = CitTestStatus::kPending},
    {.id = "vibration",
        .name = "Vibration Test",
        .status = CitTestStatus::kPending},
    {.id = "speaker",
        .name = "Speaker Test",
        .status = CitTestStatus::kPending},
    {.id = "microphone",
        .name = "Microphone Test",
        .status = CitTestStatus::kPending},
    {.id = "imu", .name = "IMU Test", .status = CitTestStatus::kPending},
    {.id = "battery_management",
        .name = "Battery Management Test",
        .status = CitTestStatus::kPending},
#if !defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
    {.id = "gps", .name = "GPS Test", .status = CitTestStatus::kPending},
#endif
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4)
    {.id = "keyboard",
        .name = "Keyboard Expansion - Keyboard Test",
        .status = CitTestStatus::kPending},
    {.id = "ethernet",
        .name = "Ethernet Test",
        .status = CitTestStatus::kPending},
#endif
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4) || \
    defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4_AIR) || \
    defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
    {.id = "rtc", .name = "RTC Test", .status = CitTestStatus::kPending},
#endif
    {.id = "wifi",
        .name = "WIFI Get Time Test",
        .status = CitTestStatus::kPending},
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4)
    {.id = "nfc",
        .name = "Keyboard Expansion - NFC Test",
        .status = CitTestStatus::kPending},
#elif defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4_AIR)
    {.id = "nfc", .name = "NFC Test", .status = CitTestStatus::kPending},
    {.id = "infrared",
        .name = "Infrared Test",
        .status = CitTestStatus::kPending},
    {.id = "cellular",
        .name = "Cellular Test",
        .status = CitTestStatus::kPending},
#endif
};

constexpr size_t kCitTestEntryCount =
    sizeof(kCitTestEntries) / sizeof(kCitTestEntries[0]);
static_assert(
    kCitTestEntryCount <= kMaxCitTestEntryCount, "too many CIT test entries");

const CitTestCatalog kCitTestCatalog = {
    .entries = kCitTestEntries,
    .entry_count = kCitTestEntryCount,
};

}  // namespace

const CitTestCatalog& GetCitTestCatalog() { return kCitTestCatalog; }

const char* GetCitTestStatusText(CitTestStatus status) {
  switch (status) {
    case CitTestStatus::kReady:
      return "Ready";
    case CitTestStatus::kFailed:
      return "Failed";
    case CitTestStatus::kPending:
      return "Pending";
  }
  return "Pending";
}

}  // namespace lilygo_box::app
