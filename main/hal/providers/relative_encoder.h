/*
 * @Description: 带位移阈值的触摸位置相对步进转换
 */
#pragma once

#include <cstdint>

namespace lilygo_box::hal {

// 首次接触建立锚点，位移阈值滤除静止抖动；后续每次达到阈值仅产生一步，不积压重复事件。
class RelativeEncoderStepper final {
 public:
  /**
   * @brief 将连续触摸位置换算为相对步进，首次接触仅建立锚点
   * @param valid 位置是否有效，为 false 时清除跟踪状态
   * @param position 触摸位置百分比，取值为 0～100
   * @return 相对锚点移动达到 12 个百分点时返回方向对应的 1 或 -1，否则返回 0
   */
  int32_t Step(bool valid, int32_t position) {
    if (!valid) {
      tracking_ = false;
    } else if (!tracking_) {
      anchor_ = position;
      tracking_ = true;
    } else {
      constexpr int32_t kStepPercent = 12;
      const int32_t delta = position - anchor_;
      if (delta >= kStepPercent || delta <= -kStepPercent) {
        anchor_ = position;
        return delta > 0 ? 1 : -1;
      }
    }
    return 0;
  }

 private:
  bool tracking_ = false;
  int32_t anchor_ = 0;
};

}  // 命名空间 lilygo_box::hal
