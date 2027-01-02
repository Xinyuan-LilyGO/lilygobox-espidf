/*
 * @Description: T-Glasses-P4 硬件抽象接口，不提供触摸和扩展外设
 */
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "audio/mp3_decoder.h"
#include "device/t_glasses_p4/driver.h"
#include "esp_cam_sensor_types.h"
#include "esp_timer.h"
#include "esp_wifi_types.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/ppa/ppa_srm_helper.h"
#include "hal/providers/providers.h"
#include "hal/providers/relative_encoder.h"
#include "hal/usb/usb_storage_manager.h"

namespace lilygo_box::hal {

using TGlassesP4BoardDriver = lilygo_device_driver::TGlassesP4Driver;

class TGlassesP4Device final : public ScreenProvider,
                               public EncoderProvider,
                               public DeviceProvider,
                               public DeviceDiagnosticsProvider,
                               public DeviceInfoProvider,
                               public ImuProvider,
                               public AudioProvider,
                               public HapticProvider,
                               public CameraProvider,
                               public BatteryManagementProvider,
                               public RadioProvider,
                               public RtcProvider,
                               public WifiProvider,
                               public StorageProvider,
                               private audio::PcmOutput {
 public:
  TGlassesP4Device();

  ScreenProvider* TouchProvider() override { return nullptr; }
  bool ReadEncoder(EncoderInput* input) override;

  bool InitDevice() override;

  PowerOffAction RequestPowerOff() override;

  PowerOffAction RequestPowerOffFromChargingScreen() override;

  bool SupportsPowerOffCharging() const override { return true; }

  PowerOffBootAction ResolvePowerOffBoot(bool power_off_requested) override;

  bool CutBatteryPowerForShutdown() override;

  bool ReadPowerButtonPressed(bool* pressed) override;

  bool ReadVolumeUpButtonPressed(bool* pressed) override;

  bool ReadVolumeDownButtonPressed(bool* pressed) override;

  bool ReadDeviceInfo(DeviceInfo* info) override;

  int ScreenWidth() const override;

  int ScreenHeight() const override;

  int ScreenBitsPerPixel() const override;

  int ScreenBaseRotationAngle() const override;

  bool ReadHapticWaveformCount(uint8_t* waveform_count) override;

  bool PlayHapticWaveform(uint8_t waveform_sequence_number, uint8_t loop_count,
                          uint8_t gain, bool auto_brake) override;

  bool PlaySpeakerTone(size_t* bytes_written) override;

  bool StartSpeakerTone() override;

  bool StartSpeakerToneLoop() override;

  bool StopSpeakerToneLoop() override;

  bool SetSpeakerVolumePercent(int percent) override;

  bool ReadSpeakerToneStatus(SpeakerStatus* status) override;

  bool StartAudioFile(const char* path, uint32_t duration_ms) override;

  bool PauseAudioFile() override;

  bool ResumeAudioFile() override;

  bool SeekAudioFile(uint32_t position_ms) override;

  bool StopAudioFile() override;

  bool ReadAudioFileStatus(AudioFilePlaybackStatus* status) override;

  bool StartMicrophone() override;

  bool StopMicrophone() override;

  bool SetAudioAdcToDac(bool enable) override;

  bool ReadMicrophoneStatus(MicrophoneStatus* status) override;

  bool OpenAudioStream(const AudioStreamConfig& config) override;

  void CloseAudioStream() override;

  size_t ReadMicPcm(int16_t* mono_samples, size_t max_samples) override;

  bool SupportsMicReferenceCapture() const override { return true; }
  size_t ReadMicWithReferencePcm(int16_t* interleaved_mic_ref,
                                 size_t max_frames) override;

  bool WriteSpeakerPcm(const int16_t* mono_samples,
                       size_t sample_count) override;

  bool StartCameraPreview() override;

  CameraError GetCameraPreviewError() const override;

  void RequestCameraPreviewStop() override;

  bool StopCameraPreview() override;

  bool GetCameraPreviewFrameInfo(CameraPreviewFrameInfo* info) override;

  bool CopyCameraPreviewFrame(uint8_t* buffer, size_t buffer_size,
                              CameraPreviewFrameInfo* info) override;

  bool GetCameraRawFrameInfo(CameraPreviewFrameInfo* info) override;

  bool CopyCameraRawFrame(uint8_t* buffer, size_t buffer_size,
                          CameraPreviewFrameInfo* info) override;

  bool RegisterScreenDisplayCallbacks(
      const ScreenProviderDisplayCallbacks& callbacks) override;

  bool WriteScreenPixels(int x_start, int y_start, int x_end, int y_end,
                         const void* pixels) override;

  bool ReadScreenTouch(TouchPoint* point) override;

  bool ReadScreenTouchPoints(TouchPoint* points, size_t max_points,
                             size_t* point_count) override;

  bool ReadDeviceDiagnostics(DeviceDiagnostics* diagnostics) override;

  bool ReadBatteryManagementStatus(BatteryManagementStatus* status) override;

  bool ReadBatteryLevel(int* percent) override;

  BatteryCapacityRange GetBatteryCapacityRange() const override;

  bool SetBatteryCapacityMah(int capacity_mah) override;

  bool ReadRtcStatus(RtcStatus* status) override;

  bool WriteRtcUnixTime(int64_t unix_time) override;

  bool ReadRadioCapabilities(RadioCapabilities* capabilities) override;

  bool ActivateRadio(const RadioConfig& config) override;

  bool DeactivateRadio() override;

  bool SendRadio(const uint8_t* data, size_t size,
                 uint64_t request_token) override;

  bool PollRadioEvent(RadioEvent* event) override;

  bool ReadRadioStatus(RadioStatus* status) override;

  bool SetImuEnabled(bool enabled) override;

  bool ReadImuStatus(ImuStatus* status) override;

  float ConvertImuHeading(float yaw_deg) const override;

  bool SetWifiEnabled(bool enabled) override;

  bool StartWifiScan() override;

  bool ReadWifiScanStatus(WifiScanStatus* status) override;

  bool ConnectWifi(const char* ssid, const char* password) override;

  bool CancelWifiConnection() override;

  bool RequestWifiInternetCheck() override;

  bool StartWifiTimeTest() override;

  bool StopWifiTimeTest() override;

  bool ReadWifiStatus(WifiStatus* status) override;

  void RefreshWifiSignal() override;

  bool EnsureSdCardMounted() override;

  bool UnmountSdCard() override;

  bool IsSdCardMounted() const override;

  const char* SdCardBasePath() const override;

  bool StartUsbStorage() override;

  bool StopUsbStorage() override;

  void RequestStopUsbStorageIfIdle() override;

  bool ReadUsbStorageSnapshot(UsbStorageSnapshot* snapshot) const override;

  bool SetScreenBrightnessPercent(int percent) override;

  bool FadeScreenBrightnessPercent(int target_percent,
                                   uint32_t duration_ms) override;

  bool EnterDeviceSleep(bool deep_sleep = false) override;

  bool ExitDeviceSleep(bool deep_sleep = false) override;

 private:
  RelativeEncoderStepper encoder_stepper_;
  enum class CameraStartupAttemptResult : uint8_t {
    kSuccess,
    kStop,
    kPowerCycle,
  };

  enum class AuxiliaryAudioOutput : uint8_t {
    kNone,
    kSpeakerTone,
    kMicrophoneLoopback,
  };

  static constexpr int kScreenReadyTimeoutMs = 5000;
  static constexpr int kScreenReadyPollMs = 20;
  static constexpr int kPowerOffTaskTimeoutMs = 5000;
  static constexpr int kPowerOffTaskPollMs = 20;

  bool InitializePowerButton();

  bool InitializeVolumeButtons();

  bool IsPowerButtonHeldForStartup();

  void WaitForPowerButtonRelease();

  bool ConfigurePowerOffWakeSources();

  bool ConfigureDeepSleepGpioIsolation();

  PowerOffBootAction PreparePowerOffDeepSleep();
  PowerOffBootAction PreparePowerOffShippingMode();

  PowerOffAction RequestPowerOffInternal(bool prepare_device_services);

  bool WaitForScreenReady();

  bool PrepareForPowerOff();

  bool WaitForPowerOffTasks();

  static void SpeakerPlaybackTaskEntry(void* context);
  static void AudioFilePlaybackTaskEntry(void* context);

  static void PausedAudioSpeakerToneTaskEntry(void* context);

  void RunSpeakerPlaybackTask();

  bool StartPausedAudioSpeakerTone(bool loop_enabled);

  void RunPausedAudioSpeakerToneTask();

  bool TryAcquireAuxiliaryAudioOutput(AuxiliaryAudioOutput output);

  void ReleaseAuxiliaryAudioOutput(AuxiliaryAudioOutput output);

  bool WaitForPausedAudioFile();

  bool UpdateAudioCodecOperatingMode();

  bool Configure(uint32_t sample_rate_hz, uint8_t channel_count,
                 uint8_t bits_per_sample) override;

  bool WaitUntilReady() override;

  bool TakeSeekRequest(uint32_t* position_ms) override;

  bool Write(const uint8_t* data, size_t size) override;

  void UpdateProgress(uint32_t elapsed_ms) override;

  static void HapticPlaybackTaskEntry(void* context);

  void RunHapticPlaybackTask();

  static void MicrophoneCaptureTaskEntry(void* context);

  void RunMicrophoneCaptureTask();

  static void CameraPreviewTaskEntry(void* context);

  void RunCameraPreviewTask();

  bool WaitForCameraSensorReady(TickType_t startup_tick);

  bool InitializeCameraPreview();

  CameraStartupAttemptResult InitializeCameraPreviewAttempt(
      TickType_t startup_tick);

  void DeinitializeCameraPreview();

  bool RenderCameraFrame(uint8_t* buffer, uint32_t width, uint32_t height);

  static void WifiInitTaskEntry(void* context);

  static esp_err_t WifiCoprocessorResetCallback(void* context, bool level);

  static void WifiScanTaskEntry(void* context);

  static void WifiConnectTaskEntry(void* context);

  void RunWifiInitTask();

  void RunWifiScanTask();

  void RunWifiConnectTask();

  bool WaitForWifiHardwareReady();

  int InitializeWifiStack();

  int PrepareWifiStation();

  void CopyWifiScanResultsFromDriver();

  int StartWifiTimeTestInternal();

  int StartWifiSntp();

  void StopWifiInternetCheck();

  int StartWifiSntpAttemptTimer();

  static void WifiSntpAttemptTimerCallback(void* argument);

  void SetWifiFailure(int error);

  static void WifiEventHandler(void* arg, const char* event_base,
                               int32_t event_id, void* event_data);

  static void WifiGotIpEventHandler(void* arg, const char* event_base,
                                    int32_t event_id, void* event_data);

  struct SpeakerState {
    enum class PlaybackKind {
      kNone,
      kTone,
      kToneLoop,
      kAudioFile,
    };

    std::atomic<bool> running{false};
    std::atomic<bool> completed{false};
    std::atomic<bool> success{false};
    std::atomic<size_t> bytes_written{0};
    std::atomic<size_t> total_bytes{0};
    std::atomic<bool> loop_enabled{false};
    std::atomic<bool> stop_requested{false};
    std::atomic<PlaybackKind> playback_kind{PlaybackKind::kNone};
    std::atomic<bool> paused{false};
    std::atomic<bool> pause_acknowledged{false};
    std::atomic<bool> tone_overlay_running{false};
    std::atomic<bool> tone_overlay_loop_enabled{false};
    std::atomic<bool> tone_overlay_stop_requested{false};
    std::atomic<AuxiliaryAudioOutput> auxiliary_output{
        AuxiliaryAudioOutput::kNone};
    std::atomic<AudioFilePlaybackState> file_state{
        AudioFilePlaybackState::kStopped};
    std::atomic<uint32_t> elapsed_ms{0};
    std::atomic<uint32_t> duration_ms{0};
    std::atomic<bool> seek_requested{false};
    std::atomic<uint32_t> seek_position_ms{0};
    std::atomic<uint32_t> sample_rate_hz{44100};
    std::atomic<int> volume_percent{100};
    char audio_file_path[512] = {};
  };

  struct HapticState {
    std::atomic<bool> running{false};
    std::atomic<uint8_t> waveform_sequence_number{1};
    std::atomic<uint8_t> loop_count{1};
    std::atomic<uint8_t> gain{255};
    std::atomic<bool> auto_brake{true};
    bool ram_playback_configured = false;
    uint8_t configured_sequence_number = 0;
    uint8_t configured_loop_count = 0;
    uint8_t configured_gain = 0;
    bool configured_auto_brake = false;
    std::atomic<uint32_t> last_preview_ms{0};
  };

  struct MicrophoneState {
    std::atomic<bool> running{false};
    std::atomic<bool> stop_requested{false};
    std::atomic<bool> adc_to_dac_enabled{false};
    std::atomic<int> level_percent{0};
    std::atomic<int> peak_sample{0};
    std::atomic<size_t> bytes_read{0};
  };

  struct HeapCapsBufferDeleter {
    void operator()(uint8_t* pointer) const;
  };

  struct CameraPreviewState {
    std::atomic<bool> video_system_initialized{false};
    std::atomic<bool> startup_in_progress{false};
    std::atomic<CameraError> error{CameraError::kNone};
    esp_cam_sensor_format_t sensor_format{};
    std::atomic<bool> initialized{false};
    std::atomic<bool> task_active{false};
    std::atomic<bool> running{false};
    std::atomic<bool> stop_requested{false};
    int video_fd = -1;
    uint32_t frame_width = 0;
    uint32_t frame_height = 0;
    size_t frame_buffer_sizes[2] = {};
    void* frame_buffers[2] = {};
    SemaphoreHandle_t output_mutex = nullptr;
    std::unique_ptr<uint8_t, HeapCapsBufferDeleter> output_buffer;
    size_t output_buffer_size = 0;
    uint32_t output_width = 0;
    uint32_t output_height = 0;
    uint32_t output_stride = 0;
    int output_rotation_angle = 0;
    uint32_t clear_output_frames_remaining = 0;
    uint32_t warmup_frames_remaining = 0;
    std::atomic<uint32_t> frame_sequence{0};
    uint8_t* raw_capture_buffer = nullptr;
    size_t raw_capture_buffer_size = 0;
    bool raw_capture_done = false;
    CameraPreviewFrameInfo raw_capture_info{};
    PpaSrmHelper ppa;
  };

  struct WifiState {
    portMUX_TYPE link_cache_lock = portMUX_INITIALIZER_UNLOCKED;
    char connected_ssid[kWifiSsidMaxLength + 1] = {};
    uint32_t link_generation = 0;
    std::atomic<bool> hosted_bridge_initialized{false};
    std::atomic<bool> init_task_running{false};
    std::atomic<bool> driver_initialized{false};
    std::atomic<bool> running{false};
    std::atomic<bool> connected{false};
    std::atomic<bool> got_ip{false};
    std::atomic<bool> start_failed{false};
    std::atomic<int> retry_count{0};
    std::atomic<int> last_error{0};
    std::atomic<int> disconnect_reason{0};
    std::atomic<int> rssi{0};
    std::atomic<int> channel{0};
    std::atomic<uint64_t> mac_address{0};
    std::atomic<uint32_t> ip_address{0};
    std::atomic<uint32_t> netmask{0};
    std::atomic<uint32_t> gateway{0};
    std::atomic<uint32_t> connection_generation{0};
    void* netif = nullptr;
    std::atomic<bool> scan_running{false};
    std::atomic<bool> scan_task_running{false};
    std::atomic<bool> scan_failed{false};
    std::atomic<uint32_t> scan_generation{0};
    std::atomic<size_t> scan_network_count{0};
    WifiNetworkInfo scan_networks[kMaxWifiScanNetworkCount] = {};
    SemaphoreHandle_t scan_results_mutex = nullptr;
    std::atomic<bool> stop_requested{false};
    std::atomic<bool> scan_requested{false};
    std::atomic<bool> connect_task_running{false};
    std::atomic<bool> connect_cancel_requested{false};
    char connect_ssid[kWifiSsidMaxLength + 1] = {};
    char connect_password[kWifiPasswordMaxLength + 1] = {};
  };

  struct WifiTimeTestState {
    std::atomic<bool> requested{false};
    std::atomic<bool> active{false};
    std::atomic<bool> sync_started{false};
    std::atomic<bool> synced{false};
    std::atomic<int64_t> sntp_unix_time{0};
    std::atomic<int64_t> sntp_sync_monotonic_ms{0};
    std::atomic<int> sntp_attempt_count{0};
    esp_timer_handle_t sntp_attempt_timer = nullptr;
    bool previous_running = false;
    bool previous_connected = false;
    bool previous_mode_valid = false;
    bool previous_sta_config_valid = false;
    wifi_mode_t previous_mode = WIFI_MODE_NULL;
    wifi_config_t previous_sta_config = {};
  };

  struct RadioState {
    SemaphoreHandle_t mutex = nullptr;
    uint32_t active_client_token = 0;
    uint64_t transmit_request_token = 0;
    int64_t transmit_deadline_us = 0;
    LoraRadioConfig lora_config;
    bool active = false;
    bool transmitting = false;
    bool chip_error = false;
  };

  struct ImuState {
    SemaphoreHandle_t mutex = nullptr;
    bool configured = false;
    float acceleration[3] = {};
    float angular_velocity[3] = {};
    bool angular_velocity_ready = false;
    float magnetic_field[3] = {};
    bool acceleration_ready = false;
    bool magnetic_field_ready = false;
    bool magnetic_configured = false;
    float acceleration_scale = 0;
    float angular_velocity_scale = 0;
    float magnetic_field_scale = 0;
  };

  static void Bhi260apAccelerationCallback(
      const struct bhy2_fifo_parse_data_info* callback_info, void* context);

  static void Bhi260apAngularVelocityCallback(
      const struct bhy2_fifo_parse_data_info* callback_info, void* context);

  static void Bhi260apMagneticFieldCallback(
      const struct bhy2_fifo_parse_data_info* callback_info, void* context);

  TGlassesP4BoardDriver& driver_;
  std::unique_ptr<cpp_bus_driver::PlatformHal> tool_;
  UsbStorageManager usb_storage_manager_;
  ScreenProviderDisplayCallbacks display_callbacks_;
  bool power_button_initialized_ = false;
  std::atomic<int> battery_capacity_mah_{
      lilygo_device_driver::t_glasses_p4::device::bq27220::kBatteryCapacityMah};
  bool volume_buttons_initialized_ = false;
  SpeakerState speaker_;
  HapticState haptic_;
  MicrophoneState microphone_;
  CameraPreviewState camera_preview_;
  WifiState wifi_;
  WifiTimeTestState wifi_time_test_;
  RadioState radio_;
  ImuState imu_;
  std::atomic<bool> imu_enabled_{false};
  bool screen_sleeping_ = false;
  int brightness_percent_ = 0;
  std::atomic<bool> audio_stream_active_{false};
  std::atomic<bool> audio_tone_active_{false};
  std::atomic<bool> audio_codec_active_{false};
};

}  // 命名空间 lilygo_box::hal
