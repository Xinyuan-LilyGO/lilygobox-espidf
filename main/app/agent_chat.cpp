/*
 * @Description: 通过 PSRAM 双缓冲接收并发布智能体聊天快照，不写入 Flash
 */
#include "app/agent_chat.h"

#include <cstring>
#include <mutex>
#include <new>

#include "esp_heap_caps.h"

namespace lilygo_box::app {
namespace {

struct ChatBuffer {
  AgentChatInfo info;
  AgentChatMessage messages[kAgentChatCapacity];
};

std::mutex chat_mutex;
ChatBuffer* published = nullptr;
ChatBuffer* incoming = nullptr;
bool receiving = false;
uint32_t revision = 0;
uint32_t result_id = 0;
bool result_accepted = false;

ChatBuffer* AllocateBuffer() {
  void* storage = heap_caps_malloc(sizeof(ChatBuffer),
                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  return storage == nullptr ? nullptr : new (storage) ChatBuffer{};
}

}  // namespace

void BeginAgentChat(const char* scope, const char* title, bool can_send) {
  std::lock_guard<std::mutex> lock(chat_mutex);
  receiving = false;
  if (std::strlen(scope) >= sizeof(AgentChatInfo::scope) ||
      std::strlen(title) >= sizeof(AgentChatInfo::title)) {
    return;
  }
  if (incoming == nullptr) incoming = AllocateBuffer();
  if (incoming == nullptr) return;
  incoming->info = {};
  std::strcpy(incoming->info.scope, scope);
  std::strcpy(incoming->info.title, title);
  incoming->info.can_send = can_send && scope[0] != '\0';
  receiving = true;
}

void AppendAgentChatMessage(bool outgoing, const char* text, const char* error) {
  std::lock_guard<std::mutex> lock(chat_mutex);
  if (outgoing || std::strlen(error) >= sizeof(AgentChatMessage::error)) error = "";
  if (!receiving || incoming->info.count >= kAgentChatCapacity ||
      (text[0] == '\0' && error[0] == '\0') || std::strlen(text) > kAgentChatTextBytes) {
    return;
  }
  auto& message = incoming->messages[incoming->info.count++];
  message.outgoing = outgoing;
  std::strcpy(message.text, text);
  std::strcpy(message.error, error);
}

void PublishAgentChat() {
  std::lock_guard<std::mutex> lock(chat_mutex);
  if (!receiving) return;
  const auto& info = incoming->info;
  bool unchanged = published != nullptr &&
      published->info.count == info.count &&
      std::strcmp(published->info.scope, info.scope) == 0;
  for (size_t index = 0; unchanged && index < info.count; ++index) {
    const auto& previous = published->messages[index];
    const auto& next = incoming->messages[index];
    unchanged = previous.outgoing == next.outgoing &&
        std::strcmp(previous.text, next.text) == 0 && std::strcmp(previous.error, next.error) == 0;
  }
  incoming->info.revision = unchanged ? revision : ++revision;
  auto* previous = published;
  published = incoming;
  incoming = previous;
  receiving = false;
}

void ClearAgentChat() {
  std::lock_guard<std::mutex> lock(chat_mutex);
  heap_caps_free(published);
  heap_caps_free(incoming);
  published = nullptr;
  incoming = nullptr;
  receiving = false;
  result_id = 0;
  ++revision;
}

AgentChatInfo ReadAgentChatInfo() {
  std::lock_guard<std::mutex> lock(chat_mutex);
  if (published != nullptr) return published->info;
  return {.revision = revision};
}

bool ReadAgentChatMessage(uint32_t expected_revision, size_t index,
                          AgentChatMessage* message) {
  std::lock_guard<std::mutex> lock(chat_mutex);
  if (published == nullptr || expected_revision != revision ||
      index >= published->info.count || message == nullptr) {
    return false;
  }
  *message = published->messages[index];
  return true;
}

void SetAgentChatSendResult(uint32_t request_id, bool accepted) {
  std::lock_guard<std::mutex> lock(chat_mutex);
  result_id = request_id;
  result_accepted = accepted;
}

bool ReadAgentChatSendResult(uint32_t request_id, bool* accepted) {
  std::lock_guard<std::mutex> lock(chat_mutex);
  if (request_id == 0 || request_id != result_id || accepted == nullptr) {
    return false;
  }
  *accepted = result_accepted;
  return true;
}

}  // namespace lilygo_box::app
