# 屏幕投屏（Cast）与 USB-NCM 高速有线连接

本文档说明 T-Display-P4 V1 固件侧的 **Cast** 投屏接收、零拷贝硬件直刷、多点双指反控手势、USB 2.0 高速 CDC-NCM 虚拟网卡以及与文件管理 U 盘（USB Host MSC）的 PHY 互斥机制。

## 模块与架构

| 模块 | 路径 | 职责 |
| --- | --- | --- |
| 投屏接收服务 | [screen_cast_manager.cpp](../main/app/screen_cast_manager.cpp) | TCP MJPEG 接收与硬件 JPEG 解码、独立 UDP 24 kHz 音频播放、触控事件回调 |
| 投屏视图 | [cast_view.cpp](../main/ui/views/cast_view.cpp) | Cast 待机页、全屏直刷渲染、锁屏/侧滑回退、单指与标准双指手势识别 |
| 硬件直刷接口 | [lvgl_port.h](../main/hal/lvgl_port.h) / [lvgl_port.cpp](../main/hal/lvgl_port.cpp) | `BlitDirectRgb565`（PPA SRM 旋转直刷 MIPI 面板）与多点触摸模式切换 |
| USB-NCM 虚拟网卡 | [usb_ncm_device.h](../main/hal/usb/usb_ncm_device.h) / [usb_ncm_device.cpp](../main/hal/usb/usb_ncm_device.cpp) | TinyUSB HS CDC-NCM、`10.18.46.1/24` LwIP/DHCP 服务与 USB 拔线状态维护 |
| USB Host 互斥 | [usb_host_service.cpp](../main/hal/usb/usb_host_service.cpp)、[usb_storage_manager.cpp](../main/hal/usb/usb_storage_manager.cpp) | `USB1` 高速 OTG PHY 在 USB-NCM 与 U 盘 MSC Host 之间的自动让路与归还 |
| 双网络会话 | [app_connection.cpp](../main/app/app_connection.cpp) | Wi-Fi + USB-NCM 双链路服务、10 秒同应用快速切换与投屏信令路由 |

## 投屏协议与渲染管线

- **控制信令（复用既有 WSS）**：
  - 设备端不持久化任何投屏偏好（由桌面端保存），打开/关闭 Cast 视图时上报 `cast.ready` / `cast.stopped`；
  - 接收 `cast.start` / `cast.stop` / `cast.config`（动态旋转 `0° / 90° / 180° / 270°`）；
  - 上报 `cast.touch`（`action` 支持 `down`、`move`、`up`、`cancel`、`rclick`、`scroll`、`pinch`，`x`/`y` 限幅在 `[-1.0, 2.0]`）。
- **视频通道（TCP，默认端口 `18466`）**：
  - 首包校验 32 字节会话令牌，随后按 `LGSC` 20 字节包头 + JPEG 负载流式接收（单帧上限 `384 KB`）；
  - 使用 ESP32-P4 硬件 JPEG 解码器直接输出双缓冲 RGB565（兼容 4:2:0 / 4:2:2 / 4:4:4，宽/高 16 字节对齐）。
- **零拷贝硬件直刷（`LvglPort::BlitDirectRgb565`）**：
  - 全屏无遮挡投屏时，`cast_view.cpp`（`5 ms` 刷新定时器）先由 LVGL 绘制一次黑底与首帧，随后直接调用 `BlitDirectRgb565` 通过 PPA SRM 旋转并送入 MIPI 面板，跳过约 `15 ms/帧` 的 LVGL 软拷贝，使 USB 有线投屏在屏幕端达到真实 `50~60 fps`；
  - 当锁屏覆盖、发生侧滑返回位移或帧分辨率变化时，自动回退 LVGL 绘制刷新黑边与居中位置，恢复无遮挡后再切回直刷；
  - 直刷使用独立标志 `direct_blit_in_progress_`，不干扰正常 LVGL `lv_display_flush_ready`。
- **音频通道（UDP，端口 `18467`）**：
  - 接收 `LGSA` 包头 + `session_tag` 校验的 `24 kHz` 单声道 16-bit PCM，经 `48 KB` PSRAM 环形缓冲（`120 ms` 预缓冲 / `280 ms` 上限平滑裁剪）播放；
  - 通过 `AudioSessionManager` 与 Agent 语音对话仲裁：Agent 占用音频时自动暂停投屏音频，释放后自动恢复。

## 多点双指反控手势

- 进入投屏流态时，[cast_view.cpp](../main/ui/views/cast_view.cpp) 调用 `LvglPort::SetTouchReadMode(kMultiPoint)` 开启 GT9895 多点采样；停止投屏或退出视图时恢复 `kSinglePoint`。
- 读取原始多指坐标后统一经 `lv_display_rotate_point()` 映射到当前旋转方向坐标系，支持全部 4 个旋转角度：
  - **起手防误触**：第二指紧随第一指落下时立即发送 `cancel` 取消单指跟踪，并抑制残留单指事件直至全部手指抬起；
  - **双指轻点**（位移 `< 18 px`、时长 `<= 400 ms`）→ 上报 `rclick`（鼠标右键）；
  - **双指同向滑动**（中心位移 `>= 16 px`）→ 锁定为 `scroll`（上下/左右平滑滚轮）；
  - **双指张开 / 捏合**（指距变化 `>= 26 px`）→ 锁定为 `pinch`（`Ctrl + 滚轮` 缩放）；
  - 保持左右边缘 `36 px` 侧滑返回热区不受影响。

## USB-NCM 虚拟网卡与内存/PHY 关键约束

- **驱动安装顺序**：在 [usb_ncm_device.cpp](../main/hal/usb/usb_ncm_device.cpp) 中必须**先调用 `tinyusb_driver_install()`，再调用 `tinyusb_net_init()`** 写入 MAC 字符串描述符；反序会导致 TinyUSB 内部描述符拷贝将 MAC 清空、Windows 枚举失败。主机侧 MAC 与 P4 LwIP 接口 MAC 保持不同位翻转以确保 ARP 正常。
- **不劫持主机外网**：
  - `sdkconfig.defaults.esp32p4` 关闭 `CONFIG_LWIP_DHCPS_ADD_DNS=n`，同时在 netif 层关闭 DHCP Router 与 DNS 选项，网关置 `0.0.0.0`；
  - 设置 `CONFIG_TINYUSB_NCM_LINK_BITRATE=10000000` 仅用于让 Windows 路由跃点优先走 Wi-Fi，不影响实际 USB 2.0 480 Mbps 高速吞吐。
- **内部 DMA SRAM 预算**：
  - `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=1024`、`CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL=131072`；
  - TinyUSB NCM NTB 缓冲收缩为 `2 × 2048`（IN/OUT 共 `8 KB`），避免挤占启动期 128 KB 内部 DMA 预留池；
  - `UsbRecvCallback` 优先从 PSRAM 分配接收帧缓冲，`NetifTransmit` 采用零拷贝 `tinyusb_net_send_sync(..., nullptr, 50ms)`；
  - `ScreenCastManager::Initialize()` 启动期预分配持久化硬件 JPEG 解码引擎并复用，投屏收发与音频任务栈放 PSRAM（`StackRegion::kPsram`）。
- **ESP32-P4 高速 OTG 拔线检测**：
  - ESP32-P4 高速 USB-OTG 无硬件 VBUS 断开中断，拔掉电脑线后不会触发 `TINYUSB_EVENT_DETACHED`（`tud_mounted()` 也不会清零），而是 3 ms 总线空闲后触发 `TINYUSB_EVENT_SUSPENDED`；
  - `OnTinyUsbEvent` 同时处理 `ATTACHED / RESUMED` 与 `DETACHED / SUSPENDED`，`IsAttached()` 结合 `g_attached && !tud_suspended()`，确保拔线 3 ms 内准确感知离线并及时关闭僵死 USB WebSocket。

## 与文件管理 U 盘（USB Host）的共享 PHY 互斥

T-Display-P4 V1 仅有一个高速 USB-OTG 接口（`USB1`），由 USB-NCM（Device）与文件管理 U 盘（Host MSC）分时复用：

1. **驱动层自动让路与恢复**：`usb_host_service::Acquire()` 启动 USB Host 前调用 `usb_ncm_device::SuspendForUsbHost()` 卸载 TinyUSB；最后一个 Host 使用者退出后自动调用 `usb_ncm_device::ResumeAfterUsbHost()` 恢复 USB-NCM。
2. **连接电脑时不抢占**：[storage.cpp](../main/hal/device/t_display_p4/storage.cpp) 在 `StartUsbStorage()` 中检测 `usb_ncm_device::IsAttached()`，若已连接电脑则跳过启动 USB Host，不踢断有线投屏；若用户在文件管理页面内拔掉电脑线，[files_view.cpp](../main/ui/views/files_view.cpp) 监控定时器会在检测到未连接电脑后自动补启 USB Host 支持热插 U 盘。
3. **退出后自动归还 PHY**：[usb_storage_manager.cpp](../main/hal/usb/usb_storage_manager.cpp) 新增非阻塞 `RequestStopIfIdle()`：
   - 退出文件管理且无已挂载 U 盘时，异步停止 USB Host 并归还 `USB1` 给 USB-NCM；
   - 若当时仍有 U 盘挂载，保持挂载不中断媒体访问，待最后一个 U 盘物理拔出后自动释放 USB Host 并恢复 USB-NCM；
   - 打开 `Cast` 应用时同样触发一次空闲释放兜底。
4. **同应用无感链路切换**：[app_connection.cpp](../main/app/app_connection.cpp) 在同一已授权桌面端切换 Wi-Fi ↔ USB 时，允许认证后接管旧连接并在 10 秒窗口内跳过 4 秒候选仲裁直接回 `ready`。
