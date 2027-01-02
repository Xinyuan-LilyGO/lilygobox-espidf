/*
 * @Description: AW86224 触觉反馈公共控制器接口
 */
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>

namespace cpp_bus_driver {
class Aw862xx;
}

namespace lilygo_box::hal {

class Aw86224HapticController final {
 public:
  struct Callbacks {
    // 确保板载 AW86224 已完成初始化，未就绪时尝试重新初始化。
    std::function<bool()> ensure_ready;
    // 获取板载 AW86224 芯片驱动指针。
    std::function<cpp_bus_driver::Aw862xx*()> get_chip;
    // 播放完成后让 AW86224 进入待机模式。
    std::function<bool()> set_standby;
  };

  explicit Aw86224HapticController(Callbacks callbacks);

  Aw86224HapticController(const Aw86224HapticController&) = delete;
  Aw86224HapticController& operator=(const Aw86224HapticController&) = delete;

  /**
   * @brief 读取可用 RAM 触觉反馈波形数量
   * @param waveform_count 波形数量输出地址
   * @return 读取成功返回 true，否则返回 false
   */
  bool ReadWaveformCount(uint8_t* waveform_count);

  /**
   * @brief 异步播放指定触觉反馈波形
   * @param waveform_sequence_number RAM 波形 sequence 编号
   * @param loop_count 播放循环次数，范围 1~16
   * @param gain 振动增益，范围 0~255
   * @param auto_brake true 表示启用自动制动，false 表示关闭自动制动
   * @return 播放任务启动成功返回 true，否则返回 false
   */
  bool PlayWaveform(uint8_t waveform_sequence_number, uint8_t loop_count,
      uint8_t gain, bool auto_brake);

  /**
   * @brief 查询异步振动播放任务是否仍在运行
   * @return 运行中返回 true，否则返回 false
   */
  bool IsRunning() const { return running_.load(); }

 private:
  static void PlaybackTaskEntry(void* context);
  void RunPlaybackTask();
  bool EnsureHardwareReady();

  Callbacks callbacks_;
  std::atomic<bool> running_{false};
  std::atomic<uint8_t> waveform_sequence_number_{1};
  std::atomic<uint8_t> loop_count_{1};
  std::atomic<uint8_t> gain_{0x80};
  std::atomic<bool> auto_brake_{true};
  std::atomic<uint32_t> last_preview_ms_{0};
  bool ram_playback_configured_ = false;
  uint8_t configured_sequence_number_ = 0;
  uint8_t configured_loop_count_ = 0;
  uint8_t configured_gain_ = 0;
  bool configured_auto_brake_ = true;
};

}  // namespace lilygo_box::hal
