/*
 * @Description: 按需抓拍设备摄像头单帧并编码为 JPEG
 */
#include "app/camera_snapshot.h"

#include <algorithm>
#include <cstring>
#include <memory>

#include "base/logger.h"
#include "esp_heap_caps.h"
#include "esp_jpeg_enc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace lilygo_box::app {
namespace {

struct HeapFreeDeleter {
  void operator()(uint8_t* ptr) const {
    if (ptr != nullptr) {
      heap_caps_free(ptr);
    }
  }
};

using PsramBufferPtr = std::unique_ptr<uint8_t, HeapFreeDeleter>;

constexpr uint32_t kSnapshotPollIntervalMs = 20;
constexpr uint32_t kSnapshotTimeoutMs = 4000;
constexpr uint32_t kSnapshotMinReadySequence = 1;
constexpr uint8_t kSnapshotJpegQuality = 80;

}  // namespace

bool CaptureCameraSnapshotJpeg(hal::CameraProvider* camera,
                               std::vector<uint8_t>* out_jpeg,
                               uint32_t* out_width, uint32_t* out_height) {
  if (camera == nullptr || out_jpeg == nullptr) {
    return false;
  }
  out_jpeg->clear();

  hal::CameraPreviewFrameInfo info{};
  bool started_preview = false;
  auto stop_guard = [&](bool stop) {
    if (stop) {
      camera->StopCameraPreview();
    }
  };

  if (!camera->GetCameraRawFrameInfo(&info) || info.data_size == 0 ||
      info.width == 0 || info.height == 0) {
    if (!camera->StartCameraPreview()) {
      LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
          "Camera snapshot failed to start preview\n");
      return false;
    }
    started_preview = true;
    const TickType_t start_tick = xTaskGetTickCount();
    while (pdTICKS_TO_MS(xTaskGetTickCount() - start_tick) <
           kSnapshotTimeoutMs) {
      if (camera->GetCameraRawFrameInfo(&info) &&
          info.sequence >= kSnapshotMinReadySequence &&
          info.data_size > 0 && info.width > 0 && info.height > 0) {
        break;
      }
      vTaskDelay(pdMS_TO_TICKS(kSnapshotPollIntervalMs));
    }
  }

  if (info.data_size == 0 || info.width == 0 || info.height == 0) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Camera snapshot timed out waiting for frame\n");
    stop_guard(started_preview);
    return false;
  }

  const size_t bpp = info.bits_per_pixel / 8;
  if (bpp != 2 && bpp != 3) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Unsupported camera snapshot bpp: %lu\n",
        static_cast<unsigned long>(info.bits_per_pixel));
    stop_guard(started_preview);
    return false;
  }

  const size_t alloc_size = std::max<size_t>(info.data_size, 16);
  PsramBufferPtr raw_buf(static_cast<uint8_t*>(heap_caps_aligned_alloc(
      16, alloc_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
  if (!raw_buf) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Camera snapshot failed to allocate PSRAM raw buffer\n");
    stop_guard(started_preview);
    return false;
  }

  const bool copied =
      camera->CopyCameraRawFrame(raw_buf.get(), alloc_size, &info);
  stop_guard(started_preview);
  if (!copied || info.data_size == 0 || info.width == 0 || info.height == 0) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Camera snapshot failed to copy preview frame\n");
    return false;
  }

  const size_t row_bytes = static_cast<size_t>(info.width) * bpp;
  const size_t tight_size = row_bytes * static_cast<size_t>(info.height);
  if (info.stride > row_bytes && info.data_size >= tight_size) {
    for (uint32_t y = 1; y < info.height; ++y) {
      std::memmove(raw_buf.get() + static_cast<size_t>(y) * row_bytes,
          raw_buf.get() + static_cast<size_t>(y) * info.stride, row_bytes);
    }
  }

  jpeg_enc_config_t cfg = DEFAULT_JPEG_ENC_CONFIG();
  cfg.width = static_cast<int>(info.width);
  cfg.height = static_cast<int>(info.height);
  cfg.src_type =
      bpp == 2 ? JPEG_PIXEL_FORMAT_RGB565_LE : JPEG_PIXEL_FORMAT_RGB888;
  cfg.subsampling = JPEG_SUBSAMPLE_420;
  cfg.quality = kSnapshotJpegQuality;
  cfg.task_enable = false;

  jpeg_enc_handle_t enc = nullptr;
  if (jpeg_enc_open(&cfg, &enc) != JPEG_ERR_OK || enc == nullptr) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Camera snapshot jpeg_enc_open failed (%dx%d)\n", cfg.width, cfg.height);
    return false;
  }

  const size_t out_buf_size = std::max<size_t>(64 * 1024, tight_size / 2);
  PsramBufferPtr out_buf(static_cast<uint8_t*>(
      heap_caps_malloc(out_buf_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
  int out_size = 0;
  const jpeg_error_t enc_err = out_buf
      ? jpeg_enc_process(enc, raw_buf.get(), static_cast<int>(tight_size),
            out_buf.get(), static_cast<int>(out_buf_size), &out_size)
      : JPEG_ERR_NO_MEM;
  jpeg_enc_close(enc);

  if (enc_err != JPEG_ERR_OK || out_size <= 0) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Camera snapshot jpeg_enc_process failed: %d\n",
        static_cast<int>(enc_err));
    return false;
  }

  out_jpeg->assign(out_buf.get(), out_buf.get() + out_size);
  if (out_width != nullptr) *out_width = info.width;
  if (out_height != nullptr) *out_height = info.height;
  return true;
}

}  // namespace lilygo_box::app
