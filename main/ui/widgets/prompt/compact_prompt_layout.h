/*
 * @Description: 紧凑提示控件的文字字体适配接口
 */
#pragma once

#include <algorithm>

#include "sdkconfig.h"
#include "ui/resources/fonts/font_assets.h"

namespace lilygo_box::ui {

#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
/**
 * @brief 为眼镜提示控件保留小字号字体，其他情况使用带中文回退的紧凑字体
 * @param font 原字体，为 nullptr 或行高超过 24 像素时使用紧凑字体
 * @return 原字体或静态紧凑字体的指针，返回值始终非空
 */
inline const lv_font_t* CompactPromptTextFont(const lv_font_t* font) {
  if (font != nullptr && lv_font_get_line_height(font) <= 24) return font;
  static const lv_font_t compact = [] {
    lv_font_t font = lvgl_font_google_sans_flex_24;
    font.fallback = &lvgl_font_noto_sans_sc_24;
    return font;
  }();
  return &compact;
}
#endif

}  // 命名空间 lilygo_box::ui
