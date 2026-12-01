/*
 * @Description: 管理板端 PSRAM 智能体聊天快照和异步发送回执
 */
#pragma once

#include <cstddef>
#include <cstdint>

namespace lilygo_box::app {

constexpr size_t kAgentChatCapacity = 20;
constexpr size_t kAgentChatTextBytes = 384;

struct AgentChatInfo {
  uint32_t revision = 0;
  size_t count = 0;
  bool can_send = false;
  char scope[96] = {};
  char title[96] = {};
};

struct AgentChatMessage {
  bool outgoing = false;
  char text[kAgentChatTextBytes + 1] = {};
  char error[129] = {};
};

/**
 * @brief 开始接收桌面端推送的新快照，发布前不影响界面正在读取的快照
 * @param scope 会话标识，以 NUL 结尾，最多 95 字节；空字符串表示未绑定会话
 * @param title UTF-8 会话标题，以 NUL 结尾，最多 95 字节
 * @param can_send 桌面端当前是否受理板端输入；未绑定会话时忽略
 */
void BeginAgentChat(const char* scope, const char* title, bool can_send);

/**
 * @brief 按从旧到新的顺序追加消息到接收中的快照，超出容量时忽略
 * @param outgoing 为 true 时是用户发出的消息，否则是智能体回复
 * @param text 以 NUL 结尾的 UTF-8 正文，最多 kAgentChatTextBytes 字节；有错误摘要时可为空
 * @param error 本轮回复的错误摘要，最多 128 个 UTF-8 字节，普通消息传空串
 */
void AppendAgentChatMessage(bool outgoing, const char* text, const char* error);

/**
 * @brief 原子发布接收中的聊天快照；未在接收时不执行任何操作
 *
 * 首次发布、会话标识或消息列表变化时推进修订号；只更新标题或发送权限时不推进。
 */
void PublishAgentChat();

/**
 * @brief 丢弃接收中和已发布的聊天快照，释放对应的 PSRAM 缓冲区
 *
 * 同时清除最近一次发送回执，并推进修订号，使旧快照的读取请求失效。
 */
void ClearAgentChat();

/**
 * @brief 读取已发布快照的元数据，界面再按其修订号逐条读取消息
 * @return 元数据副本；尚未发布快照时消息数为零，仍返回当前修订号
 */
AgentChatInfo ReadAgentChatInfo();

/**
 * @brief 读取指定修订的消息，避免界面在换批时混用两个快照
 * @param revision ReadAgentChatInfo 返回的修订号
 * @param index 从零开始的消息序号，按从旧到新排列
 * @param message 接收消息副本，返回 false 时不修改
 * @return 已发布快照的修订号匹配且成功复制消息时返回 true
 */
bool ReadAgentChatMessage(uint32_t revision, size_t index,
                          AgentChatMessage* message);

/**
 * @brief 记录最新一条发送结果，覆盖之前的回执
 * @param request_id 板端发出请求时使用的非零编号
 * @param accepted 桌面端是否受理该文本；本地发送失败时为 false
 */
void SetAgentChatSendResult(uint32_t request_id, bool accepted);

/**
 * @brief 按请求编号查询发送回执，不消费结果
 * @param request_id 待确认的非零请求编号
 * @param accepted 接收是否受理；返回 false 时不修改
 * @return 找到匹配回执并写入结果时返回 true，与是否受理无关
 */
bool ReadAgentChatSendResult(uint32_t request_id, bool* accepted);

}  // namespace lilygo_box::app
