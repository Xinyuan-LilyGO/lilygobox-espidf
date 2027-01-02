/*
 * @Description: Cast 投屏接收应用视图
 */
#pragma once

#include "app/app_catalog.h"
#include "lvgl.h"
#include "ui/views/app_view_config.h"

namespace lilygo_box::ui {

lv_obj_t* CreateCastView(lv_obj_t* parent, const app::AppEntry& app_entry,
                         const AppViewConfig& config);

}  // namespace lilygo_box::ui
