/*
 * @Description: T-Glasses-P4 BQ25896 + BQ27220 电池管理实现
 */
#include <cstdint>

#include "hal/device/t_glasses_p4/device.h"

namespace lilygo_box::hal {
namespace {

constexpr int kMinimumBatteryCapacityMah = 1;
constexpr int kMaximumBatteryCapacityMah = INT16_MAX;

}  // 匿名命名空间

bool TGlassesP4Device::ReadBatteryManagementStatus(
    BatteryManagementStatus* status) {
  if (status == nullptr) {
    return false;
  }

  *status = BatteryManagementStatus();
  status->capabilities.average_measurements = true;
  status->capabilities.capacity = true;
  status->capabilities.remaining_time = true;
  status->capabilities.cycle_count = true;

  if (!driver_.IsBq27220Ready()) {
    return false;
  }

  cpp_bus_driver::Bq27220::BatteryStatus battery_status;
  const bool status_read =
      driver_.chip().bq27220->GetBatteryStatus(battery_status);
  const uint16_t voltage_mv = driver_.chip().bq27220->GetVoltage();
  const int16_t current_ma = driver_.chip().bq27220->GetCurrent();
  const uint16_t charge_percent = driver_.chip().bq27220->GetStatusOfCharge();
  if (!status_read || voltage_mv == 0 || voltage_mv == UINT16_MAX ||
      charge_percent > 100) {
    return false;
  }

  status->ready = true;
  status->voltage_mv = voltage_mv;
  status->current_ma = current_ma;
  status->average_current_ma = driver_.chip().bq27220->GetAverageCurrent();
  status->average_power_mw = driver_.chip().bq27220->GetAveragePower();
  status->charge_percent = charge_percent;
  status->health_percent = driver_.chip().bq27220->GetStatusOfHealth();
  status->design_capacity_mah = driver_.chip().bq27220->GetDesignCapacity();
  status->remaining_capacity_mah =
      driver_.chip().bq27220->GetRemainingCapacity();
  status->full_charge_capacity_mah =
      driver_.chip().bq27220->GetFullChargeCapacity();
  status->time_to_empty_min = driver_.chip().bq27220->GetTimeToEmpty();
  status->time_to_full_min = driver_.chip().bq27220->GetTimeToFull();
  status->cycle_count = driver_.chip().bq27220->GetCycleCount();
  status->pack_temperature_c = driver_.chip().bq27220->GetTemperatureCelsius();
  status->chip_temperature_c =
      driver_.chip().bq27220->GetChipTemperatureCelsius();

  const bool fully_charged = status_read && battery_status.flag.full_charged;
  status->pack_present = status_read && battery_status.flag.battery_present;
  status->charging = status->pack_present && current_ma > 0;
  status->full_charged = fully_charged;
  status->full_discharged = status_read && battery_status.flag.full_discharged;
  status->input_mode = ChargeInputMode::kUnavailable;
  // 输入与充电状态由充电芯片提供，电池测量数据由电量计提供。
  cpp_bus_driver::Bq2589x::ChipStatus charger_status;
  if (driver_.IsBq25896Ready() &&
      driver_.chip().bq25896->GetChipStatus(charger_status)) {
    using Charge = cpp_bus_driver::Bq2589x::ChargeStatus;
    status->input_mode = charger_status.power_good
                             ? ChargeInputMode::kStandard
                             : ChargeInputMode::kDisconnected;
    status->full_charged = fully_charged || charger_status.charge_status ==
                                                Charge::kTerminationDone;
    status->charging = status->pack_present && charger_status.power_good &&
                       (charger_status.charge_status == Charge::kPrecharge ||
                        charger_status.charge_status == Charge::kFastCharge ||
                        status->full_charged);
  }
  return true;
}

bool TGlassesP4Device::ReadBatteryLevel(int* percent) {
  if (percent == nullptr || !driver_.IsBq25896Ready() ||
      !driver_.IsBq27220Ready()) {
    return false;
  }

  cpp_bus_driver::Bq27220::BatteryStatus battery_status;
  if (!driver_.chip().bq27220->GetBatteryStatus(battery_status) ||
      !battery_status.flag.battery_present) {
    return false;
  }

  const uint16_t charge_percent = driver_.chip().bq27220->GetStatusOfCharge();
  if (charge_percent > 100) {
    return false;
  }

  *percent = charge_percent;
  return true;
}

BatteryCapacityRange TGlassesP4Device::GetBatteryCapacityRange() const {
  return {
      .minimum_mah = kMinimumBatteryCapacityMah,
      .maximum_mah = kMaximumBatteryCapacityMah,
  };
}

bool TGlassesP4Device::SetBatteryCapacityMah(int capacity_mah) {
  const BatteryCapacityRange range = GetBatteryCapacityRange();
  if (capacity_mah < range.minimum_mah || capacity_mah > range.maximum_mah) {
    return false;
  }
  if (driver_.IsBq27220Ready() && !driver_.chip().bq27220->SetBatteryCapacity(
                                      static_cast<uint16_t>(capacity_mah))) {
    return false;
  }
  battery_capacity_mah_.store(capacity_mah);
  return true;
}

}  // 命名空间 lilygo_box::hal
