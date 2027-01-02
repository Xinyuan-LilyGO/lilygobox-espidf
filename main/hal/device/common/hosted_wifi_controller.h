/*
 * @Description: ESP-Hosted WiFi 协处理器公共控制器接口
 */
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>

#include "esp_err.h"
#include "esp_timer.h"
#include "esp_wifi_types.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/providers/wifi_provider.h"

struct esp_netif_obj;

namespace lilygo_box::hal {

class HostedWifiController final {
 public:
  struct Config {
    // 控制板载 WiFi 协处理器电源/复位（true 上电释放复位，false 断电复位）。
    std::function<bool(bool enabled)> set_coprocessor_power;
    // 判断控制协处理器电源/复位的板级芯片（如 XL9535 / BQ25896）是否已就绪。
    std::function<bool()> is_hardware_ready;
    // 可选：SNTP 校时成功后异步写入板级 RTC。
    std::function<bool(int64_t unix_time)> sync_rtc_unix_time;
    // 扫描启动重试和连接前等待扫描结束的超时时间，单位为毫秒。
    uint32_t scan_timeout_ms = 8000;
    // 是否为双频协处理器缩短信道驻留时间，避免全频段扫描耗时过长。
    bool use_tuned_dual_band_scan_time = false;
    // 连续收到 ESP_ERR_WIFI_STATE 时是否尝试停止残留扫描/断开状态。
    bool enable_scan_state_recovery = false;
    // 初始化进行中收到关闭请求时是否立即切断协处理器供电。
    bool power_off_immediately_while_initializing = false;
  };

  explicit HostedWifiController(Config config);

  HostedWifiController(const HostedWifiController&) = delete;
  HostedWifiController& operator=(const HostedWifiController&) = delete;

  /**
   * @brief 检查同步资源并向公共内存模块注册空闲任务回收器
   * @return 同步资源有效且回收入口注册成功返回 true，否则返回 false
   */
  bool Initialize();

  /**
   * @brief 启用或停止 hosted WiFi STA
   * @param enabled true 异步启用，false 立即请求停止
   * @return 状态切换请求成功返回 true，否则返回 false
   */
  bool SetWifiEnabled(bool enabled);

  /**
   * @brief 启动 hosted WiFi STA 并异步扫描附近热点
   * @return 扫描命令发送成功返回 true，否则返回 false
   */
  bool StartWifiScan();

  /**
   * @brief 读取最近一次 hosted WiFi 扫描状态与热点列表
   * @param status WiFi 扫描状态输出地址
   * @return 读取成功返回 true，否则返回 false
   */
  bool ReadWifiScanStatus(WifiScanStatus* status);

  /**
   * @brief 连接指定 hosted WiFi 热点
   * @param ssid 热点 SSID
   * @param password 热点密码，开放网络可传空字符串或 nullptr
   * @return 连接命令发送成功返回 true，否则返回 false
   */
  bool ConnectWifi(const char* ssid, const char* password);

  /**
   * @brief 取消当前 WiFi 连接等待状态并保持 WiFi 驱动开启
   * @return 取消成功或当前无需取消返回 true，否则返回 false
   */
  bool CancelWifiConnection();

  /**
   * @brief 对当前已连接 WLAN 主动发起一次 SNTP 入网复检
   * @return 复检请求发送成功返回 true，否则返回 false
   */
  bool RequestWifiInternetCheck();

  /**
   * @brief 临时打开 WiFi 并连接工厂测试热点获取网络时间
   * @return 启动命令发送成功返回 true，否则返回 false
   */
  bool StartWifiTimeTest();

  /**
   * @brief 停止 WiFi 获取时间测试并恢复进入测试前的 WiFi 状态
   * @return 恢复命令发送成功返回 true，否则返回 false
   */
  bool StopWifiTimeTest();

  /**
   * @brief 读取本地缓存的 WiFi 连接、DHCP 和时间同步状态
   * @param status WiFi 状态输出地址
   * @return 读取成功返回 true，否则返回 false
   */
  bool ReadWifiStatus(WifiStatus* status);

  /**
   * @brief 从 WiFi 协处理器刷新信号缓存，仅允许后台任务调用
   */
  void RefreshWifiSignal();

  /**
   * @brief 查询 WiFi 初始化、扫描、连接或 RTC 同步任务是否仍在运行
   * @return 有后台任务运行返回 true，否则返回 false
   */
  bool IsBusy() const;

 private:
  struct WifiState {
    std::atomic<bool> init_task_running{false};
    std::atomic<bool> scan_task_running{false};
    std::atomic<bool> connect_task_running{false};
    std::atomic<bool> driver_initialized{false};
    std::atomic<bool> hosted_bridge_initialized{false};
    std::atomic<bool> running{false};
    std::atomic<bool> connected{false};
    std::atomic<bool> got_ip{false};
    std::atomic<bool> start_failed{false};
    std::atomic<bool> stop_requested{false};
    std::atomic<bool> connect_cancel_requested{false};
    std::atomic<bool> scan_requested{false};
    std::atomic<bool> scan_running{false};
    std::atomic<bool> scan_failed{false};
    std::atomic<int> last_error{0};
    std::atomic<int> disconnect_reason{0};
    std::atomic<int> retry_count{0};
    std::atomic<int> rssi{0};
    std::atomic<int> channel{0};
    std::atomic<uint64_t> mac_address{0};
    std::atomic<uint32_t> ip_address{0};
    std::atomic<uint32_t> netmask{0};
    std::atomic<uint32_t> gateway{0};
    std::atomic<uint32_t> connection_generation{0};
    std::atomic<uint32_t> scan_generation{0};
    std::atomic<size_t> scan_network_count{0};
    WifiNetworkInfo scan_networks[kMaxWifiScanNetworkCount] = {};
    char connect_ssid[kWifiSsidMaxLength + 1] = {};
    char connect_password[kWifiPasswordMaxLength + 1] = {};
    // 关联事件与后台信号刷新共用的缓存锁，避免 UI 线程读到半截 SSID 或跨连接信号。
    portMUX_TYPE link_cache_lock = portMUX_INITIALIZER_UNLOCKED;
    uint32_t link_generation = 0;
    char connected_ssid[kWifiSsidMaxLength + 1] = {};
    esp_netif_obj* netif = nullptr;
    SemaphoreHandle_t scan_results_mutex = nullptr;
    TaskHandle_t init_task_handle = nullptr;
    TaskHandle_t scan_task_handle = nullptr;
    TaskHandle_t connect_task_handle = nullptr;
    // 任务阻塞在空闲通知等待前才置位，供内存回收器安全释放空闲任务栈。
    std::atomic<bool> init_worker_idle{false};
    std::atomic<bool> scan_worker_idle{false};
    std::atomic<bool> connect_worker_idle{false};
  };

  struct WifiTimeTestState {
    std::atomic<bool> requested{false};
    std::atomic<bool> active{false};
    std::atomic<bool> sync_started{false};
    std::atomic<bool> synced{false};
    std::atomic<int64_t> sntp_unix_time{0};
    std::atomic<int64_t> sntp_sync_monotonic_ms{0};
    std::atomic<int> sntp_attempt_count{0};
    esp_timer_handle_t sntp_attempt_timer = nullptr;
    std::atomic<bool> rtc_sync_task_running{false};
    std::atomic<int64_t> rtc_sync_unix_time{0};
    bool previous_running = false;
    bool previous_connected = false;
    bool previous_mode_valid = false;
    bool previous_sta_config_valid = false;
    wifi_mode_t previous_mode = WIFI_MODE_NULL;
    wifi_config_t previous_sta_config = {};
  };

  static bool ReclaimIdleTasks(void* context);
  static esp_err_t CoprocessorResetCallback(void* context, bool level);
  static void WifiInitTaskEntry(void* context);
  static void WifiScanTaskEntry(void* context);
  static void WifiConnectTaskEntry(void* context);
  static void WifiSntpAttemptTimerCallback(void* argument);
  static void RtcSyncTaskEntry(void* argument);
  static void WifiEventHandler(
      void* arg, const char* event_base, int32_t event_id, void* event_data);
  static void WifiGotIpEventHandler(
      void* arg, const char* event_base, int32_t event_id, void* event_data);

  bool SetCoprocessorPowerEnabled(bool enabled);
  bool IsHardwareReady() const;
  void RunWifiInitTask();
  void RunWifiScanTask();
  void RunWifiConnectTask();
  bool WaitForWifiHardwareReady();
  int InitializeWifiStack();
  int PrepareWifiStation();
  void CopyWifiScanResultsFromDriver();
  int StartWifiTimeTestInternal();
  int StartWifiSntp();
  int StartWifiSntpAttemptTimer();
  void StopWifiInternetCheck();
  void ScheduleRtcSync(int64_t unix_time);
  void SetWifiFailure(int error);

  Config config_;
  WifiState wifi_;
  WifiTimeTestState wifi_time_test_;
};

}  // namespace lilygo_box::hal
