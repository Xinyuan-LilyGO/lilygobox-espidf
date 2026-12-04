# 电源管理、关机与重启硬件约束

## 1. 严禁在软件中主动关闭 3.3V（只允许开机使能，关断交由电源芯片）

在 `T-Display-P4 V2`、`T-Display-P4-Air`、`T-Glasses-P4` 等板型上，外部 3.3V 电源轨同时为 AXP517 / BQ25896 的 I2C 上拉电阻及同总线其他外设供电：

- 若在软件中主动调用 `Set3v3PowerEnabled(false)` 关闭 3.3V，板载电容与外设可能残留约 1V+ 电压，无法瞬间跌到 0V。
- 掉电不完全的同总线 I2C 从设备会拉死 SDA/SCL，导致后续找不到 PMIC 地址甚至设备永久锁死（只能物理断开电池恢复）。
- **强制规则**：
  1. 软件侧**只允许在开机 `InitPower()` 中打开 3.3V（`Set3v3PowerEnabled(true)`），严禁在关机、深睡眠或重启流程中调用 `Set3v3PowerEnabled(false)` 关闭 3.3V**。
  2. 整板 3.3V 的彻底断电统一由电源芯片（AXP517 运输模式 / BQ25896 `EnterShipMode`）从主供电端切断到 0V。

## 2. 关机与重启标准流程

- **正常关机（`Application::PowerOffDevice`）**：
  - `T-Display-P4 V2` / `T-Display-P4-Air`：先 `PrepareDriversForPowerOff()` 停止外设，恢复最小 PMIC 通信检查 VBUS。若插着 USB，显示 5 秒关机充电页后再次确认 VBUS 并进入 5 秒周期深睡眠；拔掉 USB 后唤醒进入 `PreparePowerOffShippingMode()` 写入运输模式彻底断电到 0V。若纯电池关机，直接下发 `SetShippingModeEnable(true)` 并以深睡眠兜底。
  - `T-Glasses-P4`：与 V2 / Air 相同，插着 USB 关机时进入 5 秒周期深睡眠由 BQ25896 独立管理充电；拔掉 USB 后唤醒（或纯电池关机）直接执行 `EnterShipMode(BatfetTurnOffDelay::kImmediate)` 切断 `BATFET` 到 0V，后续可通过电源键（接 `QON`）或重新插入 USB 唤醒开机。
- **初始化失败关机（`Application::ShutdownOnInitFailure`）**：
  - 先通过 `screen->EnterDeviceSleep(false)` 熄屏，再调用 `CutBatteryPowerForShutdown()`。
  - 纯电池供电时直接断开 `BATFET` / 进入运输模式（`T-Glasses-P4` 执行 `EnterShipMode(BatfetTurnOffDelay::kImmediate)`），整板掉电到 0V。
  - 若此时仍插着 USB，轮询等待拔除 USB；拔掉 USB 后立即在无 VBUS 状态下再次下发断开命令，避免在带 VBUS 时写入运输模式导致拔掉 USB 后 `BAT` 仍连通 `SYS`。只有仍未掉电时才在最后兜底执行 `PrepareForSystemRestart()` 并进入深睡眠。
- **系统重启（`Application::RestartDevice`）**：
  - 全板型统一保持 3.3V 持续供电，先熄屏、暂停 LVGL 与 Wi-Fi 自动重连并刷出日志，随后直接执行 `esp_restart()` 软件复位。
