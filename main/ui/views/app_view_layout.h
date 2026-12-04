/*
 * @Description: 眼镜应用紧凑布局与编码器导航能力判断
 */
#pragma once

#include "hal/lvgl_port.h"
#include "sdkconfig.h"
#include "ui/resources/fonts/font_assets.h"
#include "ui/views/app_view_config.h"
#include "ui/widgets/prompt/prompt_status.h"

namespace lilygo_box::ui {

/**
 * @brief 判断是否使用眼镜紧凑布局，屏幕旋转重建后沿用同一策略
 * @param config 当前视图尺寸与硬件配置
 * @return 眼镜板型且宽高均不超过 640 像素时返回 true，其他板型沿用触摸布局
 */
inline bool UseCompactAppLayout(const AppViewConfig& config) {
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
  return config.width <= 640 && config.height <= 640;
#else
  (void)config;
  return false;
#endif
}

/**
 * @brief 判断当前视图的显示端口是否已创建编码器导航组
 * @param config 当前视图的显示端口配置
 * @return 显示端口与编码器导航组均存在时返回 true
 */
inline bool HasEncoderNavigation(const AppViewConfig& config) {
  return config.lvgl_port != nullptr &&
         config.lvgl_port->encoder_group() != nullptr;
}

/**
 * @brief 在使用眼镜紧凑布局时调整状态提示的尺寸和内容位置
 * @param view 当前视图尺寸与硬件配置
 * @param prompt 要调整的提示配置；未使用紧凑布局时保持原值
 */
inline void CompactAppPrompt(const AppViewConfig& view, PromptStatusConfig& prompt) {
  if (!UseCompactAppLayout(view)) return;
  prompt.height = 228;
  prompt.icon_background_size = 48;
  prompt.icon_font = &lvgl_font_material_symbols_32;
  prompt.spinner_size = 48;
  prompt.title_top = 56;
  prompt.message_top = 96;
  prompt.button_top = 164;
  prompt.button_height = 56;
}

}  // 命名空间 lilygo_box::ui
