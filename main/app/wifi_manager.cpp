/*
 * @Description: App-level WiFi control helpers
 */
#include "app/wifi_manager.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstring>

#include "app/ble_provisioning.h"
#include "app/storage/wifi_storage.h"
#include "base/logger.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace lilygo_box::app {
namespace {

std::atomic<bool> g_wifi_auto_connect_paused{false};

enum class WifiConnectionWaitResult {
  kConnected,
  kPaused,
  kAuthenticationFailure,
  kTransientFailure,
  kTimeout,
};

enum class WifiScanFilterResult {
  kCompleted,
  kUnavailable,
  kPaused,
};

struct WifiAutoConnectCandidate {
  WifiSavedNetwork network;
  int rssi = kWifiUnknownRssi;
};

/**
 * @brief 判断断开原因是否表示密码或认证失败
 * @param reason ESP WiFi 断开原因
 * @return 密码或认证失败返回 true
 */
bool IsWifiAuthenticationFailure(int reason) {
  return reason == WIFI_REASON_AUTH_FAIL ||
         reason == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT ||
         reason == WIFI_REASON_HANDSHAKE_TIMEOUT;
}

bool IsWifiNoApFound(int reason) {
  return reason == WIFI_REASON_NO_AP_FOUND;
}

/**
 * @brief 获取自动连接结果的日志名称
 * @param result 自动连接等待结果
 * @return 静态日志名称
 */
const char* WifiConnectionWaitResultName(WifiConnectionWaitResult result) {
  switch (result) {
    case WifiConnectionWaitResult::kConnected:
      return "connected";
    case WifiConnectionWaitResult::kPaused:
      return "paused";
    case WifiConnectionWaitResult::kAuthenticationFailure:
      return "authentication_failure";
    case WifiConnectionWaitResult::kTransientFailure:
      return "transient_failure";
    case WifiConnectionWaitResult::kTimeout:
      return "timeout";
  }
  return "unknown";
}

/**
 * @brief 读取 WiFi 状态，失败时返回默认未连接状态
 * @param wifi WiFi 状态提供者
 * @return 当前 WiFi 状态
 */
hal::WifiStatus ReadWifiStatusOrDefault(hal::WifiProvider* wifi) {
  hal::WifiStatus status;
  if (wifi != nullptr) {
    wifi->ReadWifiStatus(&status);
  }
  return status;
}

/**
 * @brief 根据选项等待 WiFi 驱动初始化完成
 * @param wifi WiFi 状态和控制提供者
 * @param options 自动连接控制选项
 * @return 驱动已就绪返回 true
 */
bool WaitForWifiDriverReady(
    hal::WifiProvider* wifi, const WifiAutoConnectOptions& options) {
  if (!options.wait_for_driver) {
    return false;
  }

  const TickType_t deadline =
      xTaskGetTickCount() + pdMS_TO_TICKS(options.wait_timeout_ms);
  while (static_cast<int32_t>(xTaskGetTickCount() - deadline) < 0) {
    if (IsWifiAutoConnectPaused()) {
      return false;
    }
    const hal::WifiStatus status = ReadWifiStatusOrDefault(wifi);
    if (status.got_ip ||
        (status.driver_initialized && !status.init_task_running)) {
      return true;
    }
    vTaskDelay(pdMS_TO_TICKS(options.poll_interval_ms));
  }
  return false;
}

/**
 * @brief 启动一次 WiFi 扫描并等待新的扫描结果
 * @param wifi WiFi 状态提供者
 * @param options 自动连接控制选项
 * @param scan_status 完成后的扫描结果
 * @return 扫描完成、不可用或被暂停
 */
WifiScanFilterResult WaitForWifiScan(hal::WifiProvider* wifi,
    const WifiAutoConnectOptions& options, hal::WifiScanStatus* scan_status) {
  uint32_t initial_generation = 0;
  if (scan_status == nullptr || !BeginWifiScan(wifi, &initial_generation)) {
    return WifiScanFilterResult::kUnavailable;
  }

  const TickType_t deadline =
      xTaskGetTickCount() + pdMS_TO_TICKS(options.scan_timeout_ms);
  while (static_cast<int32_t>(xTaskGetTickCount() - deadline) < 0) {
    if (IsWifiAutoConnectPaused() ||
        ReadWifiStatusOrDefault(wifi).time_test_running) {
      return WifiScanFilterResult::kPaused;
    }
    if (!wifi->ReadWifiScanStatus(scan_status)) {
      return WifiScanFilterResult::kUnavailable;
    }
    if (scan_status->generation != initial_generation &&
        !scan_status->scan_running) {
      return scan_status->scan_failed ? WifiScanFilterResult::kUnavailable
                                      : WifiScanFilterResult::kCompleted;
    }
    vTaskDelay(pdMS_TO_TICKS(options.poll_interval_ms));
  }
  return WifiScanFilterResult::kUnavailable;
}

/**
 * @brief 筛选可见网络并保留已保存列表的自动连接优先顺序
 * @param scan_status 最新扫描结果
 * @param candidates 自动连接候选数组
 * @param candidate_count 输入候选数量
 * @return 当前扫描结果中可见的候选数量
 */
size_t FilterVisibleWifiCandidates(const hal::WifiScanStatus& scan_status,
    WifiAutoConnectCandidate* candidates, size_t candidate_count) {
  if (candidates == nullptr) {
    return 0;
  }
  size_t visible_count = 0;
  for (size_t candidate_index = 0; candidate_index < candidate_count;
      ++candidate_index) {
    int strongest_rssi = kWifiUnknownRssi;
    bool visible = false;
    for (size_t scan_index = 0; scan_index < scan_status.network_count;
        ++scan_index) {
      const hal::WifiNetworkInfo& scanned = scan_status.networks[scan_index];
      if (std::strcmp(candidates[candidate_index].network.ssid, scanned.ssid) !=
          0) {
        continue;
      }
      strongest_rssi =
          visible ? std::max(strongest_rssi, scanned.rssi) : scanned.rssi;
      visible = true;
    }
    if (!visible) {
      continue;
    }
    candidates[candidate_index].rssi = strongest_rssi;
    if (visible_count != candidate_index) {
      candidates[visible_count] = candidates[candidate_index];
    }
    ++visible_count;
  }
  // 手动选择会移到保存列表首位；扫描只过滤不可见网络，不按 RSSI 覆盖用户顺序。
  return visible_count;
}

/**
 * @brief 等待当前自动连接尝试结束
 * @param wifi WiFi 状态提供者
 * @param options 自动连接控制选项
 * @param final_status 最后一次读取到的 WiFi 状态
 * @return 当前连接尝试的结束原因
 */
WifiConnectionWaitResult WaitForWifiConnection(hal::WifiProvider* wifi,
    const WifiAutoConnectOptions& options, hal::WifiStatus* final_status) {
  const TickType_t deadline =
      xTaskGetTickCount() + pdMS_TO_TICKS(options.connection_timeout_ms);
  while (static_cast<int32_t>(xTaskGetTickCount() - deadline) < 0) {
    if (IsWifiAutoConnectPaused()) {
      return WifiConnectionWaitResult::kPaused;
    }
    const hal::WifiStatus status = ReadWifiStatusOrDefault(wifi);
    if (final_status != nullptr) {
      *final_status = status;
    }
    if (status.time_test_running) {
      return WifiConnectionWaitResult::kPaused;
    }
    if (status.got_ip) {
      return WifiConnectionWaitResult::kConnected;
    }
    if (!status.connect_task_running &&
        (status.start_failed || status.disconnect_reason != 0)) {
      return IsWifiAuthenticationFailure(status.disconnect_reason)
                 ? WifiConnectionWaitResult::kAuthenticationFailure
                 : WifiConnectionWaitResult::kTransientFailure;
    }
    vTaskDelay(pdMS_TO_TICKS(options.poll_interval_ms));
  }
  wifi->CancelWifiConnection();
  return WifiConnectionWaitResult::kTimeout;
}

/**
 * @brief 等待下一次自动连接重试并响应用户暂停请求
 * @param options 自动连接控制选项
 * @return 等待完成返回 true，期间被暂停返回 false
 */
bool WaitForWifiRetryDelay(
    hal::WifiProvider* wifi, uint32_t delay_total_ms, uint32_t poll_ms) {
  uint32_t elapsed_ms = 0;
  const uint32_t poll_interval_ms = std::max<uint32_t>(1, poll_ms);
  while (elapsed_ms < delay_total_ms) {
    if (IsWifiAutoConnectPaused() ||
        ReadWifiStatusOrDefault(wifi).time_test_running) {
      return false;
    }
    const uint32_t delay_ms =
        std::min(poll_interval_ms, delay_total_ms - elapsed_ms);
    vTaskDelay(pdMS_TO_TICKS(delay_ms));
    elapsed_ms += delay_ms;
  }
  return true;
}

/**
 * @brief 记录保存网络的自动连接失败信息
 * @param network 保存网络
 * @param attempt 当前尝试次数
 * @param attempt_limit 最大尝试次数
 * @param result 连接等待结果
 * @param status 最后一次 WiFi 状态
 */
void LogWifiAutoConnectFailure(const WifiSavedNetwork& network,
    uint32_t attempt, uint32_t attempt_limit, WifiConnectionWaitResult result,
    const hal::WifiStatus& status) {
  LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
      "WiFi auto-connect failed: ssid=%s, attempt=%lu/%lu, "
      "result=%s, reason=%d, error=%d\n",
      network.ssid, static_cast<unsigned long>(attempt),
      static_cast<unsigned long>(attempt_limit),
      WifiConnectionWaitResultName(result), status.disconnect_reason,
      status.last_error);
}

WifiConnectionWaitResult TryConnectWifiCandidate(hal::WifiProvider* wifi,
    const WifiSavedNetwork& network, const WifiAutoConnectOptions& options,
    uint32_t attempt_limit, uint32_t retry_interval_ms,
    int* last_disconnect_reason) {
  if (last_disconnect_reason != nullptr) {
    *last_disconnect_reason = 0;
  }
  const uint32_t max_attempts = std::max<uint32_t>(1, attempt_limit);
  WifiConnectionWaitResult last_result =
      WifiConnectionWaitResult::kTransientFailure;
  for (uint32_t attempt = 1; attempt <= max_attempts; ++attempt) {
    if (IsWifiAutoConnectPaused()) {
      return WifiConnectionWaitResult::kPaused;
    }
    hal::WifiStatus final_status;
    WifiConnectionWaitResult wait_result =
        WifiConnectionWaitResult::kTransientFailure;
    if (wifi->ConnectWifi(network.ssid, network.password)) {
      wait_result = WaitForWifiConnection(wifi, options, &final_status);
    } else {
      final_status = ReadWifiStatusOrDefault(wifi);
      if (final_status.got_ip) {
        return WifiConnectionWaitResult::kConnected;
      }
      if (final_status.connect_task_running) {
        wait_result = WaitForWifiConnection(wifi, options, &final_status);
      }
    }

    if (wait_result == WifiConnectionWaitResult::kConnected) {
      return WifiConnectionWaitResult::kConnected;
    }
    if (wait_result == WifiConnectionWaitResult::kPaused ||
        IsWifiAutoConnectPaused()) {
      return WifiConnectionWaitResult::kPaused;
    }

    last_result = wait_result;
    if (last_disconnect_reason != nullptr) {
      *last_disconnect_reason = final_status.disconnect_reason;
    }
    LogWifiAutoConnectFailure(
        network, attempt, max_attempts, wait_result, final_status);
    // 目标热点不在场时立即放弃该网络，切去扫描其他已保存网络；
    // 协处理器冷启动偶发首次瞬态 AUTH_FAIL(202)，允许补试 1 次，连续两次失败再停止。
    if (IsWifiNoApFound(final_status.disconnect_reason) ||
        (wait_result == WifiConnectionWaitResult::kAuthenticationFailure &&
         attempt >= 2) ||
        attempt == max_attempts) {
      break;
    }
    if (!WaitForWifiRetryDelay(wifi, retry_interval_ms, options.poll_interval_ms)) {
      return WifiConnectionWaitResult::kPaused;
    }
  }
  return last_result;
}

}  // namespace

void SetWifiAutoConnectPaused(bool paused) {
  g_wifi_auto_connect_paused.store(paused);
}

bool IsWifiAutoConnectPaused() {
  return g_wifi_auto_connect_paused.load() || IsBleProvisioningClientApproved();
}

bool BeginWifiScan(hal::WifiProvider* wifi, uint32_t* generation) {
  hal::WifiScanStatus scan;
  if (wifi == nullptr || generation == nullptr ||
      !wifi->ReadWifiScanStatus(&scan)) {
    return false;
  }
  *generation = scan.generation;
  return scan.scan_running || wifi->StartWifiScan();
}

bool SaveProvisionedWifiNetwork(const char* ssid, const char* password,
    const hal::WifiStatus& status) {
  WifiSavedNetwork networks[kWifiSavedNetworkCapacity];
  size_t count = 0;
  if (!GetWifiSavedNetworks(networks, kWifiSavedNetworkCapacity, &count)) {
    return false;
  }
  size_t index = 0;
  while (index < count && std::strcmp(networks[index].ssid, ssid) != 0) {
    ++index;
  }
  if (index == count && count < kWifiSavedNetworkCapacity) {
    ++count;
  }
  index = std::min(index, count - 1);
  std::move_backward(networks, networks + index, networks + index + 1);
  networks[0] = {};
  std::snprintf(networks[0].ssid, sizeof(networks[0].ssid), "%s", ssid);
  std::snprintf(networks[0].password, sizeof(networks[0].password), "%s",
      password);
  networks[0].secure = password[0] != '\0';
  networks[0].is_5g = status.channel > 14;
  networks[0].rssi = status.rssi;
  WifiPreferences preferences = GetWifiPreferences();
  preferences.enabled_requested = true;
  return UpdateWifiSavedNetworks(networks, count) &&
         UpdateWifiPreferences(preferences);
}

WifiAutoConnectResult TryStartWifiAutoConnect(
    hal::WifiProvider* wifi, const WifiAutoConnectOptions& options) {
  if (wifi == nullptr) {
    return WifiAutoConnectResult::kUnavailable;
  }
  if (IsWifiAutoConnectPaused()) {
    return WifiAutoConnectResult::kPaused;
  }

  const WifiPreferences preferences = GetWifiPreferences();
  if (!preferences.enabled_requested) {
    return WifiAutoConnectResult::kDisabled;
  }

  hal::WifiStatus status = ReadWifiStatusOrDefault(wifi);
  if (status.time_test_running) {
    return WifiAutoConnectResult::kPaused;
  }
  if (status.got_ip) {
    return WifiAutoConnectResult::kAlreadyConnected;
  }
  if (status.connect_task_running) {
    return WifiAutoConnectResult::kPaused;
  }

  if (!status.driver_initialized || status.init_task_running) {
    if (options.start_driver_if_needed && !status.driver_initialized &&
        !wifi->SetWifiEnabled(true)) {
      return WifiAutoConnectResult::kFailed;
    }
    if (!WaitForWifiDriverReady(wifi, options)) {
      return IsWifiAutoConnectPaused()
                 ? WifiAutoConnectResult::kPaused
                 : WifiAutoConnectResult::kWaitingForDriver;
    }
    status = ReadWifiStatusOrDefault(wifi);
  }
  if (status.got_ip) {
    return WifiAutoConnectResult::kAlreadyConnected;
  }
  if (!status.driver_initialized || status.init_task_running) {
    return WifiAutoConnectResult::kWaitingForDriver;
  }

  WifiSavedNetwork saved_networks[kWifiSavedNetworkCapacity] = {};
  size_t saved_network_count = 0;
  if (!GetWifiSavedNetworks(
          saved_networks, kWifiSavedNetworkCapacity, &saved_network_count)) {
    return WifiAutoConnectResult::kFailed;
  }

  WifiAutoConnectCandidate candidates[kWifiSavedNetworkCapacity] = {};
  size_t candidate_count = 0;
  for (size_t index = 0; index < saved_network_count; ++index) {
    const WifiSavedNetwork& network = saved_networks[index];
    if (!network.auto_connect || network.ssid[0] == '\0' ||
        (network.secure && network.password[0] == '\0')) {
      continue;
    }
    candidates[candidate_count++].network = network;
  }
  if (candidate_count == 0) {
    return WifiAutoConnectResult::kNoSavedTarget;
  }

  // 快速路径：优先直连最高优先级（上次连过）的已保存网络，跳过约 4.8 秒全信道扫描。
  const WifiSavedNetwork primary_network = candidates[0].network;
  int primary_disconnect_reason = 0;
  const uint32_t primary_attempts =
      std::min<uint32_t>(2, std::max<uint32_t>(1, options.attempts_per_network));
  const WifiConnectionWaitResult primary_result = TryConnectWifiCandidate(
      wifi, primary_network, options, primary_attempts, 800,
      &primary_disconnect_reason);
  if (primary_result == WifiConnectionWaitResult::kConnected) {
    return WifiAutoConnectResult::kConnected;
  }
  if (primary_result == WifiConnectionWaitResult::kPaused) {
    return WifiAutoConnectResult::kPaused;
  }
  if (candidate_count == 1) {
    if (IsWifiNoApFound(primary_disconnect_reason)) {
      return WifiAutoConnectResult::kNoVisibleTarget;
    }
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "All saved WiFi auto-connect targets failed\n");
    return WifiAutoConnectResult::kFailed;
  }

  // 多网络回退路径：首位直连失败时再做一次扫描，尝试其余可见已保存网络。
  hal::WifiScanStatus scan_status;
  const WifiScanFilterResult scan_result =
      WaitForWifiScan(wifi, options, &scan_status);
  if (scan_result == WifiScanFilterResult::kPaused) {
    return WifiAutoConnectResult::kPaused;
  }
  if (scan_result == WifiScanFilterResult::kCompleted) {
    candidate_count =
        FilterVisibleWifiCandidates(scan_status, candidates, candidate_count);
    if (candidate_count == 0) {
      return WifiAutoConnectResult::kNoVisibleTarget;
    }
  } else {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "WiFi scan unavailable; use saved auto-connect order\n");
  }

  for (size_t index = 0; index < candidate_count; ++index) {
    const WifiSavedNetwork& network = candidates[index].network;
    if (std::strcmp(network.ssid, primary_network.ssid) == 0) {
      // 首位网络已在本轮直连路径尝试过，避免重复耗时。
      continue;
    }
    if (IsWifiAutoConnectPaused()) {
      return WifiAutoConnectResult::kPaused;
    }
    const WifiConnectionWaitResult wait_result = TryConnectWifiCandidate(
        wifi, network, options, options.attempts_per_network,
        options.retry_interval_ms, nullptr);
    if (wait_result == WifiConnectionWaitResult::kConnected) {
      return WifiAutoConnectResult::kConnected;
    }
    if (wait_result == WifiConnectionWaitResult::kPaused) {
      return WifiAutoConnectResult::kPaused;
    }
  }

  LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
      "All saved WiFi auto-connect targets failed\n");
  return WifiAutoConnectResult::kFailed;
}

}  // namespace lilygo_box::app
