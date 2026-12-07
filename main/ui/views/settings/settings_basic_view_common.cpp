/*
 * @Description: 设置页面公共布局、嵌套导航和通用设置控件。
 */
#include "ui/views/settings/settings_basic_view_common.h"

#include <algorithm>
#include <cstring>

#include "app/device_identity.h"
#include "hal/providers/screen_provider.h"
#include "ui/animation/transition_animation.h"
#include "ui/input/press_cancel.h"
#include "ui/resources/fonts/icon_assets.h"

namespace lilygo_box::ui {

/**
 * @brief 创建设置页共用的紧凑文字确认框，复用公共提示控件
 * @param settings 设置页状态
 * @return 公共提示框配置
 */
PromptDialogConfig MakeSettingsTextPromptConfig(
    const SettingsViewState* settings) {
  PromptDialogConfig config;
  config.screen_width = settings->config.width;
  config.screen_height = settings->config.height;
  config.dialog_width = config.screen_width - 68;
  config.dialog_height = config.screen_height - 64;
  config.fit_text_content = true;
  config.dialog_radius = 48;
  config.inner_padding = 32;
  config.header_height = 78;
  config.title_y = 34;
  config.title_subtitle_gap = 8;
  // 副标题下方留白与主标题到弹窗顶部的留白一致。
  config.subtitle_body_gap = config.title_y;
  config.action_height = 106;
  config.action_button_height = 74;
  config.action_button_radius = 24;
  config.action_button_gap = 20;
  config.action_bottom_padding = 32;
  config.animation_ms = kDetailSlideAnimationMs;
  config.bottom_margin = 32;
  config.slide_from_bottom = true;
  config.title_font = Font32();
  config.subtitle_font = Font24();
  config.action_font = Font28();
  config.title_text_align = LV_TEXT_ALIGN_CENTER;
  config.subtitle_text_align = LV_TEXT_ALIGN_CENTER;
  return config;
}

/**
 * @brief 同步凭证操作按钮的颜色、文字和宽度，保留默认状态过渡
 * @param button 凭证操作按钮
 * @param connected 当前是否已连接
 */
void UpdateCredentialActionButton(lv_obj_t* button, bool connected) {
  if (button == nullptr) return;
  auto* label = lv_obj_get_child(button, 0);
  const char* text = connected ? "Disconnect" : "Delete";
  if (std::strcmp(lv_label_get_text(label), text) == 0) return;
  lv_label_set_text(label, text);
  lv_obj_update_layout(label);
  lv_obj_set_width(
      button, std::max(
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
          116, static_cast<int>(lv_obj_get_width(label)) + 24
#else
          142, static_cast<int>(lv_obj_get_width(label)) + 64
#endif
          ));
  lv_obj_center(label);
  const auto& colors = theme::FixedColors();
  const auto background =
      lv_color_hex(connected ? colors.action : colors.error);
  const auto pressed = connected ? lv_color_hex(colors.action_pressed)
                                 : lv_color_darken(background, LV_OPA_20);
  lv_obj_set_style_bg_color(button, background, LV_PART_MAIN);
  lv_obj_set_style_bg_color(button, pressed, LV_STATE_PRESSED);
}

/**
 * @brief 创建 Wi-Fi 与应用凭证共用的操作按钮
 * @param parent 凭证行
 * @param connected 当前是否已连接
 * @return 按钮对象，失败返回 nullptr
 */
lv_obj_t* CreateCredentialActionButton(lv_obj_t* parent, bool connected) {
  auto* button = lv_button_create(parent);
  if (button == nullptr) return nullptr;
  lv_obj_remove_flag(button, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_remove_flag(button, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
  lv_obj_add_flag(button, LV_OBJ_FLAG_GESTURE_BUBBLE);
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
  lv_obj_set_size(button, 116, 44);
#else
  lv_obj_set_size(button, 142, 62);
#endif
  lv_obj_align(button, LV_ALIGN_RIGHT_MID, -kBasicSidePadding, 0);
  lv_obj_set_style_bg_opa(button, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_bg_opa(button, LV_OPA_COVER, LV_STATE_PRESSED);
  lv_obj_set_style_border_width(button, 0, LV_PART_MAIN);
  lv_obj_set_style_radius(button, 31, LV_PART_MAIN);
  lv_obj_set_style_shadow_width(button, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(button, 0, LV_PART_MAIN);
  auto* label = CreateLabel(
      button, "", lv_color_hex(theme::FixedColors().on_action), Font28());
  if (label == nullptr || !AddPressCancelOnLeave(button)) {
    lv_obj_delete(button);
    return nullptr;
  }
  UpdateCredentialActionButton(button, connected);
  return button;
}
namespace {

constexpr int kTextAreaRadius = 22;
constexpr int kTextAreaHorizontalPadding = 20;

/**
 * @brief 关闭普通设置详情页
 * @param state 设置页状态
 * @param animated 是否播放关闭动画
 */
void CloseExtraPage(SettingsViewState* state, bool animated);

/**
 * @brief 关闭普通设置二级页
 * @param state 设置页状态
 * @param animated 是否播放关闭动画
 */
void CloseNestedPage(SettingsViewState* state, bool animated);

/**
 * @brief 普通设置页关闭动画结束后清理页面对象
 * @param animation LVGL 动画对象
 */
void ExtraCloseCompletedCallback(lv_anim_t* animation) {
  auto* state =
      static_cast<SettingsViewState*>(lv_anim_get_user_data(animation));
  if (state == nullptr || state->settings_extra_page == nullptr) {
    return;
  }

  lv_obj_t* page = state->settings_extra_page;
  state->settings_extra_page = nullptr;
  state->display_brightness_page_open = false;
  state->audio_volume_slider = nullptr;
  state->settings_extra_closing = false;
  lv_obj_delete(page);
}

/**
 * @brief 普通设置二级页关闭动画结束后清理页面对象
 * @param animation LVGL 动画对象
 */
void NestedCloseCompletedCallback(lv_anim_t* animation) {
  auto* state =
      static_cast<SettingsViewState*>(lv_anim_get_user_data(animation));
  if (state == nullptr || state->settings_nested_page == nullptr) {
    return;
  }

  lv_obj_t* page = state->settings_nested_page;
  state->settings_nested_page = nullptr;
  state->settings_nested_closing = false;
  lv_obj_delete(page);
}

void CloseExtraPage(SettingsViewState* state, bool animated) {
  if (state == nullptr || state->settings_extra_page == nullptr ||
      state->settings_extra_closing) {
    return;
  }

  if (state->settings_nested_page != nullptr) {
    CloseNestedPage(state, false);
  }
  CloseSettingsTextEditPage(&state->text_edit_page, false);
  state->audio_volume_slider = nullptr;

  if (animated && StartSlideRightWindowTransition(state->settings_extra_page,
                      state->config.width, kDetailSlideAnimationMs, state,
                      ExtraCloseCompletedCallback)) {
    state->settings_extra_closing = true;
    return;
  }

  lv_obj_t* page = state->settings_extra_page;
  state->settings_extra_page = nullptr;
  state->display_brightness_page_open = false;
  state->settings_extra_closing = false;
  lv_obj_delete(page);
}

void CloseNestedPage(SettingsViewState* state, bool animated) {
  if (state == nullptr || state->settings_nested_page == nullptr ||
      state->settings_nested_closing) {
    return;
  }

  CloseSettingsTextEditPage(&state->text_edit_page, false);

  if (animated && StartSlideRightWindowTransition(state->settings_nested_page,
                      state->config.width, kDetailSlideAnimationMs, state,
                      NestedCloseCompletedCallback)) {
    state->settings_nested_closing = true;
    return;
  }

  lv_obj_t* page = state->settings_nested_page;
  state->settings_nested_page = nullptr;
  state->settings_nested_closing = false;
  lv_obj_delete(page);
}

/**
 * @brief 处理普通设置页顶部返回按钮
 * @param event LVGL 事件对象
 */
void ExtraBackClickedEventCallback(lv_event_t* event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) {
    return;
  }
  CloseExtraPage(
      static_cast<SettingsViewState*>(lv_event_get_user_data(event)), true);
}

/**
 * @brief 处理普通设置二级页顶部返回按钮
 * @param event LVGL 事件对象
 */
void NestedBackClickedEventCallback(lv_event_t* event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) {
    return;
  }
  CloseNestedPage(
      static_cast<SettingsViewState*>(lv_event_get_user_data(event)), true);
}

/**
 * @brief 创建普通设置页顶栏
 * @param page 页面对象
 * @param state 设置页状态
 * @param title 页面标题
 * @param nested 是否为二级页
 * @param back_callback 可选的自定义返回回调
 * @param back_context 自定义返回回调的上下文
 * @return 创建成功返回 true，否则返回 false
 */
bool CreateBasicHeader(lv_obj_t* page, SettingsViewState* state,
    const char* title, bool nested, lv_event_cb_t back_callback = nullptr,
    void* back_context = nullptr) {
  lv_event_cb_t callback =
      nested ? NestedBackClickedEventCallback : ExtraBackClickedEventCallback;
  lv_obj_t* back_button = CreateToolbarButton(page, kDetailBackButtonLeft,
      kDetailBackButtonTop, back_callback != nullptr ? back_callback : callback,
      back_callback != nullptr ? back_context : state);
  if (back_button == nullptr) {
    return false;
  }
  lv_obj_t* back_icon = CreateLabel(back_button, icon::kArrowBack,
      lv_color_hex(SettingsThemeColors().on_surface), MaterialIconFont44());
  if (back_icon == nullptr) {
    return false;
  }
  lv_obj_align(back_icon, LV_ALIGN_CENTER, kDetailBackIconOffsetX, 0);

  lv_obj_t* title_label = CreateLabel(
      page, title, lv_color_hex(SettingsThemeColors().on_surface), Font32());
  if (title_label == nullptr) {
    return false;
  }
  lv_obj_set_width(title_label, state->config.width);
  lv_obj_set_style_text_align(title_label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
  lv_obj_align(title_label, LV_ALIGN_TOP_MID, 0, kDetailTitleTop);
  return true;
}

/**
 * @brief 创建普通设置页滚动内容容器
 * @param page 页面对象
 * @param state 设置页状态
 * @param nested 是否为二级页
 * @return 创建成功返回内容容器，否则返回 nullptr
 */
lv_obj_t* CreateBasicBody(
    lv_obj_t* page, SettingsViewState* state, bool nested) {
  lv_obj_t* body = lv_obj_create(page);
  if (body == nullptr) {
    return nullptr;
  }
  MakeTransparent(body);
  lv_obj_set_size(
      body, state->config.width, state->config.height - kBasicBodyTop);
  lv_obj_align(body, LV_ALIGN_TOP_LEFT, 0, kBasicBodyTop);
  lv_obj_set_scroll_dir(body, LV_DIR_VER);
  lv_obj_set_scrollbar_mode(body, LV_SCROLLBAR_MODE_OFF);
  lv_obj_add_flag(body, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(body, LV_OBJ_FLAG_GESTURE_BUBBLE);
  lv_obj_remove_flag(body, LV_OBJ_FLAG_SCROLL_ELASTIC);
  return body;
}

}  // namespace

void ApplySettingsTextAreaStyle(
    lv_obj_t* text_area, const lv_font_t* font, int height) {
  if (text_area == nullptr || font == nullptr || height <= 0) {
    return;
  }

  lv_obj_set_scrollbar_mode(text_area, LV_SCROLLBAR_MODE_OFF);
  lv_obj_set_style_text_font(text_area, font, LV_PART_MAIN);
  lv_obj_set_style_text_color(
      text_area, lv_color_hex(SettingsThemeColors().on_surface), LV_PART_MAIN);
  lv_obj_set_style_bg_color(text_area,
      lv_color_hex(SettingsThemeColors().surface_container_high), LV_PART_MAIN);
  lv_obj_set_style_bg_color(text_area,
      lv_color_hex(SettingsThemeColors().surface_container_high),
      LV_STATE_FOCUSED);
  lv_obj_set_style_bg_opa(text_area, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_bg_opa(text_area, LV_OPA_COVER, LV_STATE_FOCUSED);
  lv_obj_set_style_border_width(text_area, 0, LV_PART_MAIN);
  lv_obj_set_style_border_width(text_area, 0, LV_STATE_FOCUSED);
  lv_obj_set_style_outline_width(text_area, 0, LV_PART_MAIN);
  lv_obj_set_style_outline_width(text_area, 0, LV_STATE_FOCUSED);
  lv_obj_set_style_shadow_width(text_area, 0, LV_PART_MAIN);
  lv_obj_set_style_radius(text_area, kTextAreaRadius, LV_PART_MAIN);
  lv_obj_set_style_pad_left(
      text_area, kTextAreaHorizontalPadding, LV_PART_MAIN);
  lv_obj_set_style_pad_right(
      text_area, kTextAreaHorizontalPadding, LV_PART_MAIN);
  const int line_height = static_cast<int>(lv_font_get_line_height(font));
  const int vertical_padding = std::max(0, (height - line_height) / 2);
  lv_obj_set_style_pad_top(text_area, vertical_padding, LV_PART_MAIN);
  lv_obj_set_style_pad_bottom(text_area, vertical_padding, LV_PART_MAIN);

  lv_obj_t* content_label = lv_textarea_get_label(text_area);
  if (content_label != nullptr) {
    lv_obj_align(content_label, LV_ALIGN_LEFT_MID, 0, 0);
  }
}

const char* ReadBasicDeviceName() {
  const char* name = app::ConfiguredDeviceName();
  return (name == nullptr || name[0] == '\0') ? "LilygoBox" : name;
}

bool ShowBasicPage(SettingsViewState* state, const char* title,
    SettingsContentBuilder builder) {
  if (state == nullptr || state->root == nullptr || title == nullptr ||
      builder == nullptr) {
    return false;
  }
  if (state->settings_extra_closing) {
    return true;
  }
  if (state->settings_extra_page != nullptr) {
    lv_obj_move_to_index(state->settings_extra_page, -1);
    return true;
  }

  lv_obj_t* page = lv_obj_create(state->root);
  if (page == nullptr) {
    return false;
  }
  state->settings_extra_page = page;
  state->settings_extra_closing = false;

  lv_obj_remove_flag(page, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(page, LV_OBJ_FLAG_GESTURE_BUBBLE);
  lv_obj_set_size(page, state->config.width, state->config.height);
  lv_obj_set_pos(page, 0, 0);
  lv_obj_set_style_bg_color(
      page, lv_color_hex(SettingsThemeColors().surface), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(page, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_border_width(page, 0, LV_PART_MAIN);
  lv_obj_set_style_radius(page, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(page, 0, LV_PART_MAIN);

  if (!CreateBasicHeader(page, state, title, false)) {
    CloseExtraPage(state, false);
    return false;
  }
  lv_obj_t* body = CreateBasicBody(page, state, false);
  if (body == nullptr || !builder(body, state)) {
    CloseExtraPage(state, false);
    return false;
  }

  if (!state->config.suppress_page_transition &&
      !StartSlideLeftWindowTransition(
          page, state->config.width, kDetailSlideAnimationMs, state, nullptr)) {
    CloseExtraPage(state, false);
    return false;
  }
  if (!RegisterBackNavigationHandler(
          page, [state]() { CloseExtraPage(state, true); })) {
    CloseExtraPage(state, false);
    return false;
  }
  return true;
}

bool ShowNestedPage(SettingsViewState* state, const char* title,
    SettingsContentBuilder builder) {
  if (state == nullptr || state->settings_extra_page == nullptr ||
      title == nullptr || builder == nullptr) {
    return false;
  }
  if (state->settings_nested_page != nullptr) {
    lv_obj_delete(state->settings_nested_page);
    state->settings_nested_page = nullptr;
  }

  lv_obj_t* page = lv_obj_create(state->root);
  if (page == nullptr) {
    return false;
  }
  state->settings_nested_page = page;
  state->settings_nested_closing = false;
  lv_obj_remove_flag(page, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(page, LV_OBJ_FLAG_GESTURE_BUBBLE);
  lv_obj_set_size(page, state->config.width, state->config.height);
  lv_obj_set_pos(page, 0, 0);
  lv_obj_set_style_bg_color(
      page, lv_color_hex(SettingsThemeColors().surface), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(page, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_border_width(page, 0, LV_PART_MAIN);
  lv_obj_set_style_radius(page, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(page, 0, LV_PART_MAIN);

  if (!CreateBasicHeader(page, state, title, true)) {
    CloseNestedPage(state, false);
    return false;
  }
  lv_obj_t* body = CreateBasicBody(page, state, true);
  if (body == nullptr || !builder(body, state)) {
    CloseNestedPage(state, false);
    return false;
  }
  if (!state->config.suppress_page_transition &&
      !StartSlideLeftWindowTransition(
          page, state->config.width, kDetailSlideAnimationMs, state, nullptr)) {
    CloseNestedPage(state, false);
    return false;
  }
  if (!RegisterBackNavigationHandler(
          page, [state]() { CloseNestedPage(state, true); })) {
    CloseNestedPage(state, false);
    return false;
  }
  return true;
}

namespace {

/**
 * @brief 关闭动态设置子页，避免重复点击启动多个退出动画
 * @param page 子页对象
 */
void CloseSettingsChildPage(lv_obj_t* page) {
  if (lv_obj_has_state(page, LV_STATE_USER_1)) return;
  lv_obj_add_state(page, LV_STATE_USER_1);
  if (!StartSlideRightWindowTransition(page, lv_obj_get_width(page),
          kDetailSlideAnimationMs, page, [](lv_anim_t* animation) {
            lv_obj_delete(
                static_cast<lv_obj_t*>(lv_anim_get_user_data(animation)));
          }))
    lv_obj_delete_async(page);
}

}  // namespace

/**
 * @brief 在已有设置页内打开可独立返回的子页，复用公共页面布局
 * @param parent 所属设置页面
 * @param state 设置页状态
 * @param title 子页标题
 * @param builder 内容构建函数
 * @return 创建成功返回 true
 */
bool ShowSettingsChildPage(lv_obj_t* parent, SettingsViewState* state,
    const char* title, SettingsContentBuilder builder) {
  if (parent == nullptr || state == nullptr || builder == nullptr) return false;
  if (lv_obj_has_state(parent, LV_STATE_USER_2)) return true;
  lv_obj_t* page = lv_obj_create(parent);
  if (page == nullptr) return false;
  lv_obj_add_state(parent, LV_STATE_USER_2);
  lv_obj_add_event_cb(
      page,
      [](lv_event_t* event) {
        auto* owner = static_cast<lv_obj_t*>(lv_event_get_user_data(event));
        lv_obj_remove_state(owner, LV_STATE_USER_2);
      },
      LV_EVENT_DELETE, parent);
  lv_obj_remove_flag(page, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(page, LV_OBJ_FLAG_GESTURE_BUBBLE);
  lv_obj_set_size(page, state->config.width, state->config.height);
  lv_obj_set_pos(page, 0, 0);
  lv_obj_set_style_bg_color(
      page, lv_color_hex(SettingsThemeColors().surface), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(page, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_border_width(page, 0, LV_PART_MAIN);
  lv_obj_set_style_radius(page, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(page, 0, LV_PART_MAIN);
  if (!CreateBasicHeader(
          page, state, title, true,
          [](lv_event_t* event) {
            CloseSettingsChildPage(
                static_cast<lv_obj_t*>(lv_event_get_user_data(event)));
          },
          page)) {
    lv_obj_delete(page);
    return false;
  }
  lv_obj_t* body = CreateBasicBody(page, state, true);
  if (body == nullptr || !builder(body, state) ||
      !RegisterBackNavigationHandler(
          page, [page]() { CloseSettingsChildPage(page); }) ||
      !StartSlideLeftWindowTransition(page, state->config.width,
          kDetailSlideAnimationMs, nullptr, nullptr)) {
    lv_obj_delete(page);
    return false;
  }
  return true;
}

bool CreateSectionLabel(lv_obj_t* parent, const char* text, int y, int width) {
  lv_obj_t* label = CreateLabel(parent, text,
      lv_color_hex(SettingsThemeColors().on_surface_variant), Font24());
  if (label == nullptr) {
    return false;
  }
  lv_obj_set_width(label, width - 2 * kBasicSidePadding);
  lv_obj_align(label, LV_ALIGN_TOP_LEFT, kBasicSidePadding, y + 12);
  return true;
}

bool CreateBasicDivider(lv_obj_t* parent, int y, int width) {
  lv_obj_t* divider = CreateDivider(parent, width - 2 * kBasicSidePadding);
  if (divider == nullptr) {
    return false;
  }
  lv_obj_set_pos(divider, kBasicSidePadding, y);
  return true;
}

namespace {

lv_obj_t* CreateTextRow(lv_obj_t* parent, const char* title, int y, int width,
    int trailing_width, lv_event_cb_t callback, SettingsViewState* state) {
  lv_obj_t* row = lv_obj_create(parent);
  if (row == nullptr) {
    return nullptr;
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
    return nullptr;
  }
  if (callback != nullptr) {
    lv_obj_add_event_cb(row, callback, LV_EVENT_CLICKED, state);
  }

  lv_obj_t* title_label = CreateLabel(
      row, title, lv_color_hex(SettingsThemeColors().on_surface), Font28());
  if (title_label == nullptr) {
    return nullptr;
  }
  lv_obj_set_width(title_label, width - 2 * kBasicSidePadding - trailing_width);
  lv_label_set_long_mode(title_label, LV_LABEL_LONG_DOT);
  lv_obj_align(title_label, LV_ALIGN_LEFT_MID, kBasicSidePadding, 0);
  return row;
}

void AlignSubtitleRowLabels(lv_obj_t* row, lv_obj_t* title_label,
    lv_obj_t* subtitle_label, int gap) {
  lv_obj_update_layout(row);
  const int row_height = lv_obj_get_height(row);
  const int title_height = lv_obj_get_height(title_label);
  const int subtitle_height = lv_obj_get_height(subtitle_label);
  const int total_height = title_height + gap + subtitle_height;
  const int top = row_height > total_height
                      ? std::max(12, (row_height - total_height) / 2)
                      : 12;
  lv_obj_align(title_label, LV_ALIGN_TOP_LEFT, kBasicSidePadding, top);
  lv_obj_align_to(subtitle_label, title_label, LV_ALIGN_OUT_BOTTOM_LEFT, 0, gap);
}

}  // namespace

bool CreateArrowRow(lv_obj_t* parent, const char* title, const char* value,
    int y, int width, lv_event_cb_t callback, SettingsViewState* state,
    const char* subtitle) {
  lv_obj_t* row = CreateTextRow(parent, title, y, width, 170, callback, state);
  if (row == nullptr) {
    return false;
  }

  if (subtitle != nullptr && subtitle[0] != '\0') {
    // 二级说明沿用开关行的字体、间距和高度，避免入口另建一套样式。
    const int trailing_width = value != nullptr && value[0] != '\0' ? 220 : 40;
    const int text_width = width - 2 * kBasicSidePadding - trailing_width;
    lv_obj_set_height(row, kBasicSwitchRowWithSubtitleHeight);
    lv_obj_t* title_label = lv_obj_get_child(row, 0);
    lv_obj_set_width(title_label, text_width);
    lv_obj_set_height(title_label, lv_font_get_line_height(Font28()));
    lv_obj_t* subtitle_label = CreateLabel(row, subtitle,
        lv_color_hex(SettingsThemeColors().on_surface_variant), Font22());
    if (subtitle_label == nullptr) {
      return false;
    }
    lv_obj_set_width(subtitle_label, text_width);
    lv_label_set_long_mode(subtitle_label, LV_LABEL_LONG_WRAP);
    AlignSubtitleRowLabels(row, title_label, subtitle_label, 6);
  }

  if (value != nullptr && value[0] != '\0') {
    lv_obj_t* value_label = CreateLabel(row, value,
        lv_color_hex(SettingsThemeColors().on_surface_variant), Font24());
    if (value_label == nullptr) {
      return false;
    }
    lv_obj_set_width(value_label, 180);
    lv_obj_set_style_text_align(value_label, LV_TEXT_ALIGN_RIGHT, LV_PART_MAIN);
    lv_obj_align(value_label, LV_ALIGN_RIGHT_MID, -(kBasicSidePadding + 40), 0);
  }

  lv_obj_t* arrow = CreateLabel(row, icon::kChevronRight,
      lv_color_hex(SettingsThemeColors().on_surface_variant),
      MaterialIconFont32());
  if (arrow == nullptr) {
    return false;
  }
  lv_obj_align(arrow, LV_ALIGN_RIGHT_MID, -kBasicSidePadding, 0);
  return true;
}

bool CreateActionRow(lv_obj_t* parent, const char* title, int y, int width,
    lv_event_cb_t callback, SettingsViewState* state) {
  return CreateTextRow(parent, title, y, width, 0, callback, state) != nullptr;
}

void ApplySettingsSwitchTheme(lv_obj_t* switch_object) {
  if (switch_object == nullptr) {
    return;
  }
  constexpr lv_style_selector_t kCheckedKnobSelector =
      static_cast<lv_style_selector_t>(LV_PART_KNOB) |
      static_cast<lv_style_selector_t>(LV_STATE_CHECKED);
  lv_obj_set_style_bg_color(switch_object,
      lv_color_hex(SettingsThemeColors().surface_container_highest),
      LV_PART_MAIN);
  lv_obj_set_style_bg_opa(switch_object, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_bg_color(switch_object,
      lv_color_hex(SettingsThemeColors().surface_container_lowest),
      LV_PART_KNOB);
  lv_obj_set_style_bg_color(switch_object,
      lv_color_hex(theme::FixedColors().on_action), kCheckedKnobSelector);
  lv_obj_set_style_bg_color(switch_object,
      lv_color_hex(theme::FixedColors().action),
      kWifiSwitchCheckedIndicatorSelector);
  lv_obj_set_style_bg_opa(
      switch_object, LV_OPA_COVER, kWifiSwitchCheckedIndicatorSelector);
}

bool CreateSwitchRow(lv_obj_t* parent, const char* title, int y, int width,
    bool checked, lv_event_cb_t callback, SettingsViewState* state,
    bool wrap_title, lv_obj_t** switch_output, const char* subtitle) {
  const bool has_subtitle = subtitle != nullptr && subtitle[0] != '\0';
  const int row_height =
      has_subtitle ? kBasicSwitchRowWithSubtitleHeight : kBasicRowHeight;
  lv_obj_t* row = lv_obj_create(parent);
  if (row == nullptr) {
    return false;
  }
  lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(row, LV_OBJ_FLAG_GESTURE_BUBBLE);
  lv_obj_set_size(row, width, row_height);
  lv_obj_set_pos(row, 0, y);
  lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, LV_PART_MAIN);
  lv_obj_set_style_border_width(row, 0, LV_PART_MAIN);
  lv_obj_set_style_radius(row, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(row, 0, LV_PART_MAIN);

  lv_obj_t* label = CreateLabel(
      row, title, lv_color_hex(SettingsThemeColors().on_surface), Font28());
  if (label == nullptr) {
    return false;
  }
  constexpr int kSwitchTitleGap = 24;
  if (wrap_title || has_subtitle) {
    lv_obj_set_width(label,
        width - 2 * kBasicSidePadding - kBasicSwitchWidth - kSwitchTitleGap);
    lv_label_set_long_mode(
        label, has_subtitle ? LV_LABEL_LONG_DOT : LV_LABEL_LONG_WRAP);
  }
  if (has_subtitle) {
    constexpr int kSwitchSubtitleGap = 6;
    lv_obj_set_height(
        label, static_cast<int>(lv_font_get_line_height(Font28())));

    lv_obj_t* subtitle_label = CreateLabel(row, subtitle,
        lv_color_hex(SettingsThemeColors().on_surface_variant), Font22());
    if (subtitle_label == nullptr) {
      return false;
    }
    lv_obj_set_width(subtitle_label,
        width - 2 * kBasicSidePadding - kBasicSwitchWidth - kSwitchTitleGap);
    lv_label_set_long_mode(subtitle_label, LV_LABEL_LONG_WRAP);
    AlignSubtitleRowLabels(row, label, subtitle_label, kSwitchSubtitleGap);
  } else {
    lv_obj_align(label, LV_ALIGN_LEFT_MID, kBasicSidePadding, 0);
  }

  lv_obj_t* switch_object = lv_switch_create(row);
  if (switch_object == nullptr) {
    return false;
  }
  lv_obj_add_flag(switch_object, LV_OBJ_FLAG_GESTURE_BUBBLE);
  lv_obj_set_size(switch_object, kBasicSwitchWidth, kBasicSwitchHeight);
  lv_obj_align(switch_object, LV_ALIGN_RIGHT_MID, -kBasicSidePadding, 0);
  lv_obj_set_style_anim_duration(
      switch_object, kWifiSwitchAnimationMs, LV_PART_MAIN);
  ApplySettingsSwitchTheme(switch_object);
  if (checked) {
    lv_obj_add_state(switch_object, LV_STATE_CHECKED);
  }
  if (callback != nullptr) {
    lv_obj_add_event_cb(switch_object, callback, LV_EVENT_VALUE_CHANGED, state);
  }
  if (switch_output != nullptr) {
    *switch_output = switch_object;
  }
  return true;
}

bool CreateSliderRow(lv_obj_t* parent, const char* icon_text, const char* title,
    int value, int y, int width, lv_event_cb_t callback,
    SettingsViewState* state) {
  lv_obj_t* label = CreateLabel(
      parent, title, lv_color_hex(SettingsThemeColors().on_surface), Font28());
  if (label == nullptr) {
    return false;
  }
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
constexpr int kSliderSidePadding = 28;
  constexpr int kSliderIconSize = 32;
  constexpr int kSliderTitleGap = 8;
  constexpr int kSliderIconTopOffset = -2;
  constexpr int kSliderBarTopOffset = 36;
  constexpr int kSliderBarHeight = 24;
#else
constexpr int kSliderSidePadding = 50;
  constexpr int kSliderIconSize = 42;
  constexpr int kSliderTitleGap = 12;
  constexpr int kSliderIconTopOffset = -4;
  constexpr int kSliderBarTopOffset = 48;
  constexpr int kSliderBarHeight = 38;
#endif
  lv_obj_align(label, LV_ALIGN_TOP_LEFT,
      kSliderSidePadding + kSliderIconSize + kSliderTitleGap, y);

  lv_obj_t* icon_label = CreateLabel(parent, icon_text,
      lv_color_hex(SettingsThemeColors().outline), MaterialIconFont32());
  if (icon_label == nullptr) {
    return false;
  }
  lv_obj_set_size(icon_label, kSliderIconSize, kSliderIconSize);
  lv_obj_set_style_text_align(icon_label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
  lv_obj_align(icon_label, LV_ALIGN_TOP_LEFT, kSliderSidePadding,
      y + kSliderIconTopOffset);

  lv_obj_t* slider = lv_slider_create(parent);
  if (slider == nullptr) {
    return false;
  }
  lv_obj_add_flag(slider, LV_OBJ_FLAG_GESTURE_BUBBLE);
  lv_obj_set_size(slider, width - 2 * kSliderSidePadding, kSliderBarHeight);
  lv_obj_align(
      slider, LV_ALIGN_TOP_LEFT, kSliderSidePadding, y + kSliderBarTopOffset);
  lv_slider_set_range(slider, 0, 100);
  lv_slider_set_value(slider, value, LV_ANIM_OFF);
  lv_obj_set_style_bg_color(slider,
      lv_color_hex(SettingsThemeColors().surface_container_high), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_radius(slider, kSliderBarHeight / 2, LV_PART_MAIN);
  lv_obj_set_style_bg_color(
      slider, lv_color_hex(theme::FixedColors().action), LV_PART_INDICATOR);
  lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_INDICATOR);
  lv_obj_set_style_radius(slider, 0, LV_PART_INDICATOR);
  lv_obj_set_style_bg_opa(slider, LV_OPA_TRANSP, LV_PART_KNOB);
  lv_obj_set_style_pad_all(slider, 0, LV_PART_KNOB);
  if (callback != nullptr) {
    lv_obj_add_event_cb(slider, callback, LV_EVENT_VALUE_CHANGED, state);
  }
  return true;
}

int SliderPercentFromEvent(lv_event_t* event) {
  lv_obj_t* target = lv_event_get_target_obj(event);
  if (target == nullptr) {
    return 0;
  }
  return static_cast<int>(lv_slider_get_value(target));
}

void BindSettingsObject(lv_obj_t* object, lv_obj_t** output) {
  *output = object;
  if (object == nullptr) return;
  lv_obj_add_event_cb(
      object,
      [](lv_event_t* event) {
        // 删除回调仍持有有效设置状态；只清空属于当前对象的引用。
        auto** slot = static_cast<lv_obj_t**>(lv_event_get_user_data(event));
        if (*slot == lv_event_get_target_obj(event)) *slot = nullptr;
      },
      LV_EVENT_DELETE, output);
}

void SetSettingsSliderControlsEnabled(lv_obj_t* controls, lv_obj_t* slider,
                                      bool enabled) {
  if (controls != nullptr) {
    lv_obj_set_style_opa(controls, enabled ? LV_OPA_COVER : LV_OPA_50,
                         LV_PART_MAIN);
  }
  if (slider == nullptr) return;
  if (enabled) {
    lv_obj_remove_state(slider, LV_STATE_DISABLED);
  } else {
    lv_obj_add_state(slider, LV_STATE_DISABLED);
  }
}

}  // namespace lilygo_box::ui
