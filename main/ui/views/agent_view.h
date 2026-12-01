/*
 * @Description: 智能体应用页面接口
 */
#pragma once

#include "app/app_catalog.h"
#include "ui/views/app_view_config.h"

namespace lilygo_box::ui {

/**
 * @brief 创建智能体聊天页面，显示桌面端历史和实时语音字幕
 * @param parent 非空的 LVGL 父对象
 * @param app_entry 提供默认页面标题的应用条目
 * @param config 页面宽高均至少为 240 像素，并提供主题和状态栏配置
 * @return 成功返回页面根对象；参数无效或页面状态分配失败时返回 nullptr
 */
lv_obj_t* CreateAgentView(lv_obj_t* parent, const app::AppEntry& app_entry,
                          const AppViewConfig& config);

}  // namespace lilygo_box::ui
