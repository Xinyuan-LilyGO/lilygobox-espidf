/*
 * @Description: 整机测试列表、测试流程与结果交互页面实现
 */
#include "ui/views/cit_view.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <functional>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

#include "app/cit_catalog.h"
#include "app/device_info_snapshot.h"
#include "app/sensor_session_lock.h"
#include "app/storage/compass_storage.h"
#include "app/storage/keyboard_expansion_storage.h"
#include "app/system_status_cache.h"
#include "app/wifi_manager.h"
#include "base/logger.h"
#include "base/task.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "hal/lvgl_port.h"
#include "hal/providers/providers.h"
#include "ui/animation/transition_animation.h"
#include "ui/input/back_navigation_controller.h"
#include "ui/input/encoder_navigation.h"
#include "ui/input/press_cancel.h"
#include "ui/resources/fonts/font_assets.h"
#include "ui/resources/fonts/icon_assets.h"
#include "ui/theme/theme_provider.h"
#include "ui/views/app_view_layout.h"
#include "ui/widgets/shared_keyboard.h"

namespace lilygo_box::ui {
namespace {

/**
 * @brief 获取带版本标签的诊断字段所需的无前缀版本文本
 * @param version 原始版本字符串
 * @return 无前缀版本文本，未提供版本时返回 unknown
 */
const char* VersionWithoutPrefix(const char* version) {
  if (version != nullptr && (version[0] == 'v' || version[0] == 'V')) {
    return version + 1;
  }
  return version == nullptr ? "unknown" : version;
}

constexpr int kTitleTop = 70;
constexpr int kTitleLeft = 20;
constexpr int kListTop = 136;
constexpr int kListHorizontalPadding = 20;
constexpr int kListTopPadding = 20;
constexpr int kRowHeight = 82;
constexpr int kRowIconWidth = 50;
constexpr int kTestButtonBarHeight = 140;
constexpr int kTestButtonWidth = 200;
constexpr int kTestButtonHeight = 60;
constexpr int kTestButtonGap = 60;
constexpr int kTestButtonCenterOffset = (kTestButtonWidth + kTestButtonGap) / 2;
constexpr int kTestStartButtonWidth = 240;
constexpr int kTestStartButtonHeight = 78;
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
constexpr int kKeyboardTestTextAreaHeight = 100;
constexpr int kKeyboardTestTextAreaTop = 72;
#else
constexpr int kKeyboardTestTextAreaHeight = 420;
constexpr int kKeyboardTestTextAreaTop = 116;
#endif
constexpr int kKeyboardTestTextAreaRadius = 22;
constexpr int kKeyboardTestKeyboardHeightPercent = 40;
constexpr size_t kKeyboardTestMaximumTextLength = 2048;
constexpr char kKeyboardTestAcceptedChars[] =
    "abcdefghijklmnopqrstuvwxyz"
    "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
    "0123456789"
    " !@#$%^&*()"
    "`~-_=+[]{}\\|;:'\",.<>/?\n";
constexpr int kTouchTraceLineWidth = 6;
constexpr int kTouchMarkerSize = 42;
constexpr int kCitRefreshPeriodMs = 200;
constexpr int kMicrophoneRefreshPeriodMs = 100;
constexpr int kDiagnosticsRefreshPeriodMs = 1000;
constexpr uint8_t kInfraredTestAddress = 0x04;
constexpr uint8_t kInfraredTestCommand = 0x30;
constexpr uint32_t kImuWorkerTaskStackBytes = 8 * 1024;
constexpr UBaseType_t kImuWorkerTaskPriority = tskIDLE_PRIORITY;
constexpr uint32_t kImuSamplePeriodMs = 10;
constexpr uint32_t kImuRefreshPeriodMs = 100;
constexpr int64_t kImuDataTimeoutUs = 1000 * 1000;
constexpr int kImuMagneticDialSize = 240;
constexpr UBaseType_t kImuSampleQueueLength = 1;
constexpr EventBits_t kImuStopRequestedBit = BIT0;
constexpr EventBits_t kImuCompletedBit = BIT1;
constexpr uint32_t kGpsWorkerTaskStackBytes = 8 * 1024;
constexpr UBaseType_t kGpsWorkerTaskPriority = tskIDLE_PRIORITY;
constexpr uint32_t kGpsDefaultSamplePeriodMs = 1000;
constexpr int kGpsSatelliteRowHeight = 36;
constexpr int kGpsSatelliteListHeight =
    kGpsSatelliteRowHeight * static_cast<int>(hal::kGpsSatelliteDisplayCount);
constexpr UBaseType_t kGpsSampleQueueLength = 1;
constexpr EventBits_t kGpsStopRequestedBit = BIT0;
constexpr EventBits_t kGpsCompletedBit = BIT1;
constexpr uint32_t kRtcRefreshPeriodMs = 1000;
constexpr lv_style_selector_t kSwitchCheckedIndicatorSelector =
    static_cast<lv_style_selector_t>(LV_PART_INDICATOR) |
    static_cast<lv_style_selector_t>(LV_STATE_CHECKED);
constexpr size_t kTouchTraceMaxPointCount = 100;
constexpr size_t kTouchDisplayPointCount = 10;
constexpr uint32_t kPageSlideAnimationMs = 180;
constexpr uint32_t kMicrophoneNeedleAnimationMs = 80;
constexpr uint32_t kCitBackgroundColor = 0xFF7F58;
constexpr uint32_t kCitTitleColor = 0xFFFFFF;
constexpr int kRowPressedHeight = kRowHeight;
constexpr int kRowPressedRadius = 0;
constexpr uint32_t kReadyColor = 0x138A3D;
constexpr uint32_t kFailedColor = 0xFF3B30;
constexpr uint32_t kPendingColor = 0xF28C00;
constexpr std::array<uint32_t, 5> kScreenColorTestColors = {
    0xFF0000,
    0x00FF00,
    0x0000FF,
    0xFFFFFF,
    0x000000,
};

struct CitViewState;
void ShowCitList(CitViewState* state);

/**
 * @brief IMU 后台任务发布给 UI 的不可变采样快照
 */
struct ImuSample {
  hal::ImuStatus status;
  app::CompassCalibrationData calibration;
  int64_t started_time_us = 0;
  // 三组数据分别保留最近一次有效采样及其时间，0 表示尚未收到数据。
  int64_t acceleration_time_us = 0;
  int64_t angular_velocity_time_us = 0;
  int64_t magnetic_field_time_us = 0;
};

static_assert(std::is_trivially_copyable<ImuSample>::value,
    "FreeRTOS queues require byte-copyable IMU samples");

/**
 * @brief GPS 后台任务发布给 UI 的不可变状态快照
 */
struct GpsSample {
  hal::GpsStatus status;
  bool valid = false;
};

static_assert(std::is_trivially_copyable<GpsSample>::value,
    "FreeRTOS queues require byte-copyable GPS samples");

/**
 * @brief 独立于 CIT 页面生命周期的 IMU 采集会话
 */
struct ImuSession {
  ~ImuSession() {
    if (sample_queue != nullptr) {
      vQueueDelete(sample_queue);
    }
    if (events != nullptr) {
      vEventGroupDelete(events);
    }
  }

  hal::ImuProvider* provider = nullptr;
  QueueHandle_t sample_queue = nullptr;
  EventGroupHandle_t events = nullptr;
  std::shared_ptr<ImuSession> predecessor;
  std::atomic<bool> stop_requested{false};
  std::atomic<bool> started{false};
  std::atomic<bool> start_failed{false};
  std::atomic<bool> completed{false};
};

/**
 * @brief 独立于 CIT 页面生命周期的 GPS 采集会话
 */
struct GpsSession {
  ~GpsSession() {
    if (sample_queue != nullptr) {
      vQueueDelete(sample_queue);
    }
    if (events != nullptr) {
      vEventGroupDelete(events);
    }
  }

  hal::GpsProvider* provider = nullptr;
  QueueHandle_t sample_queue = nullptr;
  EventGroupHandle_t events = nullptr;
  std::shared_ptr<GpsSession> predecessor;
  std::atomic<bool> stop_requested{false};
  std::atomic<bool> started{false};
  std::atomic<bool> start_failed{false};
  std::atomic<bool> read_failed{false};
  std::atomic<bool> completed{false};
};

struct CitStatusRow {
  const app::CitTestEntry* entry = nullptr;
  CitViewState* state = nullptr;
  lv_obj_t* row_object = nullptr;
  lv_obj_t* icon_label = nullptr;
  lv_obj_t* name_label = nullptr;
  lv_obj_t* pressed_background = nullptr;
  bool press_cancelled = false;
  size_t index = 0;
};

struct CitViewState {
  lv_obj_t* root = nullptr;
  lv_obj_t* list_page = nullptr;
  lv_obj_t* test_page = nullptr;
  lv_obj_t* test_content = nullptr;
  lv_obj_t* test_data_label = nullptr;
  lv_obj_t* imu_magnetic_dial = nullptr;
  lv_obj_t* imu_magnetic_pointer = nullptr;
  lv_obj_t* imu_magnetic_angle = nullptr;
  lv_obj_t* imu_magnetic_calibration_label = nullptr;
  std::array<lv_point_precise_t, 2> imu_magnetic_pointer_points = {};
  std::array<lv_obj_t*, 2> gps_coordinate_labels = {};
  lv_obj_t* gps_satellite_summary = nullptr;
  std::array<std::array<lv_obj_t*, 5>, hal::kGpsSatelliteDisplayCount>
      gps_satellite_rows = {};
  lv_obj_t* screen_color_overlay = nullptr;
  lv_obj_t* touch_trace_surface = nullptr;
  lv_obj_t* touch_trace_line = nullptr;
  lv_obj_t* microphone_scale = nullptr;
  lv_obj_t* microphone_needle = nullptr;
  lv_obj_t* microphone_adc_to_dac_switch = nullptr;
  lv_obj_t* keyboard_test_key_label = nullptr;
  lv_obj_t* keyboard_test_text_area = nullptr;
  lv_obj_t* keyboard_test_screen_keyboard = nullptr;
  std::array<lv_obj_t*, kTouchDisplayPointCount> touch_point_markers = {};
  int width = 0;
  int height = 0;
  bool compact = false;
  hal::LvglPort* lvgl_port = nullptr;
  hal::DeviceDiagnosticsProvider* diagnostics_provider = nullptr;
  hal::DeviceInfoProvider* device_info_provider = nullptr;
  hal::GpsProvider* gps = nullptr;
  hal::AudioProvider* audio = nullptr;
  hal::HapticProvider* haptic = nullptr;
  hal::KeyboardExpansionProvider* keyboard_expansion = nullptr;
  hal::BatteryManagementProvider* battery_management = nullptr;
  hal::RtcProvider* rtc = nullptr;
  hal::ImuProvider* imu = nullptr;
  hal::EthernetProvider* ethernet = nullptr;
  hal::WifiProvider* wifi = nullptr;
  hal::NfcProvider* nfc = nullptr;
  hal::InfraredProvider* infrared = nullptr;
  hal::CellularProvider* cellular = nullptr;
  app::SystemStatusCache* system_status = nullptr;
  std::function<void(bool visible)> set_status_bar_visible;
  hal::DeviceDiagnostics diagnostics;
  int diagnostics_elapsed_ms = kDiagnosticsRefreshPeriodMs;
  bool diagnostics_read = false;
  hal::GpsStatus gps_status;
  bool gps_status_valid = false;
  hal::RtcStatus rtc_status;
  uint32_t rtc_last_read_ms = 0;
  bool rtc_read_attempted = false;
  bool rtc_status_valid = false;
  std::array<CitStatusRow, app::kMaxCitTestEntryCount> rows;
  std::array<app::CitTestStatus, app::kMaxCitTestEntryCount> test_statuses;
  size_t row_count = 0;
  size_t current_test_index = 0;
  size_t pending_test_index = app::kMaxCitTestEntryCount;
  size_t screen_color_index = 0;
  bool touch_was_seen = false;
  int gps_elapsed_ms = 0;
  uint32_t gps_update_interval_ms = 1000;
  bool gps_positioned = false;
  int microphone_display_level = 0;
  bool infrared_last_transmit_succeeded = false;
  uint32_t infrared_transmit_attempt_count = 0;
  uint32_t infrared_transmit_success_count = 0;
  std::array<lv_point_precise_t, kTouchTraceMaxPointCount> touch_trace_points;
  size_t touch_trace_point_count = 0;
  ImuSample imu_sample;
  std::shared_ptr<ImuSession> imu_session;
  std::shared_ptr<ImuSession> retiring_imu_session;
  std::shared_ptr<GpsSession> gps_session;
  std::shared_ptr<GpsSession> retiring_gps_session;
  bool cellular_start_pending = false;
  bool cellular_start_failed = false;
  bool keyboard_test_active = false;
  bool keyboard_test_owns_expansion = false;
  bool keyboard_test_key_received = false;
  bool keyboard_test_hidden = false;
  bool keyboard_expansion_nfc_test_hidden = false;
  bool cit_rows_rebuild_pending = false;
  bool test_page_closing = false;
  lv_timer_t* refresh_timer = nullptr;
};

void ShowCitList(CitViewState* state);
bool ShowCitTest(CitViewState* state, size_t index);
void RefreshCitRows(CitViewState* state);
bool RebuildCitRows(CitViewState* state);
void RefreshKeyboardExpansionTestAvailability(CitViewState* state);
void SetCitRowsClickable(CitViewState* state, bool enabled);
void ScreenColorOverlayEventCallback(lv_event_t* event);

/**
 * @brief 设置对象的文本颜色和字体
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
 * @brief 获取 28 号 Google Sans 字体
 * @return 字体指针
 */
const lv_font_t* Font28() { return &lvgl_font_google_sans_flex_28; }

/**
 * @brief 获取 32 号 Google Sans 字体
 * @return 字体指针
 */
const lv_font_t* Font32() { return &lvgl_font_google_sans_flex_32; }

/**
 * @brief 获取 36 号 Google Sans 字体
 * @return 字体指针
 */
const lv_font_t* Font36() { return &lvgl_font_google_sans_flex_36; }

/**
 * @brief 获取 48 号 Google Sans 字体
 * @return 字体指针
 */
const lv_font_t* Font48() { return &lvgl_font_google_sans_flex_48; }

int CitTitleTop(bool compact) { return compact ? 40 : kTitleTop; }
int CitListTop(bool compact) { return compact ? 88 : kListTop; }
int CitListTopPadding(bool compact) { return compact ? 6 : kListTopPadding; }
int CitRowHeight(bool compact) { return compact ? 52 : kRowHeight; }
int CitButtonBarHeight(bool compact) {
  return compact ? 66 : kTestButtonBarHeight;
}
int CitButtonWidth(bool compact) { return compact ? 148 : kTestButtonWidth; }
int CitButtonHeight(bool compact) { return compact ? 44 : kTestButtonHeight; }
int CitButtonGap(bool compact) { return compact ? 32 : kTestButtonGap; }
int CitStartButtonWidth(bool compact) {
  return compact ? 172 : kTestStartButtonWidth;
}
int CitStartButtonHeight(bool compact) {
  return compact ? 48 : kTestStartButtonHeight;
}
const lv_font_t* CitTitleFont(bool compact) {
  return compact ? Font36() : Font48();
}
const lv_font_t* CitRowFont(bool compact) {
  return compact ? Font24() : Font32();
}
const lv_font_t* CitBodyFont(bool compact) {
  return compact ? Font24() : Font28();
}

/**
 * @brief 获取 32 号 Material Symbols 图标字体
 * @return 字体指针
 */
const lv_font_t* MaterialFillIconFont32() {
  return &lvgl_font_material_symbols_32;
}

/**
 * @brief 创建并初始化普通文本标签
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

bool IsEntryId(const app::CitTestEntry& entry, const char* id);

/**
 * @brief 设置麦克风测试指针数值
 * @param context CIT 页面状态
 * @param value 指针数值
 */
void SetMicrophoneNeedleValue(void* context, int32_t value) {
  auto* state = static_cast<CitViewState*>(context);
  if (state == nullptr || state->microphone_scale == nullptr ||
      state->microphone_needle == nullptr) {
    return;
  }

  state->microphone_display_level = value;
  lv_scale_set_line_needle_value(state->microphone_scale,
      state->microphone_needle, state->compact ? 72 : 150, value);
}

/**
 * @brief 设置 CIT 使用的全局状态栏显示状态
 * @param state CIT 页面状态
 * @param visible true 显示，false 隐藏
 */
void SetCitStatusBarVisible(CitViewState* state, bool visible) {
  if (state != nullptr && state->set_status_bar_visible) {
    state->set_status_bar_visible(visible);
  }
}

/**
 * @brief 隐藏屏幕颜色测试浮层并恢复状态栏
 * @param state CIT 页面状态
 */
void HideScreenColorOverlay(CitViewState* state) {
  if (state == nullptr) {
    return;
  }

  if (state->screen_color_overlay != nullptr) {
    lv_obj_add_flag(state->screen_color_overlay, LV_OBJ_FLAG_HIDDEN);
  }
  SetCitStatusBarVisible(state, true);
}

/**
 * @brief 等待上一个 IMU 会话完成，防止快速重入时旧会话关闭新会话
 * @param session 当前 IMU 会话
 * @return 当前会话仍应继续启动时返回 true
 */
bool WaitForPredecessor(const std::shared_ptr<ImuSession>& session) {
  if (session->predecessor != nullptr &&
      !session->predecessor->completed.load(std::memory_order_acquire)) {
    xEventGroupWaitBits(session->predecessor->events, kImuCompletedBit, pdFALSE,
        pdFALSE, portMAX_DELAY);
  }
  session->predecessor.reset();
  return !session->stop_requested.load(std::memory_order_acquire);
}

/**
 * @brief 在后台维护一次完整的 IMU 启动、采样和关停会话
 * @param context 指向共享会话对象的堆内存指针
 */
void ImuSessionTaskEntry(void* context) {
  auto* shared_session = static_cast<std::shared_ptr<ImuSession>*>(context);
  if (shared_session == nullptr) {
    return;
  }

  std::shared_ptr<ImuSession> session = *shared_session;
  delete shared_session;
  if (session == nullptr || session->provider == nullptr ||
      session->sample_queue == nullptr || session->events == nullptr ||
      !WaitForPredecessor(session)) {
    if (session != nullptr) {
      session->completed.store(true, std::memory_order_release);
      if (session->events != nullptr) {
        xEventGroupSetBits(session->events, kImuCompletedBit);
      }
    }
    session.reset();
    return;
  }

  // 与指南针串行化完整会话，防止旧页面收尾关闭新页面的传感器。
  std::unique_lock<std::mutex> hardware_lock(app::ImuSessionMutex());
  const bool started = !session->stop_requested.load(std::memory_order_acquire) &&
                       session->provider->SetImuEnabled(true);
  session->started.store(started, std::memory_order_release);
  session->start_failed.store(!started, std::memory_order_release);
  ImuSample sample;
  if (started) {
    // 在后台读取一次现有指南针校准参数，避免 UI 刷新时访问 NVS。
    if (!app::InitCompassStorage()) {
      LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
          "CIT compass calibration storage unavailable\n");
    }
    sample.calibration = app::GetCompassCalibration();
  }
  sample.started_time_us = esp_timer_get_time();
  while (started && !session->stop_requested.load(std::memory_order_acquire)) {
    hal::ImuStatus current;
    if (session->provider->ReadImuStatus(&current) && current.ready) {
      const int64_t now_us = esp_timer_get_time();
      std::copy_n(current.acceleration_g, 3, sample.status.acceleration_g);
      sample.acceleration_time_us = now_us;
      if (current.angular_velocity_ready) {
        std::copy_n(current.angular_velocity_dps, 3,
            sample.status.angular_velocity_dps);
        sample.angular_velocity_time_us = now_us;
      }
      if (current.magnetic_field_ready) {
        std::copy_n(current.magnetic_field_ut, 3,
            sample.status.magnetic_field_ut);
        sample.magnetic_field_time_us = now_us;
      }
    }
    // 无新数据或读取失败时保留上次采样，时间戳不变，由 UI 判断是否超时。
    xQueueOverwrite(session->sample_queue, &sample);
    xEventGroupWaitBits(session->events, kImuStopRequestedBit, pdFALSE, pdFALSE,
        pdMS_TO_TICKS(kImuSamplePeriodMs));
  }

  if (started) {
    session->provider->SetImuEnabled(false);
  }
  hardware_lock.unlock();
  session->started.store(false, std::memory_order_release);
  session->completed.store(true, std::memory_order_release);
  xEventGroupSetBits(session->events, kImuCompletedBit);
  session.reset();
}

/**
 * @brief 创建并启动独立的 IMU 采集会话
 * @param provider IMU Provider
 * @param predecessor 尚在关停的上一个会话
 * @return 新会话；Provider 或任务资源不可用时会话发布启动失败状态
 */
std::shared_ptr<ImuSession> StartImuSession(hal::ImuProvider* provider,
    const std::shared_ptr<ImuSession>& predecessor) {
  auto session = std::make_shared<ImuSession>();
  session->provider = provider;
  session->predecessor = predecessor;
  if (provider == nullptr) {
    session->start_failed.store(true, std::memory_order_release);
    session->completed.store(true, std::memory_order_release);
    return session;
  }

  session->sample_queue =
      xQueueCreate(kImuSampleQueueLength, sizeof(ImuSample));
  session->events = xEventGroupCreate();
  auto* task_context = new (std::nothrow) std::shared_ptr<ImuSession>(session);
  if (session->sample_queue != nullptr && session->events != nullptr &&
      task_context != nullptr &&
      tasks::CreateDetached(ImuSessionTaskEntry, "cit_imu", kImuWorkerTaskStackBytes,
          task_context, kImuWorkerTaskPriority) == pdPASS) {
    return session;
  }

  delete task_context;
  session->start_failed.store(true, std::memory_order_release);
  session->completed.store(true, std::memory_order_release);
  return session;
}

/**
 * @brief 等待上一个 GPS 会话完成，防止旧会话关闭新会话
 * @param session 当前 GPS 会话
 * @return 当前会话仍应继续启动时返回 true
 */
bool WaitForGpsPredecessor(const std::shared_ptr<GpsSession>& session) {
  if (session->predecessor != nullptr &&
      !session->predecessor->completed.load(std::memory_order_acquire)) {
    xEventGroupWaitBits(session->predecessor->events, kGpsCompletedBit, pdFALSE,
        pdFALSE, portMAX_DELAY);
  }
  session->predecessor.reset();
  return !session->stop_requested.load(std::memory_order_acquire);
}

/**
 * @brief 在后台维护一次完整的 GPS 启动、采样和关停会话
 * @param context 指向共享会话对象的堆内存指针
 */
void GpsSessionTaskEntry(void* context) {
  auto* shared_session = static_cast<std::shared_ptr<GpsSession>*>(context);
  if (shared_session == nullptr) {
    return;
  }

  std::shared_ptr<GpsSession> session = *shared_session;
  delete shared_session;
  if (session == nullptr || session->provider == nullptr ||
      session->sample_queue == nullptr || session->events == nullptr ||
      !WaitForGpsPredecessor(session)) {
    if (session != nullptr) {
      session->completed.store(true, std::memory_order_release);
      if (session->events != nullptr) {
        xEventGroupSetBits(session->events, kGpsCompletedBit);
      }
    }
    session.reset();
    return;
  }

  // 与指南针串行化完整会话，防止旧页面收尾关闭新页面的传感器。
  std::unique_lock<std::mutex> hardware_lock(app::GpsSessionMutex());
  const bool started = !session->stop_requested.load(std::memory_order_acquire) &&
                       session->provider->SetGpsEnabled(true);
  session->started.store(started, std::memory_order_release);
  session->start_failed.store(!started, std::memory_order_release);
  uint32_t sample_period_ms = kGpsDefaultSamplePeriodMs;
  while (started && !session->stop_requested.load(std::memory_order_acquire)) {
    GpsSample sample;
    sample.valid = session->provider->ReadGpsStatus(&sample.status);
    session->read_failed.store(!sample.valid, std::memory_order_release);
    xQueueOverwrite(session->sample_queue, &sample);
    if (sample.valid && sample.status.update_interval_ms > 0) {
      sample_period_ms = std::max<uint32_t>(sample.status.update_interval_ms,
          static_cast<uint32_t>(kCitRefreshPeriodMs));
    }
    xEventGroupWaitBits(session->events, kGpsStopRequestedBit, pdFALSE, pdFALSE,
        pdMS_TO_TICKS(sample_period_ms));
  }

  if (started) {
    session->provider->SetGpsEnabled(false);
  }
  hardware_lock.unlock();
  session->started.store(false, std::memory_order_release);
  session->completed.store(true, std::memory_order_release);
  xEventGroupSetBits(session->events, kGpsCompletedBit);
  session.reset();
}

/**
 * @brief 创建并启动独立的 GPS 采集会话
 * @param provider GPS Provider
 * @param predecessor 尚在关停的上一个会话
 * @return 新会话；Provider 或任务资源不可用时会话发布启动失败状态
 */
std::shared_ptr<GpsSession> StartGpsSession(hal::GpsProvider* provider,
    const std::shared_ptr<GpsSession>& predecessor) {
  auto session = std::make_shared<GpsSession>();
  session->provider = provider;
  session->predecessor = predecessor;
  if (provider == nullptr) {
    session->start_failed.store(true, std::memory_order_release);
    session->completed.store(true, std::memory_order_release);
    return session;
  }

  session->sample_queue =
      xQueueCreate(kGpsSampleQueueLength, sizeof(GpsSample));
  session->events = xEventGroupCreate();
  auto* task_context = new (std::nothrow) std::shared_ptr<GpsSession>(session);
  if (session->sample_queue != nullptr && session->events != nullptr &&
      task_context != nullptr &&
      tasks::CreateDetached(GpsSessionTaskEntry, "cit_gps", kGpsWorkerTaskStackBytes,
          task_context, kGpsWorkerTaskPriority) == pdPASS) {
    return session;
  }

  delete task_context;
  session->start_failed.store(true, std::memory_order_release);
  session->completed.store(true, std::memory_order_release);
  return session;
}

/**
 * @brief 请求后台 IMU 会话自行关停
 * @param state CIT 页面状态
 */
void StopImuTestHardware(CitViewState* state) {
  if (state == nullptr || state->imu_session == nullptr) {
    return;
  }

  state->imu_session->stop_requested.store(true, std::memory_order_release);
  if (state->imu_session->events != nullptr) {
    xEventGroupSetBits(state->imu_session->events, kImuStopRequestedBit);
  }
  state->retiring_imu_session = std::move(state->imu_session);
}

/**
 * @brief 请求后台 GPS 会话自行关停
 * @param state CIT 页面状态
 */
void StopGpsTestHardware(CitViewState* state) {
  if (state == nullptr || state->gps_session == nullptr) {
    return;
  }

  state->gps_session->stop_requested.store(true, std::memory_order_release);
  if (state->gps_session->events != nullptr) {
    xEventGroupSetBits(state->gps_session->events, kGpsStopRequestedBit);
  }
  state->retiring_gps_session = std::move(state->gps_session);
}

/**
 * @brief 停止键盘测试事件观察并释放测试临时启用的扩展资源
 * @param state CIT 页面状态
 */
void StopKeyboardTestHardware(CitViewState* state) {
  if (state == nullptr) {
    return;
  }

  state->keyboard_test_active = false;
  if (state->lvgl_port != nullptr) {
    state->lvgl_port->SetKeyboardInputEventCallback(
        hal::LvglPort::KeyboardInputEventCallback());
  }
  if (state->keyboard_test_screen_keyboard != nullptr) {
    HideSharedKeyboard(state->keyboard_test_screen_keyboard);
  }
  const bool should_disable_expansion =
      state->keyboard_test_owns_expansion ||
      !app::GetKeyboardExpansionPreferences().enabled;
  if (state->keyboard_expansion != nullptr) {
    if (should_disable_expansion) {
      state->keyboard_expansion->SetKeyboardExpansionLed(
          hal::KeyboardExpansionLed::kLed1, false);
    }
    state->keyboard_expansion->SetKeyboardExpansionLed(
        hal::KeyboardExpansionLed::kLed2, false);
    state->keyboard_expansion->SetKeyboardExpansionLed(
        hal::KeyboardExpansionLed::kLed3, false);
  }
  if (!should_disable_expansion || state->keyboard_expansion == nullptr) {
    state->keyboard_test_owns_expansion = false;
    return;
  }

  hal::KeyboardExpansionStatus status;
  const bool status_read =
      state->keyboard_expansion->ReadKeyboardExpansionStatus(&status);
  const bool needs_deinit =
      status_read &&
      (status.state == hal::KeyboardExpansionState::kScanning ||
          status.state == hal::KeyboardExpansionState::kReady ||
          status.state == hal::KeyboardExpansionState::kDisconnected);
  if (needs_deinit && !state->keyboard_expansion->DisableKeyboardExpansion()) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Clean up CIT keyboard test resources failed\n");
  }
  state->keyboard_test_owns_expansion = false;
}

/**
 * @brief 停止当前测试页面关联的硬件任务
 * @param state CIT 页面状态
 */
void StopActiveTestHardware(CitViewState* state) {
  if (state == nullptr || state->current_test_index >= state->row_count) {
    return;
  }

  const app::CitTestEntry* entry = state->rows[state->current_test_index].entry;
  if (entry != nullptr && IsEntryId(*entry, "keyboard")) {
    StopKeyboardTestHardware(state);
  }
  if (entry != nullptr && IsEntryId(*entry, "microphone") &&
      state->audio != nullptr) {
    state->audio->StopMicrophone();
  }
  if (entry != nullptr && IsEntryId(*entry, "gps")) {
    StopGpsTestHardware(state);
  }
  if (entry != nullptr && IsEntryId(*entry, "imu") && state->imu != nullptr) {
    StopImuTestHardware(state);
  }
  if (entry != nullptr && IsEntryId(*entry, "ethernet") &&
      state->ethernet != nullptr) {
    state->ethernet->SetEthernetEnabled(false);
  }
  if (entry != nullptr && IsEntryId(*entry, "wifi") && state->wifi != nullptr) {
    state->wifi->StopWifiTimeTest();
    // CIT 仅临时使用 WiFi；全局 WLAN 关闭时，退出测试后释放驱动并拉低 EN。
    if (!app::GetWifiPreferences().enabled_requested) {
      state->wifi->SetWifiEnabled(false);
    }
    app::SetWifiAutoConnectPaused(false);
  }
  if (entry != nullptr && IsEntryId(*entry, "nfc") && state->nfc != nullptr) {
    state->nfc->SetNfcPollingEnabled(false);
  }
  if (entry != nullptr && IsEntryId(*entry, "infrared") &&
      state->infrared != nullptr) {
    state->infrared->SetInfraredReceiverEnabled(false);
  }
  if (entry != nullptr && IsEntryId(*entry, "cellular")) {
    state->cellular_start_pending = false;
    if (state->cellular != nullptr) {
      state->cellular->SetCellularEnabled(false);
    }
  }
}

/**
 * @brief 清空当前测试页面相关状态
 * @param state CIT 页面状态
 */
void ClearTestPageState(CitViewState* state) {
  if (state == nullptr) {
    return;
  }

  if (state->lvgl_port != nullptr) {
    state->lvgl_port->SetTouchReadMode(
        hal::LvglPort::TouchReadMode::kSinglePoint);
  }
  SetCitStatusBarVisible(state, true);
  state->test_page = nullptr;
  state->test_content = nullptr;
  state->test_data_label = nullptr;
  state->imu_magnetic_dial = nullptr;
  state->imu_magnetic_pointer = nullptr;
  state->imu_magnetic_angle = nullptr;
  state->imu_magnetic_calibration_label = nullptr;
  state->gps_coordinate_labels = {};
  state->gps_satellite_summary = nullptr;
  state->gps_satellite_rows = {};
  state->screen_color_overlay = nullptr;
  state->touch_trace_surface = nullptr;
  state->touch_trace_line = nullptr;
  state->microphone_scale = nullptr;
  state->microphone_needle = nullptr;
  state->microphone_adc_to_dac_switch = nullptr;
  state->keyboard_test_key_label = nullptr;
  state->keyboard_test_text_area = nullptr;
  state->keyboard_test_screen_keyboard = nullptr;
  state->touch_point_markers.fill(nullptr);
  state->touch_trace_point_count = 0;
  state->gps_elapsed_ms = 0;
  state->gps_update_interval_ms = 1000;
  state->gps_status = hal::GpsStatus();
  state->gps_status_valid = false;
  state->gps_positioned = false;
  state->microphone_display_level = 0;
  state->infrared_last_transmit_succeeded = false;
  state->infrared_transmit_attempt_count = 0;
  state->infrared_transmit_success_count = 0;
  state->imu_session.reset();
  state->gps_session.reset();
  state->cellular_start_pending = false;
  state->cellular_start_failed = false;
  state->keyboard_test_active = false;
  state->keyboard_test_owns_expansion = false;
  state->keyboard_test_key_received = false;
  state->pending_test_index = app::kMaxCitTestEntryCount;
  state->test_page_closing = false;
}

/**
 * @brief 完成测试页面关闭并恢复列表状态
 * @param state CIT 页面状态
 */
void FinishTestPageClose(CitViewState* state) {
  if (state == nullptr) {
    return;
  }

  size_t next_index = state->pending_test_index;
  state->pending_test_index = app::kMaxCitTestEntryCount;
  if (state->test_page != nullptr) {
    lv_obj_delete(state->test_page);
  }
  ClearTestPageState(state);
  if (state->cit_rows_rebuild_pending) {
    state->cit_rows_rebuild_pending = false;
    next_index = app::kMaxCitTestEntryCount;
    if (!RebuildCitRows(state)) {
      LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
          "Rebuild CIT rows after keyboard disconnection failed\n");
    }
  }
  RefreshCitRows(state);

  if (next_index < state->row_count) {
    SetCitRowsClickable(state, false);
    ShowCitTest(state, next_index);
    return;
  }

  SetCitRowsClickable(state, true);
}

/**
 * @brief 处理测试页面关闭动画完成事件
 * @param animation LVGL 动画
 */
void TestPageCloseCompletedCallback(lv_anim_t* animation) {
  auto* state = static_cast<CitViewState*>(lv_anim_get_user_data(animation));
  FinishTestPageClose(state);
}

/**
 * @brief 判断测试项 ID 是否匹配
 * @param entry 测试项
 * @param id id 参数
 * @return 成功返回 true，否则返回 false
 */
bool IsEntryId(const app::CitTestEntry& entry, const char* id) {
  if (entry.id == nullptr || id == nullptr) {
    return false;
  }
  return std::strcmp(entry.id, id) == 0;
}

/**
 * @brief 获取实体键盘按键说明
 * @param key 通用键盘键值
 * @return 按键说明文本
 */
const char* GetKeyboardTestKeyName(hal::KeyboardKey key) {
  switch (key) {
    case hal::KeyboardKey::kCharacter:
      return "Character";
    case hal::KeyboardKey::kEscape:
      return "Escape";
    case hal::KeyboardKey::kBackspace:
      return "Backspace";
    case hal::KeyboardKey::kEnter:
      return "Enter";
    case hal::KeyboardKey::kLineBreak:
      return "Shift + Enter";
    case hal::KeyboardKey::kNext:
      return "Tab";
    case hal::KeyboardKey::kPrevious:
      return "Shift + Tab";
    case hal::KeyboardKey::kUp:
      return "Up";
    case hal::KeyboardKey::kDown:
      return "Down";
    case hal::KeyboardKey::kLeft:
      return "Left";
    case hal::KeyboardKey::kRight:
      return "Right";
    case hal::KeyboardKey::kCapsLock:
      return "Caps Lock";
    case hal::KeyboardKey::kShift:
      return "Shift";
    case hal::KeyboardKey::kControl:
      return "Control";
    case hal::KeyboardKey::kAlt:
      return "Alt";
    case hal::KeyboardKey::kMeta:
      return "Meta";
    case hal::KeyboardKey::kFunction:
      return "Fn";
    case hal::KeyboardKey::kRecord:
      return "Record";
    case hal::KeyboardKey::kF1:
      return "F1";
    case hal::KeyboardKey::kF2:
      return "F2";
    case hal::KeyboardKey::kF3:
      return "F3";
    case hal::KeyboardKey::kF4:
      return "F4";
    case hal::KeyboardKey::kF5:
      return "F5";
    case hal::KeyboardKey::kF6:
      return "F6";
    case hal::KeyboardKey::kF7:
      return "F7";
    case hal::KeyboardKey::kF8:
      return "F8";
    case hal::KeyboardKey::kF9:
      return "F9";
    case hal::KeyboardKey::kF10:
      return "F10";
    case hal::KeyboardKey::kF11:
      return "F11";
    case hal::KeyboardKey::kUnknown:
    default:
      return "Unknown";
  }
}

/**
 * @brief 格式化实体键盘测试中的最近按键说明
 * @param event 原始键盘事件
 * @param buffer 输出缓冲区
 * @param capacity 输出缓冲区容量
 */
void FormatKeyboardTestKeyDescription(
    const hal::KeyboardInputEvent& event, char* buffer, size_t capacity) {
  if (buffer == nullptr || capacity == 0) {
    return;
  }

  if (event.key != hal::KeyboardKey::kCharacter) {
    std::snprintf(buffer, capacity, "Last pressed key: %s\nMatrix key ID: %u",
        GetKeyboardTestKeyName(event.key), static_cast<unsigned>(event.key_id));
    return;
  }

  if (event.character == ' ') {
    std::snprintf(buffer, capacity,
        "Last pressed key: Space\nMatrix key ID: %u",
        static_cast<unsigned>(event.key_id));
  } else if (event.character >= 0x20 && event.character <= 0x7E) {
    std::snprintf(buffer, capacity,
        "Last pressed key: Character '%c'\nMatrix key ID: %u",
        static_cast<char>(event.character),
        static_cast<unsigned>(event.key_id));
  } else {
    std::snprintf(buffer, capacity,
        "Last pressed key: Character U+%04lX\nMatrix key ID: %u",
        static_cast<unsigned long>(event.character),
        static_cast<unsigned>(event.key_id));
  }
}

/**
 * @brief 处理键盘测试页面观察到的原始按键事件
 * @param state CIT 页面状态
 * @param event 原始键盘事件
 */
void HandleKeyboardTestInputEvent(
    CitViewState* state, const hal::KeyboardInputEvent& event) {
  if (state == nullptr || !state->keyboard_test_active) {
    return;
  }

  if (state->keyboard_expansion != nullptr &&
      (event.key == hal::KeyboardKey::kF10 ||
          event.key == hal::KeyboardKey::kF11)) {
    const hal::KeyboardExpansionLed led =
        event.key == hal::KeyboardKey::kF10 ? hal::KeyboardExpansionLed::kLed2
                                            : hal::KeyboardExpansionLed::kLed3;
    state->keyboard_expansion->SetKeyboardExpansionLed(led, event.pressed);
  }

  if (!event.pressed || state->keyboard_test_key_label == nullptr ||
      !lv_obj_is_valid(state->keyboard_test_key_label)) {
    return;
  }

  char description[128] = {};
  FormatKeyboardTestKeyDescription(event, description, sizeof(description));
  lv_label_set_text(state->keyboard_test_key_label, description);
  state->keyboard_test_key_received = true;
}

/**
 * @brief 退出当前不可用的键盘测试并请求重建 CIT 列表
 * @param state CIT 页面状态
 */
void CloseUnavailableKeyboardTest(CitViewState* state) {
  if (state == nullptr || state->keyboard_test_hidden) {
    return;
  }

  state->keyboard_test_hidden = true;
  state->cit_rows_rebuild_pending = true;
  DefocusSharedKeyboardTextAreas();
  ShowCitList(state);
}

/**
 * @brief 判断键盘扩展及其 ST25R3916 是否可用于 NFC 测试
 * @param state CIT 页面状态
 * @return 扩展已启用且 NFC 芯片就绪返回 true，否则返回 false
 */
bool IsKeyboardExpansionNfcReady(CitViewState* state) {
  if (state == nullptr || state->keyboard_expansion == nullptr ||
      state->nfc == nullptr ||
      !app::GetKeyboardExpansionPreferences().enabled) {
    return false;
  }

  hal::KeyboardExpansionStatus status;
  return state->keyboard_expansion->ReadKeyboardExpansionStatus(&status) &&
         status.state == hal::KeyboardExpansionState::kReady &&
         status.st25r3916 == hal::KeyboardExpansionComponentState::kReady;
}

/**
 * @brief 退出已失去键盘扩展硬件的 NFC 测试并重建 CIT 列表
 * @param state CIT 页面状态
 */
void CloseUnavailableKeyboardExpansionNfcTest(CitViewState* state) {
  if (state == nullptr || state->keyboard_expansion_nfc_test_hidden) {
    return;
  }

  state->keyboard_expansion_nfc_test_hidden = true;
  state->cit_rows_rebuild_pending = true;
  ShowCitList(state);
}

/**
 * @brief 刷新键盘扩展测试的连接状态
 * @param state CIT 页面状态
 */
void RefreshKeyboardTestData(CitViewState* state) {
  if (state == nullptr || !state->keyboard_test_active ||
      state->keyboard_expansion == nullptr ||
      state->keyboard_test_key_label == nullptr) {
    return;
  }

  hal::KeyboardExpansionStatus status;
  if (!state->keyboard_expansion->ReadKeyboardExpansionStatus(&status)) {
    lv_label_set_text(
        state->keyboard_test_key_label, "Keyboard status: unavailable");
    return;
  }

  switch (status.state) {
    case hal::KeyboardExpansionState::kScanning:
      lv_label_set_text(
          state->keyboard_test_key_label, "Keyboard status: initializing...");
      break;
    case hal::KeyboardExpansionState::kReady:
      if (!state->keyboard_test_key_received) {
        lv_label_set_text(state->keyboard_test_key_label,
            "Last pressed key: waiting\nF10: LED2; F11: LED3");
      }
      break;
    case hal::KeyboardExpansionState::kNotFound:
      lv_label_set_text(
          state->keyboard_test_key_label, "Keyboard status: not detected");
      CloseUnavailableKeyboardTest(state);
      return;
    case hal::KeyboardExpansionState::kDisconnected:
      lv_label_set_text(
          state->keyboard_test_key_label, "Keyboard status: disconnected");
      CloseUnavailableKeyboardTest(state);
      return;
    case hal::KeyboardExpansionState::kComponentFailure:
      lv_label_set_text(state->keyboard_test_key_label,
          "Keyboard status: initialization failed");
      CloseUnavailableKeyboardTest(state);
      return;
    case hal::KeyboardExpansionState::kDisabled:
      lv_label_set_text(
          state->keyboard_test_key_label, "Keyboard status: disabled");
      CloseUnavailableKeyboardTest(state);
      return;
    default:
      lv_label_set_text(
          state->keyboard_test_key_label, "Keyboard status: disabled");
      break;
  }
}

/**
 * @brief 点击键盘测试空白区域时取消输入框焦点并收起屏幕键盘
 * @param event LVGL 点击事件
 */
void KeyboardTestBackgroundClickedEventCallback(lv_event_t* event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED ||
      lv_event_get_target_obj(event) !=
          lv_event_get_current_target_obj(event)) {
    return;
  }

  auto* state = static_cast<CitViewState*>(lv_event_get_user_data(event));
  if (state == nullptr || !state->keyboard_test_active) {
    return;
  }
  DefocusSharedKeyboardTextAreas();
}

/**
 * @brief 获取测试状态对应的显示颜色
 * @param status 测试状态
 * @return 颜色值
 */
lv_color_t GetStatusColor(app::CitTestStatus status) {
  switch (status) {
    case app::CitTestStatus::kReady:
      return lv_color_hex(kReadyColor);
    case app::CitTestStatus::kFailed:
      return lv_color_hex(kFailedColor);
    case app::CitTestStatus::kPending:
      return lv_color_hex(kPendingColor);
  }
  return lv_color_hex(kPendingColor);
}

/**
 * @brief 获取测试状态对应的图标
 * @param status 测试状态
 * @return 字符串指针
 */
const char* GetStatusIcon(app::CitTestStatus status) {
  switch (status) {
    case app::CitTestStatus::kReady:
      return icon::kCheckCircle;
    case app::CitTestStatus::kFailed:
      return icon::kCancel;
    case app::CitTestStatus::kPending:
      return icon::kWarning;
  }
  return icon::kWarning;
}

/**
 * @brief 对齐列表行里的状态图标和名称
 * @param icon_label 状态图标标签
 * @param name_label 测试名称标签
 */
void AlignStatusLabels(lv_obj_t* icon_label, lv_obj_t* name_label) {
  if (icon_label == nullptr || name_label == nullptr) {
    return;
  }

  lv_obj_set_width(icon_label, kRowIconWidth);
  lv_obj_set_style_text_align(icon_label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
  lv_obj_align(icon_label, LV_ALIGN_LEFT_MID, kListHorizontalPadding, 0);
  lv_obj_align(
      name_label, LV_ALIGN_LEFT_MID, kListHorizontalPadding + kRowIconWidth, 0);
}

/**
 * @brief 获取状态图标使用的字体
 * @return 字体指针
 */
const lv_font_t* GetStatusIconFont() { return MaterialFillIconFont32(); }

/**
 * @brief 刷新列表页触摸测试触发状态
 * @param state CIT 页面状态
 */
void RefreshTouchState(CitViewState* state) {
  if (state == nullptr || state->lvgl_port == nullptr ||
      state->touch_was_seen) {
    return;
  }

  // CIT 只观察 LVGL 已采集的触摸，避免熄屏确认期间争用触摸硬件。
  hal::TouchPoint point;
  size_t point_count = 0;
  if (state->lvgl_port->ReadTouchPoints(&point, 1, &point_count)) {
    state->touch_was_seen = true;
  }
}

/**
 * @brief 向固定缓冲区安全追加格式化文本
 * @param text 显示文本
 * @param text_size 文本缓冲区大小
 * @param used 已使用长度
 * @param format 格式化字符串
 */
void AppendFormatted(
    char* text, size_t text_size, size_t* used, const char* format, ...) {
  if (text == nullptr || text_size == 0 || used == nullptr ||
      *used >= text_size) {
    return;
  }

  va_list args;
  va_start(args, format);
  const int written =
      std::vsnprintf(text + *used, text_size - *used, format, args);
  va_end(args);

  if (written <= 0) {
    return;
  }

  const size_t remaining = text_size - *used;
  *used += std::min(static_cast<size_t>(written), remaining - 1);
}

/**
 * @brief 更新当前多点触摸标记的位置和显示状态
 * @param state CIT 页面状态
 * @param points 触摸点数组
 * @param point_count 触摸点数量
 */
void UpdateTouchPointMarkers(
    CitViewState* state, const hal::TouchPoint* points, size_t point_count) {
  if (state == nullptr || state->touch_trace_surface == nullptr) {
    return;
  }

  const int32_t surface_width = lv_obj_get_width(state->touch_trace_surface);
  const int32_t surface_height = lv_obj_get_height(state->touch_trace_surface);
  if (surface_width <= 0 || surface_height <= 0) {
    return;
  }

  const int32_t max_x = std::max<int32_t>(0, surface_width - kTouchMarkerSize);
  const int32_t max_y = std::max<int32_t>(0, surface_height - kTouchMarkerSize);
  for (size_t i = 0; i < state->touch_point_markers.size(); ++i) {
    lv_obj_t* marker = state->touch_point_markers[i];
    if (marker == nullptr) {
      continue;
    }

    if (points == nullptr || i >= point_count) {
      lv_obj_add_flag(marker, LV_OBJ_FLAG_HIDDEN);
      continue;
    }

    int32_t x = points[i].x - kTouchMarkerSize / 2;
    int32_t y = points[i].y - kTouchMarkerSize / 2;
    x = std::min(std::max<int32_t>(x, 0), max_x);
    y = std::min(std::max<int32_t>(y, 0), max_y);

    lv_obj_remove_flag(marker, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_pos(marker, x, y);
  }
}

/**
 * @brief 刷新触摸测试页面的 10 点数据和压力值
 * @param state CIT 页面状态
 */
void RefreshTouchTestData(CitViewState* state) {
  if (state == nullptr || state->test_data_label == nullptr) {
    return;
  }

  std::array<hal::TouchPoint, kTouchDisplayPointCount> points = {};
  size_t point_count = 0;
  const bool touch_read = state->lvgl_port != nullptr &&
                          state->lvgl_port->ReadTouchPoints(
                              points.data(), points.size(), &point_count);
  if (touch_read) {
    state->touch_was_seen = point_count > 0;
  }

  UpdateTouchPointMarkers(state, points.data(), point_count);

  char text[768] = {};
  size_t used = 0;
  AppendFormatted(text, sizeof(text), &used,
      "touch data:\nactive: %u/%u\ntrace: %u\n",
      static_cast<unsigned>(point_count),
      static_cast<unsigned>(kTouchDisplayPointCount),
      static_cast<unsigned>(state->touch_trace_point_count));
  for (size_t i = 0; i < kTouchDisplayPointCount; ++i) {
    if (i < point_count) {
      AppendFormatted(text, sizeof(text), &used,
          "P%02u id:%02u x:%4d y:%4d p:%3u\n", static_cast<unsigned>(i + 1),
          static_cast<unsigned>(points[i].id), static_cast<int>(points[i].x),
          static_cast<int>(points[i].y),
          static_cast<unsigned>(points[i].pressure));
    } else {
      AppendFormatted(text, sizeof(text), &used,
          "P%02u id:-- x:---- y:---- p:---\n", static_cast<unsigned>(i + 1));
    }
  }

  lv_label_set_text(state->test_data_label, text);
}

/**
 * @brief 刷新扬声器测试播放状态
 * @param state CIT 页面状态
 */
void RefreshSpeakerTestData(CitViewState* state) {
  if (state == nullptr || state->test_data_label == nullptr) {
    return;
  }

  hal::SpeakerStatus status;
  if (state->audio == nullptr ||
      !state->audio->ReadSpeakerToneStatus(&status)) {
    lv_label_set_text(
        state->test_data_label, "speaker data:\nstatus: unsupported");
    return;
  }

  const char* state_text = "ready";
  if (status.running) {
    state_text = "playing built-in notification audio";
  } else if (status.completed) {
    state_text = status.success ? "playback complete" : "playback failed";
  }

  char text[192] = {};
  std::snprintf(text, sizeof(text),
      "speaker data:\n"
      "status: %s\n"
      "audio: 44.1 kHz / 16-bit / stereo\n"
      "written: %u/%u bytes",
      state_text, static_cast<unsigned int>(status.bytes_written),
      static_cast<unsigned int>(status.total_bytes));
  lv_label_set_text(state->test_data_label, text);
}

/**
 * @brief 刷新麦克风测试数据和指针
 * @param state CIT 页面状态
 */
void RefreshMicrophoneTestData(CitViewState* state) {
  if (state == nullptr || state->test_data_label == nullptr) {
    return;
  }

  hal::MicrophoneStatus status;
  if (state->audio == nullptr || !state->audio->ReadMicrophoneStatus(&status)) {
    lv_label_set_text(
        state->test_data_label, "microphone data:\nstatus: unsupported");
    return;
  }
  if (!status.running && state->audio->StartMicrophone()) {
    state->audio->ReadMicrophoneStatus(&status);
  }

  if (state->microphone_scale != nullptr &&
      state->microphone_needle != nullptr) {
    lv_anim_delete(state, SetMicrophoneNeedleValue);
    lv_anim_t animation;
    lv_anim_init(&animation);
    lv_anim_set_var(&animation, state);
    lv_anim_set_exec_cb(&animation, SetMicrophoneNeedleValue);
    lv_anim_set_values(
        &animation, state->microphone_display_level, status.level_percent);
    lv_anim_set_time(&animation, kMicrophoneNeedleAnimationMs);
    lv_anim_set_path_cb(&animation, lv_anim_path_ease_out);
    lv_anim_start(&animation);
  }

  if (state->microphone_adc_to_dac_switch != nullptr &&
      !status.adc_to_dac_enabled &&
      lv_obj_has_state(state->microphone_adc_to_dac_switch, LV_STATE_CHECKED)) {
    lv_obj_remove_state(state->microphone_adc_to_dac_switch, LV_STATE_CHECKED);
  }
  char text[192] = {};
  std::snprintf(text, sizeof(text),
      "microphone data:\n"
      "status: %s  level: %d%%\n"
      "peak: %d",
      status.running ? "listening" : "stopped", status.level_percent,
      status.peak_sample);
  lv_label_set_text(state->test_data_label, text);
}

/**
 * @brief 获取 GPS 测试页面使用的星座名称
 * @param constellation 星座类型
 * @param short_name 是否使用适合表格列宽的缩写
 * @return 星座显示文本；未知星座返回 --
 */
const char* GpsConstellationName(hal::GpsConstellation constellation,
    bool short_name = false) {
  switch (constellation) {
    case hal::GpsConstellation::kGps:
      return "GPS";
    case hal::GpsConstellation::kBeidou:
      return "BDS";
    case hal::GpsConstellation::kGlonass:
      return short_name ? "GLO" : "GLONASS";
    case hal::GpsConstellation::kGalileo:
      return short_name ? "GAL" : "Galileo";
    case hal::GpsConstellation::kQzss:
      return "QZSS";
    case hal::GpsConstellation::kSbas:
      return "SBAS";
    case hal::GpsConstellation::kNavic:
      return "NavIC";
    default:
      return "--";
  }
}

/**
 * @brief 追加一行参与定位和可见卫星数量，未知数量显示 --
 * @param text 目标文本缓冲区
 * @param size 目标缓冲区容量，单位为字节
 * @param used 缓冲区已用长度，追加后更新
 * @param name 统计项名称，如 Satellites 或 GPS
 * @param used_ready 参与定位数量是否有效
 * @param used_count 参与定位的卫星数
 * @param visible_ready 可见数量是否有效
 * @param visible_count 可见卫星数
 */
void AppendGpsSatelliteCounts(char* text, size_t size, size_t* used,
    const char* name, bool used_ready, unsigned int used_count,
    bool visible_ready, unsigned int visible_count) {
  char used_text[12] = "--";
  char visible_text[12] = "--";
  if (used_ready) {
    std::snprintf(used_text, sizeof(used_text), "%u", used_count);
  }
  if (visible_ready) {
    std::snprintf(visible_text, sizeof(visible_text), "%u", visible_count);
  }
  AppendFormatted(text, size, used, "%s: %s used / %s visible\n",
      name, used_text, visible_text);
}

/**
 * @brief 仅在文本变化时更新 GPS 数据标签
 * @param label 已创建的标签对象
 * @param text 待显示的文本
 */
void SetGpsLabelText(lv_obj_t* label, const char* text) {
  if (std::strcmp(lv_label_get_text(label), text) != 0) {
    lv_label_set_text(label, text);
  }
}

/**
 * @brief 更新已有的卫星统计和 20 行列表标签，保留页面滚动位置
 * @param state 已创建卫星信息控件的 CIT 页面状态
 * @param status 最新 GPS 状态；为 nullptr 时显示未知统计和占位行
 */
void RefreshGpsSatelliteData(CitViewState* state, const hal::GpsStatus* status) {
  if (state->gps_satellite_summary == nullptr) {
    return;
  }
  char text[768] = {};
  size_t used = 0;
  AppendGpsSatelliteCounts(text, sizeof(text), &used, "Satellites",
      status != nullptr && status->satellites_used_ready,
      status != nullptr ? status->satellites_used : 0,
      status != nullptr && status->satellites_in_view_ready,
      status != nullptr ? status->satellites_in_view : 0);
  for (size_t i = 1; i < hal::kGpsConstellationCount; ++i) {
    const auto constellation = static_cast<hal::GpsConstellation>(i);
    const hal::GpsConstellationStatus counts =
        status != nullptr ? status->constellations[i] : hal::GpsConstellationStatus{};
    if (i > static_cast<size_t>(hal::GpsConstellation::kGlonass) &&
        counts.used == 0 && counts.visible == 0) {
      continue;
    }
    AppendGpsSatelliteCounts(text, sizeof(text), &used,
        GpsConstellationName(constellation), counts.used_ready, counts.used,
        counts.visible_ready, counts.visible);
  }
  if (status != nullptr && status->strongest_satellite_ready) {
    AppendFormatted(text, sizeof(text), &used, "Strongest: %s %02u, %d dB-Hz",
        GpsConstellationName(status->strongest_satellite_constellation, true),
        static_cast<unsigned int>(status->strongest_satellite_id),
        static_cast<int>(status->strongest_satellite_cn0));
  } else {
    AppendFormatted(text, sizeof(text), &used, "Strongest: --");
  }
  SetGpsLabelText(state->gps_satellite_summary, text);
  for (size_t i = 0; i < state->gps_satellite_rows.size(); ++i) {
    const auto& cells = state->gps_satellite_rows[i];
    if (status == nullptr || i >= status->satellite_display_count) {
      for (size_t column = 1; column < cells.size(); ++column) {
        SetGpsLabelText(cells[column], "--");
      }
      continue;
    }
    const auto& satellite = status->satellites[i];
    SetGpsLabelText(cells[1],
        GpsConstellationName(satellite.constellation, true));
    char value[24];
    std::snprintf(value, sizeof(value), "%02u",
        static_cast<unsigned int>(satellite.id));
    SetGpsLabelText(cells[2], value);
    if (satellite.cn0_ready) {
      std::snprintf(value, sizeof(value), "%u dB-Hz",
          static_cast<unsigned int>(satellite.cn0));
      SetGpsLabelText(cells[3], value);
    } else {
      SetGpsLabelText(cells[3], "--");
    }
    SetGpsLabelText(cells[4], satellite.used_ready
        ? (satellite.used ? "Used" : "Visible") : "--");
  }
}

/**
 * @brief 更新经纬度的度、分、合成值和方向，无效字段显示 -- 占位
 * @param state 已创建坐标标签的 CIT 页面状态
 * @param status 最新 GPS 状态；为空或坐标无效时保留字段名称及占位符
 */
void RefreshGpsCoordinates(CitViewState* state, const hal::GpsStatus* status) {
  constexpr const char* kNames[] = {"lat", "lon"};
  for (size_t i = 0; i < state->gps_coordinate_labels.size(); ++i) {
    lv_obj_t* label = state->gps_coordinate_labels[i];
    if (label == nullptr) {
      continue;
    }
    const hal::GpsCoordinate* coordinate = status == nullptr ? nullptr
        : (i == 0 ? &status->latitude : &status->longitude);
    char values[4][32] = {"--", "--", "--", "--"};
    if (coordinate != nullptr && coordinate->ready) {
      std::snprintf(values[0], sizeof(values[0]), "%u",
          static_cast<unsigned int>(coordinate->degrees));
      std::snprintf(values[1], sizeof(values[1]), "%.6f", coordinate->minutes);
      std::snprintf(values[2], sizeof(values[2]), "%.8f",
          coordinate->degrees_minutes);
      std::snprintf(values[3], sizeof(values[3]), "%s",
          coordinate->direction[0] == '\0' ? "--" : coordinate->direction);
    }
    char text[256];
    std::snprintf(text, sizeof(text),
        "%s degrees: %s\n%s minutes: %s\n"
        "%s degrees_minutes: %s\n%s direction: %s",
        kNames[i], values[0], kNames[i], values[1],
        kNames[i], values[2], kNames[i], values[3]);
    SetGpsLabelText(label, text);
  }
}

/**
 * @brief 刷新 GPS 测试页面的 GNSS 定位数据
 * @param state CIT 页面状态
 */
void RefreshGpsTestData(CitViewState* state) {
  if (state == nullptr || state->test_data_label == nullptr) {
    return;
  }

  if (state->gps == nullptr) {
    lv_label_set_text(state->test_data_label, "GPS data:\nstatus: unsupported");
    return;
  }

  const bool start_failed =
      state->gps_session == nullptr ||
      state->gps_session->start_failed.load(std::memory_order_acquire);
  if (start_failed) {
    lv_label_set_text(
        state->test_data_label, "GPS data:\nstatus: start failed");
    return;
  }
  if (!state->gps_session->started.load(std::memory_order_acquire)) {
    lv_label_set_text(state->test_data_label, "GPS data:\nstatus: starting");
    return;
  }

  GpsSample sample;
  if (state->gps_session->sample_queue != nullptr &&
      xQueueReceive(state->gps_session->sample_queue, &sample, 0) == pdTRUE) {
    state->gps_status_valid = sample.valid;
    if (sample.valid) {
      state->gps_status = sample.status;
      if (sample.status.update_interval_ms > 0) {
        state->gps_update_interval_ms = sample.status.update_interval_ms;
      }
    }
  }
  RefreshGpsCoordinates(state,
      state->gps_status_valid ? &state->gps_status : nullptr);
  RefreshGpsSatelliteData(state,
      state->gps_status_valid ? &state->gps_status : nullptr);
  if (!state->gps_status_valid) {
    const bool read_failed =
        state->gps_session->read_failed.load(std::memory_order_acquire);
    lv_label_set_text(state->test_data_label,
        read_failed ? "GPS data:\nstatus: read failed"
                    : "GPS data:\nstatus: waiting for module data");
    return;
  }

  const hal::GpsStatus& status = state->gps_status;
  if (status.running && !state->gps_positioned) {
    state->gps_elapsed_ms += kCitRefreshPeriodMs;
    if (status.positioned) {
      state->gps_positioned = true;
    }
  }

  const char* status_text = "waiting for module data";
  if (!status.running) {
    status_text = "stopped";
  } else if (status.data_ready && status.parse_success) {
    status_text = "GNSS parsed";
  } else if (status.data_ready) {
    status_text = "waiting for valid GNSS data";
  }

  char text[2048] = {};
  size_t used = 0;
  AppendFormatted(text, sizeof(text), &used,
      "GPS data:\nstatus: %s\n%s: %d s\nread bytes: %u\n", status_text,
      state->gps_positioned ? "location found time" : "getting location time",
      (state->gps_elapsed_ms + 999) / 1000,
      static_cast<unsigned int>(status.bytes_read));
  AppendFormatted(text, sizeof(text), &used,
      "update interval: %u ms\n"
      "location status: %s\n"
      "mode: %s  nav: %s\n\n",
      static_cast<unsigned int>(state->gps_update_interval_ms),
      status.location_status[0] == '\0' ? "--" : status.location_status,
      status.mode_indicator[0] == '\0' ? "--" : status.mode_indicator,
      status.navigational_status[0] == '\0' ? "--"
                                            : status.navigational_status);

  char fix_quality_text[16] = "--";
  char fix_mode_text[16] = "--";
  char hdop_text[16] = "--";
  char pdop_text[16] = "--";
  char vdop_text[16] = "--";
  if (status.fix_quality_ready) {
    std::snprintf(fix_quality_text, sizeof(fix_quality_text), "%u",
        static_cast<unsigned int>(status.fix_quality));
  }
  if (status.fix_mode_ready) {
    std::snprintf(fix_mode_text, sizeof(fix_mode_text), "%u",
        static_cast<unsigned int>(status.fix_mode));
  }
  if (status.hdop_ready) {
    std::snprintf(hdop_text, sizeof(hdop_text), "%.2f", status.hdop);
  }
  if (status.pdop_ready) {
    std::snprintf(pdop_text, sizeof(pdop_text), "%.2f", status.pdop);
  }
  if (status.vdop_ready) {
    std::snprintf(vdop_text, sizeof(vdop_text), "%.2f", status.vdop);
  }

  AppendFormatted(text, sizeof(text), &used, "fix quality: %s\nfix mode: %s\n",
      fix_quality_text, fix_mode_text);
  AppendFormatted(text, sizeof(text), &used, "HDOP: %s  PDOP: %s  VDOP: %s\n",
      hdop_text, pdop_text, vdop_text);
  if (status.altitude_ready) {
    AppendFormatted(text, sizeof(text), &used, "altitude: %.2f %s\n",
        status.altitude,
        status.altitude_unit[0] == '\0' ? "m" : status.altitude_unit);
  } else {
    AppendFormatted(text, sizeof(text), &used, "altitude: --\n");
  }
  if (status.speed_ready) {
    AppendFormatted(text, sizeof(text), &used, "speed: %.2f km/h  %.2f kn\n",
        status.speed_kmh, status.speed_knots);
  } else {
    AppendFormatted(text, sizeof(text), &used, "speed: --\n");
  }
  if (status.course_ready) {
    AppendFormatted(text, sizeof(text), &used, "course: %.2f deg\n\n",
        status.course_degree);
  } else {
    AppendFormatted(text, sizeof(text), &used, "course: --\n\n");
  }

  if (status.utc.ready) {
    AppendFormatted(text, sizeof(text), &used, "utc: %02u:%02u:%05.2f\n",
        static_cast<unsigned int>(status.utc.hour),
        static_cast<unsigned int>(status.utc.minute), status.utc.second);
  } else {
    AppendFormatted(text, sizeof(text), &used, "utc: --\n");
  }

  if (status.date.ready) {
    AppendFormatted(text, sizeof(text), &used, "date: %04u-%02u-%02u\n",
        static_cast<unsigned int>(status.date.year),
        static_cast<unsigned int>(status.date.month),
        static_cast<unsigned int>(status.date.day));
  } else {
    AppendFormatted(text, sizeof(text), &used, "date: --\n");
  }

  lv_label_set_text(state->test_data_label, text);
}

/**
 * @brief 将 RTC 星期数字转换为显示文本
 * @param week 星期数字
 * @return 星期文本
 */
const char* RtcWeekName(uint8_t week) {
  switch (week) {
    case 0:
      return "Sun";
    case 1:
      return "Mon";
    case 2:
      return "Tue";
    case 3:
      return "Wed";
    case 4:
      return "Thu";
    case 5:
      return "Fri";
    case 6:
      return "Sat";
    default:
      return "unknown";
  }
}

/**
 * @brief 刷新 PCF8563 RTC 日期时间和完整性状态
 * @param state CIT 页面状态
 */
void RefreshRtcTestData(CitViewState* state) {
  if (state == nullptr || state->test_data_label == nullptr) {
    return;
  }

  if (state->rtc == nullptr) {
    lv_label_set_text(state->test_data_label, "RTC data:\nstatus: unsupported");
    return;
  }

  const uint32_t now_ms =
      static_cast<uint32_t>(xTaskGetTickCount() * portTICK_PERIOD_MS);
  if (!state->rtc_read_attempted ||
      now_ms - state->rtc_last_read_ms >= kRtcRefreshPeriodMs) {
    hal::RtcStatus status;
    state->rtc_status_valid = state->rtc->ReadRtcStatus(&status);
    state->rtc_read_attempted = true;
    state->rtc_last_read_ms = now_ms;
    if (state->rtc_status_valid) {
      state->rtc_status = status;
    }
  }

  if (!state->rtc_status_valid) {
    lv_label_set_text(state->test_data_label, "RTC data:\nstatus: read failed");
    return;
  }

  const hal::RtcStatus& status = state->rtc_status;
  char text[320] = {};
  std::snprintf(text, sizeof(text),
      "RTC data:\n"
      "status: %s\n"
      "clock integrity: %s\n"
      "\n"
      "date: %04u/%02u/%02u\n"
      "time: %02u:%02u:%02u\n"
      "week: %s",
      status.ready ? "ready" : "not ready",
      status.clock_integrity ? "valid" : "not guaranteed",
      static_cast<unsigned int>(status.year),
      static_cast<unsigned int>(status.month),
      static_cast<unsigned int>(status.day),
      static_cast<unsigned int>(status.hour),
      static_cast<unsigned int>(status.minute),
      static_cast<unsigned int>(status.second), RtcWeekName(status.week));
  lv_label_set_text(state->test_data_label, text);
}

/**
 * @brief 格式化打包后的 MAC 地址
 * @param mac_address 打包后的 MAC 地址
 * @param buffer 输出缓冲区
 * @param size 输出缓冲区大小
 */
void FormatPackedMacAddress(uint64_t mac_address, char* buffer, size_t size) {
  if (buffer == nullptr || size == 0) {
    return;
  }

  if (mac_address == 0) {
    std::snprintf(buffer, size, "waiting");
    return;
  }

  std::snprintf(buffer, size, "%02X:%02X:%02X:%02X:%02X:%02X",
      static_cast<unsigned int>((mac_address >> 40) & 0xFF),
      static_cast<unsigned int>((mac_address >> 32) & 0xFF),
      static_cast<unsigned int>((mac_address >> 24) & 0xFF),
      static_cast<unsigned int>((mac_address >> 16) & 0xFF),
      static_cast<unsigned int>((mac_address >> 8) & 0xFF),
      static_cast<unsigned int>(mac_address & 0xFF));
}

/**
 * @brief 格式化 ESP IPv4 地址
 * @param address IPv4 地址原始值
 * @param buffer 输出缓冲区
 * @param size 输出缓冲区大小
 */
void FormatIpv4Address(uint32_t address, char* buffer, size_t size) {
  if (buffer == nullptr || size == 0) {
    return;
  }

  if (address == 0) {
    std::snprintf(buffer, size, "--");
    return;
  }

  std::snprintf(buffer, size, "%u.%u.%u.%u",
      static_cast<unsigned int>(address & 0xFF),
      static_cast<unsigned int>((address >> 8) & 0xFF),
      static_cast<unsigned int>((address >> 16) & 0xFF),
      static_cast<unsigned int>((address >> 24) & 0xFF));
}

/**
 * @brief 刷新以太网链路和 DHCP 状态
 * @param state CIT 页面状态
 */
void RefreshEthernetTestData(CitViewState* state) {
  if (state == nullptr || state->test_data_label == nullptr) {
    return;
  }

  hal::EthernetStatus status;
  if (state->ethernet == nullptr ||
      !state->ethernet->ReadEthernetStatus(&status)) {
    lv_label_set_text(
        state->test_data_label, "Ethernet data:\nstatus: unsupported");
    return;
  }

  const char* status_text = "idle";
  if (status.init_task_running) {
    status_text = "initializing";
  } else if (status.start_failed) {
    status_text = "start failed";
  } else if (status.running) {
    status_text = "started";
  } else if (status.driver_initialized) {
    status_text = "driver ready";
  }

  const char* dhcp_text = "no link";
  if (status.got_ip) {
    dhcp_text = "got ip";
  } else if (status.link_up) {
    dhcp_text = "waiting";
  }

  char mac_address[24] = {};
  char ip_address[20] = {};
  char netmask[20] = {};
  char gateway[20] = {};
  FormatPackedMacAddress(status.mac_address, mac_address, sizeof(mac_address));
  FormatIpv4Address(status.ip_address, ip_address, sizeof(ip_address));
  FormatIpv4Address(status.netmask, netmask, sizeof(netmask));
  FormatIpv4Address(status.gateway, gateway, sizeof(gateway));

  char text[640] = {};
  size_t used = 0;
  AppendFormatted(text, sizeof(text), &used,
      "Ethernet data:\n"
      "status: %s\n"
      "port count: %d\n"
      "cable: %s\n"
      "dhcp: %s\n"
      "\n"
      "mac:\n"
      "     %s\n"
      "ip:\n"
      "     %s\n"
      "mask:\n"
      "     %s\n"
      "gateway:\n"
      "     %s",
      status_text, status.port_count, status.link_up ? "inserted" : "removed",
      dhcp_text, mac_address, ip_address, netmask, gateway);
  if (status.start_failed && status.last_error != ESP_OK) {
    AppendFormatted(text, sizeof(text), &used, "\nerror: %s (%#X)",
        esp_err_to_name(static_cast<esp_err_t>(status.last_error)),
        static_cast<unsigned int>(status.last_error));
  }

  lv_label_set_text(state->test_data_label, text);
}

/**
 * @brief 格式化 WiFi SNTP 获取到的北京时间
 * @param unix_time UTC Unix 时间戳
 * @param buffer 输出缓冲区
 * @param size 输出缓冲区大小
 */
void FormatWifiChinaTime(int64_t unix_time, char* buffer, size_t size) {
  if (buffer == nullptr || size == 0) {
    return;
  }

  if (unix_time <= 0) {
    std::snprintf(buffer, size, "--");
    return;
  }

  const std::time_t adjusted_time =
      static_cast<std::time_t>(unix_time + 8 * 60 * 60);
  std::tm time_info = {};
  if (gmtime_r(&adjusted_time, &time_info) == nullptr ||
      std::strftime(buffer, size, "%Y-%m-%d %H:%M:%S", &time_info) == 0) {
    std::snprintf(buffer, size, "--");
  }
}

/**
 * @brief 刷新 WiFi 获取时间测试的连接、DHCP 和 SNTP 状态
 * @param state CIT 页面状态
 */
void RefreshWifiTestData(CitViewState* state) {
  if (state == nullptr || state->test_data_label == nullptr) {
    return;
  }

  hal::WifiStatus status;
  if (state->wifi == nullptr || !state->wifi->ReadWifiStatus(&status)) {
    lv_label_set_text(
        state->test_data_label, "WIFI time data:\nstatus: unsupported");
    return;
  }

  const char* status_text = "idle";
  if (status.init_task_running) {
    status_text = "initializing";
  } else if (status.start_failed) {
    status_text = "connect failed";
  } else if (status.time_synced) {
    status_text = "time synced";
  } else if (status.time_sync_started) {
    status_text = "syncing time";
  } else if (status.got_ip) {
    status_text = "got ip";
  } else if (status.connected) {
    status_text = "waiting dhcp";
  } else if (status.running) {
    status_text = "connecting";
  } else if (status.driver_initialized) {
    status_text = "driver ready";
  }

  const char* dhcp_text = "waiting";
  if (status.got_ip) {
    dhcp_text = "got ip";
  } else if (!status.connected) {
    dhcp_text = "no link";
  }

  char mac_address[24] = {};
  char ip_address[20] = {};
  char netmask[20] = {};
  char gateway[20] = {};
  char china_time[32] = {};
  char sync_age[16] = {};
  FormatPackedMacAddress(status.mac_address, mac_address, sizeof(mac_address));
  FormatIpv4Address(status.ip_address, ip_address, sizeof(ip_address));
  FormatIpv4Address(status.netmask, netmask, sizeof(netmask));
  FormatIpv4Address(status.gateway, gateway, sizeof(gateway));
  FormatWifiChinaTime(status.unix_time, china_time, sizeof(china_time));
  if (status.time_synced) {
    std::snprintf(sync_age, sizeof(sync_age), "%lu s",
        static_cast<unsigned long>(status.time_sync_age_s));
  } else {
    std::snprintf(sync_age, sizeof(sync_age), "--");
  }

  char text[800] = {};
  size_t used = 0;
  AppendFormatted(text, sizeof(text), &used,
      "WIFI time data:\n"
      "status: %s\n"
      "wifi: %s\n"
      "ssid: %s\n"
      "connect: %s\n"
      "dhcp: %s\n"
      "retry: %d\n"
      "\n"
      "signal:\n"
      "     rssi: %d dBm\n"
      "     channel: %d\n"
      "mac:\n"
      "     %s\n"
      "ip:\n"
      "     %s\n"
      "mask:\n"
      "     %s\n"
      "gateway:\n"
      "     %s\n"
      "\n"
      "time:\n"
      "     network: %s\n"
      "     sync age: %s",
      status_text, status.running ? "on" : "off",
      status.ssid[0] == '\0' ? "--" : status.ssid,
      status.connected ? "connected" : "disconnected", dhcp_text,
      status.retry_count, status.rssi, status.channel, mac_address, ip_address,
      netmask, gateway, china_time, sync_age);

  if (status.start_failed) {
    AppendFormatted(text, sizeof(text), &used, "\nerror: %s (%#X)\nreason: %d",
        esp_err_to_name(static_cast<esp_err_t>(status.last_error)),
        static_cast<unsigned int>(status.last_error), status.disconnect_reason);
  }

  lv_label_set_text(state->test_data_label, text);
}

/**
 * @brief 获取 NFC 技术的测试页面文本
 * @param technology NFC 技术
 * @return 静态文本
 */
const char* NfcTechnologyText(hal::NfcTechnology technology) {
  switch (technology) {
    case hal::NfcTechnology::kTypeA:
      return "NFC-A";
    case hal::NfcTechnology::kTypeB:
      return "NFC-B";
    case hal::NfcTechnology::kTypeF:
      return "NFC-F";
    case hal::NfcTechnology::kTypeV:
      return "NFC-V";
    case hal::NfcTechnology::kSt25Tb:
      return "ST25TB";
    case hal::NfcTechnology::kUnknown:
      return "unknown";
  }
  return "unknown";
}

/**
 * @brief 获取 NFC Forum 标签类型的测试页面文本
 * @param type 标签类型
 * @return 静态文本
 */
const char* NfcTagTypeText(hal::NfcTagType type) {
  switch (type) {
    case hal::NfcTagType::kType1:
      return "Type 1 Tag";
    case hal::NfcTagType::kType2:
      return "Type 2 Tag";
    case hal::NfcTagType::kType3:
      return "Type 3 Tag";
    case hal::NfcTagType::kType4:
      return "Type 4 Tag";
    case hal::NfcTagType::kType5:
      return "Type 5 Tag";
    case hal::NfcTagType::kPeerToPeer:
      return "peer-to-peer";
    case hal::NfcTagType::kProprietary:
      return "proprietary";
    case hal::NfcTagType::kUnknown:
      return "unknown";
  }
  return "unknown";
}

/**
 * @brief 获取 NFC 激活接口的测试页面文本
 * @param rf_interface 激活接口
 * @return 静态文本
 */
const char* NfcRfInterfaceText(hal::NfcRfInterface rf_interface) {
  switch (rf_interface) {
    case hal::NfcRfInterface::kRf:
      return "RF";
    case hal::NfcRfInterface::kIsoDep:
      return "ISO-DEP";
    case hal::NfcRfInterface::kNfcDep:
      return "NFC-DEP";
    case hal::NfcRfInterface::kUnknown:
      return "unknown";
  }
  return "unknown";
}

/**
 * @brief 获取 NDEF 记录类型的测试页面文本
 * @param type NDEF 记录类型
 * @return 静态文本
 */
const char* NfcNdefRecordTypeText(hal::NfcNdefRecordType type) {
  switch (type) {
    case hal::NfcNdefRecordType::kText:
      return "text";
    case hal::NfcNdefRecordType::kUri:
      return "URI";
    case hal::NfcNdefRecordType::kUnsupported:
      return "unsupported";
    case hal::NfcNdefRecordType::kNone:
      return "none";
  }
  return "none";
}

/**
 * @brief 追加当前标签技术特有的关键协议字段
 * @param status NFC 状态
 * @param text 显示文本
 * @param text_size 文本缓冲区大小
 * @param used 已使用长度
 */
void AppendNfcProtocolDetails(
    const hal::NfcStatus& status, char* text, size_t text_size, size_t* used) {
  switch (status.technology) {
    case hal::NfcTechnology::kTypeA:
      AppendFormatted(text, text_size, used, "ATQA: 0x%04X\nSAK: 0x%02X\n",
          static_cast<unsigned>(status.atqa),
          static_cast<unsigned>(status.sak));
      break;
    case hal::NfcTechnology::kTypeB:
      AppendFormatted(text, text_size, used, "AFI: 0x%02X\n",
          static_cast<unsigned>(status.afi));
      break;
    case hal::NfcTechnology::kTypeF:
      AppendFormatted(text, text_size, used, "system code: 0x%04X\n",
          static_cast<unsigned>(status.system_code));
      break;
    case hal::NfcTechnology::kTypeV:
      AppendFormatted(text, text_size, used,
          "DSFID: 0x%02X\nmanufacturer: 0x%02X\n",
          static_cast<unsigned>(status.dsfid),
          static_cast<unsigned>(status.manufacturer_code));
      break;
    case hal::NfcTechnology::kSt25Tb:
      AppendFormatted(text, text_size, used, "chip ID: 0x%02X\n",
          static_cast<unsigned>(status.chip_id));
      break;
    case hal::NfcTechnology::kUnknown:
      break;
  }
}

/**
 * @brief 追加 Type 2 标签的容量和 NDEF 内容摘要
 * @param status NFC 状态
 * @param text 显示文本
 * @param text_size 文本缓冲区大小
 * @param used 已使用长度
 */
void AppendNfcNdefDetails(
    const hal::NfcStatus& status, char* text, size_t text_size, size_t* used) {
  if (status.tag_type != hal::NfcTagType::kType2) {
    return;
  }
  if (!status.ndef_formatted) {
    AppendFormatted(text, text_size, used, "NDEF format: no\n");
  } else {
    AppendFormatted(text, text_size, used,
        "NDEF format: yes\ncapacity: %u bytes\naccess: %s\n"
        "NDEF message: %s\n",
        static_cast<unsigned>(status.memory_capacity_bytes),
        status.read_only ? "read-only" : "read/write",
        status.ndef_present ? "present" : "none");
  }

  if (status.ndef_present) {
    AppendFormatted(text, text_size, used,
        "NDEF size: %u bytes\nrecord type: %s\n",
        static_cast<unsigned>(status.ndef_message_length),
        NfcNdefRecordTypeText(status.ndef_record_type));
    if (status.ndef_language[0] != '\0') {
      AppendFormatted(
          text, text_size, used, "language: %s\n", status.ndef_language);
    }
    const char* content = status.content;
    if (status.ndef_record_type == hal::NfcNdefRecordType::kUnsupported) {
      content = "(not decoded)";
    } else if (status.content[0] == '\0') {
      content = "(empty)";
    }
    AppendFormatted(text, text_size, used, "content: %s\n", content);
  }
  if (status.content_truncated) {
    AppendFormatted(text, text_size, used, "content scan: limited\n");
  }
  if (status.content_error != 0) {
    AppendFormatted(
        text, text_size, used, "content error: %d\n", status.content_error);
  }
}

/**
 * @brief 获取蜂窝注册状态的测试页面文本
 * @param registration 注册状态
 * @return 静态文本
 */
const char* CellularRegistrationText(
    hal::CellularRegistrationState registration) {
  switch (registration) {
    case hal::CellularRegistrationState::kNotRegistered:
      return "not registered";
    case hal::CellularRegistrationState::kRegisteredHome:
      return "registered home";
    case hal::CellularRegistrationState::kSearching:
      return "searching";
    case hal::CellularRegistrationState::kDenied:
      return "denied";
    case hal::CellularRegistrationState::kRegisteredRoaming:
      return "registered roaming";
    case hal::CellularRegistrationState::kUnknown:
      return "unknown";
  }
  return "unknown";
}

/**
 * @brief 获取 SIM 卡状态的测试页面文本
 * @param state SIM 卡状态
 * @return 静态文本
 */
const char* CellularSimStateText(hal::CellularSimState state) {
  switch (state) {
    case hal::CellularSimState::kReady:
      return "ready";
    case hal::CellularSimState::kPinRequired:
      return "PIN required";
    case hal::CellularSimState::kPukRequired:
      return "PUK required";
    case hal::CellularSimState::kBlocked:
      return "blocked";
    case hal::CellularSimState::kFailure:
      return "failure";
    case hal::CellularSimState::kUnavailable:
      return "not ready";
    case hal::CellularSimState::kUnknown:
      return "checking";
  }
  return "unknown";
}

/**
 * @brief 获取蜂窝测试当前阶段的页面文本
 * @param status 蜂窝状态快照
 * @return 静态文本
 */
const char* CellularTestStageText(const hal::CellularStatus& status) {
  if (!status.powered) {
    return "starting modem";
  }
  if (status.sim_state == hal::CellularSimState::kUnknown) {
    return "checking SIM";
  }
  if (status.sim_state == hal::CellularSimState::kPinRequired) {
    return "waiting for SIM PIN";
  }
  if (status.sim_state == hal::CellularSimState::kPukRequired) {
    return "SIM PUK required";
  }
  if (status.sim_state == hal::CellularSimState::kBlocked) {
    return "SIM locked";
  }
  if (status.sim_state != hal::CellularSimState::kReady) {
    return "SIM unavailable";
  }
  if (status.registration != hal::CellularRegistrationState::kRegisteredHome &&
      status.registration !=
          hal::CellularRegistrationState::kRegisteredRoaming) {
    if (status.registration == hal::CellularRegistrationState::kDenied ||
        status.registration_outcome == hal::CellularRegistrationState::kDenied) {
      return "registration denied";
    }
    if (status.registration == hal::CellularRegistrationState::kSearching) {
      return "searching for network";
    }
    if (status.registration_outcome != hal::CellularRegistrationState::kUnknown) {
      return "registration lost";
    }
    if (status.registration == hal::CellularRegistrationState::kNotRegistered) {
      return "waiting for next network search";
    }
    return "waiting for registration";
  }
  return status.network_time_ready ? "complete" : "reading network time";
}

/**
 * @brief 将 NFC 标识符格式化为十六进制文本
 * @param status NFC 状态
 * @param output 输出缓冲区
 * @param output_size 输出缓冲区容量
 */
void FormatNfcIdentifier(
    const hal::NfcStatus& status, char* output, size_t output_size) {
  if (output == nullptr || output_size == 0) {
    return;
  }
  output[0] = '\0';
  size_t used = 0;
  for (size_t index = 0; index < status.identifier_length; ++index) {
    const int written = std::snprintf(output + used, output_size - used,
        "%s%02X", index == 0 ? "" : ":", status.identifier[index]);
    if (written < 0 || static_cast<size_t>(written) >= output_size - used) {
      output[output_size - 1] = '\0';
      break;
    }
    used += static_cast<size_t>(written);
  }
}

/**
 * @brief 刷新扩展外设测试数据
 * @param state CIT 页面状态
 * @param entry 当前测试项
 */
void RefreshPeripheralTestData(
    CitViewState* state, const app::CitTestEntry& entry) {
  if (state == nullptr || state->test_data_label == nullptr) {
    return;
  }
  char text[1536] = {};
  if (IsEntryId(entry, "nfc")) {
    if (state->keyboard_expansion != nullptr &&
        !IsKeyboardExpansionNfcReady(state)) {
      lv_label_set_text(state->test_data_label,
          "ST25R3916 NFC data:\nstatus: keyboard expansion disconnected");
      CloseUnavailableKeyboardExpansionNfcTest(state);
      return;
    }
    hal::NfcStatus nfc_status;
    const bool status_valid =
        state->nfc != nullptr && state->nfc->ReadNfcStatus(&nfc_status);
    if (!status_valid) {
      lv_label_set_text(
          state->test_data_label, "ST25R3916 NFC data:\nstatus: read failed");
      return;
    }
    char identifier[hal::kNfcIdentifierCapacity * 3] = {};
    FormatNfcIdentifier(nfc_status, identifier, sizeof(identifier));
    size_t used = 0;
    AppendFormatted(text, sizeof(text), &used,
        "ST25R3916 NFC data:\nhardware: %s\npolling: %s\ncard: %s\n",
        nfc_status.hardware_ready ? "ready" : "not ready",
        nfc_status.polling ? "active" : "stopped",
        nfc_status.card_present ? "present" : "none");
    if (nfc_status.card_present) {
      AppendFormatted(text, sizeof(text), &used,
          "technology: %s\ntag type: %s\ninterface: %s\nUID: %s\n",
          NfcTechnologyText(nfc_status.technology),
          NfcTagTypeText(nfc_status.tag_type),
          NfcRfInterfaceText(nfc_status.rf_interface),
          identifier[0] == '\0' ? "-" : identifier);
      AppendNfcProtocolDetails(nfc_status, text, sizeof(text), &used);
      AppendNfcNdefDetails(nfc_status, text, sizeof(text), &used);
    }
    AppendFormatted(text, sizeof(text), &used, "detections: %u\nerror: %d",
        static_cast<unsigned>(nfc_status.detection_count),
        nfc_status.last_error);
  } else if (IsEntryId(entry, "infrared")) {
    hal::InfraredStatus infrared_status;
    const bool status_valid =
        state->infrared != nullptr &&
        state->infrared->ReadInfraredStatus(&infrared_status);
    const char* transmit_status = "not tested";
    if (state->infrared_transmit_attempt_count > 0) {
      transmit_status =
          state->infrared_last_transmit_succeeded ? "sent" : "failed";
    }
    std::snprintf(text, sizeof(text),
        "infrared NEC transceiver:\nhardware: %s\nreceiver: %s\n"
        "TX: %s (0x%02X / 0x%02X)\nTX attempts/success: %u/%u\n"
        "RX: %s\nRX code: 0x%02X / 0x%02X%s\n"
        "RX frames/errors: %u/%u\nerror: %d",
        status_valid && infrared_status.hardware_ready ? "ready" : "not ready",
        infrared_status.receiver_enabled ? "enabled" : "disabled",
        transmit_status, kInfraredTestAddress, kInfraredTestCommand,
        static_cast<unsigned>(state->infrared_transmit_attempt_count),
        static_cast<unsigned>(state->infrared_transmit_success_count),
        infrared_status.frame_received ? "received" : "waiting",
        infrared_status.address, infrared_status.command,
        infrared_status.repeat ? " (repeat)" : "",
        static_cast<unsigned>(infrared_status.receive_count),
        static_cast<unsigned>(infrared_status.decode_error_count),
        status_valid ? infrared_status.last_error : ESP_FAIL);
  } else if (IsEntryId(entry, "cellular")) {
    if (state->cellular_start_pending) {
      if (state->retiring_gps_session != nullptr &&
          !state->retiring_gps_session->completed.load(
              std::memory_order_acquire)) {
        lv_label_set_text(state->test_data_label,
            "cellular test:\nstatus: waiting for GPS shutdown");
        return;
      }

      state->retiring_gps_session.reset();
      state->cellular_start_pending = false;
      state->cellular_start_failed = state->cellular == nullptr ||
                                     !state->cellular->SetCellularEnabled(true);
    }
    if (state->cellular_start_failed) {
      lv_label_set_text(
          state->test_data_label, "cellular test:\nstatus: start failed");
      return;
    }

    hal::CellularStatus cellular_status;
    const bool status_valid =
        state->cellular != nullptr &&
        state->cellular->ReadCellularStatus(&cellular_status);
    const int64_t now_us = esp_timer_get_time();
    const bool registration_finished =
        cellular_status.registration_finished_us > 0;
    char registration_time[32] = "-";
    if (cellular_status.search_started_us > 0 &&
        (cellular_status.enabled || registration_finished)) {
      const int64_t end_us = registration_finished
                                 ? cellular_status.registration_finished_us
                                 : now_us;
      const int64_t elapsed_seconds =
          (end_us - cellular_status.search_started_us + 999'999) / 1'000'000;
      std::snprintf(registration_time, sizeof(registration_time), "%lld s",
          static_cast<long long>(elapsed_seconds));
    }
    const char* registration_time_label = !registration_finished
        ? "registering time"
        : cellular_status.registration_outcome ==
                  hal::CellularRegistrationState::kDenied
            ? "registration denied time"
            : "registered time";
    const char* imsi =
        cellular_status.imsi[0] == '\0' ? "-" : cellular_status.imsi;
    char rsrp_text[24] = {};
    char rsrq_text[24] = {};
    char csq_text[32] = {};
    char band_text[16] = {};
    char earfcn_text[16] = {};
    char physical_cell_id_text[16] = {};
    const char* radio_mode = cellular_status.access_technology == 7 ? "LTE-M"
        : (cellular_status.access_technology == 9 ? "NB-IoT" : "-");
    if (cellular_status.rsrp_valid) {
      std::snprintf(rsrp_text, sizeof(rsrp_text), "%d dBm",
          cellular_status.rsrp_dbm);
      if (cellular_status.rsrp_index == -17) {
        std::snprintf(rsrp_text, sizeof(rsrp_text), "< -156 dBm");
      } else if (cellular_status.rsrp_index == 0) {
        std::snprintf(rsrp_text, sizeof(rsrp_text), "< -140 dBm");
      } else if (cellular_status.rsrp_index == 97) {
        std::snprintf(rsrp_text, sizeof(rsrp_text), ">= -44 dBm");
      }
    } else {
      std::snprintf(rsrp_text, sizeof(rsrp_text), "unknown");
    }
    if (cellular_status.rsrq_valid) {
      std::snprintf(rsrq_text, sizeof(rsrq_text), "%.1f dB",
          static_cast<double>(cellular_status.rsrq_db));
      if (cellular_status.rsrq_index == -30) {
        std::snprintf(rsrq_text, sizeof(rsrq_text), "< -34.5 dB");
      } else if (cellular_status.rsrq_index == 0) {
        std::snprintf(rsrq_text, sizeof(rsrq_text), "< -19.5 dB");
      } else if (cellular_status.rsrq_index == 34) {
        std::snprintf(rsrq_text, sizeof(rsrq_text), ">= -3 dB");
      } else if (cellular_status.rsrq_index == 46) {
        std::snprintf(rsrq_text, sizeof(rsrq_text), ">= 2.5 dB");
      }
    } else {
      std::snprintf(rsrq_text, sizeof(rsrq_text), "unknown");
    }
    if (cellular_status.signal_quality_valid) {
      std::snprintf(csq_text, sizeof(csq_text), "%d",
          cellular_status.signal_quality);
    } else {
      std::snprintf(csq_text, sizeof(csq_text), "unknown");
    }
    if (cellular_status.band > 0) {
      std::snprintf(band_text, sizeof(band_text), "%d",
          cellular_status.band);
    } else {
      std::snprintf(band_text, sizeof(band_text), "-");
    }
    if (cellular_status.earfcn >= 0) {
      std::snprintf(earfcn_text, sizeof(earfcn_text), "%d",
          cellular_status.earfcn);
    } else {
      std::snprintf(earfcn_text, sizeof(earfcn_text), "-");
    }
    if (cellular_status.physical_cell_id >= 0) {
      std::snprintf(physical_cell_id_text, sizeof(physical_cell_id_text), "%d",
          cellular_status.physical_cell_id);
    } else {
      std::snprintf(physical_cell_id_text, sizeof(physical_cell_id_text), "-");
    }
    // 分类之间留空行，组内缩进；字段名与值同行，超宽时由标签自动换行。
    std::snprintf(text, sizeof(text),
        "cellular test:\nstatus: %s\nstage: %s\npower: %s\n\n"
        "SIM / network:\n"
        "     SIM: %s\n"
        "     IMSI: %s\n"
        "     registration: %s\n"
        "     first result: %s\n"
        "     %s: %s\n"
        "     extra search requests: %u\n"
        "     operator: %s\n"
        "     PLMN: %s\n\n"
        "radio:\n"
        "     mode: %s\n"
        "     RSRP: %s\n"
        "     RSRQ: %s\n"
        "     CSQ: %s\n\n"
        "serving cell:\n"
        "     Band: %s\n"
        "     EARFCN: %s\n"
        "     PCI: %s\n"
        "     TAC (hex): %s\n"
        "     Cell ID (hex): %s\n\n"
        "modem:\n"
        "     model: %s\n"
        "     IMEI: %s\n"
        "     firmware: %s\n\n"
        "network time: %s\n\n"
        "error: %d",
        status_valid ? "ready" : "read failed",
        CellularTestStageText(cellular_status),
        cellular_status.powered ? "on" : "starting",
        CellularSimStateText(cellular_status.sim_state),
        imsi,
        CellularRegistrationText(cellular_status.registration),
        cellular_status.registration_outcome ==
                hal::CellularRegistrationState::kUnknown
            ? "-"
            : CellularRegistrationText(cellular_status.registration_outcome),
        registration_time_label, registration_time,
        cellular_status.extra_search_requests,
        cellular_status.operator_name[0] == '\0'
            ? "-"
            : cellular_status.operator_name,
        cellular_status.plmn[0] == '\0' ? "-" : cellular_status.plmn,
        radio_mode, rsrp_text, rsrq_text, csq_text,
        band_text, earfcn_text, physical_cell_id_text,
        cellular_status.tac[0] == '\0' ? "-" : cellular_status.tac,
        cellular_status.cell_id[0] == '\0' ? "-" : cellular_status.cell_id,
        cellular_status.model[0] == '\0' ? "-" : cellular_status.model,
        cellular_status.imei[0] == '\0' ? "-" : cellular_status.imei,
        cellular_status.firmware[0] == '\0' ? "-" : cellular_status.firmware,
        cellular_status.network_time_ready ? cellular_status.network_time : "-",
        cellular_status.last_error);
  }
  lv_label_set_text(state->test_data_label, text);
}

/**
 * @brief 按固定周期刷新诊断数据
 * @param state CIT 页面状态
 */
void RefreshDiagnosticsState(CitViewState* state) {
  if (state == nullptr) {
    return;
  }

  if (state->retiring_imu_session != nullptr &&
      state->retiring_imu_session->completed.load(std::memory_order_acquire)) {
    state->retiring_imu_session.reset();
  }
  if (state->retiring_gps_session != nullptr &&
      state->retiring_gps_session->completed.load(std::memory_order_acquire) &&
      !state->cellular_start_pending) {
    state->retiring_gps_session.reset();
  }

  if (state->test_page == nullptr || state->test_page_closing ||
      state->current_test_index >= state->row_count) {
    return;
  }

  const app::CitTestEntry* entry = state->rows[state->current_test_index].entry;
  if (entry == nullptr) {
    return;
  }

  if (IsEntryId(*entry, "imu")) {
    if (state->imu_session == nullptr ||
        state->imu_session->sample_queue == nullptr) {
      return;
    }

    ImuSample sample;
    if (xQueueReceive(state->imu_session->sample_queue, &sample, 0) == pdTRUE) {
      state->imu_sample = sample;
    }
    return;
  }

  if (!IsEntryId(*entry, "battery_management")) {
    return;
  }
  if (state->diagnostics_elapsed_ms < kDiagnosticsRefreshPeriodMs) {
    state->diagnostics_elapsed_ms += kCitRefreshPeriodMs;
    return;
  }

  state->diagnostics = hal::DeviceDiagnostics();
  bool result = false;
  if (state->system_status != nullptr &&
      state->system_status->battery_management_status_valid()) {
    state->diagnostics.battery_management =
        state->system_status->battery_management_status();
    result = true;
  }
  if (!result && state->battery_management != nullptr) {
    result = state->battery_management->ReadBatteryManagementStatus(
        &state->diagnostics.battery_management);
  }
  if (!result && state->diagnostics_provider != nullptr) {
    result =
        state->diagnostics_provider->ReadDeviceDiagnostics(&state->diagnostics);
  }
  state->diagnostics_read = result;
  state->diagnostics_elapsed_ms = 0;
}

/**
 * @brief 获取测试项当前运行时状态
 * @param state CIT 页面状态
 * @param index 测试项索引
 * @return 测试状态
 */
app::CitTestStatus GetRuntimeStatus(const CitViewState& state, size_t index) {
  if (index < state.test_statuses.size()) {
    return state.test_statuses[index];
  }
  return app::CitTestStatus::kPending;
}

/**
 * @brief 更新列表行里的图标、文字和颜色
 * @param icon_label 状态图标标签
 * @param name_label 测试名称标签
 * @param status 测试状态
 */
void UpdateStatusRow(
    lv_obj_t* icon_label, lv_obj_t* name_label, app::CitTestStatus status) {
  if (icon_label == nullptr || name_label == nullptr) {
    return;
  }

  const lv_color_t color = GetStatusColor(status);
  lv_label_set_text(icon_label, GetStatusIcon(status));
  lv_obj_set_style_text_color(icon_label, color, LV_PART_MAIN);
  lv_obj_set_style_text_font(icon_label, GetStatusIconFont(), LV_PART_MAIN);
  lv_obj_set_style_text_color(name_label, color, LV_PART_MAIN);
  AlignStatusLabels(icon_label, name_label);
}

/**
 * @brief 刷新 CIT 列表中所有测试项状态
 * @param state CIT 页面状态
 */
void RefreshCitRows(CitViewState* state) {
  if (state == nullptr) {
    return;
  }

  RefreshTouchState(state);
  RefreshDiagnosticsState(state);
  for (size_t i = 0; i < state->row_count; ++i) {
    const CitStatusRow& row = state->rows[i];
    if (row.entry == nullptr) {
      continue;
    }
    const app::CitTestStatus status = GetRuntimeStatus(*state, row.index);
    UpdateStatusRow(row.icon_label, row.name_label, status);
  }
}

/**
 * @brief 使用已保存的指南针校准参数计算磁场 XY 方向，无有效数据时隐藏指针
 * @param state CIT 页面状态
 * @param ready 磁场采样是否有效且未超时
 */
void RefreshImuMagneticDial(CitViewState* state, bool ready) {
  if (state->imu_magnetic_dial == nullptr ||
      state->imu_magnetic_pointer == nullptr ||
      state->imu_magnetic_angle == nullptr ||
      state->imu_magnetic_calibration_label == nullptr) {
    return;
  }

  const auto& calibration = state->imu_sample.calibration;
  lv_label_set_text(state->imu_magnetic_calibration_label,
      calibration.ready ? "Calibrated" : "Uncalibrated");
  float x = state->imu_sample.status.magnetic_field_ut[0];
  float y = state->imu_sample.status.magnetic_field_ut[1];
  if (calibration.ready) {
    // 与指南针使用相同的偏置、比例修正，只处理圆盘计算副本。
    x = (x - calibration.offset[0]) * calibration.scale[0];
    y = (y - calibration.offset[1]) * calibration.scale[1];
  }
  if (!ready || !std::isfinite(x) || !std::isfinite(y) ||
      (std::fabs(x) < 0.0001F && std::fabs(y) < 0.0001F)) {
    lv_obj_add_flag(state->imu_magnetic_pointer, LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(state->imu_magnetic_angle, "--");
    return;
  }

  // 仅显示 XY 平面磁场方向：+X 为 0°，向 +Y 增加，不进行倾斜补偿。
  constexpr float kRadiansToDegrees = 57.2957795F;
  const float radians = std::atan2(y, x);
  float degrees = radians * kRadiansToDegrees;
  if (degrees < 0.0F) {
    degrees += 360.0F;
  }
  char text[32];
  std::snprintf(text, sizeof(text), "%.1f deg", static_cast<double>(degrees));
  lv_label_set_text(state->imu_magnetic_angle, text);

  const float center = lv_obj_get_content_width(state->imu_magnetic_dial) * 0.5F;
  const float radius = center - 6.0F;
  const auto center_coord = static_cast<lv_value_precise_t>(std::lround(center));
  state->imu_magnetic_pointer_points[0] = {center_coord, center_coord};
  // 圆盘顶部为 0°，角度沿顺时针增加。
  state->imu_magnetic_pointer_points[1] = {
      static_cast<lv_value_precise_t>(std::lround(center + radius * std::sin(radians))),
      static_cast<lv_value_precise_t>(std::lround(center - radius * std::cos(radians)))};
  lv_line_set_points(state->imu_magnetic_pointer,
      state->imu_magnetic_pointer_points.data(),
      static_cast<uint32_t>(state->imu_magnetic_pointer_points.size()));
  lv_obj_remove_flag(state->imu_magnetic_pointer, LV_OBJ_FLAG_HIDDEN);
}

/**
 * @brief 刷新当前测试页里的动态数据
 * @param state CIT 页面状态
 */
void RefreshActiveTestData(CitViewState* state) {
  if (state == nullptr || state->test_data_label == nullptr ||
      state->current_test_index >= state->row_count) {
    return;
  }

  const app::CitTestEntry* entry = state->rows[state->current_test_index].entry;
  if (entry == nullptr) {
    return;
  }

  char text[640] = {};
  if (IsEntryId(*entry, "keyboard")) {
    RefreshKeyboardTestData(state);
    return;
  }

  if (IsEntryId(*entry, "touch")) {
    RefreshTouchTestData(state);
    return;
  }

  if (IsEntryId(*entry, "speaker")) {
    RefreshSpeakerTestData(state);
    return;
  }

  if (IsEntryId(*entry, "microphone")) {
    RefreshMicrophoneTestData(state);
    return;
  }

  if (IsEntryId(*entry, "gps")) {
    RefreshGpsTestData(state);
    return;
  }

  if (IsEntryId(*entry, "ethernet")) {
    RefreshEthernetTestData(state);
    return;
  }

  if (IsEntryId(*entry, "wifi")) {
    RefreshWifiTestData(state);
    return;
  }

  if (IsEntryId(*entry, "rtc")) {
    RefreshRtcTestData(state);
    return;
  }

  if (IsEntryId(*entry, "nfc") || IsEntryId(*entry, "infrared") ||
      IsEntryId(*entry, "cellular")) {
    RefreshPeripheralTestData(state, *entry);
    return;
  }

  if (IsEntryId(*entry, "imu")) {
    const bool start_failed =
        state->imu_session == nullptr ||
        state->imu_session->start_failed.load(std::memory_order_acquire);
    const bool started =
        state->imu_session != nullptr &&
        state->imu_session->started.load(std::memory_order_acquire);
    if (start_failed) {
      RefreshImuMagneticDial(state, false);
      lv_label_set_text(
          state->test_data_label, "imu data:\nstatus: start failed");
      return;
    }
    if (!started) {
      RefreshImuMagneticDial(state, false);
      lv_label_set_text(state->test_data_label, "imu data:\nstatus: starting");
      return;
    }

    const ImuSample& sample = state->imu_sample;
    const hal::ImuStatus& imu = sample.status;
    const int64_t now_us = esp_timer_get_time();
    size_t used = 0;
    AppendFormatted(text, sizeof(text), &used, "imu data:\nstatus: sampling");
    // 按常用的传感器单位显示：g 转 m/s^2，deg/s 转 rad/s，磁场保持 uT。
    // 仅转换显示副本，不使用指南针校准和姿态融合。
    constexpr double kStandardGravity = 9.80665;
    constexpr double kDegreesToRadians = 0.017453292519943295;
    const struct {
      const char* name;
      const char* unit;
      const float* axes;
      int64_t updated_time_us;
      double display_scale;
    } sensors[] = {
        {"accelerometer", "m/s^2", imu.acceleration_g,
            sample.acceleration_time_us, kStandardGravity},
        {"gyroscope", "rad/s", imu.angular_velocity_dps,
            sample.angular_velocity_time_us, kDegreesToRadians},
        {"magnetometer", "uT", imu.magnetic_field_ut,
            sample.magnetic_field_time_us, 1.0},
    };
    for (const auto& sensor : sensors) {
      const int64_t reference_time_us = sensor.updated_time_us != 0
          ? sensor.updated_time_us : sample.started_time_us;
      const bool timed_out = reference_time_us != 0 &&
          now_us - reference_time_us > kImuDataTimeoutUs;
      const bool ready = sensor.updated_time_us != 0 && !timed_out;
      if (sensor.axes == imu.magnetic_field_ut) {
        RefreshImuMagneticDial(state, ready);
      }
      AppendFormatted(text, sizeof(text), &used, "\n\n%s (%s): %s\n",
          sensor.name, sensor.unit,
          ready ? "ready" : timed_out ? "timeout" : "waiting");
      if (ready) {
        AppendFormatted(text, sizeof(text), &used,
            "X: %.6f\nY: %.6f\nZ: %.6f",
            static_cast<double>(sensor.axes[0]) * sensor.display_scale,
            static_cast<double>(sensor.axes[1]) * sensor.display_scale,
            static_cast<double>(sensor.axes[2]) * sensor.display_scale);
      } else {
        AppendFormatted(text, sizeof(text), &used, "X: --\nY: --\nZ: --");
      }
    }
    lv_label_set_text(state->test_data_label, text);
    return;
  }

  if (IsEntryId(*entry, "battery_management")) {
    const hal::BatteryManagementStatus& battery_management =
        state->diagnostics.battery_management;
    const char* input_mode = "unavailable";
    switch (battery_management.input_mode) {
      case hal::ChargeInputMode::kDisconnected:
        input_mode = "not connected";
        break;
      case hal::ChargeInputMode::kStandard:
        input_mode = "standard";
        break;
      case hal::ChargeInputMode::kNegotiating:
        input_mode = "negotiating";
        break;
      case hal::ChargeInputMode::kPd:
        input_mode = "PD";
        break;
      case hal::ChargeInputMode::kPps:
        input_mode = "PPS";
        break;
      case hal::ChargeInputMode::kFailed:
        input_mode = "PD failed";
        break;
      case hal::ChargeInputMode::kUnavailable:
        break;
    }
    size_t used = 0;
    AppendFormatted(text, sizeof(text), &used,
        "battery management test data:\nstatus: %s\npack: %s\ncharging: %s\n"
        "full: %s\nempty: %s\ncharge input: %s\n",
        battery_management.ready ? "ready" : "not ready",
        battery_management.pack_present ? "present" : "none",
        battery_management.charging ? "yes" : "no",
        battery_management.full_charged ? "yes" : "no",
        battery_management.full_discharged ? "yes" : "no",
        input_mode);
    if (battery_management.input_mode == hal::ChargeInputMode::kPd ||
        battery_management.input_mode == hal::ChargeInputMode::kPps) {
      AppendFormatted(text, sizeof(text), &used,
          "contract: %d mV / %d mA\n",
          battery_management.contract_voltage_mv,
          battery_management.contract_current_ma);
    }
    AppendFormatted(text, sizeof(text), &used,
        "\n"
        "voltage: %d mV\ncurrent: %d mA\n",
        battery_management.voltage_mv, battery_management.current_ma);
    AppendFormatted(text, sizeof(text), &used,
        "\ncharge: %d%%\nhealth: %d%%\n",
        battery_management.charge_percent, battery_management.health_percent);
    if (battery_management.capabilities.average_measurements) {
      AppendFormatted(text, sizeof(text), &used,
          "\naverage current: %d mA\naverage power: %d mW\n",
          battery_management.average_current_ma,
          battery_management.average_power_mw);
    }
    if (battery_management.capabilities.cycle_count) {
      AppendFormatted(text, sizeof(text), &used, "\ncycle count: %d\n",
          battery_management.cycle_count);
    }
    if (battery_management.capabilities.capacity) {
      AppendFormatted(text, sizeof(text), &used,
          "\ncapacity:\n"
          "     remaining: %d mAh\n"
          "     full: %d mAh\n"
          "     design: %d mAh\n",
          battery_management.remaining_capacity_mah,
          battery_management.full_charge_capacity_mah,
          battery_management.design_capacity_mah);
    }
    if (battery_management.capabilities.remaining_time) {
      AppendFormatted(text, sizeof(text), &used,
          "\ntime:\n"
          "     empty: %d min\n"
          "     full: %d min\n",
          battery_management.time_to_empty_min,
          battery_management.time_to_full_min);
    }
    char pack_temperature[24] = "--";
    char chip_temperature[24] = "--";
    if (battery_management.ready && battery_management.pack_present &&
        std::isfinite(battery_management.pack_temperature_c)) {
      std::snprintf(pack_temperature, sizeof(pack_temperature), "%.2f",
          battery_management.pack_temperature_c);
    }
    if (battery_management.ready &&
        std::isfinite(battery_management.chip_temperature_c)) {
      std::snprintf(chip_temperature, sizeof(chip_temperature), "%.2f",
          battery_management.chip_temperature_c);
    }
    AppendFormatted(text, sizeof(text), &used,
        "\n"
        "temperature:\n"
        "     pack: %s C\n"
        "     chip: %s C",
        pack_temperature, chip_temperature);
    lv_label_set_text(state->test_data_label, text);
  }
}

/**
 * @brief 处理 CIT 页面定时刷新事件
 * @param timer LVGL 定时器
 */
void CitRefreshTimerCallback(lv_timer_t* timer) {
  auto* state = static_cast<CitViewState*>(lv_timer_get_user_data(timer));
  RefreshKeyboardExpansionTestAvailability(state);
  RefreshCitRows(state);
  RefreshActiveTestData(state);
}

/**
 * @brief 处理 CIT 根对象删除事件
 * @param event LVGL 事件
 */
void CitViewDeleteCallback(lv_event_t* event) {
  if (lv_event_get_code(event) != LV_EVENT_DELETE) {
    return;
  }

  auto* state = static_cast<CitViewState*>(lv_event_get_user_data(event));
  if (state == nullptr) {
    return;
  }

  if (state->refresh_timer != nullptr) {
    lv_timer_delete(state->refresh_timer);
    state->refresh_timer = nullptr;
  }
  if (state->lvgl_port != nullptr) {
    state->lvgl_port->SetTouchReadMode(
        hal::LvglPort::TouchReadMode::kSinglePoint);
  }
  SetCitStatusBarVisible(state, true);
  StopActiveTestHardware(state);
  delete state;
}

/**
 * @brief 判断当前触摸点是否仍在对象区域内
 * @param object LVGL 对象
 * @return 在对象区域内返回 true，否则返回 false
 */
bool IsActivePointerInsideObject(lv_obj_t* object) {
  if (object == nullptr) {
    return false;
  }

  lv_indev_t* indev = lv_indev_active();
  if (indev == nullptr) {
    return false;
  }
  // 编码器与键盘输入没有指针坐标，不应按触摸坐标越界取消点击。
  if (lv_indev_get_type(indev) != LV_INDEV_TYPE_POINTER) {
    return true;
  }

  lv_point_t point = {};
  lv_indev_get_point(indev, &point);

  lv_area_t coords = {};
  lv_obj_get_coords(object, &coords);
  return point.x >= coords.x1 && point.x <= coords.x2 && point.y >= coords.y1 &&
         point.y <= coords.y2;
}

/**
 * @brief 设置列表行按下背景的显示状态
 * @param row 状态行
 * @param pressed 是否按下
 */
void SetCitRowPressed(CitStatusRow* row, bool pressed) {
  if (row == nullptr || row->pressed_background == nullptr) {
    return;
  }

  if (pressed) {
    lv_obj_remove_flag(row->pressed_background, LV_OBJ_FLAG_HIDDEN);
    return;
  }

  lv_obj_add_flag(row->pressed_background, LV_OBJ_FLAG_HIDDEN);
}

/**
 * @brief 判断 CIT 列表当前是否允许点击
 * @param state CIT 页面状态
 * @return 允许点击返回 true，否则返回 false
 */
bool IsCitListClickable(const CitViewState* state) {
  return state != nullptr && state->test_page == nullptr &&
         !state->test_page_closing &&
         state->pending_test_index >= state->row_count;
}

/**
 * @brief 设置 CIT 列表行是否可以点击
 * @param state CIT 页面状态
 * @param enabled 是否允许点击
 */
void SetCitRowsClickable(CitViewState* state, bool enabled) {
  if (state == nullptr) {
    return;
  }

  for (size_t i = 0; i < state->row_count; ++i) {
    CitStatusRow& row = state->rows[i];
    if (row.row_object == nullptr) {
      continue;
    }

    row.press_cancelled = true;
    SetCitRowPressed(&row, false);
    if (enabled) {
      lv_obj_add_flag(row.row_object, LV_OBJ_FLAG_CLICKABLE);
      continue;
    }
    lv_obj_remove_flag(row.row_object, LV_OBJ_FLAG_CLICKABLE);
  }
}

/**
 * @brief 处理 CIT 列表行事件
 * @param event LVGL 事件
 */
void CitRowEventCallback(lv_event_t* event) {
  auto* row = static_cast<CitStatusRow*>(lv_event_get_user_data(event));
  if (row == nullptr || row->entry == nullptr) {
    return;
  }

  const lv_event_code_t code = lv_event_get_code(event);
  if (!IsCitListClickable(row->state)) {
    row->press_cancelled = true;
    SetCitRowPressed(row, false);
    return;
  }

  if (code == LV_EVENT_PRESSED) {
    row->press_cancelled = false;
    SetCitRowPressed(row, true);
    return;
  }
  if (code == LV_EVENT_PRESSING) {
    auto* target = static_cast<lv_obj_t*>(lv_event_get_current_target(event));
    if (!IsActivePointerInsideObject(target)) {
      row->press_cancelled = true;
      SetCitRowPressed(row, false);
    }
    return;
  }
  if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
    SetCitRowPressed(row, false);
    return;
  }
  if (code == LV_EVENT_CLICKED) {
    auto* target = static_cast<lv_obj_t*>(lv_event_get_current_target(event));
    const bool click_cancelled =
        row->press_cancelled || !IsActivePointerInsideObject(target);
    row->press_cancelled = false;
    SetCitRowPressed(row, false);
    if (click_cancelled) {
      return;
    }
    ShowCitTest(row->state, row->index);
  }
}

/**
 * @brief 处理测试通过按钮点击事件
 * @param event LVGL 事件
 */
void TestPassButtonEventCallback(lv_event_t* event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) {
    return;
  }

  auto* state = static_cast<CitViewState*>(lv_event_get_user_data(event));
  if (state == nullptr || state->row_count == 0 ||
      state->current_test_index >= state->row_count) {
    return;
  }

  state->test_statuses[state->current_test_index] = app::CitTestStatus::kReady;

  const size_t next_index = state->current_test_index + 1;
  if (next_index < state->row_count) {
    state->pending_test_index = next_index;
    ShowCitList(state);
    return;
  }

  ShowCitList(state);
}

/**
 * @brief 将当前测试标记为失败并返回列表
 * @param state CIT 页面状态
 */
void FailCurrentTestAndShowList(CitViewState* state) {
  if (state == nullptr || state->current_test_index >= state->row_count) {
    return;
  }

  state->test_statuses[state->current_test_index] = app::CitTestStatus::kFailed;
  RefreshCitRows(state);
  ShowCitList(state);
}

/**
 * @brief 处理测试失败按钮点击事件
 * @param event LVGL 事件
 */
void TestFailButtonEventCallback(lv_event_t* event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) {
    return;
  }

  auto* state = static_cast<CitViewState*>(lv_event_get_user_data(event));
  FailCurrentTestAndShowList(state);
}

/**
 * @brief 读取当前触摸点在轨迹绘制区域内的坐标
 * @param state CIT 页面状态
 * @param local_point 局部坐标输出地址
 * @return 成功返回 true，否则返回 false
 */
bool ReadTouchTracePoint(CitViewState* state, lv_point_t* local_point) {
  if (state == nullptr || state->touch_trace_surface == nullptr ||
      local_point == nullptr) {
    return false;
  }

  lv_indev_t* indev = lv_indev_active();
  if (indev == nullptr) {
    return false;
  }
  // 编码器与键盘输入没有指针坐标，不应按触摸坐标越界取消点击。
  if (lv_indev_get_type(indev) != LV_INDEV_TYPE_POINTER) {
    return true;
  }

  lv_point_t screen_point = {};
  lv_indev_get_point(indev, &screen_point);

  lv_area_t surface_area = {};
  lv_obj_get_coords(state->touch_trace_surface, &surface_area);
  local_point->x = screen_point.x - surface_area.x1;
  local_point->y = screen_point.y - surface_area.y1;

  const int32_t surface_width = lv_obj_get_width(state->touch_trace_surface);
  const int32_t surface_height = lv_obj_get_height(state->touch_trace_surface);
  if (surface_width <= 0 || surface_height <= 0) {
    return false;
  }

  const int32_t max_x = surface_width - 1;
  const int32_t max_y = surface_height - 1;
  if (local_point->x < 0) {
    local_point->x = 0;
  } else if (local_point->x > max_x) {
    local_point->x = max_x;
  }
  if (local_point->y < 0) {
    local_point->y = 0;
  } else if (local_point->y > max_y) {
    local_point->y = max_y;
  }
  return true;
}

/**
 * @brief 按当前轨迹点刷新红色触摸轨迹线
 * @param state CIT 页面状态
 */
void RefreshTouchTraceLine(CitViewState* state) {
  if (state == nullptr || state->touch_trace_line == nullptr) {
    return;
  }

  if (state->touch_trace_point_count < 2) {
    lv_obj_add_flag(state->touch_trace_line, LV_OBJ_FLAG_HIDDEN);
    return;
  }

  lv_obj_remove_flag(state->touch_trace_line, LV_OBJ_FLAG_HIDDEN);
  lv_line_set_points(state->touch_trace_line, state->touch_trace_points.data(),
      static_cast<uint32_t>(state->touch_trace_point_count));
}

/**
 * @brief 清空触摸轨迹点
 * @param state CIT 页面状态
 */
void ClearTouchTrace(CitViewState* state) {
  if (state == nullptr) {
    return;
  }

  state->touch_trace_point_count = 0;
  RefreshTouchTraceLine(state);
}

/**
 * @brief 向触摸轨迹追加一个坐标点
 * @param state CIT 页面状态
 * @param point 触摸点
 */
void AppendTouchTracePoint(CitViewState* state, const lv_point_t& point) {
  if (state == nullptr) {
    return;
  }

  if (state->touch_trace_point_count > 0) {
    const lv_point_precise_t& last =
        state->touch_trace_points[state->touch_trace_point_count - 1];
    if (static_cast<int32_t>(last.x) == point.x &&
        static_cast<int32_t>(last.y) == point.y) {
      return;
    }
  }

  if (state->touch_trace_point_count >= state->touch_trace_points.size()) {
    std::memmove(state->touch_trace_points.data(),
        state->touch_trace_points.data() + 1,
        (state->touch_trace_points.size() - 1) * sizeof(lv_point_precise_t));
    state->touch_trace_point_count = state->touch_trace_points.size() - 1;
  }

  lv_point_precise_t& next =
      state->touch_trace_points[state->touch_trace_point_count++];
  next.x = point.x;
  next.y = point.y;
  RefreshTouchTraceLine(state);
}

/**
 * @brief 处理触摸轨迹绘制相关事件
 * @param event LVGL 事件
 */
void TouchTraceEventCallback(lv_event_t* event) {
  const lv_event_code_t code = lv_event_get_code(event);
  if (code != LV_EVENT_PRESSED && code != LV_EVENT_PRESSING &&
      code != LV_EVENT_RELEASED && code != LV_EVENT_PRESS_LOST) {
    return;
  }

  auto* state = static_cast<CitViewState*>(lv_event_get_user_data(event));
  if (state == nullptr || state->touch_trace_surface == nullptr) {
    return;
  }

  if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
    RefreshTouchTestData(state);
    return;
  }

  lv_point_t point = {};
  if (!ReadTouchTracePoint(state, &point)) {
    return;
  }

  if (code == LV_EVENT_PRESSED) {
    ClearTouchTrace(state);
  }

  state->touch_was_seen = true;
  AppendTouchTracePoint(state, point);
  RefreshTouchTestData(state);
}

/**
 * @brief 给对象添加触摸轨迹事件回调
 * @param object LVGL 对象
 * @param state CIT 页面状态
 */
void AddTouchTraceEventCallbacks(lv_obj_t* object, CitViewState* state) {
  if (object == nullptr || state == nullptr ||
      state->touch_trace_surface == nullptr) {
    return;
  }

  lv_obj_add_flag(object, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(object, TouchTraceEventCallback, LV_EVENT_PRESSED, state);
  lv_obj_add_event_cb(
      object, TouchTraceEventCallback, LV_EVENT_PRESSING, state);
  lv_obj_add_event_cb(
      object, TouchTraceEventCallback, LV_EVENT_RELEASED, state);
  lv_obj_add_event_cb(
      object, TouchTraceEventCallback, LV_EVENT_PRESS_LOST, state);
}

/**
 * @brief 更新全屏色彩测试浮层颜色
 * @param state CIT 页面状态
 */
void UpdateScreenColorOverlayColor(CitViewState* state) {
  if (state == nullptr || state->screen_color_overlay == nullptr ||
      state->screen_color_index >= kScreenColorTestColors.size()) {
    return;
  }

  lv_obj_set_style_bg_color(state->screen_color_overlay,
      lv_color_hex(kScreenColorTestColors[state->screen_color_index]),
      LV_PART_MAIN);
}

/**
 * @brief 显示全屏色彩测试浮层
 * @param state CIT 页面状态
 * @return 成功返回 true，否则返回 false
 */
bool ShowScreenColorOverlay(CitViewState* state) {
  if (state == nullptr || state->test_page == nullptr) {
    return false;
  }

  if (state->screen_color_overlay == nullptr) {
    lv_obj_t* overlay = lv_obj_create(state->test_page);
    if (overlay == nullptr) {
      return false;
    }

    state->screen_color_overlay = overlay;
    lv_obj_set_size(overlay, LV_PCT(100), LV_PCT(100));
    lv_obj_set_pos(overlay, 0, 0);
    lv_obj_add_flag(overlay, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(overlay, LV_OBJ_FLAG_FLOATING);
    lv_obj_remove_flag(overlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(overlay, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(overlay, 0, LV_PART_MAIN);
    lv_obj_set_style_border_width(overlay, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(overlay, 0, LV_PART_MAIN);
    lv_obj_add_event_cb(
        overlay, ScreenColorOverlayEventCallback, LV_EVENT_CLICKED, state);
    RegisterEncoderNavigationScope(overlay);
    lv_obj_t* hit = lv_obj_create(overlay);
    if (hit == nullptr) {
      lv_obj_delete(overlay);
      state->screen_color_overlay = nullptr;
      return false;
    }
    lv_obj_set_size(hit, LV_PCT(100), LV_PCT(100));
    lv_obj_set_pos(hit, 0, 0);
    lv_obj_add_flag(hit, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(hit, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(hit, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(hit, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(hit, 0, LV_PART_MAIN);
    lv_obj_add_event_cb(
        hit, ScreenColorOverlayEventCallback, LV_EVENT_CLICKED, state);
    lv_obj_add_flag(hit, LV_OBJ_FLAG_USER_2);
    RegisterEncoderNavigationControl(hit);
    if (!RegisterBackNavigationHandler(
            overlay, [state]() { HideScreenColorOverlay(state); })) {
      lv_obj_delete(overlay);
      state->screen_color_overlay = nullptr;
      return false;
    }
  }

  state->screen_color_index = 0;
  UpdateScreenColorOverlayColor(state);
  lv_obj_remove_flag(state->screen_color_overlay, LV_OBJ_FLAG_HIDDEN);
  lv_obj_move_to_index(state->screen_color_overlay, -1);
  SetCitStatusBarVisible(state, false);
  return true;
}

/**
 * @brief 处理全屏色彩测试浮层点击事件
 * @param event LVGL 事件
 */
void ScreenColorOverlayEventCallback(lv_event_t* event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) {
    return;
  }

  auto* state = static_cast<CitViewState*>(lv_event_get_user_data(event));
  if (state == nullptr || state->screen_color_overlay == nullptr) {
    return;
  }

  lv_event_stop_bubbling(event);
  if (state->screen_color_index + 1 >= kScreenColorTestColors.size()) {
    HideScreenColorOverlay(state);
    return;
  }

  ++state->screen_color_index;
  UpdateScreenColorOverlayColor(state);
}

/**
 * @brief 处理屏幕颜色测试按钮点击事件
 * @param event LVGL 事件
 */
void ScreenColorStartButtonEventCallback(lv_event_t* event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) {
    return;
  }

  auto* state = static_cast<CitViewState*>(lv_event_get_user_data(event));
  if (state == nullptr || state->test_page == nullptr) {
    return;
  }

  ShowScreenColorOverlay(state);
}

/**
 * @brief 处理普通开始按钮点击事件
 * @param event LVGL 事件
 */
void GenericStartButtonEventCallback(lv_event_t* event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) {
    return;
  }

  auto* state = static_cast<CitViewState*>(lv_event_get_user_data(event));
  if (state == nullptr || state->test_data_label == nullptr ||
      state->current_test_index >= state->row_count) {
    return;
  }

  const app::CitTestEntry* entry = state->rows[state->current_test_index].entry;
  if (entry == nullptr) {
    return;
  }

  if (IsEntryId(*entry, "infrared")) {
    ++state->infrared_transmit_attempt_count;
    state->infrared_last_transmit_succeeded =
        state->infrared != nullptr &&
        state->infrared->SendInfraredNec(
            kInfraredTestAddress, kInfraredTestCommand);
    if (state->infrared_last_transmit_succeeded) {
      ++state->infrared_transmit_success_count;
    }
    RefreshPeripheralTestData(state, *entry);
    return;
  }
  if (IsEntryId(*entry, "vibration")) {
    lv_label_set_text(
        state->test_data_label, "vibration data:\nplaying RAM waveforms...");
    lv_refr_now(nullptr);

    uint8_t waveform_count = 0;
    bool played = state->haptic != nullptr &&
                  state->haptic->ReadHapticWaveformCount(&waveform_count);
    uint8_t played_count = 0;
    if (played) {
      for (uint8_t sequence = 1; sequence <= waveform_count; ++sequence) {
        if (!state->haptic->PlayHapticWaveform(sequence, 1, UINT8_MAX, true)) {
          played = false;
          break;
        }
        ++played_count;
        vTaskDelay(pdMS_TO_TICKS(220));
      }
    }
    char text[160] = {};
    std::snprintf(text, sizeof(text),
        "vibration data:\n"
        "status: %s\n"
        "played waveforms: %u\n"
        "gain: 255\n"
        "loop count: 1",
        played ? "played all RAM waveforms" : "playback failed",
        static_cast<unsigned int>(played_count));
    lv_label_set_text(state->test_data_label, text);
    return;
  }
  if (IsEntryId(*entry, "speaker")) {
    if (state->audio != nullptr && state->audio->StartSpeakerTone()) {
      RefreshSpeakerTestData(state);
      return;
    }

    hal::SpeakerStatus status;
    const bool status_read =
        state->audio != nullptr && state->audio->ReadSpeakerToneStatus(&status);
    lv_label_set_text(state->test_data_label,
        status_read && status.running ? "speaker data:\nstatus: already playing"
                                      : "speaker data:\nstatus: start failed");
  }
}

/**
 * @brief 创建测试页面底部的操作按钮
 * @param parent 父对象
 * @param text 显示文本
 * @param color 背景颜色
 * @param text_color 文本颜色
 * @param align 对齐方式
 * @param x X 坐标
 * @param callback 事件回调
 * @param state CIT 页面状态
 * @return 创建成功返回对象指针，否则返回 nullptr
 */
lv_obj_t* CreateTestActionButton(lv_obj_t* parent, const char* text,
    uint32_t color, uint32_t text_color, lv_align_t align, int x,
    lv_event_cb_t callback, CitViewState* state) {
  lv_obj_t* button = lv_button_create(parent);
  if (button == nullptr) {
    return nullptr;
  }

  const bool compact = state != nullptr && state->compact;
  lv_obj_set_size(button, CitButtonWidth(compact), CitButtonHeight(compact));
  lv_obj_align(button, align, x, 0);
  lv_obj_set_style_radius(button, compact ? 8 : 10, LV_PART_MAIN);
  lv_obj_set_style_bg_color(button, lv_color_hex(color), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(button, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_shadow_width(button, 0, LV_PART_MAIN);
  lv_obj_set_style_border_width(button, 0, LV_PART_MAIN);
  if (!AddPressCancelOnLeave(button)) {
    lv_obj_delete(button);
    return nullptr;
  }
  lv_obj_add_event_cb(button, callback, LV_EVENT_CLICKED, state);
  AddTouchTraceEventCallbacks(button, state);

  lv_obj_t* label = CreateLabel(
      button, text, lv_color_hex(text_color), CitBodyFont(compact));
  if (label == nullptr) {
    lv_obj_delete(button);
    return nullptr;
  }
  lv_obj_center(label);
  return button;
}

/**
 * @brief 创建测试页面中间的开始按钮
 * @param parent 父对象
 * @param text 显示文本
 * @param callback 事件回调
 * @param state CIT 页面状态
 * @return 创建成功返回对象指针，否则返回 nullptr
 */
lv_obj_t* CreateCenterButton(lv_obj_t* parent, const char* text,
    lv_event_cb_t callback, CitViewState* state) {
  lv_obj_t* button = lv_button_create(parent);
  if (button == nullptr) {
    return nullptr;
  }

  const bool compact = state != nullptr && state->compact;
  lv_obj_set_size(
      button, CitStartButtonWidth(compact), CitStartButtonHeight(compact));
  lv_obj_center(button);
  lv_obj_set_style_radius(button, compact ? 10 : 12, LV_PART_MAIN);
  lv_obj_set_style_bg_color(
      button, lv_color_hex(theme::FixedColors().action), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(button, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_shadow_width(button, 0, LV_PART_MAIN);
  lv_obj_set_style_border_width(button, 0, LV_PART_MAIN);
  if (!AddPressCancelOnLeave(button)) {
    lv_obj_delete(button);
    return nullptr;
  }
  if (callback != nullptr) {
    lv_obj_add_event_cb(button, callback, LV_EVENT_CLICKED, state);
  }

  lv_obj_t* label = CreateLabel(button, text,
      lv_color_hex(theme::FixedColors().on_action), CitBodyFont(compact));
  if (label == nullptr) {
    lv_obj_delete(button);
    return nullptr;
  }
  lv_obj_center(label);
  return button;
}

/**
 * @brief 创建测试页面底部的通过和失败按钮栏
 * @param parent 父对象
 * @param state CIT 页面状态
 * @return 创建成功返回对象指针，否则返回 nullptr
 */
lv_obj_t* CreateTestButtonBar(lv_obj_t* parent, CitViewState* state) {
  lv_obj_t* button_bar = lv_obj_create(parent);
  if (button_bar == nullptr) {
    return nullptr;
  }

  const bool compact = state != nullptr && state->compact;
  const int button_center_offset =
      (CitButtonWidth(compact) + CitButtonGap(compact)) / 2;
  lv_obj_remove_flag(button_bar, LV_OBJ_FLAG_SCROLLABLE);
  AddTouchTraceEventCallbacks(button_bar, state);
  lv_obj_set_size(button_bar, LV_PCT(100), CitButtonBarHeight(compact));
  lv_obj_align(button_bar, LV_ALIGN_BOTTOM_MID, 0, 0);
  lv_obj_set_style_bg_color(button_bar,
      lv_color_hex(theme::ActiveThemeColors().surface_container_low),
      LV_PART_MAIN);
  lv_obj_set_style_bg_opa(button_bar, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_radius(button_bar, 0, LV_PART_MAIN);
  lv_obj_set_style_border_width(button_bar, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(button_bar, 0, LV_PART_MAIN);

  if (CreateTestActionButton(button_bar, "FAIL",
          theme::ActiveThemeColors().button_secondary,
          theme::ActiveThemeColors().on_button_secondary, LV_ALIGN_CENTER,
          -button_center_offset, TestFailButtonEventCallback,
          state) == nullptr ||
      CreateTestActionButton(button_bar, "PASS", theme::FixedColors().action,
          theme::FixedColors().on_action, LV_ALIGN_CENTER,
          button_center_offset, TestPassButtonEventCallback,
          state) == nullptr) {
    lv_obj_delete(button_bar);
    return nullptr;
  }

  return button_bar;
}

/**
 * @brief 获取测试项的默认提示文案
 * @param entry 测试项
 * @return 字符串指针
 */
const char* GetTestHint(const app::CitTestEntry& entry) {
  if (IsEntryId(entry, "version")) {
    return "Check firmware and device version information.";
  }
  if (IsEntryId(entry, "touch")) {
    return "Touch the screen and confirm the touch point is detected.";
  }
  if (IsEntryId(entry, "screen")) {
    return "Check the screen color and visible area.";
  }
  if (IsEntryId(entry, "vibration")) {
    return "Tap START VIB to play all RAM waveforms at max strength.";
  }
  if (IsEntryId(entry, "speaker")) {
    return "Tap START PLAY to play the built-in notification audio.";
  }
  if (IsEntryId(entry, "microphone")) {
    return "Confirm the microphone input.";
  }
  if (IsEntryId(entry, "imu")) {
    return "Move the device and confirm motion data is available.";
  }
  if (IsEntryId(entry, "battery_management")) {
    return "Confirm battery management diagnostics.";
  }
  if (IsEntryId(entry, "gps")) {
    return "Confirm GPS test requirements.";
  }
  if (IsEntryId(entry, "ethernet")) {
    return "Plug or unplug the Ethernet cable and wait for DHCP IP.";
  }
  if (IsEntryId(entry, "rtc")) {
    return "Confirm RTC time keeping.";
  }
  if (IsEntryId(entry, "wifi")) {
    return "Confirm WIFI time acquisition.";
  }
  return "Run the hardware test and choose PASS or FAIL.";
}

/**
 * @brief 创建测试页面的数据文本标签
 * @param parent 父对象
 * @param text 显示文本
 * @return 创建成功返回对象指针，否则返回 nullptr
 */
lv_obj_t* CreateDataLabel(lv_obj_t* parent, const char* text) {
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
  const lv_font_t* font = Font24();
#else
  const lv_font_t* font = Font28();
#endif
  lv_obj_t* label = CreateLabel(
      parent, text, lv_color_hex(theme::ActiveThemeColors().on_surface), font);
  if (label == nullptr) {
    return nullptr;
  }

  lv_obj_set_width(label, LV_PCT(100));
  lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
  lv_obj_align(label, LV_ALIGN_TOP_LEFT, 0, 0);
  return label;
}

/**
 * @brief 设置 CIT 测试正文是否允许纵向滚动
 * @param content 测试正文容器
 * @param enabled 是否启用纵向滚动
 */
void SetTestContentVerticalScrollEnabled(lv_obj_t* content, bool enabled) {
  if (content == nullptr) {
    return;
  }

  if (!enabled) {
    lv_obj_remove_flag(content, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(content, LV_OBJ_FLAG_USER_4);
    lv_obj_set_scrollbar_mode(content, LV_SCROLLBAR_MODE_OFF);
    return;
  }

  lv_obj_add_flag(content, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_scroll_dir(content, LV_DIR_VER);
  lv_obj_set_scrollbar_mode(content, LV_SCROLLBAR_MODE_ACTIVE);
}

/**
 * @brief 创建多点触摸位置标记
 * @param state CIT 页面状态
 * @return 成功返回 true，否则返回 false
 */
bool CreateTouchPointMarkers(CitViewState* state) {
  if (state == nullptr || state->touch_trace_surface == nullptr) {
    return false;
  }

  for (size_t i = 0; i < state->touch_point_markers.size(); ++i) {
    lv_obj_t* marker = lv_obj_create(state->touch_trace_surface);
    if (marker == nullptr) {
      return false;
    }

    state->touch_point_markers[i] = marker;
    lv_obj_add_flag(marker, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(marker, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(marker, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(marker, kTouchMarkerSize, kTouchMarkerSize);
    lv_obj_set_style_radius(marker, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(
        marker, lv_color_hex(theme::FixedColors().action), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(marker, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(marker, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_obj_set_style_border_width(marker, 2, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(marker, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(marker, 0, LV_PART_MAIN);

    char marker_text[4] = {};
    std::snprintf(
        marker_text, sizeof(marker_text), "%u", static_cast<unsigned>(i + 1));
    lv_obj_t* label =
        CreateLabel(marker, marker_text, lv_color_hex(0xFFFFFF), Font28());
    if (label == nullptr) {
      return false;
    }
    lv_obj_center(label);
  }
  return true;
}

/**
 * @brief 格式化 CIT 版本测试中的 flash 剩余容量和总容量
 * @param chip 芯片信息
 * @param buffer 文本缓冲区
 * @param size 文本缓冲区大小
 */
void FormatCitFlashFreeTotal(
    const app::CurrentDeviceChipInfo& chip, char* buffer, size_t size) {
  if (buffer == nullptr || size == 0) {
    return;
  }

  if (chip.flash_total_bytes == 0) {
    std::snprintf(buffer, size, "unknown / unknown");
    return;
  }

  if (!chip.running_image_size_valid) {
    std::snprintf(buffer, size, "unknown / %lu bytes (%lu MB)",
        static_cast<unsigned long>(chip.flash_total_bytes),
        static_cast<unsigned long>(chip.flash_total_bytes / 1024 / 1024));
    return;
  }

  const uint64_t free_size =
      chip.flash_total_bytes > chip.running_image_bytes
          ? chip.flash_total_bytes - chip.running_image_bytes
          : 0;
  std::snprintf(buffer, size, "%llu / %lu bytes (%llu / %lu MB)",
      static_cast<unsigned long long>(free_size),
      static_cast<unsigned long>(chip.flash_total_bytes),
      static_cast<unsigned long long>(free_size / 1024 / 1024),
      static_cast<unsigned long>(chip.flash_total_bytes / 1024 / 1024));
}

/**
 * @brief 添加版本信息测试内容
 * @param content 内容容器
 * @param state CIT 页面状态
 * @return 成功返回 true，否则返回 false
 */
bool AddVersionContent(lv_obj_t* content, CitViewState* state) {
  if (content == nullptr || state == nullptr) {
    return false;
  }

  app::CurrentDeviceInfoSnapshot info;
  if (!app::ReadCurrentDeviceInfoSnapshot(state->device_info_provider, &info)) {
    return false;
  }

  char flash_size_text[96] = {};
  FormatCitFlashFreeTotal(info.chip, flash_size_text, sizeof(flash_size_text));

  char text[2048] = {};
  std::snprintf(text, sizeof(text),
      "[Chip]\n"
      "model: %s\n"
      "efuse mac:\n"
      "     %s\n"
      "revision: %d.%d\n"
      "cores: %d\n"
      "flash size free / total:\n"
      "     %s\n"
      "flash features: %s\n"
      "\n"
      "[Memory]\n"
      "free heap:\n"
      "     %lu bytes\n"
      "internal heap free / total:\n"
      "     %lu / %lu bytes\n"
      "psram free / total:\n"
      "     %lu / %lu bytes\n"
      "\n"
      "[Software]\n"
      "company: %s\n"
      "device model name: %s\n"
      "device model version: %s\n"
      "software name: %s\n"
      "software version: %s\n"
      "software build date:\n"
      "     %s %s\n"
      "esp-idf version:\n"
      "     %s\n"
      "target arch: %s\n"
      "\n"
      "[Screen]\n"
      "screen type: %s\n"
      "screen size: %d x %d\n"
      "screen pixel format: %s\n"
      "\n"
      "[Camera]\n"
      "camera type: %s\n"
      "camera pixel format: %s\n"
      "camera bits per pixel: %d\n"
      "camera buffer count: %d\n"
      "\n"
      "[LVGL]\n"
      "lvgl version: %d.%d.%d%s",
      info.chip.model, info.chip.efuse_mac, info.chip.revision_major,
      info.chip.revision_minor, info.chip.cores, flash_size_text,
      info.chip.flash_features,
      static_cast<unsigned long>(info.memory.free_heap_bytes),
      static_cast<unsigned long>(info.memory.internal_free_bytes),
      static_cast<unsigned long>(info.memory.internal_total_bytes),
      static_cast<unsigned long>(info.memory.psram_free_bytes),
      static_cast<unsigned long>(info.memory.psram_total_bytes),
      info.software.company, info.software.device_model_name,
      VersionWithoutPrefix(info.software.device_model_version),
      info.software.software_name,
      VersionWithoutPrefix(info.software.software_version),
      info.software.software_build_date,
      info.software.software_build_time,
      VersionWithoutPrefix(info.software.esp_idf_version),
      info.software.target_arch, info.screen.type, info.screen.width,
      info.screen.height, info.screen.pixel_format, info.camera.type,
      info.camera.pixel_format, info.camera.bits_per_pixel,
      info.camera.buffer_count, info.lvgl.major, info.lvgl.minor,
      info.lvgl.patch, info.lvgl.extra_info);

  return CreateDataLabel(content, text) != nullptr;
}

/**
 * @brief 添加触摸测试内容
 * @param content 内容容器
 * @param state CIT 页面状态
 * @return 成功返回 true，否则返回 false
 */
bool AddTouchContent(lv_obj_t* content, CitViewState* state) {
  if (state == nullptr || state->test_page == nullptr) {
    return false;
  }

  // 触摸轨迹测试需要接收完整的拖动手势，不能让正文容器参与滚动。
  SetTestContentVerticalScrollEnabled(content, false);

  state->touch_trace_point_count = 0;
  state->touch_trace_surface = nullptr;
  state->touch_trace_line = nullptr;
  state->touch_point_markers.fill(nullptr);

  lv_obj_t* trace_surface = lv_obj_create(state->test_page);
  if (trace_surface == nullptr) {
    return false;
  }
  state->touch_trace_surface = trace_surface;
  lv_obj_set_size(trace_surface, LV_PCT(100), LV_PCT(100));
  lv_obj_set_pos(trace_surface, 0, 0);
  lv_obj_remove_flag(trace_surface, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_remove_flag(trace_surface, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(trace_surface, LV_OBJ_FLAG_FLOATING);
  lv_obj_set_style_bg_opa(trace_surface, LV_OPA_TRANSP, LV_PART_MAIN);
  lv_obj_set_style_border_width(trace_surface, 0, LV_PART_MAIN);
  lv_obj_set_style_radius(trace_surface, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(trace_surface, 0, LV_PART_MAIN);
  AddTouchTraceEventCallbacks(state->test_page, state);
  AddTouchTraceEventCallbacks(content, state);

  state->touch_trace_line = lv_line_create(trace_surface);
  if (state->touch_trace_line == nullptr) {
    return false;
  }
  lv_obj_add_flag(state->touch_trace_line, LV_OBJ_FLAG_HIDDEN);
  lv_obj_remove_flag(state->touch_trace_line, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_style_line_color(
      state->touch_trace_line, lv_color_hex(kFailedColor), LV_PART_MAIN);
  lv_obj_set_style_line_width(
      state->touch_trace_line, kTouchTraceLineWidth, LV_PART_MAIN);
  lv_obj_set_style_line_rounded(state->touch_trace_line, true, LV_PART_MAIN);

  if (!CreateTouchPointMarkers(state)) {
    return false;
  }

  state->test_data_label = CreateDataLabel(content, "");
  if (state->test_data_label == nullptr) {
    return false;
  }
  if (state->lvgl_port != nullptr) {
    state->lvgl_port->SetTouchReadMode(
        hal::LvglPort::TouchReadMode::kMultiPoint);
  }
  RefreshTouchTestData(state);
  return true;
}

/**
 * @brief 添加屏幕颜色测试内容
 * @param content 内容容器
 * @param state CIT 页面状态
 * @return 成功返回 true，否则返回 false
 */
bool AddScreenColorContent(lv_obj_t* content, CitViewState* state) {
  state->screen_color_index = 0;
  lv_obj_t* hint = CreateDataLabel(content,
      "Tap START COLOR for full-screen red, green, "
      "blue, white, and black test.\nTap screen to switch colors.");
  if (hint == nullptr) {
    return false;
  }
  return CreateCenterButton(content, "START COLOR",
             ScreenColorStartButtonEventCallback, state) != nullptr;
}

/**
 * @brief 添加带中间开始按钮的测试内容
 * @param content 内容容器
 * @param state CIT 页面状态
 * @param data_text 数据文本
 * @param button_text 按钮文本
 * @return 成功返回 true，否则返回 false
 */
bool AddStartButtonContent(lv_obj_t* content, CitViewState* state,
    const char* data_text, const char* button_text) {
  state->test_data_label = CreateDataLabel(content, data_text);
  if (state->test_data_label == nullptr) {
    return false;
  }
  return CreateCenterButton(content, button_text,
             GenericStartButtonEventCallback, state) != nullptr;
}

/**
 * @brief 处理麦克风 ADC 到 DAC 直通开关事件
 * @param event LVGL 事件
 */
void MicrophoneAdcToDacSwitchEventCallback(lv_event_t* event) {
  if (lv_event_get_code(event) != LV_EVENT_VALUE_CHANGED) {
    return;
  }

  auto* state = static_cast<CitViewState*>(lv_event_get_user_data(event));
  lv_obj_t* switch_object = lv_event_get_target_obj(event);
  if (state == nullptr || switch_object == nullptr) {
    return;
  }

  const bool enable = lv_obj_has_state(switch_object, LV_STATE_CHECKED);
  if (state->audio == nullptr ||
      (enable && !state->audio->StartMicrophone()) ||
      !state->audio->SetAudioAdcToDac(enable)) {
    lv_obj_remove_state(switch_object, LV_STATE_CHECKED);
  }
  RefreshMicrophoneTestData(state);
}

/**
 * @brief 添加麦克风测试内容
 * @param content 内容容器
 * @param state CIT 页面状态
 * @return 成功返回 true，否则返回 false
 */
bool AddMicrophoneContent(lv_obj_t* content, CitViewState* state) {
  if (state == nullptr) {
    return false;
  }

  const bool compact = state->compact;
  const int scale_size = compact ? 180 : 360;
  const int needle_length = compact ? 72 : 150;
  lv_obj_t* scale = lv_scale_create(content);
  if (scale == nullptr) {
    return false;
  }
  state->microphone_scale = scale;
  lv_obj_set_size(scale, scale_size, scale_size);
  lv_obj_align(scale, LV_ALIGN_TOP_MID, 0, compact ? 4 : 36);
  lv_scale_set_mode(scale, LV_SCALE_MODE_ROUND_INNER);
  lv_obj_set_style_bg_opa(scale, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_bg_color(scale, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
  lv_obj_set_style_radius(scale, LV_RADIUS_CIRCLE, LV_PART_MAIN);
  lv_obj_set_style_clip_corner(scale, true, LV_PART_MAIN);
  lv_scale_set_label_show(scale, true);
  lv_scale_set_total_tick_count(scale, 51);
  lv_scale_set_major_tick_every(scale, 5);
  lv_obj_set_style_length(scale, compact ? 3 : 5, LV_PART_ITEMS);
  lv_obj_set_style_length(scale, compact ? 6 : 10, LV_PART_INDICATOR);
  lv_scale_set_range(scale, 0, 100);
  lv_scale_set_angle_range(scale, 270);
  lv_scale_set_rotation(scale, 135);

  lv_obj_t* needle = lv_line_create(scale);
  if (needle == nullptr) {
    return false;
  }
  state->microphone_needle = needle;
  lv_obj_set_style_line_width(needle, compact ? 2 : 3, LV_PART_MAIN);
  lv_obj_set_style_line_rounded(needle, true, LV_PART_MAIN);
  lv_scale_set_line_needle_value(scale, needle, needle_length, 0);

  lv_obj_t* label = CreateLabel(content, "microphone data:\nlevel: waiting",
      lv_color_hex(theme::ActiveThemeColors().on_surface),
      CitBodyFont(compact));
  if (label == nullptr) {
    return false;
  }
  state->test_data_label = label;
  lv_obj_set_width(label, LV_PCT(100));
  lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
  lv_obj_align(label, LV_ALIGN_TOP_MID, 0, compact ? 192 : 420);

  lv_obj_t* switch_label = CreateLabel(content, "adc -> dac",
      lv_color_hex(theme::ActiveThemeColors().on_surface),
      CitBodyFont(compact));
  if (switch_label == nullptr) {
    return false;
  }
  lv_obj_align(switch_label, LV_ALIGN_TOP_MID, 0, compact ? 276 : 560);

  lv_obj_t* switch_object = lv_switch_create(content);
  if (switch_object == nullptr) {
    return false;
  }
  state->microphone_adc_to_dac_switch = switch_object;
  lv_obj_set_size(switch_object, compact ? 68 : 90, compact ? 36 : 50);
  lv_obj_align(switch_object, LV_ALIGN_TOP_MID, 0, compact ? 310 : 610);
  lv_obj_set_style_bg_color(switch_object,
      lv_color_hex(theme::FixedColors().action),
      kSwitchCheckedIndicatorSelector);
  lv_obj_set_style_bg_opa(
      switch_object, LV_OPA_COVER, kSwitchCheckedIndicatorSelector);
  lv_obj_add_event_cb(switch_object, MicrophoneAdcToDacSwitchEventCallback,
      LV_EVENT_VALUE_CHANGED, state);

  if (state->audio == nullptr || !state->audio->StartMicrophone()) {
    lv_label_set_text(
        state->test_data_label, "microphone data:\nstatus: start failed");
    return true;
  }
  RefreshMicrophoneTestData(state);
  return true;
}

/**
 * @brief 在九轴数据下方创建磁场方向圆盘和角度标签
 * @param content 测试正文容器
 * @param state CIT 页面状态
 * @return 所有控件创建成功返回 true，否则返回 false
 */
bool CreateImuMagneticDial(lv_obj_t* content, CitViewState* state) {
  lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(
      content, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  const bool compact = state->compact;
  lv_obj_set_style_pad_row(content, compact ? 10 : 24, LV_PART_MAIN);

  const auto& colors = theme::ActiveThemeColors();
  state->imu_magnetic_dial = lv_obj_create(content);
  if (state->imu_magnetic_dial == nullptr) {
    return false;
  }
  auto* dial = state->imu_magnetic_dial;
  lv_obj_remove_style_all(dial);
  lv_obj_remove_flag(dial, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_remove_flag(dial, LV_OBJ_FLAG_CLICKABLE);
  const int diameter =
      std::min(compact ? 140 : kImuMagneticDialSize, state->width - 48);
  lv_obj_set_size(dial, diameter, diameter);
  lv_obj_set_style_radius(dial, LV_RADIUS_CIRCLE, LV_PART_MAIN);
  lv_obj_set_style_border_width(dial, 2, LV_PART_MAIN);
  lv_obj_set_style_border_color(
      dial, lv_color_hex(colors.on_surface), LV_PART_MAIN);

  state->imu_magnetic_pointer = lv_line_create(dial);
  if (state->imu_magnetic_pointer == nullptr) {
    return false;
  }
  lv_obj_set_pos(state->imu_magnetic_pointer, 0, 0);
  lv_obj_set_style_line_color(state->imu_magnetic_pointer,
      lv_color_hex(colors.on_surface), LV_PART_MAIN);
  lv_obj_set_style_line_width(state->imu_magnetic_pointer, 2, LV_PART_MAIN);
  lv_obj_set_style_line_rounded(state->imu_magnetic_pointer, true, LV_PART_MAIN);
  lv_obj_add_flag(state->imu_magnetic_pointer, LV_OBJ_FLAG_HIDDEN);

  state->imu_magnetic_angle = CreateLabel(
      content, "--", lv_color_hex(colors.on_surface), CitBodyFont(compact));
  if (state->imu_magnetic_angle == nullptr) {
    return false;
  }
  state->imu_magnetic_calibration_label = CreateLabel(content, "Uncalibrated",
      lv_color_hex(colors.on_surface_variant), CitBodyFont(compact));
  if (state->imu_magnetic_calibration_label == nullptr) {
    return false;
  }
  return true;
}

/**
 * @brief 添加依赖诊断数据的测试内容
 * @param content 内容容器
 * @param state CIT 页面状态
 * @param entry 测试项
 * @return 成功返回 true，否则返回 false
 */
bool AddDiagnosticsContent(
    lv_obj_t* content, CitViewState* state, const app::CitTestEntry& entry) {
  const char* initial_text = "diagnostics data:";
  if (IsEntryId(entry, "imu")) {
    initial_text = "imu data:\nstatus: starting";
  } else if (IsEntryId(entry, "battery_management")) {
    initial_text = "battery management test data:";
  }

  state->test_data_label = CreateDataLabel(content, initial_text);
  if (state->test_data_label == nullptr) {
    return false;
  }

  if (IsEntryId(entry, "imu")) {
    if (!CreateImuMagneticDial(content, state)) {
      return false;
    }
    state->imu_sample = ImuSample();
    if (state->retiring_imu_session != nullptr &&
        state->retiring_imu_session->completed.load(
            std::memory_order_acquire)) {
      state->retiring_imu_session.reset();
    }
    state->imu_session =
        StartImuSession(state->imu, state->retiring_imu_session);
    if (state->imu_session == nullptr) {
      lv_label_set_text(
          state->test_data_label, "imu data:\nstatus: start failed");
    }
    return true;
  }

  RefreshActiveTestData(state);
  return true;
}

/**
 * @brief 按 lat、lon 上下两组预留坐标字段，每组固定四行并显示占位符
 * @param content GPS 测试内容容器
 * @param state 接收坐标标签指针的 CIT 页面状态
 * @return 两组坐标标签均创建成功返回 true，否则返回 false
 */
bool CreateGpsCoordinateContent(lv_obj_t* content, CitViewState* state) {
  lv_obj_t* coordinates = lv_obj_create(content);
  if (coordinates == nullptr) {
    return false;
  }
  lv_obj_remove_style_all(coordinates);
  lv_obj_remove_flag(coordinates, LV_OBJ_FLAG_SCROLLABLE);
  constexpr int kLineSpace = 4;
  const lv_font_t* font = CitBodyFont(state->compact);
  const int group_height = font->line_height * 4 + kLineSpace * 3;
  const int group_gap = font->line_height;
  lv_obj_set_size(coordinates, LV_PCT(100), group_height * 2 + group_gap);
  lv_obj_set_flex_flow(coordinates, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(coordinates, group_gap, LV_PART_MAIN);
  for (size_t i = 0; i < state->gps_coordinate_labels.size(); ++i) {
    lv_obj_t* label = CreateLabel(coordinates, "",
        lv_color_hex(theme::ActiveThemeColors().on_surface), font);
    if (label == nullptr) {
      return false;
    }
    state->gps_coordinate_labels[i] = label;
    lv_obj_set_size(label, LV_PCT(100), group_height);
    lv_obj_set_style_text_line_space(label, kLineSpace, LV_PART_MAIN);
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
  }
  RefreshGpsCoordinates(state, nullptr);
  return true;
}

/**
 * @brief 按独立列宽创建卫星列表的表头或数据行
 * @param parent 行对象的父容器
 * @param cells 输出序号、星座、编号、信号和状态的标签指针
 * @param header 是否创建表头
 * @param index 数据行的零基索引，表头不使用此参数
 * @return 整行创建成功返回 true，否则返回 false
 */
bool CreateGpsSatelliteRow(lv_obj_t* parent,
    std::array<lv_obj_t*, 5>* cells, bool header, size_t index = 0) {
  lv_obj_t* row = lv_obj_create(parent);
  if (row == nullptr) {
    return false;
  }
  lv_obj_remove_style_all(row);
  lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_size(row, LV_PCT(100), kGpsSatelliteRowHeight);
  lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
      LV_FLEX_ALIGN_CENTER);
  constexpr int kWidths[] = {8, 18, 12, 32, 30};
  constexpr const char* kHeadings[] = {"#", "GNSS", "ID", "C/N0", "Status"};
  const auto& colors = theme::ActiveThemeColors();
  for (size_t column = 0; column < cells->size(); ++column) {
    (*cells)[column] = CreateLabel(row, header ? kHeadings[column] : "--",
        lv_color_hex(header ? colors.on_surface_variant : colors.on_surface),
        CitBodyFont(
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
            true
#else
            false
#endif
            ));
    if ((*cells)[column] == nullptr) {
      return false;
    }
    lv_obj_set_width((*cells)[column], LV_PCT(kWidths[column]));
    lv_label_set_long_mode((*cells)[column], LV_LABEL_LONG_CLIP);
  }
  if (!header) {
    lv_label_set_text_fmt((*cells)[0], "%u",
        static_cast<unsigned int>(index + 1));
  }
  return true;
}

/**
 * @brief 创建卫星统计和完整 20 行列表，随 GPS 页面整体滚动
 * @param content GPS 测试内容容器
 * @param state 接收统计标签和列表标签指针的 CIT 页面状态
 * @return 所有控件创建成功返回 true，否则返回 false
 */
bool CreateGpsSatelliteList(lv_obj_t* content, CitViewState* state) {
  lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(content, 12, LV_PART_MAIN);
  state->gps_satellite_summary = CreateLabel(content, "",
      lv_color_hex(theme::ActiveThemeColors().on_surface),
      CitBodyFont(state->compact));
  if (state->gps_satellite_summary == nullptr) {
    return false;
  }
  lv_obj_set_width(state->gps_satellite_summary, LV_PCT(100));
  lv_label_set_long_mode(state->gps_satellite_summary, LV_LABEL_LONG_WRAP);

  lv_obj_t* panel = lv_obj_create(content);
  if (panel == nullptr) {
    return false;
  }
  lv_obj_remove_style_all(panel);
  lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_size(panel, LV_PCT(100),
      kGpsSatelliteRowHeight + kGpsSatelliteListHeight);
  lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
  std::array<lv_obj_t*, 5> headings = {};
  if (!CreateGpsSatelliteRow(panel, &headings, true)) {
    return false;
  }

  lv_obj_t* list = lv_obj_create(panel);
  if (list == nullptr) {
    return false;
  }
  lv_obj_remove_style_all(list);
  // 固定排出全部 20 行，随 GPS 页面整体滚动。
  lv_obj_remove_flag(list, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_OFF);
  lv_obj_set_size(list, LV_PCT(100), kGpsSatelliteListHeight);
  lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
  for (size_t i = 0; i < state->gps_satellite_rows.size(); ++i) {
    if (!CreateGpsSatelliteRow(list, &state->gps_satellite_rows[i], false, i)) {
      return false;
    }
  }
  RefreshGpsSatelliteData(state, nullptr);
  return true;
}

/**
 * @brief 添加 GPS 测试内容并启动后台采集会话
 * @param content 内容容器
 * @param state CIT 页面状态
 * @return 成功返回 true，否则返回 false
 */
bool AddGpsContent(lv_obj_t* content, CitViewState* state) {
  if (state == nullptr) {
    return false;
  }

  state->gps_elapsed_ms = 0;
  state->gps_update_interval_ms = 1000;
  state->gps_status = hal::GpsStatus();
  state->gps_status_valid = false;
  state->gps_positioned = false;
  state->test_data_label =
      CreateDataLabel(content, "GPS data:\nstatus: starting");
  if (state->test_data_label == nullptr) {
    return false;
  }
  if (!CreateGpsCoordinateContent(content, state)) {
    return false;
  }
  if (!CreateGpsSatelliteList(content, state)) {
    return false;
  }

  if (state->retiring_gps_session != nullptr &&
      state->retiring_gps_session->completed.load(std::memory_order_acquire)) {
    state->retiring_gps_session.reset();
  }
  state->gps_session = StartGpsSession(state->gps, state->retiring_gps_session);
  if (state->gps_session == nullptr) {
    lv_label_set_text(
        state->test_data_label, "GPS data:\nstatus: start failed");
  }
  return true;
}

/**
 * @brief 添加以太网测试内容并异步启动检测
 * @param content 内容容器
 * @param state CIT 页面状态
 * @return 成功返回 true，否则返回 false
 */
bool AddEthernetContent(lv_obj_t* content, CitViewState* state) {
  if (state == nullptr) {
    return false;
  }

  state->test_data_label =
      CreateDataLabel(content, "Ethernet data:\nstatus: starting");
  if (state->test_data_label == nullptr) {
    return false;
  }

  if (state->ethernet == nullptr ||
      !state->ethernet->SetEthernetEnabled(true)) {
    lv_label_set_text(
        state->test_data_label, "Ethernet data:\nstatus: start failed");
    return true;
  }

  RefreshEthernetTestData(state);
  return true;
}

/**
 * @brief 添加 WiFi 获取时间测试内容并临时连接工厂热点
 * @param content 内容容器
 * @param state CIT 页面状态
 * @return 成功返回 true，否则返回 false
 */
bool AddWifiContent(lv_obj_t* content, CitViewState* state) {
  if (state == nullptr) {
    return false;
  }

  state->test_data_label =
      CreateDataLabel(content, "WIFI time data:\nstatus: starting");
  if (state->test_data_label == nullptr) {
    return false;
  }

  if (state->wifi == nullptr) {
    lv_label_set_text(
        state->test_data_label, "WIFI time data:\nstatus: start failed");
    return true;
  }
  app::SetWifiAutoConnectPaused(true);
  if (!state->wifi->StartWifiTimeTest()) {
    app::SetWifiAutoConnectPaused(false);
    lv_label_set_text(
        state->test_data_label, "WIFI time data:\nstatus: start failed");
    return true;
  }

  RefreshWifiTestData(state);
  return true;
}

/**
 * @brief 添加 RTC 测试内容并刷新 PCF8563 时间数据
 * @param content 内容容器
 * @param state CIT 页面状态
 * @return 成功返回 true，否则返回 false
 */
bool AddRtcContent(lv_obj_t* content, CitViewState* state) {
  if (state == nullptr) {
    return false;
  }

  state->test_data_label =
      CreateDataLabel(content, "RTC data:\nstatus: starting");
  if (state->test_data_label == nullptr) {
    return false;
  }

  RefreshRtcTestData(state);
  return true;
}

/**
 * @brief 添加键盘扩展按键和文本输入测试内容
 * @param content 内容容器
 * @param state CIT 页面状态
 * @return 页面创建成功返回 true
 */
bool AddKeyboardContent(lv_obj_t* content, CitViewState* state) {
  if (content == nullptr || state == nullptr) {
    return false;
  }

  SetTestContentVerticalScrollEnabled(content, true);
  lv_obj_add_event_cb(content, KeyboardTestBackgroundClickedEventCallback,
      LV_EVENT_CLICKED, state);
  if (state->test_page != nullptr) {
    lv_obj_add_event_cb(state->test_page,
        KeyboardTestBackgroundClickedEventCallback, LV_EVENT_CLICKED, state);
  }
  state->keyboard_test_key_received = false;
  state->keyboard_test_owns_expansion = false;
  state->keyboard_test_key_label =
      CreateDataLabel(content, "Keyboard status: preparing...");
  if (state->keyboard_test_key_label == nullptr) {
    return false;
  }
  state->test_data_label = state->keyboard_test_key_label;
  lv_obj_set_height(state->keyboard_test_key_label, state->compact ? 56 : 88);

  lv_obj_t* text_area = lv_textarea_create(content);
  if (text_area == nullptr) {
    return false;
  }
  state->keyboard_test_text_area = text_area;
  lv_obj_add_flag(text_area, LV_OBJ_FLAG_GESTURE_BUBBLE);
  lv_obj_add_flag(text_area, LV_OBJ_FLAG_SCROLL_CHAIN_VER);
  lv_obj_set_size(text_area, LV_PCT(100), kKeyboardTestTextAreaHeight);
  lv_obj_align(text_area, LV_ALIGN_TOP_MID, 0, kKeyboardTestTextAreaTop);
  lv_textarea_set_one_line(text_area, false);
  lv_textarea_set_max_length(text_area, kKeyboardTestMaximumTextLength);
  lv_textarea_set_accepted_chars(text_area, kKeyboardTestAcceptedChars);
  lv_textarea_set_placeholder_text(
      text_area, "Type all supported characters here...");
  lv_obj_set_style_text_font(text_area, CitBodyFont(state->compact), LV_PART_MAIN);
  lv_obj_set_style_text_color(text_area,
      lv_color_hex(theme::ActiveThemeColors().on_surface), LV_PART_MAIN);
  lv_obj_set_style_bg_color(text_area,
      lv_color_hex(theme::ActiveThemeColors().surface_container_high),
      LV_PART_MAIN);
  lv_obj_set_style_bg_color(text_area,
      lv_color_hex(theme::ActiveThemeColors().surface_container_high),
      LV_STATE_FOCUSED);
  lv_obj_set_style_bg_opa(text_area, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_bg_opa(text_area, LV_OPA_COVER, LV_STATE_FOCUSED);
  lv_obj_set_style_border_width(text_area, 0, LV_PART_MAIN);
  lv_obj_set_style_radius(text_area, kKeyboardTestTextAreaRadius, LV_PART_MAIN);
  lv_obj_set_style_pad_all(text_area, 20, LV_PART_MAIN);
  lv_obj_set_scrollbar_mode(text_area, LV_SCROLLBAR_MODE_OFF);

  if (state->test_page == nullptr) {
    return false;
  }
  SharedKeyboardConfig keyboard_config;
  keyboard_config.width = state->width;
  keyboard_config.height =
      state->height * kKeyboardTestKeyboardHeightPercent / 100;
  state->keyboard_test_screen_keyboard =
      CreateSharedKeyboard(state->test_page, keyboard_config);
  if (state->keyboard_test_screen_keyboard == nullptr ||
      !AttachSharedKeyboardToTextArea(state->keyboard_test_screen_keyboard,
          text_area, kKeyboardTestAcceptedChars)) {
    return false;
  }
  lv_obj_add_flag(
      state->keyboard_test_screen_keyboard, LV_OBJ_FLAG_GESTURE_BUBBLE);

  state->keyboard_test_active = true;
  if (state->lvgl_port != nullptr) {
    state->lvgl_port->SetKeyboardInputEventCallback(
        [state](const hal::KeyboardInputEvent& event) {
          HandleKeyboardTestInputEvent(state, event);
        });
  }
  if (state->keyboard_expansion == nullptr) {
    lv_label_set_text(
        state->keyboard_test_key_label, "Keyboard status: unsupported");
    return true;
  }

  hal::KeyboardExpansionStatus status;
  if (!state->keyboard_expansion->ReadKeyboardExpansionStatus(&status)) {
    lv_label_set_text(
        state->keyboard_test_key_label, "Keyboard status: unavailable");
    return true;
  }
  if (status.state == hal::KeyboardExpansionState::kReady ||
      status.state == hal::KeyboardExpansionState::kScanning) {
    RefreshKeyboardTestData(state);
    return true;
  }

  if (status.state == hal::KeyboardExpansionState::kDisconnected &&
      !state->keyboard_expansion->DisableKeyboardExpansion()) {
    lv_label_set_text(
        state->keyboard_test_key_label, "Keyboard status: cleanup failed");
    return true;
  }
  if (!state->keyboard_expansion->StartKeyboardExpansionScan()) {
    lv_label_set_text(state->keyboard_test_key_label,
        "Keyboard status: initialization failed");
    return true;
  }
  state->keyboard_test_owns_expansion = true;
  RefreshKeyboardTestData(state);
  return true;
}

/**
 * @brief 添加扩展外设测试内容并启动对应硬件
 * @param content 内容容器
 * @param state CIT 页面状态
 * @param entry 测试项
 * @return 页面创建成功返回 true
 */
bool AddPeripheralContent(
    lv_obj_t* content, CitViewState* state, const app::CitTestEntry& entry) {
  if (state == nullptr) {
    return false;
  }
  state->test_data_label =
      CreateDataLabel(content, "hardware data:\nstatus: starting");
  if (state->test_data_label == nullptr) {
    return false;
  }

  bool started = false;
  if (IsEntryId(entry, "nfc")) {
    const bool expansion_nfc_ready = state->keyboard_expansion == nullptr ||
                                     IsKeyboardExpansionNfcReady(state);
    started = expansion_nfc_ready && state->nfc != nullptr &&
              state->nfc->SetNfcPollingEnabled(true);
  } else if (IsEntryId(entry, "cellular")) {
    state->cellular_start_pending = false;
    state->cellular_start_failed = false;
    if (state->retiring_gps_session != nullptr &&
        !state->retiring_gps_session->completed.load(
            std::memory_order_acquire)) {
      state->cellular_start_pending = true;
      lv_label_set_text(state->test_data_label,
          "cellular test:\nstatus: waiting for GPS shutdown");
      return true;
    }
    state->retiring_gps_session.reset();
    started =
        state->cellular != nullptr && state->cellular->SetCellularEnabled(true);
    state->cellular_start_failed = !started;
  }

  if (!started) {
    lv_label_set_text(
        state->test_data_label, "hardware data:\nstatus: start failed");
    return true;
  }
  RefreshPeripheralTestData(state, entry);
  return true;
}

/**
 * @brief 添加红外 NEC 收发测试内容并启动连续接收
 * @param content 内容容器
 * @param state CIT 页面状态
 * @param entry 红外测试项
 * @return 页面创建成功返回 true
 */
bool AddInfraredContent(
    lv_obj_t* content, CitViewState* state, const app::CitTestEntry& entry) {
  if (state == nullptr) {
    return false;
  }

  state->infrared_last_transmit_succeeded = false;
  state->infrared_transmit_attempt_count = 0;
  state->infrared_transmit_success_count = 0;
  lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(
      content, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_row(content, 24, LV_PART_MAIN);
  state->test_data_label =
      CreateDataLabel(content, "infrared NEC transceiver:\nstatus: starting");
  if (state->test_data_label == nullptr) {
    return false;
  }
  if (CreateCenterButton(content, "SEND NEC", GenericStartButtonEventCallback,
          state) == nullptr) {
    return false;
  }

  if (state->infrared != nullptr) {
    state->infrared->SetInfraredReceiverEnabled(true);
  }
  RefreshPeripheralTestData(state, entry);
  return true;
}

/**
 * @brief 添加普通数据展示类测试内容
 * @param content 内容容器
 * @param entry 测试项
 * @return 成功返回 true，否则返回 false
 */
bool AddPlainDataContent(lv_obj_t* content, const app::CitTestEntry& entry) {
  return CreateDataLabel(content, GetTestHint(entry)) != nullptr;
}

/**
 * @brief 根据测试项类型填充测试页面内容
 * @param content 内容容器
 * @param state CIT 页面状态
 * @param entry 测试项
 * @return 成功返回 true，否则返回 false
 */
bool PopulateTestContent(
    lv_obj_t* content, CitViewState* state, const app::CitTestEntry& entry) {
  if (IsEntryId(entry, "version")) {
    return AddVersionContent(content, state);
  }
  if (IsEntryId(entry, "touch")) {
    return AddTouchContent(content, state);
  }
  if (IsEntryId(entry, "screen")) {
    return AddScreenColorContent(content, state);
  }
  if (IsEntryId(entry, "vibration")) {
    return AddStartButtonContent(
        content, state, "vibration data:", "START VIB");
  }
  if (IsEntryId(entry, "speaker")) {
    return AddStartButtonContent(content, state, "speaker data:", "START PLAY");
  }
  if (IsEntryId(entry, "microphone")) {
    return AddMicrophoneContent(content, state);
  }
  if (IsEntryId(entry, "gps")) {
    return AddGpsContent(content, state);
  }
  if (IsEntryId(entry, "keyboard")) {
    return AddKeyboardContent(content, state);
  }
  if (IsEntryId(entry, "ethernet")) {
    return AddEthernetContent(content, state);
  }
  if (IsEntryId(entry, "wifi")) {
    return AddWifiContent(content, state);
  }
  if (IsEntryId(entry, "rtc")) {
    return AddRtcContent(content, state);
  }
  if (IsEntryId(entry, "imu") || IsEntryId(entry, "battery_management")) {
    return AddDiagnosticsContent(content, state, entry);
  }
  if (IsEntryId(entry, "infrared")) {
    return AddInfraredContent(content, state, entry);
  }
  if (IsEntryId(entry, "nfc") || IsEntryId(entry, "cellular")) {
    return AddPeripheralContent(content, state, entry);
  }
  return AddPlainDataContent(content, entry);
}

/**
 * @brief 删除当前测试页面对象
 * @param state CIT 页面状态
 */
void DeleteTestPage(CitViewState* state) {
  if (state == nullptr || state->test_page == nullptr) {
    return;
  }

  if (state->refresh_timer != nullptr) {
    lv_timer_set_period(state->refresh_timer, kCitRefreshPeriodMs);
  }
  StopActiveTestHardware(state);
  lv_anim_delete(state, SetMicrophoneNeedleValue);
  DeleteWindowTransition(state->test_page);
  lv_obj_delete(state->test_page);
  ClearTestPageState(state);
}

/**
 * @brief 显示指定索引的测试页面
 * @param state CIT 页面状态
 * @param index 测试项索引
 * @return 成功返回 true，否则返回 false
 */
bool ShowCitTest(CitViewState* state, size_t index) {
  if (state == nullptr || state->root == nullptr || index >= state->row_count) {
    return false;
  }

  SetCitRowsClickable(state, false);
  DeleteTestPage(state);
  state->test_content = nullptr;
  state->test_data_label = nullptr;
  state->current_test_index = index;
  const CitStatusRow& row = state->rows[index];
  if (row.entry == nullptr) {
    return false;
  }
  if (state->refresh_timer != nullptr) {
    uint32_t refresh_period_ms = kCitRefreshPeriodMs;
    if (IsEntryId(*row.entry, "imu")) {
      refresh_period_ms = kImuRefreshPeriodMs;
    } else if (IsEntryId(*row.entry, "microphone")) {
      refresh_period_ms = kMicrophoneRefreshPeriodMs;
    }
    lv_timer_set_period(state->refresh_timer, refresh_period_ms);
  }

  lv_obj_t* page = lv_obj_create(state->root);
  if (page == nullptr) {
    return false;
  }
  state->test_page = page;
  state->test_page_closing = false;
  RegisterEncoderNavigationScope(page);
  if (!RegisterBackNavigationHandler(page, [state]() { ShowCitList(state); })) {
    DeleteTestPage(state);
    return false;
  }
  lv_obj_remove_flag(page, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_size(page, LV_PCT(100), LV_PCT(100));
  lv_obj_set_pos(page, state->width, 0);
  lv_obj_set_style_bg_color(
      page, lv_color_hex(kCitBackgroundColor), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(page, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_radius(page, 0, LV_PART_MAIN);
  lv_obj_set_style_border_width(page, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(page, 0, LV_PART_MAIN);

  const bool compact = state->compact;
  const int title_width = state->width - 2 * kTitleLeft;
  lv_obj_t* title = CreateLabel(page, row.entry->name,
      lv_color_hex(kCitTitleColor), CitTitleFont(compact));
  if (title == nullptr) {
    DeleteTestPage(state);
    return false;
  }
  lv_obj_set_size(title, title_width, compact ? 42 : 70);
  lv_label_set_long_mode(title, LV_LABEL_LONG_SCROLL_CIRCULAR);
  lv_obj_align(title, LV_ALIGN_TOP_LEFT, kTitleLeft, CitTitleTop(compact));

  const bool has_encoder = state->lvgl_port != nullptr &&
                           state->lvgl_port->encoder_group() != nullptr;
  lv_obj_t* content = has_encoder ? CreateEncoderNavigationScrollArea(page)
                                  : lv_obj_create(page);
  if (content == nullptr) {
    DeleteTestPage(state);
    return false;
  }
  state->test_content = content;
  SetTestContentVerticalScrollEnabled(content, true);
  lv_obj_set_size(content, LV_PCT(100),
      state->height - CitListTop(compact) - CitButtonBarHeight(compact));
  lv_obj_set_style_bg_color(content,
      lv_color_hex(theme::ActiveThemeColors().surface_container_low),
      LV_PART_MAIN);
  lv_obj_set_style_bg_opa(content, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_radius(content, 0, LV_PART_MAIN);
  lv_obj_set_style_border_width(content, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(content, compact ? 12 : 24, LV_PART_MAIN);
  lv_obj_align(content, LV_ALIGN_TOP_MID, 0, CitListTop(compact));

  if (!PopulateTestContent(content, state, *row.entry)) {
    DeleteTestPage(state);
    return false;
  }

  if (CreateTestButtonBar(page, state) == nullptr) {
    DeleteTestPage(state);
    return false;
  }
  if (state->keyboard_test_screen_keyboard != nullptr) {
    lv_obj_move_to_index(state->keyboard_test_screen_keyboard, -1);
  }

  if (state->touch_trace_surface != nullptr) {
    lv_obj_move_to_index(state->touch_trace_surface, -1);
  }

  if (!StartSlideLeftWindowTransition(
          page, state->width, kPageSlideAnimationMs, state, nullptr)) {
    lv_obj_set_x(page, 0);
  }
  return true;
}

/**
 * @brief 显示 CIT 列表页面
 * @param state CIT 页面状态
 */
void ShowCitList(CitViewState* state) {
  if (state == nullptr) {
    return;
  }

  if (state->list_page != nullptr) {
    lv_obj_remove_flag(state->list_page, LV_OBJ_FLAG_HIDDEN);
  }
  if (state->test_page == nullptr) {
    SetCitRowsClickable(state, true);
    return;
  }
  if (state->test_page_closing) {
    return;
  }

  SetCitRowsClickable(state, false);
  StopActiveTestHardware(state);
  state->test_page_closing = true;
  if (!StartSlideRightWindowTransition(state->test_page, state->width,
          kPageSlideAnimationMs, state, TestPageCloseCompletedCallback)) {
    FinishTestPageClose(state);
  }
}

/**
 * @brief 创建 CIT 列表中的单行测试项
 * @param parent 父对象
 * @param entry 测试项
 * @param state CIT 页面状态
 * @return 创建成功返回对象指针，否则返回 nullptr
 */
lv_obj_t* CreateStatusRow(
    lv_obj_t* parent, const app::CitTestEntry& entry, CitViewState* state) {
  if (state == nullptr || state->row_count >= state->rows.size()) {
    return nullptr;
  }

  lv_obj_t* row = lv_obj_create(parent);
  if (row == nullptr) {
    return nullptr;
  }

  const bool compact = state->compact;
  const int row_height = CitRowHeight(compact);
  lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_size(row, LV_PCT(100), row_height);
  lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, LV_PART_MAIN);
  lv_obj_set_style_border_width(row, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(row, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_left(row, 0, LV_PART_MAIN);

  lv_obj_t* pressed_background = lv_obj_create(row);
  if (pressed_background == nullptr) {
    lv_obj_delete(row);
    return nullptr;
  }
  lv_obj_remove_flag(pressed_background, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_remove_flag(pressed_background, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_flag(pressed_background, LV_OBJ_FLAG_HIDDEN);
  lv_obj_set_size(pressed_background, LV_PCT(100), row_height);
  lv_obj_align(pressed_background, LV_ALIGN_TOP_MID, 0, 0);
  lv_obj_set_style_bg_color(pressed_background,
      lv_color_hex(theme::ActiveThemeColors().state_layer), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(pressed_background, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_border_width(pressed_background, 0, LV_PART_MAIN);
  lv_obj_set_style_radius(pressed_background, kRowPressedRadius, LV_PART_MAIN);
  lv_obj_set_style_pad_all(pressed_background, 0, LV_PART_MAIN);

  const size_t row_index = state->row_count;
  const app::CitTestStatus status = GetRuntimeStatus(*state, row_index);
  lv_obj_t* icon_label = CreateLabel(
      row, GetStatusIcon(status), GetStatusColor(status), GetStatusIconFont());
  if (icon_label == nullptr) {
    lv_obj_delete(row);
    return nullptr;
  }

  lv_obj_t* name_label = CreateLabel(
      row, entry.name, GetStatusColor(status), CitRowFont(compact));
  if (name_label == nullptr) {
    lv_obj_delete(row);
    return nullptr;
  }
  const int name_label_width =
      state->width - 2 * kListHorizontalPadding - kRowIconWidth;
  if (name_label_width <= 0) {
    lv_obj_delete(row);
    return nullptr;
  }
  lv_obj_set_width(name_label, name_label_width);
  lv_label_set_long_mode(name_label, LV_LABEL_LONG_SCROLL_CIRCULAR);
  AlignStatusLabels(icon_label, name_label);

  state->rows[state->row_count] = {
      .entry = &entry,
      .state = state,
      .row_object = row,
      .icon_label = icon_label,
      .name_label = name_label,
      .pressed_background = pressed_background,
      .index = row_index,
  };
  if (!AddPressCancelOnLeave(row)) {
    lv_obj_delete(row);
    state->rows[state->row_count] = {};
    return nullptr;
  }
  lv_obj_add_event_cb(
      row, CitRowEventCallback, LV_EVENT_ALL, &state->rows[state->row_count]);
  ++state->row_count;
  return row;
}

/**
 * @brief 向 CIT 列表添加全部测试项行
 * @param parent 父对象
 * @param catalog 测试项目录
 * @param state CIT 页面状态
 * @return 成功返回 true，否则返回 false
 */
bool AddCitRows(
    lv_obj_t* parent, const app::CitTestCatalog& catalog, CitViewState* state) {
  if (state == nullptr || catalog.entries == nullptr ||
      catalog.entry_count > state->rows.size()) {
    return false;
  }

  bool keyboard_expansion_ready = false;
  bool keyboard_expansion_nfc_ready = false;
  if (state->keyboard_expansion != nullptr &&
      app::GetKeyboardExpansionPreferences().enabled) {
    hal::KeyboardExpansionStatus status;
    if (state->keyboard_expansion->ReadKeyboardExpansionStatus(&status)) {
      keyboard_expansion_ready =
          status.state == hal::KeyboardExpansionState::kReady;
      keyboard_expansion_nfc_ready =
          keyboard_expansion_ready &&
          status.st25r3916 == hal::KeyboardExpansionComponentState::kReady;
    }
  }
  const bool show_keyboard_expansion_test =
      keyboard_expansion_ready && !state->keyboard_test_hidden;
  const bool show_nfc_test =
      state->nfc != nullptr &&
      (state->keyboard_expansion == nullptr || keyboard_expansion_nfc_ready) &&
      !state->keyboard_expansion_nfc_test_hidden;
  for (size_t i = 0; i < catalog.entry_count; ++i) {
    const app::CitTestEntry& entry = catalog.entries[i];
    if (IsEntryId(entry, "gps") && state->gps == nullptr) {
      continue;
    }
    if (IsEntryId(entry, "keyboard") && !show_keyboard_expansion_test) {
      continue;
    }
    if (IsEntryId(entry, "nfc") && !show_nfc_test) {
      continue;
    }
    state->test_statuses[state->row_count] = app::CitTestStatus::kPending;
    if (CreateStatusRow(parent, entry, state) == nullptr) {
      return false;
    }
  }
  return true;
}

/**
 * @brief 重建 CIT 测试行并保留仍可见测试项的结果
 * @param state CIT 页面状态
 * @return 列表重建成功返回 true，否则返回 false
 */
bool RebuildCitRows(CitViewState* state) {
  if (state == nullptr || state->list_page == nullptr) {
    return false;
  }

  std::array<const char*, app::kMaxCitTestEntryCount> previous_ids = {};
  std::array<app::CitTestStatus, app::kMaxCitTestEntryCount> previous_statuses =
      {};
  const size_t previous_row_count = state->row_count;
  for (size_t i = 0; i < previous_row_count; ++i) {
    if (state->rows[i].entry != nullptr) {
      previous_ids[i] = state->rows[i].entry->id;
      previous_statuses[i] = state->test_statuses[i];
    }
  }

  lv_obj_clean(state->list_page);
  state->rows.fill(CitStatusRow());
  state->test_statuses.fill(app::CitTestStatus::kPending);
  state->row_count = 0;
  if (!AddCitRows(state->list_page, app::GetCitTestCatalog(), state)) {
    return false;
  }

  for (size_t i = 0; i < state->row_count; ++i) {
    const app::CitTestEntry* entry = state->rows[i].entry;
    if (entry == nullptr || entry->id == nullptr) {
      continue;
    }
    for (size_t j = 0; j < previous_row_count; ++j) {
      if (previous_ids[j] != nullptr &&
          std::strcmp(entry->id, previous_ids[j]) == 0) {
        state->test_statuses[i] = previous_statuses[j];
        break;
      }
    }
  }
  return true;
}

/**
 * @brief 根据键盘扩展开关和连接状态刷新 CIT 扩展测试入口
 * @param state CIT 页面状态
 */
void RefreshKeyboardExpansionTestAvailability(CitViewState* state) {
  if (state == nullptr || state->list_page == nullptr ||
      state->test_page != nullptr || state->test_page_closing) {
    return;
  }

  bool keyboard_test_row_exists = false;
  bool nfc_test_row_exists = false;
  for (size_t i = 0; i < state->row_count; ++i) {
    if (state->rows[i].entry != nullptr &&
        IsEntryId(*state->rows[i].entry, "keyboard")) {
      keyboard_test_row_exists = true;
    }
    if (state->rows[i].entry != nullptr &&
        IsEntryId(*state->rows[i].entry, "nfc")) {
      nfc_test_row_exists = true;
    }
  }

  bool ready = false;
  if (state->keyboard_expansion != nullptr &&
      app::GetKeyboardExpansionPreferences().enabled) {
    hal::KeyboardExpansionStatus status;
    ready = state->keyboard_expansion->ReadKeyboardExpansionStatus(&status) &&
            status.state == hal::KeyboardExpansionState::kReady;
  }
  const bool should_show_keyboard_test = ready;
  const bool should_show_nfc_test =
      state->nfc != nullptr && (state->keyboard_expansion == nullptr ||
                                   IsKeyboardExpansionNfcReady(state));
  if (keyboard_test_row_exists == should_show_keyboard_test &&
      nfc_test_row_exists == should_show_nfc_test) {
    return;
  }

  state->keyboard_test_hidden = !should_show_keyboard_test;
  state->keyboard_expansion_nfc_test_hidden = !should_show_nfc_test;
  if (!RebuildCitRows(state)) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Refresh CIT keyboard expansion test availability failed\n");
  }
}

}  // namespace

lv_obj_t* CreateCitView(lv_obj_t* parent, const app::AppEntry& app_entry,
    const AppViewConfig& config) {
  if (parent == nullptr || config.width <= 0 || config.height <= 0) {
    return nullptr;
  }

  lv_obj_t* container = lv_obj_create(parent);
  if (container == nullptr) {
    return nullptr;
  }

  auto* state = new (std::nothrow) CitViewState();
  if (state == nullptr) {
    lv_obj_delete(container);
    return nullptr;
  }
  state->lvgl_port = config.lvgl_port;
  state->diagnostics_provider = config.diagnostics;
  state->device_info_provider = config.device_info;
  state->gps = config.gps;
  state->audio = config.audio;
  state->haptic = config.haptic;
  state->keyboard_expansion = config.keyboard_expansion;
  state->battery_management = config.battery_management;
  state->rtc = config.rtc;
  state->imu = config.imu;
  state->ethernet = config.ethernet;
  state->wifi = config.wifi;
  state->nfc = config.nfc;
  state->infrared = config.infrared;
  state->cellular = config.cellular;
  state->system_status = config.system_status;
  state->set_status_bar_visible = config.set_status_bar_visible;
  state->root = container;
  state->width = config.width;
  state->height = config.height;
  state->compact = UseCompactAppLayout(config);
  state->test_statuses.fill(app::CitTestStatus::kPending);
  lv_obj_add_event_cb(container, CitViewDeleteCallback, LV_EVENT_DELETE, state);

  lv_obj_remove_flag(container, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_bg_color(
      container, lv_color_hex(kCitBackgroundColor), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(container, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_radius(container, 0, LV_PART_MAIN);
  lv_obj_set_style_border_width(container, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(container, 0, LV_PART_MAIN);
  lv_obj_set_size(container, config.width, config.height);
  lv_obj_align(container, LV_ALIGN_CENTER, 0, 0);

  const bool compact = state->compact;
  const int title_top = CitTitleTop(compact);
  const int title_height = compact ? 42 : 58;
  const int list_top = CitListTop(compact);
  lv_obj_t* title_weight = CreateLabel(container, app_entry.title,
      lv_color_hex(kCitTitleColor), CitTitleFont(compact));
  if (title_weight == nullptr) {
    lv_obj_delete(container);
    return nullptr;
  }
  lv_obj_set_size(title_weight, config.width - 2 * kTitleLeft, title_height);
  lv_obj_align(title_weight, LV_ALIGN_TOP_LEFT, kTitleLeft + 1, title_top);

  lv_obj_t* title = CreateLabel(container, app_entry.title,
      lv_color_hex(kCitTitleColor), CitTitleFont(compact));
  if (title == nullptr) {
    lv_obj_delete(container);
    return nullptr;
  }
  lv_obj_set_size(title, config.width - 2 * kTitleLeft, title_height);
  lv_obj_align(title, LV_ALIGN_TOP_LEFT, kTitleLeft, title_top);

  const app::CitTestCatalog& catalog = app::GetCitTestCatalog();
  lv_obj_t* list = lv_obj_create(container);
  if (list == nullptr) {
    lv_obj_delete(container);
    return nullptr;
  }
  state->list_page = list;
  lv_obj_set_size(list, config.width, config.height - list_top);
  lv_obj_align(list, LV_ALIGN_TOP_MID, 0, list_top);
  lv_obj_set_style_bg_color(list,
      lv_color_hex(theme::ActiveThemeColors().surface_container_low),
      LV_PART_MAIN);
  lv_obj_set_style_bg_opa(list, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_border_width(list, 0, LV_PART_MAIN);
  lv_obj_set_style_radius(list, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_left(list, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_right(list, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_top(list, CitListTopPadding(compact), LV_PART_MAIN);
  lv_obj_set_style_pad_bottom(list, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_row(list, 0, LV_PART_MAIN);
  lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_ACTIVE);

  if (!AddCitRows(list, catalog, state)) {
    lv_obj_delete(container);
    return nullptr;
  }

  state->refresh_timer =
      lv_timer_create(CitRefreshTimerCallback, kCitRefreshPeriodMs, state);
  if (state->refresh_timer == nullptr) {
    lv_obj_delete(container);
    return nullptr;
  }
  RefreshCitRows(state);

  return container;
}

}  // namespace lilygo_box::ui
