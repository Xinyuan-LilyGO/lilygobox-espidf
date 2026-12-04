/*
 * @Description: 编码器导航控件的焦点与编辑状态样式接口
 */
#pragma once

#include "lvgl.h"

namespace lilygo_box::ui::theme {
/**
 * @brief 为导航控件添加焦点与编辑状态样式
 * @param object 要设置样式的控件，必须非空
 * @note 仅在存在编码器组时调用，每个控件只添加一次
 */
void ApplyEncoderFocusStyle(lv_obj_t* object);

}  // 命名空间 lilygo_box::ui::theme
