/*
 * @Description: 设置页面公共布局、嵌套导航和通用设置控件。
 */
#pragma once

#include <cstdint>

#include "lvgl.h"
#include "ui/views/settings/settings_view_internal.h"

namespace lilygo_box::ui {

constexpr int kBasicBodyTop = kDetailBodyTop;
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
constexpr int kBasicSidePadding = 20;
constexpr int kBasicRowHeight = 56;
constexpr int kBasicSwitchRowWithSubtitleHeight = 76;
constexpr int kBasicSectionHeight = 36;
constexpr int kBasicSwitchWidth = 60;
constexpr int kBasicSwitchHeight = 34;
#else
constexpr int kBasicSidePadding = 34;
constexpr int kBasicRowHeight = 86;
constexpr int kBasicSwitchRowWithSubtitleHeight = 120;
constexpr int kBasicSectionHeight = 54;
constexpr int kBasicSwitchWidth = 78;
constexpr int kBasicSwitchHeight = 44;
#endif

#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
constexpr int kBasicSliderHeight = 82;
constexpr int kBasicGroupGap = 16;
#else
constexpr int kBasicSliderHeight = 118;
constexpr int kBasicGroupGap = 32;
#endif

using SettingsContentBuilder = bool (*)(lv_obj_t*, SettingsViewState*);

/**
 * @brief 创建设置页共用的紧凑文字确认框配置
 * @param settings 设置页状态
 * @return 与 WLAN 风格一致的公共提示框配置
 */
PromptDialogConfig MakeSettingsTextPromptConfig(
    const SettingsViewState* settings);

/**
 * @brief 创建凭证管理操作按钮，沿用 WLAN 按钮尺寸和按压动效
 * @param parent 凭证行
 * @param connected 当前是否已连接
 * @return 按钮对象，失败返回 nullptr
 */
lv_obj_t* CreateCredentialActionButton(lv_obj_t* parent, bool connected);

/**
 * @brief 同步凭证操作，已连接时显示蓝色断开按钮，否则显示红色删除按钮
 * @param button 凭证操作按钮
 * @param connected 当前是否已连接
 */
void UpdateCredentialActionButton(lv_obj_t* button, bool connected);

/**
 * @brief 读取当前设备名称，未设置时返回默认名称
 * @return 设备名称文本
 */
const char* ReadBasicDeviceName();

/**
 * @brief 打开普通设置详情页
 * @param state 设置页状态
 * @param title 页面标题
 * @param builder 内容构建函数
 * @return 打开成功返回 true，否则返回 false
 */
bool ShowBasicPage(SettingsViewState* state, const char* title,
    SettingsContentBuilder builder);

/**
 * @brief 打开普通设置二级详情页
 * @param state 设置页状态
 * @param title 页面标题
 * @param builder 内容构建函数
 * @return 打开成功返回 true，否则返回 false
 */
bool ShowNestedPage(SettingsViewState* state, const char* title,
    SettingsContentBuilder builder);

/**
 * @brief 在现有设置页内打开独立子页，沿用公共顶栏、返回手势和滑动动画
 * @param parent 所属设置页面，销毁父页时同时释放子页
 * @param state 设置页状态
 * @param title 子页标题
 * @param builder 内容构建函数
 * @return 打开成功返回 true
 */
bool ShowSettingsChildPage(lv_obj_t* parent, SettingsViewState* state,
    const char* title, SettingsContentBuilder builder);

/**
 * @brief 创建分组标题文本
 * @param parent 父对象
 * @param text 标题文本
 * @param y 顶部坐标
 * @param width 页面宽度
 * @return 创建成功返回 true，否则返回 false
 */
bool CreateSectionLabel(lv_obj_t* parent, const char* text, int y, int width);

/**
 * @brief 创建普通设置页分割线
 * @param parent 父对象
 * @param y 顶部坐标
 * @param width 页面宽度
 * @return 创建成功返回 true，否则返回 false
 */
bool CreateBasicDivider(lv_obj_t* parent, int y, int width);

/**
 * @brief 创建带右箭头的普通设置行
 * @param parent 父对象
 * @param title 标题文本
 * @param value 右侧文本
 * @param y 顶部坐标
 * @param width 页面宽度
 * @param callback 点击回调
 * @param state 设置页状态
 * @param subtitle 可选二级说明，非空时使用双行设置项布局
 * @return 创建成功返回 true，否则返回 false
 */
bool CreateArrowRow(lv_obj_t* parent, const char* title, const char* value,
    int y, int width, lv_event_cb_t callback, SettingsViewState* state,
    const char* subtitle = nullptr);

/**
 * @brief 创建不带右箭头的立即操作设置行
 * @param parent 父对象
 * @param title 标题文本
 * @param y 顶部坐标
 * @param width 页面宽度
 * @param callback 点击回调
 * @param state 设置页状态
 * @return 创建成功返回 true，否则返回 false
 */
bool CreateActionRow(lv_obj_t* parent, const char* title, int y, int width,
    lv_event_cb_t callback, SettingsViewState* state);

/**
 * @brief 创建普通设置开关行
 * @param parent 父对象
 * @param title 标题文本
 * @param y 顶部坐标
 * @param width 页面宽度
 * @param checked 当前是否选中
 * @param callback 开关变化回调
 * @param state 设置页状态
 * @param wrap_title 标题是否在开关左侧的可用宽度内换行
 * @param switch_output 可选返回创建的开关对象
 * @param subtitle 可选二级说明文字，显示在标题下方
 * @return 创建成功返回 true，否则返回 false
 */
bool CreateSwitchRow(lv_obj_t* parent, const char* title, int y, int width,
    bool checked, lv_event_cb_t callback, SettingsViewState* state,
    bool wrap_title = false, lv_obj_t** switch_output = nullptr,
    const char* subtitle = nullptr);

/**
 * @brief 应用设置页开关的当前主题颜色
 * @param switch_object 开关对象
 */
void ApplySettingsSwitchTheme(lv_obj_t* switch_object);

/**
 * @brief 创建带图标的滑动条设置行
 * @param parent 父对象
 * @param icon_text Material Symbols 图标文本
 * @param title 标题文本
 * @param value 当前百分比
 * @param y 顶部坐标
 * @param width 页面宽度
 * @param callback 滑动条变化回调
 * @param state 设置页状态
 * @return 创建成功返回 true，否则返回 false
 */
bool CreateSliderRow(lv_obj_t* parent, const char* icon_text, const char* title,
    int value, int y, int width, lv_event_cb_t callback,
    SettingsViewState* state);

/**
 * @brief 设置页文本输入框样式
 * @param text_area 文本输入框对象
 * @param font 输入文本字体
 * @param height 输入框高度
 */
void ApplySettingsTextAreaStyle(
    lv_obj_t* text_area, const lv_font_t* font, int height);

/**
 * @brief 从滑动条事件读取当前百分比
 * @param event LVGL 事件对象
 * @return 当前滑动条百分比
 */
int SliderPercentFromEvent(lv_event_t* event);

/**
 * @brief 保存控件引用，控件删除时自动清空，避免远程刷新访问已销毁对象
 * @param object 控件对象
 * @param output 设置状态中的引用地址
 */
void BindSettingsObject(lv_obj_t* object, lv_obj_t** output);

/**
 * @brief 保留滑动条布局和数值，统一淡化并禁用控件
 * @param controls 滑动条及标题的容器
 * @param slider 滑动条对象
 * @param enabled 是否允许操作
 */
void SetSettingsSliderControlsEnabled(lv_obj_t* controls, lv_obj_t* slider,
                                      bool enabled);

}  // namespace lilygo_box::ui
