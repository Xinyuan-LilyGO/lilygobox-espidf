/*
 * @Description: 音频焦点仲裁与 AI 语音/本地音乐/CIT 互斥会话管理
 */
#pragma once

#include <functional>
#include <mutex>

#include "hal/providers/audio_provider.h"

namespace lilygo_box::app {

enum class AudioFocusOwner {
  kNone,
  kTonePreview,
  kMusic,
  kAiVoice,
  kCastAudio,
  kCitLocked,
};

enum class AudioFocusAcquireResult {
  kGranted,
  kBusyCit,
  kBusyHardware,
  kUnsupported,
};

class AudioSessionManager {
 public:
  struct MusicHooks {
    std::function<bool()> is_playing;
    std::function<bool()> pause_for_focus;
    std::function<bool()> resume_from_focus;
  };

  void SetAudioProvider(hal::AudioProvider* audio);
  void SetMusicHooks(MusicHooks hooks);

  AudioFocusAcquireResult AcquireAiVoice(const hal::AudioStreamConfig& config);
  void ReleaseAiVoice();

  AudioFocusAcquireResult AcquireCastAudio(
      const hal::AudioStreamConfig& config);
  void ReleaseCastAudio();

  bool TryAcquireMusic();
  void ReleaseMusic();

  bool TryAcquireCit();
  void ReleaseCit();

  AudioFocusOwner CurrentOwner() const;
  bool IsAiVoiceActive() const;
  bool IsMusicPausedForAi() const;
  void RequestResumeMusicAfterAi();
  void CancelPausedMusicResume();

 private:
  mutable std::mutex mutex_;
  hal::AudioProvider* audio_ = nullptr;
  MusicHooks music_hooks_;
  AudioFocusOwner owner_ = AudioFocusOwner::kNone;
  bool paused_music_for_ai_ = false;
};

}  // namespace lilygo_box::app
