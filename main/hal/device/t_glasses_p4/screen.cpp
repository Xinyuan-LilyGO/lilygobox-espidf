/*
 * @Description: S023MSAFJF10111E1 无触摸屏幕的 640×400 RGB888 显示实现
 */
#include <algorithm>
#include <cstdlib>

#include "esp_lcd_panel_ops.h"
#include "hal/device/common/screen_utils.h"
#include "hal/device/t_glasses_p4/device.h"

namespace lilygo_box::hal {

int TGlassesP4Device::ScreenBaseRotationAngle() const {
  // S023MSAFJF10111E1 开启面板 RSMY=1 (kVertical) 会打乱六边形子像素排列导致字体发虚，
  // 因此面板侧保持 kHorizontal，由硬件 PPA 在刷屏时补偿 180 度正立方向。
  return 180;
}

bool TGlassesP4Device::WaitForScreenReady() {
  for (int elapsed = 0; elapsed < kScreenReadyTimeoutMs;
       elapsed += kScreenReadyPollMs) {
    if (driver_.IsS023msafjf10111e1Ready()) return true;
    vTaskDelay(pdMS_TO_TICKS(kScreenReadyPollMs));
  }
  return driver_.IsS023msafjf10111e1Ready();
}

bool TGlassesP4Device::RegisterScreenDisplayCallbacks(
    const ScreenProviderDisplayCallbacks& callbacks) {
  if (!WaitForScreenReady() || driver_.bus().screen_mipi_bus == nullptr) {
    return false;
  }
  display_callbacks_ = callbacks;
  return screen_utils::RegisterDisplayCallbacks(
      driver_.bus().screen_mipi_bus->device_handle(), &display_callbacks_);
}

bool TGlassesP4Device::WriteScreenPixels(int x_start, int y_start, int x_end,
                                         int y_end, const void* pixels) {
  if (!driver_.IsS023msafjf10111e1Ready() || pixels == nullptr ||
      driver_.bus().screen_mipi_bus == nullptr || x_start < 0 || y_start < 0 ||
      x_end <= x_start || y_end <= y_start || x_end > ScreenWidth() ||
      y_end > ScreenHeight()) {
    return false;
  }
  // LvglPort 先通过 PPA 或软件完成 0、90、180、270 度旋转，再传入面板原生坐标，此处无需交换坐标轴。
  return esp_lcd_panel_draw_bitmap(
             driver_.bus().screen_mipi_bus->device_handle(), x_start, y_start,
             x_end, y_end, pixels) == ESP_OK;
}

bool TGlassesP4Device::ReadScreenTouch(TouchPoint* point) {
  if (point != nullptr) *point = TouchPoint();
  return false;
}

bool TGlassesP4Device::ReadScreenTouchPoints(TouchPoint* points,
                                             size_t max_points,
                                             size_t* point_count) {
  if (point_count != nullptr) *point_count = 0;
  if (points != nullptr && max_points > 0) points[0] = TouchPoint();
  return false;
}

bool TGlassesP4Device::SetScreenBrightnessPercent(int percent) {
  if (!WaitForScreenReady()) return false;
  const int target = std::clamp(percent, 0, 100);
  // 256 表示单位增益；0 可使面板全黑，无需切断与摄像头共用的电源。
  const uint16_t gain = screen_sleeping_ ? 0 : (target * 256 + 50) / 100;
  if (!driver_.chip().s023msafjf10111e1->SetBrightnessGain(gain)) return false;
  brightness_percent_ = target;
  return true;
}

bool TGlassesP4Device::FadeScreenBrightnessPercent(int target_percent,
                                                   uint32_t duration_ms) {
  const int target = std::clamp(target_percent, 0, 100);
  const int start = brightness_percent_;
  if (duration_ms == 0 || screen_sleeping_ || start == target) {
    return SetScreenBrightnessPercent(target);
  }
  const int steps = std::max(1, std::min(std::abs(target - start),
                                         static_cast<int>(duration_ms / 10)));
  for (int step = 1; step <= steps; ++step) {
    if (!SetScreenBrightnessPercent(start + (target - start) * step / steps)) {
      return false;
    }
    vTaskDelay(pdMS_TO_TICKS(std::max<uint32_t>(1, duration_ms / steps)));
  }
  return true;
}

}  // 命名空间 lilygo_box::hal
