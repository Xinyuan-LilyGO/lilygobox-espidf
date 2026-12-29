<h1 align="center">lilygobox-espidf</h1>

## **English | [Chinese](./README_CN.md)**

[![Release](https://img.shields.io/github/v/release/Xinyuan-LilyGO/lilygobox-espidf?style=flat-square)](https://github.com/Xinyuan-LilyGO/lilygobox-espidf/releases)
[![License](https://img.shields.io/github/license/Xinyuan-LilyGO/lilygobox-espidf?style=flat-square)](./LICENSE)
[![ESP-IDF](https://img.shields.io/badge/ESP--IDF-v5.5.4%2B-ff6f00?style=flat-square)](https://github.com/espressif/esp-idf)

**lilygobox-espidf** is a standalone ESP-IDF application for LILYGO smart-display devices. It provides a touch-oriented LVGL interface and uses `lilygo_device_driver` to access the device hardware.

## Table of Contents

- [Supported Devices](#supported-devices)
- [Quick Start](#quick-start)
- [Documentation](#documentation)

## Supported Devices

| Board Name | Device | Main SoC | Wireless Co-processor | Status | Description |
| --- | --- | --- | --- | --- | --- |
| `t-display-p4-v1` | T-Display-P4 V1 | ESP32-P4 | ESP32-C6 | Supported | Default device for raw `idf.py` builds |
| `t-display-p4-v2` | T-Display-P4 V2 | ESP32-P4 | ESP32-C5 | Supported | Configured via `boards/t_display_p4_v2.defaults` |
| `t-display-p4-air` | T-Display-P4-Air | ESP32-P4 | ESP32-C5 | Supported | Independent Air hardware driver |
| `t-glasses-p4` | T-Glasses-P4 | ESP32-P4 | ESP32-C5 | Supported | Independent Glasses hardware driver (RGB888) |

T-Display-P4-Air and T-Display-P4 are different devices. Their hardware
drivers are kept in separate directories and must not be selected at the same
time: Air uses `main/hal/device/t_display_p4_air`, while the original board
continues to use `main/hal/device/t_display_p4`.

## Quick Start

This repository is distributed as a complete ESP-IDF application. Clone, build, and flash it directly rather than adding it to another project as a component.

### Requirement

- ESP-IDF v5.5.4 or later

### Clone the Application

```bash
git clone --recursive https://github.com/Xinyuan-LilyGO/lilygobox-espidf.git
```

If the repository has already been cloned without its submodules, run:

```bash
git submodule update --init --recursive
```

### Multi-Board Build (Recommended)

Open an **ESP-IDF terminal** in the project directory (or activate the ESP-IDF environment first, otherwise `build.py` cannot locate `idf.py` and the toolchain):

```bash
# Windows CMD
<IDF_PATH>\export.bat

# Windows PowerShell
<IDF_PATH>\export.ps1

# Linux / macOS
source <IDF_PATH>/export.sh
```

> In VS Code with the ESP-IDF extension, you can directly click **Open ESP-IDF Terminal**.

Use [build.py](./build.py) to build each board in its own fully isolated wrapper project (`builds/<board-name>/project/` and `builds/<board-name>/build/`, with separate `sdkconfig`, `dependencies.lock`, and `managed_components/`). You do not need to duplicate the repository or manually edit Kconfig macros in `menuconfig`, and boards can be switched—or even built in parallel across separate terminals—without losing caches:

```bash
# List supported boards and build cache status
python build.py list

# Build a board (t-display-p4-v1, t-display-p4-v2, t-display-p4-air, t-glasses-p4)
python build.py t-display-p4-v2

# Build, flash, and monitor
python build.py t-display-p4-v2 flash monitor -p COMx

# Build and emit a merged 0x0 firmware image in dist/
python build.py t-display-p4-air --merge

# Build and merge all boards
python build.py all --merge
```

Replace `COMx` with the serial port connected to the board. On Linux or macOS, use the corresponding device path, such as `/dev/ttyUSB0`.

For full usage, CLI overrides (`--channel`, `--camera`, `--version`), cache invalidation rules, and `.clangd` sync, see:

- [Multi-Board Isolated Build Guide (CN)](./docs/multi-board-build.md)
- [Board Configuration Directory (`boards/README.md`)](./boards/README.md)
- [Build and Flash Guide (CN)](./docs/build-and-flash.md)

### Manual `idf.py` Flow (Optional)

If you prefer calling `idf.py` directly for a single T-Display-P4 V1 workspace, run `idf.py set-target esp32p4`, optionally configure options in `idf.py menuconfig`, and run `idf.py build` / `idf.py -p COMx flash monitor`. Device-related options are under `lilygo_device_driver configuration`, and application log options are under `LilygoBox Configuration`.

Select the matching hardware version and wireless co-processor: T-Display-P4 V1 uses ESP32-C6, while T-Display-P4 V2, T-Display-P4-Air, and T-Glasses-P4 use ESP32-C5.

## Documentation

- [Multi-Board Isolated Build Guide (CN)](./docs/multi-board-build.md) — isolated per-board builds with `build.py`
- [Board Configurations (`boards/README.md`)](./boards/README.md) — `.defaults` layering and how to add a new board
- [Build and Flash Guide (CN)](./docs/build-and-flash.md) — environment requirements and flashing notes
- [Project Docs Index (`docs/README.md`)](./docs/README.md) — architecture, memory, power, and coding conventions
