/*
 * @Description: 按界面层级同步编码器导航范围与焦点组
 */
#include "ui/input/encoder_navigation.h"

#include <algorithm>

#include "ui/theme/encoder_focus_style.h"

namespace lilygo_box::ui {
namespace {

lv_obj_t* requested_focus = nullptr;
bool requested_editing = false;

void FocusTargetDeleted(lv_event_t* event) {
  if (requested_focus == lv_event_get_target_obj(event)) requested_focus = nullptr;
}

lv_obj_t* FindScope(lv_obj_t* object) {
  if (lv_obj_has_flag(object, LV_OBJ_FLAG_HIDDEN)) return nullptr;
  // 按前景到背景的顺序递归遍历，优先选择最上层视图中最深的导航范围。
  for (int32_t i = lv_obj_get_child_count(object); i > 0; --i) {
    if (auto* scope = FindScope(lv_obj_get_child(object, i - 1))) return scope;
  }
  return lv_obj_has_flag(object, LV_OBJ_FLAG_USER_1) ? object : nullptr;
}

void FocusEvent(lv_event_t* event) {
  auto* object = lv_event_get_target_obj(event);
  lv_obj_scroll_to_view_recursive(object, LV_ANIM_OFF);
}

bool Collect(
    lv_obj_t* object, lv_obj_t* scope, std::vector<lv_obj_t*>& controls) {
  if (lv_obj_has_flag(object, LV_OBJ_FLAG_HIDDEN) ||
      lv_obj_has_flag(object, LV_OBJ_FLAG_USER_3) ||
      lv_obj_has_state(object, LV_STATE_DISABLED))
    return false;
  const size_t start = controls.size();
  const bool explicit_control = lv_obj_has_flag(object, LV_OBJ_FLAG_USER_4);
  if (object != scope && explicit_control) controls.push_back(object);
  for (uint32_t i = 0; i < lv_obj_get_child_count(object); ++i) {
    Collect(lv_obj_get_child(object, i), scope, controls);
  }
  // 收集末级交互控件和可点击的行、卡片，跳过包含实际控件的布局容器与关闭遮罩。
  const bool widget = lv_obj_check_type(object, &lv_button_class) ||
                      lv_obj_check_type(object, &lv_switch_class) ||
                      lv_obj_check_type(object, &lv_checkbox_class) ||
                      lv_obj_is_editable(object);
  if (object != scope && !explicit_control && controls.size() == start &&
      lv_obj_has_flag(object, LV_OBJ_FLAG_CLICKABLE) &&
      (widget || lv_obj_get_event_count(object) > 0)) {
    controls.push_back(object);
  }
  return controls.size() != start;
}

}  // 匿名命名空间

void RegisterEncoderNavigationScope(lv_obj_t* owner) {
  if (owner != nullptr) lv_obj_add_flag(owner, LV_OBJ_FLAG_USER_1);
}

void RegisterEncoderNavigationControl(lv_obj_t* control) {
  if (control != nullptr) {
    lv_obj_add_flag(control, static_cast<lv_obj_flag_t>(
        LV_OBJ_FLAG_USER_4 | LV_OBJ_FLAG_CLICKABLE));
  }
}

void RequestEncoderNavigationFocus(lv_obj_t* control, bool editing) {
  if (control == nullptr) return;
  if (requested_focus != nullptr) {
    lv_obj_remove_event_cb(requested_focus, FocusTargetDeleted);
  }
  requested_focus = control;
  requested_editing = editing;
  lv_obj_add_event_cb(control, FocusTargetDeleted, LV_EVENT_DELETE, nullptr);
}

lv_obj_t* CreateEncoderNavigationScrollArea(lv_obj_t* parent) {
  auto* object = lv_obj_create(parent);
  if (object != nullptr) {
    RegisterEncoderNavigationControl(object);
    lv_obj_add_flag(object, static_cast<lv_obj_flag_t>(
        LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_WITH_ARROW));
    lv_obj_set_scroll_dir(object, LV_DIR_VER);
  }
  return object;
}

bool EncoderNavigation::Sync(lv_group_t* group, lv_obj_t* root) {
  if (group == nullptr || root == nullptr) return false;
  auto* scope = FindScope(root);
  controls_.clear();
  if (scope != nullptr) Collect(scope, scope, controls_);
  bool changed =
      scope != scope_ || lv_group_get_obj_count(group) != controls_.size();
  for (size_t i = 0; !changed && i < controls_.size(); ++i) {
    changed = lv_group_get_obj_by_index(group, i) != controls_[i];
  }
  const bool focus_requested = requested_focus != nullptr &&
      std::find(controls_.begin(), controls_.end(), requested_focus) != controls_.end();
  if (!changed && !focus_requested) return false;
  auto* focused = lv_group_get_focused(group);
  const bool keep_editing = scope == scope_ && lv_group_get_editing(group);
  lv_group_set_editing(group, false);
  lv_group_remove_all_objs(group);
  scope_ = scope;
  for (auto* object : controls_) {
    if (!lv_obj_has_flag(object, LV_OBJ_FLAG_USER_2)) {
      theme::ApplyEncoderFocusStyle(object);
      lv_obj_add_flag(object, LV_OBJ_FLAG_USER_2);
      const bool keyboard_toolbar = lv_obj_has_flag(object, LV_OBJ_FLAG_FLOATING) &&
          lv_obj_check_type(lv_obj_get_parent(object), &lv_keyboard_class);
      if (!keyboard_toolbar) {
        lv_obj_add_flag(object, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
        lv_obj_add_event_cb(object, FocusEvent, LV_EVENT_FOCUSED, nullptr);
      }
    }
    lv_group_add_obj(group, object);
  }
  if (focus_requested) {
    focused = requested_focus;
    lv_obj_remove_event_cb(requested_focus, FocusTargetDeleted);
    requested_focus = nullptr;
    lv_group_focus_obj(focused);
    lv_group_set_editing(group, requested_editing);
  } else if (std::find(controls_.begin(), controls_.end(), focused) !=
      controls_.end()) {
    lv_group_focus_obj(focused);
    lv_group_set_editing(group, keep_editing);
  }
  // 重建导航组会使文本框失焦；键盘或候选字矩阵接收编码器输入时，
  // 保留文本框的焦点状态以显示输入光标。
  for (auto* object = lv_group_get_focused(group); object != nullptr;
       object = lv_obj_get_parent(object)) {
    if (lv_obj_check_type(object, &lv_keyboard_class)) {
      if (auto* text_area = lv_keyboard_get_textarea(object)) {
        lv_obj_add_state(text_area, LV_STATE_FOCUSED);
      }
      break;
    }
  }
  return true;
}

}  // 命名空间 lilygo_box::ui
