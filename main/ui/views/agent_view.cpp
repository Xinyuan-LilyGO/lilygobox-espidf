/*
 * @Description: 智能体聊天页面
 */
#include "ui/views/agent_view.h"

#include <algorithm>
#include <cstring>
#include <new>
#include <string>

#include "app/agent_chat.h"
#include "app/app_connection.h"
#include "app/voice_bridge.h"
#include "ui/haptic_feedback.h"
#include "ui/input/back_navigation_controller.h"
#include "ui/input/encoder_navigation.h"
#include "ui/resources/fonts/font_assets.h"
#include "ui/resources/fonts/icon_assets.h"
#include "ui/resources/images/image_assets.h"
#include "ui/theme/theme_provider.h"
#include "ui/views/app_view_layout.h"
#include "ui/widgets/navigation_drawer.h"
#include "ui/widgets/shared_keyboard.h"

namespace lilygo_box::ui {
namespace {

constexpr uint32_t kSendTimeoutMs = 5000;
constexpr int kSidePad = 18;
uint32_t next_request_id = 0;

struct AgentViewState {
  AppViewConfig config;
  NavigationDrawerState drawer;
  const char* title = "Agent";
  app::AgentChatInfo chat;
  lv_obj_t* root = nullptr;
  lv_obj_t* header = nullptr;
  lv_obj_t* title_label = nullptr;
  lv_obj_t* status = nullptr;
  lv_obj_t* timeline = nullptr;
  lv_obj_t* history = nullptr;
  lv_obj_t* live_label = nullptr;
  lv_obj_t* empty_label = nullptr;
  lv_obj_t* composer = nullptr;
  lv_obj_t* input = nullptr;
  lv_obj_t* microphone = nullptr;
  lv_obj_t* microphone_icon = nullptr;
  lv_obj_t* send = nullptr;
  lv_obj_t* send_icon = nullptr;
  lv_obj_t* keyboard = nullptr;
  lv_timer_t* timer = nullptr;
  int chat_top = 0;
  int composer_height = 0;
  int keyboard_inset = -1;
  uint32_t rendered_revision = UINT32_MAX;
  uint32_t voice_revision = UINT32_MAX;
  uint32_t pending_request = 0;
  uint32_t request_started = 0;
  bool connected = false;
  bool send_failed = false;
  std::string last_reply;
};

/**
 * @brief 为聊天文字保留原字号，并在启用中文字库时补充缺失字形
 * @tparam BaseFont 标题或正文字体
 * @return 可在视图整个生命周期内复用的字体，不修改全局字体资源
 */
template <const lv_font_t& BaseFont = lvgl_font_google_sans_flex_24>
const lv_font_t* ChatFont() {
  static const auto with_fallback = [] {
    auto font = BaseFont;
    font.fallback = &lvgl_font_noto_sans_sc_24;
    return font;
  }();
  return &with_fallback;
}

void Show(lv_obj_t* object, bool visible) {
  if (visible) lv_obj_remove_flag(object, LV_OBJ_FLAG_HIDDEN);
  else lv_obj_add_flag(object, LV_OBJ_FLAG_HIDDEN);
}

void Enable(lv_obj_t* object, bool enabled) {
  if (enabled) lv_obj_remove_state(object, LV_STATE_DISABLED);
  else lv_obj_add_state(object, LV_STATE_DISABLED);
}

lv_obj_t* FlatContainer(lv_obj_t* parent) {
  auto* object = lv_obj_create(parent);
  lv_obj_remove_style_all(object);
  lv_obj_remove_flag(object, LV_OBJ_FLAG_SCROLLABLE);
  return object;
}

lv_obj_t* Label(lv_obj_t* parent, const char* text, const lv_font_t* font,
                uint32_t color) {
  auto* label = lv_label_create(parent);
  lv_label_set_text(label, text);
  lv_obj_set_style_text_font(label, font, 0);
  lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
  return label;
}

lv_obj_t* IconButton(lv_obj_t* parent, const char* symbol, const lv_font_t* font, int size,
                     uint32_t foreground, uint32_t pressed,
                     lv_obj_t** icon_label = nullptr) {
  auto* button = lv_button_create(parent);
  lv_obj_remove_style_all(button);
  lv_obj_remove_flag(button, LV_OBJ_FLAG_CLICK_FOCUSABLE);
  lv_obj_set_size(button, size, size);
  lv_obj_set_style_radius(button, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(button, lv_color_hex(pressed), LV_STATE_PRESSED);
  lv_obj_set_style_bg_opa(button, LV_OPA_COVER, LV_STATE_PRESSED);
  auto* label = Label(button, symbol, font, foreground);
  lv_obj_center(label);
  if (icon_label != nullptr) *icon_label = label;
  return button;
}

void SetText(lv_obj_t* label, const char* text) {
  if (std::strcmp(lv_label_get_text(label), text) != 0) {
    lv_label_set_text(label, text);
  }
}

bool HasDraft(lv_obj_t* input) {
  const char* text = lv_textarea_get_text(input);
  return text[std::strspn(text, " \t\r\n")] != '\0';
}

void UpdateComposer(AgentViewState* state) {
  const bool has_chat = state->connected && state->chat.scope[0] != '\0';
  const bool can_send = has_chat && state->chat.can_send &&
      state->pending_request == 0 && HasDraft(state->input);
  Enable(state->input, state->pending_request == 0);
  Enable(state->send, can_send);
  const auto& colors = theme::GetThemeColors(state->config.theme_provider);
  lv_obj_set_style_text_color(state->send_icon, lv_color_hex(can_send
      ? theme::FixedColors().on_action : colors.disabled_content), 0);
}

// 键盘显隐时调整消息区；用户正在向上翻看时不强制滚到最后。
void UpdateLayout(AgentViewState* state) {
  const int inset = state->keyboard != nullptr &&
          !lv_obj_has_flag(state->keyboard, LV_OBJ_FLAG_HIDDEN)
      ? lv_obj_get_height(state->keyboard) : 0;
  if (inset == state->keyboard_inset) return;
  const bool follow = state->keyboard_inset < 0 ||
      lv_obj_get_scroll_bottom(state->timeline) <= 12;
  state->keyboard_inset = inset;
  const int bottom_gap = inset > 0 ? 8 : std::clamp(state->config.height / 32, 16, 40);
  const int composer_y = state->config.height - inset - state->composer_height - bottom_gap;
  const bool show_header = composer_y >= state->chat_top +
      (UseCompactAppLayout(state->config) ? 80 : 0);
  const int timeline_y = show_header ? state->chat_top : lv_obj_get_y(state->header);
  Show(state->header, show_header);
  lv_obj_set_y(state->timeline, timeline_y);
  lv_obj_set_y(state->composer, composer_y);
  lv_obj_set_height(state->timeline,
      std::max(1, composer_y - timeline_y - 10));
  if (follow) {
    lv_obj_update_layout(state->timeline);
    lv_obj_scroll_to_y(state->timeline,
        lv_obj_get_scroll_y(state->timeline) +
        lv_obj_get_scroll_bottom(state->timeline), LV_ANIM_OFF);
  }
}

void DismissKeyboard(AgentViewState* state) {
  lv_obj_remove_state(state->input, LV_STATE_FOCUSED);
  HideSharedKeyboard(state->keyboard);
  UpdateLayout(state);
}

void ScrollToLatest(lv_obj_t* timeline) {
  lv_obj_update_layout(timeline);
  lv_obj_scroll_to_y(timeline, lv_obj_get_scroll_y(timeline) +
      lv_obj_get_scroll_bottom(timeline), LV_ANIM_OFF);
}

void UpdateBubbleRadius(lv_obj_t* bubble) {
  lv_obj_update_layout(bubble);
  const int height = lv_obj_get_height(bubble);
  const int pad_top = lv_obj_get_style_pad_top(bubble, LV_PART_MAIN);
  const int pad_bottom = lv_obj_get_style_pad_bottom(bubble, LV_PART_MAIN);
  const int line_height = lv_font_get_line_height(
      lv_obj_get_style_text_font(bubble, LV_PART_MAIN));
  const bool single_line = height - pad_top - pad_bottom <= line_height + line_height / 3;
  lv_obj_set_style_radius(bubble, single_line ? LV_RADIUS_CIRCLE : 20, 0);
}

/**
 * @brief 为历史消息和实时字幕创建相同的聊天气泡
 * @param parent 承载气泡的消息行或时间线
 * @param state 提供当前视图的主题与宽度
 * @param text 初始正文；实时字幕可为空并在收到内容后更新
 * @param outgoing 是否使用本机发送消息的配色
 * @param error 可选的回复失败摘要，与已有正文共用气泡
 * @return 气泡对象；未传错误摘要时返回可直接更新正文的标签
 */
lv_obj_t* CreateChatBubble(lv_obj_t* parent, const AgentViewState* state,
                           const char* text, bool outgoing, const char* error = "") {
  const auto& colors = theme::GetThemeColors(state->config.theme_provider);
  const int max_width = state->config.width * 78 / 100;
  const int pad_x = UseCompactAppLayout(state->config) ? 12 : 18;
  lv_obj_t* bubble;
  if (error[0] != '\0' && text[0] != '\0') {
    bubble = FlatContainer(parent);
    lv_obj_set_size(bubble, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(bubble, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(bubble, 6, 0);
    auto* body = Label(bubble, text, ChatFont(), colors.on_surface);
    auto* detail = Label(bubble, error, ChatFont(), theme::FixedColors().error);
    for (auto* line : {body, detail}) {
      lv_obj_set_style_max_width(line, max_width - pad_x * 2, 0);
      lv_label_set_long_mode(line, LV_LABEL_LONG_WRAP);
    }
  } else {
    const bool failed = error[0] != '\0';
    bubble = Label(parent, failed ? error : text, ChatFont(), failed ? theme::FixedColors().error :
        outgoing ? theme::FixedColors().on_action : colors.on_surface);
    lv_label_set_long_mode(bubble, LV_LABEL_LONG_WRAP);
  }
  lv_obj_set_style_max_width(bubble, max_width, 0);
  lv_obj_set_style_bg_color(bubble, lv_color_hex(outgoing
      ? theme::FixedColors().action : colors.surface_container), 0);
  lv_obj_set_style_bg_opa(bubble, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(bubble, 20, 0);
  lv_obj_set_style_pad_hor(bubble, pad_x, 0);
  lv_obj_set_style_pad_ver(bubble, UseCompactAppLayout(state->config) ? 8 : 12, 0);
  lv_obj_add_flag(bubble, LV_OBJ_FLAG_EVENT_BUBBLE);
  if (error[0] == '\0' || text[0] == '\0') UpdateBubbleRadius(bubble);
  return bubble;
}

// 只渲染同一修订的历史；若读取期间换批，下次刷新重试。
void BuildHistory(AgentViewState* state, bool scope_changed) {
  const bool follow = scope_changed || lv_obj_get_scroll_bottom(state->timeline) <= 12;
  const int scroll_y = lv_obj_get_scroll_y(state->timeline);
  lv_obj_clean(state->history);
  state->last_reply.clear();
  for (size_t index = 0; index < state->chat.count; ++index) {
    app::AgentChatMessage message;
    if (!app::ReadAgentChatMessage(state->chat.revision, index, &message)) return;
    auto* row = FlatContainer(state->history);
    lv_obj_add_flag(row, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, message.outgoing ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START,
        LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    CreateChatBubble(row, state, message.text, message.outgoing, message.error);
    if (!message.outgoing) state->last_reply = message.text;
  }
  state->rendered_revision = state->chat.revision;
  if (follow) ScrollToLatest(state->timeline);
  else lv_obj_scroll_to_y(state->timeline, scroll_y, LV_ANIM_OFF);
}

// 在 LVGL 线程同步历史与语音字幕；草稿只在会话切换或桌面确认受理时清空。
void Refresh(AgentViewState* state) {
  const auto chat = app::ReadAgentChatInfo();
  const auto voice = app::VoiceBridge::Instance().ReadSnapshot();
  const bool had_chat = state->chat.scope[0] != '\0';
  const bool scope_changed = std::strcmp(chat.scope, state->chat.scope) != 0;
  const bool composer_changed = scope_changed ||
      chat.can_send != state->chat.can_send || voice.connected != state->connected;
  const bool title_changed = std::strcmp(chat.title, state->chat.title) != 0;
  const bool history_changed = chat.revision != state->rendered_revision;
  const bool voice_changed = voice.revision != state->voice_revision;
  state->chat = chat;
  state->connected = voice.connected;
  state->voice_revision = voice.revision;

  if (scope_changed || !voice.connected) {
    state->pending_request = 0;
    state->send_failed = false;
    if (scope_changed && had_chat) lv_textarea_set_text(state->input, "");
  }
  bool send_changed = false;
  if (state->pending_request != 0) {
    bool accepted = false;
    if (app::ReadAgentChatSendResult(state->pending_request, &accepted) ||
        lv_tick_elaps(state->request_started) >= kSendTimeoutMs) {
      state->pending_request = 0;
      state->send_failed = !accepted;
      if (accepted) lv_textarea_set_text(state->input, "");
      send_changed = true;
    }
  }
  if (composer_changed || send_changed || history_changed) UpdateComposer(state);
  UpdateLayout(state);
  if (history_changed) BuildHistory(state, scope_changed);
  if (!history_changed && !voice_changed && !send_changed && !title_changed) return;

  const char* subtitle = "Standby";
  const bool listening = voice.state == "listening";
  const bool speaking = voice.state == "speaking";
  const bool thinking = voice.state == "thinking";
  if (!voice.connected) subtitle = "Offline";
  else if (listening) subtitle = "Listening";
  else if (speaking) subtitle = "Speaking";
  else if (thinking) subtitle = "Thinking";
  else if (voice.state == "muted") subtitle = "Microphone off";
  else if (voice.state == "busy") subtitle = "Audio busy";
  SetText(state->status, state->send_failed ? "Message not sent" :
      state->pending_request != 0 ? "Sending" : subtitle);
  if (title_changed) {
    SetText(state->title_label, chat.title[0] != '\0' ? chat.title : state->title);
  }
  const auto& colors = theme::GetThemeColors(state->config.theme_provider);
  const auto& mode = voice.mic_mode.empty() ? voice.state : voice.mic_mode;
  const bool active = voice.connected && (mode == "listening" || mode == "recording");
  const bool standby = voice.connected && mode == "standby";
  const bool visible = voice.connected && mode != "disabled" &&
      (!voice.mic_mode.empty() || voice.active);
  const bool available = visible && mode != "working";
  Show(state->microphone, visible);
  Enable(state->microphone, available);
  SetText(state->microphone_icon, !voice.connected ? icon::kMicOff :
      mode == "recording" ? icon::kStop : mode == "working" ? icon::kHourglassTop :
      active || standby ? icon::kGraphicEq : icon::kMic);
  const auto mic_background = active ? colors.agent_mic_active :
      standby ? colors.agent_mic_standby : colors.agent_mic_surface;
  const auto mic_foreground = active || standby ? theme::FixedColors().on_action :
      available ? colors.agent_mic_foreground : colors.agent_mic_secondary;
  lv_obj_set_style_text_color(state->microphone_icon, lv_color_hex(mic_foreground), 0);
  lv_obj_set_style_bg_opa(state->microphone, LV_OPA_COVER, 0);
  lv_obj_set_style_bg_color(state->microphone, lv_color_hex(mic_background), 0);
  lv_obj_set_style_bg_color(state->microphone,
      lv_color_mix(lv_color_hex(colors.state_layer_strong), lv_color_hex(mic_background), LV_OPA_20),
      LV_STATE_PRESSED);

  std::string_view subtitle_prefix(voice.subtitle);
  std::string_view reply_prefix(state->last_reply);
  constexpr std::string_view kEllipsis = "\xE2\x80\xA6";
  if (subtitle_prefix.ends_with(kEllipsis)) {
    subtitle_prefix.remove_suffix(kEllipsis.size());
  }
  if (reply_prefix.ends_with(kEllipsis)) {
    reply_prefix.remove_suffix(kEllipsis.size());
  }
  const bool same_as_last_reply =
      !reply_prefix.empty() &&
      (reply_prefix.starts_with(subtitle_prefix) ||
          subtitle_prefix.starts_with(reply_prefix));
  const bool live = voice.connected && (thinking || speaking || chat.scope[0] == '\0') &&
      !voice.subtitle.empty() && !same_as_last_reply;
  const bool follow = lv_obj_get_scroll_bottom(state->timeline) <= 12;
  SetText(state->live_label, live ? voice.subtitle.c_str() : "");
  Show(state->live_label, live);
  UpdateBubbleRadius(state->live_label);
  SetText(state->empty_label, !voice.connected ? "Desktop offline" :
      chat.scope[0] == '\0' ? "No agent connected" : "No messages yet");
  Show(state->empty_label, chat.count == 0 && !live);
  if (follow) ScrollToLatest(state->timeline);
}

// 入队后保留草稿，等待 Refresh 处理桌面回执或超时。
void OnSend(lv_event_t* event) {
  auto* state = static_cast<AgentViewState*>(lv_event_get_user_data(event));
  if (!state->connected || state->chat.scope[0] == '\0' || state->pending_request != 0 ||
      !state->chat.can_send || !HasDraft(state->input)) return;
  const char* text = lv_textarea_get_text(state->input);
  next_request_id = next_request_id % INT32_MAX + 1;
  if (!app::SendAgentChatText(next_request_id, state->chat.scope, text)) {
    state->send_failed = true;
    SetText(state->status, std::strlen(text) > app::kAgentChatTextBytes
        ? "Message too long" : "Message not sent");
    return;
  }
  state->pending_request = next_request_id;
  state->request_started = lv_tick_get();
  state->send_failed = false;
  UpdateComposer(state);
  SetText(state->status, "Sending");
  DefocusSharedKeyboardTextAreas();
  PlayUiHapticFeedback();
}

void OnDrawer(lv_event_t* event) {
  auto* state = static_cast<AgentViewState*>(lv_event_get_user_data(event));
  DefocusSharedKeyboardTextAreas();
  const auto config = MakeNavigationDrawerConfig(
      state->config.width, state->config.height, state->title);
  if (OpenNavigationDrawer(state->root, &state->drawer, config) == nullptr) return;
  auto* chat_item = CreateNavigationDrawerItem(&state->drawer, icon::kChat,
      "Chat", kNavigationDrawerContentTop,
      [](lv_event_t* selected) {
        auto* view = static_cast<AgentViewState*>(lv_event_get_user_data(selected));
        CloseNavigationDrawer(&view->drawer);
      }, state);
  if (chat_item != nullptr) {
    const auto& colors = theme::GetThemeColors(state->config.theme_provider);
    lv_obj_set_style_bg_color(chat_item, lv_color_hex(colors.primary_container), 0);
    lv_obj_set_style_bg_opa(chat_item, LV_OPA_COVER, 0);
  }
  PresentNavigationDrawer(&state->drawer);
}

}  // namespace

lv_obj_t* CreateAgentView(lv_obj_t* parent, const app::AppEntry& app_entry,
                          const AppViewConfig& config) {
  if (parent == nullptr || config.width < 240 || config.height < 240) return nullptr;
  auto* state = new (std::nothrow) AgentViewState{};
  if (state == nullptr) return nullptr;
  state->config = config;
  if (app_entry.title != nullptr) state->title = app_entry.title;
  const auto& colors = theme::GetThemeColors(config.theme_provider);
  const auto& fixed = theme::FixedColors();
  if (config.set_status_bar_visible) config.set_status_bar_visible(true);
  if (config.set_status_bar_text_color) config.set_status_bar_text_color(colors.on_surface);

  auto* root = FlatContainer(parent);
  state->root = root;
  lv_obj_set_size(root, config.width, config.height);
  lv_obj_set_style_bg_color(root, lv_color_hex(colors.surface), 0);
  lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
  RegisterEncoderNavigationScope(root);

  const bool compact = UseCompactAppLayout(config) ||
      config.width < 360 || config.height < 480;
  const int header_y = config.height < 480 ? 50 : 64;
  const int menu_size = compact ? 52 : 68;
  const int avatar_size = compact ? 46 : 68;
  const int avatar_x = kSidePad + menu_size + 8;
  const int title_x = avatar_x + avatar_size + 12;
  const auto* title_font = compact ? ChatFont<lvgl_font_google_sans_flex_28>()
                                   : ChatFont<lvgl_font_google_sans_flex_36>();
  const auto* status_font = compact ? &lvgl_font_google_sans_flex_22
                                    : &lvgl_font_google_sans_flex_24;
  const int heading_gap = compact ? 2 : 4;
  const int title_height = lv_font_get_line_height(title_font);
  const int status_height = lv_font_get_line_height(status_font);
  const int heading_height = title_height + heading_gap + status_height;
  const int header_height = std::max(menu_size, heading_height);
  state->chat_top = header_y + header_height + 14;
  state->header = FlatContainer(root);
  lv_obj_set_pos(state->header, 0, header_y);
  lv_obj_set_size(state->header, config.width, header_height);
  auto dismiss_keyboard = [](lv_event_t* event) {
    DismissKeyboard(static_cast<AgentViewState*>(lv_event_get_user_data(event)));
  };
  lv_obj_add_event_cb(state->header, dismiss_keyboard, LV_EVENT_CLICKED, state);
  auto* menu = IconButton(state->header, icon::kMenu,
      compact ? &lvgl_font_material_symbols_32 : &lvgl_font_material_symbols_56,
      menu_size, colors.on_surface, colors.state_layer);
  lv_obj_set_pos(menu, kSidePad, (header_height - menu_size) / 2);
  lv_obj_add_event_cb(menu, OnDrawer, LV_EVENT_CLICKED, state);
  auto* avatar = lv_image_create(state->header);
  lv_image_set_src(avatar, &agent_inner_icon_68x68);
  lv_image_set_scale(avatar, avatar_size * 256 / 68);
  lv_obj_set_pos(avatar, avatar_x + (avatar_size - 68) / 2,
      (header_height - 68) / 2);
  auto* heading = FlatContainer(state->header);
  lv_obj_add_flag(heading, LV_OBJ_FLAG_EVENT_BUBBLE);
  lv_obj_set_pos(heading, title_x, (header_height - heading_height) / 2);
  lv_obj_set_size(heading, config.width - title_x - kSidePad, heading_height);
  lv_obj_set_flex_flow(heading, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(heading, heading_gap, 0);
  state->title_label = Label(heading, state->title, title_font,
      colors.on_surface);
  state->status = Label(heading, "Offline", status_font, colors.on_surface_variant);
  for (auto* label : {state->title_label, state->status}) {
    lv_obj_set_size(label, lv_pct(100), label == state->title_label ? title_height : status_height);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
  }

  state->timeline = HasEncoderNavigation(config)
      ? CreateEncoderNavigationScrollArea(root) : FlatContainer(root);
  if (HasEncoderNavigation(config)) {
    lv_obj_remove_style_all(state->timeline);
  }
  lv_obj_set_pos(state->timeline, kSidePad, state->chat_top);
  lv_obj_set_width(state->timeline, config.width - kSidePad * 2);
  lv_obj_add_flag(state->timeline, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_scroll_dir(state->timeline, LV_DIR_VER);
  lv_obj_set_scrollbar_mode(state->timeline, LV_SCROLLBAR_MODE_AUTO);
  lv_obj_set_flex_flow(state->timeline, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(state->timeline, 10, 0);
  lv_obj_set_style_pad_ver(state->timeline, 8, 0);
  lv_obj_add_event_cb(state->timeline, dismiss_keyboard, LV_EVENT_CLICKED, state);

  state->empty_label = Label(state->timeline, "", &lvgl_font_google_sans_flex_24,
      colors.on_surface_variant);
  lv_obj_set_width(state->empty_label, lv_pct(100));
  lv_obj_set_style_text_align(state->empty_label, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_style_pad_top(state->empty_label, 20, 0);
  state->history = FlatContainer(state->timeline);
  lv_obj_add_flag(state->history, LV_OBJ_FLAG_EVENT_BUBBLE);
  lv_obj_set_size(state->history, lv_pct(100), LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(state->history, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(state->history, 10, 0);
  state->live_label = CreateChatBubble(state->timeline, state, "", false);
  Show(state->live_label, false);

  state->composer = FlatContainer(root);
  const int composer_margin = std::clamp(config.width / 16, 16, 48);
  const int composer_width = config.width - composer_margin * 2;
  const int button_size = compact ? 40 : 60;
  constexpr int button_gap = 4;
  state->composer_height = compact ? 70 : 88;
  lv_obj_set_size(state->composer, composer_width, state->composer_height);
  lv_obj_set_x(state->composer, composer_margin);
  lv_obj_set_style_bg_color(state->composer, lv_color_hex(colors.surface_container_low), 0);
  lv_obj_set_style_bg_opa(state->composer, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(state->composer, state->composer_height / 2, 0);
  lv_obj_set_flex_flow(state->composer, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(state->composer, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_left(state->composer, 6, 0);
  lv_obj_set_style_pad_right(state->composer, 8, 0);
  lv_obj_set_style_pad_column(state->composer, button_gap, 0);

  state->input = lv_textarea_create(state->composer);
  lv_textarea_set_one_line(state->input, true);
  lv_textarea_set_placeholder_text(state->input, "Message");
  lv_textarea_set_max_length(state->input, app::kAgentChatTextBytes);
  const int input_height = state->composer_height - 16;
  lv_obj_set_height(state->input, input_height);
  lv_obj_set_flex_grow(state->input, 1);
  lv_obj_set_style_bg_opa(state->input, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(state->input, 0, 0);
  lv_obj_set_style_outline_width(state->input, 0, LV_STATE_FOCUSED);
  lv_obj_set_style_pad_hor(state->input, compact ? 8 : 16, 0);
  lv_obj_set_style_pad_ver(state->input, (input_height - lv_font_get_line_height(ChatFont())) / 2, 0);
  lv_obj_set_style_text_font(state->input, ChatFont(), 0);
  lv_obj_set_style_text_font(state->input, ChatFont(), LV_PART_TEXTAREA_PLACEHOLDER);
  lv_obj_set_style_text_color(state->input, lv_color_hex(colors.on_surface), 0);
  lv_obj_set_style_text_color(state->input, lv_color_hex(colors.on_surface_variant),
                             LV_PART_TEXTAREA_PLACEHOLDER);
  state->microphone = IconButton(state->composer, icon::kMic,
      &lvgl_font_material_symbols_32, button_size,
      colors.on_surface, colors.state_layer_strong, &state->microphone_icon);
  Show(state->microphone, false);
  lv_obj_add_event_cb(state->microphone, [](lv_event_t*) {
    PlayUiHapticFeedback();
    app::VoiceBridge::Instance().RequestAction("toggle");
  }, LV_EVENT_CLICKED, nullptr);

  state->send = IconButton(state->composer, icon::kNearMe,
      compact ? &lvgl_font_material_symbols_32 : &lvgl_font_material_symbols_44, button_size,
      fixed.on_action, fixed.action_pressed, &state->send_icon);
  lv_obj_set_style_bg_color(state->send, lv_color_hex(fixed.action), 0);
  lv_obj_set_style_bg_color(state->send, lv_color_hex(colors.disabled_container), LV_STATE_DISABLED);
  lv_obj_set_style_bg_opa(state->send, LV_OPA_COVER, 0);
  lv_obj_add_event_cb(state->send, OnSend, LV_EVENT_CLICKED, state);
  lv_obj_add_event_cb(state->input, [](lv_event_t* event) {
    UpdateComposer(static_cast<AgentViewState*>(lv_event_get_user_data(event)));
  }, LV_EVENT_VALUE_CHANGED, state);

  state->keyboard = CreateSharedKeyboard(root, {.width = config.width,
      .height = config.height * 34 / 100});
  if (!AttachSharedKeyboardToTextArea(state->keyboard, state->input, nullptr)) {
    lv_obj_delete(root);
    delete state;
    return nullptr;
  }
  auto sync_keyboard_layout = [](lv_event_t* event) {
    UpdateLayout(static_cast<AgentViewState*>(lv_event_get_user_data(event)));
  };
  lv_obj_add_event_cb(state->input, sync_keyboard_layout, LV_EVENT_FOCUSED, state);
  lv_obj_add_event_cb(state->input, sync_keyboard_layout, LV_EVENT_DEFOCUSED, state);
  lv_obj_add_event_cb(state->input, sync_keyboard_layout, LV_EVENT_CANCEL, state);
  if (!RegisterConditionalBackNavigationHandler(root, [state]() {
        if (HasEncoderNavigation(state->config) && state->keyboard != nullptr &&
            !lv_obj_has_flag(state->keyboard, LV_OBJ_FLAG_HIDDEN)) {
          DismissKeyboard(state);
          return true;
        }
        return false;
      })) {
    lv_obj_delete(root);
    delete state;
    return nullptr;
  }
  lv_obj_add_event_cb(root, [](lv_event_t* event) {
    auto* view = static_cast<AgentViewState*>(lv_event_get_user_data(event));
    if (view->timer != nullptr) lv_timer_delete(view->timer);
    if (view->drawer.overlay != nullptr) lv_obj_delete(view->drawer.overlay);
    app::VoiceBridge::Instance().RequestAction("stop");
    app::VoiceBridge::Instance().StopSession();
    delete view;
  }, LV_EVENT_DELETE, state);
  Refresh(state);
  state->timer = lv_timer_create([](lv_timer_t* timer) {
    Refresh(static_cast<AgentViewState*>(lv_timer_get_user_data(timer)));
  }, 100, state);
  return root;
}

}  // namespace lilygo_box::ui
