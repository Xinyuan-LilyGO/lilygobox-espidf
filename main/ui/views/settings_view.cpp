/*
 * @Description: Settings main list view
 */
#include "ui/views/settings_view.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>

#include "app/settings_catalog.h"
#include "app/storage/display_storage.h"
#include "app/storage/haptic_storage.h"
#include "app/storage/input_method_storage.h"
#include "app/storage/keyboard_expansion_storage.h"
#include "app/storage/otg_storage.h"
#include "app/storage/sound_storage.h"
#include "app/wifi_manager.h"
#include "base/memory.h"
#include "hal/providers/wifi_provider.h"
#include "ui/haptic_feedback.h"
#include "ui/input/press_cancel.h"
#include "ui/input/encoder_navigation.h"
#include "ui/resources/fonts/icon_assets.h"
#include "ui/views/settings/settings_view_internal.h"

namespace lilygo_box::ui {
// 设置入口图标样式。
struct SettingsIconStyle {
  const char* symbol = nullptr;
  uint32_t color = 0x3F82F6;
};

/**
 * @brief 解析设置入口图标样式
 * @param icon_type 设置入口图标类型
 * @return 图标样式
 */
SettingsIconStyle ResolveSettingsIconStyle(app::SettingsIcon icon_type) {
  switch (icon_type) {
    case app::SettingsIcon::kInfo:
      return {.symbol = icon::kInfo, .color = 0x8790B0};
    case app::SettingsIcon::kWifi:
      return {.symbol = icon::kSignalWifi4Bar, .color = 0x3F82F6};
    case app::SettingsIcon::kBluetooth:
      return {.symbol = icon::kBluetooth, .color = 0x3E7FF1};
    case app::SettingsIcon::kCellTower:
      return {.symbol = icon::kCellTower, .color = 0x59C96B};
    case app::SettingsIcon::kLink:
      return {.symbol = icon::kLink, .color = 0x8790B0};
    case app::SettingsIcon::kAppList:
      return {.symbol = icon::kAppList, .color = 0xF2F2F2};
    case app::SettingsIcon::kAntenna:
      return {.symbol = icon::kSettingsInputAntenna, .color = 0x347BF2};
    case app::SettingsIcon::kHome:
      return {.symbol = icon::kHome, .color = 0x55C76C};
    case app::SettingsIcon::kFile:
      return {.symbol = icon::kFile, .color = 0x8890AF};
    case app::SettingsIcon::kImage:
      return {.symbol = icon::kImage, .color = 0x347DF5};
    case app::SettingsIcon::kSunny:
      return {.symbol = icon::kSunny, .color = 0xF4C95D};
    case app::SettingsIcon::kFolder:
      return {.symbol = icon::kFolder, .color = 0xF05B34};
    case app::SettingsIcon::kLock:
      return {.symbol = icon::kLock, .color = 0xF05B34};
    case app::SettingsIcon::kWarning:
      return {.symbol = icon::kWarning, .color = 0x3F82F6};
    case app::SettingsIcon::kVolumeUp:
      return {.symbol = icon::kVolumeUp, .color = 0xB9A0F6};
    case app::SettingsIcon::kBattery:
      return {.symbol = icon::kBatteryAndroidFull, .color = 0x55C76C};
    case app::SettingsIcon::kSettings:
      return {.symbol = icon::kSettings, .color = 0x8790B0};
  }
  return {.symbol = icon::kInfo, .color = 0x8790B0};
}

/**
 * @brief 创建设置项图标背景
 * @param parent 父对象
 * @param item 设置项
 * @return 创建成功返回对象指针，否则返回 nullptr
 */
lv_obj_t* CreateIconBox(lv_obj_t* parent, const app::SettingsEntry& item) {
  const SettingsIconStyle icon_style = ResolveSettingsIconStyle(item.icon);
  lv_obj_t* box = lv_obj_create(parent);
  if (box == nullptr) {
    return nullptr;
  }

  lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_remove_flag(box, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_size(box, kIconBoxSize, kIconBoxSize);
  lv_obj_set_style_radius(box, kIconBoxRadius, LV_PART_MAIN);
  lv_obj_set_style_bg_color(box, lv_color_hex(icon_style.color), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(box, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_border_width(box, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(box, 0, LV_PART_MAIN);

  lv_obj_t* icon = CreateLabel(
      box, icon_style.symbol, lv_color_hex(0xFFFFFF), MaterialIconFont32());
  if (icon == nullptr) {
    lv_obj_delete(box);
    return nullptr;
  }
  lv_obj_center(icon);
  return box;
}

/**
 * @brief 处理设置页释放事件
 * @param event LVGL 事件对象
 */
void SettingsViewDeleteEventCallback(lv_event_t* event) {
  if (lv_event_get_code(event) != LV_EVENT_DELETE) {
    return;
  }

  auto* state = static_cast<SettingsViewState*>(lv_event_get_user_data(event));
  if (state != nullptr && state->wifi_refresh_timer != nullptr) {
    lv_timer_delete(state->wifi_refresh_timer);
    state->wifi_refresh_timer = nullptr;
  }
  if (state != nullptr && state->otg_refresh_timer != nullptr) {
    lv_timer_delete(state->otg_refresh_timer);
    state->otg_refresh_timer = nullptr;
  }
  if (state != nullptr && state->factory_reset_countdown_timer != nullptr) {
    lv_timer_delete(state->factory_reset_countdown_timer);
    state->factory_reset_countdown_timer = nullptr;
  }
  if (state != nullptr && state->firmware_update_refresh_timer != nullptr) {
    lv_timer_delete(state->firmware_update_refresh_timer);
    state->firmware_update_refresh_timer = nullptr;
  }
  if (state != nullptr && state->wifi_page != nullptr) {
    // 页面销毁后恢复自动连接，避免确认框留下暂停标记。
    app::SetWifiAutoConnectPaused(false);
  }
  lv_obj_set_user_data(lv_event_get_target_obj(event), nullptr);
  // LVGL 先通知父对象删除，再销毁子树。子页回调仍会访问 state，
  // 必须先完成子树清理，再释放共享状态，避免旋转时访问已释放内存。
  lv_obj_clean(lv_event_get_target_obj(event));
  if (state != nullptr) {
    state->~SettingsViewState();
    memory::Free(state, memory::Module::kLvgl);
  }
}

/**
 * @brief 处理我的设备设置项点击
 * @param event LVGL 事件对象
 */
void MyDeviceRowClickedEventCallback(lv_event_t* event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) {
    return;
  }

  auto* state = static_cast<SettingsViewState*>(lv_event_get_user_data(event));
  if (state == nullptr) {
    return;
  }
  ShowMyDevicePage(state);
}

/**
 * @brief 从设置主页打开 WLAN 详情页
 * @param event LVGL 事件对象
 */
void WifiRowClickedEventCallback(lv_event_t* event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) {
    return;
  }

  auto* state = static_cast<SettingsViewState*>(lv_event_get_user_data(event));
  if (state == nullptr) {
    return;
  }
  ShowWifiPage(state);
}

/**
 * @brief 从设置主页打开蓝牙详情页
 * @param event LVGL 事件对象
 */
void BluetoothRowClickedEventCallback(lv_event_t* event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) {
    return;
  }

  ShowBluetoothPage(
      static_cast<SettingsViewState*>(lv_event_get_user_data(event)));
}

/**
 * @brief 从设置主页打开个人热点详情页
 * @param event LVGL 事件对象
 */
void HotspotRowClickedEventCallback(lv_event_t* event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) {
    return;
  }

  ShowPersonalHotspotPage(
      static_cast<SettingsViewState*>(lv_event_get_user_data(event)));
}

/**
 * @brief 从设置主页打开锁屏详情页
 * @param event LVGL 事件对象
 */
void LockScreenRowClickedEventCallback(lv_event_t* event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) {
    return;
  }

  ShowLockScreenPage(
      static_cast<SettingsViewState*>(lv_event_get_user_data(event)));
}

/**
 * @brief 从设置主页打开显示与亮度详情页
 * @param event LVGL 事件对象
 */
void DisplayBrightnessRowClickedEventCallback(lv_event_t* event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) {
    return;
  }

  ShowDisplayBrightnessPage(
      static_cast<SettingsViewState*>(lv_event_get_user_data(event)));
}

/**
 * @brief 从设置主页打开声音与触感详情页
 * @param event LVGL 事件对象
 */
void SoundRowClickedEventCallback(lv_event_t* event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) {
    return;
  }

  ShowSoundHapticsPage(
      static_cast<SettingsViewState*>(lv_event_get_user_data(event)));
}

/**
 * @brief 从设置主页打开省电与电池详情页
 * @param event LVGL 事件对象
 */
void PowerBatteryRowClickedEventCallback(lv_event_t* event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) {
    return;
  }

  ShowPowerBatteryPage(
      static_cast<SettingsViewState*>(lv_event_get_user_data(event)));
}

/**
 * @brief 从设置主页打开更多设置详情页
 * @param event LVGL 事件对象
 */
void MoreSettingsRowClickedEventCallback(lv_event_t* event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) {
    return;
  }

  ShowMoreSettingsPage(
      static_cast<SettingsViewState*>(lv_event_get_user_data(event)));
}

/**
 * @brief 创建单个设置项
 * @param parent 父对象
 * @param item 设置项
 * @param width 设置项宽度
 * @param value_label_output 右侧值标签输出地址，可为 nullptr
 * @return 创建成功返回对象指针，否则返回 nullptr
 */
lv_obj_t* CreateSettingsRow(lv_obj_t* parent, const app::SettingsEntry& item,
    int width, lv_obj_t** value_label_output) {
  if (value_label_output != nullptr) {
    *value_label_output = nullptr;
  }

  lv_obj_t* row = lv_obj_create(parent);
  if (row == nullptr) {
    return nullptr;
  }

  lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_flag(row, LV_OBJ_FLAG_GESTURE_BUBBLE);
  lv_obj_set_size(row, width, kRowHeight);
  lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, LV_PART_MAIN);
  lv_obj_set_style_bg_color(
      row, lv_color_hex(SettingsThemeColors().state_layer), LV_STATE_PRESSED);
  lv_obj_set_style_bg_opa(row, kPressedOpacity, LV_STATE_PRESSED);
  lv_obj_set_style_border_width(row, 0, LV_PART_MAIN);
  lv_obj_set_style_radius(row, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(row, 0, LV_PART_MAIN);
  if (!AddPressCancelOnLeave(row)) {
    lv_obj_delete(row);
    return nullptr;
  }

  lv_obj_t* icon_box = CreateIconBox(row, item);
  if (icon_box == nullptr) {
    lv_obj_delete(row);
    return nullptr;
  }
  lv_obj_align(icon_box, LV_ALIGN_LEFT_MID, kPagePaddingX + kIconLeft, 0);

  lv_obj_t* title = CreateLabel(row, item.title,
      lv_color_hex(SettingsThemeColors().on_surface), Font28());
  if (title == nullptr) {
    lv_obj_delete(row);
    return nullptr;
  }
  lv_obj_set_width(title, width - 2 * kPagePaddingX - kTextLeft - 120);
  lv_obj_align(title, LV_ALIGN_LEFT_MID, kPagePaddingX + kTextLeft, 0);

  lv_obj_t* arrow = CreateLabel(row, icon::kChevronRight,
      lv_color_hex(SettingsThemeColors().on_surface_variant),
      MaterialIconFont32());
  if (arrow == nullptr) {
    lv_obj_delete(row);
    return nullptr;
  }
  lv_obj_align(arrow, LV_ALIGN_RIGHT_MID, -(kPagePaddingX + kArrowRight), 0);

  if (item.value != nullptr && item.value[0] != '\0') {
    lv_obj_t* value = CreateLabel(row, item.value,
        lv_color_hex(SettingsThemeColors().on_surface_variant), Font24());
    if (value == nullptr) {
      lv_obj_delete(row);
      return nullptr;
    }
    lv_obj_set_style_text_align(value, LV_TEXT_ALIGN_RIGHT, LV_PART_MAIN);
    lv_obj_set_width(
        value, width - 2 * kPagePaddingX - kTextLeft - kValueRight - 40);
    lv_obj_align(value, LV_ALIGN_RIGHT_MID, -(kPagePaddingX + kValueRight), 1);
    if (value_label_output != nullptr) {
      *value_label_output = value;
    }
  }

  return row;
}

/**
 * @brief 读取当前 WLAN 是否处于开启或正在开启状态
 * @param config app 页面配置
 * @return WLAN 正在运行、连接、初始化或扫描时返回 true
 */
bool IsWifiCurrentlyEnabled(const AppViewConfig& config) {
  if (config.wifi == nullptr) {
    return false;
  }

  hal::WifiStatus status;
  hal::WifiScanStatus scan_status;
  config.wifi->ReadWifiStatus(&status);
  config.wifi->ReadWifiScanStatus(&scan_status);
  return status.running || status.connected || status.got_ip ||
         status.init_task_running || scan_status.scan_running;
}

/**
 * @brief 根据 WLAN 开关状态生成设置主页右侧 On/Off 文本
 * @param state 设置页状态
 * @return WLAN 打开返回 On，否则返回 Off
 */
const char* WifiValueText(const SettingsViewState* state) {
  return state != nullptr && state->wifi_enabled_requested ? "On" : "Off";
}

/**
 * @brief 创建设置列表
 * @param parent 父对象
 * @param width 列表宽度
 * @param state 设置页面状态
 * @return 创建成功返回 true，否则返回 false
 */
bool CreateSettingsList(lv_obj_t* parent, int width, SettingsViewState* state) {
  const app::SettingsCatalog& catalog = app::GetSettingsCatalog();
  int y = 0;
  for (size_t i = 0; i < catalog.entry_count; ++i) {
    app::SettingsEntry item = catalog.entries[i];
    if ((IsId(item.id, "gps") && state->config.gps == nullptr) ||
        (IsId(item.id, "nfc") && state->config.nfc == nullptr) ||
        (IsId(item.id, "keyboard_expansion") &&
            state->config.keyboard_expansion == nullptr)) {
      continue;
    }
    if (item.divider_before) {
      lv_obj_t* divider =
          CreateDivider(parent, width - 2 * kPagePaddingX - kDividerLeft);
      if (divider == nullptr) {
        return false;
      }
      lv_obj_set_pos(
          divider, kPagePaddingX + kDividerLeft, y + kGroupDividerTopPadding);
      y +=
          kGroupDividerTopPadding + kDividerHeight + kGroupDividerBottomPadding;
    }

    if (IsId(item.id, "wlan")) {
      item.value = WifiValueText(state);
    }

    lv_obj_t* wifi_value_label = nullptr;
    lv_obj_t* row = CreateSettingsRow(parent, item, width,
        IsId(item.id, "wlan") ? &wifi_value_label : nullptr);
    if (row == nullptr) {
      return false;
    }
    if (IsId(item.id, "my_device")) {
      lv_obj_add_event_cb(
          row, MyDeviceRowClickedEventCallback, LV_EVENT_CLICKED, state);
    } else if (IsId(item.id, "wlan")) {
      state->wifi_value_label = wifi_value_label;
      lv_obj_add_event_cb(
          row, WifiRowClickedEventCallback, LV_EVENT_CLICKED, state);
    } else if (IsId(item.id, "bluetooth")) {
      lv_obj_add_event_cb(
          row, BluetoothRowClickedEventCallback, LV_EVENT_CLICKED, state);
    } else if (IsId(item.id, "more_connections")) {
      lv_obj_add_event_cb(row, [](lv_event_t* event) {
        ShowMoreConnectionsPage(static_cast<SettingsViewState*>(
            lv_event_get_user_data(event)));
      }, LV_EVENT_CLICKED, state);
    } else if (IsId(item.id, "personal_hotspot")) {
      lv_obj_add_event_cb(
          row, HotspotRowClickedEventCallback, LV_EVENT_CLICKED, state);
    } else if (IsId(item.id, "lock_screen")) {
      lv_obj_add_event_cb(
          row, LockScreenRowClickedEventCallback, LV_EVENT_CLICKED, state);
    } else if (IsId(item.id, "display_brightness")) {
      lv_obj_add_event_cb(row, DisplayBrightnessRowClickedEventCallback,
          LV_EVENT_CLICKED, state);
    } else if (IsId(item.id, "sound")) {
      lv_obj_add_event_cb(
          row, SoundRowClickedEventCallback, LV_EVENT_CLICKED, state);
    } else if (IsId(item.id, "power_battery")) {
      lv_obj_add_event_cb(
          row, PowerBatteryRowClickedEventCallback, LV_EVENT_CLICKED, state);
    } else if (IsId(item.id, "more_settings")) {
      lv_obj_add_event_cb(
          row, MoreSettingsRowClickedEventCallback, LV_EVENT_CLICKED, state);
    }
    lv_obj_set_pos(row, 0, y);
    y += kRowHeight;
  }
  return true;
}

void UpdateSettingsWifiValue(SettingsViewState* state) {
  if (state == nullptr || state->wifi_value_label == nullptr) {
    return;
  }
  lv_label_set_text(state->wifi_value_label, WifiValueText(state));
}

lv_obj_t* CreateSettingsView(
    lv_obj_t* parent, const app::AppEntry&, const AppViewConfig& config) {
  if (parent == nullptr || config.width <= 0 || config.height <= 0) {
    return nullptr;
  }

  if (config.set_status_bar_text_color) {
    config.set_status_bar_text_color(theme::ActiveThemeColors().on_surface);
  }

  lv_obj_t* root = lv_obj_create(parent);
  if (root == nullptr) {
    return nullptr;
  }
  // Wi-Fi 参数池不要求 DMA，将设置页状态放入 PSRAM，保留内部堆给 TLS/SDIO。
  void* storage = memory::Allocate(
      sizeof(SettingsViewState), memory::Policy::kPsram, memory::Module::kLvgl);
  auto* state =
      storage != nullptr ? new (storage) SettingsViewState() : nullptr;
  if (state == nullptr) {
    lv_obj_delete(root);
    return nullptr;
  }
  state->config = config;
  state->root = root;
  RegisterEncoderNavigationScope(root);
  if (config.otg != nullptr) {
    state->otg_enabled = app::GetOtgPreferences().enabled;
  }
  lv_obj_set_user_data(root, state);
  LoadWifiSettingsFromCache(state, IsWifiCurrentlyEnabled(config));
  app::DisplayPreferences display_preferences = app::GetDisplayPreferences();
  state->display_brightness_percent = display_preferences.brightness_percent;
  const app::InputMethodPreferences input_method_preferences =
      app::GetInputMethodPreferences();
  const app::KeyboardExpansionPreferences keyboard_expansion_preferences =
      app::GetKeyboardExpansionPreferences();
  state->on_screen_keyboard_enabled =
      input_method_preferences.use_on_screen_keyboard;
  state->keyboard_expansion_enabled = keyboard_expansion_preferences.enabled;
  state->keyboard_backlight_brightness_percent =
      keyboard_expansion_preferences.backlight_brightness_percent;
  state->auto_lock_seconds = display_preferences.lock_timeout_seconds;
  state->screen_rotation_angle = display_preferences.screen_rotation_angle;
  state->lock_screen_double_tap_to_turn_screen_on_and_off =
      display_preferences.lock_screen_double_tap_to_turn_screen_on_and_off;
  state->dark_theme_enabled = display_preferences.dark_theme_enabled;
  app::SoundPreferences sound_preferences = app::GetSoundPreferences();
  state->audio_volume_percent = sound_preferences.volume_percent;
  app::HapticPreferences haptic_preferences = app::GetHapticPreferences();
  state->haptics_enabled = haptic_preferences.enabled;
  state->haptic_strength_percent = haptic_preferences.strength_percent;
  SetUiHapticPreferences(
      state->haptics_enabled, state->haptic_strength_percent);
  lv_obj_add_event_cb(
      root, SettingsViewDeleteEventCallback, LV_EVENT_DELETE, state);

  lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_size(root, config.width, config.height);
  lv_obj_set_pos(root, 0, 0);
  lv_obj_set_style_bg_color(
      root, lv_color_hex(SettingsThemeColors().surface), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(root, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_border_width(root, 0, LV_PART_MAIN);
  lv_obj_set_style_radius(root, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(root, 0, LV_PART_MAIN);

  lv_obj_t* title = CreateLabel(root, "Settings",
      lv_color_hex(SettingsThemeColors().on_surface), Font48());
  if (title == nullptr) {
    lv_obj_delete(root);
    return nullptr;
  }
  lv_obj_align(title, LV_ALIGN_TOP_LEFT, kPagePaddingX, kTitleTop);

  lv_obj_t* list = lv_obj_create(root);
  if (list == nullptr) {
    lv_obj_delete(root);
    return nullptr;
  }
  MakeTransparent(list);
  lv_obj_set_size(list, config.width, config.height - kListTop);
  lv_obj_align(list, LV_ALIGN_TOP_LEFT, 0, kListTop);
  lv_obj_set_scroll_dir(list, LV_DIR_VER);
  lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_OFF);
  lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(list, LV_OBJ_FLAG_GESTURE_BUBBLE);
  lv_obj_remove_flag(list, LV_OBJ_FLAG_SCROLL_ELASTIC);

  if (!CreateSettingsList(list, config.width, state)) {
    lv_obj_delete(root);
    return nullptr;
  }

  return root;
}

void UpdateSettingsViewVolume(lv_obj_t* settings_view, int volume_percent) {
  if (settings_view == nullptr) {
    return;
  }
  auto* state =
      static_cast<SettingsViewState*>(lv_obj_get_user_data(settings_view));
  if (state == nullptr) {
    return;
  }

  const int clamped_percent = std::clamp(volume_percent, 0, 100);
  state->audio_volume_percent = clamped_percent;
  if (state->audio_volume_slider != nullptr &&
      lv_slider_get_value(state->audio_volume_slider) != clamped_percent) {
    lv_slider_set_value(
        state->audio_volume_slider, clamped_percent, LV_ANIM_OFF);
  }
}

void RefreshSettingsViewKeyboardExpansion(lv_obj_t* settings_view) {
  if (settings_view == nullptr) {
    return;
  }
  RefreshKeyboardExpansionSettings(
      static_cast<SettingsViewState*>(lv_obj_get_user_data(settings_view)));
}

void RefreshSettingsViewControls(lv_obj_t* settings_view) {
  if (settings_view == nullptr) return;
  auto* state =
      static_cast<SettingsViewState*>(lv_obj_get_user_data(settings_view));
  if (state == nullptr) return;
  state->display_brightness_percent =
      app::GetDisplayPreferences().brightness_percent;
  if (state->display_brightness_slider != nullptr) {
    // 只同步显示，不发送 VALUE_CHANGED，避免远程命令触发本地写入或试听。
    lv_slider_set_value(state->display_brightness_slider,
                        state->display_brightness_percent, LV_ANIM_OFF);
  }
  RefreshSoundHapticsSettings(state);
  RefreshLockScreenSettings(state);
  RefreshMyDeviceNameSettings(state);
}

bool IsDisplayBrightnessPageOpen(lv_obj_t* settings_view) {
  if (settings_view == nullptr) return false;
  auto* state = static_cast<SettingsViewState*>(
      lv_obj_get_user_data(settings_view));
  return state != nullptr && state->display_brightness_page_open;
}

bool RestoreDisplayBrightnessPage(lv_obj_t* settings_view) {
  if (settings_view == nullptr) return false;
  auto* state = static_cast<SettingsViewState*>(
      lv_obj_get_user_data(settings_view));
  return state != nullptr && ShowDisplayBrightnessPage(state);
}

}  // namespace lilygo_box::ui
