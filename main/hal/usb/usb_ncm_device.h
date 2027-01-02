/*
 * @Description: ESP32-P4 USB 2.0 高速 CDC-NCM 虚拟网卡设备服务（Win10/11 原生免驱，与 USB Host 互斥）
 */
#pragma once

#include <cstdint>

namespace lilygo_box::hal::usb_ncm_device {

/// 固定点对点私网网段 10.18.46.0/24；设备端 10.18.46.1，电脑端由内置 DHCP 分配 10.18.46.2+。
constexpr uint32_t kSubnetHostOrder = 0x0A122E00U;      // 10.18.46.0
constexpr uint32_t kSubnetMaskHostOrder = 0xFFFFFF00U;  // 255.255.255.0

bool IsSupported();

/// 启动 USB-NCM 设备模式（若当前 USB Host 正在运行则暂不占用 PHY，待其释放后自动恢复）。
bool Start();

/// 停止并释放 USB-NCM 设备模式。
void Stop();

/// USB Host（OTG U 盘等）启动前调用：立即卸载 TinyUSB 设备栈并释放 USB-HS PHY。
void SuspendForUsbHost();

/// USB Host 完全卸载后调用：若之前已启用 USB-NCM，则自动恢复设备模式。
void ResumeAfterUsbHost();

/// 当前是否已挂载到电脑主机并就绪（USB 线已连接且完成枚举）。
bool IsAttached();

/// 连接代次（每次挂载/拔出递增）。
uint32_t Generation();

/// 返回设备端 USB-NCM IPv4 地址（网络字节序），未启动时返回 0。
uint32_t IpAddress();

/// 判断一个网络字节序 IPv4 地址是否属于 USB-NCM 私网网段（10.18.46.x）。
bool IsUsbSubnet(uint32_t ipv4_net_order);

}  // namespace lilygo_box::hal::usb_ncm_device
