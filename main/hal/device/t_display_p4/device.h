/*
 * @Description: T-Display-P4 设备及硬件 Provider 适配接口
 */
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

#include "audio/mp3_decoder.h"
#include "device/t_display_p4/driver.h"
#include "esp_cam_sensor_types.h"
#include "esp_timer.h"
#include "esp_wifi_types.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/device/common/gnss_utils.h"
#include "hal/ppa/ppa_srm_helper.h"
#include "hal/device/common/axp517_charge_filter.h"
#include "hal/providers/providers.h"
#include "hal/usb/usb_storage_manager.h"
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_DEVICE_VERSION_V2)
#include "hal/usb/ethernet/usb_ethernet_manager.h"
#endif

namespace lilygo_box::hal {
class TDisplayP4Device final : public ScreenProvider,
                               public DeviceProvider,
                               public DeviceDiagnosticsProvider,
                               public DeviceInfoProvider,
                               public GpsProvider,
                               public ImuProvider,
                               public AudioProvider,
                               public HapticProvider,
                               public CameraProvider,
                               public BatteryManagementProvider,
                               public RtcProvider,
                               public RadioProvider,
                               public KeyboardExpansionProvider,
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_DEVICE_VERSION_V2)
                               public OtgProvider,
#endif
                               public NfcProvider,
                               public EthernetProvider,
                               public WifiProvider,
                               public StorageProvider,
                               private audio::PcmOutput {
 public:
  /**
   * @brief 构造 T-Display-P4 Provider 并创建共享状态同步资源
   */
  TDisplayP4Device();

  /**
   * @brief 初始化 T-Display-P4 到屏幕可用状态
   * @return 初始化成功返回 true，否则返回 false
   */
  bool InitDevice() override;

#if defined(CONFIG_LILYGO_DEVICE_DRIVER_DEVICE_VERSION_V2)
  /**
   * @brief 设置 Type-A 供电，并允许 Type-C 按连接角色反向供电
   * @param enabled true 开启供电，false 关闭供电
   * @return 设置成功返回 true，否则返回 false
   */
  bool SetOtgPowerEnabled(bool enabled) override;

  /**
   * @brief Type-C 充电时保留 Type-A 供电，Type-C 反向输出单独暂停
   * @return 返回 true
   */
  bool SupportsOtgWhileCharging() const override { return true; }

  /**
   * @brief 更新 Type-C 角色与 RBFET，不改变独立控制的 Type-A 供电
   * @return 状态更新成功返回 true，否则返回 false
   */
  bool UpdateOtgPowerState() override;

  /**
   * @brief 读取 Type-C 外部供电状态
   * @param present 外部供电状态输出地址
   * @return 读取成功返回 true，否则返回 false
   */
  bool ReadExternalPowerPresent(bool* present) override;
#endif

  /**
   * @brief 完成设备关机准备并返回当前硬件版本对应的关机动作
   * @return 关机动作，准备失败时返回 kFailed
   */
  PowerOffAction RequestPowerOff() override;

#if defined(CONFIG_LILYGO_DEVICE_DRIVER_DEVICE_VERSION_V2)
  /**
   * @brief 关闭关机充电界面并根据供电状态请求运输模式或深度睡眠
   * @return 最终关机动作，准备失败时返回 kFailed
   */
  PowerOffAction RequestPowerOffFromChargingScreen() override;

  /**
   * @brief V2 使用 AXP517 管理关机充电与电源键开机
   * @return V2 支持关机充电，返回 true
   */
  bool SupportsPowerOffCharging() const override { return true; }

  /**
   * @brief 在完整初始化前处理 V2 的关机持久状态和唤醒原因
   * @param power_off_requested 是否已持久保存关机请求
   * @return 本次启动应执行的动作
   */
  PowerOffBootAction ResolvePowerOffBoot(bool power_off_requested) override;

  bool CutBatteryPowerForShutdown() override;

  /**
   * @brief 读取 V2 电源键的原始状态
   * @param pressed 输出按键是否按下
   * @return GPIO 读取成功返回 true
   */
  bool ReadPowerButtonPressed(bool* pressed) override;

  /**
   * @brief 读取 V2 BOOT 音量加按键的原始状态
   * @param pressed 输出按键是否按下
   * @return GPIO 读取成功返回 true
   */
  bool ReadVolumeUpButtonPressed(bool* pressed) override;

  /**
   * @brief 读取 V2 KEY 音量减按键的原始状态
   * @param pressed 输出按键是否按下
   * @return GPIO 读取成功返回 true
   */
  bool ReadVolumeDownButtonPressed(bool* pressed) override;
#endif

  /**
   * @brief 读取当前 T-Display-P4 设备信息
   * @param info 设备信息输出地址
   * @return 读取成功返回 true，否则返回 false
   */
  bool ReadDeviceInfo(DeviceInfo* info) override;

  /**
   * @brief 获取屏幕宽度
   * @return 屏幕宽度，单位为像素
   */
  int ScreenWidth() const override;

  /**
   * @brief 获取屏幕高度
   * @return 屏幕高度，单位为像素
   */
  int ScreenHeight() const override;

  /**
   * @brief 获取单个像素的位数
   * @return 单个像素的位数
   */
  int ScreenBitsPerPixel() const override;

  /**
   * @brief 读取 AW86224 可用 RAM 振动波形数量
   * @param waveform_count 波形数量输出地址
   * @return 读取成功返回 true，否则返回 false
   */
  bool ReadHapticWaveformCount(uint8_t* waveform_count) override;

  /**
   * @brief 播放 AW86224 指定 RAM 振动波形
   * @param waveform_sequence_number RAM 波形 sequence 编号
   * @param loop_count 播放循环次数，范围 1~16
   * @param gain 振动增益，范围 0~255
   * @param auto_brake true 表示启用自动制动，false 表示关闭自动制动
   * @return 播放任务启动成功返回 true，否则返回 false
   */
  bool PlayHapticWaveform(uint8_t waveform_sequence_number, uint8_t loop_count,
      uint8_t gain, bool auto_brake) override;

  /**
   * @brief 播放扬声器音频提示
   * @param bytes_written 实际写入 I2S 的字节数输出地址
   * @return 播放成功返回 true，否则返回 false
   */
  bool PlaySpeakerTone(size_t* bytes_written) override;

  /**
   * @brief 创建后台任务播放扬声器音频
   * @return 任务创建成功返回 true，否则返回 false
   */
  bool StartSpeakerTone() override;

  /**
   * @brief 创建后台任务循环播放扬声器音频预览
   * @return 任务创建成功或已经在播放返回 true，否则返回 false
   */
  bool StartSpeakerToneLoop() override;

  /**
   * @brief 停止后台循环播放扬声器音频预览
   * @return 停止命令发送成功返回 true，否则返回 false
   */
  bool StopSpeakerToneLoop() override;

  /**
   * @brief 设置扬声器播放音量百分比
   * @param percent 音量百分比，范围 0~100
   * @return 设置成功返回 true，否则返回 false
   */
  bool SetSpeakerVolumePercent(int percent) override;

  /**
   * @brief 读取扬声器播放状态
   * @param status 播放状态输出地址
   * @return 读取成功返回 true，否则返回 false
   */
  bool ReadSpeakerToneStatus(SpeakerStatus* status) override;

  /**
   * @brief 创建后台任务解码并播放 MP3 文件
   * @param path MP3 文件绝对路径
   * @param duration_ms 音频总时长，单位毫秒
   * @return 任务创建成功返回 true，否则返回 false
   */
  bool StartAudioFile(const char* path, uint32_t duration_ms) override;

  /**
   * @brief 暂停当前 MP3 文件播放
   * @return 暂停成功返回 true，否则返回 false
   */
  bool PauseAudioFile() override;

  /**
   * @brief 恢复当前 MP3 文件播放
   * @return 恢复成功返回 true，否则返回 false
   */
  bool ResumeAudioFile() override;

  /**
   * @brief 请求将当前 MP3 文件定位到指定播放时间
   * @param position_ms 目标播放时间，单位毫秒
   * @return 定位请求发送成功返回 true，否则返回 false
   */
  bool SeekAudioFile(uint32_t position_ms) override;

  /**
   * @brief 请求停止当前 MP3 文件播放
   * @return 停止请求发送成功返回 true，否则返回 false
   */
  bool StopAudioFile() override;

  /**
   * @brief 读取当前 MP3 文件播放状态
   * @param status 播放状态输出地址
   * @return 读取成功返回 true，否则返回 false
   */
  bool ReadAudioFileStatus(AudioFilePlaybackStatus* status) override;

  /**
   * @brief 创建后台任务读取麦克风采样数据
   * @return 任务创建成功返回 true，否则返回 false
   */
  bool StartMicrophone() override;

  /**
   * @brief 停止麦克风采样并关闭 ADC PCM 到 DAC 的实时转送
   * @return 停止命令发送成功返回 true，否则返回 false
   */
  bool StopMicrophone() override;

  /**
   * @brief 设置是否将麦克风 ADC PCM 数据实时转送到 DAC
   * @param enable true 表示打开实时转送，false 表示关闭实时转送
   * @return 设置成功返回 true，否则返回 false
   */
  bool SetAudioAdcToDac(bool enable) override;

  /**
   * @brief 读取麦克风状态
   * @param status 麦克风状态输出地址
   * @return 读取成功返回 true，否则返回 false
   */
  bool ReadMicrophoneStatus(MicrophoneStatus* status) override;

  bool OpenAudioStream(const AudioStreamConfig& config) override;

  void CloseAudioStream() override;

  size_t ReadMicPcm(int16_t* mono_samples, size_t max_samples) override;

#if defined(CONFIG_LILYGO_DEVICE_DRIVER_DEVICE_VERSION_V2)
  bool SupportsMicReferenceCapture() const override { return true; }
  size_t ReadMicWithReferencePcm(int16_t* interleaved_mic_ref,
                                 size_t max_frames) override;
#endif

  bool WriteSpeakerPcm(const int16_t* mono_samples,
                       size_t sample_count) override;

  /**
   * @brief 在后台启动摄像头预览并更新内部帧缓冲区
   * @return 启动请求成功提交返回 true，否则返回 false
   */
  bool StartCameraPreview() override;

  /**
   * @brief 获取最近一次摄像头预览启动错误
   * @return 摄像头错误
   */
  CameraError GetCameraPreviewError() const override;

  /**
   * @brief 请求后台停止摄像头预览但不等待任务退出
   */
  void RequestCameraPreviewStop() override;

  /**
   * @brief 停止摄像头预览
   * @return 停止成功或已经停止返回 true，否则返回 false
   */
  bool StopCameraPreview() override;

  /**
   * @brief 获取最新摄像头预览帧信息
   * @param info 预览帧信息输出地址
   * @return 获取成功返回 true，否则返回 false
   */
  bool GetCameraPreviewFrameInfo(CameraPreviewFrameInfo* info) override;

  /**
   * @brief 复制最新摄像头预览帧到调用方缓冲区
   * @param buffer 输出缓冲区
   * @param buffer_size 输出缓冲区大小
   * @param info 预览帧信息输出地址
   * @return 复制成功返回 true，否则返回 false
   */
  bool CopyCameraPreviewFrame(uint8_t* buffer, size_t buffer_size,
      CameraPreviewFrameInfo* info) override;

  bool GetCameraRawFrameInfo(CameraPreviewFrameInfo* info) override;

  bool CopyCameraRawFrame(uint8_t* buffer, size_t buffer_size,
      CameraPreviewFrameInfo* info) override;

  /**
   * @brief 启用或停用 L76K GPS 数据采集
   * @param enabled true 唤醒并启用 GPS，false 停止采集并进入睡眠
   * @return GPS 目标工作状态设置成功返回 true，否则返回 false
   */
  bool SetGpsEnabled(bool enabled) override;

  /**
   * @brief 读取 L76K GPS 测试状态和最新 GNSS 解析数据
   * @param status GPS 测试状态输出地址
   * @return 读取成功返回 true，否则返回 false
   */
  bool ReadGpsStatus(GpsStatus* status) override;

  /**
   * @brief 注册像素传输完成和物理画面刷新完成回调
   * @param callbacks 屏幕显示回调集合
   * @return 注册成功返回 true，否则返回 false
   */
  bool RegisterScreenDisplayCallbacks(
      const ScreenProviderDisplayCallbacks& callbacks) override;

  /**
   * @brief 写入屏幕像素区域
   * @param x_start 起始 X 坐标
   * @param y_start 起始 Y 坐标
   * @param x_end 结束 X 坐标
   * @param y_end 结束 Y 坐标
   * @param pixels 像素数据
   * @return 写入成功返回 true，否则返回 false
   */
  bool WriteScreenPixels(int x_start, int y_start, int x_end, int y_end,
      const void* pixels) override;

  /**
   * @brief 读取当前触摸点
   * @param point 触摸点输出地址
   * @return 读取到触摸点返回 true，否则返回 false
   */
  bool ReadScreenTouch(TouchPoint* point) override;

  /**
   * @brief 读取当前多个触摸点
   * @param points 触摸点输出数组
   * @param max_points 输出数组可容纳的最大触点数量
   * @param point_count 实际读取到的触点数量输出地址
   * @return 读取到至少一个触摸点返回 true，否则返回 false
   */
  bool ReadScreenTouchPoints(
      TouchPoint* points, size_t max_points, size_t* point_count) override;

  /**
   * @brief 判断当前旋转方向是否可使用触摸控制器的硬件边缘提示
   * @param display_rotation_angle 显示旋转角度
   * @return 当前屏幕和方向支持硬件提示时返回 true
   */
  bool SupportsHardwareEdgeTouchHint(int display_rotation_angle) const override;

  /**
   * @brief 判断是否已启用板载触摸中断通知
   * @return 触摸中断可用返回 true，否则返回 false
   */
  bool SupportsTouchInterrupt() const override;

  /**
   * @brief 消费一个触摸输入变化通知
   * @param edge_received 可选返回本次是否收到新的中断下降沿
   * @return 存在需要检查的触摸报告返回 true，否则返回 false
   */
  bool ConsumeTouchInterrupt(bool* edge_received = nullptr) override;

  /**
   * @brief 判断当前触摸控制器是否需要连续读取以识别熄屏双击
   * @return 当前触摸固件手势未启用、需要软件降级时返回 true
   */
  bool RequiresContinuousSleepingTouchPolling() const override;

  /**
   * @brief 重新应用当前触摸控制器的熄屏手势唤醒配置
   * @return 配置成功或当前屏幕无需维护时返回 true，否则返回 false
   */
  bool RefreshTouchWakeConfiguration() override;

  /**
   * @brief 读取设备诊断快照
   * @param diagnostics 诊断数据输出地址
   * @return 读取到有效诊断数据返回 true，否则返回 false
   */
  bool ReadDeviceDiagnostics(DeviceDiagnostics* diagnostics) override;

  /**
   * @brief 读取电池管理状态
   * @param status 电池管理状态输出地址
   * @return 读取到有效电池管理状态返回 true，否则返回 false
   */
  bool ReadBatteryManagementStatus(BatteryManagementStatus* status) override;

  /**
   * @brief 读取当前有效的电池电量百分比
   * @param percent 电量百分比输出地址，范围为 0 到 100
   * @return 检测到电池且电量读取成功返回 true，否则返回 false
   */
  bool ReadBatteryLevel(int* percent) override;

  /**
   * @brief 获取 当前硬件版本支持的电池额定容量范围
   * @return 最小和最大额定容量，单位为 mAh
   */
  BatteryCapacityRange GetBatteryCapacityRange() const override;

  /**
   * @brief 设置电量统计使用的电池额定容量
   * @param capacity_mah 电池额定容量，单位为 mAh
   * @return 容量参数已接受时返回 true
   */
  bool SetBatteryCapacityMah(int capacity_mah) override;

  /**
   * @brief 读取当前硬件版本的 RTC 日期时间和时钟完整性状态
   * @param status RTC 状态输出地址
   * @return 读取到有效 RTC 数据返回 true，否则返回 false
   */
  bool ReadRtcStatus(RtcStatus* status) override;

  /**
   * @brief 将 UTC Unix 时间转换为当前本地时区并写入板级 RTC
   * @param unix_time UTC Unix 时间戳
   * @return 写入成功返回 true，否则返回 false
   */
  bool WriteRtcUnixTime(int64_t unix_time) override;

  /**
   * @brief 读取板载及键盘扩展射频芯片的协议、频段和负载能力
   * @param capabilities 射频能力输出地址
   * @return 能力信息读取成功时返回 true
   */
  bool ReadRadioCapabilities(RadioCapabilities* capabilities) override;

  /**
   * @brief 配置目标物理芯片并启动指定射频会话的连续接收
   * @param config 待激活的射频配置
   * @return 配置成功且连续接收已启动时返回 true
   */
  bool ActivateRadio(const RadioConfig& config) override;

  /**
   * @brief 停止全部射频会话
   * @return 全部会话停止成功时返回 true
   */
  bool DeactivateRadio() override;

  /**
   * @brief 停止指定配置对应的射频会话
   * @param client_token 配置稳定 ID，0 表示停止全部会话
   * @return 会话停止成功时返回 true
   */
  bool DeactivateRadio(uint32_t client_token) override;

  /**
   * @brief 使用唯一活动会话启动一条可关联异步事件的射频发送
   * @param data 待发送数据
   * @param size 数据长度
   * @param request_token 调用方提供的发送请求唯一序号
   * @return 发送命令成功启动时返回 true
   */
  bool SendRadio(
      const uint8_t* data, size_t size, uint64_t request_token) override;

  /**
   * @brief 使用指定配置对应的射频会话发送数据
   * @param client_token 配置稳定 ID
   * @param data 待发送数据
   * @param size 数据长度
   * @param request_token 发送请求唯一序号
   * @return 发送命令成功启动时返回 true
   */
  bool SendRadio(uint32_t client_token, const uint8_t* data, size_t size,
      uint64_t request_token) override;

  /**
   * @brief 非阻塞轮询全部活动射频会话的收发和芯片错误事件
   * @param event 射频事件输出地址，无事件时类型保持为 kNone
   * @return 轮询及必要的硬件状态处理成功时返回 true
   */
  bool PollRadioEvent(RadioEvent* event) override;

  /**
   * @brief 读取唯一活动射频会话的硬件和发送状态
   * @param status 射频状态输出地址
   * @return 状态读取成功时返回 true
   */
  bool ReadRadioStatus(RadioStatus* status) override;

  /**
   * @brief 读取指定配置对应的射频会话状态
   * @param client_token 配置稳定 ID
   * @param status 射频状态输出地址
   * @return 状态读取成功时返回 true
   */
  bool ReadRadioStatus(uint32_t client_token, RadioStatus* status) override;

  /**
   * @brief 启用或停用板载 IMU 数据采集
   * @param enabled true 唤醒 IMU，false 使 IMU 进入睡眠
   * @return IMU 目标工作状态设置成功返回 true，否则返回 false
   */
  bool SetImuEnabled(bool enabled) override;

  /**
   * @brief 读取板载 IMU 姿态角状态
   * @param status IMU 姿态状态输出地址
   * @return IMU 已启用且姿态数据读取成功返回 true，否则返回 false
   */
  bool ReadImuStatus(ImuStatus* status) override;

  /**
   * @brief 将融合偏航角换算为当前板子的磁北方位角
   * @param yaw_deg 融合输出的偏航角，单位度
   * @return 按板级方向约定换算的方位角，范围 [0, 360)
   */
  float ConvertImuHeading(float yaw_deg) const override;

  /**
   * @brief 异步启用或停用以太网（V1 IP101 / V2 USB RTL8152B）
   * @param enabled true 启动以太网，false 停止协议栈并关闭硬件电源
   * @return 状态切换请求成功接受返回 true，否则返回 false
   */
  bool SetEthernetEnabled(bool enabled) override;

  /**
   * @brief 读取以太网链路和 DHCP 状态
   * @param status 以太网状态输出地址
   * @return 读取成功返回 true，否则返回 false
   */
  bool ReadEthernetStatus(EthernetStatus* status) override;

  /**
   * @brief 异步启用或停用 ESP32-C5/C6 hosted WiFi
   * @param enabled true 启动 WiFi，false 停止连接并关闭桥接芯片电源
   * @return 状态切换请求成功接受返回 true，否则返回 false
   */
  bool SetWifiEnabled(bool enabled) override;

  /**
   * @brief 异步扫描附近的 hosted WiFi 热点
   * @return 扫描命令发送成功或扫描已在进行返回 true，否则返回 false
   */
  bool StartWifiScan() override;

  /**
   * @brief 读取最近一次 hosted WiFi 扫描进度和缓存热点列表
   * @param status 扫描状态输出地址
   * @return 读取成功返回 true，否则返回 false
   */
  bool ReadWifiScanStatus(WifiScanStatus* status) override;

  /**
   * @brief 连接指定的 hosted WiFi 热点
   * @param ssid 目标热点 SSID
   * @param password 目标热点密码，开放热点可传空字符串或 nullptr
   * @return 连接命令发送成功返回 true，否则返回 false
   */
  bool ConnectWifi(const char* ssid, const char* password) override;

  /**
   * @brief 取消当前 hosted WiFi 连接等待状态并保持 STA 启动
   * @return 取消成功或当前无需取消返回 true，否则返回 false
   */
  bool CancelWifiConnection() override;

  /**
   * @brief 对当前普通 WiFi 连接主动发起一次 SNTP 入网复检
   * @return 复检请求发送成功返回 true，否则返回 false
   */
  bool RequestWifiInternetCheck() override;

  /**
   * @brief 启动 WiFi 获取时间测试并连接工厂测试热点
   * @return 启动命令发送成功返回 true，否则返回 false
   */
  bool StartWifiTimeTest() override;

  /**
   * @brief 停止 WiFi 获取时间测试并恢复测试前状态
   * @return 恢复命令发送成功返回 true，否则返回 false
   */
  bool StopWifiTimeTest() override;

  /**
   * @brief 读取 WiFi 本地连接和 SNTP 状态快照，不发起同步 RPC
   * @param status WiFi 状态输出地址
   * @return 读取成功返回 true，否则返回 false
   */
  bool ReadWifiStatus(WifiStatus* status) override;

  /**
   * @brief 在后台刷新 WiFi 信号缓存，扫描期间复用上次结果
   * @note 包含同步 RPC，不得在 LVGL 线程调用；重连后丢弃旧请求的结果。
   */
  void RefreshWifiSignal() override;

  /**
   * @brief 确保 SD 卡已经挂载到文件系统
   * @return 挂载操作是否成功
   */
  bool EnsureSdCardMounted() override;

  /**
   * @brief 卸载 SD 卡文件系统并释放 SDMMC 总线资源
   * @return 卸载操作是否成功
   */
  bool UnmountSdCard() override;

  /**
   * @brief 判断 SD 卡文件系统是否已经挂载
   * @return 当前挂载状态
   */
  bool IsSdCardMounted() const override;

  /**
   * @brief 获取 SD 卡挂载路径
   * @return SD 卡挂载路径
   */
  const char* SdCardBasePath() const override;

  /**
   * @brief 启动 USB Host MSC 监控并自动挂载接入的 U 盘
   * @return 监控已经运行或启动任务创建成功返回 true，否则返回 false
   */
  bool StartUsbStorage() override;

  /**
   * @brief 停止 USB Host MSC 监控并释放 USB 资源
   * @return USB 资源成功释放返回 true，否则返回 false
   */
  bool StopUsbStorage() override;

  /**
   * @brief 无 U 盘挂载时异步释放 USB Host，归还 USB1 给 USB-NCM
   */
  void RequestStopUsbStorageIfIdle() override;

  /**
   * @brief 读取当前已经挂载的 USB 存储设备快照
   * @param snapshot 快照输出地址
   * @return 读取成功返回 true，否则返回 false
   */
  bool ReadUsbStorageSnapshot(UsbStorageSnapshot* snapshot) const override;

  /**
   * @brief 设置屏幕亮度
   * @param percent 亮度百分比，范围 0~100
   * @return 设置成功返回 true，否则返回 false
   */
  bool SetScreenBrightnessPercent(int percent) override;

  /**
   * @brief 将屏幕亮度渐变到目标值
   * @param target_percent 目标亮度百分比，范围 0~100
   * @param duration_ms 渐变持续时间
   * @return 渐变成功返回 true，否则返回 false
   */
  bool FadeScreenBrightnessPercent(
      int target_percent, uint32_t duration_ms) override;

  /**
   * @brief 让设备进入芯片睡眠状态
   * @param deep_sleep true 使用深度睡眠级别，false 使用轻度睡眠级别
   * @return 进入成功返回 true，否则返回 false
   */
  bool EnterDeviceSleep(bool deep_sleep = false) override;

  /**
   * @brief 从设备芯片睡眠状态恢复
   * @param deep_sleep true 恢复深度睡眠级别，false 恢复轻度睡眠级别
   * @return 恢复成功返回 true，否则返回 false
   */
  bool ExitDeviceSleep(bool deep_sleep = false) override;

  /**
   * @brief 启动一次键盘扩展硬件扫描和初始化任务
   * @return 任务已启动或扩展已经就绪时返回 true，否则返回 false
   */
  bool StartKeyboardExpansionScan() override;

  /**
   * @brief 关闭键盘扩展并释放所有硬件资源
   * @return 扫描任务停止且硬件完成清理时返回 true，否则返回 false
   */
  bool DisableKeyboardExpansion() override;

  /**
   * @brief 让键盘扩展进入锁屏休眠并保留物理插拔检测
   * @return 键盘扫描、背光和扩展器件完成休眠时返回 true
   */
  bool SuspendKeyboardExpansionForScreenLock() override;

  /**
   * @brief 在屏幕真正解锁后恢复键盘扩展
   * @return 按键扫描、背光和活动扩展器件恢复成功时返回 true
   */
  bool ResumeKeyboardExpansionAfterScreenUnlock() override;

  /**
   * @brief 根据待处理的键盘中断更新扩展断开状态
   * @return 检查无需执行或状态更新完成时返回 true，否则返回 false
   */
  bool UpdateKeyboardExpansionDisconnectionState() override;

  /**
   * @brief 判断是否存在尚未执行的键盘扩展断开确认
   * @return 存在待确认的键盘中断时返回 true
   */
  bool HasKeyboardExpansionDisconnectionCheckPending() const override;

  /**
   * @brief 处理键盘扩展连接变化并在重新连接后启动扫描
   * @param scan_started 自动重连扫描已启动时写入 true
   * @return 连接监听和所需状态转换成功返回 true，否则返回 false
   */
  bool UpdateKeyboardExpansionConnection(bool* scan_started) override;

  /**
   * @brief 判断键盘扩展连接中断是否仍待应用层处理
   * @return 存在待处理连接信号时返回 true
   */
  bool HasKeyboardExpansionConnectionChangePending() const override;

  /**
   * @brief 设置键盘背光期望亮度
   * @param percent 亮度百分比，范围 0~100
   * @return 参数已保存且在扩展就绪时成功应用返回 true，否则返回 false
   */
  bool SetKeyboardBacklightBrightnessPercent(int percent) override;

  /**
   * @brief 设置键盘扩展指示灯状态
   * @param led 键盘扩展指示灯
   * @param enabled true 点亮，false 熄灭
   * @return 指示灯状态设置成功返回 true，否则返回 false
   */
  bool SetKeyboardExpansionLed(KeyboardExpansionLed led, bool enabled) override;

  /**
   * @brief 非阻塞读取一个实体键盘按键事件
   * @param event 按键事件输出地址
   * @return 读取到有效按下或释放事件返回 true，否则返回 false
   */
  bool ReadKeyboardInputEvent(KeyboardInputEvent* event) override;

  /**
   * @brief 读取键盘扩展当前生命周期和逐器件状态
   * @param status 状态输出地址
   * @return 读取成功返回 true，否则返回 false
   */
  bool ReadKeyboardExpansionStatus(
      KeyboardExpansionStatus* status) const override;

  /**
   * @brief 启动或停止键盘扩展 ST25R3916 NFC 后台发现
   * @param enabled true 启动轮询，false 停止轮询并关闭射频场
   * @return 请求成功接受或目标状态已经满足返回 true
   */
  bool SetNfcPollingEnabled(bool enabled) override;

  /**
   * @brief 非阻塞读取键盘扩展 ST25R3916 轮询和最近卡片状态
   * @param status NFC 状态输出地址
   * @return 状态读取成功返回 true，否则返回 false
   */
  bool ReadNfcStatus(NfcStatus* status) override;

 private:
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_DEVICE_VERSION_V2)
  /**
   * @brief 申请或释放网卡使用的共用 Boost，不改变用户的 OTG 开关
   * @param enabled true 申请供电，false 释放供电
   * @return 供电状态更新成功返回 true，否则返回 false
   */
  bool SetEthernetPowerEnabled(bool enabled);

  /**
   * @brief 根据 Type-C 连接状态同步角色与反向供电输出
   * @return 状态读取和所需设置成功返回 true，否则返回 false
   * @note 调用方须持有 otg_mutex_，本函数不重复加锁
   */
  bool UpdateOtgPowerStateLocked();

  /**
   * @brief 设置 Type-C 反向供电 RBFET 并更新输出状态
   * @param enabled true 开启输出，false 关闭输出
   * @return 设置成功返回 true，否则返回 false
   * @note 调用方须持有 otg_mutex_；开启输出前须已启用 OTG
   */
  bool SetTypeCOutputEnabledLocked(bool enabled);

  /**
   * @brief 关闭 OTG 输出并复位 Type-C 角色，保留网卡所需的共用 Boost
   * @return 对已就绪驱动的关闭设置均成功返回 true，否则返回 false
   * @note 调用方须持有 otg_mutex_，本函数不重复加锁
   */
  bool DisableOtgPowerLocked();

  /**
   * @brief 初始化 V2 电源键上拉输入
   * @return GPIO 配置成功返回 true
   */
  bool InitializePowerButton();

  /**
   * @brief 初始化 V2 两个音量按键的上拉输入
   * @return 两个 GPIO 均配置成功返回 true
   */
  bool InitializeVolumeButtons();

  /**
   * @brief 确认关机状态下的电源键持续长按
   * @return 持续按住达到开机阈值返回 true
   */
  bool IsPowerButtonHeldForStartup();

  /**
   * @brief 在睡眠前限时等待电源键释放
   */
  void WaitForPowerButtonRelease();

  /**
   * @brief 配置电源键与关机充电巡检定时唤醒源
   * @return 两种唤醒源均配置成功返回 true
   */
  bool ConfigurePowerOffWakeSources();

  /**
   * @brief 配置睡眠 GPIO 隔离并显式关闭外设 3.3V 电源
   * @return 配置成功返回 true，否则返回 false
   */
  bool ConfigureDeepSleepGpioIsolation();

  /**
   * @brief 释放最小电源管理路径并准备关机充电深度睡眠
   * @return 本次关机启动处理应执行的动作
   */
  PowerOffBootAction PreparePowerOffDeepSleep();

  /**
   * @brief 电池独立供电时请求运输模式并保留定时唤醒后备
   * @return 本次关机启动处理应执行的动作
   */
  PowerOffBootAction PreparePowerOffShippingMode();

  /**
   * @brief 按供电状态处理常规关机或关机充电界面结束
   * @param prepare_device_services 是否先停止正常应用服务
   * @return 最终关机动作
   */
  PowerOffAction RequestPowerOffInternal(bool prepare_device_services);

  bool power_button_initialized_ = false;
  bool volume_buttons_initialized_ = false;
#endif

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
  static constexpr uint32_t kKeyboardExpansionTaskStackBytes = 4096;
  static constexpr UBaseType_t kKeyboardExpansionTaskPriority = 1;
  static constexpr uint8_t kKeyboardExpansionDisconnectFailureThreshold = 3;
  static constexpr uint32_t kKeyboardExpansionConnectionDebounceMs = 50;
  static constexpr uint32_t kNfcPollingTaskStackBytes = 6 * 1024;
  static constexpr UBaseType_t kNfcPollingTaskPriority = 3;

  /**
   * @brief 初始化当前硬件版本的触摸中断 GPIO
   * @return 初始化成功返回 true，否则返回 false
   */
  bool InitializeTouchInterrupt();

  /**
   * @brief 记录触摸中断，实际 I2C 读取由任务上下文完成
   * @param context 当前设备对象
   */
  static void TouchInterruptHandler(void* context);

  /**
   * @brief 启用键盘扩展重新连接上升沿监听
   * @param detect_current_level true 时同时检查当前连接电平
   * @return 监听启用成功或已经启用返回 true，否则返回 false
   */
  bool InitializeKeyboardExpansionConnectionInterrupt(
      bool detect_current_level);

  /**
   * @brief 启用 TCA8418 按键事件下降沿监听
   * @return 监听启用成功或已经启用返回 true，否则返回 false
   */
  bool InitializeKeyboardInputInterrupt();

  /**
   * @brief 停止键盘扩展 GPIO 中断监听
   * @return 监听关闭成功或尚未启用返回 true，否则返回 false
   */
  bool DeinitializeKeyboardExpansionInterrupt();

  /**
   * @brief 记录键盘扩展重新连接信号
   * @param context 当前设备对象
   */
  static void KeyboardExpansionConnectionInterruptHandler(void* context);

  /**
   * @brief 记录 TCA8418 按键事件信号
   * @param context 当前设备对象
   */
  static void KeyboardInputInterruptHandler(void* context);

  /**
   * @brief 记录键盘总线读取失败并执行有限次断开确认
   */
  void RecordKeyboardInputReadFailure();

  /**
   * @brief 恢复键盘扩展背光、指示灯和活动扩展器件
   * @return 所需状态全部恢复成功时返回 true
   */
  bool RestoreKeyboardExpansionOperatingState();

  /**
   * @brief 对已初始化的键盘扩展应用锁屏休眠状态
   * @return 矩阵扫描、背光和扩展器件完成休眠时返回 true
   */
  bool ApplyKeyboardExpansionScreenLockSleep();

  /**
   * @brief 释放键盘扩展硬件并发布指定的最终状态
   * @param final_state 硬件成功释放后发布的状态
   * @return 硬件和运行状态清理成功返回 true，否则返回 false
   */
  bool DeinitializeKeyboardExpansionHardware(
      KeyboardExpansionState final_state);

  /**
   * @brief 键盘扩展扫描任务入口
   * @param context 当前设备对象
   */
  static void KeyboardExpansionScanTaskEntry(void* context);

  /**
   * @brief 执行键盘扩展硬件扫描、初始化和结果发布
   */
  void RunKeyboardExpansionScanTask();

  /**
   * @brief 等待键盘扩展扫描任务退出
   * @return 超时前退出返回 true，否则返回 false
   */
  bool WaitForKeyboardExpansionTask();

  /**
   * @brief 键盘扩展 ST25R3916 NFC 轮询任务入口
   * @param context 设备对象指针
   */
  static void NfcPollingTaskEntry(void* context);

  /**
   * @brief 执行键盘扩展 ST25R3916 NFC 发现和卡片状态维护
   */
  void RunNfcPollingTask();

  /**
   * @brief 等待异步屏幕初始化进入可用状态
   * @return 屏幕可用返回 true，否则返回 false
   */
  bool WaitForScreenReady();

  /**
   * @brief 等待异步触摸初始化进入可用状态
   * @return 触摸可用返回 true，否则返回 false
   */
  bool WaitForTouchReady();

  /**
   * @brief 切换当前触摸控制器的固件双击唤醒模式
   * @param enabled 是否启用固件双击唤醒
   * @return 模式切换成功返回 true，否则返回 false
   */
  bool SetTouchGestureWakeEnabled(bool enabled);

  /**
   * @brief 停止仍可能访问外设的后台任务和网络协议栈
   * @return 所有停止请求完成且任务退出返回 true，否则返回 false
   */
  bool PrepareForPowerOff();

  /**
   * @brief 等待关机相关异步任务退出
   * @return 在超时前全部退出返回 true，否则返回 false
   */
  bool WaitForPowerOffTasks();

  /**
   * @brief 扬声器播放任务入口
   * @param context 设备对象指针
   */
  static void SpeakerPlaybackTaskEntry(void* context);
  static void AudioFilePlaybackTaskEntry(void* context);

  /**
   * @brief 在 MP3 保持暂停时播放扬声器测试音的任务入口
   * @param context 设备对象指针
   */
  static void PausedAudioSpeakerToneTaskEntry(void* context);

  /**
   * @brief 执行后台扬声器播放
   */
  void RunSpeakerPlaybackTask();

  /**
   * @brief 在暂停的 MP3 上方启动独立扬声器测试音
   * @param loop_enabled 是否持续循环播放
   * @return 后台测试音任务创建成功返回 true，否则返回 false
   */
  bool StartPausedAudioSpeakerTone(bool loop_enabled);

  /**
   * @brief 在不终止暂停 MP3 任务的情况下播放扬声器测试音
   */
  void RunPausedAudioSpeakerToneTask();

  /**
   * @brief 尝试独占音乐之外的临时音频输出
   * @param output 请求占用输出的功能
   * @return 成功取得输出返回 true，否则返回 false
   */
  bool TryAcquireAuxiliaryAudioOutput(AuxiliaryAudioOutput output);

  /**
   * @brief 释放音乐之外的临时音频输出
   * @param output 当前持有输出的功能
   */
  void ReleaseAuxiliaryAudioOutput(AuxiliaryAudioOutput output);

  /**
   * @brief 等待暂停的 MP3 解码任务停止写入音频设备
   * @return 暂停状态稳定返回 true，否则返回 false
   */
  bool WaitForPausedAudioFile();

  /**
   * @brief 根据扬声器和麦克风的实际占用情况选择音频编解码器工作模式
   * @return 工作模式更新成功返回 true，否则返回 false
   */
  bool UpdateAudioCodecOperatingMode();

  /**
   * @brief 根据 MP3 流参数配置音频编解码器 PCM 输出
   * @param sample_rate_hz 采样率
   * @param channel_count 声道数
   * @param bits_per_sample 采样位宽
   * @return 配置成功返回 true，否则返回 false
   */
  bool Configure(uint32_t sample_rate_hz, uint8_t channel_count,
      uint8_t bits_per_sample) override;

  /**
   * @brief 等待 MP3 播放从暂停状态恢复
   * @return 可以继续播放返回 true，请求停止返回 false
   */
  bool WaitUntilReady() override;

  /**
   * @brief 读取并清除一个待处理的 MP3 定位请求
   * @param position_ms 目标播放时间输出地址，单位毫秒
   * @return 存在待处理请求返回 true，否则返回 false
   */
  bool TakeSeekRequest(uint32_t* position_ms) override;

  /**
   * @brief 向音频编解码器写入解码后的 PCM 数据
   * @param data PCM 数据地址
   * @param size PCM 数据字节数
   * @return 完整写入返回 true，否则返回 false
   */
  bool Write(const uint8_t* data, size_t size) override;

  /**
   * @brief 更新当前 MP3 文件已播放时间
   * @param elapsed_ms 已播放时间，单位毫秒
   */
  void UpdateProgress(uint32_t elapsed_ms) override;

  /**
   * @brief 振动播放任务入口
   * @param context 设备对象指针
   */
  static void HapticPlaybackTaskEntry(void* context);

  /**
   * @brief 执行后台振动播放
   */
  void RunHapticPlaybackTask();

  /**
   * @brief 麦克风采样读取任务入口
   * @param context 设备对象指针
   */
  static void MicrophoneCaptureTaskEntry(void* context);

  /**
   * @brief 执行后台麦克风采样读取
   */
  void RunMicrophoneCaptureTask();

  /**
   * @brief 摄像头预览任务入口
   * @param context 设备对象指针
   */
  static void CameraPreviewTaskEntry(void* context);

  /**
   * @brief 执行摄像头预览任务
   */
  void RunCameraPreviewTask();

  /**
   * @brief 在共享启动预算内先关闭摄像头供电，再上电并等待稳定
   * @param startup_tick 摄像头启动流程开始时的系统节拍
   * @return 供电准备结果及失败恢复策略
   */
  CameraStartupAttemptResult PowerOnCameraForStartup(TickType_t startup_tick);

  /**
   * @brief 限时探测摄像头 SCCB/I2C 响应，为断电重试保留启动预算
   * @param startup_tick 摄像头启动流程开始时的系统节拍
   * @return 就绪、需要断电重试或停止初始化
   */
  CameraStartupAttemptResult WaitForCameraSensorReady(TickType_t startup_tick);

  /**
   * @brief 在共享总超时内初始化 ESP-IDF camera video 设备
   * @return 初始化成功返回 true，否则返回 false
   */
  bool InitializeCameraPreview();

  /**
   * @brief 执行一次完整的摄像头上电和预览初始化
   * @param startup_tick 摄像头启动流程开始时的系统节拍
   * @return 本次初始化结果和失败恢复策略
   */
  CameraStartupAttemptResult InitializeCameraPreviewAttempt(
      TickType_t startup_tick);

  /**
   * @brief 关闭 camera video 设备并释放缓冲区
   */
  void DeinitializeCameraPreview();

  /**
   * @brief 处理一帧摄像头数据并更新预览缓冲区
   * @param buffer 摄像头帧缓冲区
   * @param width 摄像头帧宽度
   * @param height 摄像头帧高度
   * @return 处理成功返回 true，否则返回 false
   */
  bool RenderCameraFrame(uint8_t* buffer, uint32_t width, uint32_t height);

#if !defined(CONFIG_LILYGO_DEVICE_DRIVER_DEVICE_VERSION_V2)
  /**
   * @brief 以太网初始化任务入口
   * @param context 设备对象指针
   */
  static void EthernetInitTaskEntry(void* context);

  /**
   * @brief 执行 IP101 以太网异步初始化或重新启动
   */
  void RunEthernetInitTask();

  /**
   * @brief 初始化 ESP-IDF 以太网驱动和 netif
   * @return 初始化成功返回 ESP_OK，否则返回错误码
   */
  int InitializeEthernetStack();

  /**
   * @brief 记录以太网初始化失败状态
   * @param error 错误码
   */
  void SetEthernetFailure(int error);

  /**
   * @brief 处理以太网链路事件
   * @param arg 设备对象指针
   * @param event_base 事件类型
   * @param event_id 事件 ID
   * @param event_data 事件数据
   */
  static void EthernetEventHandler(
      void* arg, const char* event_base, int32_t event_id, void* event_data);

  /**
   * @brief 处理以太网 DHCP 获取 IP 事件
   * @param arg 设备对象指针
   * @param event_base 事件类型
   * @param event_id 事件 ID
   * @param event_data 事件数据
   */
  static void EthernetGotIpEventHandler(
      void* arg, const char* event_base, int32_t event_id, void* event_data);
#endif

  /**
   * @brief hosted WiFi 初始化任务入口
   * @param context 设备对象指针
   */
  static void WifiInitTaskEntry(void* context);

  // 只回收已完成业务且阻塞等待通知的 WiFi 工作任务，连接驱动保持运行。
  static bool ReclaimIdleWifiTasks(void* context);

  /**
   * @brief hosted WiFi 扫描任务入口
   * @param context 设备对象指针
   */
  static void WifiScanTaskEntry(void* context);

  /**
   * @brief hosted WiFi 连接任务入口
   * @param context 设备对象指针
   */
  static void WifiConnectTaskEntry(void* context);

  /**
   * @brief 执行 hosted WiFi 异步初始化
   */
  void RunWifiInitTask();

  /**
   * @brief 执行官方示例同款的阻塞 WLAN 扫描流程
   */
  void RunWifiScanTask();

  /**
   * @brief 执行 hosted WiFi 异步连接流程
   */
  void RunWifiConnectTask();

  /**
   * @brief 等待 ESP32-C5/C6 桥接芯片完成上电复位
   * @return 就绪返回 true，否则返回 false
   */
  bool WaitForWifiHardwareReady();

  /**
   * @brief 初始化 hosted WiFi 驱动和默认 STA netif
   * @return 初始化成功返回 ESP_OK，否则返回错误码
   */
  int InitializeWifiStack();

  /**
   * @brief 将 hosted WiFi 驱动切换到已启动的 STA 模式
   * @return 成功返回 ESP_OK，否则返回 ESP-IDF 错误码
   */
  int PrepareWifiStation();

  /**
   * @brief 将 ESP-IDF 扫描结果整理后写入 wifi_ 缓存
   */
  void CopyWifiScanResultsFromDriver();

  /**
   * @brief 连接工厂测试 WiFi 并启动网络时间同步
   * @return 启动成功返回 ESP_OK，否则返回错误码
   */
  int StartWifiTimeTestInternal();

  /**
   * @brief 启动 SNTP 时间同步
   * @return 启动成功返回 ESP_OK，否则返回错误码
   */
  int StartWifiSntp();

  /**
   * @brief 停止当前一次 SNTP 入网检测并保留同步结果
   */
  void StopWifiInternetCheck();

  /**
   * @brief 启动 SNTP 三次检测调度定时器
   * @return 启动成功返回 ESP_OK，否则返回 ESP-IDF 错误码
   */
  int StartWifiSntpAttemptTimer();

  /**
   * @brief 触发下一次 SNTP 检测或在第三次检测结束后停止客户端
   * @param argument 设备对象指针
   */
  static void WifiSntpAttemptTimerCallback(void* argument);

  /**
   * @brief 将最近一次有效网络时间异步写入板级 RTC
   * @param unix_time UTC Unix 时间戳
   */
  void ScheduleRtcSync(int64_t unix_time);

  /**
   * @brief 板级 RTC 网络校时任务入口
   * @param argument 设备对象指针
   */
  static void RtcSyncTaskEntry(void* argument);

  /**
   * @brief 记录 hosted WiFi 初始化或连接失败状态
   * @param error 错误码
   */
  void SetWifiFailure(int error);

  /**
   * @brief 处理 hosted WiFi STA 连接事件
   * @param arg 设备对象指针
   * @param event_base 事件类型
   * @param event_id 事件 ID
   * @param event_data 事件数据
   */
  static void WifiEventHandler(
      void* arg, const char* event_base, int32_t event_id, void* event_data);

  /**
   * @brief 处理 hosted WiFi DHCP 获取 IP 事件
   * @param arg 设备对象指针
   * @param event_base 事件类型
   * @param event_id 事件 ID
   * @param event_data 事件数据
   */
  static void WifiGotIpEventHandler(
      void* arg, const char* event_base, int32_t event_id, void* event_data);

  struct SpeakerState {
    enum class PlaybackKind {
      kNone,
      kTone,
      kToneLoop,
      kAudioFile,
    };

    // 播放任务是否正在运行
    std::atomic<bool> running{false};
    // 最近一次播放任务是否已经完成
    std::atomic<bool> completed{false};
    // 最近一次播放是否成功
    std::atomic<bool> success{false};
    // 最近一次写入 I2S 的字节数
    std::atomic<size_t> bytes_written{0};
    // 播放音频总字节数
    std::atomic<size_t> total_bytes{0};
    // 是否循环播放音频预览
    std::atomic<bool> loop_enabled{false};
    // 是否请求停止循环播放音频预览
    std::atomic<bool> stop_requested{false};
    // 当前播放内容类型，用于让提示音和 MP3 共用同一播放任务
    std::atomic<PlaybackKind> playback_kind{PlaybackKind::kNone};
    // MP3 文件播放是否暂停
    std::atomic<bool> paused{false};
    // MP3 解码任务是否已经停止向音频设备写入数据
    std::atomic<bool> pause_acknowledged{false};
    // 暂停音乐上方的独立扬声器测试音是否正在播放
    std::atomic<bool> tone_overlay_running{false};
    // 独立扬声器测试音是否持续循环播放
    std::atomic<bool> tone_overlay_loop_enabled{false};
    // 是否请求停止独立扬声器测试音
    std::atomic<bool> tone_overlay_stop_requested{false};
    // 当前独占临时音频输出的功能
    std::atomic<AuxiliaryAudioOutput> auxiliary_output{
        AuxiliaryAudioOutput::kNone};
    // MP3 文件播放状态
    std::atomic<AudioFilePlaybackState> file_state{
        AudioFilePlaybackState::kStopped};
    // MP3 文件已播放时间，单位毫秒
    std::atomic<uint32_t> elapsed_ms{0};
    // MP3 文件总时长，单位毫秒
    std::atomic<uint32_t> duration_ms{0};
    // 是否存在尚未由解码任务处理的定位请求
    std::atomic<bool> seek_requested{false};
    // MP3 文件待定位的播放时间，单位毫秒
    std::atomic<uint32_t> seek_position_ms{0};
    // 当前音频编解码器输出采样率
    std::atomic<uint32_t> sample_rate_hz{44100};
    // 当前 MP3 文件绝对路径
    char audio_file_path[512] = {};
  };

  struct HapticState {
    // 振动任务是否正在运行
    std::atomic<bool> running{false};
    // RAM 波形 sequence 编号
    std::atomic<uint8_t> waveform_sequence_number{1};
    // 播放循环次数
    std::atomic<uint8_t> loop_count{1};
    // 振动增益
    std::atomic<uint8_t> gain{255};
    // 是否启用自动制动
    std::atomic<bool> auto_brake{true};
    // 是否已经配置过 RAM 播放参数
    bool ram_playback_configured = false;
    // 已配置的 RAM 波形 sequence 编号
    uint8_t configured_sequence_number = 0;
    // 已配置的播放循环次数
    uint8_t configured_loop_count = 0;
    // 已配置的振动增益
    uint8_t configured_gain = 0;
    // 已配置的自动制动状态
    bool configured_auto_brake = false;
    // 最近一次快速预览启动时间，单位 ms
    std::atomic<uint32_t> last_preview_ms{0};
  };

  struct MicrophoneState {
    // 采样任务是否正在运行
    std::atomic<bool> running{false};
    // 采样任务是否请求停止
    std::atomic<bool> stop_requested{false};
    // ADC 数据是否直通到 DAC
    std::atomic<bool> adc_to_dac_enabled{false};
    // 当前音量百分比
    std::atomic<int> level_percent{0};
    // 当前峰值采样
    std::atomic<int> peak_sample{0};
    // 累计读取字节数
    std::atomic<size_t> bytes_read{0};
  };

  struct HeapCapsBufferDeleter {
    /**
     * @brief 释放 heap_caps 分配的内存
     * @param pointer 内存指针
     */
    void operator()(uint8_t* pointer) const;
  };

  struct CameraPreviewState {
    // ESP Video 的 video0 和 video20 是否已经完成一次性初始化
    std::atomic<bool> video_system_initialized{false};
    // 总超时状态机仍在后台尝试时隐藏中间错误，避免 UI 提前结束加载状态
    std::atomic<bool> startup_in_progress{false};
    std::atomic<CameraError> error{CameraError::kNone};
    // 组件会长期保存该地址，用于摄像头重新上电后恢复传感器格式
    esp_cam_sensor_format_t sensor_format{};
    // 摄像头预览资源是否已经初始化
    std::atomic<bool> initialized{false};
    // 任务结束后保留句柄，由停止或下次启动的调用方回收栈和控制块。
    TaskHandle_t task_handle = nullptr;
    // 创建前置位，入口完成清理后复位；停止时等待该标志再删除任务。
    std::atomic<bool> task_active{false};
    // 摄像头预览任务是否正在运行
    std::atomic<bool> running{false};
    // 摄像头预览任务是否请求停止
    std::atomic<bool> stop_requested{false};
    // video 设备文件描述符
    int video_fd = -1;
    // 摄像头帧宽度
    uint32_t frame_width = 0;
    // 摄像头帧高度
    uint32_t frame_height = 0;
    // 摄像头帧缓冲区长度
    size_t frame_buffer_sizes[2] = {};
    // 摄像头 MMAP 缓冲区地址
    void* frame_buffers[2] = {};
    // PPA 输出缓冲区互斥锁
    SemaphoreHandle_t output_mutex = nullptr;
    // PPA 输出缓冲区
    std::unique_ptr<uint8_t, HeapCapsBufferDeleter> output_buffer;
    // PPA 输出缓冲区长度
    size_t output_buffer_size = 0;
    // PPA 输出图像宽度
    uint32_t output_width = 0;
    // PPA 输出图像高度
    uint32_t output_height = 0;
    // PPA 输出图像 stride
    uint32_t output_stride = 0;
    // PPA 输出图像旋转角度
    int output_rotation_angle = 0;
    // 启动后需要清空 PPA 输出缓冲区的帧数
    uint32_t clear_output_frames_remaining = 0;
    // 摄像头上电后需要丢弃的预热帧数
    uint32_t warmup_frames_remaining = 0;
    // 预览帧序号
    std::atomic<uint32_t> frame_sequence{0};
    // 按需抓拍原生帧目标缓冲区（受 output_mutex 保护）
    uint8_t* raw_capture_buffer = nullptr;
    size_t raw_capture_buffer_size = 0;
    bool raw_capture_done = false;
    CameraPreviewFrameInfo raw_capture_info{};
    // PPA SRM helper
    PpaSrmHelper ppa;
  };

#if !defined(CONFIG_LILYGO_DEVICE_DRIVER_DEVICE_VERSION_V2)
  struct EthernetState {
    // 用户是否已经请求停止以太网。
    std::atomic<bool> stop_requested{false};
    // 初始化任务是否正在运行
    std::atomic<bool> init_task_running{false};
    // 驱动是否已经初始化完成
    std::atomic<bool> driver_initialized{false};
    // 驱动是否已经启动
    std::atomic<bool> running{false};
    // 网线链路是否已经连接
    std::atomic<bool> link_up{false};
    // 是否已经获取 DHCP 地址
    std::atomic<bool> got_ip{false};
    // 启动或连接是否失败
    std::atomic<bool> start_failed{false};
    // 端口数量
    std::atomic<int> port_count{0};
    // 最近一次错误码
    std::atomic<int> last_error{0};
    // MAC 地址打包值
    std::atomic<uint64_t> mac_address{0};
    // DHCP IP 地址
    std::atomic<uint32_t> ip_address{0};
    // DHCP 子网掩码
    std::atomic<uint32_t> netmask{0};
    // DHCP 网关
    std::atomic<uint32_t> gateway{0};
    // ESP-IDF 以太网驱动句柄
    void* handle = nullptr;
  };
#endif

  struct WifiState {
    // 仅保护 SSID 和关联版本号的短时内存操作，不在锁内调用驱动。
    portMUX_TYPE link_cache_lock = portMUX_INITIALIZER_UNLOCKED;
    // 由关联事件写入的当前热点名称。
    char connected_ssid[kWifiSsidMaxLength + 1] = {};
    // 每次关联热点递增，防止慢查询覆盖重连后的信号。
    uint32_t link_generation = 0;
    // esp_hosted 桥接组件是否已经初始化完成
    std::atomic<bool> hosted_bridge_initialized{false};
    // 请求任务按需创建后复用；空闲时等待通知，避免反复分配任务栈。
    std::atomic<bool> init_worker_idle{false};
    std::atomic<bool> scan_worker_idle{false};
    std::atomic<bool> connect_worker_idle{false};
    TaskHandle_t init_task_handle = nullptr;
    TaskHandle_t scan_task_handle = nullptr;
    TaskHandle_t connect_task_handle = nullptr;
    // hosted WiFi 初始化任务是否正在运行
    std::atomic<bool> init_task_running{false};
    // hosted WiFi 驱动是否已经初始化完成
    std::atomic<bool> driver_initialized{false};
    // hosted WiFi 驱动是否已经启动
    std::atomic<bool> running{false};
    // hosted WiFi STA 是否已经关联到热点
    std::atomic<bool> connected{false};
    // hosted WiFi 是否已经获取 DHCP 地址
    std::atomic<bool> got_ip{false};
    // hosted WiFi 启动或连接是否失败
    std::atomic<bool> start_failed{false};
    // WiFi 连接重试次数
    std::atomic<int> retry_count{0};
    // WiFi 最近一次错误码
    std::atomic<int> last_error{0};
    // WiFi 最近一次断开原因
    std::atomic<int> disconnect_reason{0};
    // WiFi RSSI 信号强度
    std::atomic<int> rssi{0};
    // WiFi 连接信道
    std::atomic<int> channel{0};
    // WiFi STA MAC 地址打包值
    std::atomic<uint64_t> mac_address{0};
    // WiFi DHCP IP 地址
    std::atomic<uint32_t> ip_address{0};
    // WiFi DHCP 子网掩码
    std::atomic<uint32_t> netmask{0};
    // WiFi DHCP 网关
    std::atomic<uint32_t> gateway{0};
    // 每次取得 DHCP 地址后递增的连接版本号
    std::atomic<uint32_t> connection_generation{0};
    // ESP-IDF WiFi netif 指针
    void* netif = nullptr;
    // 是否正在执行异步 WiFi 扫描。
    std::atomic<bool> scan_running{false};
    // 扫描启动任务或非阻塞扫描完成事件是否还未结束。
    std::atomic<bool> scan_task_running{false};
    // 最近一次 WiFi 扫描是否失败。
    std::atomic<bool> scan_failed{false};
    // 扫描结果版本号，结果刷新后递增。
    std::atomic<uint32_t> scan_generation{0};
    // 当前缓存的有效热点数量。
    std::atomic<size_t> scan_network_count{0};
    // 供 UI 轮询读取的热点扫描缓存。
    WifiNetworkInfo scan_networks[kMaxWifiScanNetworkCount] = {};
    // 保护扫描结果数组，避免事件任务写入时 UI 同时读取。
    SemaphoreHandle_t scan_results_mutex = nullptr;
    // 用户是否已经请求关闭 WiFi。
    std::atomic<bool> stop_requested{false};
    // WiFi 连接任务是否正在后台执行。
    std::atomic<bool> connect_task_running{false};
    // WiFi 连接任务是否已经请求取消。
    std::atomic<bool> connect_cancel_requested{false};
    // 后台连接任务使用的 SSID 副本。
    char connect_ssid[kWifiSsidMaxLength + 1] = {};
    // 后台连接任务使用的密码副本。
    char connect_password[kWifiPasswordMaxLength + 1] = {};
  };

  struct WifiTimeTestState {
    // WiFi 获取时间测试是否已经请求
    std::atomic<bool> requested{false};
    // WiFi 获取时间测试是否正在运行
    std::atomic<bool> active{false};
    // SNTP 时间同步是否已经启动
    std::atomic<bool> sync_started{false};
    // SNTP 是否已经获取到有效时间
    std::atomic<bool> synced{false};
    // SNTP 最新一次从网络同步到的 UTC Unix 时间戳
    std::atomic<int64_t> sntp_unix_time{0};
    // SNTP 最新一次同步完成时的单调时间，单位为毫秒
    std::atomic<int64_t> sntp_sync_monotonic_ms{0};
    // 当前一轮入网检测已经启动的 SNTP 尝试次数
    std::atomic<int> sntp_attempt_count{0};
    // 每 10 秒触发下一次尝试，并在 30 秒时结束检测
    esp_timer_handle_t sntp_attempt_timer = nullptr;
    // 板级 RTC 网络校时任务是否正在运行
    std::atomic<bool> rtc_sync_task_running{false};
    // 最近一次写入板级 RTC 的 UTC Unix 时间戳
    std::atomic<int64_t> rtc_sync_unix_time{0};
    // 进入测试前驱动是否已启动
    bool previous_running = false;
    // 进入测试前 STA 是否已连接
    bool previous_connected = false;
    // 进入测试前工作模式是否有效
    bool previous_mode_valid = false;
    // 进入测试前 STA 配置是否有效
    bool previous_sta_config_valid = false;
    // 进入测试前工作模式
    wifi_mode_t previous_mode = WIFI_MODE_NULL;
    // 进入测试前 STA 配置
    wifi_config_t previous_sta_config = {};
  };

  struct RadioState {
    // 保护射频配置、发送事务和芯片状态。
    SemaphoreHandle_t mutex = nullptr;
    // 当前激活 Radio 配置的稳定 ID。
    uint32_t active_client_token = 0;
    // 当前发送消息的唯一序号，空闲时为 0。
    uint64_t transmit_request_token = 0;
    // 当前发送的软件看门狗截止时间，单位为微秒。
    int64_t transmit_deadline_us = 0;
    // 当前激活配置的 LoRa 调制和数据包参数。
    LoraRadioConfig lora_config;
    // 当前激活配置的 CC1101 GFSK 参数。
    GfskRadioConfig gfsk_config;
    // 当前激活配置的 nRF24L01 Enhanced ShockBurst 参数。
    EnhancedShockBurstRadioConfig enhanced_shock_burst_config;
    // 当前激活的物理射频芯片。
    radio::ChipType chip = radio::ChipType::kUnknown;
    // 当前激活的空中协议。
    radio::ProtocolType protocol = radio::ProtocolType::kUnknown;
    // 阻塞式扩展射频发送完成后交给非阻塞轮询发布的事件。
    RadioEvent pending_event;
    // CC1101 GDO0 是否已经注册数据包结束下降沿监听。
    bool receive_interrupt_initialized = false;
    // CC1101 GDO0 是否已经报告完整数据包结束。
    std::atomic<bool> receive_interrupt_pending{false};
    // 当前芯片是否处于连续接收或发送会话。
    bool active = false;
    // 当前芯片是否正在执行发送命令。
    bool transmitting = false;
    // 最近一次芯片操作是否需要重新激活配置。
    bool chip_error = false;
  };

  /**
   * @brief 按配置稳定 ID 查找活动射频会话状态
   * @param client_token 配置稳定 ID
   * @return 找到时返回对应射频状态，否则返回 nullptr
   */
  RadioState* FindRadioState(uint32_t client_token);

  /**
   * @brief 获取指定物理射频芯片对应的会话状态存储
   * @param chip 物理射频芯片类型
   * @return 芯片受支持时返回对应射频状态，否则返回 nullptr
   */
  RadioState* RadioStateForChip(radio::ChipType chip);

  /**
   * @brief 启用 CC1101 完整数据包结束下降沿监听
   * @return 监听启用成功或已经启用返回 true，否则返回 false
   */
  bool InitializeCc1101ReceiveInterrupt();

  /**
   * @brief 停止 CC1101 数据包结束中断监听
   * @return 监听关闭成功或尚未启用返回 true，否则返回 false
   */
  bool DeinitializeCc1101ReceiveInterrupt();

  /**
   * @brief 记录 CC1101 完整数据包结束信号
   * @param context 当前设备对象
   */
  static void Cc1101ReceiveInterruptHandler(void* context);

  /**
   * @brief 停止指定射频会话并清理芯片收发状态
   * @param state 待停止的射频会话状态
   * @return 会话和对应硬件成功进入非活动状态返回 true，否则返回 false
   */
  bool DeactivateRadioState(RadioState* state);

  /**
   * @brief 非阻塞处理指定射频会话的收发事件和软件看门狗
   * @param state 待轮询的射频会话状态
   * @param event 射频事件输出地址
   * @return 轮询及必要的硬件状态处理成功返回 true，否则返回 false
   */
  bool PollRadioState(RadioState* state, RadioEvent* event);

  /**
   * @brief 读取指定射频会话的硬件可用性和链路状态
   * @param state 待读取的射频会话状态
   * @param status 射频状态输出地址
   * @return 状态读取成功返回 true，否则返回 false
   */
  bool ReadRadioStateStatus(RadioState* state, RadioStatus* status);

  static constexpr int kDefaultKeyboardBacklightBrightnessPercent = 10;

  struct KeyboardExpansionRuntimeState {
    std::atomic<KeyboardExpansionState> state{
        KeyboardExpansionState::kDisabled};
    std::atomic<KeyboardExpansionComponentState> xl9555{
        KeyboardExpansionComponentState::kNotChecked};
    std::atomic<KeyboardExpansionComponentState> tca8418{
        KeyboardExpansionComponentState::kNotChecked};
    std::atomic<KeyboardExpansionComponentState> sy7200a{
        KeyboardExpansionComponentState::kNotChecked};
    std::atomic<KeyboardExpansionComponentState> cc1101{
        KeyboardExpansionComponentState::kNotChecked};
    std::atomic<KeyboardExpansionComponentState> nrf24l01{
        KeyboardExpansionComponentState::kNotChecked};
    std::atomic<KeyboardExpansionComponentState> st25r3916{
        KeyboardExpansionComponentState::kNotChecked};
    std::atomic<int> backlight_brightness_percent{
        kDefaultKeyboardBacklightBrightnessPercent};
    std::atomic<bool> shift_pressed{false};
    std::atomic<bool> function_pressed{false};
    std::atomic<bool> caps_lock_enabled{false};
    // 锁屏期间停止矩阵扫描，直到真正解锁后才恢复。
    std::atomic<bool> screen_lock_suspended{false};
    std::atomic<uint8_t> consecutive_read_failures{0};
    std::atomic<bool> interrupt_initialized{false};
    std::atomic<bool> connection_interrupt_pending{false};
    std::atomic<TickType_t> connection_interrupt_tick{0};
    std::atomic<bool> input_interrupt_pending{false};
    // 按键中断发生后由应用任务确认 TCA8418 是否仍可通信。
    std::atomic<bool> disconnection_check_pending{false};
    std::atomic<bool> task_running{false};
    std::atomic<uint32_t> scan_generation{0};
  };

  struct NfcState {
    // 保护 NFC 状态快照，RFAL 调用只由轮询任务执行。
    SemaphoreHandle_t mutex = nullptr;
    // NFC 轮询任务是否仍占用键盘扩展 ST25R3916。
    std::atomic<bool> task_active{false};
    // 是否请求轮询任务停止并关闭射频场。
    std::atomic<bool> stop_requested{false};
    NfcStatus status;
  };

  lilygo_device_driver::TDisplayP4Driver& driver_;
#if defined(CONFIG_LILYGO_DEVICE_DRIVER_DEVICE_VERSION_V2)
  // 串行化两路 USB 供电和 Type-C 外部电源检测。
  SemaphoreHandle_t otg_mutex_ = nullptr;
  bool otg_enabled_ = false;
  bool ethernet_power_enabled_ = false;
  bool type_c_source_role_enabled_ = false;
  bool type_c_output_enabled_ = false;
  UsbEthernetManager usb_ethernet_manager_{
      [this](bool enabled) { return SetEthernetPowerEnabled(enabled); }};
#endif
  std::unique_ptr<cpp_bus_driver::PlatformHal> tool_;
  UsbStorageManager usb_storage_manager_;
  ScreenProviderDisplayCallbacks display_callbacks_;
  // 应用层配置的电池额定容量，供电量统计和可配置电量计使用。
  Axp517ChargeFilter battery_charge_filter_;
  std::atomic<int> battery_capacity_mah_{
      lilygo_device_driver::t_display_p4::device::kBatteryInfo.capacity_mah};
  // 当前硬件版本的触摸中断是否已经完成注册。
  bool touch_interrupt_initialized_ = false;
  // ISR 与任务共享的原子通知标志；不依赖 volatile，也不在 ISR 中记录日志。
  std::atomic<bool> touch_interrupt_pending_{false};
  // 触摸读取诊断限频；只在屏幕事务保护的任务上下文中访问。
  uint32_t last_touch_read_diagnostic_ms_ = 0;
  // 轻度熄屏期间是否启用了触摸固件双击唤醒。
  bool touch_gesture_wake_enabled_ = false;
  // 连续总线读取错误计数，正常空报告也会清零。
  uint8_t consecutive_touch_bus_errors_ = 0;
  // RM69A10 软件渐变使用的当前亮度百分比。
  int rm69a10_brightness_percent_ = 0;
  // 扬声器播放状态，供 UI 和后台播放任务共享
  SpeakerState speaker_;
  // 振动播放状态，供 UI 和后台播放任务共享
  HapticState haptic_;
  // 麦克风采样状态，供 UI 和后台采样任务共享
  MicrophoneState microphone_;
  // AI 语音流式音频占用的编解码器方向状态
  std::atomic<bool> stream_playback_active_{false};
  std::atomic<bool> stream_capture_active_{false};
  // 摄像头预览状态，供 UI 和后台预览任务共享
  CameraPreviewState camera_preview_;
#if !defined(CONFIG_LILYGO_DEVICE_DRIVER_DEVICE_VERSION_V2)
  // 以太网运行状态，供事件回调和 UI 查询共享
  EthernetState ethernet_;
#endif
  // WiFi 运行状态，供事件回调和 UI 查询共享
  WifiState wifi_;
  // WiFi 获取时间测试状态，保存测试流程和进入前配置
  WifiTimeTestState wifi_time_test_;
  // 板载射频维护独立会话，同一芯片仅保留一条配置。
  RadioState radio_;
  RadioState cc1101_radio_;
  RadioState nrf24l01_radio_;
  uint8_t radio_poll_index_ = 0;
  // 可选键盘扩展的异步扫描和逐器件状态。
  KeyboardExpansionRuntimeState keyboard_expansion_;
  // 键盘扩展 ST25R3916 的 CIT 轮询状态。
  NfcState nfc_;
  std::atomic<bool> imu_enabled_{false};
  // 保留跨 UART 读取的半包和多语句卫星聚合状态。
  cpp_bus_driver::NmeaParser gps_parser_;
  gnss_utils::SatelliteTracker gps_satellites_;
  bool gps_running_ = false;
  GpsStatus gps_status_;
};

}  // namespace lilygo_box::hal
