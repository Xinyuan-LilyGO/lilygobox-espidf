# 多板卡独立编译指南

本仓库通过根目录的 [build.py](../build.py) 与 [boards/](../boards/README.md) 配置目录，支持在**同一份源码仓库**中维护多块开发板：

- 无需为每块板子复制一份工程目录（告别 `lilygobox-espidf-air`、`lilygobox-espidf-p4v1`、`lilygobox-espidf-p4v2` 多份副本）。
- 无需手动运行 `idf.py menuconfig` 切换设备宏、硬件版本或 ESP-Hosted 协处理器型号（C6 / C5）。
- 每块板卡拥有完全独立的包装工程目录（`sdkconfig`、`dependencies.lock`、`managed_components/`、`build/` 全隔离），**切换板卡不会丢失缓存，无需软链/联接，也支持多终端同时并行编译**。

## 目录结构

```text
lilygobox-espidf/
├── build.py                          # 统一多板卡编译/烧录/合包入口脚本
├── espidf_merge_firmware.py          # 0x0 合并固件脚本（build.py --merge 自动调用）
├── boards/                           # 板卡配置集中管理（纳入 Git，详见 boards/README.md）
│   ├── boards.json                   # 板卡注册表
│   ├── t_display_p4_v1.defaults      # T-Display-P4 V1 差异配置
│   ├── t_display_p4_v2.defaults      # T-Display-P4 V2 差异配置
│   ├── t_display_p4_air.defaults     # T-Display-P4-Air 差异配置
│   └── t_glasses_p4.defaults         # T-Glasses-P4 差异配置
├── builds/                           # 各板卡独立编译空间（已加入 .gitignore）
│   ├── t-display-p4-v1/
│   │   ├── project/                  # 自动生成的极简 PROJECT_DIR（CMakeLists.txt、分区表、sdkconfig、dependencies.lock、managed_components）
│   │   └── build/                    # 该板卡独立的构建产物与 Ninja 缓存
│   ├── t-display-p4-v2/
│   ├── t-display-p4-air/
│   └── t-glasses-p4/
├── dist/                             # --merge 生成的合并固件输出目录（已加入 .gitignore）
├── sdkconfig.defaults                # 所有板卡公共默认配置
└── sdkconfig.defaults.esp32p4        # ESP32-P4 芯片级公共默认配置
```

## 工作原理

`build.py` 会为每块板卡在 `builds/<board-name>/project/` 下自动生成一个极简的 ESP-IDF 包装工程目录，再在该目录中调用 `idf.py`：

```bash
# cwd: builds/<board-name>/project/
idf.py \
  -B builds/<board-name>/build \
  -D IDF_TARGET=<target> \
  -D SDKCONFIG=builds/<board-name>/project/sdkconfig \
  -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.esp32p4;boards/<board>.defaults" \
  <actions...>
```

- `builds/<board-name>/project/CMakeLists.txt`：仅通过 `EXTRA_COMPONENT_DIRS` 指向仓库根目录的 `main/`（`main/idf_component.yml` 中的 `../libraries/...` 相对于 `main/` 解析，不受包装目录影响）；版本号 `PROJECT_VER` 与工程名自动从根目录 `CMakeLists.txt` 读取，并追加 `-fmacro-prefix-map=<仓库根目录>=.` 以避免 `__FILE__`/断言字符串保留绝对路径导致固件体积膨胀。
- `partitions*.csv`：仅在内容变化时自动同步到 `project/`，保持自定义分区表可用且不触发无意义重编。
- `sdkconfig`、`dependencies.lock` 与 `managed_components/`：全部由 ESP-IDF 原生生成在各自的 `project/` 目录内——**无需 NTFS Junction/symlink，也不再触碰仓库根目录的 `managed_components/` 或 `dependencies.lock`**。
- 环境变量隔离：`build.py` 调用 `idf.py` 时会自动将子进程的 `IDF_TARGET` 覆盖为当前板卡的 `target`（并清理可能残留的 `SDKCONFIG`、`SDKCONFIG_DEFAULTS`），即使 ESP-IDF 终端默认是 `IDF_TARGET=esp32` 也无需手动切换芯片。
- 真正支持并发：多终端同时编译不同板卡时，没有任何共享写入路径，互不干扰（单机上 `python build.py all --merge` 仍默认顺序执行，因为单板 Ninja 已默认跑满多核 CPU）。

## 切换板卡会丢失旧编译缓存吗？

**不会。**

例如按以下顺序操作：

1. `python build.py t-display-p4-air`：所有产物写入 `builds/t-display-p4-air/`。
2. `python build.py t-display-p4-v2`：所有产物写入 `builds/t-display-p4-v2/`，不会触碰 `t-display-p4-air` 的目录。
3. 再次执行 `python build.py t-display-p4-air`：直接复用 `builds/t-display-p4-air/` 下的 `project/` 与 `build/` 缓存：
   - 代码未改动时，几秒内完成检查。
   - 只修改了部分 `.cpp` 时，只增量重编受影响文件并重新链接。

## 快速开始

在已激活 ESP-IDF v5.5.4+ 环境的终端中执行以下任一命令（Windows / Linux / macOS 通用）：

### 查看支持的板卡与缓存状态

```bash
python build.py list
```

输出会显示板卡全名（`BOARD`）、目标芯片（`TARGET`）、是否已有构建缓存（`CACHE`）、别名及叠加的 `.defaults` 文件。

### 编译单个板卡

```bash
python build.py t-display-p4-v1
python build.py t-display-p4-v2
python build.py t-display-p4-air
python build.py t-glasses-p4
```

也支持下划线形式的别名（如 `python build.py t_display_p4_air`）。

### 编译、烧录并打开串口监视

```bash
python build.py t-display-p4-v2 flash monitor -p COM16
```

Linux / macOS 请将 `COM16` 替换为实际串口路径（如 `/dev/ttyUSB0`）。

### 编译并生成 0x0 合并固件

```bash
python build.py t-display-p4-air --merge
```

`build.py` 会自动调用现有的 [espidf_merge_firmware.py](../espidf_merge_firmware.py)，将合并后的固件输出到：

```text
dist/[t-display-p4-air]_firmware_<YYYYmmddHHMM>.bin
```

### 一键批量编译并打包全部板卡（发版）

```bash
python build.py all --merge
```

执行结束后会打印每块板卡的 `PASS`/`FAIL` 状态、耗时及合并固件路径。

## 常用选项与进阶用法

### 临时覆盖配置（不修改仓库文件）

通过命令行参数生成的临时配置会写入 `builds/<board-name>/project/sdkconfig.override` 并追加到配置链末尾，不污染源码仓库：

```bash
# 临时切换发布通道、摄像头传感器、日志等级、屏幕色彩格式或版本号
python build.py t-display-p4-v2 --channel beta --camera sc2336 --log-level debug --version 1.2.5-beta.1

# 仅切换屏幕色彩格式
python build.py t-display-p4-air --screen-format rgb888
```

当下次不再传这些参数时，脚本会自动检测到配置链哈希变化，重新生成干净的 `sdkconfig` 并移除 `sdkconfig.override`（同时保留 `.o` 编译缓存）。

### 针对某块板卡打开 `menuconfig`

```bash
python build.py t-display-p4-v2 menuconfig
```

修改只会写入 `builds/t-display-p4-v2/project/sdkconfig`，不会影响其他板卡。之后继续运行 `python build.py t-display-p4-v2` 时，只要 `.defaults` 文件未改变，脚本会保留你的 `menuconfig` 修改。若希望在 `.defaults` 改动后仍强行保留手动修改，可附加 `--keep-sdkconfig`。

### 清理单个板卡的编译空间

```bash
# 常规 clean（保留 CMake 缓存与 sdkconfig）
python build.py t-display-p4-air clean

# 彻底删除该板卡的构建目录（不影响其他板卡）
python build.py t-display-p4-air fullclean

# 彻底清理后重新编译
python build.py t-display-p4-air fullclean build
```

### 其他常用参数

| 参数 | 说明 |
| --- | --- |
| `--dry-run` | 仅打印解析后的配置链、缓存状态和实际执行的命令，不真正编译（可在未激活 ESP-IDF 的终端中检查） |
| `--force-sdkconfig` | 强制删除该板卡的 `sdkconfig` 并按 `.defaults` 重新生成（保留 `.o` 缓存） |
| `--keep-sdkconfig` | 即使 `.defaults` 文件变更，也不自动删除该板卡现有的 `sdkconfig` |
| `--no-fill` | 与 `--merge` 联用，不对合并固件进行 Flash 大小填充 |
| `--no-clangd` | 禁止自动更新根目录 `.clangd` |
| `--build-root <dir>` | 自定义独立构建根目录（默认 `builds/`） |
| `--dist-dir <dir>` | 自定义合并固件输出目录（默认 `dist/`） |
| `--idf-py <path>` | 手动指定 `idf.py` 路径（未激活 ESP-IDF 环境时使用） |
| `-- <args...>` | 将 `--` 之后的额外参数原样透传给 `idf.py` |

## 配置变更自动刷新机制（`.defaults.sha256`）

为了避免 ESP-IDF 常见的「修改了 `sdkconfig.defaults` 但旧 `sdkconfig` 未生效」问题，`build.py` 会在每次成功执行后将当前配置链（目标芯片 + 所有 `.defaults` 文件内容 + 临时覆盖项）的 SHA256 写入 `builds/<board-name>/.defaults.sha256`。

- 下次运行时若哈希一致：直接增量编译，不触碰 `sdkconfig`。
- 下次运行时若哈希变化：自动删除 `builds/<board-name>/project/sdkconfig` 和 `sdkconfig.old` 让 CMake 重新生成配置，同时保留 `build/` 中的 `.o` 文件以尽量减少重编耗时。

## VS Code / `.clangd` 自动同步

执行单板卡的 `build` / `reconfigure` / `menuconfig` 成功后，`build.py` 会自动更新根目录 `.clangd`（该文件已在 `.gitignore` 中忽略）：

```yaml
CompileFlags:
    Remove: [-f*, -m*]
    CompilationDatabase: builds/<board-name>/build
```

这样在 VS Code 中查看代码时，clangd 的宏高亮、条件编译分支（如 `t_display_p4_air`、`v1`/`v2`、`t_glasses_p4`）和代码跳转会自动切换到你最近编译的那块板卡。如需关闭该行为（例如多终端并行编译时），可传 `--no-clangd`。

> 若你的本地 `.vscode/settings.json` 中手动配置了 `--compile-commands-dir=.../build`，建议移除该行以让 clangd 直接读取 `.clangd` 中的 `CompilationDatabase`。

## 从旧的多份工程目录迁移

如果你此前复制了多份目录，或根目录残留了旧的 `build/`、`sdkconfig`、`dependencies.lock` 和 `managed_components/`：

1. **无需提前清理或重命名任何目录**，直接运行 `python build.py <board>` 即可；`build.py` 在 `builds/<board-name>/project/` 内完全隔离运行，不会读取或改动根目录的旧文件。
2. 确认新流程正常后，可自行删除根目录旧的 `build/`、`sdkconfig`、`sdkconfig.old`、`dependencies.lock` 和 `managed_components/`（以及旧的副本目录），释放磁盘空间。

## 新增板卡

详见 [boards/README.md](../boards/README.md#如何新增一块板卡)。

## GitHub Actions 云端并行编译与草稿发版

仓库已提供 [.github/workflows/build.yml](../.github/workflows/build.yml)，直接复用 `build.py` 与 `boards/boards.json`：

- **打版本 Tag（`v*`）触发**：自动在 `espressif/idf:v5.5.4` 容器中并行编译 `boards/boards.json` 里的全部板卡，同时导出 `0x0` 合并固件、未合并 OTA 主固件（按 [ota_release](../ota_release/README_CN.md) 命名规则，如 `lilygobox-t-display-p4-v2.0-esp32p4-v1.0-v<版本>.bin`）及 `SHA256SUMS.txt`，筛选上一个 tag 之后的 `feat` / `fix` 提交记录作为参考清单，创建 **Draft 草稿 Release**（需你在 GitHub 网页整理说明后手动点击 **Publish release**）。
- **手动触发（`workflow_dispatch`）**：在 GitHub 网页 **Actions → Build & Release Firmware → Run workflow** 中选择板卡（单个或 `all`）、`channel` 与可选版本号，产物上传到 **Actions Artifacts**（保留 30 天，不创建 Release）。

> 首次使用请确认 GitHub 仓库 `Settings → Actions → General → Workflow permissions` 已设为 **Read and write permissions**，以便自动创建 Draft Release 并上传附件。

## 常见问题

### 提示 `Unable to locate idf.py`

请在已激活 ESP-IDF 环境的终端中运行（或在普通终端先执行激活脚本），不要仅在普通终端中传 `--idf-py`（否则仍缺少工具链与 ESP-IDF Python 虚拟环境）：

```bash
# Windows CMD（将 <IDF_PATH> 替换为你的 ESP-IDF 安装目录，如 C:\esp\v5.5.4\esp-idf）
<IDF_PATH>\export.bat

# Windows PowerShell
<IDF_PATH>\export.ps1

# Linux / macOS
source <IDF_PATH>/export.sh
```

也可直接从开始菜单打开 ESP-IDF 终端，或在 VS Code 中点击 **Open ESP-IDF Terminal**。

### 提示无线初始化失败或编译报 `#error` 协处理器不匹配

`main/hal/device_provider_factory.cpp` 会校验设备与 ESP-Hosted 协处理器型号是否匹配：

- T-Display-P4 V1 → ESP32-C6
- T-Display-P4 V2 → ESP32-C5
- T-Display-P4-Air → ESP32-C5
- T-Glasses-P4 → ESP32-C5

使用 `python build.py <board>` 会自动选中正确的组合；如果曾通过 `menuconfig` 手动改乱，请执行 `python build.py <board> --force-sdkconfig` 恢复。

### 为什么不建议直接执行裸 `idf.py build`？

裸 `idf.py build` 会把产物和 `sdkconfig` 写到根目录 `build/` 和 `sdkconfig`，且容易与多板卡配置混淆。若确实需要单独使用裸 `idf.py build`，仓库默认仍兼容 T-Display-P4 V1（依赖 Kconfig 默认值）。
