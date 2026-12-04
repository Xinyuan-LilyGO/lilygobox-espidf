/*
 * @Description: T-Glasses-P4 电容滑条步进与按键手势读取
 */
#include "hal/device/t_glasses_p4/device.h"

namespace lilygo_box::hal {

bool TGlassesP4Device::ReadEncoder(EncoderInput* input) {
  if (input == nullptr) return false;
  *input = {};
  TGlassesP4BoardDriver::Aw93307TouchState touch;
  if (!driver_.ReadAw93307Touch(touch)) {
    encoder_stepper_.Step(false, 0);
    return false;
  }

  // 驱动将通道 0 的按键与四通道滑条分离，对触摸消抖并计算 0～100 的加权位置。
  // 仅使用按键硬件手势触发确认或返回，避免原始接近状态在识别双击前误触发确认。
  input->back = touch.button_event.clicks == 2;
  input->clicked = touch.button_event.clicks == 1;
  input->touch_active =
      touch.slider_position_valid && !input->back && !input->clicked;
  input->touch_position = touch.slider_position;
  input->difference = encoder_stepper_.Step(
      input->touch_active, touch.slider_position);
  return true;
}

}  // 命名空间 lilygo_box::hal
