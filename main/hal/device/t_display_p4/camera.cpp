/*
 * @Description: T-Display-P4 摄像头预览硬件实现
 */
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "app/diagnostics/camera_error.h"
#include "app/storage/display_storage.h"
#include "base/logger.h"
#include "base/task.h"
#include "driver/i2c_master.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_video_device.h"
#include "esp_video_init.h"
#include "esp_video_ioctl.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "hal/device/common/camera_utils.h"
#include "hal/device/t_display_p4/device.h"
#include "linux/videodev2.h"

namespace lilygo_box::hal {
namespace device = lilygo_device_driver::t_display_p4::device;
namespace {

constexpr uint32_t kCameraPreviewTaskStackBytes =
    camera_utils::kPreviewTaskStackBytes;
constexpr UBaseType_t kCameraPreviewTaskPriority =
    camera_utils::kPreviewTaskPriority;
#if defined(CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM)
constexpr auto kCameraStackRegion = tasks::StackRegion::kPsram;
#else
constexpr auto kCameraStackRegion = tasks::StackRegion::kInternal;
#endif
constexpr uint32_t kCameraBufferCount = camera_utils::kBufferCount;
constexpr uint32_t kCameraFrameIntervalMs = camera_utils::kFrameIntervalMs;
constexpr uint32_t kCameraStopWaitTimeoutMs = camera_utils::kStopWaitTimeoutMs;
constexpr uint32_t kCameraSensorReadyPollIntervalMs =
    camera_utils::kSensorReadyPollIntervalMs;
constexpr uint32_t kCameraStartupTimeoutMs = 30 * 1000;
constexpr uint32_t kCameraRetryPowerOffDelayMs = 5 * 1000;
// 分轮探测，为无响应的传感器保留断电恢复机会；各轮共用 30 秒预算。
constexpr uint32_t kCameraSensorReadyAttemptTimeoutMs = 500;
constexpr uint32_t kCameraPowerCycleOffDelayMs = 100;
constexpr uint32_t kCameraPowerStableDelayMs = 30;
constexpr uint32_t kCameraOutputClearFrameCount =
    camera_utils::kOutputClearFrameCount;
constexpr uint32_t kCameraWarmupFrameCount = camera_utils::kWarmupFrameCount;
constexpr uint32_t kCameraVideoInitFlags =
    ESP_VIDEO_INIT_FLAGS_MIPI_CSI | ESP_VIDEO_INIT_FLAGS_ISP;
static_assert(kCameraStartupTimeoutMs >= kCameraSensorReadyPollIntervalMs);
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_CAMERA_TYPE_SC2336)
constexpr uint16_t kCameraSensorI2cAddress = 0x30;
#elif defined(CONFIG_LILYGO_DEVICE_DRIVER_CAMERA_TYPE_OV2710)
constexpr uint16_t kCameraSensorI2cAddress = 0x36;
#elif defined(CONFIG_LILYGO_DEVICE_DRIVER_CAMERA_TYPE_OV5645)
constexpr uint16_t kCameraSensorI2cAddress = 0x3C;
#else
#error "Unsupported camera sensor type"
#endif
constexpr const char* kCameraDeviceName = ESP_VIDEO_MIPI_CSI_DEVICE_NAME;

}  // namespace

void TDisplayP4Device::HeapCapsBufferDeleter::operator()(
    uint8_t* pointer) const {
  if (pointer != nullptr) {
    heap_caps_free(pointer);
  }
}

bool TDisplayP4Device::StartCameraPreview() {
  if (camera_preview_.task_active.load() || camera_preview_.running.load() ||
      camera_preview_.initialized.load()) {
    return !camera_preview_.stop_requested.load();
  }

  if (camera_preview_.task_handle != nullptr) {
    tasks::DeleteManaged(camera_preview_.task_handle);
    camera_preview_.task_handle = nullptr;
  }

  camera_preview_.error.store(CameraError::kNone);
  camera_preview_.startup_in_progress.store(false);
  camera_preview_.stop_requested.store(false);
  camera_preview_.task_active.store(true);
  const BaseType_t result = tasks::CreateManaged(CameraPreviewTaskEntry,
      "camera_preview", kCameraPreviewTaskStackBytes, this,
      kCameraPreviewTaskPriority, &camera_preview_.task_handle,
      kCameraStackRegion);
  if (result != pdPASS) {
    camera_preview_.error.store(CameraError::kPreviewTaskCreateFailed);
    camera_preview_.task_active.store(false);
    camera_preview_.stop_requested.store(true);
    DeinitializeCameraPreview();
    return false;
  }
  return true;
}

CameraError TDisplayP4Device::GetCameraPreviewError() const {
  if (camera_preview_.startup_in_progress.load()) {
    return CameraError::kNone;
  }
  return camera_preview_.error.load();
}

void TDisplayP4Device::RequestCameraPreviewStop() {
  camera_preview_.stop_requested.store(true);
}

bool TDisplayP4Device::StopCameraPreview() {
  RequestCameraPreviewStop();
  // 不在这里发 VIDIOC_STREAMOFF — 让 RunCameraPreviewTask 退出时由
  // DeinitializeCameraPreview 统一处理，避免与正在运行的 DQBUF/PPA 产生 I2C
  // 竞态
  const uint32_t start_ms =
      static_cast<uint32_t>(xTaskGetTickCount() * portTICK_PERIOD_MS);
  while (camera_preview_.task_active.load()) {
    if (static_cast<uint32_t>(xTaskGetTickCount() * portTICK_PERIOD_MS) -
            start_ms >=
        kCameraStopWaitTimeoutMs) {
      LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
          "StopCameraPreview timed out\n");
      return false;
    }
    vTaskDelay(pdMS_TO_TICKS(20));
  }
  if (camera_preview_.task_handle != nullptr) {
    tasks::DeleteManaged(camera_preview_.task_handle);
    camera_preview_.task_handle = nullptr;
  }
  if (camera_preview_.initialized.load()) {
    DeinitializeCameraPreview();
  }
  return true;
}

bool TDisplayP4Device::GetCameraPreviewFrameInfo(CameraPreviewFrameInfo* info) {
  if (info == nullptr || camera_preview_.output_buffer == nullptr ||
      camera_preview_.frame_sequence.load() == 0) {
    return false;
  }

  info->data_size = camera_preview_.output_buffer_size;
  info->width = camera_preview_.output_width;
  info->height = camera_preview_.output_height;
  info->stride = camera_preview_.output_stride;
  info->bits_per_pixel = ScreenBitsPerPixel();
  info->sequence = camera_preview_.frame_sequence.load();
  return true;
}

bool TDisplayP4Device::CopyCameraPreviewFrame(
    uint8_t* buffer, size_t buffer_size, CameraPreviewFrameInfo* info) {
  if (buffer == nullptr || info == nullptr ||
      !GetCameraPreviewFrameInfo(info) || buffer_size < info->data_size ||
      camera_preview_.output_mutex == nullptr) {
    return false;
  }

  if (xSemaphoreTake(camera_preview_.output_mutex, pdMS_TO_TICKS(20)) !=
      pdTRUE) {
    return false;
  }
  std::memcpy(buffer, camera_preview_.output_buffer.get(), info->data_size);
  info->sequence = camera_preview_.frame_sequence.load();
  xSemaphoreGive(camera_preview_.output_mutex);
  return true;
}

bool TDisplayP4Device::GetCameraRawFrameInfo(CameraPreviewFrameInfo* info) {
  if (info == nullptr || !camera_preview_.initialized.load() ||
      camera_preview_.frame_width == 0 || camera_preview_.frame_height == 0 ||
      camera_preview_.frame_sequence.load() == 0) {
    return false;
  }
#if !defined(CONFIG_LILYGO_DEVICE_DRIVER_CAMERA_TYPE_OV5645) && \
    defined(CONFIG_LILYGO_DEVICE_DRIVER_SCREEN_PIXEL_FORMAT_RGB888)
  constexpr uint32_t kRawBpp = 3;
#else
  constexpr uint32_t kRawBpp = 2;
#endif
  info->width = camera_preview_.frame_width;
  info->height = camera_preview_.frame_height;
  info->stride = info->width * kRawBpp;
  info->bits_per_pixel = kRawBpp * 8;
  info->data_size = static_cast<size_t>(info->stride) * info->height;
  info->sequence = camera_preview_.frame_sequence.load();
  return true;
}

bool TDisplayP4Device::CopyCameraRawFrame(
    uint8_t* buffer, size_t buffer_size, CameraPreviewFrameInfo* info) {
  if (buffer == nullptr || info == nullptr ||
      !GetCameraRawFrameInfo(info) || buffer_size < info->data_size ||
      camera_preview_.output_mutex == nullptr) {
    return false;
  }
  if (xSemaphoreTake(camera_preview_.output_mutex, pdMS_TO_TICKS(50)) !=
      pdTRUE) {
    return false;
  }
  camera_preview_.raw_capture_buffer = buffer;
  camera_preview_.raw_capture_buffer_size = buffer_size;
  camera_preview_.raw_capture_done = false;
  camera_preview_.raw_capture_info = *info;
  xSemaphoreGive(camera_preview_.output_mutex);

  bool copied = false;
  for (int i = 0; i < 60 && camera_preview_.running.load() &&
                  !camera_preview_.stop_requested.load();
       ++i) {
    if (xSemaphoreTake(camera_preview_.output_mutex, pdMS_TO_TICKS(20)) ==
        pdTRUE) {
      if (camera_preview_.raw_capture_done) {
        *info = camera_preview_.raw_capture_info;
        camera_preview_.raw_capture_buffer = nullptr;
        camera_preview_.raw_capture_buffer_size = 0;
        camera_preview_.raw_capture_done = false;
        copied = true;
        xSemaphoreGive(camera_preview_.output_mutex);
        break;
      }
      xSemaphoreGive(camera_preview_.output_mutex);
    }
    vTaskDelay(pdMS_TO_TICKS(25));
  }
  if (!copied &&
      xSemaphoreTake(camera_preview_.output_mutex, pdMS_TO_TICKS(50)) ==
          pdTRUE) {
    camera_preview_.raw_capture_buffer = nullptr;
    camera_preview_.raw_capture_buffer_size = 0;
    camera_preview_.raw_capture_done = false;
    xSemaphoreGive(camera_preview_.output_mutex);
  }
  return copied;
}

void TDisplayP4Device::CameraPreviewTaskEntry(void* context) {
  auto* device = static_cast<TDisplayP4Device*>(context);
  device->RunCameraPreviewTask();
  // 清理完成后交给停止或下次启动的调用方删除，避免自删时再分配清理任务。
  device->camera_preview_.task_active.store(false);
  for (;;) {
    vTaskSuspend(nullptr);
  }
}

void TDisplayP4Device::RunCameraPreviewTask() {
  if (camera_preview_.stop_requested.load() || !InitializeCameraPreview() ||
      camera_preview_.stop_requested.load()) {
    DeinitializeCameraPreview();
    camera_preview_.stop_requested.store(true);
    camera_preview_.running.store(false);
    return;
  }

  camera_preview_.running.store(true);
  while (!camera_preview_.stop_requested.load()) {
    v4l2_buffer buffer = {};
    buffer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    buffer.memory = V4L2_MEMORY_MMAP;
    if (ioctl(camera_preview_.video_fd, VIDIOC_DQBUF, &buffer) != 0) {
      vTaskDelay(pdMS_TO_TICKS(10));
      continue;
    }

    const bool frame_valid = buffer.index < kCameraBufferCount &&
                             buffer.bytesused > 0 &&
                             (buffer.flags & V4L2_BUF_FLAG_DONE) != 0 &&
                             (buffer.flags & V4L2_BUF_FLAG_ERROR) == 0;
    if (frame_valid) {
      if (camera_preview_.warmup_frames_remaining > 0) {
        // 传感器刚上电时丢弃少量预热帧，避免未稳定像素短暂显示。
        --camera_preview_.warmup_frames_remaining;
      } else {
        auto* raw_ptr =
            static_cast<uint8_t*>(camera_preview_.frame_buffers[buffer.index]);
        if (camera_preview_.output_mutex != nullptr &&
            xSemaphoreTake(camera_preview_.output_mutex, 0) == pdTRUE) {
          if (camera_preview_.raw_capture_buffer != nullptr &&
              !camera_preview_.raw_capture_done) {
            CameraPreviewFrameInfo raw_info{};
            if (GetCameraRawFrameInfo(&raw_info) &&
                camera_preview_.raw_capture_buffer_size >= raw_info.data_size &&
                buffer.bytesused >= raw_info.data_size) {
              std::memcpy(camera_preview_.raw_capture_buffer, raw_ptr,
                  raw_info.data_size);
              raw_info.sequence = camera_preview_.frame_sequence.load();
              camera_preview_.raw_capture_info = raw_info;
              camera_preview_.raw_capture_done = true;
            }
          }
          xSemaphoreGive(camera_preview_.output_mutex);
        }
        RenderCameraFrame(
            raw_ptr, camera_preview_.frame_width, camera_preview_.frame_height);
      }
    }
    ioctl(camera_preview_.video_fd, VIDIOC_QBUF, &buffer);
    vTaskDelay(pdMS_TO_TICKS(kCameraFrameIntervalMs));
  }

  DeinitializeCameraPreview();
  camera_preview_.running.store(false);
}

TDisplayP4Device::CameraStartupAttemptResult
TDisplayP4Device::PowerOnCameraForStartup(TickType_t startup_tick) {
  // 首次尝试也先关闭供电，避免沿用异常上电或上次预览遗留的传感器状态。
  const bool power_disabled = driver_.SetCameraPowerEnabled(false);
  vTaskDelay(pdMS_TO_TICKS(std::min(kCameraPowerCycleOffDelayMs,
      camera_utils::StartupRemainingMs(
          startup_tick, kCameraStartupTimeoutMs))));
  if (!power_disabled) {
    camera_preview_.error.store(CameraError::kPowerEnableFailed);
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Camera startup power-off failed\n");
    return CameraStartupAttemptResult::kPowerCycle;
  }
  if (camera_preview_.stop_requested.load() ||
      camera_utils::StartupTimedOut(startup_tick, kCameraStartupTimeoutMs)) {
    camera_preview_.error.store(CameraError::kSensorNotDetected);
    return CameraStartupAttemptResult::kStop;
  }
  if (!driver_.SetCameraPowerEnabled(true)) {
    camera_preview_.error.store(CameraError::kPowerEnableFailed);
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Camera preview start failed: power enable failed\n");
    return CameraStartupAttemptResult::kPowerCycle;
  }
  // 通道写入完成只代表使能命令成功，延迟后再进行 SCCB 探测。
  vTaskDelay(pdMS_TO_TICKS(std::min(kCameraPowerStableDelayMs,
      camera_utils::StartupRemainingMs(
          startup_tick, kCameraStartupTimeoutMs))));
  if (camera_preview_.stop_requested.load() ||
      camera_utils::StartupTimedOut(startup_tick, kCameraStartupTimeoutMs)) {
    camera_preview_.error.store(CameraError::kSensorNotDetected);
    return CameraStartupAttemptResult::kStop;
  }
  return CameraStartupAttemptResult::kSuccess;
}

TDisplayP4Device::CameraStartupAttemptResult
TDisplayP4Device::WaitForCameraSensorReady(TickType_t startup_tick) {
  const auto& i2c_bus = driver_.bus().sgm38121_i2c_bus;
  if (i2c_bus == nullptr || i2c_bus->bus_handle() == nullptr) {
    camera_preview_.error.store(CameraError::kSensorNotDetected);
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Camera sensor readiness check failed (I2C bus unavailable)\n");
    return CameraStartupAttemptResult::kStop;
  }

  const TickType_t attempt_tick = xTaskGetTickCount();
  const uint32_t attempt_timeout_ms = std::min(
      kCameraSensorReadyAttemptTimeoutMs,
      camera_utils::StartupRemainingMs(
          startup_tick, kCameraStartupTimeoutMs));
  uint32_t attempt = 0;
  esp_err_t last_probe_error = ESP_ERR_NOT_FOUND;
  while (camera_utils::StartupElapsedMs(attempt_tick) < attempt_timeout_ms &&
         !camera_utils::StartupTimedOut(startup_tick, kCameraStartupTimeoutMs)) {
    if (camera_preview_.stop_requested.load()) {
      return CameraStartupAttemptResult::kStop;
    }

    const uint32_t elapsed_ms = camera_utils::StartupElapsedMs(attempt_tick);
    if (elapsed_ms >= attempt_timeout_ms) {
      break;
    }
    ++attempt;
    const TickType_t probe_tick = xTaskGetTickCount();
    const uint32_t remaining_ms = std::min(
        camera_utils::StartupRemainingMs(
            startup_tick, kCameraStartupTimeoutMs),
        attempt_timeout_ms - elapsed_ms);
    const uint32_t probe_timeout_ms =
        std::min(kCameraSensorReadyPollIntervalMs, remaining_ms);
    const esp_err_t result = i2c_master_probe(
        i2c_bus->bus_handle(), kCameraSensorI2cAddress, probe_timeout_ms);
    last_probe_error = result;
    if (result == ESP_OK) {
      LogMessage(LogLevel::kInfo, __FILE__, __LINE__,
          "Camera sensor ready (address: %#X, attempts: %lu, elapsed: %lu "
          "ms)\n",
          kCameraSensorI2cAddress, static_cast<unsigned long>(attempt),
          static_cast<unsigned long>(
              camera_utils::StartupElapsedMs(startup_tick)));
      return CameraStartupAttemptResult::kSuccess;
    }
    if (result != ESP_ERR_NOT_FOUND && result != ESP_ERR_TIMEOUT) {
      camera_preview_.error.store(CameraError::kSensorNotDetected);
      LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
          "Camera sensor readiness check failed (address: %#X, reason: %s, "
          "error: %#X)\n",
          kCameraSensorI2cAddress, esp_err_to_name(result),
          static_cast<unsigned>(result));
      return CameraStartupAttemptResult::kStop;
    }

    const uint32_t probe_elapsed_ms = static_cast<uint32_t>(
        (xTaskGetTickCount() - probe_tick) * portTICK_PERIOD_MS);
    const uint32_t poll_delay_ms =
        probe_elapsed_ms < kCameraSensorReadyPollIntervalMs
            ? kCameraSensorReadyPollIntervalMs - probe_elapsed_ms
            : 0;
    const uint32_t attempt_elapsed_ms =
        camera_utils::StartupElapsedMs(attempt_tick);
    const uint32_t attempt_remaining_ms = attempt_elapsed_ms < attempt_timeout_ms
        ? attempt_timeout_ms - attempt_elapsed_ms : 0;
    const uint32_t delay_ms = std::min(poll_delay_ms,
        std::min(attempt_remaining_ms,
            camera_utils::StartupRemainingMs(
                startup_tick, kCameraStartupTimeoutMs)));
    if (delay_ms > 0) {
      vTaskDelay(pdMS_TO_TICKS(delay_ms));
    }
  }

  if (camera_preview_.stop_requested.load()) {
    return CameraStartupAttemptResult::kStop;
  }
  camera_preview_.error.store(CameraError::kSensorNotDetected);
  LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
      "Camera sensor readiness check timed out (address: %#X, attempts: %lu, "
      "window: %lu ms, last error: %s, elapsed: %lu ms)\n",
      kCameraSensorI2cAddress, static_cast<unsigned long>(attempt),
      static_cast<unsigned long>(attempt_timeout_ms),
      esp_err_to_name(last_probe_error),
      static_cast<unsigned long>(camera_utils::StartupElapsedMs(startup_tick)));
  return CameraStartupAttemptResult::kPowerCycle;
}

bool TDisplayP4Device::InitializeCameraPreview() {
  if (!driver_.IsScreenReady()) {
    camera_preview_.error.store(CameraError::kScreenNotReady);
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Camera preview start failed: screen is not ready\n");
    return false;
  }

  const TickType_t startup_tick = xTaskGetTickCount();
  uint32_t attempt = 0;
  CameraError last_error = CameraError::kNone;
  camera_preview_.startup_in_progress.store(true);
  while (!camera_preview_.stop_requested.load() &&
         !camera_utils::StartupTimedOut(startup_tick, kCameraStartupTimeoutMs)) {
    ++attempt;
    camera_preview_.error.store(CameraError::kNone);
    const CameraStartupAttemptResult result =
        InitializeCameraPreviewAttempt(startup_tick);
    if (result == CameraStartupAttemptResult::kSuccess) {
      camera_preview_.startup_in_progress.store(false);
      if (attempt > 1) {
        LogMessage(LogLevel::kInfo, __FILE__, __LINE__,
            "Camera startup recovered (attempts: %lu, elapsed: %lu ms)\n",
            static_cast<unsigned long>(attempt),
            static_cast<unsigned long>(
                camera_utils::StartupElapsedMs(startup_tick)));
      }
      return true;
    }

    last_error = camera_preview_.error.load();
    if (camera_preview_.stop_requested.load()) {
      camera_preview_.startup_in_progress.store(false);
      return false;
    }
    if (result == CameraStartupAttemptResult::kStop) {
      camera_preview_.startup_in_progress.store(false);
      return false;
    }
    if (camera_utils::StartupTimedOut(startup_tick, kCameraStartupTimeoutMs)) {
      break;
    }

    const DiagnosticError diagnostic_error =
        GetCameraDiagnosticError(last_error);
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Camera startup attempt failed; powering off for %lu ms before retry "
        "(attempt: %lu, error: %s, reason: %s, elapsed: %lu ms)\n",
        static_cast<unsigned long>(kCameraRetryPowerOffDelayMs),
        static_cast<unsigned long>(attempt), diagnostic_error.code,
        diagnostic_error.text,
        static_cast<unsigned long>(
            camera_utils::StartupElapsedMs(startup_tick)));
    DeinitializeCameraPreview();

    // 报错后保持断电 5 秒；等待计入总时限，并定期响应页面退出。
    const TickType_t power_off_tick = xTaskGetTickCount();
    while (!camera_preview_.stop_requested.load() &&
           !camera_utils::StartupTimedOut(
               startup_tick, kCameraStartupTimeoutMs)) {
      const uint32_t power_off_ms =
          camera_utils::StartupElapsedMs(power_off_tick);
      if (power_off_ms >= kCameraRetryPowerOffDelayMs) {
        break;
      }
      const uint32_t delay_ms = std::min(kCameraSensorReadyPollIntervalMs,
          std::min(kCameraRetryPowerOffDelayMs - power_off_ms,
              camera_utils::StartupRemainingMs(
                  startup_tick, kCameraStartupTimeoutMs)));
      vTaskDelay(pdMS_TO_TICKS(delay_ms));
    }
  }

  if (camera_preview_.stop_requested.load()) {
    camera_preview_.startup_in_progress.store(false);
    return false;
  }
  if (last_error == CameraError::kNone) {
    last_error = CameraError::kSensorNotDetected;
  }
  camera_preview_.error.store(last_error);
  camera_preview_.startup_in_progress.store(false);
  const DiagnosticError diagnostic_error = GetCameraDiagnosticError(last_error);
  LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
      "Camera startup timed out (attempts: %lu, elapsed: %lu ms, error: %s, "
      "reason: %s)\n",
      static_cast<unsigned long>(attempt),
      static_cast<unsigned long>(camera_utils::StartupElapsedMs(startup_tick)),
      diagnostic_error.code, diagnostic_error.text);
  return false;
}

TDisplayP4Device::CameraStartupAttemptResult
TDisplayP4Device::InitializeCameraPreviewAttempt(TickType_t startup_tick) {
  const CameraStartupAttemptResult power_result =
      PowerOnCameraForStartup(startup_tick);
  if (power_result != CameraStartupAttemptResult::kSuccess) {
    return power_result;
  }
  const CameraStartupAttemptResult sensor_result =
      WaitForCameraSensorReady(startup_tick);
  if (sensor_result != CameraStartupAttemptResult::kSuccess) {
    return sensor_result;
  }

  const bool video_system_was_initialized =
      camera_preview_.video_system_initialized.load();
  bool initialized_video_system = false;
  if (!video_system_was_initialized) {
    esp_video_init_csi_config_t csi_config = {};
    csi_config.sccb_config.init_sccb = false;
    csi_config.sccb_config.i2c_handle =
        driver_.bus().sgm38121_i2c_bus->bus_handle();
    csi_config.sccb_config.freq = static_cast<uint32_t>(100000);
    csi_config.reset_pin = GPIO_NUM_NC;
    csi_config.pwdn_pin = GPIO_NUM_NC;
    csi_config.dont_init_ldo = true;

    esp_video_init_config_t camera_config = {};
    camera_config.csi = &csi_config;
    // video0 和 video20 只注册一次，避免组件反初始化后无法重复注册 VFS。
    esp_err_t result =
        esp_video_init_with_flags(&camera_config, kCameraVideoInitFlags);
    if (result != ESP_OK) {
      // 组件初始化失败时会清理当前已经创建的全部视频设备。
      camera_preview_.video_system_initialized.store(false);
      camera_preview_.error.store(CameraError::kVideoInitFailed);
      LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
          "esp_video_init_with_flags failed: %s (%#X)\n",
          esp_err_to_name(result), static_cast<unsigned>(result));
      return camera_utils::IsRetryableVideoError(result)
                 ? CameraStartupAttemptResult::kPowerCycle
                 : CameraStartupAttemptResult::kStop;
    }
    initialized_video_system = true;
  }

  camera_preview_.video_fd = open(kCameraDeviceName, O_RDONLY | O_NONBLOCK);
  if (camera_preview_.video_fd < 0) {
    const int open_error = errno;
    if (open_error == ENOENT) {
      LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
          "Open camera video device failed (device: %s, reason: video device "
          "node is unavailable, errno: %d)\n",
          kCameraDeviceName, open_error);
    } else {
      LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
          "Open camera video device failed (device: %s, reason: %s, errno: "
          "%d)\n",
          kCameraDeviceName, std::strerror(open_error), open_error);
    }
    esp_err_t deinit_result = ESP_OK;
    if (!video_system_was_initialized) {
      deinit_result = esp_video_deinit_with_flags(kCameraVideoInitFlags);
      camera_preview_.video_system_initialized.store(false);
    }
    camera_preview_.error.store(CameraError::kVideoDeviceOpenFailed);
    if (deinit_result != ESP_OK) {
      camera_preview_.error.store(CameraError::kVideoInitFailed);
      LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
          "esp_video_deinit_with_flags failed: %s (%#X)\n",
          esp_err_to_name(deinit_result), static_cast<unsigned>(deinit_result));
      return CameraStartupAttemptResult::kStop;
    }
    return camera_utils::IsRetryableIoError(open_error)
               ? CameraStartupAttemptResult::kPowerCycle
               : CameraStartupAttemptResult::kStop;
  }
  if (initialized_video_system) {
    camera_preview_.video_system_initialized.store(true);
  }

  if (video_system_was_initialized) {
    // 摄像头重新上电后，通过组件公开接口重写传感器的完整寄存器配置。
    auto& sensor_format = camera_preview_.sensor_format;
    if (ioctl(camera_preview_.video_fd, VIDIOC_G_SENSOR_FMT, &sensor_format) !=
        0) {
      const int ioctl_error = errno;
      camera_preview_.error.store(CameraError::kSensorRestoreFailed);
      LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
          "VIDIOC_G_SENSOR_FMT failed (reason: %s, errno: %d)\n",
          std::strerror(ioctl_error), ioctl_error);
      return camera_utils::IsRetryableIoError(ioctl_error)
                 ? CameraStartupAttemptResult::kPowerCycle
                 : CameraStartupAttemptResult::kStop;
    }
    if (ioctl(camera_preview_.video_fd, VIDIOC_S_SENSOR_FMT, &sensor_format) !=
        0) {
      const int ioctl_error = errno;
      camera_preview_.error.store(CameraError::kSensorRestoreFailed);
      LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
          "VIDIOC_S_SENSOR_FMT failed (reason: %s, errno: %d)\n",
          std::strerror(ioctl_error), ioctl_error);
      return camera_utils::IsRetryableIoError(ioctl_error)
                 ? CameraStartupAttemptResult::kPowerCycle
                 : CameraStartupAttemptResult::kStop;
    }
  }

  v4l2_format format = {};
  format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
  if (ioctl(camera_preview_.video_fd, VIDIOC_G_FMT, &format) != 0) {
    const int ioctl_error = errno;
    camera_preview_.error.store(CameraError::kFormatConfigurationFailed);
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "VIDIOC_G_FMT failed (reason: %s, errno: %d)\n",
        std::strerror(ioctl_error), ioctl_error);
    return camera_utils::IsRetryableIoError(ioctl_error)
               ? CameraStartupAttemptResult::kPowerCycle
               : CameraStartupAttemptResult::kStop;
  }
  camera_preview_.frame_width = format.fmt.pix.width;
  camera_preview_.frame_height = format.fmt.pix.height;
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_CAMERA_TYPE_OV5645)
  format.fmt.pix.pixelformat = V4L2_PIX_FMT_RGB565;
#elif defined(CONFIG_LILYGO_DEVICE_DRIVER_SCREEN_PIXEL_FORMAT_RGB888)
  format.fmt.pix.pixelformat = V4L2_PIX_FMT_RGB24;
#else
  format.fmt.pix.pixelformat = V4L2_PIX_FMT_RGB565;
#endif
  if (ioctl(camera_preview_.video_fd, VIDIOC_S_FMT, &format) != 0) {
    const int ioctl_error = errno;
    camera_preview_.error.store(CameraError::kFormatConfigurationFailed);
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "VIDIOC_S_FMT failed (reason: %s, errno: %d)\n",
        std::strerror(ioctl_error), ioctl_error);
    return camera_utils::IsRetryableIoError(ioctl_error)
               ? CameraStartupAttemptResult::kPowerCycle
               : CameraStartupAttemptResult::kStop;
  }
  camera_preview_.frame_width = format.fmt.pix.width;
  camera_preview_.frame_height = format.fmt.pix.height;

  v4l2_requestbuffers request = {};
  request.count = kCameraBufferCount;
  request.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
  request.memory = V4L2_MEMORY_MMAP;
  if (ioctl(camera_preview_.video_fd, VIDIOC_REQBUFS, &request) != 0) {
    camera_preview_.error.store(CameraError::kBufferAllocationFailed);
    LogMessage(
        LogLevel::kWarning, __FILE__, __LINE__, "VIDIOC_REQBUFS failed\n");
    return CameraStartupAttemptResult::kStop;
  }
  if (request.count < kCameraBufferCount) {
    camera_preview_.error.store(CameraError::kBufferAllocationFailed);
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "VIDIOC_REQBUFS returned too few buffers: %lu\n",
        static_cast<unsigned long>(request.count));
    return CameraStartupAttemptResult::kStop;
  }

  for (uint32_t index = 0; index < kCameraBufferCount; ++index) {
    v4l2_buffer buffer = {};
    buffer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    buffer.memory = V4L2_MEMORY_MMAP;
    buffer.index = index;
    if (ioctl(camera_preview_.video_fd, VIDIOC_QUERYBUF, &buffer) != 0) {
      camera_preview_.error.store(CameraError::kBufferAllocationFailed);
      LogMessage(
          LogLevel::kWarning, __FILE__, __LINE__, "VIDIOC_QUERYBUF failed\n");
      return CameraStartupAttemptResult::kStop;
    }
    camera_preview_.frame_buffer_sizes[index] = buffer.length;
    camera_preview_.frame_buffers[index] =
        mmap(nullptr, buffer.length, PROT_READ | PROT_WRITE, MAP_SHARED,
            camera_preview_.video_fd, buffer.m.offset);
    if (camera_preview_.frame_buffers[index] == MAP_FAILED) {
      camera_preview_.frame_buffers[index] = nullptr;
      camera_preview_.error.store(CameraError::kBufferMappingFailed);
      LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
          "Camera buffer mmap failed\n");
      return CameraStartupAttemptResult::kStop;
    }
    if (ioctl(camera_preview_.video_fd, VIDIOC_QBUF, &buffer) != 0) {
      camera_preview_.error.store(CameraError::kBufferAllocationFailed);
      LogMessage(
          LogLevel::kWarning, __FILE__, __LINE__, "VIDIOC_QBUF failed\n");
      return CameraStartupAttemptResult::kStop;
    }
  }

  if (camera_preview_.output_mutex == nullptr) {
    camera_preview_.output_mutex = xSemaphoreCreateMutex();
    if (camera_preview_.output_mutex == nullptr) {
      camera_preview_.error.store(CameraError::kOutputBufferAllocationFailed);
      LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
          "Camera output mutex allocation failed\n");
      return CameraStartupAttemptResult::kStop;
    }
  }

  if (!camera_preview_.ppa.Init()) {
    camera_preview_.error.store(CameraError::kProcessingInitFailed);
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__, "PPA SRM init failed\n");
    return CameraStartupAttemptResult::kStop;
  }
  const size_t bytes_per_pixel = ScreenBitsPerPixel() / 8;
  camera_preview_.output_rotation_angle =
      camera_utils::NormalizePreviewRotationAngle(
          app::GetDisplayPreferences().screen_rotation_angle);
  const bool output_rotated = camera_preview_.output_rotation_angle == 90 ||
                              camera_preview_.output_rotation_angle == 270;
  const uint32_t output_screen_width =
      output_rotated ? ScreenHeight() : ScreenWidth();
  const uint32_t output_screen_height =
      output_rotated ? ScreenWidth() : ScreenHeight();
  camera_preview_.output_width = output_screen_width;
  camera_preview_.output_height = output_screen_height;
  camera_preview_.output_width =
      std::max<uint32_t>(1, camera_preview_.output_width);
  camera_preview_.output_height =
      std::max<uint32_t>(1, camera_preview_.output_height);
  camera_preview_.output_stride =
      camera_preview_.output_width * bytes_per_pixel;
  camera_preview_.output_buffer_size =
      AlignUp(camera_preview_.output_stride * camera_preview_.output_height,
          camera_preview_.ppa.CacheLineSize());
  void* output_buffer =
      heap_caps_aligned_calloc(camera_preview_.ppa.CacheLineSize(), 1,
          camera_preview_.output_buffer_size, MALLOC_CAP_SPIRAM);
  if (output_buffer == nullptr) {
    camera_preview_.error.store(CameraError::kOutputBufferAllocationFailed);
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Camera output buffer allocation failed\n");
    return CameraStartupAttemptResult::kStop;
  }
  camera_preview_.output_buffer.reset(static_cast<uint8_t*>(output_buffer));
  camera_preview_.clear_output_frames_remaining = kCameraOutputClearFrameCount;
  camera_preview_.warmup_frames_remaining = kCameraWarmupFrameCount;

  int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
  if (ioctl(camera_preview_.video_fd, VIDIOC_STREAMON, &type) != 0) {
    const int ioctl_error = errno;
    camera_preview_.error.store(CameraError::kStreamStartFailed);
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "VIDIOC_STREAMON failed (reason: %s, errno: %d)\n",
        std::strerror(ioctl_error), ioctl_error);
    return camera_utils::IsRetryableIoError(ioctl_error)
               ? CameraStartupAttemptResult::kPowerCycle
               : CameraStartupAttemptResult::kStop;
  }

  camera_preview_.initialized.store(true);
  LogMessage(LogLevel::kInfo, __FILE__, __LINE__,
      "Camera preview started (%lux%lu)\n", camera_preview_.frame_width,
      camera_preview_.frame_height);
  return CameraStartupAttemptResult::kSuccess;
}

void TDisplayP4Device::DeinitializeCameraPreview() {
  if (camera_preview_.video_fd >= 0) {
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    ioctl(camera_preview_.video_fd, VIDIOC_STREAMOFF, &type);
  }
  for (uint32_t index = 0; index < kCameraBufferCount; ++index) {
    if (camera_preview_.frame_buffers[index] != nullptr) {
      munmap(camera_preview_.frame_buffers[index],
          camera_preview_.frame_buffer_sizes[index]);
      camera_preview_.frame_buffers[index] = nullptr;
      camera_preview_.frame_buffer_sizes[index] = 0;
    }
  }
  if (camera_preview_.video_fd >= 0) {
    // 显式归还驱动缓冲区，避免下次打开预览时残留旧缓冲状态
    v4l2_requestbuffers request = {};
    request.count = 0;
    request.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    request.memory = V4L2_MEMORY_MMAP;
    if (ioctl(camera_preview_.video_fd, VIDIOC_REQBUFS, &request) != 0) {
      LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
          "VIDIOC_REQBUFS release failed\n");
    }
    close(camera_preview_.video_fd);
    camera_preview_.video_fd = -1;
  }
  camera_preview_.output_buffer.reset();
  if (camera_preview_.output_mutex != nullptr) {
    vSemaphoreDelete(camera_preview_.output_mutex);
    camera_preview_.output_mutex = nullptr;
  }
  camera_preview_.output_buffer_size = 0;
  camera_preview_.output_width = 0;
  camera_preview_.output_height = 0;
  camera_preview_.output_stride = 0;
  camera_preview_.output_rotation_angle = 0;
  camera_preview_.clear_output_frames_remaining = 0;
  camera_preview_.warmup_frames_remaining = 0;
  camera_preview_.frame_sequence.store(0);
  camera_preview_.initialized.store(false);
  camera_preview_.ppa.Deinit();

  // 保留 video0/video20 的 VFS 节点，只关闭摄像头供电以降低页面退出后的功耗。
  if (!driver_.SetCameraPowerEnabled(false)) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Camera power disable failed\n");
  }
}

bool TDisplayP4Device::RenderCameraFrame(
    uint8_t* buffer, uint32_t width, uint32_t height) {
  if (buffer == nullptr || camera_preview_.output_buffer == nullptr ||
      camera_preview_.output_mutex == nullptr) {
    return false;
  }

  const uint32_t output_width = camera_preview_.output_width;
  const uint32_t output_height = camera_preview_.output_height;
  const int output_rotation_angle = camera_preview_.output_rotation_angle;
  const bool output_rotated =
      output_rotation_angle == 90 || output_rotation_angle == 270;
  const uint32_t rotated_source_width = output_rotated ? height : width;
  const uint32_t rotated_source_height = output_rotated ? width : height;
  const float scale = std::min(static_cast<float>(output_width) /
                                   static_cast<float>(rotated_source_width),
      static_cast<float>(output_height) /
          static_cast<float>(rotated_source_height));
  const uint32_t scaled_width = std::max<uint32_t>(
      1, static_cast<uint32_t>(std::round(rotated_source_width * scale)));
  const uint32_t scaled_height = std::max<uint32_t>(
      1, static_cast<uint32_t>(std::round(rotated_source_height * scale)));
  const uint32_t output_offset_x =
      output_width > scaled_width ? (output_width - scaled_width) / 2 : 0;
  const uint32_t output_offset_y =
      output_height > scaled_height ? (output_height - scaled_height) / 2 : 0;
  const size_t aligned_output_size = camera_preview_.output_buffer_size;
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_CAMERA_TYPE_OV5645)
  const ppa_srm_color_mode_t input_color_mode = PPA_SRM_COLOR_MODE_RGB565;
#elif defined(CONFIG_LILYGO_DEVICE_DRIVER_SCREEN_PIXEL_FORMAT_RGB888)
  const ppa_srm_color_mode_t input_color_mode = PPA_SRM_COLOR_MODE_RGB888;
#else
  const ppa_srm_color_mode_t input_color_mode = PPA_SRM_COLOR_MODE_RGB565;
#endif
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_SCREEN_PIXEL_FORMAT_RGB888)
  const ppa_srm_color_mode_t output_color_mode = PPA_SRM_COLOR_MODE_RGB888;
#else
  const ppa_srm_color_mode_t output_color_mode = PPA_SRM_COLOR_MODE_RGB565;
#endif
  PpaSrmImageConfig input = {
      .buffer = buffer,
      .pic_width = width,
      .pic_height = height,
      .block_width = width,
      .block_height = height,
      .block_offset_x = 0,
      .block_offset_y = 0,
      .color_mode = input_color_mode,
  };
  PpaSrmImageConfig output = {
      .buffer = camera_preview_.output_buffer.get(),
      .buffer_size = aligned_output_size,
      .pic_width = output_width,
      .pic_height = output_height,
      .block_width = output_width,
      .block_height = output_height,
      .block_offset_x = output_offset_x,
      .block_offset_y = output_offset_y,
      .color_mode = output_color_mode,
  };
  PpaSrmTransformConfig transform = {
      .rotation_angle =
          camera_utils::ToPreviewPpaRotation(output_rotation_angle),
      .scale_x = scale,
      .scale_y = scale,
      .mirror_y = driver_.screen_type() == device::ScreenType::kHi8561,
  };
  if (xSemaphoreTake(camera_preview_.output_mutex, pdMS_TO_TICKS(20)) !=
      pdTRUE) {
    return false;
  }
  if (camera_preview_.clear_output_frames_remaining > 0 ||
      output_offset_x > 0 || output_offset_y > 0) {
    std::memset(camera_preview_.output_buffer.get(), 0,
        camera_preview_.output_buffer_size);
    if (camera_preview_.clear_output_frames_remaining > 0) {
      --camera_preview_.clear_output_frames_remaining;
    }
  }
  const bool transformed =
      camera_preview_.ppa.Transform(input, output, transform);
  if (transformed) {
    camera_preview_.frame_sequence.fetch_add(1);
  }
  xSemaphoreGive(camera_preview_.output_mutex);
  return transformed;
}

}  // namespace lilygo_box::hal
