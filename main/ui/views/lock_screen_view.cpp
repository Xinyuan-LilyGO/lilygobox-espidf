/*
 * @Description: 锁屏时钟布局、拖动回弹与解锁动画实现
 */
#include "ui/views/lock_screen_view.h"

#include <algorithm>

#include "sdkconfig.h"
#include "ui/resources/fonts/font_assets.h"
#include "ui/input/encoder_navigation.h"
#include "ui/resources/fonts/icon_assets.h"
#include "ui/theme/theme_provider.h"
#include "ui/wallpaper.h"

namespace lilygo_box::ui {
namespace {

constexpr int kLockClockTop = 90;
constexpr int kLockHorizontalPadding = 10;
constexpr int kUnlockHintBottom = 46;
constexpr uint32_t kLockResetAnimationMs = 180;
constexpr uint32_t kLockUnlockAnimationMs = 220;

#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
const lv_font_t* HomeTimeFont() { return &lvgl_font_google_sans_flex_64; }
const lv_font_t* HomeDateFont() { return &lvgl_font_google_sans_flex_28; }
const lv_font_t* MaterialOutlineIconFont56() {
  return &lvgl_font_material_symbols_32;
}
#else
/**
 * @brief 获取锁屏时间字体
 * @return 字体指针
 */
const lv_font_t* HomeTimeFont() { return &lvgl_font_lineseedkr_rg_120; }

/**
 * @brief 获取锁屏日期字体
 * @return 字体指针
 */
const lv_font_t* HomeDateFont() { return &lvgl_font_lineseedkr_th_60; }

/**
 * @brief 获取 56 号 Material Symbols 字体
 * @return 字体指针
 */
const lv_font_t* MaterialOutlineIconFont56() {
  return &lvgl_font_material_symbols_56;
}
#endif

/**
 * @brief 设置文本对象的颜色和字体
 * @param object LVGL 对象
 * @param color 文本颜色
 * @param font 文本字体
 */
void SetTextStyle(lv_obj_t* object, lv_color_t color, const lv_font_t* font) {
  lv_obj_set_style_text_color(object, color, LV_PART_MAIN);
  lv_obj_set_style_text_font(object, font, LV_PART_MAIN);
}

/**
 * @brief 清除对象背景、边框和内边距
 * @param object LVGL 对象
 */
void MakeTransparent(lv_obj_t* object) {
  lv_obj_set_style_bg_opa(object, LV_OPA_TRANSP, LV_PART_MAIN);
  lv_obj_set_style_border_width(object, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(object, 0, LV_PART_MAIN);
}

/**
 * @brief 创建指定字体文本标签
 * @param parent 父对象
 * @param text 显示文本
 * @param color 文本颜色
 * @param font 文本字体
 * @return 创建成功返回对象指针，否则返回 nullptr
 */
lv_obj_t* CreateLabel(lv_obj_t* parent, const char* text, lv_color_t color,
    const lv_font_t* font) {
  lv_obj_t* label = lv_label_create(parent);
  if (label == nullptr) {
    return nullptr;
  }
  lv_label_set_text(label, text);
  SetTextStyle(label, color, font);
  return label;
}

/**
 * @brief 设置对象 Y 坐标动画回调
 * @param object LVGL 对象
 * @param value Y 坐标
 */
void SetObjectY(void* object, int32_t value) {
  lv_obj_set_y(static_cast<lv_obj_t*>(object), value);
}

/**
 * @brief 创建锁屏时间日期区域
 * @param parent 父对象
 * @param options 锁屏视图配置
 * @return 创建成功返回对象指针，否则返回 nullptr
 */
lv_obj_t* CreateClockGroup(
    lv_obj_t* parent, const LockScreenViewOptions& options) {
  lv_obj_t* group = lv_obj_create(parent);
  if (group == nullptr) {
    return nullptr;
  }
  lv_obj_remove_flag(group, LV_OBJ_FLAG_SCROLLABLE);
  MakeTransparent(group);
  lv_obj_set_size(
      group, options.screen_width - 2 * kLockHorizontalPadding, 282);
  lv_obj_align(group, LV_ALIGN_TOP_LEFT, kLockHorizontalPadding, kLockClockTop);
  if (options.encoder_navigation && options.screen_height <= 640) {
    lv_obj_set_y(group, 40);
  }

#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
  lv_obj_t* time_label = CreateLabel(group, options.time_text,
      lv_color_hex(theme::FixedColors().lock_screen_text), HomeTimeFont());
  if (time_label == nullptr) {
    lv_obj_delete(group);
    return nullptr;
  }
  lv_obj_set_size(time_label, 320, 68);
  lv_obj_set_style_text_opa(time_label, 245, LV_PART_MAIN);
  lv_obj_align(time_label, LV_ALIGN_TOP_LEFT, 0, 0);

  lv_obj_t* date_label = CreateLabel(group, options.date_text,
      lv_color_hex(theme::FixedColors().lock_screen_text), HomeDateFont());
  if (date_label == nullptr) {
    lv_obj_delete(group);
    return nullptr;
  }
  lv_obj_set_size(date_label, 320, 34);
  lv_obj_set_style_text_opa(date_label, 220, LV_PART_MAIN);
  lv_obj_align(date_label, LV_ALIGN_TOP_LEFT, 4, 70);

  lv_obj_t* week_label = CreateLabel(group, options.week_text,
      lv_color_hex(theme::FixedColors().lock_screen_text), HomeDateFont());
  if (week_label == nullptr) {
    lv_obj_delete(group);
    return nullptr;
  }
  lv_obj_set_size(week_label, 320, LV_SIZE_CONTENT);
  lv_obj_set_style_text_opa(week_label, 220, LV_PART_MAIN);
  lv_obj_align(week_label, LV_ALIGN_TOP_LEFT, 4, 106);
#else
  lv_obj_t* time_label = CreateLabel(group, options.time_text,
      lv_color_hex(theme::FixedColors().lock_screen_text), HomeTimeFont());
  if (time_label == nullptr) {
    lv_obj_delete(group);
    return nullptr;
  }
  lv_obj_set_size(time_label, 400, 110);
  lv_obj_set_style_text_opa(time_label, 245, LV_PART_MAIN);
  lv_obj_align(time_label, LV_ALIGN_TOP_LEFT, 0, 0);

  lv_obj_t* date_label = CreateLabel(group, options.date_text,
      lv_color_hex(theme::FixedColors().lock_screen_text), HomeDateFont());
  if (date_label == nullptr) {
    lv_obj_delete(group);
    return nullptr;
  }
  lv_obj_set_size(date_label, 400, 70);
  lv_obj_set_style_text_opa(date_label, 220, LV_PART_MAIN);
  lv_obj_align(date_label, LV_ALIGN_TOP_LEFT, 10, 110);

  lv_obj_t* week_label = CreateLabel(group, options.week_text,
      lv_color_hex(theme::FixedColors().lock_screen_text), HomeDateFont());
  if (week_label == nullptr) {
    lv_obj_delete(group);
    return nullptr;
  }
  lv_obj_set_size(week_label, 400, LV_SIZE_CONTENT);
  lv_obj_set_style_text_opa(week_label, 220, LV_PART_MAIN);
  lv_obj_align(week_label, LV_ALIGN_TOP_LEFT, 10, 172);
#endif
  return group;
}

/**
 * @brief 获取锁屏时间日期区域
 * @param lock_screen 锁屏页面对象
 * @return 找到返回对象指针，否则返回 nullptr
 */
lv_obj_t* LockClockGroup(lv_obj_t* lock_screen) {
  if (lock_screen == nullptr) {
    return nullptr;
  }

  const uint32_t child_count = lv_obj_get_child_count(lock_screen);
  for (uint32_t index = 0; index < child_count; ++index) {
    lv_obj_t* child = lv_obj_get_child(lock_screen, index);
    if (child != nullptr && lv_obj_get_child_count(child) >= 3) {
      return child;
    }
  }
  return nullptr;
}

}  // namespace

lv_obj_t* CreateLockScreenView(
    lv_obj_t* parent, const LockScreenViewOptions& options) {
  if (parent == nullptr) {
    return nullptr;
  }

  lv_obj_t* lock_screen = lv_obj_create(parent);
  if (lock_screen == nullptr) {
    return nullptr;
  }
  lv_obj_remove_flag(lock_screen, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(lock_screen, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
  lv_obj_set_size(lock_screen, options.screen_width, options.screen_height);
  lv_obj_align(lock_screen, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_border_width(lock_screen, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(lock_screen, 0, LV_PART_MAIN);

  CreateWallpaperObjects(
      lock_screen, options.screen_width, options.screen_height);

  if (CreateClockGroup(lock_screen, options) == nullptr) {
    lv_obj_delete(lock_screen);
    return nullptr;
  }

  lv_obj_t* arrow = CreateLabel(lock_screen, icon::kKeyboardArrowUp,
      lv_color_hex(theme::FixedColors().lock_screen_text),
      MaterialOutlineIconFont56());
  if (arrow == nullptr) {
    lv_obj_delete(lock_screen);
    return nullptr;
  }
  lv_obj_set_style_text_opa(arrow, 230, LV_PART_MAIN);
  lv_obj_align(arrow, LV_ALIGN_BOTTOM_MID, 0, -kUnlockHintBottom);
  RegisterEncoderNavigationScope(lock_screen);
  if (options.encoder_navigation) {
    RegisterEncoderNavigationControl(arrow);
    lv_obj_add_flag(arrow, LV_OBJ_FLAG_USER_2);
    lv_obj_add_event_cb(
        arrow,
        [](lv_event_t* event) {
          const uint32_t key = lv_event_get_key(event);
          if (key == LV_KEY_LEFT || key == LV_KEY_RIGHT ||
              key == LV_KEY_UP || key == LV_KEY_DOWN) {
            auto* lock = static_cast<lv_obj_t*>(lv_event_get_user_data(event));
            if (lock != nullptr && lv_obj_get_y(lock) == 0) {
              lv_obj_send_event(lock, LV_EVENT_READY, nullptr);
            }
          }
        },
        LV_EVENT_KEY, lock_screen);
  }

  lv_obj_move_to_index(lock_screen, -1);
  return lock_screen;
}

void UpdateLockScreenViewClock(lv_obj_t* lock_screen, const char* time_text,
    const char* date_text, const char* week_text) {
  lv_obj_t* group = LockClockGroup(lock_screen);
  if (group == nullptr || lv_obj_get_child_count(group) < 3) {
    return;
  }

  lv_label_set_text(lv_obj_get_child(group, 0), time_text);
  lv_label_set_text(lv_obj_get_child(group, 1), date_text);
  lv_label_set_text(lv_obj_get_child(group, 2), week_text);
}

void SetLockScreenDragOffset(lv_obj_t* lock_screen, int offset) {
  if (lock_screen == nullptr) {
    return;
  }

  const int clamped_offset = std::min(offset, 0);
  lv_anim_delete(lock_screen, SetObjectY);
  lv_obj_set_y(lock_screen, clamped_offset);
}

void StartLockScreenResetAnimation(lv_obj_t* lock_screen) {
  if (lock_screen == nullptr) {
    return;
  }

  lv_anim_t position_animation;
  lv_anim_init(&position_animation);
  lv_anim_set_var(&position_animation, lock_screen);
  lv_anim_set_values(&position_animation, lv_obj_get_y(lock_screen), 0);
  lv_anim_set_duration(&position_animation, kLockResetAnimationMs);
  lv_anim_set_path_cb(&position_animation, lv_anim_path_ease_out);
  lv_anim_set_exec_cb(&position_animation, SetObjectY);
  lv_anim_start(&position_animation);
}

void StartLockScreenUnlockAnimation(lv_obj_t* lock_screen) {
  if (lock_screen == nullptr) {
    return;
  }

  lv_anim_t position_animation;
  lv_anim_init(&position_animation);
  lv_anim_set_var(&position_animation, lock_screen);
  lv_anim_set_values(&position_animation, lv_obj_get_y(lock_screen),
      -lv_obj_get_height(lock_screen));
  lv_anim_set_duration(&position_animation, kLockUnlockAnimationMs);
  lv_anim_set_path_cb(&position_animation, lv_anim_path_ease_out);
  lv_anim_set_exec_cb(&position_animation, SetObjectY);
  lv_anim_start(&position_animation);
}

}  // namespace lilygo_box::ui
