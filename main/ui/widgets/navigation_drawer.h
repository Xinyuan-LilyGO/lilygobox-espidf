/*
 * @Description: 公共导航抽屉控件
 */
#pragma once

#include <cstdint>

#include "lvgl.h"
#include "sdkconfig.h"
#include "ui/theme/theme_provider.h"

namespace lilygo_box::ui {

#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
constexpr int kNavigationDrawerItemHeight = 56;
constexpr int kNavigationDrawerTitleTop = 44;
constexpr int kNavigationDrawerContentTop = 88;
#else
constexpr int kNavigationDrawerItemHeight = 96;

// 侧边栏标题顶部位置，避开系统状态栏。
constexpr int kNavigationDrawerTitleTop = 70;

// 侧边栏首项顶部位置，与标题保持统一间距。
constexpr int kNavigationDrawerContentTop = 132;
#endif

// 导航抽屉尺寸、颜色、文本和字体配置。
struct NavigationDrawerConfig {
  int screen_width = 0;
  int screen_height = 0;
  int width_percent = 78;
  int animation_ms = 220;
  uint32_t background_color = theme::ActiveThemeColors().surface;
  uint32_t scrim_color = theme::FixedColors().scrim;
  uint32_t primary_text_color = theme::ActiveThemeColors().on_surface;
  uint32_t icon_color = theme::ActiveThemeColors().on_surface_variant;
  uint32_t pressed_color = theme::ActiveThemeColors().state_layer;
  uint32_t divider_color = theme::ActiveThemeColors().outline_variant;
  const char* title = nullptr;
  const lv_font_t* title_font = nullptr;
  const lv_font_t* item_font = nullptr;
  const lv_font_t* icon_font = nullptr;
};

// 导航抽屉运行期间的对象状态。
struct NavigationDrawerState {
  lv_obj_t* overlay = nullptr;
  lv_obj_t* panel = nullptr;
  int panel_width = 0;
  NavigationDrawerConfig config = {};
};

/**
 * @brief 创建应用侧边栏的统一字体和主题配置
 * @param width 屏幕宽度，单位为像素
 * @param height 屏幕高度，单位为像素
 * @param title 侧边栏标题，需在侧边栏存续期间保持有效
 * @return 使用当前主题及标准字号的侧边栏配置
 */
NavigationDrawerConfig MakeNavigationDrawerConfig(
    int width, int height, const char* title);

/**
 * @brief 创建位于屏幕外的导航抽屉
 * @param parent 父对象
 * @param state 导航抽屉状态
 * @param config 导航抽屉配置
 * @return 创建成功返回抽屉内容面板，否则返回 nullptr
 */
lv_obj_t* OpenNavigationDrawer(lv_obj_t* parent, NavigationDrawerState* state,
    const NavigationDrawerConfig& config);

/**
 * @brief 完成抽屉布局并播放进入动画
 * @param state 导航抽屉状态
 * @return 动画启动成功返回 true，否则返回 false
 */
bool PresentNavigationDrawer(NavigationDrawerState* state);

/**
 * @brief 播放退出动画并关闭导航抽屉
 * @param state 导航抽屉状态
 */
void CloseNavigationDrawer(NavigationDrawerState* state);

/**
 * @brief 判断导航抽屉当前是否打开
 * @param state 导航抽屉状态
 * @return 已打开返回 true，否则返回 false
 */
bool IsNavigationDrawerOpen(const NavigationDrawerState* state);

/**
 * @brief 获取导航抽屉面板宽度
 * @param state 导航抽屉状态
 * @return 抽屉面板宽度
 */
int NavigationDrawerWidth(const NavigationDrawerState* state);

/**
 * @brief 在已打开的抽屉中创建标准操作行
 * @param state 导航抽屉状态
 * @param symbol 图标字符
 * @param text 标题文本
 * @param y 顶部坐标
 * @param callback 点击回调
 * @param callback_context 点击回调上下文
 * @return 创建成功返回操作行，否则返回 nullptr
 */
lv_obj_t* CreateNavigationDrawerItem(NavigationDrawerState* state,
    const char* symbol, const char* text, int y, lv_event_cb_t callback,
    void* callback_context);

/**
 * @brief 更新标准侧边栏操作行的标题
 * @param item CreateNavigationDrawerItem 创建的操作行
 * @param text 新的标题文本
 * @return 操作行及标题存在时返回 true，否则返回 false
 */
bool SetNavigationDrawerItemText(lv_obj_t* item, const char* text);

/**
 * @brief 在已打开的抽屉中创建全宽分隔线
 * @param state 导航抽屉状态
 * @param y 顶部坐标
 * @return 创建成功返回分隔线，否则返回 nullptr
 */
lv_obj_t* CreateNavigationDrawerDivider(NavigationDrawerState* state, int y);

}  // namespace lilygo_box::ui
