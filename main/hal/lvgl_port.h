/*
 * @Description: LVGL 显示、触摸与任务端口管理接口
 */
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/ppa/ppa_srm_helper.h"
#include "hal/encoder_input.h"
#include "hal/providers/keyboard_expansion_provider.h"
#include "hal/providers/encoder_provider.h"
#include "hal/providers/screen_provider.h"
#include "lvgl.h"
#include "sys/lock.h"

namespace lilygo_box::hal {

class LvglPort final {
 public:
  /**
   * @brief 输入桥接层用于区分 Shift + Enter 与普通 Enter 的换行键值
   */
  static constexpr uint32_t kLineBreakKey = '\r';

  using KeyboardInputEventCallback =
      std::function<void(const KeyboardInputEvent& event)>;
  using PointerInputInterceptor = std::function<bool(
      lv_indev_state_t state, lv_point_t point, bool hardware_edge_hint)>;

  enum class TouchReadMode : uint8_t {
    kSinglePoint,
    kMultiPoint,
  };

  enum class DirectBlitResult : uint8_t {
    kOk,
    kBusy,
    kUnsupported,
  };

  LvglPort() = default;
  ~LvglPort();

  /**
   * @brief 初始化 LVGL 显示、输入和 tick timer
   * @param screen 屏幕设备对象
   * @param keyboard 可选的实体键盘输入接口
   * @param encoder 可选的编码器输入接口，为 nullptr 时不创建编码器输入设备
   * @return 初始化成功返回 true，否则返回 false
   */
  bool Init(ScreenProvider* screen, KeyboardExpansionProvider* keyboard,
      EncoderProvider* encoder = nullptr);

  lv_group_t* encoder_group() const { return encoder_group_; }
  bool HasTouch() const { return touch_ != nullptr; }

  /**
   * @brief 设置在 LVGL 任务中执行的编码器导航回调
   * @param prepare 同步导航目标，目标变化时返回 true 以丢弃当前输入
   * @param back 执行退出编辑模式后的返回操作
   * @param editing_back 处于编辑模式时优先执行的返回拦截；返回 true 时保持编辑模式
   * @param touch_drag 连续触摸位置拖动回调；返回 true 时消费本次步进
   * @note 应在 Start() 前或持有 LVGL 锁时设置
   */
  void SetEncoderCallbacks(std::function<bool()> prepare,
      std::function<void()> back, std::function<bool()> editing_back = {},
      std::function<bool(bool active, int32_t position)> touch_drag = {});

  /**
   * @brief 取出并清除编码器输入活动标志，供屏幕活动检测使用
   * @return 自上次调用后读取到编码器步进、确认或返回事件时返回 true
   */
  bool ConsumeEncoderInputActivity() {
    return encoder_input_.ConsumeActivity();
  }

  /**
   * @brief 启动 LVGL 任务
   * @return 启动成功返回 true，否则返回 false
   */
  bool Start();

  /**
   * @brief 在系统重启前停止 LVGL 外设访问并等待正在进行的刷屏完成
   * @return 已停止访问返回 true，等待超时返回 false
   *
   * 从 LVGL 任务调用时复用已有锁，其他任务限时取得锁后一直持有；
   * 调用方随后必须深睡眠或复位，不可恢复 UI 运行。
   */
  bool PauseForSystemRestart();

  /**
   * @brief 设置实体键盘原始输入事件观察回调
   * @param callback 按键事件回调，空回调表示停止观察
   */
  void SetKeyboardInputEventCallback(KeyboardInputEventCallback callback);

  /**
   * @brief 设置 LVGL 处理控件事件前的已旋转指针输入拦截回调
   *
   * 回调返回 true 后，本次触摸在释放前不会继续传递给页面控件。
   *
   * @param interceptor 指针输入拦截器，空拦截器表示停止拦截
   */
  void SetPointerInputInterceptor(PointerInputInterceptor interceptor);

  /**
   * @brief 取出一个待处理的实体键盘按下活动
   * @return 自上次调用后读取到有效按键按下时返回 true
   */
  bool ConsumeKeyboardInputActivity();

  /**
   * @brief 判断输入屏蔽期间是否仍允许实体键盘读取
   * @return 当前允许实体键盘继续读取时返回 true
   */
  bool IsKeyboardInputAllowedWhileBlocked() const;

  /**
   * @brief 获取 LVGL 显示对象
   * @return LVGL 显示对象指针
   */
  lv_display_t* lvgl_display() const { return lvgl_display_; }

  /**
   * @brief 全屏投屏零拷贝直刷通路：跳过 LVGL 软件拷贝，由 PPA 硬件旋转后直接刷向面板
   * @note 仅允许在 LVGL 任务持锁期间调用，且调用方需保证无锁屏/弹窗遮挡。
   */
  DirectBlitResult BlitDirectRgb565(const uint8_t* pixels, size_t data_size,
      int pic_width, int pic_height, int width, int height, int dst_x,
      int dst_y);

  /**
   * @brief 设置 LVGL 输入是否屏蔽
   * @param blocked true 表示屏蔽输入，false 表示恢复输入
   * @param allow_keyboard_input 屏蔽期间是否继续读取实体键盘
   */
  void SetInputBlocked(bool blocked, bool allow_keyboard_input = false);

  /**
   * @brief 判断 LVGL 指针输入是否已被屏蔽
   * @return 输入已被屏蔽返回 true
   */
  bool IsInputBlocked() const;

  /**
   * @brief 设置 LVGL 触摸硬件读取模式
   * @param mode 单点或多点读取模式
   */
  void SetTouchReadMode(TouchReadMode mode);

  /**
   * @brief 读取当前统一触摸状态
   * @param point 触摸点输出地址
   * @param access_available 当前触摸源是否可访问的可选输出地址
   * @return 读取到触摸点返回 true，否则返回 false
   */
  bool ReadTouch(TouchPoint* point, bool* access_available = nullptr);

  /**
   * @brief 读取 LVGL 最近一次缓存的触摸点
   * @param points 触摸点输出数组
   * @param max_points 输出数组可容纳的最大触点数量
   * @param point_count 实际读取到的触点数量输出地址
   * @return 读取到至少一个触摸点返回 true，否则返回 false
   */
  bool ReadTouchPoints(
      TouchPoint* points, size_t max_points, size_t* point_count);

  /**
   * @brief 为一个熄屏所有者增加输入屏蔽引用
   */
  void AcquireSleepInputBlock();

  /**
   * @brief 释放一个熄屏所有者持有的输入屏蔽引用
   */
  void ReleaseSleepInputBlock();

  /**
   * @brief 独占一次屏幕休眠或唤醒硬件转换
   * @return 取得转换互斥锁返回 true，否则返回 false
   */
  bool BeginScreenTransition();

  /**
   * @brief 在限定时间内尝试独占一次屏幕硬件转换
   * @param timeout_ticks 最长等待的 FreeRTOS tick 数，0 表示不等待
   * @return 在限定时间内取得转换互斥锁返回 true
   */
  bool TryBeginScreenTransition(TickType_t timeout_ticks = 0);

  /**
   * @brief 结束当前屏幕硬件转换
   */
  void EndScreenTransition();

  /**
   * @brief 暂停新的硬件显示刷新并等待当前刷新结束
   * @return 显示刷新已安全暂停返回 true，否则返回 false
   */
  bool PauseDisplayFlush();

  /**
   * @brief 恢复向物理屏幕发送 LVGL 刷新
   */
  void ResumeDisplayFlush();

  /**
   * @brief 恢复硬件刷新并等待首个完整画面刷新到物理屏幕
   * @return 物理画面刷新完成返回 true，超时返回 false
   */
  bool ResumeDisplayFlushAndWaitForRefresh();

  /**
   * @brief 判断是否仍有熄屏所有者暂停物理屏幕刷新
   * @return 存在暂停引用返回 true
   */
  bool IsDisplayFlushPaused() const;

  /**
   * @brief 设置 LVGL 软件旋转角度
   * @param angle 旋转角度，须为 0/90/180/270
   */
  void SetDisplayRotation(int angle);

  /**
   * @brief 锁定 LVGL API 访问
   */
  void Lock();

  /**
   * @brief 解锁 LVGL API 访问
   */
  void Unlock();

 private:
  static constexpr int kLvglTickPeriodMs = 1;
  static constexpr int kLvglTaskStackBytes = 16 * 1024;
  static constexpr UBaseType_t kLvglTaskPriority = 1;
  static constexpr uint32_t kMinimumHandlerDelayMs = 10;
  static constexpr uint32_t kFlushPauseTimeoutMs = 1000;
  static constexpr uint32_t kDisplayRefreshTimeoutMs = 1000;
  static constexpr size_t kMaxTouchPointCount = 10;

  /**
   * @brief 处理 LVGL flush 回调
   * @param lvgl_display LVGL 显示对象
   * @param area 待刷新的屏幕区域
   * @param pixel_map 像素数据地址
   */
  static void FlushCallback(
      lv_display_t* lvgl_display, const lv_area_t* area, uint8_t* pixel_map);

  /**
   * @brief 处理屏幕 flush 完成回调
   * @param context 回调上下文
   */
  static void FlushReadyCallback(void* context);

  /**
   * @brief 处理物理屏幕完整画面刷新完成回调
   * @param context 回调上下文
   */
  static void RefreshDoneCallback(void* context);

  /**
   * @brief 读取 LVGL 指针输入状态
   * @param indev LVGL 输入设备
   * @param data 输入数据输出地址
   */
  static void TouchReadCallback(lv_indev_t* indev, lv_indev_data_t* data);

  static void EncoderReadCallback(lv_indev_t* indev, lv_indev_data_t* data);

  /**
   * @brief 在 LVGL 处理本次触摸坐标前转发已旋转的指针事件
   * @param self LVGL 端口实例
   * @param data 本次输入数据
   */
  static void NotifyPointerInput(LvglPort* self, const lv_indev_data_t* data);

  /**
   * @brief 读取实体键盘并转换为 LVGL keypad 输入
   * @param indev LVGL 输入设备
   * @param data 输入数据输出地址
   */
  static void KeyboardReadCallback(lv_indev_t* indev, lv_indev_data_t* data);

  /**
   * @brief 将通用实体键盘事件转换为 LVGL 键值
   * @param event 通用实体键盘事件
   * @return LVGL 键值，不支持的按键返回 0
   */
  static uint32_t KeyboardEventToLvglKey(const KeyboardInputEvent& event);

  /**
   * @brief 处理 LVGL tick 定时器回调
   * @param context 回调上下文
   */
  static void TickCallback(void* context);

  /**
   * @brief 进入 LVGL 任务入口
   * @param arg 任务参数
   */
  static void TaskEntry(void* arg);

  /**
   * @brief 获取当前 LVGL 颜色格式
   * @return LVGL 颜色格式
   */
  lv_color_format_t ColorFormat() const;

  /**
   * @brief 获取当前 PPA 颜色格式
   * @return PPA 颜色格式
   */
  ppa_srm_color_mode_t PpaColorMode() const;

  /**
   * @brief 获取绘制缓冲区字节数
   * @return 绘制缓冲区字节数
   */
  size_t DrawBufferSize() const;

  /**
   * @brief 运行 LVGL 任务循环
   */
  void TaskLoop();

  /**
   * @brief 减少暂停引用并请求专用 LVGL 任务执行全屏刷新
   * @return 本次刷新代次，未真正恢复硬件刷新返回 0
   */
  uint32_t ResumeDisplayFlushInternal();

  /**
   * @brief 获取旋转后的临时缓冲区
   * @param size 需要的缓冲区大小
   * @return 缓冲区地址，分配失败返回 nullptr
   */
  void* EnsureRotationBuffer(size_t size);

  /**
   * @brief 使用 PPA 或 LVGL 软件旋转刷新区域
   * @param lvgl_display LVGL 显示对象
   * @param area 待旋转区域
   * @param pixel_map 原始像素数据
   * @param rotated_area 旋转后的区域输出
   * @param rotated_pixel_map 旋转后的像素数据输出
   * @return 旋转成功返回 true
   */
  bool RotateFlushBuffer(lv_display_t* lvgl_display, const lv_area_t* area,
      uint8_t* pixel_map, lv_area_t* rotated_area, uint8_t** rotated_pixel_map);

  /**
   * @brief 在屏幕访问锁内按指定模式读取硬件触摸点
   * @param mode 单点或多点读取模式
   * @param points 触摸点输出数组
   * @param max_points 输出数组可容纳的最大触点数量
   * @param point_count 实际读取到的触点数量输出地址
   * @param input_must_be_enabled 是否要求 LVGL 输入处于启用状态
   * @param access_available 触摸硬件当前是否可访问的可选输出地址
   * @return 读取到至少一个触摸点返回 true，否则返回 false
   */
  bool ReadHardwareTouch(TouchReadMode mode, TouchPoint* points,
      size_t max_points, size_t* point_count, bool input_must_be_enabled,
      bool* access_available);

  ScreenProvider* screen_ = nullptr;
  ScreenProvider* touch_ = nullptr;
  EncoderProvider* encoder_ = nullptr;
  lv_indev_t* encoder_input_device_ = nullptr;
  lv_group_t* encoder_group_ = nullptr;
  EncoderInputBridge encoder_input_;
  KeyboardExpansionProvider* keyboard_ = nullptr;
  lv_display_t* lvgl_display_ = nullptr;
  lv_indev_t* input_device_ = nullptr;
  lv_indev_t* keyboard_input_device_ = nullptr;
  lv_group_t* keyboard_group_ = nullptr;
  KeyboardInputEventCallback keyboard_input_event_callback_;
  PointerInputInterceptor pointer_input_interceptor_;
  uint8_t active_keyboard_key_id_ = 0;
  uint32_t active_lvgl_key_ = 0;
  // 专用 LVGL 任务句柄，用于在恢复刷新时立即唤醒渲染循环。
  TaskHandle_t task_handle_ = nullptr;
  std::atomic<bool> input_blocked_{false};
  // 自动渐暗期间允许实体键盘继续输入并取消本次锁屏。
  std::atomic<bool> keyboard_input_allowed_while_blocked_{false};
  std::atomic<bool> keyboard_input_activity_pending_{false};
  // 多个熄屏所有者共享的输入屏蔽引用数。
  std::atomic<uint32_t> sleep_input_block_count_{0};
  // 多个熄屏所有者共享的 LVGL 硬件刷新暂停引用数。
  std::atomic<uint32_t> display_flush_pause_count_{0};
  // 标记旋转处理或异步面板传输仍在执行，供熄屏流程等待。
  std::atomic<bool> display_flush_in_progress_{false};
  // 标记当前面板 DMA 传输由全屏投屏直刷发起，回调时无需通知 lv_display_flush_ready。
  std::atomic<bool> direct_blit_in_progress_{false};
  // 恢复显示后请求 LVGL 任务在自己的锁内执行一次全屏重绘。
  std::atomic<bool> display_refresh_requested_{false};
  // 每次恢复硬件刷新时递增，用于区分不同的首帧请求。
  std::atomic<uint32_t> display_refresh_request_generation_{0};
  // 当前由 LVGL 任务绘制并等待异步传输结束的首帧代次。
  std::atomic<uint32_t> display_refresh_rendering_generation_{0};
  // RefreshDoneCallback 已确认物理屏幕刷新完成的首帧代次。
  std::atomic<uint32_t> display_refresh_completed_generation_{0};
  // 最后一个像素区域传输完成后，等待下一次物理画面刷新完成。
  std::atomic<bool> display_refresh_scanout_pending_{false};
  // 当前首帧的任一刷新区域是否未能提交到物理面板。
  std::atomic<bool> display_refresh_failed_{false};
  // 硬件边缘提示只负责衔接首个有效坐标，不直接决定返回操作。
  std::atomic<bool> active_edge_touch_flag_{false};
  std::atomic<bool> pending_edge_touch_flag_{false};
  std::atomic<int64_t> pending_edge_touch_time_ms_{0};
  std::atomic<bool> has_last_touch_point_{false};
  std::atomic<TouchReadMode> touch_read_mode_{TouchReadMode::kSinglePoint};
  // 触摸缓存由 LVGL 回调更新，其他任务只读取快照。
  std::array<TouchPoint, kMaxTouchPointCount> cached_touch_points_ = {};
  size_t cached_touch_point_count_ = 0;
  portMUX_TYPE touch_cache_lock_ = portMUX_INITIALIZER_UNLOCKED;
  bool ppa_rotation_available_ = false;
  PpaSrmHelper ppa_rotation_;
  void* rotation_buffer_ = nullptr;
  size_t rotation_buffer_size_ = 0;
  lv_point_t last_touch_point_ = {};
  _lock_t lock_ = nullptr;
  // 串行化触摸读取、面板休眠唤醒以及相邻的熄屏存储事务。
  StaticSemaphore_t screen_transition_mutex_buffer_;
  SemaphoreHandle_t screen_transition_mutex_ = nullptr;
};

}  // namespace lilygo_box::hal
