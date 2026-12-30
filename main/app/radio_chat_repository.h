/*
 * @Description: Radio 聊天纯内存缓存与会话摘要仓库（退出 Radio 页面时自动清空）
 */
#pragma once

#include <cstddef>
#include <cstdint>

#include "app/storage/radio_storage.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace lilygo_box::app {

// 单条聊天文本缓冲区容量，包含字符串结尾字符。
inline constexpr size_t kRadioChatTextCapacity = 511;
// 消息时间文本缓冲区容量，包含字符串结尾字符。
inline constexpr size_t kRadioChatTimeCapacity = 16;
// Radio 主页面最新消息摘要缓冲区容量。
inline constexpr size_t kRadioChatSummaryCapacity = 96;
// 单个 Radio 配置在热缓存中最多保留的消息数量。
inline constexpr size_t kRadioChatActiveProfileCapacity = 64;
// 聊天页面单次渲染的最近消息数量。
inline constexpr size_t kRadioChatPageCapacity = 32;
// PSRAM 热缓存最多保留的消息总数。
inline constexpr size_t kRadioChatGlobalCapacity = 256;
// LittleFS 聊天日志最多保留的消息总数。
inline constexpr size_t kRadioChatStorageCapacity = 1024;
// 等待写入 LittleFS 的消息队列容量。
inline constexpr size_t kRadioChatPendingCapacity = 16;

enum class RadioChatDeliveryState : uint8_t {
  // 从对端接收的消息。
  kReceived,
  // 正在等待射频发送结果的消息。
  kSending,
  // 已成功发送的消息。
  kSent,
  // 发送失败的消息。
  kFailed,
};

enum class RadioChatMessageType : uint8_t {
  // 用户发送或接收的普通消息。
  kUser,
  // Radio 配置变更等系统提示。
  kSystem,
};

struct RadioChatMessage {
  // 跨缓存和磁盘记录使用的消息唯一序号。
  uint64_t sequence = 0;
  // 消息所属 Radio 配置的稳定 ID。
  uint32_t profile_id = 0;
  // 聊天页面显示的消息正文。
  char text[kRadioChatTextCapacity] = {};
  // 消息产生时的本地时间文本。
  char time[kRadioChatTimeCapacity] = {};
  // 消息内容类型。
  RadioChatMessageType type = RadioChatMessageType::kUser;
  // 消息接收或发送状态。
  RadioChatDeliveryState delivery = RadioChatDeliveryState::kReceived;
  // 接收信号强度，单位为四分之一 dBm。
  int16_t rssi_quarter_dbm = 0;
  // 接收信噪比，单位为四分之一 dB。
  int16_t snr_quarter_db = 0;
  // 接收芯片是否能够提供可量化的 RSSI。
  bool rssi_valid = true;
  // 接收芯片是否能够提供可量化的 SNR。
  bool snr_valid = true;
};

struct RadioChatProfileSummary {
  // 当前 Radio 配置的最新消息摘要。
  char latest_message[kRadioChatSummaryCapacity] = {};
  // 最新消息的本地时间文本。
  char latest_time[kRadioChatTimeCapacity] = {};
  // 当前 Radio 配置尚未查看的消息数量。
  uint16_t unread_count = 0;
};

class RadioChatRepository final {
 public:
  RadioChatRepository() = default;
  ~RadioChatRepository();

  RadioChatRepository(const RadioChatRepository&) = delete;
  RadioChatRepository& operator=(const RadioChatRepository&) = delete;

  /**
   * @brief 初始化 Radio 聊天热缓存
   * @return 热缓存可用时返回 true
   */
  bool Initialize();

  /**
   * @brief 补载指定 Radio 配置的聊天记录（纯内存模式为 no-op）
   * @param profile_ids Radio 配置 ID 数组
   * @param profile_count Radio 配置数量
   * @return 缓存可用时返回 true
   */
  bool LoadProfiles(const uint32_t* profile_ids, size_t profile_count);

  /**
   * @brief 追加消息并按单配置和全局容量执行淘汰
   * @param message 待追加消息
   * @return 分配给消息的稳定序号，失败返回 0
   */
  uint64_t Append(RadioChatMessage message);

  /**
   * @brief 更新指定消息的发送状态
   * @param sequence 消息序号
   * @param delivery 新发送状态
   * @return 找到并更新消息时返回 true
   */
  bool UpdateDelivery(uint64_t sequence, RadioChatDeliveryState delivery);

  /**
   * @brief 将指定配置的全部等待发送消息标记为失败
   * @param profile_id Radio 配置 ID
   */
  void FailPending(uint32_t profile_id);

  /**
   * @brief 获取指定配置最近消息的只读视图
   * @param profile_id Radio 配置 ID
   * @param messages 消息指针输出数组
   * @param capacity 输出数组容量
   * @return 写入输出数组的消息数量
   */
  size_t GetRecent(uint32_t profile_id, const RadioChatMessage** messages,
      size_t capacity) const;

  /**
   * @brief 获取当前 RAM 热缓存中的聊天消息总数
   * @return 当前缓存中有效消息的数量
   */
  size_t GetCachedMessageCount() const;

  /**
   * @brief 获取指定配置最早一条等待射频结果的消息
   * @param profile_id Radio 配置 ID
   * @param message 消息副本输出
   * @return 存在等待消息时返回 true
   */
  bool GetOldestPending(uint32_t profile_id, RadioChatMessage* message) const;

  /**
   * @brief 获取指定配置的最新消息摘要与未读数量
   * @param profile_id Radio 配置 ID
   * @param summary 摘要输出
   * @return 配置存在聊天状态时返回 true
   */
  bool GetProfileSummary(
      uint32_t profile_id, RadioChatProfileSummary* summary) const;

  /**
   * @brief 将指定配置标记为最近访问并提高其热缓存保留优先级
   * @param profile_id Radio 配置 ID
   */
  void TouchProfile(uint32_t profile_id);

  /**
   * @brief 增加指定配置的未读数量
   * @param profile_id Radio 配置 ID
   */
  void IncrementUnread(uint32_t profile_id);

  /**
   * @brief 清空指定配置的未读数量
   * @param profile_id Radio 配置 ID
   */
  void MarkRead(uint32_t profile_id);

  /**
   * @brief 删除指定 Radio 配置的 RAM 聊天记录
   * @param profile_id Radio 配置 ID
   */
  void RemoveProfile(uint32_t profile_id);

  /**
   * @brief 清空全部 Radio 聊天缓存、会话摘要和未读计数（退出 Radio 页面时调用）
   */
  void ClearAll();

  /**
   * @brief 刷写待保存消息（纯内存模式为 no-op，始终返回 true）
   * @param maximum_records 未使用
   * @return 始终返回 true
   */
  bool FlushPending(size_t maximum_records);

  /**
   * @brief 查询是否存在等待写入或整理的聊天记录（纯内存模式始终为 false）
   * @return 始终返回 false
   */
  bool HasPendingWrites() const;

  /**
   * @brief 获取聊天数据目录（纯内存模式无磁盘目录，返回 false）
   * @param output 路径输出缓冲区
   * @param output_size 输出缓冲区大小
   * @return 始终返回 false
   */
  bool GetStorageDirectory(char* output, size_t output_size) const;

 private:
  struct Entry;
  struct ProfileState;
  class ScopedLock;

  bool Lock() const;
  void Unlock() const;
  bool InitializeCache();
  Entry* FindEntry(uint64_t sequence);
  Entry* SelectInsertionEntry(uint32_t profile_id);
  ProfileState* FindProfileState(uint32_t profile_id, bool create);
  const ProfileState* FindProfileState(uint32_t profile_id) const;
  void RefreshProfileSummary(uint32_t profile_id);

  // 固定容量的消息热缓存，优先分配在 PSRAM。
  Entry* entries_ = nullptr;
  // Radio 配置的摘要、未读数和最近访问状态。
  ProfileState* profile_states_ = nullptr;
  // entries_ 的实际容量，PSRAM 失败时使用回退容量。
  size_t capacity_ = 0;
  // 搜索空闲缓存条目时使用的循环起点。
  size_t insertion_cursor_ = 0;
  // 当前运行会话中分配下一条消息唯一序号的计数器。
  uint64_t next_sequence_ = 1;
  // 维护消息显示先后关系的运行时顺序计数器。
  uint64_t next_entry_order_ = 1;
  // 维护 Radio 配置最近访问顺序的计数器。
  uint64_t next_access_order_ = 1;
  // 仓库递归互斥锁使用的静态控制块。
  mutable StaticSemaphore_t mutex_buffer_ = {};
  // 保护 RAM 缓存状态的递归互斥锁。
  mutable SemaphoreHandle_t mutex_ = nullptr;
};

/**
 * @brief 获取应用进程内共享的 Radio 聊天仓库
 * @return Radio 聊天仓库引用
 */
RadioChatRepository& GetRadioChatRepository();

}  // namespace lilygo_box::app
