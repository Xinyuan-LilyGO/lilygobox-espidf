/*
 * @Description: 可复用 LVGL 屏幕键盘布局与输入绑定实现
 */
#include "ui/widgets/shared_keyboard.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>

#include "app/storage/input_method_storage.h"
#include "hal/lvgl_port.h"
#include "hal/providers/keyboard_expansion_provider.h"
#include "sdkconfig.h"
#include "src/draw/lv_draw_private.h"
#include "src/widgets/ime/lv_ime_pinyin_private.h"
#include "ui/haptic_feedback.h"
#include "ui/input/encoder_navigation.h"
#include "ui/resources/fonts/font_assets.h"
#include "ui/resources/fonts/icon_assets.h"
#include "ui/theme/theme_provider.h"
#include "ui/widgets/icon_button_style.h"

namespace lilygo_box::ui {
namespace {

#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
constexpr int kKeyboardRadius = 6;
constexpr int kKeyboardPadRow = 4;
constexpr int kKeyboardPadColumn = 3;
constexpr int kDismissBarHeight = 36;
constexpr int kDismissButtonSize = 32;
constexpr int kDismissButtonRightMargin = 14;
constexpr int kKeyboardMinimumHeight =
    kDismissBarHeight + 4 * 30 + 3 * kKeyboardPadRow;
#else
constexpr int kKeyboardRadius = 8;
constexpr int kKeyboardPadRow = 8;
constexpr int kKeyboardPadColumn = 4;
constexpr int kDismissBarHeight = 64;
constexpr int kDismissButtonSize = 56;
constexpr int kDismissButtonRightMargin = 24;
#endif
constexpr int kTextAreaActivationDragThreshold = 12;
constexpr uint32_t kTextAreaScrollAnimationDurationMs = 1;
constexpr size_t kMaximumSharedKeyboardCount = 16;

hal::KeyboardExpansionProvider* g_physical_keyboard_provider = nullptr;
std::array<lv_obj_t*, kMaximumSharedKeyboardCount> g_shared_keyboards = {};

const char* const kKeyboardLowerMap[] = {"q", "w", "e", "r", "t", "y", "u", "i",
    "o", "p", "\n", " ", "a", "s", "d", "f", "g", "h", "j", "k", "l", " ", "\n",
    LV_SYMBOL_EJECT, "z", "x", "c", "v", "b", "n", "m", LV_SYMBOL_BACKSPACE,
    "\n", LV_SYMBOL_KEYBOARD, LV_SYMBOL_LEFT, " ", LV_SYMBOL_RIGHT,
    LV_SYMBOL_NEW_LINE, nullptr};

const char* const kKeyboardUpperMap[] = {"Q", "W", "E", "R", "T", "Y", "U", "I",
    "O", "P", "\n", " ", "A", "S", "D", "F", "G", "H", "J", "K", "L", " ", "\n",
    LV_SYMBOL_EJECT, "Z", "X", "C", "V", "B", "N", "M", LV_SYMBOL_BACKSPACE,
    "\n", LV_SYMBOL_KEYBOARD, LV_SYMBOL_LEFT, " ", LV_SYMBOL_RIGHT,
    LV_SYMBOL_NEW_LINE, nullptr};

const char* const kKeyboardNumberMap[] = {"1", "2", "3", LV_SYMBOL_BACKSPACE,
    "\n", "4", "5", "6", LV_SYMBOL_LEFT, LV_SYMBOL_RIGHT, "\n", "7", "8", "9",
    LV_SYMBOL_NEW_LINE, "\n", "+/-", "0", ".", LV_SYMBOL_KEYBOARD,
    nullptr};

const char* const kKeyboardSymbolMap[] = {"!", "@", "#", "$", "%", "^", "&",
    "*", "(", ")", "\n", "_", "-", "+", "=", "[", "]", "{", "}", "|", ";", "\n",
    ":", "'", "\"", ",", "<", ">", ".", "?", "/", "\\", "`", "~", "\n",
    LV_SYMBOL_KEYBOARD, LV_SYMBOL_LEFT, LV_SYMBOL_RIGHT, LV_SYMBOL_BACKSPACE,
    nullptr};

const lv_buttonmatrix_ctrl_t kKeyboardLetterCtrl[] = {
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    static_cast<lv_buttonmatrix_ctrl_t>(
        LV_BUTTONMATRIX_CTRL_HIDDEN | LV_BUTTONMATRIX_CTRL_WIDTH_1),
    LV_BUTTONMATRIX_CTRL_WIDTH_2,
    LV_BUTTONMATRIX_CTRL_WIDTH_2,
    LV_BUTTONMATRIX_CTRL_WIDTH_2,
    LV_BUTTONMATRIX_CTRL_WIDTH_2,
    LV_BUTTONMATRIX_CTRL_WIDTH_2,
    LV_BUTTONMATRIX_CTRL_WIDTH_2,
    LV_BUTTONMATRIX_CTRL_WIDTH_2,
    LV_BUTTONMATRIX_CTRL_WIDTH_2,
    LV_BUTTONMATRIX_CTRL_WIDTH_2,
    static_cast<lv_buttonmatrix_ctrl_t>(
        LV_BUTTONMATRIX_CTRL_HIDDEN | LV_BUTTONMATRIX_CTRL_WIDTH_1),
    static_cast<lv_buttonmatrix_ctrl_t>(
        LV_BUTTONMATRIX_CTRL_CHECKED | LV_BUTTONMATRIX_CTRL_WIDTH_2),
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    static_cast<lv_buttonmatrix_ctrl_t>(
        LV_BUTTONMATRIX_CTRL_CHECKED | LV_BUTTONMATRIX_CTRL_WIDTH_2),
    static_cast<lv_buttonmatrix_ctrl_t>(
        LV_BUTTONMATRIX_CTRL_CHECKED | LV_BUTTONMATRIX_CTRL_WIDTH_2),
    static_cast<lv_buttonmatrix_ctrl_t>(
        LV_BUTTONMATRIX_CTRL_CHECKED | LV_BUTTONMATRIX_CTRL_WIDTH_1),
    LV_BUTTONMATRIX_CTRL_WIDTH_3,
    static_cast<lv_buttonmatrix_ctrl_t>(
        LV_BUTTONMATRIX_CTRL_CHECKED | LV_BUTTONMATRIX_CTRL_WIDTH_1),
    static_cast<lv_buttonmatrix_ctrl_t>(
        LV_BUTTONMATRIX_CTRL_CHECKED | LV_BUTTONMATRIX_CTRL_WIDTH_2),
};

const lv_buttonmatrix_ctrl_t kKeyboardNumberCtrl[] = {
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    static_cast<lv_buttonmatrix_ctrl_t>(
        LV_BUTTONMATRIX_CTRL_CHECKED | LV_BUTTONMATRIX_CTRL_WIDTH_2),
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    static_cast<lv_buttonmatrix_ctrl_t>(
        LV_BUTTONMATRIX_CTRL_CHECKED | LV_BUTTONMATRIX_CTRL_WIDTH_1),
    static_cast<lv_buttonmatrix_ctrl_t>(
        LV_BUTTONMATRIX_CTRL_CHECKED | LV_BUTTONMATRIX_CTRL_WIDTH_1),
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    static_cast<lv_buttonmatrix_ctrl_t>(
        LV_BUTTONMATRIX_CTRL_CHECKED | LV_BUTTONMATRIX_CTRL_WIDTH_2),
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    static_cast<lv_buttonmatrix_ctrl_t>(
        LV_BUTTONMATRIX_CTRL_CHECKED | LV_BUTTONMATRIX_CTRL_WIDTH_2),
};

const lv_buttonmatrix_ctrl_t kKeyboardSymbolCtrl[] = {
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    LV_BUTTONMATRIX_CTRL_WIDTH_1,
    static_cast<lv_buttonmatrix_ctrl_t>(
        LV_BUTTONMATRIX_CTRL_CHECKED | LV_BUTTONMATRIX_CTRL_WIDTH_2),
    static_cast<lv_buttonmatrix_ctrl_t>(
        LV_BUTTONMATRIX_CTRL_CHECKED | LV_BUTTONMATRIX_CTRL_WIDTH_1),
    static_cast<lv_buttonmatrix_ctrl_t>(
        LV_BUTTONMATRIX_CTRL_CHECKED | LV_BUTTONMATRIX_CTRL_WIDTH_1),
    static_cast<lv_buttonmatrix_ctrl_t>(
        LV_BUTTONMATRIX_CTRL_CHECKED | LV_BUTTONMATRIX_CTRL_WIDTH_2),
};

struct TextAreaKeyboardBinding {
  lv_obj_t* keyboard = nullptr;
  const char* accepted_chars = nullptr;
  lv_keyboard_mode_t initial_mode = LV_KEYBOARD_MODE_USER_1;
  lv_point_t start_point = {};
  uint32_t cursor_on_press = 0;
  bool has_start_point = false;
  bool cancelled = false;
  bool was_focused_on_press = false;
  bool allow_focus_event = false;
};

struct SharedKeyboardImeState {
  bool chinese_mode = false;
  lv_obj_t* keyboard = nullptr;
  lv_obj_t* ime = nullptr;
  lv_obj_t* language_button = nullptr;
};

bool CreateSharedKeyboardIme(SharedKeyboardImeState* state);
void EnableSharedKeyboardReleaseActivation(lv_obj_t* keyboard);

void FocusEncoderKeyboard(lv_obj_t* keyboard) {
  auto* input = lv_indev_active();
  if (input != nullptr && lv_indev_get_type(input) == LV_INDEV_TYPE_ENCODER &&
      !lv_obj_has_flag(keyboard, LV_OBJ_FLAG_HIDDEN)) {
    RegisterEncoderNavigationControl(keyboard);
    RequestEncoderNavigationFocus(keyboard);
  }
}

void SharedKeyboardImeDeleteEventCallback(lv_event_t* event) {
  auto* state =
      static_cast<SharedKeyboardImeState*>(lv_event_get_user_data(event));
  lv_obj_t* ime = lv_event_get_target_obj(event);
  // 当前版本没有公开的键盘解绑接口，须在析构前解绑并移除引用输入法的回调。
  for (uint32_t i = lv_obj_get_event_count(state->keyboard); i > 0; --i) {
    lv_event_dsc_t* descriptor = lv_obj_get_event_dsc(state->keyboard, i - 1);
    if (lv_event_dsc_get_user_data(descriptor) == ime) {
      lv_obj_remove_event(state->keyboard, i - 1);
    }
  }
  reinterpret_cast<lv_ime_pinyin_t*>(ime)->kb = nullptr;
  state->ime = nullptr;
}

void DeleteSharedKeyboardIme(SharedKeyboardImeState* state) {
  if (state != nullptr && state->ime != nullptr) {
    lv_obj_delete(state->ime);
  }
}

void SharedKeyboardImeStateDeleteEventCallback(lv_event_t* event) {
  auto* state =
      static_cast<SharedKeyboardImeState*>(lv_event_get_user_data(event));
  DeleteSharedKeyboardIme(state);
  delete state;
}

SharedKeyboardImeState* GetSharedKeyboardImeState(lv_obj_t* keyboard) {
  for (uint32_t i = 0; i < lv_obj_get_event_count(keyboard); ++i) {
    lv_event_dsc_t* descriptor = lv_obj_get_event_dsc(keyboard, i);
    if (lv_event_dsc_get_cb(descriptor) ==
        SharedKeyboardImeStateDeleteEventCallback) {
      return static_cast<SharedKeyboardImeState*>(
          lv_event_dsc_get_user_data(descriptor));
    }
  }
  return nullptr;
}

/**
 * @brief 判断文本是否为有效十进制数
 * @param text 待检查文本
 * @return 文本由可选符号、数字和至多一个小数点组成时返回 true
 */
bool IsDecimalNumberText(const char* text) {
  if (text == nullptr || text[0] == '\0') {
    return false;
  }

  const char* cursor = text;
  if (*cursor == '+' || *cursor == '-') {
    ++cursor;
  }
  bool has_digit = false;
  bool has_decimal_point = false;
  for (; *cursor != '\0'; ++cursor) {
    if (*cursor >= '0' && *cursor <= '9') {
      has_digit = true;
      continue;
    }
    if (*cursor == '.' && !has_decimal_point) {
      has_decimal_point = true;
      continue;
    }
    return false;
  }
  return has_digit;
}

/**
 * @brief 判断允许字符集合是否只描述十进制数输入
 * @param accepted_chars 输入框允许的字符集合
 * @return 字符集合包含数字且其余字符仅为正负号或小数点时返回 true
 */
bool IsDecimalAcceptedChars(const char* accepted_chars) {
  if (accepted_chars == nullptr || accepted_chars[0] == '\0') {
    return false;
  }

  bool has_digit = false;
  for (const char* cursor = accepted_chars; *cursor != '\0'; ++cursor) {
    if (*cursor >= '0' && *cursor <= '9') {
      has_digit = true;
      continue;
    }
    if (*cursor != '+' && *cursor != '-' && *cursor != '.') {
      return false;
    }
  }
  return has_digit;
}

/**
 * @brief 根据输入框当前内容选择获得焦点时使用的键盘布局
 * @param text_area 文本输入框
 * @param accepted_chars 输入框允许的字符集合
 * @param requested_mode 调用方请求的默认布局
 * @return 数值型输入返回数字布局，否则返回请求布局
 */
lv_keyboard_mode_t ResolveTextAreaKeyboardMode(lv_obj_t* text_area,
    const char* accepted_chars, lv_keyboard_mode_t requested_mode) {
  if (IsDecimalAcceptedChars(accepted_chars) ||
      (text_area != nullptr &&
          IsDecimalNumberText(lv_textarea_get_text(text_area)))) {
    return LV_KEYBOARD_MODE_USER_3;
  }
  return requested_mode;
}

bool IsPhysicalKeyboardConnected() {
  if (g_physical_keyboard_provider == nullptr) {
    return false;
  }
  hal::KeyboardExpansionStatus status;
  return g_physical_keyboard_provider->ReadKeyboardExpansionStatus(&status) &&
         status.state == hal::KeyboardExpansionState::kReady &&
         status.tca8418 == hal::KeyboardExpansionComponentState::kReady;
}

bool ShouldShowSharedKeyboardInternal() {
  return !IsPhysicalKeyboardConnected() ||
         app::GetInputMethodPreferences().use_on_screen_keyboard;
}

void SharedKeyboardDeleteEventCallback(lv_event_t* event) {
  if (lv_event_get_code(event) != LV_EVENT_DELETE) {
    return;
  }
  lv_obj_t* keyboard = lv_event_get_target_obj(event);
  for (lv_obj_t*& registered_keyboard : g_shared_keyboards) {
    if (registered_keyboard == keyboard) {
      registered_keyboard = nullptr;
      return;
    }
  }
}

void RegisterSharedKeyboard(lv_obj_t* keyboard) {
  if (keyboard == nullptr) {
    return;
  }
  for (lv_obj_t*& registered_keyboard : g_shared_keyboards) {
    if (registered_keyboard == nullptr) {
      registered_keyboard = keyboard;
      lv_obj_add_event_cb(keyboard, SharedKeyboardDeleteEventCallback,
          LV_EVENT_DELETE, nullptr);
      return;
    }
  }
}

/**
 * @brief 计算整数绝对值
 * @param value 原始值
 * @return 绝对值
 */
int AbsInt(int value) { return value < 0 ? -value : value; }

/**
 * @brief 判断当前指针是否仍位于文本输入框内
 * @param text_area 文本输入框
 * @return 指针位于输入框内返回 true
 */
bool IsPointerInsideTextArea(lv_obj_t* text_area) {
  lv_indev_t* indev = lv_indev_active();
  if (text_area == nullptr || indev == nullptr) {
    return false;
  }

  lv_point_t point = {};
  lv_area_t area = {};
  lv_indev_get_point(indev, &point);
  lv_obj_get_coords(text_area, &area);
  return point.x >= area.x1 && point.x <= area.x2 && point.y >= area.y1 &&
         point.y <= area.y2;
}

/**
 * @brief 判断当前指针是否已超过输入激活允许的移动距离
 * @param binding 文本框键盘绑定状态
 * @return 已超过阈值返回 true
 */
bool HasTextAreaPointerMoved(const TextAreaKeyboardBinding& binding) {
  if (!binding.has_start_point) {
    return false;
  }

  lv_indev_t* indev = lv_indev_active();
  if (indev == nullptr) {
    return false;
  }

  lv_point_t point = {};
  lv_indev_get_point(indev, &point);
  return AbsInt(point.x - binding.start_point.x) >=
             kTextAreaActivationDragThreshold ||
         AbsInt(point.y - binding.start_point.y) >=
             kTextAreaActivationDragThreshold;
}

/**
 * @brief 恢复被取消触摸开始前的文本光标位置
 * @param text_area 文本输入框
 * @param binding 文本框键盘绑定状态
 */
void RestoreTextAreaCursor(
    lv_obj_t* text_area, const TextAreaKeyboardBinding& binding) {
  if (text_area == nullptr || !binding.cancelled) {
    return;
  }
  lv_textarea_set_cursor_pos(
      text_area, static_cast<int32_t>(binding.cursor_on_press));
}

/**
 * @brief 在确认释放后聚焦文本框并显示共享键盘
 * @param text_area 文本输入框
 * @param binding 文本框键盘绑定状态
 */
void ActivateTextAreaAfterRelease(
    lv_obj_t* text_area, TextAreaKeyboardBinding* binding) {
  if (text_area == nullptr || binding == nullptr ||
      binding->keyboard == nullptr) {
    return;
  }

  lv_obj_t* previous = lv_keyboard_get_textarea(binding->keyboard);
  auto* ime_state = GetSharedKeyboardImeState(binding->keyboard);
  if (previous != text_area) {
    DeleteSharedKeyboardIme(ime_state);
  }
  lv_indev_t* indev = lv_indev_active();
  if (previous != nullptr && previous != text_area) {
    lv_obj_send_event(previous, LV_EVENT_DEFOCUSED, indev);
  }
  lv_keyboard_set_textarea(binding->keyboard, text_area);
  if (binding->accepted_chars != nullptr) {
    lv_textarea_set_accepted_chars(text_area, binding->accepted_chars);
  }
  lv_keyboard_set_mode(
      binding->keyboard, ResolveTextAreaKeyboardMode(text_area,
                             binding->accepted_chars, binding->initial_mode));
  EnableSharedKeyboardReleaseActivation(binding->keyboard);
  if (ShouldShowSharedKeyboardInternal()) {
    lv_obj_remove_flag(binding->keyboard, LV_OBJ_FLAG_HIDDEN);
    if (ime_state != nullptr && ime_state->chinese_mode) {
      CreateSharedKeyboardIme(ime_state);
    }
  } else {
    DeleteSharedKeyboardIme(ime_state);
    lv_obj_add_flag(binding->keyboard, LV_OBJ_FLAG_HIDDEN);
  }
  lv_obj_move_to_index(binding->keyboard, -1);
#if !defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
  if (ime_state != nullptr && ime_state->ime != nullptr) {
    lv_obj_move_foreground(lv_ime_pinyin_get_cand_panel(ime_state->ime));
  }
#endif
  binding->allow_focus_event = true;
  lv_obj_send_event(text_area, LV_EVENT_FOCUSED, indev);
  binding->allow_focus_event = false;
  FocusEncoderKeyboard(binding->keyboard);
}

const lv_font_t* KeyboardFont() {
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
  static const lv_font_t font = [] {
    lv_font_t f = lvgl_font_google_sans_flex_22;
    f.fallback = &lv_font_montserrat_14;
    return f;
  }();
  return &font;
#else
  return &lv_font_montserrat_26;
#endif
}

static const lv_font_t* KeyboardChineseFont() {
  static const lv_font_t font = [] {
    lv_font_t font = lvgl_font_google_sans_flex_24;
    font.fallback = &lvgl_font_noto_sans_sc_24;
    return font;
  }();
  return &font;
}

/**
 * @brief 合并 LVGL 样式部件和状态选择器
 * @param part 样式部件
 * @param state 样式状态
 * @return LVGL 样式选择器
 */
lv_style_selector_t StyleSelector(lv_part_t part, lv_state_t state) {
  return static_cast<lv_style_selector_t>(
      static_cast<lv_style_selector_t>(part) |
      static_cast<lv_style_selector_t>(state));
}

void CandidatePanelDrawTaskCallback(lv_event_t* event) {
  if (lv_event_get_code(event) != LV_EVENT_DRAW_TASK_ADDED) {
    return;
  }
  lv_obj_t* panel = static_cast<lv_obj_t*>(lv_event_get_current_target(event));
  lv_draw_task_t* draw_task = lv_event_get_draw_task(event);
  if (panel == nullptr || draw_task == nullptr ||
      lv_draw_task_get_type(draw_task) != LV_DRAW_TASK_TYPE_FILL) {
    return;
  }
  const auto* base_dsc = static_cast<const lv_draw_dsc_base_t*>(
      lv_draw_task_get_draw_dsc(draw_task));
  if (base_dsc == nullptr || base_dsc->part != LV_PART_ITEMS) {
    return;
  }
  const char* txt = lv_buttonmatrix_get_button_text(panel, base_dsc->id1);
  if (txt == nullptr ||
      (std::strcmp(txt, LV_SYMBOL_LEFT) != 0 &&
          std::strcmp(txt, LV_SYMBOL_RIGHT) != 0)) {
    return;
  }
  lv_area_t* area = &draw_task->area;
  const int32_t width = lv_area_get_width(area);
  const int32_t height = lv_area_get_height(area);
  const int32_t side = std::min(width, height);
  if (side <= 0) {
    return;
  }
  const int32_t center_x = (area->x1 + area->x2) / 2;
  const int32_t center_y = (area->y1 + area->y2) / 2;
  area->x1 = center_x - side / 2;
  area->x2 = area->x1 + side - 1;
  area->y1 = center_y - side / 2;
  area->y2 = area->y1 + side - 1;
}

bool CreateSharedKeyboardIme(SharedKeyboardImeState* state) {
  if (state->ime != nullptr) {
    return true;
  }
  state->ime = lv_ime_pinyin_create(lv_obj_get_parent(state->keyboard));
  if (state->ime == nullptr) {
    return false;
  }
  lv_obj_add_event_cb(state->ime, SharedKeyboardImeDeleteEventCallback,
      LV_EVENT_DELETE, state);
  lv_ime_pinyin_set_keyboard(state->ime, state->keyboard);
  lv_obj_set_style_text_font(state->ime, KeyboardChineseFont(), LV_PART_MAIN);

  lv_obj_t* panel = lv_ime_pinyin_get_cand_panel(state->ime);
  RegisterEncoderNavigationControl(panel);
  lv_obj_add_event_cb(panel, [](lv_event_t* event) {
    auto* panel = lv_event_get_target_obj(event);
    if (lv_obj_has_flag(panel, LV_OBJ_FLAG_HIDDEN)) {
      FocusEncoderKeyboard(lv_obj_get_parent(panel));
    }
  }, LV_EVENT_VALUE_CHANGED, nullptr);
  lv_obj_set_parent(panel, state->keyboard);
  lv_obj_add_flag(panel,
      static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_IGNORE_LAYOUT |
          LV_OBJ_FLAG_FLOATING | LV_OBJ_FLAG_HIDDEN));
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
  constexpr int candidate_height = 32;
  constexpr int candidate_left = 64;
  constexpr int candidate_right = 48;
  lv_obj_update_layout(state->keyboard);
#else
  constexpr int candidate_height = 52;
  constexpr int candidate_left = 96;
  constexpr int candidate_right = 88;
#endif
  lv_obj_set_size(panel, lv_obj_get_width(state->keyboard) - candidate_left -
      candidate_right, candidate_height);
  lv_obj_align(panel, LV_ALIGN_TOP_LEFT, candidate_left,
      -(lv_obj_get_style_pad_top(state->keyboard, LV_PART_MAIN) + candidate_height) / 2);
  const auto& colors = theme::ActiveThemeColors();
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
  lv_obj_set_style_pad_all(panel, 0, LV_PART_MAIN);
  lv_buttonmatrix_set_button_ctrl_all(panel, LV_BUTTONMATRIX_CTRL_CLICK_TRIG);
  lv_obj_set_style_bg_opa(panel, LV_OPA_COVER,
      StyleSelector(LV_PART_ITEMS, LV_STATE_EDITED));
  lv_obj_set_style_bg_color(panel, lv_color_hex(colors.keyboard_key_pressed),
      StyleSelector(LV_PART_ITEMS, LV_STATE_EDITED));
#endif
  lv_obj_set_style_border_width(panel, 0, LV_PART_MAIN);
  lv_obj_set_style_bg_color(
      panel, lv_color_hex(colors.keyboard_background), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_text_color(
      panel, lv_color_hex(colors.on_keyboard_key), LV_PART_MAIN);
  lv_obj_set_style_text_font(panel, KeyboardChineseFont(), LV_PART_MAIN);
  lv_obj_set_style_text_font(panel, KeyboardChineseFont(), LV_PART_ITEMS);
  lv_obj_set_style_radius(panel, kKeyboardRadius, LV_PART_ITEMS);
  lv_obj_set_style_bg_opa(panel, LV_OPA_TRANSP, LV_PART_ITEMS);
  lv_obj_set_style_text_color(
      panel, lv_color_hex(colors.on_keyboard_key), LV_PART_ITEMS);
  lv_obj_set_style_bg_color(panel, lv_color_hex(colors.keyboard_key_pressed),
      StyleSelector(LV_PART_ITEMS, LV_STATE_PRESSED));
  lv_obj_set_style_bg_opa(panel, LV_OPA_COVER,
      StyleSelector(LV_PART_ITEMS, LV_STATE_PRESSED));
  lv_obj_set_style_text_color(panel, lv_color_hex(colors.on_keyboard_key),
      StyleSelector(LV_PART_ITEMS, LV_STATE_PRESSED));
  lv_obj_add_flag(panel, LV_OBJ_FLAG_SEND_DRAW_TASK_EVENTS);
  lv_obj_add_event_cb(
      panel, CandidatePanelDrawTaskCallback, LV_EVENT_DRAW_TASK_ADDED, nullptr);
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
  lv_obj_move_to_index(panel, 1);
#else
  lv_obj_move_foreground(panel);
#endif
  return true;
}

/**
 * @brief 设置共享键盘的按键布局
 * @param keyboard 键盘对象
 */
void ConfigureSharedKeyboardMap(lv_obj_t* keyboard) {
  lv_keyboard_set_map(keyboard, LV_KEYBOARD_MODE_USER_1, kKeyboardLowerMap,
      kKeyboardLetterCtrl);
  lv_keyboard_set_map(keyboard, LV_KEYBOARD_MODE_USER_2, kKeyboardUpperMap,
      kKeyboardLetterCtrl);
  lv_keyboard_set_map(keyboard, LV_KEYBOARD_MODE_USER_3, kKeyboardNumberMap,
      kKeyboardNumberCtrl);
  lv_keyboard_set_map(keyboard, LV_KEYBOARD_MODE_USER_4, kKeyboardSymbolMap,
      kKeyboardSymbolCtrl);
}

/**
 * @brief 将屏幕键盘按键统一改为松手时确认输入
 * @param keyboard 键盘对象
 */
void EnableSharedKeyboardReleaseActivation(lv_obj_t* keyboard) {
  if (keyboard != nullptr) {
    lv_buttonmatrix_set_button_ctrl_all(
        keyboard, LV_BUTTONMATRIX_CTRL_CLICK_TRIG);
  }
}

/**
 * @brief 设置共享键盘的视觉样式
 * @param keyboard 键盘对象
 */
void ConfigureSharedKeyboardStyle(lv_obj_t* keyboard) {
  const lv_color_t content_color =
      lv_color_hex(theme::ActiveThemeColors().on_keyboard_key);
  lv_obj_set_style_bg_color(keyboard,
      lv_color_hex(theme::ActiveThemeColors().keyboard_background),
      LV_PART_MAIN);
  lv_obj_set_style_bg_opa(keyboard, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_border_width(keyboard, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_left(keyboard, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_right(keyboard, 0, LV_PART_MAIN);
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
  lv_obj_set_style_pad_top(keyboard, kDismissBarHeight, LV_PART_MAIN);
  lv_obj_set_style_pad_bottom(keyboard, 0, LV_PART_MAIN);
  lv_obj_set_style_bg_color(keyboard,
      lv_color_hex(theme::ActiveThemeColors().keyboard_key_pressed),
      StyleSelector(LV_PART_ITEMS, LV_STATE_EDITED));
#else
  lv_obj_set_style_pad_top(keyboard,
      lv_obj_get_style_pad_top(keyboard, LV_PART_MAIN) + kDismissBarHeight,
      LV_PART_MAIN);
#endif
  lv_obj_set_style_pad_row(keyboard, kKeyboardPadRow, LV_PART_MAIN);
  lv_obj_set_style_pad_column(keyboard, kKeyboardPadColumn, LV_PART_MAIN);
  lv_obj_set_style_text_font(keyboard, KeyboardFont(), LV_PART_MAIN);
  lv_obj_set_style_text_color(keyboard, content_color, LV_PART_MAIN);

  lv_obj_set_style_radius(keyboard, kKeyboardRadius, LV_PART_ITEMS);
  lv_obj_set_style_bg_color(keyboard,
      lv_color_hex(theme::ActiveThemeColors().keyboard_key), LV_PART_ITEMS);
  lv_obj_set_style_bg_opa(keyboard, LV_OPA_COVER, LV_PART_ITEMS);
  lv_obj_set_style_border_width(keyboard, 0, LV_PART_ITEMS);
  lv_obj_set_style_text_font(keyboard, KeyboardFont(), LV_PART_ITEMS);
  lv_obj_set_style_text_color(keyboard, content_color, LV_PART_ITEMS);

  lv_obj_set_style_bg_color(keyboard,
      lv_color_hex(theme::ActiveThemeColors().keyboard_key_pressed),
      StyleSelector(LV_PART_ITEMS, LV_STATE_PRESSED));
  lv_obj_set_style_text_color(
      keyboard, content_color, StyleSelector(LV_PART_ITEMS, LV_STATE_PRESSED));
  lv_obj_set_style_bg_color(keyboard,
      lv_color_hex(theme::ActiveThemeColors().keyboard_special_key),
      StyleSelector(LV_PART_ITEMS, LV_STATE_CHECKED));
  lv_obj_set_style_text_color(
      keyboard, content_color, StyleSelector(LV_PART_ITEMS, LV_STATE_CHECKED));
}

void ToggleSharedKeyboardLanguage(SharedKeyboardImeState* state) {
  if (state->chinese_mode) {
    DeleteSharedKeyboardIme(state);
    state->chinese_mode = false;
  } else {
    state->chinese_mode = CreateSharedKeyboardIme(state);
  }
  lv_label_set_text(
      lv_obj_get_child(state->language_button, 0), state->chinese_mode ? "中" : "EN");
  EnableSharedKeyboardReleaseActivation(state->keyboard);
}

void SharedKeyboardLanguageEventCallback(lv_event_t* event) {
  auto* state =
      static_cast<SharedKeyboardImeState*>(lv_event_get_user_data(event));
  PlayUiHapticFeedback();
  ToggleSharedKeyboardLanguage(state);
}

bool CreateSharedKeyboardLanguageButton(SharedKeyboardImeState* state) {
  lv_obj_t* button = lv_button_create(state->keyboard);
  if (button == nullptr) {
    return false;
  }
  state->language_button = button;

  lv_obj_remove_style_all(button);
  lv_obj_remove_flag(button,
      static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE |
          LV_OBJ_FLAG_SCROLL_ON_FOCUS | LV_OBJ_FLAG_CLICK_FOCUSABLE));
  lv_obj_add_flag(button, static_cast<lv_obj_flag_t>(
      LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_FLOATING));
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
  lv_obj_set_size(button, 48, 30);
  RegisterEncoderNavigationControl(button);
#else
  lv_obj_set_size(button, 64, 44);
#endif
  lv_obj_set_style_radius(button, LV_RADIUS_CIRCLE, LV_PART_MAIN);
  lv_obj_set_style_bg_opa(button, LV_OPA_TRANSP, LV_PART_MAIN);
  lv_obj_set_style_bg_color(button,
      lv_color_hex(theme::ActiveThemeColors().keyboard_key_pressed),
      LV_STATE_PRESSED);
  lv_obj_set_style_bg_opa(button, LV_OPA_COVER, LV_STATE_PRESSED);
  const int32_t top_strip_height =
      lv_obj_get_style_pad_top(state->keyboard, LV_PART_MAIN);
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
  lv_obj_align(button, LV_ALIGN_TOP_LEFT, 14, -(top_strip_height + 30) / 2);
#else
  lv_obj_align(button, LV_ALIGN_TOP_LEFT, 24, -(top_strip_height + 44) / 2);
#endif
  lv_obj_add_event_cb(button, SharedKeyboardLanguageEventCallback,
      LV_EVENT_CLICKED, state);

  lv_obj_t* label = lv_label_create(button);
  if (label == nullptr) {
    return false;
  }
  lv_obj_set_style_text_font(label, KeyboardChineseFont(), LV_PART_MAIN);
  lv_obj_set_style_text_color(label,
      lv_color_hex(theme::ActiveThemeColors().on_keyboard_key), LV_PART_MAIN);
  lv_label_set_text(label, state->chinese_mode ? "中" : "EN");
  lv_obj_center(label);
  return true;
}

void SharedKeyboardDismissEventCallback(lv_event_t* event) {
  auto* keyboard = static_cast<lv_obj_t*>(lv_event_get_user_data(event));
  PlayUiHapticFeedback();
  lv_obj_t* ta = lv_keyboard_get_textarea(keyboard);
  HideSharedKeyboard(keyboard);
  if (ta != nullptr) {
    lv_obj_send_event(ta, LV_EVENT_CANCEL, nullptr);
    if (lv_obj_is_valid(ta) &&
        lv_group_get_focused(lv_obj_get_group(ta)) != ta) {
      lv_obj_remove_state(ta, LV_STATE_FOCUSED);
      lv_obj_send_event(ta, LV_EVENT_DEFOCUSED, nullptr);
    }
  }
}

bool CreateSharedKeyboardDismissButton(lv_obj_t* keyboard) {
  lv_obj_t* button = lv_button_create(keyboard);
  if (button == nullptr) {
    return false;
  }

  lv_obj_remove_style_all(button);
  lv_obj_remove_flag(button,
      static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE |
          LV_OBJ_FLAG_SCROLL_ON_FOCUS | LV_OBJ_FLAG_CLICK_FOCUSABLE));
  lv_obj_add_flag(button, static_cast<lv_obj_flag_t>(
      LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_FLOATING));
  lv_obj_set_size(button, kDismissButtonSize, kDismissButtonSize);
  ApplyCircularIconButtonFeedback(button);
  lv_obj_set_style_bg_color(button,
      lv_color_hex(theme::ActiveThemeColors().keyboard_key_pressed),
      LV_STATE_PRESSED);
  lv_obj_set_style_bg_opa(button, LV_OPA_COVER, LV_STATE_PRESSED);
  // 子控件以内容区为对齐基准，向上偏移至顶部留白区的中央。
  const int32_t top_strip_height =
      lv_obj_get_style_pad_top(keyboard, LV_PART_MAIN);
  lv_obj_align(button, LV_ALIGN_TOP_RIGHT, -kDismissButtonRightMargin,
      -(top_strip_height + kDismissButtonSize) / 2);
  lv_obj_add_event_cb(button, SharedKeyboardDismissEventCallback,
      LV_EVENT_CLICKED, keyboard);

  lv_obj_t* label = lv_label_create(button);
  if (label == nullptr) {
    return false;
  }
  lv_obj_set_style_text_font(label,
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
      &lvgl_font_material_symbols_32,
#else
      &lvgl_font_material_symbols_56,
#endif
      LV_PART_MAIN);
  lv_obj_set_style_text_color(label,
      lv_color_hex(theme::ActiveThemeColors().on_keyboard_key), LV_PART_MAIN);
  lv_label_set_text(label, icon::kKeyboardArrowDown);
  lv_obj_center(label);
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
  RegisterEncoderNavigationControl(button);
#endif
  return true;
}

/**
 * @brief 处理共享键盘模式切换事件
 * @param event LVGL 事件
 */
void SharedKeyboardModeEventCallback(lv_event_t* event) {
  if (lv_event_get_code(event) != LV_EVENT_VALUE_CHANGED) {
    return;
  }

  lv_obj_t* keyboard = static_cast<lv_obj_t*>(lv_event_get_target_obj(event));
  if (keyboard == nullptr) {
    return;
  }

  const uint32_t button_id = lv_keyboard_get_selected_button(keyboard);
  if (button_id != std::numeric_limits<uint32_t>::max()) {
    PlayUiHapticFeedback();
  }
  const char* text = lv_keyboard_get_button_text(keyboard, button_id);
  if (text == nullptr) {
    return;
  }

  auto* ime_state = GetSharedKeyboardImeState(keyboard);
  if (std::strcmp(text, ",") == 0 || std::strcmp(text, ".") == 0) {
    // 输入标点前结束拼音组合，避免标点被后续候选词替换。
    lv_event_stop_bubbling(event);
    lv_event_stop_processing(event);
    DeleteSharedKeyboardIme(ime_state);
    lv_obj_t* text_area = lv_keyboard_get_textarea(keyboard);
    if (text_area != nullptr) {
      lv_textarea_add_text(text_area, text);
    }
    if (ime_state != nullptr && ime_state->chinese_mode) {
      CreateSharedKeyboardIme(ime_state);
    }
    return;
  }

  const lv_keyboard_mode_t mode = lv_keyboard_get_mode(keyboard);
  lv_keyboard_mode_t next_mode;
  if (std::strcmp(text, LV_SYMBOL_KEYBOARD) == 0) {
    next_mode = LV_KEYBOARD_MODE_USER_1;
    if (mode == LV_KEYBOARD_MODE_USER_1 || mode == LV_KEYBOARD_MODE_USER_2) {
      next_mode = LV_KEYBOARD_MODE_USER_3;
    } else if (mode == LV_KEYBOARD_MODE_USER_3) {
      next_mode = LV_KEYBOARD_MODE_USER_4;
    }
  } else if (std::strcmp(text, LV_SYMBOL_EJECT) == 0) {
    if (mode == LV_KEYBOARD_MODE_USER_1) {
      next_mode = LV_KEYBOARD_MODE_USER_2;
    } else if (mode == LV_KEYBOARD_MODE_USER_2) {
      next_mode = LV_KEYBOARD_MODE_USER_1;
    } else {
      return;
    }
  } else {
    return;
  }

  lv_keyboard_set_mode(keyboard, next_mode);
  EnableSharedKeyboardReleaseActivation(keyboard);
  // 切换布局时重置拼音组合，避免候选词替换之后输入的大写字母、数字或符号。
  if (ime_state != nullptr && ime_state->ime != nullptr) {
    DeleteSharedKeyboardIme(ime_state);
    if (ime_state->chinese_mode) {
      CreateSharedKeyboardIme(ime_state);
    }
  }
  // 避免输入法将布局键误识别为自身的九键或全键切换。
  lv_event_stop_bubbling(event);
  lv_event_stop_processing(event);
}

/**
 * @brief 在控件默认处理前仲裁文本框的释放激活事件
 * @param event LVGL 事件
 */
void TextAreaKeyboardPreprocessEventCallback(lv_event_t* event) {
  auto* binding =
      static_cast<TextAreaKeyboardBinding*>(lv_event_get_user_data(event));
  if (binding == nullptr) {
    return;
  }

  const lv_event_code_t code = lv_event_get_code(event);
  if (code == LV_EVENT_DELETE) {
    return;
  }

  if (code == LV_EVENT_SCROLL_BEGIN) {
    auto* animation = static_cast<lv_anim_t*>(lv_event_get_param(event));
    if (animation != nullptr) {
      lv_anim_set_duration(animation, kTextAreaScrollAnimationDurationMs);
    }
    return;
  }

  lv_obj_t* text_area = lv_event_get_target_obj(event);
  if (text_area == nullptr || binding->keyboard == nullptr) {
    return;
  }

  if (code == LV_EVENT_KEY) {
    if (lv_keyboard_get_textarea(binding->keyboard) != text_area) {
      // LVGL 的 keypad group 可能仍将按键发送给已取消激活的输入框。
      // 只有当前绑定到共享键盘的输入框可以接收实体键盘输入。
      lv_event_stop_bubbling(event);
      lv_event_stop_processing(event);
      return;
    }

    PlayUiHapticFeedback();
    const uint32_t key = lv_event_get_key(event);
    if (key == hal::LvglPort::kLineBreakKey) {
      lv_textarea_add_char(text_area, '\n');
      lv_event_stop_bubbling(event);
      lv_event_stop_processing(event);
      return;
    }
    if (key == LV_KEY_UP || key == LV_KEY_DOWN || key == LV_KEY_LEFT ||
        key == LV_KEY_RIGHT) {
      // 方向键仅由当前输入框处理，避免继续冒泡导致父容器滚动。
      lv_event_stop_bubbling(event);
    }
    return;
  }

  auto* active_input = lv_indev_active();
  const bool encoder = active_input != nullptr &&
      lv_indev_get_type(active_input) == LV_INDEV_TYPE_ENCODER;
  if (encoder && (code == LV_EVENT_PRESSED || code == LV_EVENT_PRESSING ||
      code == LV_EVENT_RELEASED || code == LV_EVENT_CLICKED)) {
    binding->has_start_point = false;
    binding->cancelled = false;
    if (code == LV_EVENT_CLICKED) {
      ActivateTextAreaAfterRelease(text_area, binding);
      RegisterEncoderNavigationControl(binding->keyboard);
    }
    return;
  }
  if (code == LV_EVENT_FOCUSED && !binding->allow_focus_event) {
    // 编码器聚焦仅显示焦点框，激活仍需确认操作。
    if (encoder) {
      if (lv_group_get_editing(lv_obj_get_group(text_area))) {
        // 原生文本框确认后进入编辑模式并触发 FOCUSED，此时打开键盘，
        // 避免再次确认被单行文本框解释为 READY。
        ActivateTextAreaAfterRelease(text_area, binding);
        RegisterEncoderNavigationControl(binding->keyboard);
      }
      return;
    }
    lv_event_stop_processing(event);
    return;
  }

  if (code == LV_EVENT_PRESSED) {
    binding->has_start_point = false;
    binding->cancelled = false;
    binding->was_focused_on_press =
        lv_obj_has_state(text_area, LV_STATE_FOCUSED);
    binding->cursor_on_press = lv_textarea_get_cursor_pos(text_area);
    lv_indev_t* indev = lv_indev_active();
    if (indev != nullptr) {
      lv_indev_get_point(indev, &binding->start_point);
      binding->has_start_point = true;
    }
    return;
  }

  if (code == LV_EVENT_PRESSING || code == LV_EVENT_RELEASED) {
    if (HasTextAreaPointerMoved(*binding) ||
        !IsPointerInsideTextArea(text_area)) {
      binding->cancelled = true;
      lv_obj_remove_state(text_area, LV_STATE_PRESSED);
    }
    return;
  }

  if (code == LV_EVENT_PRESS_LOST || code == LV_EVENT_INDEV_RESET) {
    binding->cancelled = true;
    lv_obj_remove_state(text_area, LV_STATE_PRESSED);
    return;
  }

  if (code == LV_EVENT_CLICKED) {
    const bool cancelled = binding->cancelled ||
                           HasTextAreaPointerMoved(*binding) ||
                           !IsPointerInsideTextArea(text_area);
    binding->has_start_point = false;
    binding->cancelled = cancelled;
    if (cancelled) {
      RestoreTextAreaCursor(text_area, *binding);
      if (!binding->was_focused_on_press) {
        lv_obj_remove_state(text_area, LV_STATE_FOCUSED);
      }
      binding->cancelled = false;
      lv_event_stop_bubbling(event);
      lv_event_stop_processing(event);
      return;
    }

    binding->cancelled = false;
    ActivateTextAreaAfterRelease(text_area, binding);
    return;
  }

  if (code == LV_EVENT_READY || code == LV_EVENT_CANCEL) {
    HideSharedKeyboard(binding->keyboard);
  }
}

/**
 * @brief 在控件默认处理后恢复被滑动取消的文本光标
 * @param event LVGL 事件
 */
void TextAreaKeyboardPostprocessEventCallback(lv_event_t* event) {
  auto* binding =
      static_cast<TextAreaKeyboardBinding*>(lv_event_get_user_data(event));
  if (binding == nullptr) {
    return;
  }

  const lv_event_code_t code = lv_event_get_code(event);
  if (code == LV_EVENT_DELETE) {
    delete binding;
    return;
  }
  if (code != LV_EVENT_PRESSING && code != LV_EVENT_RELEASED &&
      code != LV_EVENT_PRESS_LOST && code != LV_EVENT_INDEV_RESET) {
    return;
  }

  lv_obj_t* text_area = lv_event_get_target_obj(event);
  RestoreTextAreaCursor(text_area, *binding);
  if (binding->cancelled && !binding->was_focused_on_press &&
      text_area != nullptr) {
    lv_obj_remove_state(text_area, LV_STATE_FOCUSED);
  }
}

}  // namespace

void RegisterSharedKeyboardPhysicalKeyboardProvider(
    hal::KeyboardExpansionProvider* provider) {
  g_physical_keyboard_provider = provider;
}

bool ShouldShowSharedKeyboard() { return ShouldShowSharedKeyboardInternal(); }

void RefreshSharedKeyboardVisibility() {
  const bool visible = ShouldShowSharedKeyboardInternal();
  for (lv_obj_t* keyboard : g_shared_keyboards) {
    if (keyboard == nullptr || lv_keyboard_get_textarea(keyboard) == nullptr) {
      continue;
    }
    if (visible) {
      lv_obj_remove_flag(keyboard, LV_OBJ_FLAG_HIDDEN);
      auto* ime_state = GetSharedKeyboardImeState(keyboard);
      if (ime_state != nullptr && ime_state->chinese_mode) {
        CreateSharedKeyboardIme(ime_state);
      }
    } else {
      DeleteSharedKeyboardIme(GetSharedKeyboardImeState(keyboard));
      lv_obj_add_flag(keyboard, LV_OBJ_FLAG_HIDDEN);
    }
  }
}

void DefocusSharedKeyboardTextAreas() {
  for (lv_obj_t* keyboard : g_shared_keyboards) {
    if (keyboard == nullptr) {
      continue;
    }

    lv_obj_t* text_area = lv_keyboard_get_textarea(keyboard);
    HideSharedKeyboard(keyboard);
    if (text_area == nullptr) {
      continue;
    }

    lv_obj_remove_state(text_area, LV_STATE_FOCUSED);
    lv_obj_send_event(text_area, LV_EVENT_DEFOCUSED, nullptr);
  }
}

lv_obj_t* CreateSharedKeyboard(
    lv_obj_t* parent, const SharedKeyboardConfig& config) {
  if (parent == nullptr || config.width <= 0 || config.height <= 0) {
    return nullptr;
  }

  lv_obj_t* keyboard = lv_keyboard_create(parent);
  if (keyboard == nullptr) {
    return nullptr;
  }

  auto* ime_state = new (std::nothrow) SharedKeyboardImeState();
  if (ime_state == nullptr) {
    lv_obj_delete(keyboard);
    return nullptr;
  }
  ime_state->keyboard = keyboard;
  lv_obj_add_event_cb(keyboard, SharedKeyboardImeStateDeleteEventCallback,
      LV_EVENT_DELETE, ime_state);

#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
  const int keyboard_height = std::max(config.height, kKeyboardMinimumHeight);
  RegisterEncoderNavigationControl(keyboard);
#else
  const int keyboard_height = config.height;
#endif
  lv_obj_set_size(keyboard, config.width, keyboard_height);
  ConfigureSharedKeyboardStyle(keyboard);
  if (!CreateSharedKeyboardLanguageButton(ime_state) ||
      !CreateSharedKeyboardDismissButton(keyboard)) {
    lv_obj_delete(keyboard);
    return nullptr;
  }
  ConfigureSharedKeyboardMap(keyboard);
  lv_obj_align(keyboard, LV_ALIGN_BOTTOM_MID, 0, 0);
  lv_obj_add_flag(keyboard, LV_OBJ_FLAG_HIDDEN);
  lv_keyboard_set_mode(keyboard, config.initial_mode);
  EnableSharedKeyboardReleaseActivation(keyboard);
  const lv_event_code_t mode_event = static_cast<lv_event_code_t>(
      LV_EVENT_VALUE_CHANGED | LV_EVENT_PREPROCESS);
  lv_obj_add_event_cb(
      keyboard, SharedKeyboardModeEventCallback, mode_event, nullptr);
  RegisterSharedKeyboard(keyboard);
  lv_obj_add_event_cb(keyboard, SharedKeyboardDismissEventCallback,
      LV_EVENT_CANCEL, keyboard);
  return keyboard;
}

bool AttachSharedKeyboardToTextArea(lv_obj_t* keyboard, lv_obj_t* text_area,
    const char* accepted_chars, lv_keyboard_mode_t initial_mode) {
  if (keyboard == nullptr || text_area == nullptr) {
    return false;
  }

  lv_obj_set_scrollbar_mode(text_area, LV_SCROLLBAR_MODE_OFF);
  lv_obj_set_style_border_color(text_area,
      lv_color_hex(theme::ActiveThemeColors().on_keyboard_key),
      StyleSelector(LV_PART_CURSOR, LV_STATE_FOCUSED));

  auto* binding = new (std::nothrow) TextAreaKeyboardBinding();
  if (binding == nullptr) {
    return false;
  }

  binding->keyboard = keyboard;
  binding->accepted_chars = accepted_chars;
  binding->initial_mode = initial_mode;
  const lv_event_code_t preprocess_event =
      static_cast<lv_event_code_t>(LV_EVENT_ALL | LV_EVENT_PREPROCESS);
  lv_obj_add_event_cb(text_area, TextAreaKeyboardPreprocessEventCallback,
      preprocess_event, binding);
  lv_obj_add_event_cb(text_area, TextAreaKeyboardPostprocessEventCallback,
      LV_EVENT_ALL, binding);
  return true;
}

void HideSharedKeyboard(lv_obj_t* keyboard) {
  if (keyboard == nullptr) {
    return;
  }

  auto* text_area = lv_keyboard_get_textarea(keyboard);
  auto* group = lv_obj_get_group(keyboard);
  auto* focused = group != nullptr ? lv_group_get_focused(group) : nullptr;
  bool keyboard_focused = false;
  for (auto* object = focused; object != nullptr; object = lv_obj_get_parent(object)) {
    if (object == keyboard) keyboard_focused = true;
  }
  if (keyboard_focused && text_area != nullptr) {
    lv_group_set_editing(group, false);
    lv_obj_add_flag(keyboard, LV_OBJ_FLAG_HIDDEN);
    lv_group_focus_obj(text_area);
    RequestEncoderNavigationFocus(text_area, false);
  }
  DeleteSharedKeyboardIme(GetSharedKeyboardImeState(keyboard));
  lv_keyboard_set_textarea(keyboard, nullptr);
  lv_obj_add_flag(keyboard, LV_OBJ_FLAG_HIDDEN);
}

}  // namespace lilygo_box::ui
