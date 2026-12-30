# `boards/` 板卡配置目录

本目录集中管理 `lilygobox-espidf` 所有支持板卡的声明式配置，配合仓库根目录的 [build.py](../build.py) 实现**单份源码 + 多板卡独立编译空间 + 零手动改宏**。

完整使用教程请参阅：[多板卡独立编译指南](../docs/multi-board-build.md)。

## 文件清单

| 文件 | 板卡名称 (`BOARD`) | 主控 | 无线协处理器 | 说明 |
| --- | --- | --- | --- | --- |
| `boards.json` | — | — | — | 板卡注册表（板卡全名、别名、目标芯片、配置叠加链） |
| `t_display_p4_v1.defaults` | `t-display-p4-v1` | ESP32-P4 (`v1.x`) | ESP32-C6 | T-Display-P4 V1，RGB565，旧分区表 `partitions_esp32p4.csv` |
| `t_display_p4_v2.defaults` | `t-display-p4-v2` | ESP32-P4 (`v1.x`) | ESP32-C5 | T-Display-P4 V2，RGB565，新分区表 `partitions_esp32p4_v2.csv` |
| `t_display_p4_air.defaults` | `t-display-p4-air` | ESP32-P4 (`v3.1+`) | ESP32-C5 | T-Display-P4-Air，RGB565，新分区表 `partitions_esp32p4_v2.csv` |
| `t_glasses_p4.defaults` | `t-glasses-p4` | ESP32-P4 (`v3.1+`) | ESP32-C5 | T-Glasses-P4，RGB888，新分区表 `partitions_esp32p4_v2.csv` |

## 配置叠加顺序

`build.py` 会按从低到高的优先级，通过 `-D SDKCONFIG_DEFAULTS="..."` 自动拼接以下文件（后者覆盖前者）：

1. `sdkconfig.defaults`（所有板卡公共配置）
2. `sdkconfig.defaults.<target>`（芯片级公共配置，如 `sdkconfig.defaults.esp32p4`）
3. `boards/<board>.defaults`（本目录中的板级差异配置）
4. `builds/<name>/project/sdkconfig.override`（仅在命令行传入 `--channel`、`--camera` 等临时覆盖参数时自动生成）

> 注意：板级 `.defaults` 文件**只放与该板卡强相关的差异项**（设备选择、硬件版本、屏幕像素格式、ESP-Hosted 协处理器型号等），通用配置请放到仓库根目录的 `sdkconfig.defaults` 或芯片级 `sdkconfig.defaults.<target>` 中。

`build.py` 每次运行前都会校验上述配置链的 SHA256 哈希；只要任意 `.defaults` 文件内容发生变化，脚本会自动删除 `builds/<name>/project/sdkconfig` 触发配置重新生成，同时保留该板卡已有的 `build/` 编译缓存。

此外，由于 `libraries/lilygo_device_driver/idf_component.yml` 使用了 `$CONFIG{...}` 条件依赖（例如 `espressif/esp_codec_dev` 与 `lewisxhe/sensorlib` 在不同板卡间并不相同），`build.py` 为每块板卡在 `builds/<name>/project/` 下生成独立包装工程目录，原生隔离各自的 `dependencies.lock` 与 `managed_components/`，无需目录联接，且支持多终端并行编译。

## `boards.json` 字段说明

```json
{
  "t-display-p4-v2": {
    "target": "esp32p4",
    "defaults": [
      "sdkconfig.defaults",
      "sdkconfig.defaults.esp32p4",
      "boards/t_display_p4_v2.defaults"
    ],
    "aliases": ["t_display_p4_v2"],
    "description": "T-Display-P4 V2 (ESP32-P4 + ESP32-C5)"
  }
}
```

- 顶层键名（如 `t-display-p4-v2`）：板卡全名，同时用作命令行参数、独立构建目录名（`builds/<name>/`）与合并固件名（`dist/[<name>]_firmware_<时间>.bin`）。
- `name`（可选）：仅当构建目录/固件名需要与顶层键名不同时指定，默认等于顶层键名。
- `target`：ESP-IDF 目标芯片（如 `esp32p4`）。
- `defaults`：按优先级排列的默认配置文件路径（相对于仓库根目录）。
- `aliases`：可选别名列表，方便通过不同习惯名称调用。
- `description`：在 `python build.py list` 和构建标题中显示的板卡说明。

## 如何新增一块板卡

1. 确认 `main/hal/device/`、`main/CMakeLists.txt` 与 `main/hal/device_provider_factory.cpp` 已完成该板卡的驱动和宏适配。
2. 在本目录新建 `<board>.defaults`，仅写入该板卡的设备宏、版本号、协处理器目标及必要的板级差异项。
3. 在 `boards.json` 中新增对应的板卡条目。
4. 运行以下命令检查解析结果并执行首次编译验证：

   ```bash
   python build.py list
   python build.py <board-name> --dry-run
   python build.py <board-name>
   ```
5. 同步更新 [README.md](../README.md)、[README_CN.md](../README_CN.md) 和 [多板卡独立编译指南](../docs/multi-board-build.md) 中的设备列表。
