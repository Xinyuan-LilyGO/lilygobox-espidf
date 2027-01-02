/*
 * @Description: 音频焦点仲裁与 AI 语音/本地音乐/CIT 互斥会话管理实现
 */
#include "app/audio_session_manager.h"

#include "base/logger.h"

namespace lilygo_box::app {

void AudioSessionManager::SetAudioProvider(hal::AudioProvider* audio) {
  std::lock_guard<std::mutex> lock(mutex_);
  audio_ = audio;
}

void AudioSessionManager::SetMusicHooks(MusicHooks hooks) {
  std::lock_guard<std::mutex> lock(mutex_);
  music_hooks_ = std::move(hooks);
}

AudioFocusAcquireResult AudioSessionManager::AcquireAiVoice(
    const hal::AudioStreamConfig& config) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (audio_ == nullptr) return AudioFocusAcquireResult::kUnsupported;
  if (owner_ == AudioFocusOwner::kCitLocked) {
    return AudioFocusAcquireResult::kBusyCit;
  }
  if (owner_ == AudioFocusOwner::kAiVoice) {
    return AudioFocusAcquireResult::kGranted;
  }
  if (owner_ == AudioFocusOwner::kCastAudio) {
    audio_->CloseAudioStream();
    owner_ = AudioFocusOwner::kNone;
  }

  paused_music_for_ai_ = false;
  const bool music_active =
      owner_ == AudioFocusOwner::kMusic ||
      (music_hooks_.is_playing && music_hooks_.is_playing());
  if (music_active) {
    if (music_hooks_.pause_for_focus && music_hooks_.pause_for_focus()) {
      paused_music_for_ai_ = true;
    } else {
      LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
          "Failed to pause music for AI voice focus\n");
      return AudioFocusAcquireResult::kBusyHardware;
    }
  }

  if (owner_ == AudioFocusOwner::kTonePreview) {
    audio_->StopSpeakerToneLoop();
  }

  if (!audio_->OpenAudioStream(config)) {
    if (paused_music_for_ai_ && music_hooks_.resume_from_focus) {
      music_hooks_.resume_from_focus();
    }
    paused_music_for_ai_ = false;
    return AudioFocusAcquireResult::kBusyHardware;
  }

  owner_ = AudioFocusOwner::kAiVoice;
  return AudioFocusAcquireResult::kGranted;
}

void AudioSessionManager::ReleaseAiVoice() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (owner_ != AudioFocusOwner::kAiVoice) return;
  if (audio_ != nullptr) {
    audio_->CloseAudioStream();
  }
  owner_ = AudioFocusOwner::kNone;
  if (paused_music_for_ai_) {
    paused_music_for_ai_ = false;
    if (music_hooks_.resume_from_focus && music_hooks_.resume_from_focus()) {
      owner_ = AudioFocusOwner::kMusic;
    }
  }
}

AudioFocusAcquireResult AudioSessionManager::AcquireCastAudio(
    const hal::AudioStreamConfig& config) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (audio_ == nullptr) return AudioFocusAcquireResult::kUnsupported;
  if (owner_ == AudioFocusOwner::kCitLocked) {
    return AudioFocusAcquireResult::kBusyCit;
  }
  if (owner_ == AudioFocusOwner::kAiVoice) {
    return AudioFocusAcquireResult::kBusyHardware;
  }
  if (owner_ == AudioFocusOwner::kCastAudio) {
    return AudioFocusAcquireResult::kGranted;
  }
  const bool music_active =
      owner_ == AudioFocusOwner::kMusic ||
      (music_hooks_.is_playing && music_hooks_.is_playing());
  if (music_active) {
    if (music_hooks_.pause_for_focus) {
      music_hooks_.pause_for_focus();
    }
  }
  if (owner_ == AudioFocusOwner::kTonePreview) {
    audio_->StopSpeakerToneLoop();
  }
  if (!audio_->OpenAudioStream(config)) {
    return AudioFocusAcquireResult::kBusyHardware;
  }
  owner_ = AudioFocusOwner::kCastAudio;
  return AudioFocusAcquireResult::kGranted;
}

void AudioSessionManager::ReleaseCastAudio() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (owner_ != AudioFocusOwner::kCastAudio) return;
  if (audio_ != nullptr) {
    audio_->CloseAudioStream();
  }
  owner_ = AudioFocusOwner::kNone;
}

bool AudioSessionManager::TryAcquireMusic() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (owner_ == AudioFocusOwner::kCitLocked ||
      owner_ == AudioFocusOwner::kAiVoice ||
      owner_ == AudioFocusOwner::kCastAudio) {
    return false;
  }
  owner_ = AudioFocusOwner::kMusic;
  paused_music_for_ai_ = false;
  return true;
}

void AudioSessionManager::ReleaseMusic() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (owner_ == AudioFocusOwner::kMusic) {
    owner_ = AudioFocusOwner::kNone;
  }
}

bool AudioSessionManager::TryAcquireCit() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (owner_ == AudioFocusOwner::kAiVoice ||
      owner_ == AudioFocusOwner::kCastAudio) {
    if (audio_ != nullptr) audio_->CloseAudioStream();
  }
  paused_music_for_ai_ = false;
  owner_ = AudioFocusOwner::kCitLocked;
  return true;
}

void AudioSessionManager::ReleaseCit() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (owner_ == AudioFocusOwner::kCitLocked) {
    owner_ = AudioFocusOwner::kNone;
  }
}

AudioFocusOwner AudioSessionManager::CurrentOwner() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return owner_;
}

bool AudioSessionManager::IsAiVoiceActive() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return owner_ == AudioFocusOwner::kAiVoice;
}

bool AudioSessionManager::IsMusicPausedForAi() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return paused_music_for_ai_;
}

void AudioSessionManager::RequestResumeMusicAfterAi() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (owner_ == AudioFocusOwner::kAiVoice) {
    paused_music_for_ai_ = true;
  }
}

void AudioSessionManager::CancelPausedMusicResume() {
  std::lock_guard<std::mutex> lock(mutex_);
  paused_music_for_ai_ = false;
}

}  // namespace lilygo_box::app
