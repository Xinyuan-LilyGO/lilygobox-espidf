/*
 * @Description: T-Display-P4 WiFi 协处理器实现
 */
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>

#include "app/ble_provisioning.h"
#include "base/logger.h"
#include "base/task.h"
#include "base/memory.h"
#include "esp_err.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_hosted.h"
#include "esp_hosted_transport_config.h"
#include "esp_netif.h"
#include "esp_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "esp_wifi_remote.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "hal/device/common/device_utils.h"
#include "hal/device/common/wifi_utils.h"
#include "hal/device/t_display_p4/device.h"

namespace lilygo_box::hal {
namespace {

constexpr uint32_t kWifiInitTaskStackBytes = 6 * 1024;
constexpr UBaseType_t kWifiInitTaskPriority = 3;
constexpr uint32_t kWifiScanTaskStackBytes = 6 * 1024;
constexpr UBaseType_t kWifiScanTaskPriority = 3;
constexpr uint32_t kWifiConnectTaskStackBytes = 6 * 1024;
constexpr UBaseType_t kWifiConnectTaskPriority = 3;
#if defined(CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM)
constexpr auto kWifiStackRegion = tasks::StackRegion::kPsram;
#else
constexpr auto kWifiStackRegion = tasks::StackRegion::kInternal;
#endif
constexpr uint32_t kWifiHardwareReadyTimeoutMs = 8000;
constexpr uint32_t kWifiHardwareReadyPollMs = 50;
constexpr uint32_t kWifiCoprocessorBootDelayMs = 500;
constexpr uint32_t kWifiScanTimeoutMs = 8000;
constexpr uint32_t kWifiScanStateRetryIntervalMs = 500;
constexpr const char* kFactoryWifiSsid = "LilyGo-AABB";
constexpr const char* kFactoryWifiPassword = "xinyuandianzi";
constexpr const char* kWifiSntpServer = "pool.ntp.org";
constexpr int kWifiSntpMaxAttemptCount = 3;
constexpr uint32_t kWifiSntpAttemptIntervalMs =
    kWifiInternetCheckTimeoutMs / kWifiSntpMaxAttemptCount;
static_assert(kWifiSntpAttemptIntervalMs * kWifiSntpMaxAttemptCount ==
              kWifiInternetCheckTimeoutMs);
constexpr int kWifiMaxReconnectCount = 8;
constexpr uint32_t kRtcSyncTaskStackBytes = 4 * 1024;
constexpr UBaseType_t kRtcSyncTaskPriority = 3;

/**
 * @brief 根据 P4 硬件版本控制 WiFi 协处理器电源
 * @param driver 板级驱动
 * @param enabled 是否启用协处理器
 * @return 电源状态设置成功返回 true
 */
bool SetWifiCoprocessorPowerEnabled(
    lilygo_device_driver::TDisplayP4Driver& driver, bool enabled) {
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_DEVICE_VERSION_V2)
  return driver.SetEsp32c5ResetLevel(enabled);
#else
  return driver.SetEsp32c6ResetLevel(enabled);
#endif
}

/**
 * @brief 获取当前接收 SNTP 时间同步回调的设备实例
 * @return 保存回调目标设备的原子指针
 */
std::atomic<TDisplayP4Device*>& WifiTimeSyncOwner() {
  static std::atomic<TDisplayP4Device*> owner{nullptr};
  return owner;
}

/**
 * @brief 设置 WiFi 协处理器复位电源电平
 * @param user_data TDisplayP4Driver 实例指针
 * @param level 目标电平
 * @return ESP-IDF 操作结果
 */
esp_err_t SetWifiCoprocessorResetLevel(void* user_data, bool level) {
  auto* driver =
      static_cast<lilygo_device_driver::TDisplayP4Driver*>(user_data);
  if (driver == nullptr) {
    return ESP_ERR_INVALID_ARG;
  }
  return SetWifiCoprocessorPowerEnabled(*driver, level) ? ESP_OK : ESP_FAIL;
}

/**
 * @brief 记录 WiFi 失败阶段、错误码和内存状态
 * @param stage 失败阶段
 * @param error ESP-IDF 错误码
 */
void LogWifiOperationFailure(const char* stage, esp_err_t error) {
  LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
      "WiFi %s failed: %s (%#X), internal free/largest=%lu/%lu bytes, "
      "PSRAM free/largest=%lu/%lu bytes\n",
      stage, esp_err_to_name(error), static_cast<unsigned>(error),
      static_cast<unsigned long>(heap_caps_get_free_size(
          MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
      static_cast<unsigned long>(heap_caps_get_largest_free_block(
          MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
      static_cast<unsigned long>(heap_caps_get_free_size(
          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
      static_cast<unsigned long>(heap_caps_get_largest_free_block(
          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
}

/**
 * @brief 创建或唤醒重复使用的 WiFi 请求任务
 * @param handle 保存任务句柄；任务与设备实例同寿命，空闲时阻塞等待通知
 * @param mutex 保护任务首次创建，复用扫描缓存互斥锁
 * @param entry 任务入口
 * @param name 任务名称
 * @param stack_bytes 任务栈大小，单位为字节
 * @param priority 任务优先级
 * @param context 设备实例
 * @return 请求成功提交返回 pdPASS，否则返回 pdFAIL
 */
BaseType_t StartWifiRequestTask(TaskHandle_t& handle, SemaphoreHandle_t mutex,
    TaskFunction_t entry, const char* name, uint32_t stack_bytes,
    UBaseType_t priority, void* context) {
  if (mutex == nullptr || xSemaphoreTake(mutex, portMAX_DELAY) != pdTRUE) {
    LogWifiOperationFailure(name, ESP_ERR_INVALID_STATE);
    return pdFAIL;
  }
  BaseType_t result = pdPASS;
  if (handle == nullptr) {
    result = tasks::CreateManaged(entry, name, stack_bytes, context, priority,
        &handle, kWifiStackRegion);
  }
  if (result == pdPASS) {
    xTaskNotifyGive(handle);
  }
  xSemaphoreGive(mutex);
  // 创建失败的具体内存诊断已经由公共任务入口记录。
  return result;
}

}  // namespace

bool TDisplayP4Device::SetWifiEnabled(bool enabled) {
  if (!enabled) {
    app::StopBleProvisioningForWifiShutdown();
    wifi_time_test_.requested.store(false);
    wifi_.connect_cancel_requested.store(true);
    wifi_.stop_requested.store(true);
    if (wifi_time_test_.active.load()) {
      StopWifiTimeTest();
    } else {
      StopWifiInternetCheck();
    }

    if (!wifi_.driver_initialized.load()) {
      if (wifi_.init_task_running.load()) {
        return true;
      }
      esp_event_handler_unregister(
          WIFI_EVENT, ESP_EVENT_ANY_ID, WifiEventHandler);
      esp_event_handler_unregister(
          IP_EVENT, IP_EVENT_STA_GOT_IP, WifiGotIpEventHandler);
      esp_wifi_deinit();
      if (wifi_.netif != nullptr) {
        esp_netif_destroy_default_wifi(wifi_.netif);
        wifi_.netif = nullptr;
      }
      if (wifi_.hosted_bridge_initialized.exchange(false)) {
        esp_hosted_deinit();
      }
      wifi_.scan_running.store(false);
      wifi_.scan_task_running.store(false);
      wifi_.connect_task_running.store(false);
      wifi_.running.store(false);
      wifi_.connected.store(false);
      wifi_.got_ip.store(false);
      return SetWifiCoprocessorPowerEnabled(driver_, false);
    }

    if (wifi_.scan_running.load() || wifi_.scan_task_running.load()) {
      const esp_err_t scan_result = esp_wifi_scan_stop();
      if (scan_result != ESP_OK && scan_result != ESP_ERR_WIFI_NOT_STARTED &&
          scan_result != ESP_ERR_INVALID_STATE &&
          scan_result != ESP_ERR_WIFI_STATE) {
        SetWifiFailure(scan_result);
        SetWifiCoprocessorPowerEnabled(driver_, false);
        return false;
      }
    }
    esp_wifi_disconnect();
    wifi_config_t empty_config = {};
    esp_wifi_set_config(WIFI_IF_STA, &empty_config);
    esp_err_t result = esp_wifi_stop();
    if (result != ESP_OK && result != ESP_ERR_WIFI_NOT_STARTED) {
      SetWifiFailure(result);
      SetWifiCoprocessorPowerEnabled(driver_, false);
      return false;
    }

    result = esp_wifi_set_mode(WIFI_MODE_NULL);
    if (result != ESP_OK) {
      SetWifiFailure(result);
      SetWifiCoprocessorPowerEnabled(driver_, false);
      return false;
    }

    esp_event_handler_unregister(
        WIFI_EVENT, ESP_EVENT_ANY_ID, WifiEventHandler);
    esp_event_handler_unregister(
        IP_EVENT, IP_EVENT_STA_GOT_IP, WifiGotIpEventHandler);
    result = esp_wifi_deinit();
    if (result != ESP_OK && result != ESP_ERR_WIFI_NOT_INIT) {
      SetWifiFailure(result);
      SetWifiCoprocessorPowerEnabled(driver_, false);
      return false;
    }
    wifi_.driver_initialized.store(false);
    if (wifi_.netif != nullptr) {
      esp_netif_destroy_default_wifi(wifi_.netif);
      wifi_.netif = nullptr;
    }
    if (wifi_.hosted_bridge_initialized.exchange(false)) {
      result = static_cast<esp_err_t>(esp_hosted_deinit());
      if (result != ESP_OK) {
        SetWifiFailure(result);
        SetWifiCoprocessorPowerEnabled(driver_, false);
        return false;
      }
    }

    wifi_.running.store(false);
    wifi_.connect_task_running.store(false);
    wifi_.connected.store(false);
    wifi_.got_ip.store(false);
    wifi_.start_failed.store(false);
    wifi_.last_error.store(ESP_OK);
    wifi_.disconnect_reason.store(0);
    wifi_.retry_count.store(0);
    wifi_.scan_running.store(false);
    wifi_.scan_task_running.store(false);
    wifi_.scan_failed.store(false);
    wifi_.scan_network_count.store(0);
    wifi_.scan_generation.fetch_add(1);
    wifi_.ip_address.store(0);
    wifi_.netmask.store(0);
    wifi_.gateway.store(0);
    return SetWifiCoprocessorPowerEnabled(driver_, false);
  }

  wifi_.stop_requested.store(false);
  if (wifi_.driver_initialized.load() && wifi_.running.load()) {
    return true;
  }

  if (!SetWifiCoprocessorPowerEnabled(driver_, true)) {
    SetWifiFailure(ESP_FAIL);
    return false;
  }

  bool expected = false;
  if (!wifi_.init_task_running.compare_exchange_strong(expected, true)) {
    return true;
  }

  wifi_.start_failed.store(false);
  wifi_.last_error.store(ESP_OK);
  const BaseType_t result = StartWifiRequestTask(wifi_.init_task_handle,
      wifi_.scan_results_mutex, WifiInitTaskEntry, "wifi_init",
      kWifiInitTaskStackBytes, kWifiInitTaskPriority, this);
  if (result != pdPASS) {
    SetWifiFailure(ESP_ERR_NO_MEM);
    SetWifiCoprocessorPowerEnabled(driver_, false);
    return false;
  }
  return true;
}

bool TDisplayP4Device::StartWifiScan() {
  wifi_.stop_requested.store(false);
  if (!wifi_.driver_initialized.load()) {
    return SetWifiEnabled(true);
  }

  bool expected = false;
  if (!wifi_.scan_task_running.compare_exchange_strong(expected, true)) {
    return true;
  }

  wifi_.scan_failed.store(false);
  wifi_.last_error.store(ESP_OK);
  wifi_.scan_running.store(true);
  const BaseType_t result = StartWifiRequestTask(wifi_.scan_task_handle,
      wifi_.scan_results_mutex, WifiScanTaskEntry, "wifi_scan",
      kWifiScanTaskStackBytes, kWifiScanTaskPriority, this);
  if (result != pdPASS) {
    wifi_.scan_task_running.store(false);
    wifi_.scan_running.store(false);
    wifi_.scan_failed.store(true);
    wifi_.last_error.store(ESP_ERR_NO_MEM);
    wifi_.scan_generation.fetch_add(1);
    return false;
  }
  return true;
}

bool TDisplayP4Device::ReadWifiScanStatus(WifiScanStatus* status) {
  if (status == nullptr) {
    return false;
  }

  *status = WifiScanStatus();
  status->scan_running = wifi_.scan_running.load();
  if (wifi_.scan_results_mutex != nullptr) {
    xSemaphoreTake(wifi_.scan_results_mutex, portMAX_DELAY);
  }
  status->scan_failed = wifi_.scan_failed.load();
  status->last_error = wifi_.last_error.load();
  status->generation = wifi_.scan_generation.load();
  status->network_count =
      std::min(wifi_.scan_network_count.load(), kMaxWifiScanNetworkCount);
  for (size_t i = 0; i < status->network_count; ++i) {
    status->networks[i] = wifi_.scan_networks[i];
  }
  if (wifi_.scan_results_mutex != nullptr) {
    xSemaphoreGive(wifi_.scan_results_mutex);
  }
  return true;
}

bool TDisplayP4Device::ConnectWifi(const char* ssid, const char* password) {
  if (ssid == nullptr || ssid[0] == '\0' || wifi_.stop_requested.load()) {
    return false;
  }

  if (!wifi_.driver_initialized.load()) {
    if (!SetWifiEnabled(true)) {
      return false;
    }
    return false;
  }

  bool expected = false;
  if (!wifi_.connect_task_running.compare_exchange_strong(expected, true)) {
    return false;
  }

  std::snprintf(wifi_.connect_ssid, sizeof(wifi_.connect_ssid), "%s", ssid);
  std::snprintf(wifi_.connect_password, sizeof(wifi_.connect_password), "%s",
      password == nullptr ? "" : password);
  wifi_.connect_cancel_requested.store(false);
  const BaseType_t result = StartWifiRequestTask(wifi_.connect_task_handle,
      wifi_.scan_results_mutex, WifiConnectTaskEntry, "wifi_connect",
      kWifiConnectTaskStackBytes, kWifiConnectTaskPriority, this);
  if (result != pdPASS) {
    wifi_.connect_task_running.store(false);
    SetWifiFailure(ESP_ERR_NO_MEM);
    return false;
  }
  return true;
}

bool TDisplayP4Device::CancelWifiConnection() {
  wifi_.connect_cancel_requested.store(true);
  wifi_.connect_task_running.store(false);
  StopWifiInternetCheck();
  if (!wifi_.driver_initialized.load()) {
    wifi_.connected.store(false);
    wifi_.got_ip.store(false);
    wifi_.start_failed.store(false);
    wifi_.last_error.store(ESP_OK);
    return true;
  }

  esp_wifi_disconnect();
  wifi_config_t empty_config = {};
  esp_wifi_set_config(WIFI_IF_STA, &empty_config);

  wifi_.connected.store(false);
  wifi_.got_ip.store(false);
  wifi_.start_failed.store(false);
  wifi_.last_error.store(ESP_OK);
  wifi_.disconnect_reason.store(0);
  wifi_.retry_count.store(0);
  wifi_.ip_address.store(0);
  wifi_.netmask.store(0);
  wifi_.gateway.store(0);
  wifi_time_test_.synced.store(false);
  wifi_time_test_.sntp_unix_time.store(0);
  wifi_time_test_.sntp_sync_monotonic_ms.store(0);
  return true;
}

bool TDisplayP4Device::RequestWifiInternetCheck() {
  if (!wifi_.driver_initialized.load() || !wifi_.got_ip.load() ||
      wifi_time_test_.active.load()) {
    return false;
  }

  wifi_time_test_.synced.store(false);
  wifi_time_test_.sntp_unix_time.store(0);
  wifi_time_test_.sntp_sync_monotonic_ms.store(0);
  if (!wifi_time_test_.sync_started.load() || !esp_sntp_enabled()) {
    return StartWifiSntp() == ESP_OK;
  }
  if (StartWifiSntpAttemptTimer() != ESP_OK || !esp_sntp_restart()) {
    StopWifiInternetCheck();
    return false;
  }
  return true;
}

void TDisplayP4Device::StopWifiInternetCheck() {
  wifi_time_test_.sync_started.store(false);
  wifi_time_test_.sntp_attempt_count.store(0);
  if (wifi_time_test_.sntp_attempt_timer != nullptr &&
      esp_timer_is_active(wifi_time_test_.sntp_attempt_timer)) {
    esp_timer_stop(wifi_time_test_.sntp_attempt_timer);
  }
  esp_sntp_set_time_sync_notification_cb(nullptr);
  TDisplayP4Device* owner = this;
  WifiTimeSyncOwner().compare_exchange_strong(owner, nullptr);
  if (esp_sntp_enabled()) {
    esp_sntp_stop();
  }
}

bool TDisplayP4Device::StartWifiTimeTest() {
  wifi_.stop_requested.store(false);
  wifi_time_test_.requested.store(true);
  if (!wifi_.driver_initialized.load()) {
    return SetWifiEnabled(true);
  }

  const int result = StartWifiTimeTestInternal();
  if (result != ESP_OK) {
    SetWifiFailure(result);
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "WiFi time test start failed: %s (%#X)\n",
        esp_err_to_name(static_cast<esp_err_t>(result)),
        static_cast<unsigned>(result));
    return false;
  }
  return true;
}

bool TDisplayP4Device::StopWifiTimeTest() {
  wifi_time_test_.requested.store(false);
  const bool was_active = wifi_time_test_.active.exchange(false);
  if (!wifi_.driver_initialized.load()) {
    return true;
  }
  if (!was_active && !wifi_time_test_.sync_started.load()) {
    return true;
  }

  StopWifiInternetCheck();
  wifi_time_test_.synced.store(false);
  wifi_time_test_.sntp_unix_time.store(0);
  wifi_time_test_.sntp_sync_monotonic_ms.store(0);
  wifi_.start_failed.store(false);
  wifi_.last_error.store(ESP_OK);
  wifi_.disconnect_reason.store(0);
  wifi_.retry_count.store(0);

  esp_wifi_disconnect();
  wifi_.connected.store(false);
  wifi_.got_ip.store(false);
  wifi_.ip_address.store(0);
  wifi_.netmask.store(0);
  wifi_.gateway.store(0);

  wifi_config_t empty_config = {};
  esp_wifi_set_storage(WIFI_STORAGE_RAM);
  esp_wifi_set_config(WIFI_IF_STA, &empty_config);

  if (wifi_time_test_.previous_sta_config_valid) {
    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    esp_wifi_set_config(WIFI_IF_STA, &wifi_time_test_.previous_sta_config);
  }

  if (wifi_time_test_.previous_mode_valid) {
    esp_wifi_set_mode(wifi_time_test_.previous_mode);
  } else {
    esp_wifi_set_mode(WIFI_MODE_NULL);
  }

  if (wifi_time_test_.previous_running) {
    const esp_err_t start_result = esp_wifi_start();
    if (start_result != ESP_OK) {
      SetWifiFailure(start_result);
      return false;
    }
    wifi_.running.store(true);
    if (wifi_time_test_.previous_connected) {
      wifi_.connect_task_running.store(true);
      const esp_err_t connect_result = esp_wifi_connect();
      if (connect_result != ESP_OK) {
        wifi_.connect_task_running.store(false);
        SetWifiFailure(connect_result);
        return false;
      }
    }
  } else {
    const esp_err_t stop_result = esp_wifi_stop();
    if (stop_result != ESP_OK && stop_result != ESP_ERR_WIFI_NOT_STARTED) {
      SetWifiFailure(stop_result);
      return false;
    }
    wifi_.running.store(false);
    wifi_.connected.store(false);
    wifi_.got_ip.store(false);
    wifi_.ip_address.store(0);
    wifi_.netmask.store(0);
    wifi_.gateway.store(0);
  }

  wifi_time_test_.previous_running = false;
  wifi_time_test_.previous_connected = false;
  wifi_time_test_.previous_mode_valid = false;
  wifi_time_test_.previous_sta_config_valid = false;
  wifi_time_test_.previous_mode = WIFI_MODE_NULL;
  wifi_time_test_.previous_sta_config = {};
  return true;
}

bool TDisplayP4Device::ReadWifiStatus(WifiStatus* status) {
  if (status == nullptr) {
    return false;
  }

  *status = WifiStatus();
  status->init_task_running = wifi_.init_task_running.load();
  status->connect_task_running = wifi_.connect_task_running.load();
  status->driver_initialized = wifi_.driver_initialized.load();
  status->running = wifi_.running.load();
  status->connected = wifi_.connected.load();
  status->got_ip = wifi_.got_ip.load();
  status->start_failed = wifi_.start_failed.load();
  status->time_test_running = wifi_time_test_.active.load();
  status->time_sync_started = wifi_time_test_.sync_started.load();
  status->retry_count = wifi_.retry_count.load();
  status->last_error = wifi_.last_error.load();
  status->disconnect_reason = wifi_.disconnect_reason.load();
  status->rssi = wifi_.rssi.load();
  status->channel = wifi_.channel.load();
  status->mac_address = wifi_.mac_address.load();
  status->ip_address = wifi_.ip_address.load();
  status->netmask = wifi_.netmask.load();
  status->gateway = wifi_.gateway.load();
  status->connection_generation = wifi_.connection_generation.load();

  if (status->time_test_running) {
    std::strncpy(status->ssid, kFactoryWifiSsid, sizeof(status->ssid) - 1);
  }

  if (status->connected) {
    portENTER_CRITICAL(&wifi_.link_cache_lock);
    std::memcpy(status->ssid, wifi_.connected_ssid, sizeof(status->ssid));
    portEXIT_CRITICAL(&wifi_.link_cache_lock);
  }

  const int64_t synced_unix_time = wifi_time_test_.sntp_unix_time.load();
  status->time_synced =
      wifi_time_test_.synced.load() &&
      synced_unix_time > device_utils::kValidUnixTimeThreshold;
  status->unix_time = status->time_synced ? synced_unix_time : 0;
  const int64_t sync_monotonic_ms =
      wifi_time_test_.sntp_sync_monotonic_ms.load();
  if (status->time_synced && sync_monotonic_ms > 0) {
    const int64_t elapsed_ms = esp_timer_get_time() / 1000 - sync_monotonic_ms;
    if (elapsed_ms > 0) {
      status->time_sync_age_s = static_cast<uint32_t>(elapsed_ms / 1000);
    }
  }
  return true;
}

void TDisplayP4Device::RefreshWifiSignal() {
  if (!wifi_.connected.load() || wifi_.stop_requested.load() ||
      wifi_.scan_running.load() || wifi_.scan_task_running.load()) {
    return;
  }
  portENTER_CRITICAL(&wifi_.link_cache_lock);
  const uint32_t generation = wifi_.link_generation;
  portEXIT_CRITICAL(&wifi_.link_cache_lock);

  wifi_ap_record_t ap_info = {};
  if (esp_wifi_sta_get_ap_info(&ap_info) != ESP_OK) {
    return;
  }

  portENTER_CRITICAL(&wifi_.link_cache_lock);
  if (wifi_.connected.load() && !wifi_.stop_requested.load() &&
      generation == wifi_.link_generation) {
    wifi_.rssi.store(ap_info.rssi);
    wifi_.channel.store(ap_info.primary);
  }
  portEXIT_CRITICAL(&wifi_.link_cache_lock);
}

bool TDisplayP4Device::ReclaimIdleWifiTasks(void* context) {
  auto* self = static_cast<TDisplayP4Device*>(context);
  if (self == nullptr || self->wifi_.scan_results_mutex == nullptr ||
      xSemaphoreTake(self->wifi_.scan_results_mutex, 0) != pdTRUE) {
    return false;
  }
  size_t reclaimed = 0;
  const auto release = [&](TaskHandle_t& handle, std::atomic<bool>& idle) {
    // 与创建/唤醒使用同一互斥锁；只有确实阻塞在空闲等待中的任务才可删除。
    // 运行中的 RPC 也可能阻塞，因此不能只看 eBlocked 或业务完成标志。
    if (handle != nullptr && handle != xTaskGetCurrentTaskHandle() &&
        idle.load(std::memory_order_acquire) && eTaskGetState(handle) == eBlocked) {
      tasks::DeleteManaged(handle);
      handle = nullptr;
      idle.store(false, std::memory_order_release);
      ++reclaimed;
    }
  };
  release(self->wifi_.init_task_handle, self->wifi_.init_worker_idle);
  release(self->wifi_.scan_task_handle, self->wifi_.scan_worker_idle);
  release(self->wifi_.connect_task_handle, self->wifi_.connect_worker_idle);
  xSemaphoreGive(self->wifi_.scan_results_mutex);
  // 回收路径不格式化日志，避免日志缓冲又申请内存。
  return reclaimed != 0;
}

void TDisplayP4Device::WifiInitTaskEntry(void* context) {
  auto* self = static_cast<TDisplayP4Device*>(context);
  for (;;) {
    self->wifi_.init_worker_idle.store(true, std::memory_order_release);
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    self->wifi_.init_worker_idle.store(false, std::memory_order_release);
    if (self->wifi_.stop_requested.load()) {
      self->wifi_.init_task_running.store(false);
      continue;
    }
    self->RunWifiInitTask();
  }
}

void TDisplayP4Device::RunWifiInitTask() {
  if (!WaitForWifiHardwareReady()) {
    LogMessage(
        LogLevel::kWarning, __FILE__, __LINE__, "WiFi hardware is not ready\n");
    wifi_.init_task_running.store(false);
    SetWifiEnabled(false);
    SetWifiFailure(ESP_ERR_TIMEOUT);
    return;
  }

  const int result = InitializeWifiStack();
  if (result != ESP_OK) {
    LogWifiOperationFailure("initialize", static_cast<esp_err_t>(result));
    wifi_.init_task_running.store(false);
    SetWifiEnabled(false);
    SetWifiFailure(result);
    return;
  }

  wifi_.init_task_running.store(false);
  if (wifi_.stop_requested.load()) {
    SetWifiEnabled(false);
    return;
  }
  if (wifi_time_test_.requested.load()) {
    const int test_result = StartWifiTimeTestInternal();
    if (test_result != ESP_OK) {
      SetWifiFailure(test_result);
      LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
          "WiFi time test start failed: %s (%#X)\n",
          esp_err_to_name(static_cast<esp_err_t>(test_result)),
          static_cast<unsigned>(test_result));
    }
  }
}

void TDisplayP4Device::WifiScanTaskEntry(void* context) {
  auto* self = static_cast<TDisplayP4Device*>(context);
  for (;;) {
    self->wifi_.scan_worker_idle.store(true, std::memory_order_release);
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    self->wifi_.scan_worker_idle.store(false, std::memory_order_release);
    if (self->wifi_.stop_requested.load()) {
      self->wifi_.scan_running.store(false);
      self->wifi_.scan_task_running.store(false);
      continue;
    }
    self->RunWifiScanTask();
  }
}

void TDisplayP4Device::WifiConnectTaskEntry(void* context) {
  auto* self = static_cast<TDisplayP4Device*>(context);
  for (;;) {
    self->wifi_.connect_worker_idle.store(true, std::memory_order_release);
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    self->wifi_.connect_worker_idle.store(false, std::memory_order_release);
    if (self->wifi_.stop_requested.load() ||
        self->wifi_.connect_cancel_requested.load()) {
      self->wifi_.connect_task_running.store(false);
      continue;
    }
    self->RunWifiConnectTask();
  }
}

void TDisplayP4Device::RunWifiScanTask() {
  if (!wifi_.running.load()) {
    const int prepare_result = PrepareWifiStation();
    if (prepare_result != ESP_OK) {
      LogWifiOperationFailure("scan prepare",
          static_cast<esp_err_t>(prepare_result));
      wifi_.scan_failed.store(true);
      wifi_.last_error.store(prepare_result);
      wifi_.scan_network_count.store(0);
      wifi_.scan_generation.fetch_add(1);
      wifi_.scan_running.store(false);
      wifi_.scan_task_running.store(false);
      return;
    }
  }

  if (wifi_.stop_requested.load()) {
    wifi_.scan_running.store(false);
    wifi_.scan_task_running.store(false);
    wifi_.scan_network_count.store(0);
    wifi_.scan_generation.fetch_add(1);
    return;
  }

  // 关联热点或 RPC/内存短暂繁忙时延迟重试，使用实际耗时限制总等待。
  esp_err_t scan_result = ESP_ERR_WIFI_STATE;
  const TickType_t retry_start_tick = xTaskGetTickCount();
  uint32_t attempts = 0;
  while (!wifi_.stop_requested.load()) {
    if (attempts > 0 && static_cast<uint32_t>(
            (xTaskGetTickCount() - retry_start_tick) * portTICK_PERIOD_MS) >=
            kWifiScanTimeoutMs) {
      break;
    }
    ++attempts;
    scan_result = esp_wifi_scan_start(nullptr, false);
    if (scan_result == ESP_OK) {
      return;
    }
    const uint32_t elapsed_ms = static_cast<uint32_t>(
        (xTaskGetTickCount() - retry_start_tick) * portTICK_PERIOD_MS);
    const bool retryable = scan_result == ESP_ERR_WIFI_STATE ||
                           scan_result == ESP_ERR_NO_MEM ||
                           scan_result == ESP_ERR_TIMEOUT ||
                           scan_result == ESP_ERR_WIFI_TIMEOUT;
    if (!retryable || elapsed_ms >= kWifiScanTimeoutMs) {
      break;
    }
    if (attempts == 1) {
      LogWifiOperationFailure("scan start; retrying", scan_result);
    }
    vTaskDelay(pdMS_TO_TICKS(std::min(kWifiScanStateRetryIntervalMs,
        kWifiScanTimeoutMs - elapsed_ms)));
  }

  if (wifi_.stop_requested.load()) {
    wifi_.scan_running.store(false);
    wifi_.scan_task_running.store(false);
    wifi_.scan_network_count.store(0);
    wifi_.scan_generation.fetch_add(1);
    return;
  }

  LogWifiOperationFailure("scan start; retry budget exhausted or fatal error",
      scan_result);
  wifi_.scan_failed.store(true);
  wifi_.last_error.store(scan_result);
  wifi_.scan_network_count.store(0);
  wifi_.scan_generation.fetch_add(1);
  wifi_.scan_running.store(false);
  wifi_.scan_task_running.store(false);
}

void TDisplayP4Device::RunWifiConnectTask() {
  char ssid[kWifiSsidMaxLength + 1] = {};
  char password[kWifiPasswordMaxLength + 1] = {};
  std::snprintf(ssid, sizeof(ssid), "%s", wifi_.connect_ssid);
  std::snprintf(password, sizeof(password), "%s", wifi_.connect_password);

  // 统一记录连接错误并结束异步连接任务。
  const auto finish = [this](esp_err_t error) {
    if (error != ESP_OK) {
      SetWifiFailure(error);
    }
    wifi_.connect_task_running.store(false);
  };

  if (ssid[0] == '\0') {
    finish(ESP_ERR_INVALID_ARG);
    return;
  }

  uint32_t wait_scan_ms = 0;
  while (wifi_.scan_running.load() || wifi_.scan_task_running.load()) {
    if (wifi_.connect_cancel_requested.load()) {
      wifi_.connect_task_running.store(false);
      return;
    }
    if (wait_scan_ms >= kWifiScanTimeoutMs) {
      wifi_.scan_running.store(false);
      wifi_.scan_task_running.store(false);
      esp_wifi_scan_stop();
      wifi_.scan_failed.store(true);
      wifi_.last_error.store(ESP_ERR_TIMEOUT);
      wifi_.scan_generation.fetch_add(1);
      finish(ESP_ERR_TIMEOUT);
      return;
    }
    vTaskDelay(pdMS_TO_TICKS(kWifiHardwareReadyPollMs));
    wait_scan_ms += kWifiHardwareReadyPollMs;
  }

  const int prepare_result = PrepareWifiStation();
  if (prepare_result != ESP_OK) {
    finish(static_cast<esp_err_t>(prepare_result));
    return;
  }

  if (wifi_.connect_cancel_requested.load()) {
    wifi_.connect_task_running.store(false);
    return;
  }

  if (wifi_.connected.load() || wifi_.got_ip.load()) {
    // 切换热点前先断开当前连接。
    esp_wifi_disconnect();
  }

  if (wifi_.connect_cancel_requested.load()) {
    wifi_.connect_task_running.store(false);
    return;
  }

  wifi_config_t wifi_config = {};
  wifi_config.sta.scan_method = WIFI_FAST_SCAN;
  wifi_config.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
  const size_t ssid_length =
      std::min(std::strlen(ssid), sizeof(wifi_config.sta.ssid));
  std::memcpy(wifi_config.sta.ssid, ssid, ssid_length);
  if (password[0] != '\0') {
    const size_t password_length =
        std::min(std::strlen(password), sizeof(wifi_config.sta.password));
    std::memcpy(wifi_config.sta.password, password, password_length);
  }

  wifi_.start_failed.store(false);
  wifi_.last_error.store(ESP_OK);
  wifi_.disconnect_reason.store(0);
  wifi_.retry_count.store(0);
  wifi_.connected.store(false);
  wifi_.got_ip.store(false);
  wifi_.ip_address.store(0);
  wifi_.netmask.store(0);
  wifi_.gateway.store(0);

  const esp_err_t config_result =
      esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
  if (config_result != ESP_OK) {
    finish(config_result);
    return;
  }

  if (wifi_.connect_cancel_requested.load()) {
    wifi_.connect_task_running.store(false);
    return;
  }

  const esp_err_t connect_result = esp_wifi_connect();
  if (connect_result != ESP_OK) {
    finish(connect_result);
    return;
  }
  // 保持连接进行中状态，直到取得 DHCP 地址或收到断开事件。
}

bool TDisplayP4Device::WaitForWifiHardwareReady() {
  uint32_t elapsed_ms = 0;
  while (!driver_.IsXl9535Ready() && elapsed_ms < kWifiHardwareReadyTimeoutMs) {
    vTaskDelay(pdMS_TO_TICKS(kWifiHardwareReadyPollMs));
    elapsed_ms += kWifiHardwareReadyPollMs;
  }

  if (!driver_.IsXl9535Ready()) {
    return false;
  }

  vTaskDelay(pdMS_TO_TICKS(kWifiCoprocessorBootDelayMs));
  return true;
}

int TDisplayP4Device::InitializeWifiStack() {
  if (wifi_.driver_initialized.load()) {
    return PrepareWifiStation();
  }

  if (!wifi_.hosted_bridge_initialized.load()) {
    const esp_hosted_transport_err_t reset_callback_result =
        esp_hosted_sdio_set_reset_callback(
            SetWifiCoprocessorResetLevel, &driver_);
    if (reset_callback_result != ESP_TRANSPORT_OK) {
      return static_cast<int>(reset_callback_result);
    }
    const esp_err_t hosted_result = esp_hosted_init();
    if (hosted_result != ESP_OK && hosted_result != ESP_ERR_INVALID_STATE) {
      return hosted_result;
    }
    wifi_.hosted_bridge_initialized.store(true);
  }

  esp_err_t result = esp_netif_init();
  if (result != ESP_OK && result != ESP_ERR_INVALID_STATE) {
    return result;
  }

  result = esp_event_loop_create_default();
  if (result != ESP_OK && result != ESP_ERR_INVALID_STATE) {
    return result;
  }

  if (wifi_.netif == nullptr) {
    wifi_.netif = esp_netif_create_default_wifi_sta();
    if (wifi_.netif == nullptr) {
      return ESP_ERR_NO_MEM;
    }
  }

  wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
  // 账号密码由 ESP32-P4 侧管理，C6 只接收 RAM 中的临时 WiFi 配置。
  config.nvs_enable = false;
  result = esp_wifi_init(&config);
  if (result != ESP_OK && result != ESP_ERR_WIFI_INIT_STATE) {
    return result;
  }

  result = esp_wifi_set_storage(WIFI_STORAGE_RAM);
  if (result != ESP_OK) {
    return result;
  }

  result = esp_event_handler_register(
      WIFI_EVENT, ESP_EVENT_ANY_ID, WifiEventHandler, this);
  if (result != ESP_OK) {
    return result;
  }

  result = esp_event_handler_register(
      IP_EVENT, IP_EVENT_STA_GOT_IP, WifiGotIpEventHandler, this);
  if (result != ESP_OK) {
    return result;
  }

  result = esp_wifi_set_mode(WIFI_MODE_STA);
  if (result != ESP_OK) {
    return result;
  }

  wifi_config_t empty_config = {};
  result = esp_wifi_set_config(WIFI_IF_STA, &empty_config);
  if (result != ESP_OK) {
    return result;
  }

  result = esp_wifi_start();
  if (result != ESP_OK) {
    return result;
  }
  wifi_.driver_initialized.store(true);
  wifi_.running.store(true);
  wifi_.connected.store(false);
  wifi_.got_ip.store(false);
  wifi_.start_failed.store(false);
  wifi_.last_error.store(ESP_OK);
  return ESP_OK;
}

int TDisplayP4Device::PrepareWifiStation() {
  if (!wifi_.driver_initialized.load()) {
    return ESP_ERR_WIFI_NOT_INIT;
  }

  if (wifi_.running.load()) {
    wifi_.start_failed.store(false);
    wifi_.last_error.store(ESP_OK);
    return ESP_OK;
  }

  esp_err_t result = esp_wifi_set_storage(WIFI_STORAGE_RAM);
  if (result != ESP_OK) {
    return result;
  }

  result = esp_wifi_set_mode(WIFI_MODE_STA);
  if (result != ESP_OK) {
    return result;
  }

  result = esp_wifi_start();
  if (result != ESP_OK) {
    return result;
  }

  wifi_.running.store(true);
  wifi_.start_failed.store(false);
  wifi_.last_error.store(ESP_OK);
  return ESP_OK;
}

void TDisplayP4Device::CopyWifiScanResultsFromDriver() {
  uint16_t available_count = 0;
  esp_err_t result = esp_wifi_scan_get_ap_num(&available_count);
  if (result != ESP_OK) {
    LogWifiOperationFailure("scan result count", result);
    esp_wifi_clear_ap_list();
    wifi_.scan_failed.store(true);
    wifi_.last_error.store(result);
    wifi_.scan_network_count.store(0);
    wifi_.scan_generation.fetch_add(1);
    return;
  }

  uint16_t record_count = static_cast<uint16_t>(
      std::min<size_t>(available_count, kMaxWifiScanNetworkCount));
  // 扫描快照不要求内部 DMA，使用 PSRAM，避免与 TLS/SDIO 争用内部堆。
  auto release_buffer = [](auto* pointer) {
    // 所有返回路径均通过公共分配器释放，保持 radio 模块统计配对。
    memory::Free(pointer, memory::Module::kRadio);
  };
  std::unique_ptr<wifi_ap_record_t[], decltype(release_buffer)> records(
      static_cast<wifi_ap_record_t*>(memory::AllocateZeroed(
          kMaxWifiScanNetworkCount, sizeof(wifi_ap_record_t),
          memory::Policy::kPsram, memory::Module::kRadio)),
      release_buffer);
  std::unique_ptr<WifiNetworkInfo[], decltype(release_buffer)> networks(
      static_cast<WifiNetworkInfo*>(memory::AllocateZeroed(
          kMaxWifiScanNetworkCount, sizeof(WifiNetworkInfo),
          memory::Policy::kPsram, memory::Module::kRadio)),
      release_buffer);
  if (records == nullptr || networks == nullptr) {
    LogWifiOperationFailure("scan result allocation", ESP_ERR_NO_MEM);
    esp_wifi_clear_ap_list();
    wifi_.scan_failed.store(true);
    wifi_.last_error.store(ESP_ERR_NO_MEM);
    wifi_.scan_network_count.store(0);
    wifi_.scan_generation.fetch_add(1);
    return;
  }

  if (record_count > 0) {
    result = esp_wifi_scan_get_ap_records(&record_count, records.get());
    if (result != ESP_OK) {
      LogWifiOperationFailure("scan result records", result);
      esp_wifi_clear_ap_list();
      wifi_.scan_failed.store(true);
      wifi_.last_error.store(result);
      wifi_.scan_network_count.store(0);
      wifi_.scan_generation.fetch_add(1);
      return;
    }
  } else {
    esp_wifi_clear_ap_list();
    wifi_.scan_network_count.store(0);
    wifi_.scan_generation.fetch_add(1);
    return;
  }

  size_t network_count = 0;
  for (uint16_t i = 0;
      i < record_count && network_count < kMaxWifiScanNetworkCount; ++i) {
    const auto* ssid = reinterpret_cast<const char*>(records[i].ssid);
    if (ssid == nullptr || ssid[0] == '\0') {
      continue;
    }

    bool duplicate = false;
    for (size_t existing = 0; existing < network_count; ++existing) {
      if (std::strncmp(networks[existing].ssid, ssid,
              sizeof(networks[existing].ssid)) == 0) {
        duplicate = true;
        break;
      }
    }
    if (duplicate) {
      continue;
    }

    WifiNetworkInfo info;
    std::snprintf(info.ssid, sizeof(info.ssid), "%s", ssid);
    info.rssi = records[i].rssi;
    info.channel = records[i].primary;
    info.secure = wifi_utils::IsSecureAuthMode(records[i].authmode);
    info.is_5g = wifi_utils::IsFiveGChannel(records[i].primary);
    networks[network_count++] = info;
  }

  if (wifi_.scan_results_mutex != nullptr) {
    xSemaphoreTake(wifi_.scan_results_mutex, portMAX_DELAY);
  }
  for (size_t i = 0; i < kMaxWifiScanNetworkCount; ++i) {
    wifi_.scan_networks[i] = networks[i];
  }
  wifi_.scan_network_count.store(network_count);
  wifi_.scan_failed.store(false);
  wifi_.last_error.store(ESP_OK);
  wifi_.scan_generation.fetch_add(1);
  if (wifi_.scan_results_mutex != nullptr) {
    xSemaphoreGive(wifi_.scan_results_mutex);
  }
}

int TDisplayP4Device::StartWifiTimeTestInternal() {
  if (!wifi_.driver_initialized.load()) {
    return ESP_ERR_WIFI_NOT_INIT;
  }

  if (wifi_time_test_.active.load()) {
    return ESP_OK;
  }

  wifi_.connect_cancel_requested.store(true);
  wifi_.connect_task_running.store(false);

  wifi_time_test_.previous_running = wifi_.running.load();
  wifi_time_test_.previous_connected = wifi_.connected.load();
  wifi_time_test_.previous_mode_valid =
      esp_wifi_get_mode(&wifi_time_test_.previous_mode) == ESP_OK;
  wifi_time_test_.previous_sta_config_valid =
      esp_wifi_get_config(WIFI_IF_STA, &wifi_time_test_.previous_sta_config) ==
      ESP_OK;

  // 进入 CIT WiFi 时间测试前先停止设置页当前 WiFi，避免沿用旧热点。
  if (wifi_time_test_.previous_running) {
    esp_wifi_disconnect();
    const esp_err_t stop_result = esp_wifi_stop();
    if (stop_result != ESP_OK && stop_result != ESP_ERR_WIFI_NOT_STARTED) {
      return stop_result;
    }
  }
  StopWifiInternetCheck();

  wifi_.start_failed.store(false);
  wifi_.last_error.store(ESP_OK);
  wifi_.disconnect_reason.store(0);
  wifi_.retry_count.store(0);
  wifi_.running.store(false);
  wifi_time_test_.synced.store(false);
  wifi_time_test_.sync_started.store(false);
  wifi_time_test_.sntp_unix_time.store(0);
  wifi_time_test_.sntp_sync_monotonic_ms.store(0);
  wifi_.connected.store(false);
  wifi_.got_ip.store(false);
  wifi_.ip_address.store(0);
  wifi_.netmask.store(0);
  wifi_.gateway.store(0);
  // 后续任何失败都走 StopWifiTimeTest，确保原 WiFi 配置能恢复。
  wifi_time_test_.active.store(true);

  esp_err_t result = esp_wifi_set_storage(WIFI_STORAGE_RAM);
  if (result != ESP_OK) {
    StopWifiTimeTest();
    return result;
  }

  result = esp_wifi_set_mode(WIFI_MODE_STA);
  if (result != ESP_OK) {
    StopWifiTimeTest();
    return result;
  }

  wifi_config_t wifi_config = {};
  std::strncpy(reinterpret_cast<char*>(wifi_config.sta.ssid), kFactoryWifiSsid,
      sizeof(wifi_config.sta.ssid));
  std::strncpy(reinterpret_cast<char*>(wifi_config.sta.password),
      kFactoryWifiPassword, sizeof(wifi_config.sta.password));
  result = esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
  if (result != ESP_OK) {
    StopWifiTimeTest();
    return result;
  }

  result = esp_wifi_start();
  if (result != ESP_OK) {
    StopWifiTimeTest();
    return result;
  }
  wifi_.running.store(true);

  wifi_.connect_task_running.store(true);
  result = esp_wifi_connect();
  if (result != ESP_OK) {
    wifi_.connect_task_running.store(false);
    StopWifiTimeTest();
    return result;
  }
  return ESP_OK;
}

int TDisplayP4Device::StartWifiSntp() {
  if (wifi_time_test_.sync_started.load()) {
    return ESP_OK;
  }

  StopWifiInternetCheck();
  wifi_time_test_.sntp_unix_time.store(0);
  wifi_time_test_.sntp_sync_monotonic_ms.store(0);
  wifi_time_test_.synced.store(false);
  WifiTimeSyncOwner().store(this);
  // 将 SNTP 回调结果提交给当前测试实例并安排 RTC 同步。
  esp_sntp_set_time_sync_notification_cb([](struct timeval* time_value) {
    auto* owner = WifiTimeSyncOwner().load();
    if (owner == nullptr || time_value == nullptr) {
      return;
    }

    const int64_t unix_time = static_cast<int64_t>(time_value->tv_sec);
    if (unix_time <= device_utils::kValidUnixTimeThreshold) {
      return;
    }

    owner->wifi_time_test_.sntp_unix_time.store(unix_time);
    owner->wifi_time_test_.sntp_sync_monotonic_ms.store(
        esp_timer_get_time() / 1000);
    owner->wifi_time_test_.synced.store(true);
    owner->StopWifiInternetCheck();
    owner->ScheduleRtcSync(unix_time);
  });
  // 客户端取时使用轮询模式；成功回调或第三次检测结束后停止客户端。
  esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
  esp_sntp_set_sync_mode(SNTP_SYNC_MODE_IMMED);
  esp_sntp_setservername(0, kWifiSntpServer);
  const int timer_result = StartWifiSntpAttemptTimer();
  if (timer_result != ESP_OK) {
    StopWifiInternetCheck();
    return timer_result;
  }
  wifi_time_test_.sync_started.store(true);
  esp_sntp_init();
  return ESP_OK;
}

int TDisplayP4Device::StartWifiSntpAttemptTimer() {
  if (wifi_time_test_.sntp_attempt_timer == nullptr) {
    esp_timer_create_args_t timer_config = {};
    timer_config.callback = WifiSntpAttemptTimerCallback;
    timer_config.arg = this;
    timer_config.dispatch_method = ESP_TIMER_TASK;
    timer_config.name = "sntp_attempt";
    const esp_err_t create_result =
        esp_timer_create(&timer_config, &wifi_time_test_.sntp_attempt_timer);
    if (create_result != ESP_OK) {
      return create_result;
    }
  }

  constexpr uint64_t kMicrosecondsPerMillisecond = 1000;
  const uint64_t interval_us =
      static_cast<uint64_t>(kWifiSntpAttemptIntervalMs) *
      kMicrosecondsPerMillisecond;
  wifi_time_test_.sntp_attempt_count.store(1);
  return esp_timer_is_active(wifi_time_test_.sntp_attempt_timer)
             ? esp_timer_restart(
                   wifi_time_test_.sntp_attempt_timer, interval_us)
             : esp_timer_start_periodic(
                   wifi_time_test_.sntp_attempt_timer, interval_us);
}

void TDisplayP4Device::WifiSntpAttemptTimerCallback(void* argument) {
  auto* self = static_cast<TDisplayP4Device*>(argument);
  if (self == nullptr) {
    return;
  }

  const int attempt_count = self->wifi_time_test_.sntp_attempt_count.load();
  if (self->wifi_time_test_.synced.load() || !self->wifi_.got_ip.load() ||
      attempt_count >= kWifiSntpMaxAttemptCount) {
    self->StopWifiInternetCheck();
    return;
  }

  self->wifi_time_test_.sntp_attempt_count.store(attempt_count + 1);
  if (!esp_sntp_enabled() || !esp_sntp_restart()) {
    self->StopWifiInternetCheck();
  }
}

void TDisplayP4Device::ScheduleRtcSync(int64_t unix_time) {
  const int64_t previous_sync = wifi_time_test_.rtc_sync_unix_time.load();
  bool expected = false;
  if (!wifi_time_test_.rtc_sync_task_running.compare_exchange_strong(
          expected, true)) {
    return;
  }
  wifi_time_test_.rtc_sync_unix_time.store(unix_time);
  const BaseType_t result = tasks::CreateInternal(RtcSyncTaskEntry, "rtc_sync",
      kRtcSyncTaskStackBytes, this, kRtcSyncTaskPriority, nullptr);
  if (result != pdPASS) {
    wifi_time_test_.rtc_sync_task_running.store(false);
    wifi_time_test_.rtc_sync_unix_time.store(previous_sync);
  }
}

void TDisplayP4Device::RtcSyncTaskEntry(void* argument) {
  auto* self = static_cast<TDisplayP4Device*>(argument);
  if (self == nullptr) {
    vTaskDelete(nullptr);
    return;
  }

  const int64_t unix_time = self->wifi_time_test_.rtc_sync_unix_time.load();
  if (!self->WriteRtcUnixTime(unix_time)) {
    self->wifi_time_test_.rtc_sync_unix_time.store(0);
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Write network time to RTC failed\n");
  }
  self->wifi_time_test_.rtc_sync_task_running.store(false);
  vTaskDelete(nullptr);
}

void TDisplayP4Device::SetWifiFailure(int error) {
  StopWifiInternetCheck();
  wifi_.init_task_running.store(false);
  wifi_.connect_task_running.store(false);
  wifi_.start_failed.store(true);
  wifi_.last_error.store(error);
  wifi_.connected.store(false);
  wifi_.got_ip.store(false);
  wifi_time_test_.synced.store(false);
  wifi_time_test_.sntp_unix_time.store(0);
  wifi_time_test_.sntp_sync_monotonic_ms.store(0);
  wifi_.ip_address.store(0);
  wifi_.netmask.store(0);
  wifi_.gateway.store(0);
}

void TDisplayP4Device::WifiEventHandler(
    void* arg, const char* event_base, int32_t event_id, void* event_data) {
  (void)event_base;
  auto* self = static_cast<TDisplayP4Device*>(arg);
  if (self == nullptr) {
    return;
  }

  switch (event_id) {
    case WIFI_EVENT_SCAN_DONE:
      if (self->wifi_.scan_running.load() ||
          self->wifi_.scan_task_running.load()) {
        if (self->wifi_.running.load()) {
          self->CopyWifiScanResultsFromDriver();
        } else {
          self->wifi_.scan_network_count.store(0);
          self->wifi_.scan_failed.store(false);
          self->wifi_.last_error.store(ESP_OK);
          self->wifi_.scan_generation.fetch_add(1);
        }
      }
      self->wifi_.scan_running.store(false);
      self->wifi_.scan_task_running.store(false);
      break;
    case WIFI_EVENT_STA_START:
      self->wifi_.running.store(true);
      self->wifi_.start_failed.store(false);
      self->wifi_.last_error.store(ESP_OK);
      break;
    case WIFI_EVENT_STA_CONNECTED: {
      // SSID 和信道直接来自关联事件，无需在 UI 读取时再次查询驱动。
      portENTER_CRITICAL(&self->wifi_.link_cache_lock);
      ++self->wifi_.link_generation;
      std::memset(
          self->wifi_.connected_ssid, 0, sizeof(self->wifi_.connected_ssid));
      self->wifi_.rssi.store(-127);
      self->wifi_.channel.store(0);
      if (event_data != nullptr) {
        const auto* connected =
            static_cast<wifi_event_sta_connected_t*>(event_data);
        std::memcpy(self->wifi_.connected_ssid, connected->ssid,
            std::min(
                static_cast<size_t>(connected->ssid_len), kWifiSsidMaxLength));
        self->wifi_.channel.store(connected->channel);
      }
      self->wifi_.connected.store(true);
      portEXIT_CRITICAL(&self->wifi_.link_cache_lock);
      self->wifi_.got_ip.store(false);
      self->wifi_.retry_count.store(0);
      uint8_t mac_address[6] = {};
      if (esp_wifi_get_mac(WIFI_IF_STA, mac_address) == ESP_OK) {
        self->wifi_.mac_address.store(wifi_utils::PackMacAddress(mac_address));
      }
      break;
    }
    case WIFI_EVENT_STA_DISCONNECTED: {
      self->wifi_.connect_task_running.store(false);
      self->wifi_.connected.store(false);
      self->wifi_.got_ip.store(false);
      self->wifi_time_test_.synced.store(false);
      self->wifi_time_test_.sntp_unix_time.store(0);
      self->wifi_time_test_.sntp_sync_monotonic_ms.store(0);
      self->wifi_.ip_address.store(0);
      self->wifi_.netmask.store(0);
      self->wifi_.gateway.store(0);
      self->StopWifiInternetCheck();
      if (event_data != nullptr) {
        const auto* disconnected =
            static_cast<wifi_event_sta_disconnected_t*>(event_data);
        self->wifi_.disconnect_reason.store(disconnected->reason);
      }

      if (self->wifi_time_test_.active.load()) {
        const int retry_count = self->wifi_.retry_count.fetch_add(1) + 1;
        if (retry_count <= kWifiMaxReconnectCount) {
          self->wifi_.connect_task_running.store(true);
          const esp_err_t connect_result = esp_wifi_connect();
          if (connect_result != ESP_OK) {
            self->SetWifiFailure(connect_result);
          }
        } else {
          self->wifi_.start_failed.store(true);
          self->wifi_.last_error.store(ESP_ERR_WIFI_CONN);
        }
      }
      break;
    }
    case WIFI_EVENT_STA_STOP:
      self->wifi_.connect_task_running.store(false);
      self->wifi_.running.store(false);
      self->wifi_.connected.store(false);
      self->wifi_.got_ip.store(false);
      self->wifi_.scan_running.store(false);
      self->wifi_time_test_.synced.store(false);
      self->wifi_time_test_.sntp_unix_time.store(0);
      self->wifi_time_test_.sntp_sync_monotonic_ms.store(0);
      self->wifi_.ip_address.store(0);
      self->wifi_.netmask.store(0);
      self->wifi_.gateway.store(0);
      self->StopWifiInternetCheck();
      break;
    default:
      break;
  }
}

void TDisplayP4Device::WifiGotIpEventHandler(
    void* arg, const char* event_base, int32_t event_id, void* event_data) {
  (void)event_base;
  (void)event_id;
  auto* self = static_cast<TDisplayP4Device*>(arg);
  auto* event = static_cast<ip_event_got_ip_t*>(event_data);
  if (self == nullptr || event == nullptr) {
    return;
  }

  self->wifi_.connected.store(true);
  self->wifi_.connect_task_running.store(false);
  self->wifi_.ip_address.store(event->ip_info.ip.addr);
  self->wifi_.netmask.store(event->ip_info.netmask.addr);
  self->wifi_.gateway.store(event->ip_info.gw.addr);
  self->wifi_.connection_generation.fetch_add(1);
  self->wifi_.got_ip.store(true);
  const int result = self->StartWifiSntp();
  if (result != ESP_OK) {
    self->SetWifiFailure(result);
  }
}

}  // namespace lilygo_box::hal
