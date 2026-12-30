/*
 * @Description: 内置通知提示音 MP3 流式解码播放实现
 */
#include "audio/notification_sound.h"

#include <algorithm>
#include <memory>
#include <new>

#include "audio/notification_sound_data.h"
#include "base/logger.h"
#include "esp_mp3_dec.h"

namespace lilygo_box::audio {
namespace {

constexpr size_t kInitialPcmBufferBytes = 4 * 1024;
constexpr size_t kMaxPcmBufferBytes = 16 * 1024;

struct Mp3DecoderGuard {
  void* handle = nullptr;
  ~Mp3DecoderGuard() {
    if (handle != nullptr) {
      esp_mp3_dec_close(handle);
    }
  }
};

}  // namespace

size_t NotificationSoundTotalPcmBytes() { return kNotificationSoundPcmBytes; }

bool PlayNotificationSound(size_t chunk_bytes, void* context,
    NotificationPcmWriteFn write_fn, NotificationStopCheckFn should_stop,
    size_t* bytes_written) {
  if (bytes_written != nullptr) {
    *bytes_written = 0;
  }
  if (write_fn == nullptr || chunk_bytes == 0) {
    return false;
  }

  Mp3DecoderGuard decoder;
  if (esp_mp3_dec_open(nullptr, 0, &decoder.handle) != ESP_AUDIO_ERR_OK ||
      decoder.handle == nullptr) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Unable to open private MP3 decoder for notification sound\n");
    return false;
  }

  size_t pcm_capacity = kInitialPcmBufferBytes;
  std::unique_ptr<uint8_t[]> pcm_buffer(
      new (std::nothrow) uint8_t[pcm_capacity]);
  if (pcm_buffer == nullptr) {
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Notification sound PCM buffer allocation failed\n");
    return false;
  }

  size_t offset = 0;
  size_t total_written = 0;
  while (offset < kNotificationSoundMp3Size &&
         (should_stop == nullptr || !should_stop(context))) {
    esp_audio_dec_in_raw_t input = {
        .buffer = const_cast<uint8_t*>(kNotificationSoundMp3 + offset),
        .len = static_cast<uint32_t>(kNotificationSoundMp3Size - offset),
        .consumed = 0,
        .frame_recover = ESP_AUDIO_DEC_RECOVERY_NONE,
    };
    esp_audio_dec_out_frame_t output = {
        .buffer = pcm_buffer.get(),
        .len = static_cast<uint32_t>(pcm_capacity),
        .needed_size = 0,
        .decoded_size = 0,
    };
    esp_audio_dec_info_t info = {};
    const esp_audio_err_t err =
        esp_mp3_dec_decode(decoder.handle, &input, &output, &info);
    if (err == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH &&
        output.needed_size > pcm_capacity &&
        output.needed_size <= kMaxPcmBufferBytes) {
      pcm_capacity = output.needed_size;
      pcm_buffer.reset(new (std::nothrow) uint8_t[pcm_capacity]);
      if (pcm_buffer == nullptr) {
        return false;
      }
      continue;
    }
    if (err != ESP_AUDIO_ERR_OK) {
      LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
          "Notification MP3 decode failed: err=%d offset=%u\n",
          static_cast<int>(err), static_cast<unsigned int>(offset));
      return false;
    }
    if (input.consumed == 0 && output.decoded_size == 0) {
      break;
    }
    offset += input.consumed;

    size_t pcm_offset = 0;
    while (pcm_offset < output.decoded_size &&
           (should_stop == nullptr || !should_stop(context))) {
      const size_t write_size = std::min(
          chunk_bytes, static_cast<size_t>(output.decoded_size) - pcm_offset);
      const size_t written =
          write_fn(context, output.buffer + pcm_offset, write_size);
      if (written == 0) {
        LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
            "Notification PCM write failed: written=%u\n",
            static_cast<unsigned int>(total_written));
        return false;
      }
      pcm_offset += written;
      total_written += written;
      if (bytes_written != nullptr) {
        *bytes_written = total_written;
      }
    }
  }

  return true;
}

}  // namespace lilygo_box::audio
