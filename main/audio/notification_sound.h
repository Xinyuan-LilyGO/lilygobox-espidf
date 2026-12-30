/*
 * @Description: 内置通知提示音 MP3 流式解码播放辅助接口
 */
#pragma once

#include <cstddef>
#include <cstdint>

namespace lilygo_box::audio {

using NotificationPcmWriteFn = size_t (*)(
    void* context, const uint8_t* data, size_t size);
using NotificationStopCheckFn = bool (*)(void* context);

/**
 * @brief 获取内置提示音估算的解码后 PCM 字节总数（用于进度状态）
 */
size_t NotificationSoundTotalPcmBytes();

/**
 * @brief 使用私有 MP3 解码器解码并输出内置通知提示音（不占用全局解码器注册表）
 * @param chunk_bytes 每次写入输出回调的最大字节数
 * @param context 传递给回调函数的不透明上下文指针
 * @param write_fn PCM 输出回调，返回实际写入字节数（0 表示失败）
 * @param should_stop 停止检查回调，返回 true 时中止播放
 * @param bytes_written 可选，实时更新已写入 PCM 字节数
 * @return 播放正常完成或被主动停止返回 true，初始化或写入失败返回 false
 */
bool PlayNotificationSound(size_t chunk_bytes, void* context,
    NotificationPcmWriteFn write_fn, NotificationStopCheckFn should_stop,
    size_t* bytes_written);

}  // namespace lilygo_box::audio
