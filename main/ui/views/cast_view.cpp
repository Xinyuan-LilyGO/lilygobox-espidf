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
#include "hal/lvgl_port.h"
#include "hal/providers/storage_provider.h"
#include "ui/resources/fonts/font_assets.h"
#include "ui/resources/fonts/icon_assets.h"
#include "ui/theme/theme_provider.h"
#include "ui/views/app_view_layout.h"
#include "ui/widgets/prompt/prompt_status.h"

namespace lilygo_box::ui {
namespace {

constexpr uint32_t kCastRefreshPeriodMs = 5;
constexpr uint32_t kTouchMoveMinIntervalMs = 16;
constexpr uint32_t kTwoFingerScrollMinIntervalMs = 16;
constexpr uint32_t kTwoFingerPinchMinIntervalMs = 24;
constexpr uint32_t kTwoFingerTapMaxDurationMs = 400;
constexpr uint32_t kTwoFingerDropDebounceMs = 30;
constexpr float kTwoFingerTapMaxMovePx = 18.0f;
constexpr float kTwoFingerScrollStartPx = 16.0f;
constexpr float kTwoFingerPinchStartPx = 26.0f;
constexpr int32_t kEdgeSwipeExcludeMarginPx = 36;

enum class TwoFingerMode : uint8_t {
  kNone,
  kUndecided,
  kScroll,
  kPinch,
};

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
  bool lock_screen_paused = false;
  bool direct_bg_ready = false;
  uint16_t direct_width = 0;
  uint16_t direct_height = 0;

  bool touch_tracking = false;
  bool single_suppressed_until_release = false;
  float last_touch_x = -1.0f;
  float last_touch_y = -1.0f;
  uint32_t last_move_tick = 0;

  bool two_finger_active = false;
  TwoFingerMode two_finger_mode = TwoFingerMode::kNone;
  uint32_t tf_start_tick = 0;
  uint32_t tf_last_send_tick = 0;
  uint32_t tf_lost_tick = 0;
  bool tf_reanchor_on_return = false;
  float tf_start_cx = 0.0f;
  float tf_start_cy = 0.0f;
  float tf_start_dist = 0.0f;
  float tf_last_cx = 0.0f;
  float tf_last_cy = 0.0f;
  float tf_last_dist = 0.0f;
  float tf_max_move = 0.0f;
  float tf_max_ddist = 0.0f;
  float tf_pending_dx = 0.0f;
  float tf_pending_dy = 0.0f;
  float tf_pending_ddist = 0.0f;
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

void ResetTwoFingerState(CastViewState* state) {
  if (state == nullptr) return;
  state->two_finger_active = false;
  state->two_finger_mode = TwoFingerMode::kNone;
  state->tf_lost_tick = 0;
  state->tf_reanchor_on_return = false;
  state->tf_pending_dx = 0.0f;
  state->tf_pending_dy = 0.0f;
  state->tf_pending_ddist = 0.0f;
}

void SetMultiPointTouchEnabled(bool enabled) {
  lv_display_t* disp = lv_display_get_default();
  auto* lvgl_port = disp != nullptr
                        ? static_cast<hal::LvglPort*>(
                              lv_display_get_user_data(disp))
                        : nullptr;
  if (lvgl_port != nullptr) {
    lvgl_port->SetTouchReadMode(
        enabled ? hal::LvglPort::TouchReadMode::kMultiPoint
                : hal::LvglPort::TouchReadMode::kSinglePoint);
  }
}

void ApplyStreamingMode(CastViewState* state, bool streaming) {
  if (state == nullptr || state->streaming_ui == streaming) return;
  state->streaming_ui = streaming;
  SetMultiPointTouchEnabled(streaming);
  if (!streaming) {
    if (state->touch_tracking) {
      state->touch_tracking = false;
      app::ScreenCastManager::Instance().SendTouchEvent(
          "cancel", 0.0f, 0.0f);
    }
    state->single_suppressed_until_release = false;
    ResetTwoFingerState(state);
  }
  if (state->config.set_status_bar_visible) {
    state->config.set_status_bar_visible(!streaming);
  }
  if (streaming) {
    lv_obj_set_style_bg_color(state->container, lv_color_hex(0x000000),
        LV_PART_MAIN);
    SetVisible(state->idle_group, false);
    SetVisible(state->frame_image, true);
    state->direct_bg_ready = false;
    state->direct_width = 0;
    state->direct_height = 0;
  } else {
    lv_obj_set_style_bg_color(state->container,
        lv_color_hex(state->config.theme_provider != nullptr
                         ? state->config.theme_provider->colors().surface
                         : 0x121212),
        LV_PART_MAIN);
    SetVisible(state->frame_image, false);
    SetVisible(state->idle_group, true);
    state->direct_bg_ready = false;
    state->direct_width = 0;
    state->direct_height = 0;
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

  if (state->two_finger_active || state->single_suppressed_until_release) {
    if (state->touch_tracking) {
      state->touch_tracking = false;
      app::ScreenCastManager::Instance().SendTouchEvent("cancel", 0.0f, 0.0f);
    }
    return;
  }

  lv_indev_t* indev = lv_indev_active();
  if (indev == nullptr) return;
  lv_point_t pt = {};
  lv_indev_get_point(indev, &pt);

  const lv_event_code_t code = lv_event_get_code(event);
  if (code == LV_EVENT_PRESSED) {
    lv_display_t* disp = lv_display_get_default();
    auto* lvgl_port = disp != nullptr
                          ? static_cast<hal::LvglPort*>(
                                lv_display_get_user_data(disp))
                          : nullptr;
    if (lvgl_port != nullptr) {
      hal::TouchPoint raw_pts[2] = {};
      size_t count = 0;
      if (lvgl_port->ReadTouchPoints(raw_pts, 2, &count) && count >= 2) {
        // 双指同时落屏时直接交给多指手势处理，避免误发单指 down。
        state->single_suppressed_until_release = true;
        state->touch_tracking = false;
        return;
      }
    }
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

void UpdateMultiTouch(CastViewState* state) {
  if (state == nullptr || !state->streaming_ui || state->lock_screen_paused) {
    return;
  }
  lv_display_t* disp = lv_display_get_default();
  auto* lvgl_port = disp != nullptr
                        ? static_cast<hal::LvglPort*>(
                              lv_display_get_user_data(disp))
                        : nullptr;
  if (lvgl_port == nullptr) return;

  lv_area_t container_coords = {};
  lv_obj_get_coords(state->container, &container_coords);
  if (container_coords.x1 != 0 || container_coords.y1 != 0) {
    if (state->two_finger_active) {
      ResetTwoFingerState(state);
    }
    return;
  }

  hal::TouchPoint raw_pts[2] = {};
  size_t count = 0;
  lvgl_port->ReadTouchPoints(raw_pts, 2, &count);

  if (count == 0) {
    if (state->two_finger_active) {
      if (state->two_finger_mode == TwoFingerMode::kUndecided &&
          state->tf_max_move < kTwoFingerTapMaxMovePx &&
          state->tf_max_ddist < kTwoFingerPinchStartPx &&
          lv_tick_elaps(state->tf_start_tick) <= kTwoFingerTapMaxDurationMs) {
        const lv_point_t center_pt = {
            static_cast<int32_t>(std::lround(state->tf_start_cx)),
            static_cast<int32_t>(std::lround(state->tf_start_cy)),
        };
        float nx = 0.5f;
        float ny = 0.5f;
        MapPointToFrame(state, center_pt, &nx, &ny);
        app::ScreenCastManager::Instance().SendTouchEvent("rclick", nx, ny);
      }
      ResetTwoFingerState(state);
    }
    state->single_suppressed_until_release = false;
    return;
  }

  if (count < 2) {
    if (state->two_finger_active) {
      if (state->two_finger_mode == TwoFingerMode::kUndecided) {
        // 双指轻点抬手时两指通常间隔 10~40ms，先结束并判定右键，保持单指抑制直到全部抬起。
        if (state->tf_max_move < kTwoFingerTapMaxMovePx &&
            state->tf_max_ddist < kTwoFingerPinchStartPx &&
            lv_tick_elaps(state->tf_start_tick) <= kTwoFingerTapMaxDurationMs) {
          const lv_point_t center_pt = {
              static_cast<int32_t>(std::lround(state->tf_start_cx)),
              static_cast<int32_t>(std::lround(state->tf_start_cy)),
          };
          float nx = 0.5f;
          float ny = 0.5f;
          MapPointToFrame(state, center_pt, &nx, &ny);
          app::ScreenCastManager::Instance().SendTouchEvent("rclick", nx, ny);
        }
        ResetTwoFingerState(state);
      } else {
        // 滚轮/缩放期间允许 30ms 内单帧掉点防抖，超时后再结束当前手势。
        if (state->tf_lost_tick == 0) {
          state->tf_lost_tick = lv_tick_get();
          state->tf_reanchor_on_return = true;
        } else if (lv_tick_elaps(state->tf_lost_tick) >=
                   kTwoFingerDropDebounceMs) {
          ResetTwoFingerState(state);
        }
      }
    }
    return;
  }

  // count >= 2：转换原始面板坐标到当前 LVGL 旋转坐标系。
  lv_point_t p0 = {raw_pts[0].x, raw_pts[0].y};
  lv_point_t p1 = {raw_pts[1].x, raw_pts[1].y};
  lv_display_rotate_point(disp, &p0);
  lv_display_rotate_point(disp, &p1);

  const float cx = 0.5f * static_cast<float>(p0.x + p1.x);
  const float cy = 0.5f * static_cast<float>(p0.y + p1.y);
  const float dist = std::hypot(static_cast<float>(p1.x - p0.x),
                                static_cast<float>(p1.y - p0.y));

  if (!state->two_finger_active) {
    if (state->touch_tracking) {
      // 第二根手指落下时立即取消单指跟踪，防止误触发左键单击。
      state->touch_tracking = false;
      app::ScreenCastManager::Instance().SendTouchEvent("cancel", 0.0f, 0.0f);
    }
    state->single_suppressed_until_release = true;
    state->two_finger_active = true;
    state->two_finger_mode = TwoFingerMode::kUndecided;
    state->tf_start_tick = lv_tick_get();
    state->tf_last_send_tick = 0;
    state->tf_lost_tick = 0;
    state->tf_reanchor_on_return = false;
    state->tf_start_cx = state->tf_last_cx = cx;
    state->tf_start_cy = state->tf_last_cy = cy;
    state->tf_start_dist = state->tf_last_dist = dist;
    state->tf_max_move = 0.0f;
    state->tf_max_ddist = 0.0f;
    state->tf_pending_dx = 0.0f;
    state->tf_pending_dy = 0.0f;
    state->tf_pending_ddist = 0.0f;
    return;
  }

  state->tf_lost_tick = 0;
  if (state->tf_reanchor_on_return) {
    state->tf_reanchor_on_return = false;
    state->tf_last_cx = cx;
    state->tf_last_cy = cy;
    state->tf_last_dist = dist;
    return;
  }

  const float dcx = cx - state->tf_last_cx;
  const float dcy = cy - state->tf_last_cy;
  const float ddist = dist - state->tf_last_dist;
  state->tf_last_cx = cx;
  state->tf_last_cy = cy;
  state->tf_last_dist = dist;

  const float total_move =
      std::hypot(cx - state->tf_start_cx, cy - state->tf_start_cy);
  const float total_ddist = std::fabs(dist - state->tf_start_dist);
  state->tf_max_move = std::max(state->tf_max_move, total_move);
  state->tf_max_ddist = std::max(state->tf_max_ddist, total_ddist);

  if (state->two_finger_mode == TwoFingerMode::kUndecided) {
    if (total_ddist >= kTwoFingerPinchStartPx &&
        total_ddist > total_move * 1.15f) {
      state->two_finger_mode = TwoFingerMode::kPinch;
      state->tf_pending_ddist = dist - state->tf_start_dist;
    } else if (total_move >= kTwoFingerScrollStartPx &&
               total_move >= total_ddist * 0.9f) {
      state->two_finger_mode = TwoFingerMode::kScroll;
      state->tf_pending_dx = cx - state->tf_start_cx;
      state->tf_pending_dy = cy - state->tf_start_cy;
    } else {
      return;
    }
  }

  if (state->two_finger_mode == TwoFingerMode::kScroll) {
    state->tf_pending_dx += dcx;
    state->tf_pending_dy += dcy;
    if ((state->tf_last_send_tick == 0 ||
         lv_tick_elaps(state->tf_last_send_tick) >=
             kTwoFingerScrollMinIntervalMs) &&
        (std::fabs(state->tf_pending_dx) >= 2.0f ||
         std::fabs(state->tf_pending_dy) >= 2.0f)) {
      const float sx = std::clamp(state->tf_pending_dx / 300.0f, -1.0f, 1.0f);
      const float sy = std::clamp(state->tf_pending_dy / 300.0f, -1.0f, 1.0f);
      state->tf_pending_dx = 0.0f;
      state->tf_pending_dy = 0.0f;
      state->tf_last_send_tick = lv_tick_get();
      app::ScreenCastManager::Instance().SendTouchEvent("scroll", sx, sy);
    }
  } else if (state->two_finger_mode == TwoFingerMode::kPinch) {
    state->tf_pending_ddist += ddist;
    if ((state->tf_last_send_tick == 0 ||
         lv_tick_elaps(state->tf_last_send_tick) >=
             kTwoFingerPinchMinIntervalMs) &&
        std::fabs(state->tf_pending_ddist) >= 4.0f) {
      const float nd =
          std::clamp(state->tf_pending_ddist / 240.0f, -1.0f, 1.0f);
      state->tf_pending_ddist = 0.0f;
      state->tf_last_send_tick = lv_tick_get();
      app::ScreenCastManager::Instance().SendTouchEvent("pinch", nd, 0.0f);
    }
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
  UpdateMultiTouch(state);

  app::CastFrameView frame;
  if (!app::ScreenCastManager::Instance().LockLatestFrame(&frame)) return;
  if (frame.sequence != state->last_sequence && frame.pixels != nullptr &&
      frame.width > 0 && frame.height > 0) {
    lv_area_t container_coords = {};
    lv_obj_get_coords(state->container, &container_coords);
    const bool fullscreen_unobscured =
        !state->lock_screen_paused &&
        lv_obj_get_screen(state->container) == lv_screen_active() &&
        !lv_obj_has_flag(state->container, LV_OBJ_FLAG_HIDDEN) &&
        container_coords.x1 == 0 && container_coords.y1 == 0;

    bool used_direct = false;
    if (fullscreen_unobscured && state->direct_bg_ready &&
        state->direct_width == frame.width &&
        state->direct_height == frame.height) {
      lv_display_t* disp = lv_display_get_default();
      auto* lvgl_port = disp != nullptr
                            ? static_cast<hal::LvglPort*>(
                                  lv_display_get_user_data(disp))
                            : nullptr;
      if (lvgl_port != nullptr) {
        lv_area_t img_coords = {};
        lv_obj_get_coords(state->frame_image, &img_coords);
        const int pic_w = static_cast<int>(frame.stride / 2U);
        const int pic_h = static_cast<int>((frame.height + 15U) & ~15U);
        const auto res = lvgl_port->BlitDirectRgb565(
            frame.pixels, frame.data_size, pic_w, pic_h, frame.width,
            frame.height, img_coords.x1, img_coords.y1);
        if (res == hal::LvglPort::DirectBlitResult::kOk) {
          state->last_sequence = frame.sequence;
          used_direct = true;
        } else if (res == hal::LvglPort::DirectBlitResult::kBusy) {
          // 上一帧异步 MIPI DMA 尚未结束，保留 sequence 下个 5ms 周期再直刷，避免退回慢速软拷贝。
          used_direct = true;
        }
      }
    }

    if (!used_direct) {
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
      if (fullscreen_unobscured) {
        state->direct_bg_ready = true;
        state->direct_width = frame.width;
        state->direct_height = frame.height;
      }
    }
  }
  app::ScreenCastManager::Instance().UnlockLatestFrame();
}

void RefreshTimerCallback(lv_timer_t* timer) {
  RefreshCastFrame(static_cast<CastViewState*>(lv_timer_get_user_data(timer)));
}

void DeleteCallback(lv_event_t* event) {
  auto* state = static_cast<CastViewState*>(lv_event_get_user_data(event));
  if (state == nullptr) return;
  SetMultiPointTouchEnabled(false);
  if (state->refresh_timer != nullptr) {
    lv_timer_delete(state->refresh_timer);
    state->refresh_timer = nullptr;
  }
  if (state->config.set_lock_screen_visibility_callback) {
    state->config.set_lock_screen_visibility_callback({});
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
  if (config.set_lock_screen_visibility_callback) {
    config.set_lock_screen_visibility_callback([state](bool visible) {
      if (state == nullptr) return;
      state->lock_screen_paused = visible;
      if (!visible) {
        // 锁屏退出后先让 LVGL 重绘一次黑边和首帧，再恢复零拷贝直刷。
        state->direct_bg_ready = false;
        state->last_sequence = 0;
      }
    });
  }

  state->refresh_timer =
      lv_timer_create(RefreshTimerCallback, kCastRefreshPeriodMs, state);
  if (config.storage != nullptr) {
    // 进入 Cast 时确保空闲的 USB Host 已释放，归还 USB1 给有线投屏。
    config.storage->RequestStopUsbStorageIfIdle();
  }
  app::ScreenCastManager::Instance().OnViewOpened();
  RefreshCastFrame(state);
  return root;
}

}  // namespace lilygo_box::ui
