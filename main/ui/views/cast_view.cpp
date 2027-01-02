/*
 * @Description: Cast 投屏接收应用视图（PromptStatus Cast 图标待机页 + 全屏投屏 + 触控反控上报）
 */
#include "ui/views/cast_view.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <new>

#include "app/app_connection.h"
#include "app/screen_cast_manager.h"
#include "ui/resources/fonts/font_assets.h"
#include "ui/resources/fonts/icon_assets.h"
#include "ui/theme/theme_provider.h"
#include "ui/views/app_view_layout.h"
#include "ui/widgets/prompt/prompt_status.h"

namespace lilygo_box::ui {
namespace {

constexpr uint32_t kCastRefreshPeriodMs = 10;
constexpr uint32_t kTouchMoveMinIntervalMs = 16;
constexpr int32_t kEdgeSwipeExcludeMarginPx = 36;

struct CastViewState {
  AppViewConfig config;
  lv_obj_t* container = nullptr;
  lv_obj_t* idle_group = nullptr;
  lv_obj_t* frame_image = nullptr;
  lv_timer_t* refresh_timer = nullptr;
  lv_image_dsc_t image_dsc = {};
  uint32_t last_sequence = 0;
  bool streaming_ui = false;
  bool connected_hint = false;

  bool touch_tracking = false;
  float last_touch_x = -1.0f;
  float last_touch_y = -1.0f;
  uint32_t last_move_tick = 0;
};

void SetVisible(lv_obj_t* obj, bool visible) {
  if (obj == nullptr) return;
  if (visible) {
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
  } else {
    lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
  }
}

void RebuildIdlePrompt(CastViewState* state, bool connected) {
  if (state == nullptr || state->container == nullptr) return;
  if (state->idle_group != nullptr) {
    lv_obj_delete(state->idle_group);
    state->idle_group = nullptr;
  }

  const auto& colors = state->config.theme_provider != nullptr
                           ? state->config.theme_provider->colors()
                           : theme::ActiveThemeColors();
  PromptStatusConfig prompt;
  prompt.width = state->config.width;
  prompt.height = 220;
  prompt.icon = icon::kCast;
  prompt.icon_font = &lvgl_font_material_symbols_56;
  prompt.icon_background_color = colors.primary_container;
  prompt.icon_color = colors.primary;
  prompt.title = connected ? "Ready to cast" : "Computer not connected";
  prompt.title_font = &lvgl_font_google_sans_flex_28;
  prompt.title_color = colors.on_surface;
  prompt.message = connected ? "Enable Cast on your computer to start."
                             : "Connect LilygoBox desktop to start casting.";
  prompt.message_font = &lvgl_font_google_sans_flex_22;
  prompt.message_color = colors.on_surface_variant;
  CompactAppPrompt(state->config, prompt);

  lv_obj_t* group = CreatePromptStatus(state->container, prompt);
  if (group == nullptr) return;
  lv_obj_center(group);
  state->idle_group = group;
  if (state->streaming_ui) {
    SetVisible(group, false);
  }
}

void ApplyStreamingMode(CastViewState* state, bool streaming) {
  if (state == nullptr || state->streaming_ui == streaming) return;
  state->streaming_ui = streaming;
  if (!streaming && state->touch_tracking) {
    state->touch_tracking = false;
    app::ScreenCastManager::Instance().SendTouchEvent(
        "up", state->last_touch_x, state->last_touch_y);
  }
  if (state->config.set_status_bar_visible) {
    state->config.set_status_bar_visible(!streaming);
  }
  if (streaming) {
    lv_obj_set_style_bg_color(state->container, lv_color_hex(0x000000),
        LV_PART_MAIN);
    SetVisible(state->idle_group, false);
    SetVisible(state->frame_image, true);
  } else {
    lv_obj_set_style_bg_color(state->container,
        lv_color_hex(state->config.theme_provider != nullptr
                         ? state->config.theme_provider->colors().surface
                         : 0x121212),
        LV_PART_MAIN);
    SetVisible(state->frame_image, false);
    SetVisible(state->idle_group, true);
  }
}

bool MapPointToFrame(const CastViewState* state, const lv_point_t& pt,
                     float* out_x, float* out_y) {
  if (state == nullptr || state->frame_image == nullptr) return false;
  lv_area_t area = {};
  lv_obj_get_coords(state->frame_image, &area);
  const int32_t w = lv_area_get_width(&area);
  const int32_t h = lv_area_get_height(&area);
  if (w <= 1 || h <= 1) return false;
  // 不裁剪到 [0, 1]，保留黑边区域内的相对位移供桌面端触控板模式使用；
  // 直点模式由桌面端自行判断 [0, 1] 边界。
  *out_x = std::clamp(
      static_cast<float>(pt.x - area.x1) / static_cast<float>(w - 1),
      -1.0f, 2.0f);
  *out_y = std::clamp(
      static_cast<float>(pt.y - area.y1) / static_cast<float>(h - 1),
      -1.0f, 2.0f);
  return true;
}

void TouchEventCallback(lv_event_t* event) {
  auto* state = static_cast<CastViewState*>(lv_event_get_user_data(event));
  if (state == nullptr || !state->streaming_ui) return;

  lv_indev_t* indev = lv_indev_active();
  if (indev == nullptr) return;
  lv_point_t pt = {};
  lv_indev_get_point(indev, &pt);

  const lv_event_code_t code = lv_event_get_code(event);
  if (code == LV_EVENT_PRESSED) {
    // 避开左右边缘侧滑返回热区，确保系统退出手势完全不受影响。
    if (pt.x < kEdgeSwipeExcludeMarginPx ||
        pt.x > state->config.width - kEdgeSwipeExcludeMarginPx) {
      state->touch_tracking = false;
      return;
    }
    float nx = 0.0f;
    float ny = 0.0f;
    if (!MapPointToFrame(state, pt, &nx, &ny)) {
      state->touch_tracking = false;
      return;
    }
    state->touch_tracking = true;
    state->last_touch_x = nx;
    state->last_touch_y = ny;
    state->last_move_tick = lv_tick_get();
    app::ScreenCastManager::Instance().SendTouchEvent("down", nx, ny);
  } else if (code == LV_EVENT_PRESSING) {
    if (!state->touch_tracking) return;
    if (lv_tick_elaps(state->last_move_tick) < kTouchMoveMinIntervalMs) return;
    float nx = 0.0f;
    float ny = 0.0f;
    if (!MapPointToFrame(state, pt, &nx, &ny)) return;
    if (std::fabs(nx - state->last_touch_x) < 0.0008f &&
        std::fabs(ny - state->last_touch_y) < 0.0008f) {
      return;
    }
    state->last_touch_x = nx;
    state->last_touch_y = ny;
    state->last_move_tick = lv_tick_get();
    app::ScreenCastManager::Instance().SendTouchEvent("move", nx, ny);
  } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
    if (!state->touch_tracking) return;
    state->touch_tracking = false;
    float nx = state->last_touch_x;
    float ny = state->last_touch_y;
    MapPointToFrame(state, pt, &nx, &ny);
    app::ScreenCastManager::Instance().SendTouchEvent("up", nx, ny);
  }
}

void RefreshCastFrame(CastViewState* state) {
  if (state == nullptr) return;

  const auto status = app::ScreenCastManager::Instance().GetStatus();
  const auto conn = app::ReadAppConnectionStatus();

  if (!status.streaming) {
    if (state->streaming_ui) {
      ApplyStreamingMode(state, false);
    }
    if (state->connected_hint != conn.connected) {
      state->connected_hint = conn.connected;
      RebuildIdlePrompt(state, conn.connected);
    }
    return;
  }

  ApplyStreamingMode(state, true);

  app::CastFrameView frame;
  if (!app::ScreenCastManager::Instance().LockLatestFrame(&frame)) return;
  if (frame.sequence != state->last_sequence && frame.pixels != nullptr &&
      frame.width > 0 && frame.height > 0) {
    state->last_sequence = frame.sequence;
    state->image_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    state->image_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    state->image_dsc.header.flags = 0;
    state->image_dsc.header.w = frame.width;
    state->image_dsc.header.h = frame.height;
    state->image_dsc.header.stride = frame.stride;
    state->image_dsc.data_size = frame.data_size;
    state->image_dsc.data = frame.pixels;
    lv_image_set_src(state->frame_image, &state->image_dsc);
    lv_obj_center(state->frame_image);
    lv_obj_invalidate(state->frame_image);
  }
  app::ScreenCastManager::Instance().UnlockLatestFrame();
}

void RefreshTimerCallback(lv_timer_t* timer) {
  RefreshCastFrame(static_cast<CastViewState*>(lv_timer_get_user_data(timer)));
}

void DeleteCallback(lv_event_t* event) {
  auto* state = static_cast<CastViewState*>(lv_event_get_user_data(event));
  if (state == nullptr) return;
  if (state->refresh_timer != nullptr) {
    lv_timer_delete(state->refresh_timer);
    state->refresh_timer = nullptr;
  }
  if (state->config.set_status_bar_visible) {
    state->config.set_status_bar_visible(true);
  }
  app::ScreenCastManager::Instance().OnViewClosed();
  delete state;
}

}  // namespace

lv_obj_t* CreateCastView(lv_obj_t* parent, const app::AppEntry&,
                         const AppViewConfig& config) {
  if (parent == nullptr || config.width <= 0 || config.height <= 0) {
    return nullptr;
  }
  auto* state = new (std::nothrow) CastViewState();
  if (state == nullptr) return nullptr;
  state->config = config;

  const auto& colors = config.theme_provider != nullptr
                           ? config.theme_provider->colors()
                           : theme::ActiveThemeColors();

  lv_obj_t* root = lv_obj_create(parent);
  if (root == nullptr) {
    delete state;
    return nullptr;
  }
  state->container = root;
  lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(root, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_size(root, config.width, config.height);
  lv_obj_set_style_radius(root, 0, LV_PART_MAIN);
  lv_obj_set_style_border_width(root, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(root, 0, LV_PART_MAIN);
  lv_obj_set_style_bg_opa(root, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_bg_color(root, lv_color_hex(colors.surface), LV_PART_MAIN);
  lv_obj_add_event_cb(root, DeleteCallback, LV_EVENT_DELETE, state);
  lv_obj_add_event_cb(root, TouchEventCallback, LV_EVENT_PRESSED, state);
  lv_obj_add_event_cb(root, TouchEventCallback, LV_EVENT_PRESSING, state);
  lv_obj_add_event_cb(root, TouchEventCallback, LV_EVENT_RELEASED, state);
  lv_obj_add_event_cb(root, TouchEventCallback, LV_EVENT_PRESS_LOST, state);

  const auto conn = app::ReadAppConnectionStatus();
  state->connected_hint = conn.connected;
  RebuildIdlePrompt(state, conn.connected);

  // 全屏投屏画面
  lv_obj_t* frame_img = lv_image_create(root);
  state->frame_image = frame_img;
  lv_obj_remove_flag(frame_img, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_center(frame_img);
  SetVisible(frame_img, false);

  if (config.set_status_bar_text_color) {
    config.set_status_bar_text_color(colors.on_surface);
  }

  state->refresh_timer =
      lv_timer_create(RefreshTimerCallback, kCastRefreshPeriodMs, state);
  app::ScreenCastManager::Instance().OnViewOpened();
  RefreshCastFrame(state);
  return root;
}

}  // namespace lilygo_box::ui
