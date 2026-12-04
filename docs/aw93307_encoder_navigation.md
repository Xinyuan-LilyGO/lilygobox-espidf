# AW93307 编码器导航

`T-Glasses-P4` 通过设备上下文提供可选的 `EncoderProvider`。`T-Display-P4 v1/v2` 与 `T-Display-P4-Air` 保留为空指针并沿用原有的触摸指针与键盘路径。触摸仍留在既有 `ScreenProvider` 接口上：`TouchProvider()` 默认返回 `this`，`T-Glasses-P4` 显式返回 `nullptr`。

眼镜侧在 LVGL 启动前完成 AW93307 校准。四通道滑条使用驱动消抖加权后的 `0~100` 位置。每次重新接触都会记录新锚点，每产生 `12` 个百分点的位移输出一次 `-1 / +1` 步进，不输出指针坐标、不触发长按连发，也不累积队列。通道 0 按键手势的完整事件用于单击（确认）和双击（返回），忽略滑条按键手势与原始接近状态。

LVGL 线程桥接为每次单击发送一对完整的按下/释放事件；短按确认在释放处理后也会退出原生可编辑控件。双击会先退出编辑态（包括收起已展开的下拉框），再将返回操作路由到前台作用域注册的返回回调或 `UiManager` 的视图回退逻辑。系统输入阻塞会取消未完成的点击与排队返回；外设读取随显示刷新同步暂停，并在恢复后丢弃首帧采样。

导航作用域使用 LVGL 对象标志位并遵循可见对象树与层级顺序。注册了返回处理器的对象会自动成为作用域；`UiManager` 也会标记 Launcher、活动应用与启动遮罩，欢迎页和锁屏页各自标记自身根节点。受管编码器焦点组仅在作用域或可聚焦控件变化时重建，隐藏/禁用控件及纯指针拖拽手柄会被排除，对象销毁时自动从组中移除。聚焦时自动递归滚动到可视区域并绘制高对比白/深色内嵌焦点框，进入编辑态时变为黄色。上述样式仅在启用编码器时应用。

眼镜端 Launcher 在 `640x400` 横屏下使用可滚动的四列网格（合并主页与 Dock 入口），旋转为 `400x640` 时切换为两列；显示板继续保留原有时钟/网格/Dock 布局。紧凑横屏欢迎页与眼镜锁屏页为操作控件预留空间，解锁通过原子请求投递给应用工作线程，避免在输入回调中递归执行硬件操作或 LVGL 加锁。GPS、NFC、键盘扩展入口按 Provider 可用性过滤：保留设置中的键盘与 CIT 中的 NFC/键盘过滤，并在 CIT 中补充对缺失 GPS 的过滤。

## 本次涉及文件

下列路径均相对于仓库根目录（部分板级文件与 `application.cpp`/工厂代码此前已有改动，均已完整保留）：

| 模块 | 文件路径 |
| --- | --- |
| 应用入口 | `main/app/application.cpp` |
| Provider 接线 | `main/hal/device_provider_factory.h`、`main/hal/device_provider_factory.cpp`、`main/hal/providers/providers.h`、`main/hal/providers/screen_provider.h` |
| 编码器抽象 | `main/hal/providers/encoder_provider.h`、`main/hal/providers/relative_encoder.h` |
| 眼镜设备层 | `main/hal/device/t_glasses_p4/device.h`、`main/hal/device/t_glasses_p4/device.cpp`、`main/hal/device/t_glasses_p4/encoder.cpp` |
| LVGL 端口与桥接 | `main/hal/lvgl_port.h`、`main/hal/lvgl_port.cpp`、`main/hal/encoder_input.h`、`main/hal/encoder_input.cpp` |
| UI 输入控制 | `main/ui/input/encoder_navigation.h`、`main/ui/input/encoder_navigation.cpp`、`main/ui/input/back_navigation_controller.h`、`main/ui/input/back_navigation_controller.cpp`、`main/ui/input/edge_swipe_indicator.cpp`、`main/ui/input/press_cancel.cpp` |
| 焦点框主题 | `main/ui/theme/encoder_focus_style.h`、`main/ui/theme/encoder_focus_style.cpp` |
| 核心 UI 视图 | `main/ui/ui_manager.h`、`main/ui/ui_manager.cpp`、`main/ui/views/lock_screen_view.h`、`main/ui/views/lock_screen_view.cpp`、`main/ui/views/first_boot_welcome_view.cpp`、`main/ui/views/settings_view.cpp`、`main/ui/views/settings/settings_connections_view.cpp`、`main/ui/views/cit_view.cpp` |
| 主机与跨板卡测试 | `tools/tests/encoder_navigation/CMakeLists.txt`、`tools/tests/encoder_navigation/lv_conf.h`、`tools/tests/encoder_navigation/encoder_navigation_tests.cpp`、`tools/tests/encoder_navigation/test_assets.cpp`、`tools/tests/encoder_navigation/check_boards.py`、`tools/tests/encoder_navigation/README.md` |
| 文档 | `docs/aw93307_encoder_navigation.md` |

电源菜单原有的返回注册已使其自动成为编码器作用域，两个原生按钮无需修改 `power_menu_view.cpp`。现有 `CMakeLists.txt` 的目录发现机制会自动纳入新增的公共及板级 `.cpp` 文件；`T-Display-P4` 与 `Air` 的既有设备实现文件未作任何改动。

## 应用页面适配

Agent、Camera、Music、Radio、Files 和 Compass 共用同一个受管焦点组。`RegisterEncoderNavigationScope(root)` 用于标记独立应用根节点；既有返回注册自动标记抽屉与子页面。不要自行新建 `lv_group` 或手动搬移原生控件分组，成员与焦点样式统一由 `EncoderNavigation::Sync` 管理。

`RegisterEncoderNavigationControl(control)` 通过 `LV_OBJ_FLAG_USER_4` 预留显式聚焦目标，使父级可点击控件（如音乐迷你播放器与共享键盘）在包含子控件时仍可被聚焦，也允许聚焦仅用于浏览文件名称/大小的文件行；隐藏与禁用控件始终被排除。

`CreateEncoderNavigationScrollArea(parent)` 创建带 `LV_OBJ_FLAG_SCROLL_WITH_ARROW` 且显式注册焦点的原生可滚动区域。Agent 字幕/历史区、Radio 历史区与 Compass 详情区仅在存在编码器分组时启用该能力：确认进入滚动、滑条上下滚动、再次确认或双击返回退出编辑态。

`main/ui/views/app_view_layout.h` 仅对 `T-Glasses-P4` 在 `640x400` 或 `400x640` 下启用紧凑布局，`T-Display-P4 v1/v2` 与 `Air` 保持原有触屏几何布局。

| 页面 | 适配说明 |
| --- | --- |
| Agent | 横竖双向紧凑输入栏、可滚动字幕/历史、麦克风/发送/输入框聚焦、键盘弹出时动态调整历史高度及编码器返回优先收起键盘。 |
| Camera | 顶部状态栏下方按比例自适应预览、完整显示错误与重试按钮、异步关闭预览时暂停刷新（本页无单独拍照按钮）。 |
| Music | 紧凑曲库头部与独立封面/进度/控制区布局、竖屏精简播控按钮、迷你播放器父级可聚焦、原生编码器进度调节（编辑时暂停位置刷新）。 |
| Radio | 紧凑列表/聊天/设置头部与操作区、可滚动历史、表单字段/选项/开关/发送按钮聚焦、横向标签滚动、键盘优先返回（键盘打开时保持正向视口）。 |
| Files | 紧凑头部/面包屑/列表布局、文件与文件夹行均可聚焦、保留目录优先返回及文件夹确认、紧凑扫描与空状态提示。 |
| Compass | 横竖双向紧凑表盘与读数布局、详情区编码器滚动、指南针/水平仪标签与抽屉校准按钮聚焦，隐藏眼镜端不存在的 GPS 卡片。 |

共享文本输入框区分编码器激活与指针命中测试，在原生文本框进入编辑态时弹出共享键盘，键盘按键与语言/收起按钮均可框选聚焦。

## 验证情况

- `python tools/tests/encoder_navigation/check_boards.py glasses p4v1 p4v2 air`：全部翻译单元编译语法检查通过（覆盖 `glasses`、`p4v1`、`p4v2`、`air` 四套配置及全量 `t_glasses_p4` HAL 源文件）。
- 主机 CMake/MSVC 构建与 `ctest --test-dir build/encoder_host_tests --output-on-failure`：使用真实 LVGL 验证滑条步进、单击/双击、编辑态、只读滚动、父子控件动作、共享键盘输入及 `640x400`/`400x640`/`568x1232`/`1232x568` 多分辨率视图。
- `git diff --check`：通过。

注：上述主机与语法校验未覆盖物理眼镜屏幕光学效果、AW93307 实机电容灵敏度/方向及传感器上机表现，需在 `T-Glasses-P4` 实机烧录后进一步确认。
