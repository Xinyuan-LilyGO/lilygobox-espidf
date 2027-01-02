/*
 * @Description: ESP32-P4 USB 2.0 高速 CDC-NCM 虚拟网卡设备实现（禁用默认网关与 DNS 广播，不抢占电脑外网）
 */
#include "hal/usb/usb_ncm_device.h"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include "base/logger.h"
#include "lwip/inet.h"
#include "sdkconfig.h"

#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4) && \
    !defined(CONFIG_LILYGO_DEVICE_DRIVER_DEVICE_VERSION_V2) && \
    defined(CONFIG_TINYUSB_NET_MODE_NCM) && CONFIG_TINYUSB_NET_MODE_NCM
#define LILYGO_USB_NCM_ENABLED 1
#else
#define LILYGO_USB_NCM_ENABLED 0
#endif

#if LILYGO_USB_NCM_ENABLED
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "lwip/ip4_addr.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tinyusb_net.h"
#include "tusb.h"
#endif

namespace lilygo_box::hal::usb_ncm_device {

bool IsUsbSubnet(uint32_t ipv4_net_order) {
  return (ntohl(ipv4_net_order) & kSubnetMaskHostOrder) == kSubnetHostOrder;
}

#if !LILYGO_USB_NCM_ENABLED

bool IsSupported() { return false; }
bool Start() { return false; }
void Stop() {}
void SuspendForUsbHost() {}
void ResumeAfterUsbHost() {}
bool IsAttached() { return false; }
uint32_t Generation() { return 0; }
uint32_t IpAddress() { return 0; }

#else

namespace {

struct UsbNcmDriver {
  esp_netif_driver_base_t base = {};
};

std::mutex g_mutex;
bool g_wanted = false;
bool g_suspended_for_host = false;
bool g_running = false;
std::atomic<bool> g_running_flag{false};
std::atomic<bool> g_attached{false};
std::atomic<uint32_t> g_generation{0};
std::atomic<uint32_t> g_ip_net_order{0};
esp_netif_t* g_netif = nullptr;
UsbNcmDriver g_driver{};

void FreeRxBuffer(void*, void* buffer) {
  if (buffer != nullptr) {
    heap_caps_free(buffer);
  }
}

esp_err_t NetifTransmit(void*, void* buffer, size_t len) {
  if (!g_running_flag.load() || !g_attached.load() || tud_suspended() ||
      buffer == nullptr || len == 0 || len > 1600) {
    return ESP_OK;
  }
  // tinyusb_net_send_sync 在返回前已同步拷贝进 NTB，直接零拷贝发送且杜绝超时二次释放风险。
  (void)tinyusb_net_send_sync(
      buffer, static_cast<uint16_t>(len), nullptr, pdMS_TO_TICKS(50));
  // 链路瞬忙或断开时向上层返回 ESP_OK，避免 LwIP 将短暂 USB 拥塞误判为硬件故障。
  return ESP_OK;
}

esp_err_t UsbRecvCallback(void* buffer, uint16_t len, void*) {
  esp_netif_t* netif = g_netif;
  if (netif == nullptr || buffer == nullptr || len == 0) {
    return ESP_OK;
  }
  if (!g_attached.load()) {
    g_attached.store(true);
    g_generation.fetch_add(1);
  }
  // 优先从 PSRAM 分配接收帧缓冲，避免 60fps 投屏突发流量挤占内部 DMA SRAM。
  void* copy = heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (copy == nullptr) {
    copy = std::malloc(len);
  }
  if (copy == nullptr) {
    return ESP_ERR_NO_MEM;
  }
  std::memcpy(copy, buffer, len);
  const esp_err_t err = esp_netif_receive(netif, copy, len, nullptr);
  if (err != ESP_OK) {
    heap_caps_free(copy);
  }
  return ESP_OK;
}

esp_err_t PostAttach(esp_netif_t* netif, esp_netif_iodriver_handle h) {
  auto* driver = static_cast<UsbNcmDriver*>(h);
  driver->base.netif = netif;
  esp_netif_driver_ifconfig_t cfg = {};
  cfg.handle = driver;
  cfg.transmit = NetifTransmit;
  cfg.driver_free_rx_buffer = FreeRxBuffer;
  return esp_netif_set_driver_config(netif, &cfg);
}

void OnTinyUsbEvent(tinyusb_event_t* event, void*) {
  if (event == nullptr) return;
  switch (event->id) {
    case TINYUSB_EVENT_ATTACHED:
    case TINYUSB_EVENT_RESUMED:
      if (!g_attached.exchange(true)) {
        g_generation.fetch_add(1);
      }
      LogMessage(LogLevel::kInfo, __FILE__, __LINE__,
          "USB-NCM attached to host (10.18.46.1)\n");
      break;
    case TINYUSB_EVENT_DETACHED:
    case TINYUSB_EVENT_SUSPENDED:
      // ESP32-P4 高速 USB-OTG 无硬件 VBUS 断开检测，拔掉电脑线时不会触发 DETACHED，
      // 而是 3ms 总线空闲后触发 SUSPENDED；据此及时清除在位状态，避免阻断文件管理 U 盘枚举。
      if (g_attached.exchange(false)) {
        g_generation.fetch_add(1);
      }
      LogMessage(LogLevel::kInfo, __FILE__, __LINE__,
          "USB-NCM detached/suspended from host\n");
      break;
    default:
      break;
  }
}

bool EnsureNetifLocked() {
  if (g_netif != nullptr) return true;

  esp_err_t err = esp_netif_init();
  if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "USB-NCM esp_netif_init failed: %s\n", esp_err_to_name(err));
    return false;
  }
  err = esp_event_loop_create_default();
  if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "USB-NCM esp_event_loop_create_default failed: %s\n",
        esp_err_to_name(err));
    return false;
  }

  esp_netif_ip_info_t ip_info = {};
  IP4_ADDR(&ip_info.ip, 10, 18, 46, 1);
  // 网关设为 0.0.0.0，确保既不改变 P4 的默认路由（仍走 Wi-Fi 上网），也不劫持电脑外网。
  IP4_ADDR(&ip_info.gw, 0, 0, 0, 0);
  IP4_ADDR(&ip_info.netmask, 255, 255, 255, 0);

  esp_netif_inherent_config_t base_cfg = {};
  base_cfg.flags = static_cast<esp_netif_flags_t>(
      ESP_NETIF_DHCP_SERVER | ESP_NETIF_FLAG_AUTOUP | ESP_NETIF_FLAG_GARP |
      ESP_NETIF_FLAG_EVENT_IP_MODIFIED);
  base_cfg.ip_info = &ip_info;
  base_cfg.if_key = "USB_NCM";
  base_cfg.if_desc = "usb_ncm";
  base_cfg.route_prio = 5;

  esp_netif_config_t cfg = {};
  cfg.base = &base_cfg;
  cfg.driver = nullptr;
  cfg.stack = ESP_NETIF_NETSTACK_DEFAULT_ETH;

  esp_netif_t* netif = esp_netif_new(&cfg);
  if (netif == nullptr) {
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "USB-NCM esp_netif_new failed\n");
    return false;
  }

  uint8_t dev_mac[6] = {};
  esp_efuse_mac_get_default(dev_mac);
  dev_mac[0] = static_cast<uint8_t>((dev_mac[0] & 0xFEU) | 0x02U);
  dev_mac[5] ^= 0x01U;

  g_driver.base.post_attach = PostAttach;
  g_driver.base.netif = netif;
  if (esp_netif_attach(netif, &g_driver) != ESP_OK) {
    esp_netif_destroy(netif);
    return false;
  }
  esp_netif_set_mac(netif, dev_mac);

  // 关闭 DHCP Router（默认网关）与 DNS 广播，避免 Windows 将 USB 网卡误判为外网出口或断开主机 Wi-Fi。
  esp_netif_dhcps_stop(netif);
  uint8_t offer_off = 0;
  const esp_err_t r_err = esp_netif_dhcps_option(
      netif, ESP_NETIF_OP_SET, ESP_NETIF_ROUTER_SOLICITATION_ADDRESS,
      &offer_off, sizeof(offer_off));
  const esp_err_t d_err = esp_netif_dhcps_option(
      netif, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER, &offer_off,
      sizeof(offer_off));
  if (r_err != ESP_OK || d_err != ESP_OK) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "USB-NCM DHCPS option setup warning: router=%s dns=%s\n",
        esp_err_to_name(r_err), esp_err_to_name(d_err));
  }
  esp_netif_set_ip_info(netif, &ip_info);
  esp_netif_action_start(netif, nullptr, 0, nullptr);
  esp_netif_dhcps_start(netif);

  g_netif = netif;
  g_ip_net_order.store(ip_info.ip.addr);
  return true;
}

bool InstallTinyUsbLocked() {
  if (g_running) return true;
  if (!EnsureNetifLocked()) return false;

  // 必须先安装 TinyUSB 驱动，再调用 tinyusb_net_init 写入 MAC 字符串描述符，
  // 否则 tinyusb_driver_install 内部的 memcpy 会把 NCM 的 MAC 描述符覆写成空串导致 Windows 枚举失败。
  tinyusb_config_t tusb_cfg = TINYUSB_DEFAULT_CONFIG(OnTinyUsbEvent);
  esp_err_t err = tinyusb_driver_install(&tusb_cfg);
  if (err != ESP_OK) {
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "USB-NCM tinyusb_driver_install failed: %s\n", esp_err_to_name(err));
    return false;
  }

  tinyusb_net_config_t net_cfg = {};
  net_cfg.on_recv_callback = UsbRecvCallback;
  net_cfg.free_tx_buffer = nullptr;
  net_cfg.user_context = nullptr;
  // 主机侧 USB 网卡 MAC 与 P4 LwIP 接口 MAC 必须不同，否则 ARP 无法解析。
  esp_efuse_mac_get_default(net_cfg.mac_addr);
  net_cfg.mac_addr[0] =
      static_cast<uint8_t>((net_cfg.mac_addr[0] & 0xFEU) | 0x02U);
  net_cfg.mac_addr[5] ^= 0x02U;

  err = tinyusb_net_init(&net_cfg);
  if (err != ESP_OK) {
    tinyusb_driver_uninstall();
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "USB-NCM tinyusb_net_init failed: %s\n", esp_err_to_name(err));
    return false;
  }

  g_running = true;
  g_running_flag.store(true);
  LogMessage(LogLevel::kInfo, __FILE__, __LINE__,
      "USB-NCM high-speed device started (IP 10.18.46.1/24)\n");
  return true;
}

void UninstallTinyUsbLocked() {
  if (!g_running) return;
  g_running_flag.store(false);
  g_attached.store(false);
  g_generation.fetch_add(1);
  tinyusb_net_deinit();
  const esp_err_t err = tinyusb_driver_uninstall();
  if (err != ESP_OK) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "USB-NCM tinyusb_driver_uninstall returned: %s\n",
        esp_err_to_name(err));
  }
  g_running = false;
  LogMessage(LogLevel::kInfo, __FILE__, __LINE__,
      "USB-NCM device suspended/stopped\n");
}

}  // namespace

bool IsSupported() { return true; }

bool Start() {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_wanted = true;
  if (g_suspended_for_host) return true;
  return InstallTinyUsbLocked();
}

void Stop() {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_wanted = false;
  UninstallTinyUsbLocked();
}

void SuspendForUsbHost() {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_suspended_for_host = true;
  UninstallTinyUsbLocked();
}

void ResumeAfterUsbHost() {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_suspended_for_host = false;
  if (g_wanted) {
    InstallTinyUsbLocked();
  }
}

bool IsAttached() {
  return g_running_flag.load() && g_attached.load() && !tud_suspended();
}

uint32_t Generation() { return g_generation.load(); }

uint32_t IpAddress() { return IsAttached() ? g_ip_net_order.load() : 0; }

#endif  // LILYGO_USB_NCM_ENABLED

}  // namespace lilygo_box::hal::usb_ncm_device
