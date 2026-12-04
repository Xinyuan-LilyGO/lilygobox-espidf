/*
 * @Description: BHI260AP 原始 FIFO 数据与固件提供的可选辅助磁力计读取
 */
#include <cmath>

#include "bhy2_parse.h"
#include "hal/device/t_glasses_p4/device.h"

namespace lilygo_box::hal {
namespace {

constexpr float kRadiansToDegrees = 57.2957795F;
constexpr float kDegreesToRadians = 0.0174532925F;

bool ReadScale(bhi2xy_sensorapi_cpp_bus_driver::Bhi2xy& sensor,
               uint8_t virtual_id, uint8_t physical_id, float* scale) {
  bhy2_sensor_info virtual_info{};
  bhy2_phys_sensor_info physical_info{};
  if (bhy2_get_sensor_info(virtual_id, &virtual_info, sensor.context()) !=
          BHY2_OK ||
      bhy2_get_phys_sensor_info(physical_id, &physical_info,
                                sensor.context()) != BHY2_OK) {
    return false;
  }
  const auto resolution = virtual_info.resolution.u16_val;
  const auto range = physical_info.curr_range.u16_val;
  if (range == 0 || resolution < 2 || resolution > 16) return false;
  // 加速度、角速度和磁场分别使用 g、度/秒和微特斯拉，与硬件抽象接口的单位一致。
  *scale = static_cast<float>(range) / (1U << (resolution - 1));
  return true;
}

bool ParseVector(const bhy2_fifo_parse_data_info* info, float scale,
                 float* out) {
  if (info == nullptr || info->data_ptr == nullptr || info->data_size != 7) {
    return false;
  }
  bhy2_data_xyz data{};
  bhy2_parse_xyz(info->data_ptr, &data);
  out[0] = data.x * scale;
  out[1] = data.y * scale;
  out[2] = data.z * scale;
  return true;
}

}  // 匿名命名空间

void TGlassesP4Device::Bhi260apAccelerationCallback(
    const bhy2_fifo_parse_data_info* info, void* context) {
  auto* self = static_cast<TGlassesP4Device*>(context);
  if (self != nullptr &&
      ParseVector(info, self->imu_.acceleration_scale, self->imu_.acceleration))
    self->imu_.acceleration_ready = true;
}

void TGlassesP4Device::Bhi260apAngularVelocityCallback(
    const bhy2_fifo_parse_data_info* info, void* context) {
  auto* self = static_cast<TGlassesP4Device*>(context);
  if (self != nullptr && ParseVector(info, self->imu_.angular_velocity_scale,
                                     self->imu_.angular_velocity))
    self->imu_.angular_velocity_ready = true;
}

void TGlassesP4Device::Bhi260apMagneticFieldCallback(
    const bhy2_fifo_parse_data_info* info, void* context) {
  auto* self = static_cast<TGlassesP4Device*>(context);
  if (self != nullptr && ParseVector(info, self->imu_.magnetic_field_scale,
                                     self->imu_.magnetic_field))
    self->imu_.magnetic_field_ready = true;
}

bool TGlassesP4Device::SetImuEnabled(bool enabled) {
  if (imu_.mutex == nullptr ||
      xSemaphoreTake(imu_.mutex, pdMS_TO_TICKS(100)) != pdTRUE)
    return false;
  if (enabled && imu_enabled_.load() && imu_.configured &&
      driver_.IsBhi260apReady()) {
    xSemaphoreGive(imu_.mutex);
    return true;
  }
  if (!enabled) {
  // 反初始化时拉动复位并释放设备，保留共享 I2C 总线。
    const bool result = driver_.DeinitBhi260ap();
    imu_.configured = false;
    imu_.magnetic_configured = false;
    imu_.acceleration_ready = false;
    imu_.angular_velocity_ready = false;
    imu_.magnetic_field_ready = false;
    imu_enabled_.store(false);
    xSemaphoreGive(imu_.mutex);
    return result;
  }
  bool result = driver_.InitSgm38121() && driver_.InitBhi260ap();
  if (result) {
    auto& sensor = *driver_.chip().bhi260ap;
    result =
        sensor.ProcessFifo() && sensor.UpdateVirtualSensorList() &&
        sensor.RegisterFifoCallback(BHY2_SENSOR_ID_ACC_RAW,
                                    Bhi260apAccelerationCallback, this) &&
        sensor.RegisterFifoCallback(BHY2_SENSOR_ID_GYRO_RAW,
                                    Bhi260apAngularVelocityCallback, this) &&
        sensor.ConfigureSensor(BHY2_SENSOR_ID_ACC_RAW, 100.0F, 0) &&
        sensor.ConfigureSensor(BHY2_SENSOR_ID_GYRO_RAW, 100.0F, 0) &&
        ReadScale(sensor, BHY2_SENSOR_ID_ACC_RAW,
                  BHY2_PHYS_SENSOR_ID_ACCELEROMETER,
                  &imu_.acceleration_scale) &&
        ReadScale(sensor, BHY2_SENSOR_ID_GYRO_RAW,
                  BHY2_PHYS_SENSOR_ID_GYROSCOPE, &imu_.angular_velocity_scale);
    imu_.magnetic_configured =
        result &&
        sensor.RegisterFifoCallback(BHY2_SENSOR_ID_MAG_RAW,
                                    Bhi260apMagneticFieldCallback, this) &&
        sensor.ConfigureSensor(BHY2_SENSOR_ID_MAG_RAW, 25.0F, 0) &&
        ReadScale(sensor, BHY2_SENSOR_ID_MAG_RAW,
                  BHY2_PHYS_SENSOR_ID_MAGNETOMETER, &imu_.magnetic_field_scale);
    if (!result) driver_.DeinitBhi260ap();
  }
  imu_.configured = result;
  imu_.acceleration_ready = false;
  imu_.angular_velocity_ready = false;
  imu_.magnetic_field_ready = false;
  imu_enabled_.store(result);
  xSemaphoreGive(imu_.mutex);
  return result;
}

bool TGlassesP4Device::ReadImuStatus(ImuStatus* status) {
  if (status == nullptr) return false;
  *status = ImuStatus();
  if (imu_.mutex == nullptr ||
      xSemaphoreTake(imu_.mutex, pdMS_TO_TICKS(20)) != pdTRUE)
    return false;
  if (!imu_enabled_.load() || !imu_.configured || !driver_.IsBhi260apReady()) {
    xSemaphoreGive(imu_.mutex);
    return false;
  }
  imu_.acceleration_ready = false;
  imu_.angular_velocity_ready = false;
  imu_.magnetic_field_ready = false;
  if (!driver_.chip().bhi260ap->ProcessFifo() || !imu_.acceleration_ready) {
    xSemaphoreGive(imu_.mutex);
    return false;
  }
  status->ready = true;
  status->sample_time_us = esp_timer_get_time();
  for (int axis = 0; axis < 3; ++axis) {
    status->acceleration_g[axis] = imu_.acceleration[axis];
    status->angular_velocity_dps[axis] = imu_.angular_velocity[axis];
    status->magnetic_field_ut[axis] = imu_.magnetic_field[axis];
  }
  status->angular_velocity_ready = imu_.angular_velocity_ready;
  status->magnetic_field_ready =
      imu_.magnetic_configured && imu_.magnetic_field_ready;
  status->pitch_deg =
      std::atan2(-imu_.acceleration[0],
                 std::hypot(imu_.acceleration[1], imu_.acceleration[2])) *
      kRadiansToDegrees;
  status->roll_deg = std::atan2(imu_.acceleration[1], imu_.acceleration[2]) *
                     kRadiansToDegrees;
  if (status->magnetic_field_ready) {
    const float pitch = status->pitch_deg * kDegreesToRadians;
    const float roll = status->roll_deg * kDegreesToRadians;
    const float x = imu_.magnetic_field[0] * std::cos(pitch) +
                    imu_.magnetic_field[2] * std::sin(pitch);
    const float y = imu_.magnetic_field[0] * std::sin(roll) * std::sin(pitch) -
                    imu_.magnetic_field[2] * std::sin(roll) * std::cos(pitch) +
                    imu_.magnetic_field[1] * std::cos(roll);
    status->yaw_deg = ConvertImuHeading(std::atan2(y, x) * kRadiansToDegrees);
  }
  xSemaphoreGive(imu_.mutex);
  return true;
}

float TGlassesP4Device::ConvertImuHeading(float yaw_deg) const {
  const float heading = std::fmod(yaw_deg, 360.0F);
  return heading < 0 ? heading + 360.0F : heading;
}

}  // 命名空间 lilygo_box::hal
