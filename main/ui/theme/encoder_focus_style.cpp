/*
 * @Description: 编码器导航焦点框与编辑状态样式实现
 */
#include "ui/theme/encoder_focus_style.h"

namespace lilygo_box::ui::theme {
namespace {

void DrawFocusBox(lv_event_t* event) {
  auto* object = lv_event_get_target_obj(event);
  if (!lv_obj_has_state(object, LV_STATE_FOCUSED) &&
      !lv_obj_has_state(object, LV_STATE_FOCUS_KEY))
    return;
  lv_area_t area;
  lv_obj_get_coords(object, &area);
  // 在子控件绘制后于控件内部绘制双层实线框，避免全宽设置行的左右边缘被滚动列表裁切，
  // 同时避免模糊效果或边框内边距改变布局。
  lv_area_increase(&area, -1, -1);
  lv_draw_rect_dsc_t frame;
  lv_draw_rect_dsc_init(&frame);
  frame.bg_opa = LV_OPA_TRANSP;
  frame.radius = 6;
  frame.border_width = 5;
  frame.border_color = lv_color_hex(0x000000);
  lv_draw_rect(lv_event_get_layer(event), &frame, &area);
  lv_area_increase(&area, -1, -1);
  frame.radius = 5;
  frame.border_width = 3;
  frame.border_color = lv_obj_get_style_outline_color(object, LV_PART_MAIN);
  lv_draw_rect(lv_event_get_layer(event), &frame, &area);
}

}  // 匿名命名空间

void ApplyEncoderFocusStyle(lv_obj_t* object) {
  static lv_style_t focused;
  static lv_style_t edited;
  static bool initialized = false;
  if (!initialized) {
    lv_style_init(&focused);
    lv_style_set_outline_width(&focused, 3);
    lv_style_set_outline_color(&focused, lv_color_hex(0xFFFFFF));
    // DrawFocusBox 在控件内部绘制焦点框，不依赖控件圆角。
    lv_style_set_outline_opa(&focused, LV_OPA_TRANSP);
    lv_style_set_anim_duration(&focused, 0);
    lv_style_init(&edited);
    lv_style_set_outline_color(&edited, lv_color_hex(0xFFD54F));
    lv_style_set_outline_width(&edited, 4);
    initialized = true;
  }
  lv_obj_add_style(object, &focused, LV_STATE_FOCUSED);
  lv_obj_add_style(object, &focused, LV_STATE_FOCUS_KEY);
  lv_obj_add_style(object, &edited, LV_STATE_FOCUSED | LV_STATE_EDITED);
  lv_obj_add_event_cb(object, DrawFocusBox, LV_EVENT_DRAW_POST, nullptr);
}

}  // 命名空间 lilygo_box::ui::theme
