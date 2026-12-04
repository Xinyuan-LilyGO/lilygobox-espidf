/*
 * @Description: Settings display brightness page
 */
#include <algorithm>
#include <cstdint>
#include <cstdio>

#include "app/storage/display_storage.h"
#include "hal/lvgl_port.h"
#include "hal/providers/haptic_provider.h"
#include "hal/providers/screen_provider.h"
#include "ui/input/press_cancel.h"
#include "ui/resources/fonts/icon_assets.h"
#include "ui/views/settings/settings_basic_view_common.h"
#include "ui/widgets/prompt/prompt_select_sheet.h"

namespace lilygo_box::ui {
namespace {

hal::LvglPort* g_lvgl_port = nullptr;
int g_pending_rotation_angle = -1;

// sheet 收缩动画时长 (ms)，旋转需等待其播完后再执行
constexpr uint32_t kSheetDismissAnimationMs = 200;

// 屏幕旋转角度选项
constexpr PromptSelectSheetOption kScreenRotationOptions[] = {
    {0, "0 deg"},
    {90, "90 deg"},
    {180, "180 deg"},
    {270, "270 deg"},
};
constexpr size_t kScreenRotationOptionCount =
    sizeof(kScreenRotationOptions) / sizeof(kScreenRotationOptions[0]);
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
constexpr int kScreenRotationSheetSideMargin = 20;
constexpr int kScreenRotationSheetBottomMargin = 12;
constexpr int kScreenRotationSheetRadius = 24;
constexpr int kScreenRotationSheetInnerPadding = 16;
constexpr int kScreenRotationSheetHeight = 344;
constexpr int kScreenRotationOptionTop = 92;
constexpr int kScreenRotationOptionHeight = 46;
#else
constexpr int kScreenRotationSheetSideMargin = 34;
constexpr int kScreenRotationSheetBottomMargin = 32;
constexpr int kScreenRotationSheetRadius = 48;
constexpr int kScreenRotationSheetInnerPadding = 32;
constexpr int kScreenRotationSheetHeight = 615;
constexpr int kScreenRotationOptionTop = 155;
constexpr int kScreenRotationOptionHeight = 78;
#endif
void ApplyPendingRotation(void* /*ctx*/) {
  if (g_lvgl_port != nullptr && g_pending_rotation_angle >= 0) {
    // 等待弹窗退出期间若桌面已更新角度，不再应用过期的本地请求。
    if (app::GetDisplayPreferences().screen_rotation_angle ==
        g_pending_rotation_angle) {
      g_lvgl_port->SetDisplayRotation(g_pending_rotation_angle);
    }
    g_pending_rotation_angle = -1;
  }
}

void PlaySettingsHapticPreview(SettingsViewState* state) {
  if (state == nullptr || !state->haptics_enabled ||
      state->config.haptic == nullptr) {
    return;
  }
  const uint8_t gain =
      static_cast<uint8_t>(state->haptic_strength_percent * UINT8_MAX / 100);
  state->config.haptic->PlayHapticWaveform(1, 1, gain, true);
}

/**
 * @brief 保存最终显示亮度设置
 * @param state 设置页状态
 */
void SaveBrightnessPreferences(SettingsViewState* state) {
  if (state == nullptr) {
    return;
  }

  app::DisplayPreferences preferences = app::GetDisplayPreferences();
  preferences.brightness_percent = state->display_brightness_percent;
  app::UpdateDisplayPreferences(preferences);
}

/**
 * @brief 保存屏幕亮度滑动条值并应用到硬件
 * @param event LVGL 事件对象
 */
void BrightnessSliderChangedEventCallback(lv_event_t* event) {
  auto* state = static_cast<SettingsViewState*>(lv_event_get_user_data(event));
  if (state != nullptr) {
    const int slider_percent = SliderPercentFromEvent(event);
    const int brightness_percent =
        std::clamp(slider_percent, app::kUserDisplayBrightnessMinPercent,
                   app::kUserDisplayBrightnessMaxPercent);
    // 保留 0～100 的进度比例，最低停在 10%，不将最低亮度映射到空进度。
    if (slider_percent != brightness_percent) {
      lv_slider_set_value(lv_event_get_target_obj(event), brightness_percent,
                          LV_ANIM_OFF);
    }
    state->display_brightness_percent = brightness_percent;
    PlaySettingsHapticPreview(state);
    hal::LvglPort* lvgl_port = state->config.lvgl_port;
    if (state->config.set_screen_brightness && lvgl_port != nullptr &&
        lvgl_port->TryBeginScreenTransition()) {
      if (!lvgl_port->IsDisplayFlushPaused()) {
        state->config.set_screen_brightness(brightness_percent);
      }
      lvgl_port->EndScreenTransition();
    }
  }
}

/**
 * @brief 松开亮度滑动条时保存最终值
 * @param event LVGL 事件对象
 */
void BrightnessSliderReleasedEventCallback(lv_event_t* event) {
  SaveBrightnessPreferences(
      static_cast<SettingsViewState*>(lv_event_get_user_data(event)));
}

/**
 * @brief 保存并应用深色主题开关状态
 * @param event LVGL 事件对象
 */
void DarkThemeSwitchChangedEventCallback(lv_event_t* event) {
  if (lv_event_get_code(event) != LV_EVENT_VALUE_CHANGED) {
    return;
  }
  auto* state = static_cast<SettingsViewState*>(lv_event_get_user_data(event));
  lv_obj_t* target = lv_event_get_target_obj(event);
  if (state == nullptr || target == nullptr) {
    return;
  }

  const bool enabled = lv_obj_has_state(target, LV_STATE_CHECKED);
  state->dark_theme_enabled = enabled;
  app::DisplayPreferences preferences = app::GetDisplayPreferences();
  preferences.dark_theme_enabled = enabled;
  app::UpdateDisplayPreferences(preferences);
  if (state->config.set_dark_theme_enabled) {
    state->config.set_dark_theme_enabled(enabled);
  }
}

/**
 * @brief 格式化屏幕旋转角度显示文本
 * @param angle 旋转角度
 * @param buffer 输出缓冲区
 * @param size 输出缓冲区大小
 */
void FormatScreenRotationValue(int angle, char* buffer, size_t size) {
  if (buffer == nullptr || size == 0) {
    return;
  }
  std::snprintf(buffer, size, "%d deg", angle);
}

/**
 * @brief 处理屏幕旋转选项选中回调
 * @param context 设置页状态
 * @param value 旋转角度
 */
void ScreenRotationSelectedCallback(void* context, int value) {
  auto* state = static_cast<SettingsViewState*>(context);
  if (state == nullptr) {
    return;
  }

  state->screen_rotation_angle = value;
  app::DisplayPreferences preferences = app::GetDisplayPreferences();
  preferences.screen_rotation_angle = value;
  app::UpdateDisplayPreferences(preferences);
  if (state->screen_rotation_value_label != nullptr) {
    char text[16] = {};
    FormatScreenRotationValue(value, text, sizeof(text));
    lv_label_set_text(state->screen_rotation_value_label, text);
  }
  if (g_lvgl_port != nullptr) {
    // 推迟到 sheet 收缩动画完成后执行旋转，避免动画被打断
    g_pending_rotation_angle = value;
    lv_timer_t* timer = lv_timer_create(
        [](lv_timer_t* t) {
          lv_timer_del(t);
          ApplyPendingRotation(nullptr);
        },
        kSheetDismissAnimationMs, nullptr);
    if (timer != nullptr) {
      lv_timer_set_repeat_count(timer, 1);
    }
  }
}

/**
 * @brief 打开屏幕旋转选择弹窗
 * @param state 设置页状态
 * @return 打开成功返回 true，否则返回 false
 */
bool ShowScreenRotationSheet(SettingsViewState* state) {
  if (state == nullptr || state->root == nullptr) {
    return false;
  }

  PromptSelectSheetConfig config;
  config.screen_width = state->config.width;
  config.screen_height = state->config.height;
  config.sheet_width = state->config.width - 2 * kScreenRotationSheetSideMargin;
  config.sheet_height = kScreenRotationSheetHeight;
  config.side_margin = kScreenRotationSheetSideMargin;
  config.bottom_margin = kScreenRotationSheetBottomMargin;
  config.sheet_radius = kScreenRotationSheetRadius;
  config.inner_padding = kScreenRotationSheetInnerPadding;
  config.option_top = kScreenRotationOptionTop;
  config.option_height = kScreenRotationOptionHeight;
  config.button_height = kWifiConnectButtonHeight;
  config.button_radius = 24;
  config.selected_color = theme::FixedColors().action_container;
  config.primary_text_color = SettingsThemeColors().on_surface;
  config.secondary_text_color = SettingsThemeColors().on_surface_variant;
  config.selected_text_color = theme::FixedColors().action;
  config.cancel_background_color = SettingsThemeColors().button_secondary;
  config.pressed_color = SettingsThemeColors().button_secondary_pressed;
  config.pressed_opacity = kPressedOpacity;
  config.animation_ms = kDetailSlideAnimationMs;
  config.title = "Screen rotation";
  config.message =
      "Changing the rotation angle may affect some application layouts.";
  config.cancel_text = "Cancel";
  config.check_icon = icon::kCheck;
  config.options = kScreenRotationOptions;
  config.option_count = kScreenRotationOptionCount;
  config.selected_value = state->screen_rotation_angle;
  config.title_font = Font32();
  config.message_font = Font24();
  config.option_font = Font28();
  config.cancel_font = Font28();
  config.icon_font = MaterialIconFont32();
  config.state = &state->screen_rotation_select_sheet;
  config.callback = ScreenRotationSelectedCallback;
  config.callback_context = state;
  return ShowPromptSelectSheet(state->root, config);
}

/**
 * @brief 处理屏幕旋转行点击
 * @param event LVGL 事件对象
 */
void ScreenRotationRowClickedEventCallback(lv_event_t* event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) {
    return;
  }

  ShowScreenRotationSheet(
      static_cast<SettingsViewState*>(lv_event_get_user_data(event)));
  lv_event_stop_bubbling(event);
  lv_event_stop_processing(event);
}

/**
 * @brief 创建屏幕旋转设置行
 * @param parent 父对象
 * @param state 设置页状态
 * @param y 顶部坐标
 * @param width 页面宽度
 * @return 创建成功返回 true，否则返回 false
 */
bool CreateScreenRotationRow(
    lv_obj_t* parent, SettingsViewState* state, int y, int width) {
  lv_obj_t* row = lv_obj_create(parent);
  if (row == nullptr) {
    return false;
  }
  lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_flag(row, LV_OBJ_FLAG_GESTURE_BUBBLE);
  lv_obj_set_size(row, width, kBasicRowHeight);
  lv_obj_set_pos(row, 0, y);
  lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, LV_PART_MAIN);
  lv_obj_set_style_bg_color(
      row, lv_color_hex(SettingsThemeColors().state_layer), LV_STATE_PRESSED);
  lv_obj_set_style_bg_opa(row, kPressedOpacity, LV_STATE_PRESSED);
  lv_obj_set_style_border_width(row, 0, LV_PART_MAIN);
  lv_obj_set_style_radius(row, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(row, 0, LV_PART_MAIN);
  if (!AddPressCancelOnLeave(row)) {
    return false;
  }
  lv_obj_add_event_cb(
      row, ScreenRotationRowClickedEventCallback, LV_EVENT_CLICKED, state);

  lv_obj_t* title = CreateLabel(row, "Screen rotation",
      lv_color_hex(SettingsThemeColors().on_surface), Font28());
  if (title == nullptr) {
    return false;
  }
  lv_obj_set_width(title, width - 2 * kBasicSidePadding - 190);
  lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
  lv_obj_align(title, LV_ALIGN_LEFT_MID, kBasicSidePadding, 0);

  char value[16] = {};
  FormatScreenRotationValue(state->screen_rotation_angle, value, sizeof(value));
  lv_obj_t* value_label = CreateLabel(row, value,
      lv_color_hex(SettingsThemeColors().on_surface_variant), Font24());
  if (value_label == nullptr) {
    return false;
  }
  state->screen_rotation_value_label = value_label;
  lv_obj_set_width(value_label, 184);
  lv_obj_set_style_text_align(value_label, LV_TEXT_ALIGN_RIGHT, LV_PART_MAIN);
  lv_obj_align(value_label, LV_ALIGN_RIGHT_MID, -(kBasicSidePadding + 40), 0);

  lv_obj_t* arrow = CreateLabel(row, icon::kChevronRight,
      lv_color_hex(SettingsThemeColors().on_surface_variant),
      MaterialIconFont32());
  if (arrow == nullptr) {
    return false;
  }
  lv_obj_align(arrow, LV_ALIGN_RIGHT_MID, -kBasicSidePadding, 0);
  return true;
}

/**
 * @brief 构建显示与亮度设置内容
 * @param body 内容容器
 * @param state 设置页状态
 * @return 创建成功返回 true，否则返回 false
 */
bool BuildDisplayBrightnessContent(lv_obj_t* body, SettingsViewState* state) {
  state->display_brightness_percent =
      app::GetDisplayPreferences().brightness_percent;
  const int width = state->config.width;
  int y = 0;
  if (!CreateSectionLabel(body, "Brightness", y, width)) {
    return false;
  }
  y += kBasicSectionHeight;
  const int brightness_slider_value = std::clamp(
      state->display_brightness_percent, app::kUserDisplayBrightnessMinPercent,
      app::kUserDisplayBrightnessMaxPercent);
  if (!CreateSliderRow(body, icon::kSunny, "Screen brightness",
                       brightness_slider_value, y, width,
                       BrightnessSliderChangedEventCallback, state)) {
    return false;
  }

  lv_obj_t* brightness_slider =
      lv_obj_get_child(body, lv_obj_get_child_count(body) - 1);
  if (brightness_slider != nullptr) {
    BindSettingsObject(brightness_slider, &state->display_brightness_slider);
    lv_obj_add_event_cb(brightness_slider,
        BrightnessSliderReleasedEventCallback, LV_EVENT_RELEASED, state);
    lv_obj_add_event_cb(brightness_slider,
        BrightnessSliderReleasedEventCallback, LV_EVENT_PRESS_LOST, state);
  }

  y += kBasicSliderHeight;
  if (!CreateBasicDivider(body, y, width)) {
    return false;
  }
  y += kBasicGroupGap;

  state->screen_rotation_value_label = nullptr;
  if (!CreateSectionLabel(body, "Screen", y, width)) {
    return false;
  }
  y += kBasicSectionHeight;
  if (!CreateScreenRotationRow(body, state, y, width)) {
    return false;
  }
  y += kBasicRowHeight + 24;
  if (!CreateBasicDivider(body, y, width)) {
    return false;
  }
  y += kBasicGroupGap;
  if (!CreateSectionLabel(body, "Appearance", y, width)) {
    return false;
  }
  y += kBasicSectionHeight;
  return CreateSwitchRow(body, "Dark theme", y, width,
      state->dark_theme_enabled, DarkThemeSwitchChangedEventCallback, state);
}

}  // namespace

bool ShowDisplayBrightnessPage(SettingsViewState* state) {
  const bool shown = ShowBasicPage(
      state, "Display & Brightness", BuildDisplayBrightnessContent);
  if (shown && state != nullptr) {
    state->display_brightness_page_open = true;
  }
  return shown;
}

void SetLvglPortForRotation(hal::LvglPort* port) { g_lvgl_port = port; }

}  // namespace lilygo_box::ui
