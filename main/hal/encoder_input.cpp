/*
 * @Description: 编码器手势到 LVGL 输入事件的转换实现
 */
#include "hal/encoder_input.h"

#include <utility>

#include "sdkconfig.h"

namespace lilygo_box::hal {

namespace {
lv_obj_t* FocusedKeyboard(lv_group_t* group) {
  for (auto* object = lv_group_get_focused(group); object != nullptr;
       object = lv_obj_get_parent(object)) {
    if (lv_obj_check_type(object, &lv_keyboard_class)) return object;
  }
  return nullptr;
}

#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
bool IsKeyboardMatrix(lv_obj_t* object, lv_obj_t* keyboard) {
  return object == keyboard || lv_obj_check_type(object, &lv_buttonmatrix_class);
}

bool SelectMatrixKey(lv_obj_t* matrix, bool candidates, int direction,
    bool from_edge) {
  const auto selected = lv_buttonmatrix_get_selected_button(matrix);
  const bool has_selection = !from_edge &&
      lv_buttonmatrix_get_button_text(matrix, selected) != nullptr;
  int next = -1;
  for (int id = 0; const char* text = lv_buttonmatrix_get_button_text(matrix, id);
       ++id) {
    if (lv_buttonmatrix_has_button_ctrl(matrix, id, LV_BUTTONMATRIX_CTRL_HIDDEN) ||
        lv_buttonmatrix_has_button_ctrl(matrix, id, LV_BUTTONMATRIX_CTRL_DISABLED) ||
        (candidates && (text[0] == '\0' || text[0] == ' '))) {
      continue;
    }
    if (!has_selection || (direction > 0 ? id > static_cast<int>(selected)
                                         : id < static_cast<int>(selected))) {
      next = id;
      if (direction > 0) break;
    }
  }
  if (next < 0) return false;
  lv_buttonmatrix_set_selected_button(matrix, next);
  return true;
}

void StepKeyboard(lv_group_t* group, lv_obj_t* keyboard, int direction) {
  auto* focused = lv_group_get_focused(group);
  if (IsKeyboardMatrix(focused, keyboard)) {
    lv_group_set_editing(group, true);
    if (SelectMatrixKey(focused, focused != keyboard, direction, false)) return;
  }

  const int count = lv_group_get_obj_count(group);
  int index = 0;
  while (index < count && lv_group_get_obj_by_index(group, index) != focused) {
    ++index;
  }
  if (index == count) return;
  for (int offset = 1; offset < count; ++offset) {
    auto* next = lv_group_get_obj_by_index(group,
        (index + count + direction * offset) % count);
    if ((next != keyboard && lv_obj_get_parent(next) != keyboard) ||
        lv_obj_has_flag(next, LV_OBJ_FLAG_HIDDEN) ||
        lv_obj_has_state(next, LV_STATE_DISABLED)) {
      continue;
    }
    lv_group_focus_obj(next);
    if (IsKeyboardMatrix(next, keyboard)) {
      lv_group_set_editing(group, true);
      SelectMatrixKey(next, next != keyboard, direction, true);
    }
    return;
  }
}
#endif
}  // 匿名命名空间

void EncoderInputBridge::Init(EncoderProvider* provider, lv_indev_t* indev,
    lv_group_t* group, std::function<bool()> is_blocked) {
  provider_ = provider;
  indev_ = indev;
  group_ = group;
  is_blocked_ = std::move(is_blocked);
}

void EncoderInputBridge::SetCallbacks(std::function<bool()> prepare,
    std::function<void()> back, std::function<bool()> editing_back,
    std::function<bool(bool active, int32_t position)> touch_drag) {
  prepare_ = std::move(prepare);
  back_ = std::move(back);
  editing_back_ = std::move(editing_back);
  touch_drag_ = std::move(touch_drag);
}

bool EncoderInputBridge::Prepare() {
  if (!prepare_ || !prepare_()) return false;
  // 弹窗或旋转可能在按下与释放之间替换导航组，丢弃旧释放事件以免触发新控件。
  lv_indev_wait_release(indev_);
  release_pending_ = false;
  finish_edit_pending_ = false;
  return true;
}

void EncoderInputBridge::FinishEditAsync(void* context) {
  auto* self = static_cast<EncoderInputBridge*>(context);
  lv_group_set_editing(self->group_, false);
}

void EncoderInputBridge::BackAsync(void* context) {
  auto* self = static_cast<EncoderInputBridge*>(context);
  self->back_pending_ = false;
  if (self->blocked_ || (self->is_blocked_ && self->is_blocked_()) ||
      self->Prepare())
    return;
  if (auto* keyboard = FocusedKeyboard(self->group_)) {
    lv_obj_send_event(keyboard, LV_EVENT_CANCEL, nullptr);
    return;
  }
  if (lv_group_get_editing(self->group_)) {
    if (self->editing_back_ && self->editing_back_()) {
      return;
    }
    auto* focused = lv_group_get_focused(self->group_);
    // 异步回调没有当前输入设备，下拉框的 FOCUSED 处理无法识别编码器，需显式取消列表。
    if (focused != nullptr && lv_obj_check_type(focused, &lv_dropdown_class)) {
      lv_group_send_data(self->group_, LV_KEY_ESC);
    }
    lv_group_set_editing(self->group_, false);
  } else if (self->back_) {
    self->back_();
  }
}

void EncoderInputBridge::Read(
    lv_indev_data_t* data, bool blocked, bool suspended) {
  data->state = LV_INDEV_STATE_RELEASED;
  data->enc_diff = 0;
  blocked_ = blocked || suspended;
  if (provider_ == nullptr || Prepare()) return;
  if (blocked_) {
    lv_indev_wait_release(indev_);
    release_pending_ = false;
    finish_edit_pending_ = false;
    drain_next_ = true;
    // 电源切换期间，外设访问与显示刷新一同暂停。
    if (suspended) return;
  } else if (release_pending_) {
    release_pending_ = false;
    if (finish_edit_pending_) {
      finish_edit_pending_ = false;
      // 等待原生下拉框和数值框完成确认处理后再退出编辑模式，
      // 使原生 LVGL 中需要长按退出的滑块也能通过单次确认结束编辑。
      lv_async_call(FinishEditAsync, this);
    }
    return;
  }
  EncoderInput input;
  if (!provider_->ReadEncoder(&input)) return;
  if (!blocked_ && drain_next_) {
    drain_next_ = false;
    return;
  }
  if (input.clicked || input.back || input.difference != 0 ||
      input.touch_active)
    activity_.store(true);
  // 输入屏蔽期间消耗已完成的手势，避免唤醒后误激活控件。
  if (blocked_) return;
  if (input.back) {
    if (touch_drag_) touch_drag_(false, 0);
    if (!back_pending_)
      back_pending_ = lv_async_call(BackAsync, this) == LV_RESULT_OK;
  } else if (input.clicked) {
    if (touch_drag_) touch_drag_(false, 0);
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
    if (auto* keyboard = FocusedKeyboard(group_)) {
      auto* focused = lv_group_get_focused(group_);
      if (IsKeyboardMatrix(focused, keyboard)) {
        lv_group_set_editing(group_, true);
        if (lv_buttonmatrix_get_button_text(
                focused, lv_buttonmatrix_get_selected_button(focused)) == nullptr) {
          SelectMatrixKey(focused, focused != keyboard, 1, true);
        }
      }
    }
#endif
    // 键盘确认字符后仍保持选键模式，以便连续输入。
    finish_edit_pending_ = lv_group_get_editing(group_) &&
                           FocusedKeyboard(group_) == nullptr;
    data->state = LV_INDEV_STATE_PRESSED;
    release_pending_ = true;
  } else {
    if (touch_drag_ && touch_drag_(input.touch_active, input.touch_position)) {
      data->enc_diff = 0;
      return;
    }
    data->enc_diff = input.difference > 0 ? 1 : input.difference < 0 ? -1 : 0;
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
    if (data->enc_diff != 0) {
      if (auto* keyboard = FocusedKeyboard(group_)) {
        StepKeyboard(group_, keyboard, data->enc_diff);
        lv_display_trigger_activity(lv_indev_get_display(indev_));
        data->enc_diff = 0;
      }
    }
#endif
  }
}

}  // 命名空间 lilygo_box::hal
