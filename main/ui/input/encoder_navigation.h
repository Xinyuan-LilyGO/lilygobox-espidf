/*
 * @Description: 编码器导航范围、焦点控件与滚动区域接口
 */
#pragma once

#include <vector>

#include "lvgl.h"

namespace lilygo_box::ui {

/**
 * @brief 将对象标记为导航范围，按界面层级限制焦点，直到该范围隐藏或删除
 * @param owner 范围所属对象，为 nullptr 时忽略
 * @note USER_1 标记导航范围，USER_2 标记已设置焦点样式的控件，USER_3 标记仅接受
 *       指针输入的控件，USER_4 标记包含交互子控件且自身也可聚焦的控件；标记随对象销毁
 */
void RegisterEncoderNavigationScope(lv_obj_t* owner);

/**
 * @brief 显式注册可聚焦控件，保留其自身与交互子控件的导航入口
 * @param control 要标记的控件，为 nullptr 时忽略
 */
void RegisterEncoderNavigationControl(lv_obj_t* control);

/**
 * @brief 请求在同步导航组时聚焦指定控件，使新显示的控件也能获得焦点
 * @param control 要聚焦的控件，为 nullptr 时忽略；控件删除时自动取消请求
 * @param editing 聚焦后是否进入编辑模式，默认为 true
 */
void RequestEncoderNavigationFocus(lv_obj_t* control, bool editing = true);

/**
 * @brief 创建只读内容滚动区域，确认后旋转滚动，再次确认或返回可退出编辑模式
 * @param parent 滚动区域的父对象
 * @return 创建成功返回区域对象，失败返回 nullptr
 */
lv_obj_t* CreateEncoderNavigationScrollArea(lv_obj_t* parent);

class EncoderNavigation final {
 public:
  /**
   * @brief 按当前可见导航范围同步焦点组，并应用待处理的焦点请求
   * @param group 编码器导航组，为 nullptr 时忽略
   * @param root 查找导航范围的根对象，为 nullptr 时忽略
   * @return 重建导航组或应用焦点请求时返回 true，否则返回 false
   */
  bool Sync(lv_group_t* group, lv_obj_t* root);

  lv_obj_t* active_scope() const { return scope_; }

 private:
  lv_obj_t* scope_ = nullptr;
  std::vector<lv_obj_t*> controls_;
};

}  // 命名空间 lilygo_box::ui
