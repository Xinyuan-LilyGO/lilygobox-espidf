/*
 * @Description: Radio 聊天纯内存缓存与会话摘要仓库实现（不写 LittleFS，退出页面清空）
 */
#include "app/radio_chat_repository.h"

#include <algorithm>
#include <array>
#include <cstring>

#include "app/storage/storage_internal.h"
#include "base/logger.h"
#include "base/memory.h"
#include "esp_random.h"

namespace lilygo_box::app {
namespace {

// PSRAM 分配失败时使用的回退消息容量。
constexpr size_t kFallbackGlobalCapacity = 32;

bool IsFinalDelivery(RadioChatDeliveryState delivery) {
  return delivery != RadioChatDeliveryState::kSending;
}

void CopyBoundedString(char* dest, size_t dest_size, const char* source) {
  if (dest == nullptr || dest_size == 0) {
    return;
  }
  if (source == nullptr) {
    dest[0] = '\0';
    return;
  }
  const size_t length = std::strlen(source);
  const size_t copy_length = std::min(length, dest_size - 1);
  if (copy_length > 0) {
    std::memcpy(dest, source, copy_length);
  }
  dest[copy_length] = '\0';
}

}  // namespace

struct RadioChatRepository::Entry {
  RadioChatMessage message;
  uint64_t order = 0;
  bool used = false;
};

struct RadioChatRepository::ProfileState {
  uint32_t profile_id = 0;
  uint16_t unread_count = 0;
  uint64_t last_access_order = 0;
  char latest_message[kRadioChatSummaryCapacity] = {};
  char latest_time[kRadioChatTimeCapacity] = {};
};

class RadioChatRepository::ScopedLock final {
 public:
  explicit ScopedLock(const RadioChatRepository* repository)
      : repository_(repository),
        locked_(repository_ != nullptr && repository_->Lock()) {}

  ~ScopedLock() {
    if (locked_) {
      repository_->Unlock();
    }
  }

  bool locked() const { return locked_; }

 private:
  const RadioChatRepository* repository_ = nullptr;
  bool locked_ = false;
};

RadioChatRepository::~RadioChatRepository() {
  memory::Free(entries_, memory::Module::kRadio);
  memory::Free(profile_states_, memory::Module::kRadio);
}

bool RadioChatRepository::Lock() const {
  if (mutex_ == nullptr) {
    mutex_ = xSemaphoreCreateRecursiveMutexStatic(&mutex_buffer_);
  }
  return mutex_ != nullptr &&
         xSemaphoreTakeRecursive(mutex_, portMAX_DELAY) == pdTRUE;
}

void RadioChatRepository::Unlock() const {
  if (mutex_ != nullptr) {
    xSemaphoreGiveRecursive(mutex_);
  }
}

bool RadioChatRepository::InitializeCache() {
  if (entries_ != nullptr && profile_states_ != nullptr) {
    return true;
  }
  entries_ = static_cast<Entry*>(memory::AllocateZeroed(kRadioChatGlobalCapacity,
      sizeof(Entry), memory::Policy::kPsram, memory::Module::kRadio));
  if (entries_ != nullptr) {
    capacity_ = kRadioChatGlobalCapacity;
  } else {
    entries_ = static_cast<Entry*>(memory::AllocateZeroed(kFallbackGlobalCapacity,
        sizeof(Entry), memory::Policy::kPsram, memory::Module::kRadio));
    capacity_ = entries_ == nullptr ? 0 : kFallbackGlobalCapacity;
    LogMessage(LogLevel::kWarning, __FILE__, __LINE__,
        "Radio chat PSRAM allocation failed, capacity=%u\n",
        static_cast<unsigned>(capacity_));
  }
  profile_states_ =
      static_cast<ProfileState*>(memory::AllocateZeroed(kRadioProfileCapacity,
          sizeof(ProfileState), memory::Policy::kPsram, memory::Module::kRadio));
  if (entries_ == nullptr || profile_states_ == nullptr) {
    memory::Free(entries_, memory::Module::kRadio);
    memory::Free(profile_states_, memory::Module::kRadio);
    entries_ = nullptr;
    profile_states_ = nullptr;
    capacity_ = 0;
    LogMessage(LogLevel::kError, __FILE__, __LINE__,
        "Radio chat cache allocation failed\n");
    return false;
  }
  const uint32_t session_id = std::max(esp_random(), uint32_t{1});
  next_sequence_ = (static_cast<uint64_t>(session_id) << 32) | 1;
  return true;
}

bool RadioChatRepository::Initialize() {
  ScopedLock lock(this);
  return lock.locked() && InitializeCache();
}

bool RadioChatRepository::LoadProfiles(
    const uint32_t* profile_ids, size_t profile_count) {
  static_cast<void>(profile_ids);
  static_cast<void>(profile_count);
  ScopedLock lock(this);
  return lock.locked() && InitializeCache();
}

RadioChatRepository::ProfileState* RadioChatRepository::FindProfileState(
    uint32_t profile_id, bool create) {
  if (profile_id == 0 || profile_states_ == nullptr) {
    return nullptr;
  }
  ProfileState* empty = nullptr;
  for (size_t index = 0; index < kRadioProfileCapacity; ++index) {
    ProfileState& state = profile_states_[index];
    if (state.profile_id == profile_id) {
      return &state;
    }
    if (empty == nullptr && state.profile_id == 0) {
      empty = &state;
    }
  }
  if (create && empty != nullptr) {
    *empty = ProfileState{};
    empty->profile_id = profile_id;
    return empty;
  }
  return nullptr;
}

const RadioChatRepository::ProfileState* RadioChatRepository::FindProfileState(
    uint32_t profile_id) const {
  if (profile_id == 0 || profile_states_ == nullptr) {
    return nullptr;
  }
  for (size_t index = 0; index < kRadioProfileCapacity; ++index) {
    if (profile_states_[index].profile_id == profile_id) {
      return &profile_states_[index];
    }
  }
  return nullptr;
}

RadioChatRepository::Entry* RadioChatRepository::FindEntry(uint64_t sequence) {
  if (entries_ == nullptr || sequence == 0) {
    return nullptr;
  }
  for (size_t index = 0; index < capacity_; ++index) {
    if (entries_[index].used && entries_[index].message.sequence == sequence) {
      return &entries_[index];
    }
  }
  return nullptr;
}

RadioChatRepository::Entry* RadioChatRepository::SelectInsertionEntry(
    uint32_t profile_id) {
  if (entries_ == nullptr || capacity_ == 0 || profile_id == 0) {
    return nullptr;
  }
  size_t profile_count = 0;
  Entry* oldest_profile_entry = nullptr;
  Entry* oldest_global_entry = nullptr;
  Entry* least_recent_other_entry = nullptr;
  uint64_t least_recent_other_order = UINT64_MAX;
  const size_t profile_capacity =
      std::min(kRadioChatActiveProfileCapacity, capacity_);
  for (size_t index = 0; index < capacity_; ++index) {
    Entry& entry = entries_[index];
    if (!entry.used) {
      continue;
    }
    if (entry.message.profile_id == profile_id) {
      ++profile_count;
    }
    if (!IsFinalDelivery(entry.message.delivery)) {
      continue;
    }
    if (oldest_global_entry == nullptr ||
        entry.order < oldest_global_entry->order) {
      oldest_global_entry = &entry;
    }
    if (entry.message.profile_id == profile_id) {
      if (oldest_profile_entry == nullptr ||
          entry.order < oldest_profile_entry->order) {
        oldest_profile_entry = &entry;
      }
    } else {
      const ProfileState* state = FindProfileState(entry.message.profile_id);
      const uint64_t access_order =
          state == nullptr ? 0 : state->last_access_order;
      if (least_recent_other_entry == nullptr ||
          access_order < least_recent_other_order ||
          (access_order == least_recent_other_order &&
              entry.order < least_recent_other_entry->order)) {
        least_recent_other_entry = &entry;
        least_recent_other_order = access_order;
      }
    }
  }
  if (profile_count >= profile_capacity && oldest_profile_entry != nullptr) {
    return oldest_profile_entry;
  }
  for (size_t offset = 0; offset < capacity_; ++offset) {
    const size_t index = (insertion_cursor_ + offset) % capacity_;
    if (!entries_[index].used) {
      insertion_cursor_ = (index + 1) % capacity_;
      return &entries_[index];
    }
  }
  return least_recent_other_entry == nullptr ? oldest_global_entry
                                             : least_recent_other_entry;
}

uint64_t RadioChatRepository::Append(RadioChatMessage message) {
  ScopedLock lock(this);
  StorageCacheLock storage_lock;
  if (!lock.locked() || !storage_lock.IsLocked() ||
      AreStorageUpdatesFrozenLocked() || !InitializeCache() ||
      message.profile_id == 0) {
    return 0;
  }
  TouchProfile(message.profile_id);
  Entry* entry = SelectInsertionEntry(message.profile_id);
  if (entry == nullptr) {
    return 0;
  }
  const uint32_t replaced_profile_id =
      entry->used ? entry->message.profile_id : 0;
  message.sequence = next_sequence_++;
  entry->message = message;
  entry->order = next_entry_order_++;
  entry->used = true;
  if (replaced_profile_id != 0 && replaced_profile_id != message.profile_id) {
    RefreshProfileSummary(replaced_profile_id);
  }
  RefreshProfileSummary(message.profile_id);
  return message.sequence;
}

bool RadioChatRepository::UpdateDelivery(
    uint64_t sequence, RadioChatDeliveryState delivery) {
  ScopedLock lock(this);
  StorageCacheLock storage_lock;
  if (!lock.locked() || !storage_lock.IsLocked() ||
      AreStorageUpdatesFrozenLocked()) {
    return false;
  }
  Entry* entry = FindEntry(sequence);
  if (entry == nullptr) {
    return false;
  }
  entry->message.delivery = delivery;
  return true;
}

void RadioChatRepository::FailPending(uint32_t profile_id) {
  ScopedLock lock(this);
  StorageCacheLock storage_lock;
  if (!lock.locked() || !storage_lock.IsLocked() ||
      AreStorageUpdatesFrozenLocked()) {
    return;
  }
  for (size_t index = 0; index < capacity_; ++index) {
    Entry& entry = entries_[index];
    if (entry.used && entry.message.profile_id == profile_id &&
        entry.message.delivery == RadioChatDeliveryState::kSending) {
      entry.message.delivery = RadioChatDeliveryState::kFailed;
    }
  }
}

size_t RadioChatRepository::GetRecent(uint32_t profile_id,
    const RadioChatMessage** messages, size_t capacity) const {
  ScopedLock lock(this);
  if (!lock.locked() || entries_ == nullptr || messages == nullptr ||
      capacity == 0) {
    return 0;
  }
  std::array<const Entry*, kRadioChatActiveProfileCapacity> matching = {};
  size_t matching_count = 0;
  for (size_t index = 0; index < capacity_; ++index) {
    if (entries_[index].used &&
        entries_[index].message.profile_id == profile_id) {
      if (matching_count < matching.size()) {
        matching[matching_count++] = &entries_[index];
      }
    }
  }
  std::sort(matching.begin(), matching.begin() + matching_count,
      [](const Entry* lhs, const Entry* rhs) {
        return lhs->order < rhs->order;
      });
  const size_t output_count = std::min(matching_count, capacity);
  const size_t first = matching_count - output_count;
  for (size_t index = 0; index < output_count; ++index) {
    messages[index] = matching[first + index] == nullptr
                          ? nullptr
                          : &matching[first + index]->message;
  }
  return output_count;
}

size_t RadioChatRepository::GetCachedMessageCount() const {
  ScopedLock lock(this);
  if (!lock.locked() || entries_ == nullptr) {
    return 0;
  }
  return static_cast<size_t>(std::count_if(entries_, entries_ + capacity_,
      [](const Entry& entry) { return entry.used; }));
}

bool RadioChatRepository::GetOldestPending(
    uint32_t profile_id, RadioChatMessage* message) const {
  ScopedLock lock(this);
  if (!lock.locked() || profile_id == 0 || message == nullptr ||
      entries_ == nullptr) {
    return false;
  }
  const Entry* oldest = nullptr;
  for (size_t index = 0; index < capacity_; ++index) {
    const Entry& entry = entries_[index];
    if (!entry.used || entry.message.profile_id != profile_id ||
        entry.message.delivery != RadioChatDeliveryState::kSending) {
      continue;
    }
    if (oldest == nullptr || entry.order < oldest->order) {
      oldest = &entry;
    }
  }
  if (oldest == nullptr) {
    return false;
  }
  *message = oldest->message;
  return true;
}

void RadioChatRepository::RefreshProfileSummary(uint32_t profile_id) {
  ProfileState* state = FindProfileState(profile_id, true);
  if (state == nullptr) {
    return;
  }
  const Entry* latest = nullptr;
  for (size_t index = 0; index < capacity_; ++index) {
    const Entry& entry = entries_[index];
    if (entry.used && entry.message.profile_id == profile_id &&
        (latest == nullptr || entry.order > latest->order)) {
      latest = &entry;
    }
  }
  if (latest == nullptr) {
    state->latest_message[0] = '\0';
    state->latest_time[0] = '\0';
    return;
  }
  CopyBoundedString(state->latest_message, sizeof(state->latest_message),
      latest->message.text);
  CopyBoundedString(
      state->latest_time, sizeof(state->latest_time), latest->message.time);
}

bool RadioChatRepository::GetProfileSummary(
    uint32_t profile_id, RadioChatProfileSummary* summary) const {
  ScopedLock lock(this);
  if (!lock.locked() || summary == nullptr) {
    return false;
  }
  *summary = RadioChatProfileSummary{};
  const ProfileState* state = FindProfileState(profile_id);
  if (state == nullptr) {
    return false;
  }
  CopyBoundedString(summary->latest_message, sizeof(summary->latest_message),
      state->latest_message);
  CopyBoundedString(
      summary->latest_time, sizeof(summary->latest_time), state->latest_time);
  summary->unread_count = state->unread_count;
  return true;
}

void RadioChatRepository::TouchProfile(uint32_t profile_id) {
  ScopedLock lock(this);
  if (!lock.locked()) {
    return;
  }
  ProfileState* state = FindProfileState(profile_id, true);
  if (state != nullptr) {
    state->last_access_order = next_access_order_++;
  }
}

void RadioChatRepository::IncrementUnread(uint32_t profile_id) {
  ScopedLock lock(this);
  if (!lock.locked()) {
    return;
  }
  ProfileState* state = FindProfileState(profile_id, true);
  if (state != nullptr && state->unread_count < UINT16_MAX) {
    ++state->unread_count;
  }
}

void RadioChatRepository::MarkRead(uint32_t profile_id) {
  ScopedLock lock(this);
  if (!lock.locked()) {
    return;
  }
  ProfileState* state = FindProfileState(profile_id, false);
  if (state != nullptr && state->unread_count != 0) {
    state->unread_count = 0;
  }
}

void RadioChatRepository::RemoveProfile(uint32_t profile_id) {
  ScopedLock lock(this);
  StorageCacheLock storage_lock;
  if (!lock.locked() || !storage_lock.IsLocked() ||
      AreStorageUpdatesFrozenLocked() || profile_id == 0) {
    return;
  }
  for (size_t index = 0; index < capacity_; ++index) {
    if (entries_[index].used &&
        entries_[index].message.profile_id == profile_id) {
      entries_[index] = Entry{};
    }
  }
  ProfileState* state = FindProfileState(profile_id, false);
  if (state != nullptr) {
    *state = ProfileState{};
  }
}

void RadioChatRepository::ClearAll() {
  ScopedLock lock(this);
  if (!lock.locked()) {
    return;
  }
  if (entries_ != nullptr) {
    for (size_t index = 0; index < capacity_; ++index) {
      entries_[index] = Entry{};
    }
  }
  if (profile_states_ != nullptr) {
    for (size_t index = 0; index < kRadioProfileCapacity; ++index) {
      profile_states_[index] = ProfileState{};
    }
  }
  insertion_cursor_ = 0;
}

bool RadioChatRepository::FlushPending(size_t maximum_records) {
  static_cast<void>(maximum_records);
  return true;
}

bool RadioChatRepository::HasPendingWrites() const { return false; }

bool RadioChatRepository::GetStorageDirectory(
    char* output, size_t output_size) const {
  if (output != nullptr && output_size > 0) {
    output[0] = '\0';
  }
  return false;
}

RadioChatRepository& GetRadioChatRepository() {
  static RadioChatRepository repository;
  return repository;
}

}  // namespace lilygo_box::app
