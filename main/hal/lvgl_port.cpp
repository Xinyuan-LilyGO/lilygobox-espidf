/*
 * @Description: LVGL 显示刷新、触摸读取与任务循环实现
 */
#include "hal/lvgl_port.h"

#include <algorithm>
#include <utility>

#include "base/logger.h"
#include "base/task.h"
#include "draw/lv_draw_buf.h"
#include "draw/sw/lv_draw_sw_utils.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace lilygo_box::hal {
namespace {

constexpr uint16_t kKeyboardRepeatIntervalMs = 50;
constexpr int64_t kHardwareEdgeHintLifetimeMs = 200;

/**
 * @brief 判断触摸点坐标是否落在当前屏幕有效范围内。
 * @param point 触摸点信息。
 * @param screen_width 屏幕宽度。
 * @param screen_height 屏幕高度。
 * @return 触摸点坐标有效返回 true，否则返回 false。
 */
bool IsValidTouchPoint(
    const TouchPoint& point, int screen_width, int screen_height) {
  return point.x >= 0 && point.x < screen_width && point.y >= 0 &&
         point.y < screen_height;
}

ppa_srm_rotation_angle_t ToPpaRotation(lv_display_rotation_t rotation) {
  switch (rotation) {
    case LV_DISPLAY_ROTATION_90:
      return PPA_SRM_ROTATION_ANGLE_90;
    case LV_DISPLAY_ROTATION_180:
      return PPA_SRM_ROTATION_ANGLE_180;
    case LV_DISPLAY_ROTATION_270:
      return PPA_SRM_ROTATION_ANGLE_270;
    default:
      return PPA_SRM_ROTATION_ANGLE_0;
  }
}

/**
 * @brief 将 LVGL 显示旋转枚举转换为角度
 * @param rotation LVGL 显示旋转枚举
 * @return 对应的 0、90、180 或 270 度角度值
 */
int DisplayRotationAngle(lv_display_rotation_t rotation) {
  switch (rotation) {
    case LV_DISPLAY_ROTATION_90:
      return 90;
    case LV_DISPLAY_ROTATION_180:
      return 180;
    case LV_DISPLAY_ROTATION_270:
      return 270;
    default:
      return 0;
  }
}

lv_display_rotation_t CombineDisplayRotation(
    lv_display_rotation_t rotation, int base_angle) {
  const int effective_angle =
      ((DisplayRotationAngle(rotation) + base_angle) % 360 + 360) % 360;
  switch (effective_angle) {
    case 90:
      return LV_DISPLAY_ROTATION_90;
    case 180:
      return LV_DISPLAY_ROTATION_180;
    case 270:
      return LV_DISPLAY_ROTATION_270;
    default:
      return LV_DISPLAY_ROTATION_0;
  }
}

}  // namespace

LvglPort::~LvglPort() {
  if (rotation_buffer_ != nullptr) {
    heap_caps_free(rotation_buffer_);
    rotation_buffer_ = nullptr;
    rotation_buffer_size_ = 0;
  }
}

bool LvglPort::Init(ScreenProvider* screen, KeyboardExpansionProvider* keyboard,
    EncoderProvider* encoder) {
  if (screen == nullptr) {
    return false;
  }

  screen_transition_mutex_ =
      xSemaphoreCreateMutexStatic(&screen_transition_mutex_buffer_);
  if (screen_transition_mutex_ == nullptr) {
    return false;
  }

  screen_ = screen;
  touch_ = screen->TouchProvider();
  encoder_ = encoder;
  keyboard_ = keyboard;
  lv_init();

  lvgl_display_ =
      lv_display_create(screen_->ScreenWidth(), screen_->ScreenHeight());
  if (lvgl_display_ == nullptr) {
    return false;
  }

  lv_display_set_user_data(lvgl_display_, this);
  lv_display_set_color_format(lvgl_display_, ColorFormat());
  lv_display_set_physical_resolution(
      lvgl_display_, screen_->ScreenWidth(), screen_->ScreenHeight());

  void* buffer = heap_caps_malloc(DrawBufferSize(), MALLOC_CAP_SPIRAM);
  if (buffer == nullptr) {
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "LVGL draw buffer allocation failed\n");
    return false;
  }

  lv_display_set_buffers(lvgl_display_, buffer, nullptr, DrawBufferSize(),
      LV_DISPLAY_RENDER_MODE_PARTIAL);
  lv_display_set_flush_cb(lvgl_display_, FlushCallback);
  ppa_rotation_available_ = ppa_rotation_.Init();
  if (!ppa_rotation_available_) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "PPA rotation init failed, using LVGL software rotation\n");
  }

  if (touch_ != nullptr) {
    input_device_ = lv_indev_create();
    if (input_device_ == nullptr) {
      return false;
    }
    lv_indev_set_type(input_device_, LV_INDEV_TYPE_POINTER);
    lv_indev_set_user_data(input_device_, this);
    lv_indev_set_read_cb(input_device_, TouchReadCallback);
    lv_indev_set_display(input_device_, lvgl_display_);
    lv_indev_set_long_press_repeat_time(
        input_device_, kKeyboardRepeatIntervalMs);
  }

  if (encoder_ != nullptr) {
    encoder_group_ = lv_group_create();
    encoder_input_device_ = lv_indev_create();
    if (encoder_group_ == nullptr || encoder_input_device_ == nullptr) {
      return false;
    }
    // 不设为默认组，避免 LVGL 控件构造函数自动加入隐藏页面和装饰按钮。
    lv_group_set_wrap(encoder_group_, true);
    lv_indev_set_type(encoder_input_device_, LV_INDEV_TYPE_ENCODER);
    lv_indev_set_user_data(encoder_input_device_, this);
    lv_indev_set_display(encoder_input_device_, lvgl_display_);
    lv_indev_set_group(encoder_input_device_, encoder_group_);
    lv_indev_set_read_cb(encoder_input_device_, EncoderReadCallback);
    encoder_input_.Init(encoder_, encoder_input_device_, encoder_group_,
        [this]() { return IsInputBlocked() || IsDisplayFlushPaused(); });
  }

  if (keyboard_ != nullptr) {
    keyboard_group_ = lv_group_create();
    keyboard_input_device_ = lv_indev_create();
    if (keyboard_group_ == nullptr || keyboard_input_device_ == nullptr) {
      return false;
    }
    lv_group_set_default(keyboard_group_);
    lv_indev_set_type(keyboard_input_device_, LV_INDEV_TYPE_KEYPAD);
    lv_indev_set_user_data(keyboard_input_device_, this);
    lv_indev_set_read_cb(keyboard_input_device_, KeyboardReadCallback);
    lv_indev_set_display(keyboard_input_device_, lvgl_display_);
    lv_indev_set_group(keyboard_input_device_, keyboard_group_);
    lv_indev_set_long_press_repeat_time(
        keyboard_input_device_, kKeyboardRepeatIntervalMs);
  }

  const ScreenProviderDisplayCallbacks display_callbacks = {
      .flush_ready_callback = FlushReadyCallback,
      .refresh_done_callback = RefreshDoneCallback,
      .callback_context = this,
  };
  if (!screen_->RegisterScreenDisplayCallbacks(display_callbacks)) {
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "RegisterScreenDisplayCallbacks failed\n");
    return false;
  }

  const esp_timer_create_args_t tick_timer_args = {
      .callback = TickCallback,
      .arg = this,
      .dispatch_method = ESP_TIMER_TASK,
      .name = "lvgl_tick",
      .skip_unhandled_events = false,
  };
  esp_timer_handle_t tick_timer = nullptr;
  esp_err_t result = esp_timer_create(&tick_timer_args, &tick_timer);
  if (result != ESP_OK) {
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "esp_timer_create failed: %s (%#X)\n", esp_err_to_name(result),
        static_cast<unsigned>(result));
    return false;
  }

  result = esp_timer_start_periodic(tick_timer, kLvglTickPeriodMs * 1000);
  if (result != ESP_OK) {
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "esp_timer_start_periodic failed: %s (%#X)\n", esp_err_to_name(result),
        static_cast<unsigned>(result));
    return false;
  }
  return true;
}

bool LvglPort::PauseForSystemRestart() {
  // 菜单回调正在 LVGL 任务的锁内执行，不能再次获取非递归锁。
  if (xTaskGetCurrentTaskHandle() != task_handle_) {
    const TickType_t started = xTaskGetTickCount();
    while (_lock_try_acquire(&lock_) != 0) {
      if (xTaskGetTickCount() - started >= pdMS_TO_TICKS(kFlushPauseTimeoutMs)) {
        LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
            "Wait for LVGL lock before system restart timed out\n");
        return false;
      }
      vTaskDelay(std::max<TickType_t>(1, pdMS_TO_TICKS(1)));
    }
  }
  SetInputBlocked(true);
  return PauseDisplayFlush();
}

bool LvglPort::Start() {
  const BaseType_t result = tasks::CreateInternal(TaskEntry, "lvgl", kLvglTaskStackBytes,
      this, kLvglTaskPriority, &task_handle_);
  return result == pdPASS;
}

void LvglPort::SetEncoderCallbacks(std::function<bool()> prepare,
    std::function<void()> back, std::function<bool()> editing_back,
    std::function<bool(bool active, int32_t position)> touch_drag) {
  encoder_input_.SetCallbacks(std::move(prepare), std::move(back),
      std::move(editing_back), std::move(touch_drag));
}

void LvglPort::EncoderReadCallback(lv_indev_t* indev, lv_indev_data_t* data) {
  auto* self = static_cast<LvglPort*>(lv_indev_get_user_data(indev));
  if (self == nullptr) return;
  self->encoder_input_.Read(
      data, self->IsInputBlocked(), self->IsDisplayFlushPaused());
}

void LvglPort::SetKeyboardInputEventCallback(
    KeyboardInputEventCallback callback) {
  keyboard_input_event_callback_ = std::move(callback);
}

/**
 * @brief 设置 LVGL 控件处理前的已旋转指针输入拦截器
 * @param interceptor 指针输入拦截器，空回调表示停止拦截
 */
void LvglPort::SetPointerInputInterceptor(PointerInputInterceptor interceptor) {
  pointer_input_interceptor_ = std::move(interceptor);
}

bool LvglPort::ConsumeKeyboardInputActivity() {
  return keyboard_input_activity_pending_.exchange(false);
}

bool LvglPort::IsKeyboardInputAllowedWhileBlocked() const {
  return input_blocked_.load(std::memory_order_acquire) &&
         keyboard_input_allowed_while_blocked_.load(
             std::memory_order_acquire) &&
         sleep_input_block_count_.load(std::memory_order_acquire) == 0;
}

void LvglPort::SetInputBlocked(bool blocked, bool allow_keyboard_input) {
  keyboard_input_allowed_while_blocked_.store(blocked && allow_keyboard_input);
  input_blocked_.store(blocked);
  active_edge_touch_flag_ = false;
  pending_edge_touch_flag_ = false;
  pending_edge_touch_time_ms_ = 0;
  has_last_touch_point_ = false;
  portENTER_CRITICAL(&touch_cache_lock_);
  cached_touch_point_count_ = 0;
  portEXIT_CRITICAL(&touch_cache_lock_);
}

bool LvglPort::IsInputBlocked() const {
  return input_blocked_.load(std::memory_order_acquire) ||
         sleep_input_block_count_.load(std::memory_order_acquire) > 0;
}

void LvglPort::SetTouchReadMode(TouchReadMode mode) {
  if (touch_read_mode_.exchange(mode, std::memory_order_acq_rel) == mode) {
    return;
  }

  active_edge_touch_flag_ = false;
  pending_edge_touch_flag_ = false;
  pending_edge_touch_time_ms_ = 0;
  has_last_touch_point_ = false;
  portENTER_CRITICAL(&touch_cache_lock_);
  cached_touch_point_count_ = 0;
  portEXIT_CRITICAL(&touch_cache_lock_);
}

bool LvglPort::ReadTouch(TouchPoint* point, bool* access_available) {
  if (access_available != nullptr) {
    *access_available = false;
  }
  if (point == nullptr || touch_ == nullptr || IsDisplayFlushPaused()) {
    return false;
  }

  if (IsInputBlocked()) {
    size_t point_count = 0;
    return ReadHardwareTouch(TouchReadMode::kSinglePoint, point, 1,
        &point_count, false, access_available);
  }
  if (access_available != nullptr) {
    *access_available = true;
  }
  portENTER_CRITICAL(&touch_cache_lock_);
  const bool touched = cached_touch_point_count_ > 0;
  if (touched) {
    *point = cached_touch_points_[0];
  }
  portEXIT_CRITICAL(&touch_cache_lock_);
  return touched;
}

bool LvglPort::ReadTouchPoints(
    TouchPoint* points, size_t max_points, size_t* point_count) {
  if (point_count != nullptr) {
    *point_count = 0;
  }
  if (points == nullptr || max_points == 0 || point_count == nullptr) {
    return false;
  }

  portENTER_CRITICAL(&touch_cache_lock_);
  const size_t count = std::min(max_points, cached_touch_point_count_);
  for (size_t i = 0; i < count; ++i) {
    points[i] = cached_touch_points_[i];
  }
  portEXIT_CRITICAL(&touch_cache_lock_);
  *point_count = count;
  return count > 0;
}

bool LvglPort::ReadHardwareTouch(TouchReadMode mode, TouchPoint* points,
    size_t max_points, size_t* point_count, bool input_must_be_enabled,
    bool* access_available) {
  if (touch_ == nullptr) {
    if (point_count != nullptr) *point_count = 0;
    if (access_available != nullptr) *access_available = false;
    return false;
  }
  if (access_available != nullptr) {
    *access_available = false;
  }
  if (point_count != nullptr) {
    *point_count = 0;
  }
  if (points == nullptr || max_points == 0 || point_count == nullptr ||
      screen_ == nullptr || !TryBeginScreenTransition()) {
    return false;
  }

  const bool can_access =
      !IsDisplayFlushPaused() && (!input_must_be_enabled || !IsInputBlocked());
  if (access_available != nullptr) {
    *access_available = can_access;
  }
  bool touched = false;
  if (can_access) {
    if (mode == TouchReadMode::kMultiPoint) {
      touched = touch_->ReadScreenTouchPoints(points, max_points, point_count);
    } else {
      touched = touch_->ReadScreenTouch(&points[0]);
      *point_count = touched ? 1 : 0;
    }
  }
  EndScreenTransition();
  return touched;
}

void LvglPort::AcquireSleepInputBlock() {
  sleep_input_block_count_.fetch_add(1, std::memory_order_acq_rel);
  active_edge_touch_flag_ = false;
  pending_edge_touch_flag_ = false;
  pending_edge_touch_time_ms_ = 0;
  has_last_touch_point_ = false;
  portENTER_CRITICAL(&touch_cache_lock_);
  cached_touch_point_count_ = 0;
  portEXIT_CRITICAL(&touch_cache_lock_);
}

void LvglPort::ReleaseSleepInputBlock() {
  uint32_t count = sleep_input_block_count_.load(std::memory_order_acquire);
  while (count > 0 &&
         !sleep_input_block_count_.compare_exchange_weak(count, count - 1,
             std::memory_order_acq_rel, std::memory_order_acquire)) {
  }
}

bool LvglPort::BeginScreenTransition() {
  return screen_transition_mutex_ != nullptr &&
         xSemaphoreTake(screen_transition_mutex_, portMAX_DELAY) == pdTRUE;
}

bool LvglPort::TryBeginScreenTransition(TickType_t timeout_ticks) {
  return screen_transition_mutex_ != nullptr &&
         xSemaphoreTake(screen_transition_mutex_, timeout_ticks) == pdTRUE;
}

void LvglPort::EndScreenTransition() {
  if (screen_transition_mutex_ != nullptr) {
    xSemaphoreGive(screen_transition_mutex_);
  }
}

bool LvglPort::PauseDisplayFlush() {
  display_flush_pause_count_.fetch_add(1, std::memory_order_seq_cst);
  const TickType_t poll_ticks = std::max<TickType_t>(1, pdMS_TO_TICKS(1));
  const TickType_t timeout_ticks =
      std::max<TickType_t>(1, pdMS_TO_TICKS(kFlushPauseTimeoutMs));
  const TickType_t start_ticks = xTaskGetTickCount();
  while (xTaskGetTickCount() - start_ticks < timeout_ticks) {
    if (!display_flush_in_progress_.load(std::memory_order_seq_cst)) {
      return true;
    }
    vTaskDelay(poll_ticks);
  }
  if (!display_flush_in_progress_.load(std::memory_order_seq_cst)) {
    return true;
  }
  ResumeDisplayFlush();
  LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
      "Pause LVGL display flush timed out\n");
  return false;
}

void LvglPort::ResumeDisplayFlush() { ResumeDisplayFlushInternal(); }

bool LvglPort::ResumeDisplayFlushAndWaitForRefresh() {
  const uint32_t generation = ResumeDisplayFlushInternal();
  if (generation == 0) {
    return false;
  }

  const TickType_t poll_ticks = std::max<TickType_t>(1, pdMS_TO_TICKS(1));
  const TickType_t timeout_ticks =
      std::max<TickType_t>(1, pdMS_TO_TICKS(kDisplayRefreshTimeoutMs));
  const TickType_t start_ticks = xTaskGetTickCount();
  while (xTaskGetTickCount() - start_ticks < timeout_ticks) {
    if (display_refresh_completed_generation_.load(std::memory_order_acquire) ==
        generation) {
      return true;
    }
    vTaskDelay(poll_ticks);
  }
  if (display_refresh_completed_generation_.load(std::memory_order_acquire) ==
      generation) {
    return true;
  }
  LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
      "Wait for LVGL display refresh timed out\n");
  return false;
}

uint32_t LvglPort::ResumeDisplayFlushInternal() {
  uint32_t count = display_flush_pause_count_.load(std::memory_order_seq_cst);
  while (count > 0) {
    if (display_flush_pause_count_.compare_exchange_weak(count, count - 1,
            std::memory_order_seq_cst, std::memory_order_seq_cst)) {
      if (count == 1) {
        const uint32_t generation =
            display_refresh_request_generation_.fetch_add(
                1, std::memory_order_acq_rel) +
            1;
        display_refresh_rendering_generation_.store(
            0, std::memory_order_release);
        display_refresh_scanout_pending_.store(
            false, std::memory_order_release);
        display_refresh_failed_.store(false, std::memory_order_release);
        display_refresh_requested_.store(true, std::memory_order_release);
        if (task_handle_ != nullptr) {
          xTaskNotifyGive(task_handle_);
        }
        return generation;
      }
      return 0;
    }
  }
  return 0;
}

bool LvglPort::IsDisplayFlushPaused() const {
  return display_flush_pause_count_.load(std::memory_order_seq_cst) > 0;
}

void LvglPort::Lock() { _lock_acquire(&lock_); }

void LvglPort::Unlock() { _lock_release(&lock_); }

void LvglPort::SetDisplayRotation(int angle) {
  if (lvgl_display_ == nullptr) return;

  lv_display_rotation_t rotation = LV_DISPLAY_ROTATION_0;
  switch (angle) {
    case 90:
      rotation = LV_DISPLAY_ROTATION_90;
      break;
    case 180:
      rotation = LV_DISPLAY_ROTATION_180;
      break;
    case 270:
      rotation = LV_DISPLAY_ROTATION_270;
      break;
    default:
      rotation = LV_DISPLAY_ROTATION_0;
      break;
  }
  // LVGL 回调可直接调用；其他任务必须由调用方持有 LVGL 锁。
  // 页面销毁和重建由 UI 管理器延迟执行，不在尺寸事件中同步删除。
  lv_display_set_rotation(lvgl_display_, rotation);
  lv_obj_t* active_screen = lv_screen_active();
  if (active_screen != nullptr) {
    lv_obj_send_event(active_screen, LV_EVENT_REFRESH, nullptr);
  }
}

void LvglPort::FlushCallback(
    lv_display_t* lvgl_display, const lv_area_t* area, uint8_t* pixel_map) {
  auto* self = static_cast<LvglPort*>(lv_display_get_user_data(lvgl_display));
  if (self == nullptr || self->screen_ == nullptr) {
    lv_display_flush_ready(lvgl_display);
    return;
  }
  // 若全屏投屏直刷的上一帧异步 DMA 仍在发送，短暂等待其完成再复用 rotation_buffer_。
  if (self->direct_blit_in_progress_.load(std::memory_order_acquire)) {
    for (int i = 0;
         i < 25 && self->direct_blit_in_progress_.load(std::memory_order_acquire);
         ++i) {
      vTaskDelay(pdMS_TO_TICKS(1));
    }
  }
  if (self->display_flush_pause_count_.load(std::memory_order_seq_cst) > 0) {
    self->display_refresh_failed_.store(true, std::memory_order_release);
    lv_display_flush_ready(lvgl_display);
    return;
  }

  self->display_flush_in_progress_.store(true, std::memory_order_seq_cst);
  if (self->display_flush_pause_count_.load(std::memory_order_seq_cst) > 0) {
    self->display_refresh_failed_.store(true, std::memory_order_release);
    self->display_flush_in_progress_.store(false, std::memory_order_seq_cst);
    lv_display_flush_ready(lvgl_display);
    return;
  }

  lv_area_t flush_area = *area;
  uint8_t* flush_pixels = pixel_map;
  if (!self->RotateFlushBuffer(
          lvgl_display, area, pixel_map, &flush_area, &flush_pixels)) {
    self->display_refresh_failed_.store(true, std::memory_order_release);
    self->display_flush_in_progress_.store(false, std::memory_order_seq_cst);
    lv_display_flush_ready(lvgl_display);
    return;
  }
  if (self->display_flush_pause_count_.load(std::memory_order_seq_cst) > 0) {
    self->display_refresh_failed_.store(true, std::memory_order_release);
    self->display_flush_in_progress_.store(false, std::memory_order_seq_cst);
    lv_display_flush_ready(lvgl_display);
    return;
  }

  const bool result = self->screen_->WriteScreenPixels(flush_area.x1,
      flush_area.y1, flush_area.x2 + 1, flush_area.y2 + 1, flush_pixels);
  if (!result) {
    self->display_refresh_failed_.store(true, std::memory_order_release);
    self->display_flush_in_progress_.store(false, std::memory_order_seq_cst);
    LogMessage(
        LogLevel::kError, __FILE__, __LINE__, "WriteScreenPixels failed\n");
    lv_display_flush_ready(lvgl_display);
  }
}

void LvglPort::FlushReadyCallback(void* context) {
  auto* self = static_cast<LvglPort*>(context);
  if (self != nullptr && self->lvgl_display_ != nullptr) {
    if (self->direct_blit_in_progress_.exchange(
            false, std::memory_order_acq_rel)) {
      self->display_flush_in_progress_.store(false, std::memory_order_seq_cst);
      return;
    }
    const bool is_last_flush = lv_display_flush_is_last(self->lvgl_display_);
    if (is_last_flush &&
        !self->display_refresh_failed_.load(std::memory_order_acquire) &&
        self->display_refresh_rendering_generation_.load(
            std::memory_order_acquire) != 0) {
      self->display_refresh_scanout_pending_.store(
          true, std::memory_order_release);
    }
    self->display_flush_in_progress_.store(false, std::memory_order_seq_cst);
    lv_display_flush_ready(self->lvgl_display_);
  }
}

void LvglPort::RefreshDoneCallback(void* context) {
  auto* self = static_cast<LvglPort*>(context);
  if (self == nullptr ||
      self->display_refresh_failed_.load(std::memory_order_acquire)) {
    return;
  }

  if (!self->display_refresh_scanout_pending_.exchange(
          false, std::memory_order_acq_rel)) {
    return;
  }

  const uint32_t generation =
      self->display_refresh_rendering_generation_.exchange(
          0, std::memory_order_acq_rel);
  if (generation != 0) {
    self->display_refresh_completed_generation_.store(
        generation, std::memory_order_release);
  }
}

void LvglPort::TouchReadCallback(lv_indev_t* indev, lv_indev_data_t* data) {
  auto* self = static_cast<LvglPort*>(lv_indev_get_user_data(indev));
  if (self == nullptr || self->screen_ == nullptr) {
    data->state = LV_INDEV_STATE_REL;
    return;
  }

  const int64_t now_ms = esp_timer_get_time() / 1000;
  const int64_t pending_edge_time_ms =
      self->pending_edge_touch_time_ms_.load(std::memory_order_acquire);
  if (pending_edge_time_ms > 0 &&
      now_ms - pending_edge_time_ms > kHardwareEdgeHintLifetimeMs) {
    self->pending_edge_touch_flag_ = false;
    self->pending_edge_touch_time_ms_ = 0;
  }

  if (self->input_blocked_.load() ||
      self->sleep_input_block_count_.load(std::memory_order_acquire) > 0) {
    self->active_edge_touch_flag_ = false;
    self->pending_edge_touch_flag_ = false;
    self->pending_edge_touch_time_ms_ = 0;
    self->has_last_touch_point_ = false;
    portENTER_CRITICAL(&self->touch_cache_lock_);
    self->cached_touch_point_count_ = 0;
    portEXIT_CRITICAL(&self->touch_cache_lock_);
    data->state = LV_INDEV_STATE_REL;
    NotifyPointerInput(self, data);
    return;
  }

  TouchPoint point = {};
  std::array<TouchPoint, kMaxTouchPointCount> sampled_points = {};
  size_t sampled_point_count = 0;
  size_t valid_point_count = 0;
  bool access_available = false;
  const TouchReadMode read_mode =
      self->touch_read_mode_.load(std::memory_order_acquire);
  bool result = self->ReadHardwareTouch(read_mode, sampled_points.data(),
      sampled_points.size(), &sampled_point_count, true, &access_available);
  if (access_available) {
    bool edge_touch = false;
    if (result) {
      for (size_t i = 0; i < sampled_point_count; ++i) {
        const TouchPoint& sampled_point = sampled_points[i];
        edge_touch = edge_touch || sampled_point.edge_touch_flag;
        if (!IsValidTouchPoint(sampled_point, self->screen_->ScreenWidth(),
                self->screen_->ScreenHeight())) {
          continue;
        }
        sampled_points[valid_point_count++] = sampled_point;
      }
    }
    if (valid_point_count > 0) {
      point = sampled_points[0];
      point.edge_touch_flag = point.edge_touch_flag || edge_touch;
      result = true;
    } else if (edge_touch) {
      point.x = -1;
      point.y = -1;
      point.edge_touch_flag = true;
      result = true;
    } else {
      result = false;
    }
  }
  if (!access_available) {
    if (self->IsInputBlocked() || self->IsDisplayFlushPaused()) {
      self->active_edge_touch_flag_ = false;
      self->pending_edge_touch_flag_ = false;
      self->pending_edge_touch_time_ms_ = 0;
      self->has_last_touch_point_ = false;
      portENTER_CRITICAL(&self->touch_cache_lock_);
      self->cached_touch_point_count_ = 0;
      portEXIT_CRITICAL(&self->touch_cache_lock_);
      data->state = LV_INDEV_STATE_REL;
      NotifyPointerInput(self, data);
      return;
    }
    if (self->has_last_touch_point_.load(std::memory_order_acquire)) {
      data->state = LV_INDEV_STATE_PR;
      data->point = self->last_touch_point_;
    } else {
      data->state = LV_INDEV_STATE_REL;
    }
    NotifyPointerInput(self, data);
    return;
  }

  portENTER_CRITICAL(&self->touch_cache_lock_);
  const bool input_available =
      !self->IsInputBlocked() && !self->IsDisplayFlushPaused();
  if (input_available) {
    for (size_t i = 0; i < valid_point_count; ++i) {
      self->cached_touch_points_[i] = sampled_points[i];
    }
    self->cached_touch_point_count_ = valid_point_count;
  } else {
    self->cached_touch_point_count_ = 0;
  }
  portEXIT_CRITICAL(&self->touch_cache_lock_);
  if (!input_available) {
    self->active_edge_touch_flag_ = false;
    self->pending_edge_touch_flag_ = false;
    self->pending_edge_touch_time_ms_ = 0;
    self->has_last_touch_point_ = false;
    data->state = LV_INDEV_STATE_REL;
    NotifyPointerInput(self, data);
    return;
  }

  if (result) {
    const bool valid_point = IsValidTouchPoint(
        point, self->screen_->ScreenWidth(), self->screen_->ScreenHeight());
    if (!valid_point) {
      self->active_edge_touch_flag_ = false;
      const bool had_last_touch =
          self->has_last_touch_point_.load(std::memory_order_acquire);
      if (had_last_touch) {
        // 无坐标报告出现在一次有效触摸之后时表示释放，不得重新武装
        // 边缘提示，否则普通点击会被延长并可能阻止自动锁屏。
        self->pending_edge_touch_flag_ = false;
        self->pending_edge_touch_time_ms_ = 0;
        data->state = LV_INDEV_STATE_REL;
        data->point = self->last_touch_point_;
        NotifyPointerInput(self, data);
        self->has_last_touch_point_ = false;
        return;
      }
      if (point.edge_touch_flag) {
        self->pending_edge_touch_flag_ = true;
        self->pending_edge_touch_time_ms_ = now_ms;
      }
      data->state = LV_INDEV_STATE_REL;
      NotifyPointerInput(self, data);
      return;
    }

    self->active_edge_touch_flag_ =
        point.edge_touch_flag || self->pending_edge_touch_flag_.exchange(
                                     false, std::memory_order_acq_rel);
    self->pending_edge_touch_time_ms_ = 0;
    self->last_touch_point_.x = point.x;
    self->last_touch_point_.y = point.y;
    self->has_last_touch_point_.store(true, std::memory_order_release);

    data->state = LV_INDEV_STATE_PR;
    data->point.x = point.x;
    data->point.y = point.y;
    NotifyPointerInput(self, data);
    return;
  }

  const bool had_last_touch =
      self->has_last_touch_point_.load(std::memory_order_acquire);
  if (had_last_touch) {
    data->point = self->last_touch_point_;
  }
  self->active_edge_touch_flag_ = false;
  if (had_last_touch) {
    self->pending_edge_touch_flag_ = false;
    self->pending_edge_touch_time_ms_ = 0;
  }
  data->state = LV_INDEV_STATE_REL;
  NotifyPointerInput(self, data);
  self->has_last_touch_point_ = false;
}

/**
 * @brief 将本次已旋转的指针输入转发给输入拦截器
 * @param self LVGL 端口实例
 * @param data 本次指针输入数据
 */
void LvglPort::NotifyPointerInput(LvglPort* self, const lv_indev_data_t* data) {
  if (self == nullptr || data == nullptr || !self->pointer_input_interceptor_) {
    return;
  }

  lv_point_t point = {};
  if (data->state == LV_INDEV_STATE_PRESSED) {
    point = data->point;
    lv_display_rotate_point(self->lvgl_display_, &point);
  }
  const int rotation_angle =
      DisplayRotationAngle(lv_display_get_rotation(self->lvgl_display_));
  const bool hardware_edge_hint =
      self->active_edge_touch_flag_.load(std::memory_order_acquire) &&
      self->screen_ != nullptr &&
      self->screen_->SupportsHardwareEdgeTouchHint(rotation_angle);
  if (self->pointer_input_interceptor_(
          data->state, point, hardware_edge_hint) &&
      self->input_device_ != nullptr) {
    lv_indev_wait_release(self->input_device_);
  }
}

uint32_t LvglPort::KeyboardEventToLvglKey(const KeyboardInputEvent& event) {
  switch (event.key) {
    case KeyboardKey::kCharacter:
      return event.character;
    case KeyboardKey::kEscape:
      return LV_KEY_ESC;
    case KeyboardKey::kBackspace:
      return LV_KEY_BACKSPACE;
    case KeyboardKey::kEnter:
      return LV_KEY_ENTER;
    case KeyboardKey::kLineBreak:
      return kLineBreakKey;
    case KeyboardKey::kNext:
      return LV_KEY_NEXT;
    case KeyboardKey::kPrevious:
      return LV_KEY_PREV;
    case KeyboardKey::kUp:
      return LV_KEY_UP;
    case KeyboardKey::kDown:
      return LV_KEY_DOWN;
    case KeyboardKey::kLeft:
      return LV_KEY_LEFT;
    case KeyboardKey::kRight:
      return LV_KEY_RIGHT;
    default:
      return 0;
  }
}

void LvglPort::KeyboardReadCallback(lv_indev_t* indev, lv_indev_data_t* data) {
  auto* self = static_cast<LvglPort*>(lv_indev_get_user_data(indev));
  if (self == nullptr || self->keyboard_ == nullptr) {
    data->key = 0;
    data->state = LV_INDEV_STATE_RELEASED;
    return;
  }

  data->key = self->active_lvgl_key_;
  data->state = self->active_keyboard_key_id_ == 0 ? LV_INDEV_STATE_RELEASED
                                                   : LV_INDEV_STATE_PRESSED;
  if (self->IsInputBlocked() && !self->IsKeyboardInputAllowedWhileBlocked()) {
    self->active_keyboard_key_id_ = 0;
    self->active_lvgl_key_ = 0;
    data->key = 0;
    data->state = LV_INDEV_STATE_RELEASED;
    return;
  }

  KeyboardInputEvent event;
  if (!self->keyboard_->ReadKeyboardInputEvent(&event)) {
    KeyboardExpansionStatus status;
    if (self->active_keyboard_key_id_ != 0 &&
        self->keyboard_->ReadKeyboardExpansionStatus(&status) &&
        status.state == KeyboardExpansionState::kDisconnected) {
      data->key = self->active_lvgl_key_;
      data->state = LV_INDEV_STATE_RELEASED;
      self->active_keyboard_key_id_ = 0;
      self->active_lvgl_key_ = 0;
    }
    return;
  }
  data->continue_reading = true;
  if (event.pressed) {
    self->keyboard_input_activity_pending_.store(
        true, std::memory_order_release);
  }
  if (self->keyboard_input_event_callback_) {
    self->keyboard_input_event_callback_(event);
  }

  if (event.pressed) {
    const uint32_t lvgl_key = KeyboardEventToLvglKey(event);
    if (lvgl_key == 0) {
      return;
    }
    self->active_keyboard_key_id_ = event.key_id;
    self->active_lvgl_key_ = lvgl_key;
    data->key = lvgl_key;
    data->state = LV_INDEV_STATE_PRESSED;
    return;
  }

  if (event.key_id == self->active_keyboard_key_id_) {
    data->key = self->active_lvgl_key_;
    data->state = LV_INDEV_STATE_RELEASED;
    self->active_keyboard_key_id_ = 0;
    self->active_lvgl_key_ = 0;
  }
}

void LvglPort::TickCallback(void*) { lv_tick_inc(kLvglTickPeriodMs); }

void LvglPort::TaskEntry(void* arg) {
  auto* self = static_cast<LvglPort*>(arg);
  self->TaskLoop();
}

lv_color_format_t LvglPort::ColorFormat() const {
  switch (screen_->ScreenBitsPerPixel()) {
    case 16:
      return LV_COLOR_FORMAT_RGB565;
    case 24:
      return LV_COLOR_FORMAT_RGB888;
    default:
      LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
          "Unsupported color depth %d, falling back to RGB565\n",
          screen_->ScreenBitsPerPixel());
      return LV_COLOR_FORMAT_RGB565;
  }
}

ppa_srm_color_mode_t LvglPort::PpaColorMode() const {
  switch (screen_->ScreenBitsPerPixel()) {
    case 24:
      return PPA_SRM_COLOR_MODE_RGB888;
    case 16:
    default:
      return PPA_SRM_COLOR_MODE_RGB565;
  }
}

size_t LvglPort::DrawBufferSize() const {
  const size_t bytes_per_pixel = screen_->ScreenBitsPerPixel() / 8;
  return static_cast<size_t>(screen_->ScreenWidth()) * screen_->ScreenHeight() *
         bytes_per_pixel;
}

void* LvglPort::EnsureRotationBuffer(size_t size) {
  if (rotation_buffer_ != nullptr && rotation_buffer_size_ >= size) {
    return rotation_buffer_;
  }

  if (rotation_buffer_ != nullptr) {
    heap_caps_free(rotation_buffer_);
    rotation_buffer_ = nullptr;
    rotation_buffer_size_ = 0;
  }

  const size_t cache_line_size = ppa_rotation_.CacheLineSize();
  const size_t alignment =
      cache_line_size > 0 ? std::max<size_t>(cache_line_size, sizeof(void*))
                          : sizeof(void*);
  const size_t aligned_size = AlignUp(size, alignment);
  rotation_buffer_ = heap_caps_aligned_alloc(
      alignment, aligned_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (rotation_buffer_ == nullptr) {
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "LVGL rotation buffer allocation failed (%u bytes)\n",
        static_cast<unsigned>(aligned_size));
    return nullptr;
  }

  rotation_buffer_size_ = aligned_size;
  return rotation_buffer_;
}

bool LvglPort::RotateFlushBuffer(lv_display_t* lvgl_display,
    const lv_area_t* area, uint8_t* pixel_map, lv_area_t* rotated_area,
    uint8_t** rotated_pixel_map) {
  const lv_display_rotation_t rotation = lv_display_get_rotation(lvgl_display);
  const int base_angle =
      screen_ != nullptr
          ? ((screen_->ScreenBaseRotationAngle() % 360) + 360) % 360
          : 0;
  const lv_display_rotation_t effective_rotation =
      CombineDisplayRotation(rotation, base_angle);

  *rotated_area = *area;
  lv_display_rotate_area(lvgl_display, rotated_area);
  if (base_angle == 180 && screen_ != nullptr) {
    const int32_t phys_w = screen_->ScreenWidth();
    const int32_t phys_h = screen_->ScreenHeight();
    const lv_area_t temp = *rotated_area;
    rotated_area->x1 = phys_w - 1 - temp.x2;
    rotated_area->x2 = phys_w - 1 - temp.x1;
    rotated_area->y1 = phys_h - 1 - temp.y2;
    rotated_area->y2 = phys_h - 1 - temp.y1;
  }

  if (effective_rotation == LV_DISPLAY_ROTATION_0) {
    *rotated_pixel_map = pixel_map;
    return true;
  }

  const int32_t src_width = lv_area_get_width(area);
  const int32_t src_height = lv_area_get_height(area);
  const uint32_t src_stride =
      lv_draw_buf_width_to_stride(src_width, ColorFormat());
  const uint32_t dest_stride = lv_draw_buf_width_to_stride(
      lv_area_get_width(rotated_area), ColorFormat());
  const size_t dest_size =
      static_cast<size_t>(dest_stride) * lv_area_get_height(rotated_area);
  void* dest = EnsureRotationBuffer(dest_size);
  if (dest == nullptr) {
    return false;
  }

  bool ppa_done = false;
  if (ppa_rotation_available_) {
    PpaSrmImageConfig input;
    input.buffer = pixel_map;
    input.buffer_size = static_cast<size_t>(src_stride) * src_height;
    input.pic_width = static_cast<uint32_t>(src_width);
    input.pic_height = static_cast<uint32_t>(src_height);
    input.block_width = static_cast<uint32_t>(src_width);
    input.block_height = static_cast<uint32_t>(src_height);
    input.color_mode = PpaColorMode();

    PpaSrmImageConfig output;
    output.buffer = dest;
    output.buffer_size = rotation_buffer_size_;
    output.pic_width = static_cast<uint32_t>(lv_area_get_width(rotated_area));
    output.pic_height = static_cast<uint32_t>(lv_area_get_height(rotated_area));
    output.block_width = output.pic_width;
    output.block_height = output.pic_height;
    output.color_mode = PpaColorMode();

    PpaSrmTransformConfig transform;
    transform.rotation_angle = ToPpaRotation(effective_rotation);
    ppa_done = ppa_rotation_.Transform(input, output, transform);
  }

  if (!ppa_done) {
    lv_draw_sw_rotate(pixel_map, dest, src_width, src_height, src_stride,
        dest_stride, effective_rotation, ColorFormat());
  }

  *rotated_pixel_map = static_cast<uint8_t*>(dest);
  return true;
}

LvglPort::DirectBlitResult LvglPort::BlitDirectRgb565(const uint8_t* pixels,
    size_t data_size, int pic_width, int pic_height, int width, int height,
    int dst_x, int dst_y) {
  if (screen_ == nullptr || lvgl_display_ == nullptr || pixels == nullptr ||
      !ppa_rotation_available_ || ColorFormat() != LV_COLOR_FORMAT_RGB565) {
    return DirectBlitResult::kUnsupported;
  }
  if (display_flush_pause_count_.load(std::memory_order_seq_cst) > 0 ||
      display_flush_in_progress_.load(std::memory_order_seq_cst)) {
    return DirectBlitResult::kBusy;
  }

  const int32_t disp_w = lv_display_get_horizontal_resolution(lvgl_display_);
  const int32_t disp_h = lv_display_get_vertical_resolution(lvgl_display_);
  const int32_t aligned_x = dst_x & ~1;
  const int32_t aligned_y = dst_y & ~1;
  const int32_t aligned_w = width & ~1;
  const int32_t aligned_h = height & ~1;
  if (aligned_w <= 0 || aligned_h <= 0 || aligned_x < 0 || aligned_y < 0 ||
      aligned_x + aligned_w > disp_w || aligned_y + aligned_h > disp_h ||
      pic_width < aligned_w || pic_height < aligned_h) {
    return DirectBlitResult::kUnsupported;
  }

  const lv_display_rotation_t rotation = lv_display_get_rotation(lvgl_display_);
  const int base_angle =
      ((screen_->ScreenBaseRotationAngle() % 360) + 360) % 360;
  const lv_display_rotation_t effective_rotation =
      CombineDisplayRotation(rotation, base_angle);

  lv_area_t logical_area = {
      .x1 = aligned_x,
      .y1 = aligned_y,
      .x2 = aligned_x + aligned_w - 1,
      .y2 = aligned_y + aligned_h - 1,
  };
  lv_area_t rotated_area = logical_area;
  lv_display_rotate_area(lvgl_display_, &rotated_area);
  if (base_angle == 180) {
    const int32_t phys_w = screen_->ScreenWidth();
    const int32_t phys_h = screen_->ScreenHeight();
    const lv_area_t temp = rotated_area;
    rotated_area.x1 = phys_w - 1 - temp.x2;
    rotated_area.x2 = phys_w - 1 - temp.x1;
    rotated_area.y1 = phys_h - 1 - temp.y2;
    rotated_area.y2 = phys_h - 1 - temp.y1;
  }

  const int32_t out_w = lv_area_get_width(&rotated_area);
  const int32_t out_h = lv_area_get_height(&rotated_area);
  const size_t dest_size = static_cast<size_t>(out_w) * out_h * 2U;
  void* dest = EnsureRotationBuffer(dest_size);
  if (dest == nullptr) {
    return DirectBlitResult::kUnsupported;
  }

  PpaSrmImageConfig input;
  input.buffer = const_cast<uint8_t*>(pixels);
  input.buffer_size = data_size;
  input.pic_width = static_cast<uint32_t>(pic_width);
  input.pic_height = static_cast<uint32_t>(pic_height);
  input.block_width = static_cast<uint32_t>(aligned_w);
  input.block_height = static_cast<uint32_t>(aligned_h);
  input.color_mode = PPA_SRM_COLOR_MODE_RGB565;

  PpaSrmImageConfig output;
  output.buffer = dest;
  output.buffer_size = rotation_buffer_size_;
  output.pic_width = static_cast<uint32_t>(out_w);
  output.pic_height = static_cast<uint32_t>(out_h);
  output.color_mode = PPA_SRM_COLOR_MODE_RGB565;

  PpaSrmTransformConfig transform;
  transform.rotation_angle = ToPpaRotation(effective_rotation);

  display_flush_in_progress_.store(true, std::memory_order_seq_cst);
  if (display_flush_pause_count_.load(std::memory_order_seq_cst) > 0) {
    display_flush_in_progress_.store(false, std::memory_order_seq_cst);
    return DirectBlitResult::kBusy;
  }
  if (!ppa_rotation_.Transform(input, output, transform)) {
    display_flush_in_progress_.store(false, std::memory_order_seq_cst);
    return DirectBlitResult::kUnsupported;
  }
  if (display_flush_pause_count_.load(std::memory_order_seq_cst) > 0) {
    display_flush_in_progress_.store(false, std::memory_order_seq_cst);
    return DirectBlitResult::kBusy;
  }

  direct_blit_in_progress_.store(true, std::memory_order_release);
  if (!screen_->WriteScreenPixels(rotated_area.x1, rotated_area.y1,
          rotated_area.x2 + 1, rotated_area.y2 + 1,
          static_cast<const uint8_t*>(dest))) {
    direct_blit_in_progress_.store(false, std::memory_order_release);
    display_flush_in_progress_.store(false, std::memory_order_seq_cst);
    return DirectBlitResult::kUnsupported;
  }
  return DirectBlitResult::kOk;
}

void LvglPort::TaskLoop() {
  while (true) {
    uint32_t refresh_generation = 0;
    Lock();
    if (display_refresh_requested_.exchange(false, std::memory_order_acq_rel)) {
      refresh_generation =
          display_refresh_request_generation_.load(std::memory_order_acquire);
      display_refresh_rendering_generation_.store(
          refresh_generation, std::memory_order_release);
      lv_obj_t* active_screen = lv_screen_active();
      if (active_screen != nullptr) {
        lv_obj_invalidate(active_screen);
      }
    }
    uint32_t delay_ms = lv_timer_handler();
    Unlock();

    delay_ms = std::max(delay_ms, kMinimumHandlerDelayMs);
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(delay_ms));
  }
}

}  // namespace lilygo_box::hal
