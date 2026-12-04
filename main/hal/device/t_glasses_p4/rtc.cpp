/*
 * @Description: RX8130CE 日历读取与掉电后时间有效性检查
 */
#include <ctime>

#include "hal/device/common/device_utils.h"
#include "hal/device/t_glasses_p4/device.h"

namespace lilygo_box::hal {

bool TGlassesP4Device::ReadRtcStatus(RtcStatus* status) {
  if (status == nullptr) return false;
  *status = RtcStatus();
  if (!driver_.IsRx8130ceReady() && !driver_.InitRx8130ce()) return false;
  auto& rtc = *driver_.chip().rx8130ce;
  cpp_bus_driver::Rx8130ce::Status flags;
  if (!rtc.GetStatus(flags)) return false;
  status->ready = true;
  status->clock_integrity = !flags.voltage_loss && !flags.clock_stopped;
  cpp_bus_driver::Rx8130ce::Time time;
  if (!rtc.GetTime(time)) {
    if (!status->clock_integrity) {
      // 芯片首次上电或彻底掉电后日历寄存器可能为随机乱码（如 7D 00 01 8C），
      // 写入有效初值使其恢复正常走时，但保留 VLF 标志直到网络/App 校时。
      const cpp_bus_driver::Rx8130ce::Time fallback = {
          .second = 0,
          .minute = 0,
          .hour = 0,
          .weekday = cpp_bus_driver::Rx8130ce::Weekday::kThursday,
          .day = 1,
          .month = 1,
          .year = 26,
      };
      if (rtc.SetTime(fallback) && rtc.GetTime(time)) {
        status->year = 2000 + time.year;
        status->month = time.month;
        status->day = time.day;
        status->week = static_cast<uint8_t>(time.weekday);
        status->hour = time.hour;
        status->minute = time.minute;
        status->second = time.second;
      }
      return true;
    }
    return false;
  }
  status->year = 2000 + time.year;
  status->month = time.month;
  status->day = time.day;
  status->week = static_cast<uint8_t>(time.weekday);
  status->hour = time.hour;
  status->minute = time.minute;
  status->second = time.second;
  return true;
}

bool TGlassesP4Device::WriteRtcUnixTime(int64_t unix_time) {
  if (unix_time <= device_utils::kValidUnixTimeThreshold ||
      (!driver_.IsRx8130ceReady() && !driver_.InitRx8130ce()))
    return false;
  const std::time_t value = static_cast<std::time_t>(unix_time);
  std::tm local = {};
  if (localtime_r(&value, &local) == nullptr || local.tm_year < 100 ||
      local.tm_year > 199)
    return false;
  const cpp_bus_driver::Rx8130ce::Time time = {
      .second = static_cast<uint8_t>(local.tm_sec),
      .minute = static_cast<uint8_t>(local.tm_min),
      .hour = static_cast<uint8_t>(local.tm_hour),
      .weekday = static_cast<cpp_bus_driver::Rx8130ce::Weekday>(local.tm_wday),
      .day = static_cast<uint8_t>(local.tm_mday),
      .month = static_cast<uint8_t>(local.tm_mon + 1),
      .year = static_cast<uint8_t>(local.tm_year - 100),
  };
  auto& rtc = *driver_.chip().rx8130ce;
  return rtc.SetTime(time) && rtc.ClearVoltageLossFlag();
}

}  // 命名空间 lilygo_box::hal
