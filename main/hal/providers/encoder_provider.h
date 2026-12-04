/*
 * @Description: 编码器相对步进与确认、返回手势接口
 */
#pragma once

#include <cstdint>

namespace lilygo_box::hal {

// 离散事件由 LVGL 任务消费一次；点击表示已完成的手势，不使用电容按键的原始接近或按住状态。
struct EncoderInput {
  int32_t difference = 0;
  bool clicked = false;
  bool back = false;
  bool touch_active = false;
  int32_t touch_position = 0;
};

class EncoderProvider {
 public:
  virtual ~EncoderProvider() = default;

  /**
   * @brief 读取并消费一次编码器相对步进及已完成的确认、返回手势
   * @param input 接收离散输入事件；调用方仅在读取成功时使用其内容
   * @return 读取成功返回 true，读取失败或不支持时返回 false
   */
  virtual bool ReadEncoder(EncoderInput* input) = 0;
};

}  // 命名空间 lilygo_box::hal
