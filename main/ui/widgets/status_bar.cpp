/*
 * @Description: 系统时间、网络与电池状态栏显示实现
 */
#include "ui/widgets/status_bar.h"

#include <algorithm>
#include <cstdint>
#include <cstring>

#include "ui/resources/fonts/font_assets.h"
#include "ui/resources/fonts/icon_assets.h"
#include "ui/resources/images/image_assets.h"
#include "ui/theme/theme_provider.h"

namespace lilygo_box::ui {
namespace {

constexpr int kStatusBarHeight = 50;
constexpr int kStatusBarPadding = 40;
constexpr int kStatusBarIconGap = -10;
constexpr int kStatusBarBatteryPercentGap = 4;
constexpr int kStatusBarBatteryBoltOffsetX = -1;
constexpr int kStatusBarBatteryBoltOffsetY = 0;
constexpr int kStatusBarBatteryBoltControlSize = 32;
constexpr int kStatusBarBatteryBoltZoom = 139;
constexpr int kStatusBarBatteryFastBoltControlOffsetX = 7;
constexpr int kStatusBarBatteryFastBoltControlOffsetY = 6;
constexpr int kStatusBarBatteryBoltUpperOffsetX = 0;
constexpr int kStatusBarBatteryBoltUpperOffsetY = -3;
constexpr int kStatusBarBatteryBoltLowerOffsetX = -1;
constexpr int kStatusBarBatteryBoltLowerOffsetY = 3;
constexpr int kStatusBarBatteryFillMaxWidth = 32;
constexpr int kStatusBarBatteryFillHeight = 16;
constexpr int kStatusBarBatteryFillOffsetX = 5;
constexpr int kStatusBarBatteryFillOffsetY = 0;
constexpr int kStatusBarBatteryFillRadius = 2;
constexpr int kStatusBarBatteryLowThresholdPercent = 20;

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
 * @brief 获取 24 号 Google Sans 字体
 * @return 字体指针
 */
const lv_font_t* Font24() { return &lvgl_font_google_sans_flex_24; }

/**
 * @brief 获取 24 号 Material Symbols 字体
 * @return 字体指针
 */
const lv_font_t* MaterialFillIconFont22() {
  return &lvgl_font_material_symbols_22;
}

/**
 * @brief 获取 32 号 Material Symbols 字体
 * @return 字体指针
 */
const lv_font_t* MaterialFillIconFont32() {
  return &lvgl_font_material_symbols_32;
}

/**
 * @brief 获取键盘状态使用的 38 号 Weight 300 轮廓字体
 * @return 字体指针
 */
const lv_font_t* ConnectivityOutlineIconFont38() {
  return &lvgl_font_material_symbols_w300_38;
}

/**
 * @brief 获取 46 号 Weight 200 轮廓电池图标字体
 * @return 字体指针
 */
const lv_font_t* BatteryOutlineIconFont46() {
  return &lvgl_font_material_symbols_w200_46;
}

/**
 * @brief 根据 RSSI 计算 WiFi 信号等级
 * @param rssi 信号强度，单位为 dBm
 * @return 1 到 5 的信号等级
 */
int WifiSignalLevelForRssi(int rssi) {
  if (rssi >= -50) {
    return 5;
  }
  if (rssi >= -60) {
    return 4;
  }
  if (rssi >= -67) {
    return 3;
  }
  if (rssi >= -75) {
    return 2;
  }
  return 1;
}

/**
 * @brief 根据信号等级获取状态栏 WiFi 图标文本
 * @param level WiFi 信号等级
 * @return Material Symbols 图标文本
 */
const char* WifiIconForSignalLevel(int level) {
  switch (level) {
    case 5:
      return icon::kSignalWifi4Bar;
    case 4:
      return icon::kNetworkWifi;
    case 3:
      return icon::kNetworkWifi3Bar;
    case 2:
      return icon::kNetworkWifi2Bar;
    default:
      return icon::kNetworkWifi1Bar;
  }
}

/**
 * @brief 格式化状态栏电池百分比
 * @param percent 电池百分比，范围 0~100
 * @param buffer 输出缓冲区，至少 5 字节
 */
void FormatBatteryPercent(int percent, char* buffer) {
  if (percent >= 100) {
    buffer[0] = '1';
    buffer[1] = '0';
    buffer[2] = '0';
    buffer[3] = '%';
    buffer[4] = '\0';
    return;
  }

  if (percent >= 10) {
    buffer[0] = static_cast<char>('0' + percent / 10);
    buffer[1] = static_cast<char>('0' + percent % 10);
    buffer[2] = '%';
    buffer[3] = '\0';
    return;
  }

  buffer[0] = static_cast<char>('0' + percent);
  buffer[1] = '%';
  buffer[2] = '\0';
}

/**
 * @brief 创建状态栏文本标签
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
 * @brief 清除对象背景、边框和内边距
 * @param object LVGL 对象
 */
void MakeTransparent(lv_obj_t* object) {
  lv_obj_set_style_bg_opa(object, LV_OPA_TRANSP, LV_PART_MAIN);
  lv_obj_set_style_border_width(object, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(object, 0, LV_PART_MAIN);
}

/**
 * @brief 获取状态栏电池填充条颜色
 * @param percent 电池百分比
 * @param charging 是否正在充电
 * @param text_color 默认文字颜色
 * @return 填充条颜色
 */
uint32_t BatteryFillColor(int percent, bool charging, uint32_t text_color) {
  if (percent >= 0 && percent < kStatusBarBatteryLowThresholdPercent) {
    return theme::FixedColors().status_bar_battery_low;
  }
  if (charging) {
    return theme::FixedColors().status_bar_battery_charging;
  }
  return text_color;
}

/**
 * @brief 更新状态栏电池填充条
 * @param fill 填充条对象
 * @param shell 电池外壳对象
 * @param percent 电池百分比
 * @param color 填充条颜色
 */
void UpdateBatteryFill(
    lv_obj_t* fill, lv_obj_t* shell, int percent, uint32_t color) {
  if (fill == nullptr || shell == nullptr) {
    return;
  }

  const int clamped_percent = std::clamp(percent, 0, 100);
  if (clamped_percent <= 0) {
    lv_obj_add_flag(fill, LV_OBJ_FLAG_HIDDEN);
    return;
  }

  const int fill_width =
      std::max(1, kStatusBarBatteryFillMaxWidth * clamped_percent / 100);
  lv_obj_set_size(fill, fill_width, kStatusBarBatteryFillHeight);
  lv_obj_set_style_bg_color(fill, lv_color_hex(color), LV_PART_MAIN);
  lv_obj_clear_flag(fill, LV_OBJ_FLAG_HIDDEN);
  lv_obj_align_to(fill, shell, LV_ALIGN_LEFT_MID, kStatusBarBatteryFillOffsetX,
      kStatusBarBatteryFillOffsetY);
}

/**
 * @brief 将连接状态图标依次排列在电池图标左侧
 * @param keyboard_expansion 键盘扩展图标
 * @param app_connection 应用连接图标
 * @param wifi WiFi 图标
 * @param battery_management 电池图标
 */
void AlignConnectivityIcons(lv_obj_t* keyboard_expansion,
    lv_obj_t* app_connection, lv_obj_t* bluetooth, lv_obj_t* wifi,
    lv_obj_t* battery_management) {
  if (wifi == nullptr || battery_management == nullptr) {
    return;
  }
  lv_obj_align_to(
      wifi, battery_management, LV_ALIGN_OUT_LEFT_MID, kStatusBarIconGap, 0);
  if (keyboard_expansion != nullptr) {
    lv_obj_t* keyboard_anchor =
        lv_obj_has_flag(wifi, LV_OBJ_FLAG_HIDDEN) ? battery_management : wifi;
    lv_obj_align_to(keyboard_expansion, keyboard_anchor, LV_ALIGN_OUT_LEFT_MID,
        kStatusBarIconGap, 0);
  }
  if (app_connection != nullptr) {
    lv_obj_t* anchor = lv_obj_has_flag(wifi, LV_OBJ_FLAG_HIDDEN)
                           ? battery_management : wifi;
    if (keyboard_expansion != nullptr &&
        !lv_obj_has_flag(keyboard_expansion, LV_OBJ_FLAG_HIDDEN)) {
      anchor = keyboard_expansion;
    }
    lv_obj_align_to(app_connection, anchor, LV_ALIGN_OUT_LEFT_MID,
        kStatusBarIconGap, 0);
  }
  if (bluetooth != nullptr) {
    lv_obj_t* anchor = lv_obj_has_flag(wifi, LV_OBJ_FLAG_HIDDEN)
                           ? battery_management : wifi;
    if (keyboard_expansion != nullptr &&
        !lv_obj_has_flag(keyboard_expansion, LV_OBJ_FLAG_HIDDEN)) {
      anchor = keyboard_expansion;
    }
    if (app_connection != nullptr &&
        !lv_obj_has_flag(app_connection, LV_OBJ_FLAG_HIDDEN)) {
      anchor = app_connection;
    }
    lv_obj_align_to(bluetooth, anchor, LV_ALIGN_OUT_LEFT_MID,
        kStatusBarIconGap, 0);
  }
}

}  // namespace

bool StatusBar::Init(lv_obj_t* parent, int width) {
  if (parent == nullptr || width <= 0) {
    return false;
  }
  text_color_hex_ = theme::FixedColors().status_bar_text;

  object_ = lv_obj_create(parent);
  if (object_ == nullptr) {
    return false;
  }

  lv_obj_remove_flag(object_, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_remove_flag(object_, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_remove_flag(object_, LV_OBJ_FLAG_GESTURE_BUBBLE);
  MakeTransparent(object_);
  lv_obj_set_size(object_, width, kStatusBarHeight);
  lv_obj_align(object_, LV_ALIGN_TOP_MID, 0, 0);
  lv_obj_set_style_bg_color(object_,
      lv_color_hex(theme::FixedColors().status_bar_background), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(object_, LV_OPA_10, LV_PART_MAIN);
  lv_obj_set_style_radius(object_, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_hor(object_, kStatusBarPadding, LV_PART_MAIN);

  time_label_ =
      CreateLabel(object_, "09:15", lv_color_hex(text_color_hex_), Font24());
  if (time_label_ == nullptr) {
    lv_obj_delete(object_);
    object_ = nullptr;
    return false;
  }
  lv_obj_align(time_label_, LV_ALIGN_LEFT_MID, 0, 0);

  battery_management_percent_label_ =
      CreateLabel(object_, "--%", lv_color_hex(text_color_hex_), Font24());
  if (battery_management_percent_label_ == nullptr) {
    lv_obj_delete(object_);
    object_ = nullptr;
    return false;
  }
  lv_obj_align(battery_management_percent_label_, LV_ALIGN_RIGHT_MID, 0, 0);

  battery_management_label_ = CreateLabel(object_, icon::kBatteryAndroid0,
      lv_color_hex(text_color_hex_), BatteryOutlineIconFont46());
  if (battery_management_label_ == nullptr) {
    lv_obj_delete(object_);
    object_ = nullptr;
    return false;
  }
  lv_obj_align_to(battery_management_label_, battery_management_percent_label_,
      LV_ALIGN_OUT_LEFT_MID, -kStatusBarBatteryPercentGap, 0);

  battery_management_fill_ = lv_obj_create(object_);
  if (battery_management_fill_ == nullptr) {
    lv_obj_delete(object_);
    object_ = nullptr;
    return false;
  }
  lv_obj_remove_flag(battery_management_fill_, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_remove_flag(battery_management_fill_, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_size(battery_management_fill_, 1, kStatusBarBatteryFillHeight);
  lv_obj_set_style_bg_color(
      battery_management_fill_, lv_color_hex(text_color_hex_), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(battery_management_fill_, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_border_width(battery_management_fill_, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(battery_management_fill_, 0, LV_PART_MAIN);
  lv_obj_set_style_radius(
      battery_management_fill_, kStatusBarBatteryFillRadius, LV_PART_MAIN);
  lv_obj_add_flag(battery_management_fill_, LV_OBJ_FLAG_HIDDEN);
  lv_obj_align_to(battery_management_fill_, battery_management_label_,
      LV_ALIGN_LEFT_MID, kStatusBarBatteryFillOffsetX,
      kStatusBarBatteryFillOffsetY);
  lv_obj_move_to_index(
      battery_management_fill_, lv_obj_get_index(battery_management_label_));

  battery_management_bolt_control_ = lv_obj_create(object_);
  if (battery_management_bolt_control_ == nullptr) {
    lv_obj_delete(object_);
    object_ = nullptr;
    return false;
  }
  MakeTransparent(battery_management_bolt_control_);
  lv_obj_remove_flag(battery_management_bolt_control_, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_remove_flag(battery_management_bolt_control_, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_size(battery_management_bolt_control_,
      kStatusBarBatteryBoltControlSize, kStatusBarBatteryBoltControlSize);
  lv_obj_align_to(battery_management_bolt_control_, battery_management_label_,
      LV_ALIGN_CENTER, kStatusBarBatteryBoltOffsetX,
      kStatusBarBatteryBoltOffsetY);

  battery_management_bolt_label_ = CreateLabel(battery_management_bolt_control_,
      icon::kBolt, lv_color_hex(text_color_hex_), MaterialFillIconFont22());
  if (battery_management_bolt_label_ == nullptr) {
    lv_obj_delete(object_);
    object_ = nullptr;
    return false;
  }
  lv_obj_set_style_transform_zoom(
      battery_management_bolt_label_, LV_ZOOM_NONE, LV_PART_MAIN);
  lv_obj_align(battery_management_bolt_label_, LV_ALIGN_CENTER, 0, 0);
  lv_obj_add_flag(battery_management_bolt_label_, LV_OBJ_FLAG_HIDDEN);

  battery_management_fast_bolt_label_ = CreateLabel(
      battery_management_bolt_control_, icon::kBolt,
      lv_color_hex(text_color_hex_), MaterialFillIconFont32());
  if (battery_management_fast_bolt_label_ == nullptr) {
    lv_obj_delete(object_);
    object_ = nullptr;
    return false;
  }
  lv_obj_set_style_transform_zoom(battery_management_fast_bolt_label_,
      kStatusBarBatteryBoltZoom, LV_PART_MAIN);
  lv_obj_align(battery_management_fast_bolt_label_, LV_ALIGN_CENTER,
      kStatusBarBatteryBoltLowerOffsetX,
      kStatusBarBatteryBoltLowerOffsetY);
  lv_obj_add_flag(battery_management_fast_bolt_label_, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_flag(battery_management_bolt_control_, LV_OBJ_FLAG_HIDDEN);
  lv_obj_move_to_index(battery_management_bolt_control_, -1);

  wifi_label_ = CreateLabel(object_, icon::kSignalWifi4Bar,
      lv_color_hex(text_color_hex_), MaterialFillIconFont32());
  if (wifi_label_ == nullptr) {
    lv_obj_delete(object_);
    object_ = nullptr;
    return false;
  }
  lv_obj_add_flag(wifi_label_, LV_OBJ_FLAG_HIDDEN);

  keyboard_expansion_label_ = CreateLabel(object_, icon::kKeyboard,
      lv_color_hex(text_color_hex_), ConnectivityOutlineIconFont38());
  if (keyboard_expansion_label_ == nullptr) {
    lv_obj_delete(object_);
    object_ = nullptr;
    return false;
  }
  lv_obj_add_flag(keyboard_expansion_label_, LV_OBJ_FLAG_HIDDEN);
  app_connection_label_ = CreateLabel(object_, icon::kDevices,
      lv_color_hex(text_color_hex_), &lvgl_font_material_symbols_w300_34);
  if (app_connection_label_ == nullptr) {
    lv_obj_delete(object_);
    object_ = nullptr;
    return false;
  }
  lv_obj_add_flag(app_connection_label_, LV_OBJ_FLAG_HIDDEN);
  bluetooth_label_ = CreateLabel(object_, icon::kBluetooth,
      lv_color_hex(text_color_hex_), MaterialFillIconFont32());
  if (bluetooth_label_ == nullptr) {
    lv_obj_delete(object_);
    object_ = nullptr;
    return false;
  }
  lv_obj_add_flag(bluetooth_label_, LV_OBJ_FLAG_HIDDEN);
  AlignConnectivityIcons(
      keyboard_expansion_label_, app_connection_label_, bluetooth_label_,
      wifi_label_,
      battery_management_label_);

  return true;
}

void StatusBar::SetTimeText(const char* text) {
  if (time_label_ == nullptr || text == nullptr ||
      std::strncmp(time_text_, text, sizeof(time_text_)) == 0) {
    return;
  }

  std::strncpy(time_text_, text, sizeof(time_text_) - 1);
  time_text_[sizeof(time_text_) - 1] = '\0';
  lv_label_set_text(time_label_, time_text_);
}

void StatusBar::SetBatteryStatus(
    int percent, bool charging, bool fast_charging) {
  if (battery_management_label_ == nullptr ||
      battery_management_percent_label_ == nullptr) {
    return;
  }

  const int clamped_percent = std::clamp(percent, 0, 100);
  char percent_text[sizeof(battery_management_percent_text_)] = {};
  FormatBatteryPercent(clamped_percent, percent_text);
  const bool percent_changed =
      std::strncmp(battery_management_percent_text_, percent_text,
          sizeof(battery_management_percent_text_)) != 0;
  const bool charging_changed = battery_management_charging_ != charging;
  const bool fast_charging_changed =
      battery_management_fast_charging_ != fast_charging;
  battery_management_percent_ = clamped_percent;
  if (percent_changed) {
    std::strncpy(battery_management_percent_text_, percent_text,
        sizeof(battery_management_percent_text_) - 1);
    battery_management_percent_text_[sizeof(battery_management_percent_text_) -
                                     1] = '\0';
    lv_label_set_text(
        battery_management_percent_label_, battery_management_percent_text_);
  }
  if (charging_changed) {
    battery_management_charging_ = charging;
  }
  if (fast_charging_changed) {
    battery_management_fast_charging_ = fast_charging;
  }

  const uint32_t battery_color =
      BatteryFillColor(clamped_percent, charging, text_color_hex_);
  lv_obj_set_style_text_color(
      battery_management_label_, lv_color_hex(text_color_hex_), LV_PART_MAIN);
  if (battery_management_bolt_label_ != nullptr) {
    lv_obj_remove_flag(battery_management_bolt_label_, LV_OBJ_FLAG_HIDDEN);
    const bool show_fast_charge = fast_charging && charging;
    lv_obj_set_style_text_font(battery_management_bolt_label_,
        show_fast_charge ? MaterialFillIconFont32() : MaterialFillIconFont22(),
        LV_PART_MAIN);
    lv_obj_set_style_transform_zoom(battery_management_bolt_label_,
        show_fast_charge ? kStatusBarBatteryBoltZoom : LV_ZOOM_NONE,
        LV_PART_MAIN);
    lv_obj_align(battery_management_bolt_label_, LV_ALIGN_CENTER,
        show_fast_charge ? kStatusBarBatteryBoltUpperOffsetX : 0,
        show_fast_charge ? kStatusBarBatteryBoltUpperOffsetY : 0);
  }
  if (battery_management_fast_bolt_label_ != nullptr) {
    if (fast_charging && charging) {
      lv_obj_remove_flag(
          battery_management_fast_bolt_label_, LV_OBJ_FLAG_HIDDEN);
    } else {
      lv_obj_add_flag(
          battery_management_fast_bolt_label_, LV_OBJ_FLAG_HIDDEN);
    }
  }
  if (battery_management_bolt_control_ != nullptr) {
    if (charging) {
      lv_obj_remove_flag(battery_management_bolt_control_, LV_OBJ_FLAG_HIDDEN);
    } else {
      lv_obj_add_flag(battery_management_bolt_control_, LV_OBJ_FLAG_HIDDEN);
    }
  }

  lv_obj_align_to(battery_management_label_, battery_management_percent_label_,
      LV_ALIGN_OUT_LEFT_MID, -kStatusBarBatteryPercentGap, 0);
  if (battery_management_bolt_control_ != nullptr) {
    const bool show_fast_charge = fast_charging && charging;
    lv_obj_align_to(battery_management_bolt_control_,
        battery_management_label_, LV_ALIGN_CENTER,
        show_fast_charge ? kStatusBarBatteryFastBoltControlOffsetX
                         : kStatusBarBatteryBoltOffsetX,
        show_fast_charge ? kStatusBarBatteryFastBoltControlOffsetY
                         : kStatusBarBatteryBoltOffsetY);
    lv_obj_move_to_index(battery_management_bolt_control_, -1);
  }
  UpdateBatteryFill(battery_management_fill_, battery_management_label_,
      clamped_percent, battery_color);
  if (battery_management_fill_ != nullptr) {
    lv_obj_move_to_index(
        battery_management_fill_, lv_obj_get_index(battery_management_label_));
  }
  if (battery_management_label_ != nullptr) {
    lv_obj_move_to_index(battery_management_label_, -1);
  }
  if (battery_management_bolt_control_ != nullptr) {
    lv_obj_move_to_index(battery_management_bolt_control_, -1);
  }
  AlignConnectivityIcons(
      keyboard_expansion_label_, app_connection_label_, bluetooth_label_,
      wifi_label_, battery_management_label_);
}

void StatusBar::MoveToTop() {
  if (object_ != nullptr) {
    lv_obj_move_to_index(object_, -1);
  }
}

void StatusBar::SetWifiStatus(
    bool connected, int rssi, bool internet_unavailable) {
  if (wifi_label_ == nullptr) {
    return;
  }

  if (!connected) {
    wifi_connected_ = false;
    wifi_internet_unavailable_ = false;
    wifi_signal_level_ = -1;
    lv_obj_add_flag(wifi_label_, LV_OBJ_FLAG_HIDDEN);
    AlignConnectivityIcons(
        keyboard_expansion_label_, app_connection_label_, bluetooth_label_,
        wifi_label_, battery_management_label_);
    return;
  }

  const int signal_level = WifiSignalLevelForRssi(rssi);
  if (wifi_connected_ && wifi_signal_level_ == signal_level &&
      wifi_internet_unavailable_ == internet_unavailable) {
    return;
  }

  wifi_connected_ = true;
  wifi_internet_unavailable_ = internet_unavailable;
  wifi_signal_level_ = signal_level;
  lv_label_set_text(wifi_label_, internet_unavailable
                                     ? icon::kSignalWifiStatusbarNotConnected
                                     : WifiIconForSignalLevel(signal_level));
  lv_obj_remove_flag(wifi_label_, LV_OBJ_FLAG_HIDDEN);
  AlignConnectivityIcons(
      keyboard_expansion_label_, app_connection_label_, bluetooth_label_,
      wifi_label_,
      battery_management_label_);
}

void StatusBar::SetKeyboardExpansionConnected(bool connected) {
  if (keyboard_expansion_label_ == nullptr ||
      keyboard_expansion_connected_ == connected) {
    return;
  }

  keyboard_expansion_connected_ = connected;
  if (connected) {
    lv_obj_remove_flag(keyboard_expansion_label_, LV_OBJ_FLAG_HIDDEN);
  } else {
    lv_obj_add_flag(keyboard_expansion_label_, LV_OBJ_FLAG_HIDDEN);
  }
  AlignConnectivityIcons(
      keyboard_expansion_label_, app_connection_label_, bluetooth_label_,
      wifi_label_,
      battery_management_label_);
}

void StatusBar::SetAppConnected(bool connected) {
  if (app_connection_label_ == nullptr || app_connected_ == connected) return;
  app_connected_ = connected;
  if (connected) {
    lv_obj_remove_flag(app_connection_label_, LV_OBJ_FLAG_HIDDEN);
  } else {
    lv_obj_add_flag(app_connection_label_, LV_OBJ_FLAG_HIDDEN);
  }
  AlignConnectivityIcons(keyboard_expansion_label_, app_connection_label_,
      bluetooth_label_, wifi_label_, battery_management_label_);
}

void StatusBar::SetBluetoothActive(bool active) {
  if (bluetooth_label_ == nullptr || bluetooth_active_ == active) return;
  bluetooth_active_ = active;
  if (active) {
    lv_obj_remove_flag(bluetooth_label_, LV_OBJ_FLAG_HIDDEN);
  } else {
    lv_obj_add_flag(bluetooth_label_, LV_OBJ_FLAG_HIDDEN);
  }
  AlignConnectivityIcons(keyboard_expansion_label_, app_connection_label_,
      bluetooth_label_, wifi_label_, battery_management_label_);
}

void StatusBar::SetTextColor(lv_color_t color) {
  text_color_hex_ = lv_color_to_u32(color) & 0xFFFFFF;
  if (time_label_ != nullptr) {
    lv_obj_set_style_text_color(time_label_, color, LV_PART_MAIN);
  }
  if (wifi_label_ != nullptr) {
    lv_obj_set_style_text_color(wifi_label_, color, LV_PART_MAIN);
  }
  if (keyboard_expansion_label_ != nullptr) {
    lv_obj_set_style_text_color(keyboard_expansion_label_, color, LV_PART_MAIN);
  }
  if (app_connection_label_ != nullptr) {
    lv_obj_set_style_text_color(app_connection_label_, color, LV_PART_MAIN);
  }
  if (bluetooth_label_ != nullptr) {
    lv_obj_set_style_text_color(bluetooth_label_, color, LV_PART_MAIN);
  }
  if (battery_management_label_ != nullptr) {
    lv_obj_set_style_text_color(
        battery_management_label_, lv_color_hex(text_color_hex_), LV_PART_MAIN);
  }
  if (battery_management_fill_ != nullptr) {
    UpdateBatteryFill(battery_management_fill_, battery_management_label_,
        battery_management_percent_,
        BatteryFillColor(battery_management_percent_,
            battery_management_charging_, text_color_hex_));
  }
  if (battery_management_bolt_label_ != nullptr) {
    lv_obj_set_style_text_color(
        battery_management_bolt_label_, color, LV_PART_MAIN);
  }
  if (battery_management_fast_bolt_label_ != nullptr) {
    lv_obj_set_style_text_color(
        battery_management_fast_bolt_label_, color, LV_PART_MAIN);
  }
  if (battery_management_percent_label_ != nullptr) {
    lv_obj_set_style_text_color(
        battery_management_percent_label_, color, LV_PART_MAIN);
  }
}

void StatusBar::SetVisible(bool visible) {
  if (object_ == nullptr) {
    return;
  }

  if (visible) {
    lv_obj_remove_flag(object_, LV_OBJ_FLAG_HIDDEN);
    MoveToTop();
    return;
  }

  lv_obj_add_flag(object_, LV_OBJ_FLAG_HIDDEN);
}

}  // namespace lilygo_box::ui
