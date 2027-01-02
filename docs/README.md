# 项目文档

- [多板卡独立编译指南](multi-board-build.md)：使用 `build.py` 与 `boards/` 实现单仓库多板卡独立编译、烧录与合包。
- [编译与烧录](build-and-flash.md)：环境要求、硬件选项、分区布局与常见检查。
- [板卡配置目录说明](../boards/README.md)：`.defaults` 分层配置、`boards.json` 字段与新增板卡步骤。
- [代码注释规范](comments.md)：文件头、接口注释与错误日志规范。
- [提交信息规范](commit-messages.md)：英文提交标题、变更列表格式，以及提交类型与自动发布说明的对应关系。
- [内存分配管理](memory-management.md)：PSRAM 分配、任务栈限制、失败处理和统一回收约定。
- [电源管理、关机与重启](power-management.md)：3.3V 上拉残压约束、I2C 防锁死规则及关机/重启标准流程。
- [应用连接](device-connection.md)：BLE 配网、局域网发现、TLS WebSocket 控制、语音桥接与远程抓拍。
- [屏幕投屏与 USB-NCM 有线连接](screen-cast.md)：硬件 JPEG 零拷贝直刷、双指反控手势、USB 2.0 高速虚拟网卡及与文件管理 U 盘的 PHY 互斥。
