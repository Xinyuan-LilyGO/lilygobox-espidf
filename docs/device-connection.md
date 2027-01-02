# LilygoBox 应用连接

设备通过局域网 Wi-Fi 与 LilygoBox 桌面应用连接，不依赖公网账号服务。设备页面负责授权、自动连接开关和凭据管理；网络服务的生命周期独立于页面。

## 使用流程

1. 设备与桌面应用加入能够相互访问的局域网。
2. 在设备的“更多连接 → LilygoBox 应用”中确认自动连接已开启。新设备默认开启，已有设置不变。Wi-Fi 未开启时，页面提示先开启 Wi-Fi。
3. 桌面应用发现设备并发起连接，首次连接时在应用中输入设备屏幕显示的六位 PIN。
4. PIN 验证成功后双方保存凭据，后续重连不重复询问。

设备最多保存 5 个应用凭据，同时只允许一个应用处于连接状态。授权应用列表支持拖动排序，顺序决定自动重连优先级。

桌面端删除设备后再次添加，仍需在设备端确认。确认后按桌面应用的稳定 `clientId` 更新原授权并轮换密钥，保留原有排序，不新增名额；即使五个名额已满，同一应用仍可更新自己的凭据。不同应用安装即使电脑名称相同，也不会合并。拒绝、超时或保存失败不会替换原记录。

“当前连接”中的断开操作需要确认，并保留凭据；它也会暂停该连接的自动恢复，避免用户刚断开就立即连回。删除授权需要确认，会撤销凭据并断开对应连接。

## 发现与通信

### 蓝牙配网

首次启动默认开启 WLAN 和自动蓝牙配网。设备启动时尚未获得 Wi-Fi IP，或之后断开 Wi-Fi 时，会自动开启蓝牙配网。可在 **WLAN → Advanced settings → Auto BLE provisioning（自动蓝牙配网）** 持久关闭此功能。配网成功后设备保存凭据并发送 `connected` 状态；获得 IP 约两秒后停止蓝牙配网，不改变自动配网开关。Wi-Fi 协处理器固件必须支持通过 ESP-Hosted SDIO 共享 BLE HCI。

客户端扫描 `LilygoBox-XXXX`，按服务 UUID `7a6c0001-4c49-4c59-474f-424f-580000000001` 过滤。名称位于扫描响应中。交换 ATT MTU（设备首选 512），订阅 `7a6c0004` 和 `7a6c0005`，并在加密链路上写入 `7a6c0003`。首次写入请使用带响应的写入或先配对；设备使用不保存绑定记录的 Just Works 配对，不提供中间人认证。

特征值使用 UTF-8 JSON（UUID 的其余部分与服务一致）。`7a6c0002` 可读取设备身份和当前 WLAN；`7a6c0003` 接受完整 JSON 或换行分隔的命令流：`scan`、`connect`（含 `ssid` 和 `password`）及 `status`。`7a6c0004` 通知 `ap` 和 `scan_done`，也可读取扫描摘要；`7a6c0005` 通知并可读取最新状态。超过协商通知载荷的 JSON 会分片并以换行结尾；能放入单个通知的 JSON 不带换行。

每条 BLE 连接首次发送 `scan` 或 `connect` 时，设备发送 `{"state":"awaiting_approval"}` 并显示六位 PIN。应用用 `{"cmd":"pair","pin":"012345"}` 提交 PIN（包括前导零）。验证成功后执行待处理命令，同一条 BLE 连接不再重复询问。取消、五次输错或等待超过 90 秒时，设备发送 `{"state":"failed","error":"rejected"}` 并断开 BLE 连接。

BLE `connect` 可附带 `appId`（与局域网 `clientId` 相同的 64 位小写十六进制安装标识）和可选的 `appName`（最多 48 字节）。PIN 验证及配网成功后，设备保存局域网授权并启用应用自动连接，在 `connected` 状态中返回 `pairingToken` 和 `deviceId`。应用用该凭据建立局域网连接，无需再次输入 PIN。若 Wi-Fi 已连接但无法保存应用授权，`connected` 状态会包含 `error: "app_pairing_failed"`。

### 局域网

| 项目 | 当前约定 |
| --- | --- |
| 局域网发现 | UDP，端口 `18463` |
| 发现消息 | `lilygobox.discover`，响应 `lilygobox.device` |
| 连接传输 | TLS 加密的 WebSocket，端口 `18464` |
| WebSocket 路径 | `/api/v1/ws` |
| 消息格式 | UTF-8 JSON，协议版本 `1`，配对版本 `2` |
| 消息长度限制 | 1024 字节 |
| 保活 | 客户端约每 5 秒发送心跳，设备约 15 秒未收到有效保活则超时 |

发现请求携带随机 nonce，响应回传 nonce，并提供设备名称、型号、固件版本及连接端口。设备标识来自基础 MAC 的 12 位十六进制表示；界面可显示格式化 MAC 以帮助区分设备，名称不作为授权身份。

首次连接时，设备回复 `{"type":"waiting","awaitingApproval":true,"pinRequired":true}`，等待上限为 60 秒。应用随 `{"v":1,"type":"pairPin","pin":"012345"}` 提交屏幕上的六位 PIN（包括前导零）。验证及保存成功后，设备回复 `ready` 并附带 `pairingToken`。输错时设备回复 `waiting` 和 `error: "invalidPin"`，应用可按 `retryAfterMs`（如有）重试。点击设备上的“Cancel”会断开待配对连接。

已授权应用可以在 `hello` 中设置 `resume: true` 并将 `pairingToken` 的 SHA-256 小写十六进制摘要作为 `pairingId`，通过现有挑战应答恢复连接。应用也可以在已验证的 TLS 连接上直接在 `hello` 中提交 `pairingToken`。两者均通过 `poll` 等待 `ready`。设备在约 4 秒的候选窗口中按凭据顺序选择可用应用。更高优先级的应用不会抢占已经建立的连接。

## 安全与存储

- 设备生成并保存 ECDSA P-256 自签名证书，WebSocket 数据通过 TLS 加密。
- 首次授权后，桌面应用保存设备证书 SHA-256 指纹，后续验证指纹。
- 每份授权使用独立的 256 位随机密钥。重连优先使用 HMAC-SHA256 挑战应答，以避免传输长期密钥。
- `clientId` 是独立于配对密钥的 64 字符小写十六进制安装标识，只用于人工确认后的去重，不能作为授权证明。桌面端删除设备时保留它；重连仍必须验证 HMAC。
- 凭据内层 TLV 新增可选字段 `clientId=4`，原有字段编号不变。旧记录在一次成功的密钥认证重连后补记安装标识；升级两端后建议先正常重连，再测试删除和重新添加。无法验证归属的历史同名记录需手动删除，不按名称自动合并。
- 授权凭据和证书身份保存在 `app_nvs` 分区，见[本地存储](local-storage.md)。

首次信任仍依赖可信局域网和用户确认。TLS 保护传输过程，并不意味着设备 Flash 已加密；密钥及私钥不得输出到普通日志或加入仓库。

## 实现入口

- [app_connection.cpp](../main/app/app_connection.cpp)：发现、连接会话、授权和重连。
- [connection_tls.cpp](../main/app/connection_tls.cpp)：证书身份生成、加载及保存。
- [connection_storage.h](../main/app/storage/connection_storage.h)：连接开关与授权凭据接口。

## 设备状态与控制

已授权会话通过同一 WSS 通道传输控制 JSON，解析使用 ESP-IDF 的 cJSON。`ready` 和 `pong` 包含 `controlVersion: 1` 与 `state` 快照；客户端每秒发送 `state.get` 获取 `state` 响应。本地设置的更新也会出现在后续快照中。旧固件不提供控制版本时，桌面保留连接但禁用控制。

`state.ready` 表示应用已完成启动。`capabilities.screen/audio/haptic` 表示当前设备提供的控制接口；不支持的控制不能提交。电池复用现有状态采集，不在网络回调中访问 I2C。`battery.available` 为 false 时不提供虚构读数；有效电池包含 percent、charging、full、voltageMv、currentMa、temperatureC。

命令示例：

```json
{"v":1,"type":"control.set","requestId":1,"field":"brightness","value":75}
```

| 字段 | 目标值 | 行为 |
| --- | --- | --- |
| screenEnabled | boolean | 通过锁屏任务执行熄屏或唤醒，不远程解锁 |
| screenUnlocked | boolean | 使用 screen 能力，通过锁屏任务执行解锁或锁屏；解锁前先唤醒，启动页或首次启动引导期间不解锁，失败返回 unlock_failed；状态仅在已解锁时为 true |
| brightness | 10–100 整数 | 保存目标亮度；熄屏时保持关闭，唤醒后恢复 |
| rotation | 0 / 90 / 180 / 270 | 保存并应用显示旋转 |
| lockTimeoutSeconds | 15 / 30 / 60 / 120 / 300 / 600 / 0 | 保存自动锁屏等待秒数，0 表示永不；不主动解锁或唤醒 |
| soundEnabled | boolean | 静音保留音量，开关仅在本次运行期间保留 |
| volume | 0–100 整数 | 通过共用音频入口执行并保存音量 |
| hapticEnabled | boolean | 保存系统触感开关，保留强度 |
| hapticStrength | 0–100 整数 | 保存系统触感强度 |

设备先响应 `control.queued`；桌面约每 150ms 发送带相同 requestId 的 `control.poll`，直到收到 `control.result`。结果包含 requestId、ok、error 和 state。只有实际硬件调用与所需存储提交成功才返回 ok；触感控制更新的是系统反馈配置，不自动播放振动。旋转使用现有 LVGL 显示接口。

每个会话只允许一条执行中的命令。请求编号为 1–2147483647 的递增整数，同编号重试不重复执行；旧编号拒绝执行。未开始的请求 5 秒后过期。会话断开后尚未执行的命令与旧结果不用于新连接；已开始的硬件调用可能完成，重连后需重新读取实际状态。

桌面滑条采用 180ms 尾沿合并，串行提交最新目标，避免每次鼠标事件写入 NVS。结果失败时恢复设备确认值；10 秒未取得结果则结束会话，重新同步后再允许控制。离线保留最近快照，但禁止发送控制，也不在重连时重放旧目标。错误只用于调试输出，当前不添加生产通知。

远程导航使用 `{"v":1,"type":"device.control","requestId":2,"field":"openPage","value":"home"}`。`value` 可以是 `home`，也可以是主屏幕或底部停靠栏目录中的任意应用 ID（包括 `cit`）。空字符串、非字符串或超过命令文本缓冲区容量的 ID 返回 `device.control.ack`，其中 `ok` 为 `false`，`error` 为 `invalid_value`。省略 `requestId` 时由设备分配。`device.control.ack` 中的 `queued: true` 仅表示已入队；使用返回的 `requestId` 发送 `control.poll` 获取执行结果。执行时优先检查锁屏、启动界面和首次开机欢迎界面，受阻时返回 `screen_locked`；未在主屏幕或底部停靠栏目录中找到的 ID（`home` 除外）返回 `unsupported_page`；页面创建失败或 UI 尚未就绪时返回 `page_unavailable`。成功打开（包括目标应用已经打开）时 `ok` 为 `true`，`error` 为空字符串。远程导航不会绕过锁屏、启动界面或首次开机欢迎界面。

网络任务仅校验、入队和返回缓存，不持有会话锁执行硬件操作。屏幕开关和远程导航复用锁屏任务；其他控制由应用主循环执行。投屏等大数据功能需另设资源限制，不能塞入当前 1024 字节控制消息。

## 回归检查

- 同一桌面应用反复删除设备、重新添加并确认，凭据数量和排序应不变。
- 五份凭据满额时，已有应用可重新配对；新的第六个应用不可添加。
- 拒绝重新配对或存储失败后，旧凭据仍保留；确认成功后旧密钥失效。
- 相同电脑名称、不同安装标识应生成两份独立凭据。
- 普通断线、应用重启和设备重启仍可自动重连，无需重复确认。

## 屏幕旋转与页面退出

本地设置和桌面控制共用显示旋转入口。根屏幕尺寸事件只提交合并后的异步重排，事件分发结束后才销毁页面，避免在控件回调中删除正在使用的对象。旋转后关闭当前应用、子页和弹窗，统一返回设备主界面，不重建原应用或恢复导航层级；180° 旋转即使尺寸未改变也执行相同流程。启动引导仍保留其启动流程。

设备处于锁屏时，旋转保持锁屏覆盖并更新布局，不发送解锁通知。新锁屏创建失败时继续保留旧锁屏。桌面应用发送旋转控制前弹出确认框，说明设备返回主界面、未保存内容不会保留及锁屏保持规则；取消不发送命令。

WLAN 扫描快照和设置页状态使用 PSRAM，普通 UI 分配在内部堆余量不足时转向 PSRAM。关闭 UI 不停止全局 Wi-Fi、桌面连接和固件更新服务。TLS/AES 或 SDIO 分配失败时，应检查内部堆余量及最大连续块；PSRAM 总余量不能代表内部 DMA 缓冲仍然可用。


设备默认名称采用 `LilygoBox_AABBCCDDEEFF` 格式，MAC 使用本机基础 MAC。默认名称在启动时生成，不额外写入存储。用户在设备设置中修改名称后，通过统一 NVS 事务保存到 `app_nvs` 分区的 `settings/device_name`，重启优先恢复用户名称；恢复出厂设置后重新使用默认名称。发现响应及连接状态同步使用同一名称，名称变化不影响设备 ID 和连接凭证。

## 语音桥接与回声消除（ESP-SR AFE）

- **流架构**：`VoiceBridge`（[voice_bridge.cpp](../main/app/voice_bridge.cpp)）接入 `espressif/esp-sr` AFE，配置为单麦+单参考通道 `"MR"`、`AFE_TYPE_VC`、`AFE_MODE_LOW_COST`、`AEC_MODE_FD_LOW_COST`、`AEC_NLP_LEVEL_NORMAL` 与 WebRTC NS 降噪，关闭设备端 `vad_init` / `agc_init` / `wakenet_init`（VAD/ASR 交由桌面端处理）。
- **参考流对齐与上限**：下行向扬声器写 16 kHz PCM 时同步写入带约 100 ms 上限的 `ref_stream_`，上行读取麦克风后与 `ref_stream_` 交织喂入 `afe_handle->feed()`（无播音时参考通道补 `0`），再由 `ai_afe_fetch` 经 `fetch_with_delay(..., 50ms)` 取出干净音频上传。
- **ESP32-P4 关键内存与稳定性经验**：
  - **禁用 LP SRAM 混入堆**：必须配置 `CONFIG_ESP_SYSTEM_ALLOW_RTC_FAST_MEM_AS_HEAP=n`，否则 `esp-sr` 可能分到 `0x5010xxxx`（LP SRAM），触发 ESP32-P4 PIE 向量指令（`dl_esp32p4_sr_memcpy`）`Load access fault`。
  - **语音任务栈放 PSRAM 且安全退出**：`ai_afe_fetch` / `ai_uplink` / `ai_downlink` 使用 `tasks::CreateDetached(..., StackRegion::kPsram)`，`StopSession()` 必须等待任务全部退出后再调用 `DestroyAfe()`，避免内部 SRAM 不足或提前销毁崩溃。
  - **保证 `wss://` TLS 发送**：`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=4096` 配合关闭 `CONFIG_MBEDTLS_HARDWARE_AES` / `CONFIG_MBEDTLS_HARDWARE_GCM`（改走 PSRAM 软件 AES/GCM），防止 `esp-sr` 启用后 `esp-aes` 因内部 DMA 描述符空间不足而发送失败。
  - **避免双层回声消除**：板子麦 + 板子扬声器组合下，桌面端会跳过本地 WebRTC AEC3，仅由 P4 侧做一次 AEC，保证 100% 音量外放时仍可正常语音打断。
  - **解耦 `fetch()` 与 TLS WebSocket 发送**：`esp_https_server` 下的 `httpd_ws_send_frame_async()` 会同步执行 mbedTLS 加密与 TCP 发送，不能在 `RunAfeFetchLoop()` 里直接调用；必须经 PSRAM `uplink_stream_` 解耦给独立的 `ai_ws_send` 任务，并保持任务优先级 `ai_downlink (7) > afe_se / ai_afe_fetch (6) > ai_uplink (5) > ai_ws_send (4)` 与 `afe_ringbuf_size = 16`。
  - **防止 `StreamBuffer` 溢出导致 16-bit PCM 字节错位**：FreeRTOS `StreamBuffer(N)` 实际可用容量为 `N - 1`（奇数），溢出时部分写入会破坏偶数对齐并造成满量程雪花音。`OnAudioBinaryFrame()` 必须按偶数对齐且空间不足时整帧丢弃，禁止部分写入；同时将 `downlink_stream_` 扩至 96 KB，并在缓冲空时非阻塞补写 10 ms 静音帧避免 I2S DMA 欠载。
  - **绕开 `vStreamBufferDeleteWithCaps` 释放崩溃**：ESP-IDF v5.5.4 的 `vStreamBufferGenericDeleteWithCaps` 对 `StaticStreamBuffer_t` 误调用 `vSemaphoreDelete` 后再 `heap_caps_free`，退出会话时会触发 `tlsf_free: block already marked as free`。改用 `PsramStreamBuffer` 手动 `heap_caps_malloc` + `xStreamBufferCreateStatic` + `vStreamBufferDelete` + `heap_caps_free`。
  - **全双工互斥锁分离**：`t_display_p4/v2/audio.cpp` 的 `CodecWrite` 与 `CodecRead` 须使用独立互斥锁（仅配置/切模式时同时加锁），防止读写互相阻塞。

## 远程摄像头抓拍（`/api/v1/camera/snapshot`）

- **原生帧抓拍**：通过 `CameraProvider::GetCameraRawFrameInfo` / `CopyCameraRawFrame` 直接读取经 ISP 管线处理后的原生传感器图像（1280×720），由 `esp_new_jpeg` 在 PSRAM 编码返回，不走屏幕截屏，避免上下及边缘黑边。
- **共用 ISP 预热丢帧**：冷启动预览时由底层统一丢弃 `camera_utils::kWarmupFrameCount = 30` 帧预热帧（本地相机软件与远程抓拍共用），待 ISP 自动白平衡/曝光收敛后再输出；抓拍等待 `sequence >= 1`（轮询间隔 `20 ms`）。

## USB-NCM 有线连接与屏幕投屏

- T-Display-P4 V1 支持经 `USB1` 启动免驱 USB 2.0 高速 CDC-NCM 虚拟网卡（`10.18.46.1/24`，不广播默认网关与 DNS），与 Wi-Fi 共用同一套发现与加密 WebSocket 服务，并支持 10 秒内同应用 Wi-Fi ↔ USB 快速切换。
- 完整的投屏协议、零拷贝硬件直刷、双指反控、USB-NCM 内存约束及与文件管理 U 盘的 PHY 互斥规则见 [屏幕投屏与 USB-NCM 有线连接](screen-cast.md)。
