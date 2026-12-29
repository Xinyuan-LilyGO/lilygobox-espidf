<h1 align="center">lilygobox-espidf</h1>

## **[英文](./README.md) | 中文**

[![Release](https://img.shields.io/github/v/release/Xinyuan-LilyGO/lilygobox-espidf?style=flat-square)](https://github.com/Xinyuan-LilyGO/lilygobox-espidf/releases)
[![License](https://img.shields.io/github/license/Xinyuan-LilyGO/lilygobox-espidf?style=flat-square)](./LICENSE)
[![ESP-IDF](https://img.shields.io/badge/ESP--IDF-v5.5.4%2B-ff6f00?style=flat-square)](https://github.com/espressif/esp-idf)

**lilygobox-espidf** 是一个面向 LILYGO 智能显示设备的独立 ESP-IDF 应用。它提供适合触控操作的 LVGL 界面，并通过 `lilygo_device_driver` 访问设备硬件。

## 目录

- [支持的设备](#支持的设备)
- [快速开始](#快速开始)
- [相关文档](#相关文档)

## 支持的设备

| 板卡名称 | 设备 | 主控 | 无线协处理器 | 状态 | 说明 |
| --- | --- | --- | --- | --- | --- |
| `t-display-p4-v1` | T-Display-P4 V1 | ESP32-P4 | ESP32-C6 | 支持 | 裸 `idf.py` 构建时的默认设备 |
| `t-display-p4-v2` | T-Display-P4 V2 | ESP32-P4 | ESP32-C5 | 支持 | 通过 `boards/t_display_p4_v2.defaults` 配置 |
| `t-display-p4-air` | T-Display-P4-Air | ESP32-P4 | ESP32-C5 | 支持 | 独立的 Air 硬件驱动 |
| `t-glasses-p4` | T-Glasses-P4 | ESP32-P4 | ESP32-C5 | 支持 | 独立的 Glasses 硬件驱动（RGB888） |

T-Display-P4-Air 与 T-Display-P4 是两个不同的设备。两者的硬件驱动分别
放在独立目录中，不应同时选中：Air 使用
`main/hal/device/t_display_p4_air`，原版继续使用
`main/hal/device/t_display_p4`。

## 快速开始

本仓库以完整 ESP-IDF 应用的形式发布，请直接克隆、编译并烧录，无需把它作为 component 添加到其他工程。

### 环境要求

- ESP-IDF v5.5.4 或更高版本

### 克隆应用

```bash
git clone --recursive https://github.com/Xinyuan-LilyGO/lilygobox-espidf.git
```

如果克隆仓库时没有初始化子模块，请执行：

```bash
git submodule update --init --recursive
```

### 多板卡一行命令编译（推荐）

请先在项目目录中打开 **ESP-IDF 终端**（如果在普通终端中运行，需先执行对应脚本激活环境，否则会提示 `Unable to locate idf.py`）：

```bash
# Windows CMD
<IDF_PATH>\export.bat

# Windows PowerShell
<IDF_PATH>\export.ps1

# Linux / macOS
source <IDF_PATH>/export.sh
```

> 使用 VS Code + ESP-IDF 插件时，也可以直接点击底部状态栏的 **Open ESP-IDF Terminal**。

使用根目录的 [build.py](./build.py) 为每块板卡创建完全独立的包装工程目录（`builds/<board-name>/project/` 与 `builds/<board-name>/build/`，各自隔离 `sdkconfig`、`dependencies.lock` 与 `managed_components/`）。无需复制多份工程目录，也无需手动进入 `menuconfig` 修改宏定义，切换板卡或多终端并行编译都不会互相覆盖缓存：

```bash
# 查看支持的板卡与构建缓存状态
python build.py list

# 编译指定板卡（t-display-p4-v1、t-display-p4-v2、t-display-p4-air、t-glasses-p4）
python build.py t-display-p4-v2

# 编译、烧录并监视串口
python build.py t-display-p4-v2 flash monitor -p COMx

# 编译并在 dist/ 输出合并后的 0x0 固件
python build.py t-display-p4-air --merge

# 一键批量编译并打包全部板卡
python build.py all --merge
```

请把 `COMx` 替换为开发板对应的串口。在 Linux 或 macOS 上，请使用相应的设备路径，例如 `/dev/ttyUSB0`。

完整的命令参数、临时覆盖（`--channel`、`--camera`、`--version`）、缓存自动失效机制与 `.clangd` 同步说明，请参阅：

- [多板卡独立编译指南](./docs/multi-board-build.md)
- [板卡配置目录说明（`boards/README.md`）](./boards/README.md)
- [编译与烧录](./docs/build-and-flash.md)

### 手动 `idf.py` 流程（可选）

如果只编译默认的 T-Display-P4 V1，也可以直接执行 `idf.py set-target esp32p4`，按需运行 `idf.py menuconfig` 检查 `lilygo_device_driver configuration` 与 `LilygoBox Configuration`，再执行 `idf.py build` 与 `idf.py -p COMx flash monitor`。

选择硬件时需确保 ESP-Hosted 无线协处理器目标与板卡一致：T-Display-P4 V1 对应 ESP32-C6；T-Display-P4 V2、T-Display-P4-Air 和 T-Glasses-P4 对应 ESP32-C5。

## 相关文档

- [多板卡独立编译指南](./docs/multi-board-build.md)：`build.py` 独立编译空间、切换板卡与发版打包教程
- [板卡配置说明（`boards/README.md`）](./boards/README.md)：`.defaults` 分层配置与新增板卡步骤
- [编译与烧录](./docs/build-and-flash.md)：环境依赖、分区布局与常见问题
- [项目文档索引（`docs/README.md`）](./docs/README.md)：架构、内存、电源及开发规范
