/*
 * @Description: LVGL 任务中的编码器手势输入适配接口
 */
#pragma once

#include <atomic>
#include <functional>

#include "hal/providers/encoder_provider.h"
#include "lvgl.h"

namespace lilygo_box::hal {

// 适配器不依赖显示驱动或实时操作系统，可使用无显示窗口的 LVGL 验证输入序列。
class EncoderInputBridge final {
 public:
  /**
   * @brief 绑定编码器输入接口、输入设备和导航组，供 LVGL 任务读取
   * @param provider 编码器输入接口，为 nullptr 时不读取硬件输入
   * @param indev 有效的 LVGL 编码器输入设备
   * @param group 有效的编码器导航组
   * @param is_blocked 异步返回处理前查询输入是否被屏蔽的可选回调
   */
  void Init(EncoderProvider* provider, lv_indev_t* indev, lv_group_t* group,
      std::function<bool()> is_blocked = {});

  /**
   * @brief 设置导航同步和退出编辑模式后的返回处理回调
   * @param prepare 同步导航目标，目标变化时返回 true 以丢弃当前输入；可为空
   * @param back 不处于编辑模式时执行的返回操作；可为空
   * @param editing_back 处于编辑模式时优先执行的返回拦截；返回 true 时保持编辑模式
   * @param touch_drag 连续触摸位置拖动回调（如锁屏跟随）；返回 true 时消费本次步进
   */
  void SetCallbacks(std::function<bool()> prepare, std::function<void()> back,
      std::function<bool()> editing_back = {},
      std::function<bool(bool active, int32_t position)> touch_drag = {});

  /**
   * @brief 将离散手势转换为 LVGL 编码器输入，并在屏蔽或暂停时丢弃待处理事件
   * @param data 接收本次输入状态及相对步进，必须非空
   * @param blocked 是否屏蔽输入；屏蔽期间继续消费硬件手势以避免恢复后误触发
   * @param suspended 是否暂停外设访问，为 true 时不读取硬件输入
   */
  void Read(lv_indev_data_t* data, bool blocked, bool suspended);

  /**
   * @brief 取出并清除编码器输入活动标志，包含屏蔽期间消费的有效手势
   * @return 自上次调用后读取到步进、确认或返回事件时返回 true
   */
  bool ConsumeActivity() { return activity_.exchange(false); }

 private:
  static void BackAsync(void* context);
  static void FinishEditAsync(void* context);
  bool Prepare();

  EncoderProvider* provider_ = nullptr;
  lv_indev_t* indev_ = nullptr;
  lv_group_t* group_ = nullptr;
  std::function<bool()> prepare_;
  std::function<void()> back_;
  std::function<bool()> editing_back_;
  std::function<bool(bool active, int32_t position)> touch_drag_;
  std::function<bool()> is_blocked_;
  bool release_pending_ = false;
  bool finish_edit_pending_ = false;
  bool back_pending_ = false;
  bool drain_next_ = false;
  bool blocked_ = false;
  std::atomic<bool> activity_{false};
};

}  // 命名空间 lilygo_box::hal
