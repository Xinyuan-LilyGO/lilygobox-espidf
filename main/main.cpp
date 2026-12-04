/*
 * @Description: LilyGoBox 应用程序入口与系统启动流程
 */

#include "app/application.h"
#include "base/logger.h"
#include "base/task.h"
#include "cpp_bus_driver.h"
#include "lilygo_device_driver.h"

extern "C" void app_main() {
  static lilygo_box::Application app;
  const bool result = lilygo_box::tasks::Initialize() && app.Init();
  if (!result) {
    lilygo_box::LogMessage(
        lilygo_box::LogLevel::kError, __FILE__, __LINE__, "Init failed\n");
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4) ||     \
    defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4_AIR) || \
    (defined(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4) &&    \
        defined(CONFIG_LILYGO_DEVICE_DRIVER_DEVICE_VERSION_V2))
    // 初始化失败时关闭外设并通过电源芯片切断电池供电，避免 5 秒重启死循环耗电。
    app.ShutdownOnInitFailure();
#else
    // 初始化未完成，跳过依赖 UI 和存储的准备，进入统一系统重启流程。
    app.RestartDevice(false);
#endif
    return;
  }
  app.Run();
}
