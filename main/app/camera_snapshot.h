/*
 * @Description: 按需抓拍设备摄像头单帧并编码为 JPEG（全流程使用 PSRAM 缓冲）
 */
#pragma once

#include <cstdint>
#include <vector>

#include "hal/providers/camera_provider.h"

namespace lilygo_box::app {

bool CaptureCameraSnapshotJpeg(hal::CameraProvider* camera,
                               std::vector<uint8_t>* out_jpeg,
                               uint32_t* out_width, uint32_t* out_height);

}  // namespace lilygo_box::app
