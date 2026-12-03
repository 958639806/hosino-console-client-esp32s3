// SPDX-License-Identifier: Apache-2.0
#include "HosinoConsole.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include "esp_brookesia.hpp"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "nvs.h"
#include "hosino_ui_fonts.h"
#include "hosino_ui_motion.h"
#include "hosino_chat_fonts.h"
#include "hosino_chat_display.h"

LV_IMAGE_DECLARE(hosino_console_icon);

namespace esp_brookesia::apps {
namespace {
constexpr uint32_t kBackground = 0x0c111c, kSurface = 0x192232, kMuted = 0x9caac0, kAccent = 0x397eac;
constexpr int kMargin = 40, kBottom = 36, kHeader = 44, kBody = 76;
constexpr int kNavigationHeight = 40, kNavigationGap = 6;
constexpr const char *kHardwareKeyNames[] = {"电源键", "BOOT 键", "自定义键"};
constexpr const char *kThinkingCaptions[] = {"关闭", "极低", "低", "中", "高", "极高", "自适应"};

const char *thinking_caption(const char *value)
{
    for (unsigned i = 0; i < sizeof(kThinkingCaptions) / sizeof(kThinkingCaptions[0]); ++i) {
        if (!strcmp(value, hosino_console::kThinkingLevels[i])) return kThinkingCaptions[i];
    }
    return value[0] ? value : "跟随默认";
}
// Each page contributes at most 18 printable ASCII characters. Space has its own key.
constexpr const char *kPasswordPages[] = {
    "abcdefghijklmnopqr", "stuvwxyz0123456789",
    "ABCDEFGHIJKLMNOPQR", "STUVWXYZ0123456789",
    "0123456789.-_@/+=?",
    "!\"#$%&'()*+,-./:;<", "=>?@[\\]^_`{|}~",
};
constexpr const char *kPasswordPageNames[] = {
    "小写 1/2 · a-r", "小写 2/2 · s-z、数字",
    "大写 1/2 · A-R", "大写 2/2 · S-Z、数字",
    "数字 · 常用符号", "符号 1/2", "符号 2/2",
};

void erase_text(char *text, size_t size)
{
    volatile char *p = text;
    while (size--) *p++ = 0;
}

void copy_text(char *dst, size_t capacity, const char *src)
{
    if (!capacity) return;
    size_t n = src ? strlen(src) : 0;
    if (n >= capacity) {
        n = capacity - 1;
        while (n && (static_cast<unsigned char>(src[n]) & 0xc0) == 0x80) --n;
    }
    if (n) memcpy(dst, src, n);
    dst[n] = 0;
}

bool touch_down()
{
    for (lv_indev_t *input = lv_indev_get_next(nullptr); input; input = lv_indev_get_next(input)) {
        if (lv_indev_get_type(input) == LV_INDEV_TYPE_POINTER &&
            lv_indev_get_state(input) == LV_INDEV_STATE_PRESSED) return true;
    }
    return false;
}

bool writes_state(hosino_console::CommandType type)
{
    using hosino_console::CommandType;
    return type == CommandType::Login || type == CommandType::Logout ||
           type == CommandType::CreateSession || type == CommandType::Send ||
           type == CommandType::TuneSession ||
           type == CommandType::Abort || type == CommandType::TranscribeMic || type == CommandType::SendQQ ||
           type == CommandType::ResolveUncertain || type == CommandType::PairStart || type == CommandType::ForgetDevice;
}
} // namespace

HosinoConsole::HosinoConsole() : App("星野控制台", &hosino_console_icon, true, true, false) {}

HosinoConsole::~HosinoConsole()
{
    _foreground = false;
    hosino_buttons_set_active(false);
    if (_buttonTimer) lv_timer_pause(_buttonTimer);
    if (_timer) lv_timer_pause(_timer);
    if (_client) {
        // release() hands ownership to the network worker for async cleanup;
        // no GUI wait and no deletion of a client still referenced by HTTP.
        _client->release();
        _client = nullptr;
    }
    if (_snapshot) hosino_console::Client::freeSnapshot(_snapshot);
    if (_command) { erase_text(reinterpret_cast<char *>(_command), sizeof(*_command)); heap_caps_free(_command); }
    erase_text(_draft, sizeof(_draft));
    erase_text(_query, sizeof(_query));
    erase_text(_activeChatQuery, sizeof(_activeChatQuery));
    erase_text(_chatSearchKey, sizeof(_chatSearchKey));
    erase_text(_sentDraft, sizeof(_sentDraft)); erase_text(_sentSession, sizeof(_sentSession));
    erase_text(_confirmText, sizeof(_confirmText)); erase_text(_confirmSession, sizeof(_confirmSession));
}

bool HosinoConsole::init() { return true; }
bool HosinoConsole::deinit() { return close(); }
bool HosinoConsole::cleanResource() { return close(); }

bool HosinoConsole::ensureClient()
{
    if (_client && _closingClient) {
        if (!_client->isStopped()) {
            setNotice("正在结束上次连接，请稍候…");
            return false;
        }
        if (!_client->destroy()) return false;
        _client = nullptr;
        _closingClient = false;
    }
    if (!_snapshot) _snapshot = hosino_console::Client::allocSnapshot();
    if (!_command) {
        _command = static_cast<hosino_console::Command *>(heap_caps_calloc(
            1, sizeof(hosino_console::Command), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (_command) new (_command) hosino_console::Command();
    }
    if (!_client && _snapshot && _command) {
        memset(_snapshot, 0, sizeof(*_snapshot));
        _client = hosino_console::Client::create();
        _voiceResultSeen = 0;
        _voiceAwaiting = false;
    }
    if (!_client || !_snapshot || !_command) {
        setNotice("内存不足，请关闭其他应用后重试");
        return false;
    }
    _clientReady = true;
    _notice[0] = 0;
    return true;
}

bool HosinoConsole::run()
{
    _screen = lv_screen_active();
    _foreground = true;
    _view = View::Chat;
    _sessionsBack = View::Chat;
    _viewPending = _inputPending = false;
    _viewMotion = ViewMotion::None;
    _requestPending = false;
    _renderedContent = 0;
    _nextClientAttempt = lv_tick_get() + 1000;
    lv_obj_set_style_bg_color(_screen, lv_color_hex(kBackground), 0);
    lv_obj_clear_flag(_screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_update_layout(_screen);
    const auto &visual = getVisualArea();
    _width = std::max(1, static_cast<int>(visual.x2 - visual.x1 + 1) - 2 * kMargin);
    _height = std::max(1, static_cast<int>(visual.y2 - visual.y1 + 1) - kBottom - 8);
    _root = lv_obj_create(_screen);
    lv_obj_remove_style_all(_root);
    lv_obj_set_pos(_root, kMargin, 8);
    lv_obj_set_size(_root, _width, _height);
    lv_obj_clear_flag(_root, LV_OBJ_FLAG_SCROLLABLE);
    if (ensureClient()) {
        _client->setForeground(true);
        _client->copySnapshot(*_snapshot);
    }
    loadShortcuts();
    _buttonsReady = hosino_buttons_init() == ESP_OK;
    if (_buttonsReady) {
        // Created during run(): Brookesia records and finally deletes this timer.
        _buttonTimer = lv_timer_create(buttonTimerCallback, 20, this);
        _buttonsReady = _buttonTimer != nullptr;
    }
    hosino_buttons_set_active(_buttonsReady);
    if (!_buttonsReady) {
        copy_text(_keyNotice, sizeof(_keyNotice), "实体键暂不可用，请继续使用触屏");
        setNotice(_keyNotice);
    }
    render();
    _timer = lv_timer_create(timerCallback, 100, this);
    if (!_timer) {
        hosino_buttons_set_active(false);
        if (_buttonTimer) lv_timer_pause(_buttonTimer);
    }
    return _timer != nullptr;
}

bool HosinoConsole::canNavigate() const
{
    return _foreground && _screen && _root && lv_obj_is_valid(_screen) &&
           lv_obj_is_valid(_root) && lv_screen_active() == _screen;
}

bool HosinoConsole::pendingWrite() const
{
    return _requestPending && writes_state(_pendingType);
}

const char *HosinoConsole::pendingWriteStatus() const
{
    using hosino_console::CommandType;
    if (_pendingType == CommandType::Login)
        return _snapshot && _snapshot->status[0] ? _snapshot->status : "正在登录，可上滑返回";
    if (_pendingType == CommandType::Send || _pendingType == CommandType::SendQQ)
        return "正在发送，请勿重复提交";
    if (_pendingType == CommandType::TranscribeMic)
        return _snapshot && _snapshot->status[0] ? _snapshot->status : "正在准备语音";
    if (_pendingType == CommandType::TuneSession) return "正在保存会话属性…";
    return "正在处理操作…";
}

bool HosinoConsole::selectionReady() const
{
    return !_selectingKey[0] || (_snapshot && _snapshot->selected &&
           !strcmp(_selectingKey, _snapshot->selected_key));
}

bool HosinoConsole::canResolveSend() const
{
    return _view == View::ReviewSend && _snapshot && _snapshot->authed &&
        _snapshot->selected && _snapshot->send_uncertain && _confirmSession[0] &&
        !strcmp(_snapshot->selected_key, _confirmSession) && selectionReady() && !pendingWrite();
}

bool HosinoConsole::canStartPairing() const
{
    if (!_snapshot || pendingWrite() || _snapshot->device_credential_busy) return false;
    using hosino_console::PairState;
    switch (_snapshot->pairing_state) {
    case PairState::Starting: case PairState::Waiting: case PairState::Storing:
    case PairState::Activating: case PairState::Verifying: return false;
    default: return true;
    }
}

bool HosinoConsole::canForgetDevice() const
{
    return _view == View::ForgetDevice && _snapshot && _snapshot->device_saved &&
        !_snapshot->device_credential_busy && !pendingWrite() && _confirmDeviceId[0] &&
        !strcmp(_snapshot->device_id, _confirmDeviceId);
}

void HosinoConsole::cancelPairingUi()
{
    if (_client) _client->cancelPairing();
    if (_requestPending && _pendingType == hosino_console::CommandType::PairStart)
        _requestPending = false;
}

bool HosinoConsole::actionBlocked(Action action) const
{
    if (_requestPending && (action == Action::OlderHistory || action == Action::LatestHistory) &&
        (_pendingType == hosino_console::CommandType::LoadOlderHistory ||
         _pendingType == hosino_console::CommandType::RefreshHistory)) return true;
    if (action == Action::PairCancel) return false;
    if (action == Action::PairStart && !canStartPairing()) return true;
    if (action == Action::ConfirmForgetDevice && !canForgetDevice()) return true;
    if (!selectionReady() && (action == Action::Compose || action == Action::Voice ||
        action == Action::Abort || (action == Action::EditAccept && _edit == EditKind::Message) ||
        action == Action::ConfirmSend || action == Action::ResolveSend || action == Action::SendOptions)) return true;
    if (action == Action::RememberLogin && _snapshot && _snapshot->remember_busy) return true;
    if (!pendingWrite()) return false;
    if (action == Action::Compose) return _pendingType != hosino_console::CommandType::Send &&
        _pendingType != hosino_console::CommandType::SendQQ;
    switch (action) {
    case Action::Chat: case Action::ChatMenu: case Action::Manage: case Action::Back:
    case Action::Chinese: case Action::English: case Action::Number:
    case Action::PasswordVisibility: case Action::Shortcuts: case Action::KeyPick: case Action::KeySet:
    case Action::KeySave: case Action::KeyReset: case Action::VoiceFinish: case Action::VoiceCancel:
    case Action::DeviceIdentity: case Action::ReviewSend: case Action::SendOptions: case Action::ChooseDeviceAI: case Action::ChooseChannelAI: case Action::ChooseDirectQQ:
        return false; // Local navigation/editing remains available during a write.
    default: return true;
    }
}

uint64_t HosinoConsole::contentSignature() const
{
    uint64_t hash = UINT64_C(14695981039346656037);
    auto add = [&](const auto &value) {
        const auto *bytes = reinterpret_cast<const uint8_t *>(&value);
        for (size_t i = 0; i < sizeof(value); ++i) { hash ^= bytes[i]; hash *= UINT64_C(1099511628211); }
    };
    add(_view); add(_clientReady);
    if (!_snapshot) return hash;
    const auto &s = *_snapshot;
    add(s.authed); add(s.auth_known);
    add(s.device_authenticated); add(s.device_saved);
    if (_view == View::Pairing) {
        add(s.pairing_state); add(s.user_code); add(s.verification_uri);
    }
    if (_view == View::DeviceIdentity || _view == View::ForgetDevice || _view == View::ChatMenu) {
        add(s.device_label); add(s.device_id);
    }
    if (!s.authed) return hash;
    if (_view == View::Chat || _view == View::ChatMenu || _view == View::SendOptions || _view == View::ConfirmSend || _view == View::ReviewSend) {
        add(s.selected); add(s.send_available); add(s.send_uncertain);
        add(s.selected_key); add(s.selected_name); add(s.selected_channel);
        if (_view == View::ChatMenu) add(s.selected_active);
        if (_view == View::SendOptions || _view == View::ConfirmSend) add(s.qq_send_available);
    }
    switch (_view) {
    case View::Chat:
        add(s.message_count); add(s.history_available); add(s.history_has_more);
        add(s.is_owner);
        add(s.history_browsing); add(s.history_next_before); add(s.history_page_revision);
        add(s.history_content_revision);
        break;
    case View::ChatSearchResults: case View::ChatSearchPreview:
        add(s.selected); add(s.selected_key); add(s.selected_name); add(s.send_available);
        add(s.chat_search_available); add(s.chat_search_query); add(s.chat_search_truncated); add(s.chat_match_count);
        for (unsigned i = 0; i < s.chat_match_count && i < hosino_console::kChatMatchCount; ++i)
            add(s.chat_matches[i]);
        break;
    case View::Sessions:
        add(s.session_offset); add(s.session_total); add(s.sessions_available);
        add(s.session_batch_offset); add(s.session_filter); add(s.session_query); add(s.selected_key);
        add(s.session_count); add(s.sessions_have_more);
        for (unsigned i = 0; i < s.session_count && i < hosino_console::kSessionCount; ++i) {
            add(s.sessions[i].key); add(s.sessions[i].name); add(s.sessions[i].channel); add(s.sessions[i].active);
        }
        break;
    case View::Overview:
        add(s.overview_available); add(s.overview);
        add(s.gateway_health_known); add(s.gateway_healthy); add(s.gateway_version);
        break;
    case View::FeatureStatus:
        add(s.is_owner); add(s.features_available); add(s.feature_states);
        break;
    case View::Channels:
        add(s.channels_available); add(s.channel_count); add(s.channels_truncated);
        for (unsigned i = 0; i < s.channel_count && i < hosino_console::kChannelStatusCount; ++i) add(s.channels[i]);
        break;
    case View::SessionGroups:
        add(s.groups_available); add(s.group_count); add(s.groups_truncated);
        for (unsigned i = 0; i < s.group_count && i < hosino_console::kSessionGroupCount; ++i) add(s.groups[i]);
        break;
    case View::Cron: add(s.cron_available); add(s.cron); break;
    case View::CronList:
        add(s.cron_list_available); add(s.cron_item_count); add(s.cron_list_truncated);
        for (unsigned i = 0; i < s.cron_item_count && i < hosino_console::kCronItemCount; ++i) add(s.cron_items[i]);
        break;
    case View::CronRuns:
        add(s.cron_runs_available); add(s.cron_runs_job_id); add(s.cron_run_count); add(s.cron_runs_more);
        for (unsigned i = 0; i < s.cron_run_count && i < hosino_console::kCronRunCount; ++i) add(s.cron_runs[i]);
        break;
    case View::Asr: add(s.asr_available); add(s.asr); break;
    case View::SessionAdmin:
        add(s.selected); add(s.selected_key); add(s.selected_name); add(s.selected_channel); add(s.selected_active);
        break;
    case View::SessionProperties: case View::SessionThinking: case View::ConfirmTune:
        add(s.session_tune_available); add(s.selected); add(s.selected_key); add(s.selected_name);
        add(s.selected_active); add(s.selected_model); add(s.selected_thinking); add(s.selected_thinking_options);
        add(s.selected_model_locked);
        break;
    case View::Usage: add(s.usage_available); add(s.usage); break;
    case View::UsageCost: add(s.usage_cost_available); add(s.usage_cost_days); add(s.usage_cost); break;
    case View::Models: case View::SessionModels:
        add(s.models_available); add(s.model_count); add(s.model_total); add(s.models_truncated);
        add(s.session_tune_available); add(s.selected_key); add(s.selected_model_locked); add(s.selected_active);
        for (unsigned i = 0; i < s.model_count && i < hosino_console::kModelCount; ++i) add(s.models[i]);
        break;
    case View::Memory:
        add(s.memory_available); add(s.memory_count);
        for (unsigned i = 0; i < s.memory_count && i < hosino_console::kMemoryCount; ++i) add(s.memories[i]);
        break;
    case View::Voice: add(s.voice_state); add(_voiceAwaiting); break;
    case View::ReviewSend: add(s.send_result_key); add(s.send_http_status); add(s.send_error_code); add(s.send_status); break;
    case View::Manage: add(s.quiet); add(s.is_owner); break;
    default: break;
    }
    // Deliberately exclude revision, busy, status and elapsed time: polling
    // changes those without changing the visible list or its hit targets.
    return hash;
}

void HosinoConsole::refreshControls()
{
    auto updateLabel = [](lv_obj_t *object, const char *value) {
        if (object && lv_obj_is_valid(object) && strcmp(lv_label_get_text(object), value))
            lv_label_set_text(object, value);
    };
    for (unsigned i = 0; i < _bindingCount; ++i) {
        auto &binding = _bindings[i];
        if (!binding.object || !lv_obj_is_valid(binding.object)) continue;
        const bool disabled = !binding.enabled || actionBlocked(binding.action);
        if (disabled != lv_obj_has_state(binding.object, LV_STATE_DISABLED)) {
            if (disabled) lv_obj_add_state(binding.object, LV_STATE_DISABLED);
            else lv_obj_remove_state(binding.object, LV_STATE_DISABLED);
        }
        auto *caption = lv_obj_get_child(binding.object, 0);
        if (binding.action == Action::RememberLogin && _snapshot) {
            updateLabel(caption, _snapshot->remember_busy ? "登录设置保存中…" :
                _snapshot->remember_error != ESP_OK ? "登录设置保存失败 · 点此重试" :
                _snapshot->remember_login ? "[已勾选] 密码登录记住凭证" : "[未勾选] 密码登录记住凭证");
        } else if (binding.action == Action::EditAccept && _edit == EditKind::Message && _snapshot) {
            updateLabel(caption, _snapshot->send_uncertain ? "核对" : "发送");
        } else if (binding.action == Action::Compose && _snapshot) {
            updateLabel(caption, _snapshot->send_uncertain ? "编辑草稿 · 发送待核对" :
                !_snapshot->send_available ? "当前会话暂不能发送" : _draft[0] ? "继续编辑…" : "输入消息…");
        } else if (binding.action == Action::OlderHistory) {
            updateLabel(caption, _requestPending && _pendingType == hosino_console::CommandType::LoadOlderHistory ?
                "正在加载…" : "加载更早消息");
        } else if (binding.action == Action::LatestHistory) {
            updateLabel(caption, _requestPending && _pendingType == hosino_console::CommandType::RefreshHistory ?
                "正在读取最新消息…" : "回到最新");
        }
    }
    if (_status) {
        if (_view == View::Pairing) {
            updateLabel(_status, _snapshot && _snapshot->pair_status[0] ? _snapshot->pair_status : "正在准备设备配对…");
        } else if (_view == View::Edit) {
            if (_notice[0]) updateLabel(_status, _notice); // Keep editor target context during polling.
        } else {
            char sessionSummary[96];
            const char *message = _notice[0] ? _notice : _snapshot ? _snapshot->status : "连接状态待读取";
            if (_snapshot && _snapshot->send_uncertain && (_view == View::Chat || _view == View::ChatMenu))
                message = "发送未确认，仍可编辑；菜单中可核对恢复";
            else if (!selectionReady()) message = "正在切换到所选会话…";
            else if (pendingWrite()) message = pendingWriteStatus();
            else if (_view == View::Chat && _snapshot && _snapshot->history_browsing && !_notice[0])
                message = "正在查看较早的消息";
            else if (_view == View::Sessions && _snapshot && _snapshot->sessions_available && !_notice[0]) {
                const bool filtered = _snapshot->session_query[0] ||
                    _snapshot->session_filter != hosino_console::SessionFilter::All;
                const auto total = static_cast<unsigned>(_snapshot->session_total);
                const auto page = total ? _snapshot->session_offset / hosino_console::kSessionCount + 1 : 0;
                const auto pages = total ? (total - 1) / hosino_console::kSessionCount + 1 : 0;
                snprintf(sessionSummary, sizeof(sessionSummary), "%s %u 项 · %u/%u 页",
                         filtered ? "本批匹配" : "会话", total, static_cast<unsigned>(page), static_cast<unsigned>(pages));
                message = sessionSummary;
            }
            else if (_snapshot && _snapshot->authed && _snapshot->busy && !_notice[0] && _snapshot->last_error == ESP_OK)
                message = "后台同步中，可继续操作";
            updateLabel(_status, message);
        }
    }
    if (_pairCountdown && _snapshot) {
        char remaining[80];
        if (_snapshot->pairing_state == hosino_console::PairState::Waiting)
            snprintf(remaining, sizeof(remaining), "剩余 %lu 秒 · 网页批准后自动继续", static_cast<unsigned long>(_snapshot->pair_remaining_sec));
        else copy_text(remaining, sizeof(remaining), _snapshot->pairing_state == hosino_console::PairState::Ready ?
                       "设备授权已完成" : "配对期间可随时取消");
        updateLabel(_pairCountdown, remaining);
    }
    if (_voiceElapsed && _snapshot) {
        char elapsed[64]; snprintf(elapsed, sizeof(elapsed), "%.1f / 15 秒", _snapshot->voice_elapsed_ms / 1000.0);
        updateLabel(_voiceElapsed, elapsed);
    }
}

void HosinoConsole::acceptSentDraft()
{
    if (!_sentRequestId || !_snapshot || _snapshot->accepted_send_request_id != _sentRequestId) return;
    if (!strcmp(_snapshot->selected_key, _sentSession)) {
        if (_view == View::Edit && !_viewPending && _edit == EditKind::Message && _textarea && !strcmp(_editSession, _sentSession)) {
            const char *editing = lv_textarea_get_text(_textarea);
            if (!strcmp(editing, _sentDraft)) lv_textarea_set_text(_textarea, "");
            // A user can type the next message while the previous POST is in flight.
            copy_text(_draft, sizeof(_draft), lv_textarea_get_text(_textarea));
        } else if (!strcmp(_draft, _sentDraft)) erase_text(_draft, sizeof(_draft));
    }
    _sentRequestId = 0;
    erase_text(_sentDraft, sizeof(_sentDraft)); erase_text(_sentSession, sizeof(_sentSession));
}

bool HosinoConsole::pause()
{
    _viewMotion = ViewMotion::None;
    resetTabIndicator();
    if (_root && lv_obj_is_valid(_root)) hosino_ui_motion_stop(_root);
    if (_view == View::Pairing) { cancelPairingUi(); _nextView = View::Chat; _viewPending = true; }
    if (_view == View::ForgetDevice) { _confirmDeviceId[0] = 0; _nextView = View::Chat; _viewPending = true; }
    if (_client) _client->stopVoice(true);
    _voiceAwaiting = false;
    if (_view == View::Voice) { _nextView = View::Chat; _viewPending = true; }
    if (_view == View::ConfirmSend || _view == View::SendOptions || _view == View::ReviewSend) {
        erase_text(_confirmText, sizeof(_confirmText)); erase_text(_confirmSession, sizeof(_confirmSession));
        _nextView = View::Chat; _viewPending = true;
    }
    hosino_buttons_set_active(false);
    if (_buttonTimer) lv_timer_pause(_buttonTimer);
    if (_view == View::Edit) {
        preserveEditor();
        wipeEditor();
        _nextView = _edit == EditKind::Memory ? View::Memory : View::Chat;
        _viewPending = true;
    }
    _foreground = false;
    _requestPending = false;
    _selectingKey[0] = 0;
    if (_client && _clientReady) _client->setForeground(false);
    if (_timer) lv_timer_pause(_timer);
    _inputPending = false;
    return true;
}

bool HosinoConsole::resume()
{
    _foreground = _screen && lv_obj_is_valid(_screen) && lv_screen_active() == _screen;
    if (!_foreground) return false;
    if (_client && _clientReady) _client->setForeground(true);
    if (_timer) { lv_timer_resume(_timer); lv_timer_ready(_timer); }
    if (_buttonsReady && _buttonTimer) {
        hosino_buttons_set_active(true);
        lv_timer_resume(_buttonTimer);
        lv_timer_ready(_buttonTimer);
    }
    _renderPending = true;
    return true;
}

bool HosinoConsole::back()
{
    if (!canNavigate()) return false;
    if (_view == View::ConfirmSend || _view == View::SendOptions) {
        erase_text(_confirmText, sizeof(_confirmText)); erase_text(_confirmSession, sizeof(_confirmSession));
        queueView(View::Edit, ViewMotion::Back); return true;
    }
    if (_view == View::Pairing) { queueView(View::Chat, ViewMotion::Back); return true; }
    if (_view == View::ForgetDevice) { _confirmDeviceId[0] = 0; queueView(View::DeviceIdentity, ViewMotion::Back); return true; }
    if (_view == View::DeviceIdentity) { queueView(_deviceBack, ViewMotion::Back); return true; }
    if (_view == View::ReviewSend) {
        erase_text(_confirmSession, sizeof(_confirmSession)); queueView(View::Chat, ViewMotion::Back); return true;
    }
    if (_view == View::Voice) { queueView(View::Chat, ViewMotion::Back); return true; }
    if (_view == View::Image) {
        queueView(View::Chat,ViewMotion::Back);
        _returnFromSearch=_snapshot && _snapshot->selected && !strcmp(_imageSession,_snapshot->selected_key);
        return true;
    }
    if (_view == View::ChatSearchResults) { returnToChatFromSearch(); return true; }
    if (_view == View::ChatSearchPreview) { queueView(View::ChatSearchResults, ViewMotion::Back); return true; }
    if (_view == View::CronList) { queueView(View::Cron, ViewMotion::Back); return true; }
    if (_view == View::CronRuns) { queueView(View::CronList, ViewMotion::Back); return true; }
    if (_view == View::SessionModels) {
        queueView(_modelForNewSession ? View::Edit : View::SessionProperties, ViewMotion::Back); return true;
    }
    if (_view == View::SessionThinking || _view == View::ConfirmTune) {
        _tuneKey[0] = 0; _tuneValue[0] = 0; queueView(View::SessionProperties, ViewMotion::Back); return true;
    }
    if (_view == View::SessionProperties) { queueView(View::SessionAdmin, ViewMotion::Back); return true; }
    if (_view == View::UsageCost) { queueView(View::Usage, ViewMotion::Back); return true; }
    if (_view == View::Edit) {
        preserveEditor();
        wipeEditor();
        if (_edit == EditKind::SessionSearch) queueView(View::Sessions, ViewMotion::Back);
        else if (_edit == EditKind::ChatSearch) {
            if (_searchEditorBack == View::Chat) returnToChatFromSearch();
            else queueView(_searchEditorBack, ViewMotion::Back);
        }
        else if (_edit == EditKind::SessionName) queueView(_sessionNameBack, ViewMotion::Back);
        else if (_edit == EditKind::SessionAlias) queueView(View::SessionProperties, ViewMotion::Back);
        else queueView(_edit == EditKind::Memory ? View::Memory : View::Chat, ViewMotion::Back);
        return true;
    }
    if (_view == View::KeyPicker) { queueView(View::Shortcuts, ViewMotion::Back); return true; }
    if (_view == View::Shortcuts) { queueView(_shortcutBack, ViewMotion::Back); return true; }
    if (_view == View::Sessions) { queueView(_sessionsBack, ViewMotion::Back); return true; }
    if (_view == View::ChatMenu) { queueView(View::Chat, ViewMotion::Back); return true; }
    if (_view != View::Chat && _view != View::Manage) { queueView(View::Manage, ViewMotion::Back); return true; }
    return notifyCoreClosed();
}

bool HosinoConsole::close()
{
    _foreground = false;
    _voiceAwaiting = false;
    _confirmDeviceId[0] = 0;
    hosino_buttons_set_active(false);
    if (_client) {
        _client->shutdown();
        _closingClient = true;
    }
    _clientReady = false;
    _requestPending = false;
    _selectingKey[0] = 0;
    _returnFromSearch = false;
    erase_text(_activeChatQuery, sizeof(_activeChatQuery));
    erase_text(_chatSearchKey, sizeof(_chatSearchKey));
    _sentRequestId = 0;
    erase_text(_sentDraft, sizeof(_sentDraft)); erase_text(_sentSession, sizeof(_sentSession));
    erase_text(_confirmText, sizeof(_confirmText)); erase_text(_confirmSession, sizeof(_confirmSession));
    _viewPending = _inputPending = _renderPending = false;
    wipeEditor();
    destroyUi();
    if (_snapshot) {
        hosino_console::Client::freeSnapshot(_snapshot);
        _snapshot = nullptr;
    }
    if (_command) {
        erase_text(reinterpret_cast<char *>(_command), sizeof(*_command));
        heap_caps_free(_command);
        _command = nullptr;
    }
    _authedBefore = false;
    _screen = nullptr;
    return true;
}

void HosinoConsole::destroyKeyboard()
{
#if LV_USE_IME_PINYIN
    // LVGL's IME destructor owns both its keyboard and candidate panel.
    if (_ime) { lv_obj_delete(_ime); _ime = nullptr; _keyboard = nullptr; }
#endif
    if (_keyboard) { lv_obj_delete(_keyboard); _keyboard = nullptr; }
}

void HosinoConsole::wipeEditor()
{
    _passwordVisible = false;
    if (_textarea && lv_obj_is_valid(_textarea)) {
        if (_edit == EditKind::Password) lv_textarea_set_password_mode(_textarea, true);
        lv_textarea_set_text(_textarea, "");
    }
}

void HosinoConsole::preserveEditor()
{
    // A pending navigation has already saved the draft and may have wiped
    // the editor. A pause/back in that transition must not save an empty copy.
    if (_viewPending || _view != View::Edit || !_textarea || !lv_obj_is_valid(_textarea)) return;
    if (_edit == EditKind::Message) copy_text(_draft, sizeof(_draft), lv_textarea_get_text(_textarea));
    else if (_edit == EditKind::Memory) copy_text(_query, sizeof(_query), lv_textarea_get_text(_textarea));
    // Passwords are never copied into a draft or shortcut state.
}

void HosinoConsole::destroyUi()
{
    if (_buttonTimer) {
        // Keep callback and user_data intact for Brookesia's ownership matcher.
        lv_timer_pause(_buttonTimer);
        _buttonTimer = nullptr;
    }
    _buttonsReady = false;
    if (_timer) {
        // Brookesia records run()-created timers and owns their final deletion.
        lv_timer_pause(_timer);
        _timer = nullptr;
    }
    destroyKeyboard();
    resetTabIndicator();
    if (_root) { lv_obj_delete(_root); _root = nullptr; }
    clearChatCache();releaseImage();_imageRequest=0;
    _status = _list = _textarea = _passwordInfo = _passwordReveal = _voiceElapsed = _pairCountdown = nullptr;
    _chatFirstBody = _chatAnchorBody = nullptr;
    _olderOnScrollEnd = false;
    _anchorPrependCount = 0;
    _bindingCount = 0;
}

void HosinoConsole::setNotice(const char *text)
{
    _noticeIsLogin = false;
    copy_text(_notice, sizeof(_notice), text);
    if (_view == View::Edit && _status && lv_obj_is_valid(_status)) lv_label_set_text(_status, _notice);
    // Status changes update the existing label; they never rebuild hit targets.
}

void HosinoConsole::queueView(View view, ViewMotion motion)
{
    if (_view == View::Pairing && view != View::Pairing &&
        !(_snapshot && _snapshot->authed && _snapshot->device_authenticated &&
          _snapshot->pairing_state == hosino_console::PairState::Ready)) cancelPairingUi();
    if (_view == View::Voice && view != View::Voice && _voiceAwaiting) {
        if (_client) _client->stopVoice(true);
        _voiceAwaiting = false;
    }
    _nextView = view;
    _viewMotion = view != _view && view != View::Edit ? motion : ViewMotion::None;
    _viewPending = true;
    if(_timer)lv_timer_ready(_timer);
    _savedScroll = 0;
    _olderOnScrollEnd = false;
    _anchorPrependCount = 0;
    if (view == View::Chat) _followChat = true;
}

lv_obj_t *HosinoConsole::label(lv_obj_t *parent, const char *text, int x, int y, int w,
                             const lv_font_t *font, uint32_t color)
{
    auto *object = lv_label_create(parent);
    lv_obj_set_pos(object, x, y);
    lv_obj_set_width(object, w);
    lv_label_set_long_mode(object, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_font(object, font, 0);
    lv_obj_set_style_text_color(object, lv_color_hex(color), 0);
    lv_label_set_text(object, text ? text : "");
    return object;
}

lv_obj_t *HosinoConsole::button(lv_obj_t *parent, const char *text, int x, int y, int w, int h,
                              Action action, unsigned index, bool enabled, bool accent)
{
    auto *object = lv_button_create(parent);
    lv_obj_set_pos(object, x, y); lv_obj_set_size(object, w, h);
    lv_obj_set_style_radius(object, 10, 0);
    lv_obj_set_style_border_width(object, 0, 0);
    lv_obj_set_style_shadow_width(object, 0, 0);
    lv_obj_set_style_pad_all(object, 4, 0);
    lv_obj_set_style_bg_color(object, lv_color_hex(accent ? kAccent : kSurface), 0);
    lv_obj_set_style_bg_color(object, lv_color_hex(0x354c67), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(object, LV_OPA_50, LV_STATE_DISABLED);
    auto *title = label(object, text, 0, 0, w - 12, &hosino_chat_font_16);
    lv_label_set_long_mode(title, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(title);
    if (_bindingCount < kBindings) {
        auto &binding = _bindings[_bindingCount++];
        binding = {this, action, index, object, enabled};
        lv_obj_add_event_cb(object, eventCallback, LV_EVENT_CLICKED, &binding);
    } else enabled = false;
    if (actionBlocked(action)) enabled = false;
    if (!enabled) lv_obj_add_state(object, LV_STATE_DISABLED);
    return object;
}

lv_obj_t *HosinoConsole::scrollList(int y, int bottomReserve)
{
    _list = lv_obj_create(_root);
    lv_obj_remove_style_all(_list);
    lv_obj_set_pos(_list, 0, y);
    lv_obj_set_size(_list, _width, std::max(1, _height - y - bottomReserve));
    lv_obj_set_flex_flow(_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(_list, 8, 0);
    lv_obj_set_style_pad_right(_list, 4, 0);
    lv_obj_set_scroll_dir(_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(_list, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_clear_flag(_list, LV_OBJ_FLAG_SCROLL_ELASTIC);
    return _list;
}

void HosinoConsole::detailCard(lv_obj_t *parent, const char *title, const char *body, bool secondary)
{
    auto *card = lv_obj_create(parent);
    const bool chat = _view == View::Chat;
    const bool myBubble=chat && secondary;
    const auto width=_width-(myBubble?32:6);
    lv_obj_set_size(card,width,LV_SIZE_CONTENT);
    if(myBubble)lv_obj_set_style_margin_left(card,26,0);
    lv_obj_set_style_pad_all(card, chat ? 6 : 12, 0); lv_obj_set_style_pad_row(card, chat ? 3 : 7, 0);
    lv_obj_set_style_radius(card, 10, 0); lv_obj_set_style_border_width(card, 0, 0);
    lv_obj_set_style_bg_color(card, lv_color_hex(secondary ? 0x1c3141 : kSurface), 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    auto *caption = label(card, title, 0, 0, width - (chat ? 16 : 30), &hosino_chat_font_16, myBubble?0xa8d4ef:0x83d7c8);
    if (chat) { lv_label_set_long_mode(caption, LV_LABEL_LONG_MODE_DOTS); lv_obj_set_height(caption, 18); }
    // Format only a display copy. Stored history and outgoing text stay UTF-8
    // originals; combined Emoji are shown as their monochrome components.
    const size_t displayBytes = hosino_chat_format_display(nullptr, 0, body);
    char *display = displayBytes < 16384 ? static_cast<char *>(heap_caps_malloc(
        displayBytes + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)) : nullptr;
    if (display) hosino_chat_format_display(display, displayBytes + 1, body);
    label(card, display ? display : body, 0, 0, width - (chat ? 16 : 30), &hosino_chat_font_16);
    heap_caps_free(display);
}

void HosinoConsole::render()
{
    if (!canNavigate()) return;
    destroyKeyboard();
    _tabIndicator = nullptr;
    const bool tabsVisible = _clientReady && _snapshot && _snapshot->authed &&
        (_view == View::Chat || _view == View::Sessions || _view == View::Manage || _view == View::ChatMenu);
    if (!tabsVisible) resetTabIndicator();
    lv_obj_clean(_root);
    _imageWidget=nullptr;
    clearChatCache();
    if(_view!=View::Image || !_snapshot || !_snapshot->authed) {releaseImage();_imageRequest=0;}
    _textarea = _status = _list = _passwordInfo = _passwordReveal = _voiceElapsed = _pairCountdown = nullptr;
    _chatFirstBody = _chatAnchorBody = nullptr;
    _bindingCount = 0;
    _renderPending = false;
    _renderedContent = contentSignature();
    if (_view == View::Edit) { renderEditor(); return; }
    if (_view == View::SendOptions) { renderSendOptions(); return; }
    if (_view == View::ConfirmSend) { renderSendConfirmation(); return; }
    if (_view == View::ReviewSend) { renderSendReview(); return; }
    if (_view == View::Pairing) { renderPairing(); return; }
    if (_view == View::DeviceIdentity || _view == View::ForgetDevice) { renderDeviceIdentity(_view == View::ForgetDevice); return; }
    if (_view == View::Voice) {
        renderVoice(); return;
    }
    if (_view == View::Shortcuts) { renderShortcuts(); return; }
    if (_view == View::KeyPicker) { renderKeyPicker(); return; }
    if (_view == View::ChatMenu) { renderChatMenu(); return; }
    if (_snapshot && _clientReady && _snapshot->authed) {
        switch (_view) {
        case View::Image: renderImage();return;
        case View::ChatSearchResults: renderChatSearch(false); return;
        case View::ChatSearchPreview: renderChatSearch(true); return;
        case View::SessionProperties: renderSessionProperties(); return;
        case View::SessionModels: renderSessionModels(); return;
        case View::SessionThinking: renderSessionThinking(); return;
        case View::ConfirmTune: renderTuneConfirmation(); return;
        case View::Chat: case View::Sessions: case View::Manage:
            renderNavigation();
            if (_view == View::Chat) renderChat(kNavigationHeight + kNavigationGap);
            else if (_view == View::Sessions) renderSessions(kNavigationHeight + kNavigationGap);
            else renderManage(kNavigationHeight + kNavigationGap);
            break;
        default: renderDetail(0); break;
        }
        if (_list) {
            lv_obj_update_layout(_list);
            if (_view == View::Chat) restoreChatScroll();
            else if (_savedScroll > 0) lv_obj_scroll_to_y(_list, _savedScroll, LV_ANIM_OFF);
        }
        return;
    }
    label(_root, "星野", 0, 10, 84, &hosino_font_20);
    button(_root, "对话", _width - 246, 0, 118, kHeader, Action::Chat, 0, true,
           _view == View::Chat || _view == View::Sessions);
    button(_root, "管理", _width - 118, 0, 118, kHeader, Action::Manage, 0, true,
           _view != View::Chat && _view != View::Sessions);
    const char *status = _view == View::Chat && _snapshot && _snapshot->send_uncertain
                         ? "上次发送未确认，请核对历史，勿重复发送"
                         : _notice[0] ? _notice : (_snapshot && _snapshot->status[0] ? _snapshot->status : "连接状态待读取");
    _status = label(_root, status, 0, 50, _width, &hosino_chat_font_16, kMuted);
    lv_label_set_long_mode(_status, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_height(_status, 20);
    if (!_snapshot || !_client || !_clientReady) {
        detailCard(scrollList(kBody, 0), _closingClient ? "正在清理连接" : "暂时无法打开",
                   _closingClient ? "网络任务正在安全退出。完成后自动重新连接，返回桌面无需等待。" :
                   "请关闭其他应用释放内存，再重新打开星野控制台。");
        return;
    }
    if (!_snapshot->authed) {
        label(_root, "连接你的星野", 0, 96, _width, &hosino_font_20);
        label(_root, "在网页批准设备，无需在小屏输入密码。", 0, 136, _width, &hosino_chat_font_16, kMuted);
        button(_root, "设备配对 · 网页批准", 0, 188, _width, 48, Action::PairStart, 0, true, true);
        button(_root, "输入密码登录（后备）", 0, 246, _width, 42, Action::Login);
        button(_root, _snapshot->remember_busy ? "正在保存登录设置…" :
               _snapshot->remember_error != ESP_OK ? "登录设置保存失败 · 点此重试" :
               _client->rememberLogin() ? "[已勾选] 密码登录记住凭证" : "[未勾选] 密码登录记住凭证", 0, 298,
               _width, 36, Action::RememberLogin);
        label(_root, "可上滑返回桌面", 0, 342, _width, &hosino_chat_font_16, kMuted);
        if (_snapshot->retry_after_ms) {
            char text[80]; snprintf(text, sizeof(text), "请约 %lu 秒后再试", static_cast<unsigned long>((_snapshot->retry_after_ms + 999) / 1000));
            label(_root, text, 0, 366, _width, &hosino_chat_font_16, kMuted);
        }
        return;
    }
}

void HosinoConsole::renderNavigation()
{
    constexpr struct Tab { const char *name; View view; Action action; } tabs[] = {
        {"对话", View::Chat, Action::Chat}, {"会话", View::Sessions, Action::Sessions},
        {"管理", View::Manage, Action::Manage}, {"更多", View::ChatMenu, Action::ChatMenu},
    };
    constexpr unsigned count = sizeof(tabs) / sizeof(tabs[0]);
    const int slot = (_width - static_cast<int>(count - 1) * kNavigationGap) / static_cast<int>(count);
    constexpr int markerWidth = 28;
    int32_t destination = 0;
    for (unsigned i = 0; i < count; ++i) {
        const bool selected = tabs[i].view == _view;
        auto *tab = button(_root, tabs[i].name, static_cast<int>(i) * (slot + kNavigationGap), 0,
                           slot, kNavigationHeight, tabs[i].action, 0, true, selected);
        lv_obj_set_style_radius(tab, LV_RADIUS_CIRCLE, 0);
        if (selected) destination = static_cast<int>(i) * (slot + kNavigationGap) + (slot - markerWidth) / 2;
    }
    _tabIndicator = lv_obj_create(_root);
    lv_obj_remove_style_all(_tabIndicator);
    lv_obj_remove_flag(_tabIndicator, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(_tabIndicator, markerWidth, 3);
    lv_obj_set_style_bg_color(_tabIndicator, lv_color_hex(0x83d7c8), 0);
    lv_obj_set_style_bg_opa(_tabIndicator, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(_tabIndicator, LV_RADIUS_CIRCLE, 0);
    if (_tabTargetX < 0) _tabX = destination;
    lv_obj_set_pos(_tabIndicator, _tabX, kNavigationHeight + 1);
    if (_tabTargetX == destination) return;
    lv_anim_delete(this, moveTabIndicator);
    _tabTargetX = destination;
    if (_tabX == destination) return;
    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, this);
    lv_anim_set_exec_cb(&anim, moveTabIndicator);
    lv_anim_set_values(&anim, _tabX, destination);
    lv_anim_set_duration(&anim, 160);
    lv_anim_set_path_cb(&anim, lv_anim_path_ease_out);
    lv_anim_start(&anim);
}

void HosinoConsole::moveTabIndicator(void *owner, int32_t x)
{
    auto &app = *static_cast<HosinoConsole *>(owner);
    app._tabX = x;
    if (app._tabIndicator) lv_obj_set_x(app._tabIndicator, x);
}

void HosinoConsole::resetTabIndicator()
{
    lv_anim_delete(this, moveTabIndicator);
    _tabIndicator = nullptr;
    _tabTargetX = -1;
}

void HosinoConsole::renderChat(int y)
{
    constexpr int headerHeight = 34;
    constexpr int composerHeight = 42;
    constexpr int gap = 6;
    constexpr int searchWidth = 72;
    constexpr int voiceWidth = 80;
    const bool selected = _snapshot->selected;
    char heading[200];
    if (selected) snprintf(heading, sizeof(heading), "%s%s · %s",
        _snapshot->send_available ? "" : "暂不可发送 · ",
        !strcmp(_snapshot->selected_channel, "dashboard") ? "设备" :
            (_snapshot->selected_channel[0] ? _snapshot->selected_channel : "未知渠道"),
        _snapshot->selected_name[0] ? _snapshot->selected_name : "当前会话");
    else copy_text(heading, sizeof(heading), "选择会话");
    const bool showSearch = selected && _snapshot->is_owner && !_snapshot->device_authenticated;
    auto *sessionButton = button(_root, heading, 0, y, _width - (showSearch ? searchWidth + gap : 0), headerHeight,
           Action::Sessions, 0, _snapshot->authed);
    auto *sessionTitle = lv_obj_get_child(sessionButton, 0);
    lv_obj_set_style_text_align(sessionTitle, LV_TEXT_ALIGN_LEFT, 0);
    lv_label_set_long_mode(sessionTitle, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_color(sessionTitle, lv_color_hex(0xbfdef0), 0);
    if (showSearch)
        button(_root, "搜消息", _width - searchWidth, y, searchWidth, headerHeight, Action::ChatSearch);
    _status = label(_root, "", 2, y + headerHeight + 2, _width - 4, &hosino_chat_font_16, kMuted);
    lv_label_set_long_mode(_status, LV_LABEL_LONG_MODE_DOTS); lv_obj_set_height(_status, 18);
    auto *list = scrollList(y + headerHeight + 20, composerHeight + 2);
    lv_obj_set_style_pad_row(list, 4, 0);
    lv_obj_add_event_cb(list, chatScrollEndCallback, LV_EVENT_SCROLL_END, this);
    if (!selected) detailCard(list, "还未选择会话", "点上方选择会话，或在会话列表中点新建会话。");
    else if (!_snapshot->message_count) detailCard(list, "最近消息", "暂无消息，可在菜单中刷新。");
    else {
        if (_snapshot->history_next_before[0])
            button(list, "加载更早消息", 0, 0, _width - 6, 40, Action::OlderHistory);
        else if (_snapshot->history_browsing || _snapshot->history_has_more)
            label(list, "已到可读取的最早记录", 0, 0, _width - 8, &hosino_chat_font_16, kMuted);
        for (unsigned i = 0; i < _snapshot->message_count && i < hosino_console::kMessageCount; ++i) {
            const auto &message = _snapshot->messages[i];
            const bool user = !strcmp(message.role, "user");
            const char *role = user ? "我" : !strcmp(message.role, "assistant") ? "星野" : message.role;
            detailCard(list, message.sender[0] ? message.sender : role, message.text, user);
            auto *card = lv_obj_get_child(list, -1);
            auto *body = lv_obj_get_child(card, 1);
            _messageBodies[i]=body;
            if(!message.text[0])lv_obj_add_flag(body,LV_OBJ_FLAG_HIDDEN);
            if(message.image_count) {
                char caption[48];
                snprintf(caption,sizeof(caption),"查看图片  ·  %u 张",unsigned(message.image_count));
                button(card,caption,0,0,144,38,Action::Image,i);
            }
            if (!i) _chatFirstBody = body;
            if (_anchorPrependCount && i == _anchorPrependCount) _chatAnchorBody = body;
            lv_obj_set_style_border_width(card, 2, 0);
            lv_obj_set_style_border_side(card, user ? LV_BORDER_SIDE_RIGHT : LV_BORDER_SIDE_LEFT, 0);
            lv_obj_set_style_border_color(card, lv_color_hex(user ? 0x5ea9d6 : 0x556b8a), 0);
            if (i > 0) {
                const auto &previous = _snapshot->messages[i - 1];
                if (!previous.truncated && !strcmp(message.role, previous.role) &&
                    !strcmp(message.sender, previous.sender)) {
                    lv_obj_add_flag(lv_obj_get_child(card, 0), LV_OBJ_FLAG_HIDDEN);
                }
            }
            if (message.truncated) label(list, "长消息已截取，完整内容请到控制台查看", 0, 0, _width - 8, &hosino_chat_font_16, kMuted);
        }
    }
    if (_snapshot->history_browsing) {
        button(_root, "回到最新", 0, _height - composerHeight, _width, composerHeight, Action::LatestHistory, 0, true, true);
        return;
    }
    button(_root, "输入消息…", 0, _height - composerHeight, _width - voiceWidth - gap, composerHeight,
           Action::Compose, 0, selected && _snapshot->send_available, true);
    button(_root, "语音输入", _width - voiceWidth, _height - composerHeight, voiceWidth, composerHeight, Action::Voice, 0,
           selected && _snapshot->send_available);
}

void HosinoConsole::restoreChatScroll()
{
    if (_chatAnchorBody && _anchorPrependCount) {
        lv_area_t body{}, viewport{};
        lv_obj_get_coords(_chatAnchorBody, &body);
        lv_obj_get_content_coords(_list, &viewport);
        const int32_t offset = lv_obj_get_scroll_y(_list) + body.y1 - viewport.y1 - _chatAnchorTop;
        lv_obj_scroll_to_y(_list, std::max<int32_t>(offset, 0), LV_ANIM_OFF);
    } else if (_followChat && !_snapshot->history_browsing) {
        lv_obj_scroll_to_y(_list, lv_obj_get_scroll_bottom(_list), LV_ANIM_OFF);
    } else if (_savedScroll > 0) {
        lv_obj_scroll_to_y(_list, _savedScroll, LV_ANIM_OFF);
    }
    _anchorPrependCount = 0;
    _renderedHistoryPage = _snapshot->history_page_revision;
    _chatScrollY = lv_obj_get_scroll_y(_list);
}

void HosinoConsole::returnToChatFromSearch()
{
    queueView(View::Chat, ViewMotion::Back);
    _returnFromSearch = _snapshot && _snapshot->selected && !strcmp(_chatSearchKey, _snapshot->selected_key);
}

void HosinoConsole::releaseImage()
{
    if(_imageDesc.data)lv_image_cache_drop(&_imageDesc);
    _imageDesc={};heap_caps_free(_image.pixels);_image={};
}

void HosinoConsole::requestImage(unsigned index)
{
    if(index>=_imageCount || !submit(hosino_console::CommandType::MessageImage,_imageTag,index))return;
    if(_imageWidget){lv_image_set_src(_imageWidget,nullptr);_imageWidget=nullptr;}
    releaseImage();
    _imageIndex=index;_imageRequest=_pendingRequestId;_imageFailed=false;
    queueView(View::Image);
}

void HosinoConsole::renderImage()
{
    button(_root,"返回",0,0,70,40,Action::Back);
    char title[48];snprintf(title,sizeof(title),"图片  %u / %u",_imageIndex+1,_imageCount);
    label(_root,title,88,8,_width-94,&hosino_chat_font_16);
    if(_image.pixels) {
        _imageDesc.header.magic=LV_IMAGE_HEADER_MAGIC;
        _imageDesc.header.cf=LV_COLOR_FORMAT_RGB565;
        _imageDesc.header.w=_image.width;_imageDesc.header.h=_image.height;
        _imageDesc.header.stride=_image.width*2;
        _imageDesc.data_size=_image.width*_image.height*2;_imageDesc.data=_image.pixels;
        _imageWidget=lv_image_create(_root);lv_image_set_src(_imageWidget,&_imageDesc);
        lv_obj_align(_imageWidget,LV_ALIGN_CENTER,0,0);
    }else{
        const char *state=_imageFailed?(_notice[0]?_notice:"图片读取失败"):"正在加载图片…";
        auto *caption=label(_root,state,12,_height/2-32,_width-24,&hosino_chat_font_16,kMuted);
        lv_obj_set_style_text_align(caption,LV_TEXT_ALIGN_CENTER,0);
        if(_imageFailed)button(_root,"重试",(_width-100)/2,_height/2+22,100,40,Action::Image);
    }
    if(_imageCount>1){
        const int cell=(_width-8)/2;
        button(_root,"上一张",0,_height-42,cell,42,Action::PreviousImage,0,_imageIndex>0 && !_imageRequest);
        button(_root,"下一张",cell+8,_height-42,_width-cell-8,42,Action::NextImage,0,
               _imageIndex+1<_imageCount && !_imageRequest);
    }
}

void HosinoConsole::clearChatCache()
{
    for(auto &slot:_cachedBodies) {
        if(slot.buffer.data){lv_image_cache_drop(&slot.image);heap_caps_free(slot.buffer.unaligned_data);}
        slot={};
    }
    memset(_messageBodies,0,sizeof(_messageBodies));
}

void HosinoConsole::cacheVisibleBody()
{
    // Warm one visible label per idle tick. Real text remains available for
    // selection, layout and the page anchor; scrolling reuses the same pixels.
    if(!_list || lv_obj_is_scrolling(_list))return;
    lv_area_t viewport;lv_obj_get_content_coords(_list,&viewport);
    constexpr auto caps=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
    size_t used=0;
    CachedBody *slot=nullptr;
    for(auto &entry:_cachedBodies){
        used+=entry.buffer.data_size;
        if(!entry.label){slot=&entry;continue;}
        lv_area_t area;lv_obj_get_coords(entry.label,&area);
        if(!slot && (area.y2<viewport.y1 || area.y1>viewport.y2))slot=&entry;
    }
    if(!slot)return;
    for(auto *line:_messageBodies) {
        if(!line || lv_obj_has_flag(line,LV_OBJ_FLAG_HIDDEN))continue;
        lv_area_t area;lv_obj_get_coords(line,&area);
        if(area.y2<viewport.y1 || area.y1>viewport.y2)continue;
        if(std::any_of(std::begin(_cachedBodies),std::end(_cachedBodies),
                       [line](const CachedBody &entry){return entry.label==line;}))continue;
        const auto width=lv_area_get_width(&area),height=lv_area_get_height(&area);
        if(width<=0 || height<=0)continue;
        // LVGL reserves extra pixels around labels for glyph overhang and
        // requires that full area even when the visible text fits in the box.
        int32_t margin=0;
        lv_obj_send_event(line,LV_EVENT_REFR_EXT_DRAW_SIZE,&margin);
        const int32_t canvasWidth=width+margin*2,canvasHeight=height+margin*2;
        const auto stride=lv_draw_buf_width_to_stride(canvasWidth,LV_COLOR_FORMAT_RGB565);
        const size_t bytes=size_t(stride)*canvasHeight;
        if(bytes>160*1024 || used-slot->buffer.data_size+bytes>480*1024 ||
           heap_caps_get_free_size(caps)<bytes+768*1024)continue;
        if(slot->label){
            lv_obj_remove_local_style_prop(slot->label,LV_STYLE_BG_IMAGE_SRC,0);
            lv_obj_remove_local_style_prop(slot->label,LV_STYLE_TEXT_OPA,0);
            lv_image_cache_drop(&slot->image);heap_caps_free(slot->buffer.unaligned_data);*slot={};
        }
        auto *pixels=heap_caps_aligned_alloc(32,bytes,caps);
        if(!pixels)return;
        const auto color=lv_obj_get_style_bg_color(lv_obj_get_parent(line),LV_PART_MAIN);
        lv_obj_set_style_bg_color(line,color,0);lv_obj_set_style_bg_opa(line,LV_OPA_COVER,0);
        const bool ok=lv_draw_buf_init(&slot->buffer,canvasWidth,canvasHeight,LV_COLOR_FORMAT_RGB565,stride,pixels,bytes)==LV_RESULT_OK &&
            lv_snapshot_take_to_draw_buf(line,LV_COLOR_FORMAT_RGB565,&slot->buffer)==LV_RESULT_OK;
        lv_obj_remove_local_style_prop(line,LV_STYLE_BG_OPA,0);
        lv_obj_remove_local_style_prop(line,LV_STYLE_BG_COLOR,0);
        if(!ok){heap_caps_free(pixels);*slot={};return;}
        slot->label=line;
        auto &image=slot->image;
        image.header=slot->buffer.header;
        image.header.w=width;image.header.h=height;
        const size_t offset=size_t(stride)*margin+sizeof(uint16_t)*margin;
        image.data=slot->buffer.data+offset;image.data_size=bytes-offset;
        lv_obj_set_style_bg_image_src(line,&image,0);
        lv_obj_set_style_text_opa(line,LV_OPA_TRANSP,0);
        return;
    }
}

void HosinoConsole::renderChatSearch(bool preview)
{
    const auto &s = *_snapshot;
    button(_root, "返回", 0, 0, 68, 42, Action::Back);
    if (!preview) button(_root, "改关键词", _width - 96, 0, 96, 42, Action::ChatSearch);
    auto *heading = label(_root, preview ? "消息预览" : _activeChatQuery, 80, 10,
                          _width - (preview ? 86 : 184), preview ? &hosino_font_20 : &hosino_chat_font_16);
    lv_obj_set_height(heading, 24);
    lv_label_set_long_mode(heading, LV_LABEL_LONG_MODE_DOTS);
    _status = label(_root, "", 2, 47, _width - 4, &hosino_chat_font_16, kMuted);
    lv_obj_set_height(_status, 20);
    lv_label_set_long_mode(_status, LV_LABEL_LONG_MODE_DOTS);

    const bool same = s.selected && _chatSearchKey[0] && !strcmp(_chatSearchKey, s.selected_key);
    const bool ready = same && s.chat_search_available && !strcmp(_activeChatQuery, s.chat_search_query);
    const auto nameOf = [](const auto &match) {
        if (match.sender[0]) return static_cast<const char *>(match.sender);
        return !strcmp(match.role, "assistant") ? "星野" : !strcmp(match.role, "user") ? "用户" : "消息";
    };
    auto *list = scrollList(72, preview ? 52 : 0);
    if (preview) {
        if (!ready || _chatMatch >= s.chat_match_count || _chatMatch >= hosino_console::kChatMatchCount) {
            detailCard(list, "结果已变化", "返回后重新选择一条消息。");
            return;
        }
        const auto &match = s.chat_matches[_chatMatch];
        detailCard(list, nameOf(match), match.text);
        if (match.truncated) label(list, "这里只显示匹配片段", 0, 0, _width - 8, &hosino_chat_font_16, kMuted);
        button(_root, "引用到草稿", 0, _height - 46, _width, 46, Action::QuoteChatMatch, _chatMatch,
               s.send_available && match.text[0], true);
        return;
    }
    if (!same) { detailCard(list, "会话已更换", "请返回聊天页后重新搜索。"); return; }
    if (!ready) { detailCard(list, "搜索当前会话", "等待结果，或点「改关键词」再搜索。"); return; }
    if (!s.chat_match_count) detailCard(list, "没有匹配消息", "可以换一个关键词再试。");
    for (unsigned i = 0; i < s.chat_match_count && i < hosino_console::kChatMatchCount; ++i) {
        const auto &match = s.chat_matches[i];
        auto *row = button(list, nameOf(match), 0, 0, _width - 6, 68, Action::OpenChatMatch, i);
        auto *name = lv_obj_get_child(row, 0);
        lv_obj_align(name, LV_ALIGN_TOP_LEFT, 10, 5);
        lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_set_style_text_color(name, lv_color_hex(0x72c5e8), 0);
        lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
        auto *snippet = label(row, match.text, 10, 28, _width - 28, &hosino_chat_font_16);
        lv_obj_set_height(snippet, 36);
        lv_label_set_long_mode(snippet, LV_LABEL_LONG_MODE_DOTS);
    }
    if (s.chat_search_truncated)
        label(list, "还有匹配内容，可缩小关键词范围。", 0, 0, _width - 8, &hosino_chat_font_16, kMuted);
    lv_obj_update_layout(list);
    if (_searchResultsScroll > 0) lv_obj_scroll_to_y(list, _searchResultsScroll, LV_ANIM_OFF);
}

void HosinoConsole::renderChatMenu()
{
    const bool authed = _clientReady && _snapshot && _snapshot->authed;
    const bool selected = authed && _snapshot->selected;
    const bool idle = authed;
    if (authed) renderNavigation();
    else {
        button(_root, "返回", 0, 0, 84, 40, Action::Back);
        label(_root, "对话菜单", 98, 10, _width - 100, &hosino_chat_font_16);
    }
    char channel[160];
    snprintf(channel, sizeof(channel), "渠道：%s%s", selected ?
        (_snapshot->selected_channel[0] ? _snapshot->selected_channel : "未知") : "未选择",
        selected && !_snapshot->send_available ? " · 暂不可发送" : "");
    auto *context = label(_root, channel, 0, 48, _width, &hosino_chat_font_16, kMuted);
    lv_label_set_long_mode(context, LV_LABEL_LONG_MODE_DOTS);
    const int w = (_width - 10) / 2;
    button(_root, "切换会话", 0, 78, w, 48, Action::Sessions, 0, authed);
    button(_root, "新建设备会话", w + 10, 78, w, 48, Action::CreateSession, 0, idle);
    button(_root, "刷新消息", 0, 136, w, 48, Action::Refresh, 0, selected && idle);
    button(_root, "停止生成", w + 10, 136, w, 48, Action::Abort, 0,
           selected && _snapshot->send_available && _snapshot->selected_active);
    button(_root, "管理", 0, 194, w, 48, Action::Manage);
    button(_root, _snapshot && _snapshot->device_authenticated ? "解除本机授权" : "退出登录",
           w + 10, 194, w, 48, _snapshot && _snapshot->device_authenticated ? Action::ForgetDevice : Action::Logout, 0, idle);
    button(_root, "快捷键", 0, 252, w, 42, Action::Shortcuts);
    if (_snapshot && _snapshot->device_saved) {
        button(_root, _snapshot->device_label[0] ? _snapshot->device_label : "设备身份", w + 10, 252, w, 42, Action::DeviceIdentity);
    } else {
        button(_root, _snapshot && _snapshot->remember_busy ? "登录设置保存中…" :
               _snapshot && _snapshot->remember_error != ESP_OK ? "登录设置重试" :
               _client && _client->rememberLogin() ? "密码记住：开" : "密码记住：关",
               w + 10, 252, w, 42, Action::RememberLogin, 0, _client && _snapshot);
    }
    const char *notice = !_buttonsReady ? "实体键暂不可用，请继续使用触屏" :
        authed && _snapshot->send_uncertain ? "上次发送未确认，请核对历史，勿重复发送。" :
        _notice[0] ? _notice : authed ? _snapshot->status : "请返回对话页登录";
    if (authed && _snapshot->send_uncertain) {
        button(_root, "核对上次发送结果", 0, 304, _width, 40, Action::ReviewSend, 0, true, true);
        _status = label(_root, notice, 0, 350, _width, &hosino_chat_font_16, kMuted);
    } else _status = label(_root, notice, 0, 304, _width, &hosino_chat_font_16, kMuted);
}

void HosinoConsole::loadShortcuts()
{
    if (_keysLoaded) return;
    _keysLoaded = true;
    nvs_handle_t handle;
    esp_err_t result = nvs_open("hs_keys", NVS_READONLY, &handle);
    if (result == ESP_ERR_NVS_NOT_FOUND) return;
    if (result != ESP_OK) {
        copy_text(_keyNotice, sizeof(_keyNotice), "快捷键设置读取失败，使用默认设置");
        return;
    }
    uint8_t mapping[3] = {};
    size_t size = sizeof(mapping);
    result = nvs_get_blob(handle, "map", mapping, &size);
    nvs_close(handle);
    if (result == ESP_ERR_NVS_NOT_FOUND) return;
    bool valid = result == ESP_OK && size == sizeof(mapping);
    for (const uint8_t value : mapping) valid = valid && value < static_cast<uint8_t>(KeyAction::Count);
    if (!valid) {
        copy_text(_keyNotice, sizeof(_keyNotice), "快捷键存储无效，使用默认设置");
        return;
    }
    for (unsigned i = 0; i < 3; ++i) {
        _savedKeyActions[i] = _keyActions[i] = static_cast<KeyAction>(mapping[i]);
    }
}

void HosinoConsole::saveShortcuts()
{
    uint8_t mapping[3];
    for (unsigned i = 0; i < 3; ++i) mapping[i] = static_cast<uint8_t>(_keyActions[i]);
    nvs_handle_t handle;
    esp_err_t result = nvs_open("hs_keys", NVS_READWRITE, &handle);
    if (result == ESP_OK) {
        result = nvs_set_blob(handle, "map", mapping, sizeof(mapping));
        if (result == ESP_OK) result = nvs_commit(handle);
        nvs_close(handle);
    }
    if (result == ESP_OK) {
        for (unsigned i = 0; i < 3; ++i) _savedKeyActions[i] = _keyActions[i];
        _keysDirty = false;
        copy_text(_keyNotice, sizeof(_keyNotice), "快捷键已保存，重启后仍然生效");
    } else {
        copy_text(_keyNotice, sizeof(_keyNotice), "保存失败；当前修改仅在本次运行生效，可重试保存");
    }
    _renderPending = true;
}

const char *HosinoConsole::keyCaption(KeyAction action)
{
    constexpr const char *names[] = {"不分配", "返回", "打开更多", "输入消息", "语音", "会话列表", "管理", "搜消息", "回到最新"};
    static_assert(sizeof(names) / sizeof(names[0]) == static_cast<unsigned>(KeyAction::Count));
    const unsigned index = static_cast<unsigned>(action);
    return names[index < static_cast<unsigned>(KeyAction::Count) ? index : 0];
}

void HosinoConsole::updateShortcutEdits()
{
    _keysDirty = false;
    for (unsigned i = 0; i < 3; ++i) _keysDirty = _keysDirty || _keyActions[i] != _savedKeyActions[i];
    copy_text(_keyNotice, sizeof(_keyNotice), _keysDirty ? "修改已生效，保存后重启仍有效" : "当前功能与已保存设置相同");
    _renderPending = true;
}

void HosinoConsole::renderShortcuts()
{
    button(_root, "返回", 0, 0, 84, 40, Action::Back);
    label(_root, "顶部快捷键", 98, 10, _width - 100, &hosino_chat_font_16);
    const char *notice = !_buttonsReady ? "实体键暂不可用，请继续使用触屏" :
        _keyNotice[0] ? _keyNotice : "选择一个按键，设置短按操作。";
    label(_root, notice, 0, 48, _width, &hosino_chat_font_16, kMuted);
    for (unsigned i = 0; i < 3; ++i) {
        char text[80];
        snprintf(text, sizeof(text), "%s  ·  %s", kHardwareKeyNames[i], keyCaption(_keyActions[i]));
        button(_root, text, 0, 88 + static_cast<int>(i) * 52, _width, 45, Action::KeyPick, i);
    }
    label(_root, "这里按一下实体键，可核对它的位置和动作。", 0, 251, _width, &hosino_chat_font_16, kMuted);
    const int w = (_width - 6) / 2;
    button(_root, "恢复默认", 0, _height - 44, w, 42, Action::KeyReset);
    button(_root, _keysDirty ? "保存修改" : "已保存", w + 6, _height - 44, w, 42, Action::KeySave, 0, _keysDirty, true);
}

void HosinoConsole::renderKeyPicker()
{
    button(_root, "返回", 0, 0, 84, 40, Action::Back);
    label(_root, kHardwareKeyNames[_editingKey], 98, 10, _width - 100, &hosino_chat_font_16);
    const char *notice = _keyNotice[0] ? _keyNotice : "为这颗键设置短按操作。";
    label(_root, notice, 0, 47, _width, &hosino_chat_font_16, kMuted);
    constexpr int gap = 6;
    const int w = (_width - gap) / 2;
    for (unsigned i = 0; i < static_cast<unsigned>(KeyAction::Count); ++i) {
        const auto option = static_cast<KeyAction>(i);
        button(_root, keyCaption(option), static_cast<int>(i % 2) * (w + gap), 85 + static_cast<int>(i / 2) * 50,
               w, 44, Action::KeySet, i, true, option == _keyActions[_editingKey]);
    }
}

void HosinoConsole::onHardwareButton(hosino_button_id_t button)
{
    if (!canNavigate() || !_buttonsReady || !_buttonTimer || _viewPending) return;
    const unsigned index = static_cast<unsigned>(button);
    if (index >= 3) return;
    const KeyAction shortcut = _keyActions[index];
    if (_view == View::Shortcuts || _view == View::KeyPicker) {
        snprintf(_keyNotice, sizeof(_keyNotice), "%s  ·  %s", kHardwareKeyNames[index], keyCaption(shortcut));
        _renderPending = true;
        return;
    }
    if (shortcut == KeyAction::Voice && _view == View::Voice) { onVoiceRequested(); return; }
    if (shortcut == KeyAction::Voice && _view == View::Edit && _edit == EditKind::Password) {
        setNotice("密码页面不启用语音，请使用键盘输入");
        return;
    }
    Action action;
    switch (shortcut) {
    case KeyAction::Back: onAction(Action::Back, 0); return;
    case KeyAction::Menu: action = Action::ChatMenu; break;
    case KeyAction::Compose: action = Action::Compose; break;
    case KeyAction::Voice: action = Action::Voice; break;
    case KeyAction::Sessions: action = Action::Sessions; break;
    case KeyAction::Manage: action = Action::Manage; break;
    case KeyAction::Search: action = Action::ChatSearch; break;
    case KeyAction::Latest: action = Action::LatestHistory; break;
    default: return;
    }
    if (action == Action::Compose || action == Action::Voice) {
        if (!_clientReady || !_snapshot || !_snapshot->authed || !_snapshot->selected ||
            !_snapshot->send_available || actionBlocked(action)) {
            setNotice("请先选择可发送的会话，等待当前操作完成");
            return;
        }
    }
    if (action == Action::Sessions && (!_snapshot || !_snapshot->authed)) {
        setNotice("登录后可打开会话列表"); return;
    }
    if ((action == Action::ChatSearch || action == Action::LatestHistory) &&
        (_view != View::Chat || !_snapshot || !_snapshot->selected)) {
        setNotice("先打开一个对话，再使用此快捷键"); return;
    }
    if (action == Action::ChatSearch && (!_snapshot->is_owner || _snapshot->device_authenticated)) {
        setNotice("请用管理账号登录后搜索消息"); return;
    }
    if (actionBlocked(action)) return;
    if (_view == View::Edit && action != Action::Voice) {
        preserveEditor();
        wipeEditor();
        _inputPending = false;
    }
    onAction(action, 0);
}

void HosinoConsole::onVoiceRequested()
{
    using hosino_console::VoiceState;
    if (!_client || !_snapshot) return;
    if (_view == View::Voice && _voiceAwaiting) {
        if (_snapshot->voice_state == VoiceState::Recording) {
            _client->stopVoice(false);
        }
        return;
    }
    if (!_snapshot->authed || !_snapshot->selected || !_snapshot->send_available ||
        pendingWrite() || !selectionReady()) {
        setNotice("请先选择可发送的会话，等待当前操作完成"); return;
    }
    preserveEditor();
    if (submit(hosino_console::CommandType::TranscribeMic)) {
        _voiceResultSeen = _snapshot->voice_result_revision;
        copy_text(_voiceKey, sizeof(_voiceKey), _snapshot->selected_key);
        _voiceAwaiting = true;
        queueView(View::Voice);
    }
}

void HosinoConsole::renderVoice()
{
    using hosino_console::VoiceState;
    button(_root, "返回", 0, 0, 84, 40, Action::Back);
    label(_root, "语音输入", 98, 10, _width - 100, &hosino_chat_font_16);
    const VoiceState state = _snapshot ? _snapshot->voice_state : VoiceState::Idle;
    const bool recording = _voiceAwaiting && state == VoiceState::Recording;
    const bool uploading = _voiceAwaiting && state == VoiceState::Uploading;
    const char *title = recording ? "正在聆听" : uploading ? "MiMo 正在识别" :
        _voiceAwaiting ? "正在准备麦克风" : "语音输入已结束";
    label(_root, title, 0, 76, _width, &hosino_chat_font_16);
    char elapsed[64];
    snprintf(elapsed, sizeof(elapsed), "%.1f / 15 秒", _snapshot ? _snapshot->voice_elapsed_ms / 1000.0 : 0.0);
    _voiceElapsed = label(_root, elapsed, 0, 114, _width, &hosino_font_20);
    _status = label(_root, _notice[0] ? _notice : _snapshot && _snapshot->status[0] ? _snapshot->status : "请稍候…",
          0, 152, _width, &hosino_chat_font_16, kMuted);
    label(_root, "识别结果加入草稿，核对后再发送。\n取消或返回会丢弃本次录音。", 0, 210,
          _width, &hosino_chat_font_16, kMuted);
    const int w = (_width - 10) / 2;
    button(_root, recording ? "结束并识别" : uploading ? "正在识别…" : "请稍候…", 0, _height - 56,
           w, 48, Action::VoiceFinish, 0, recording, true);
    button(_root, _voiceAwaiting ? "取消" : "回到对话", w + 10, _height - 56, w, 48, Action::VoiceCancel);
}

void HosinoConsole::renderSessions(int y)
{
    using hosino_console::SessionFilter;
    const auto &s = *_snapshot;
    const bool filtered = s.session_query[0] || s.session_filter != SessionFilter::All;
    constexpr int gap = 6, headerHeight = 38, newWidth = 72;
    const char *searchText = s.session_query[0] ? s.session_query : "搜索会话";
    auto *search = button(_root, searchText, 0, y, _width - newWidth - gap,
                          headerHeight, Action::SessionSearch, 0, true, s.session_query[0]);
    lv_label_set_long_mode(lv_obj_get_child(search, 0), LV_LABEL_LONG_MODE_DOTS);
    button(_root, "新建", _width - newWidth, y, newWidth, headerHeight, Action::CreateSession, 0, true, true);

    struct FilterOption { const char *label; SessionFilter value; };
    constexpr FilterOption options[] = {{"全部", SessionFilter::All}, {"QQ", SessionFilter::QQ},
                                        {"其他", SessionFilter::Other}, {"运行中", SessionFilter::Active}};
    const int chipWidth = (_width - 3 * gap) / 4;
    for (unsigned i = 0; i < 4; ++i) {
        const auto &option = options[i];
        button(_root, option.label, i * (chipWidth + gap), y + 43, chipWidth, 34,
               Action::SessionFilter, static_cast<unsigned>(option.value), true, s.session_filter == option.value);
    }
    _status = label(_root, "", 2, y + 80, _width - 4, &hosino_chat_font_16, kMuted);
    lv_label_set_long_mode(_status, LV_LABEL_LONG_MODE_DOTS); lv_obj_set_height(_status, 18);
    auto *list = scrollList(y + 100, 44);
    lv_obj_set_style_pad_row(list, gap, 0);
    if (!s.session_count) detailCard(list, !s.sessions_available ? "等待读取" : filtered ? "本批无匹配会话" : "暂无会话",
                                    filtered ? "可修改关键词或切换分类。" : "可刷新或新建会话。");
    for (unsigned i = 0; i < s.session_count && i < hosino_console::kSessionCount; ++i) {
        const auto &session = s.sessions[i];
        const bool selected = s.selected && !strcmp(s.selected_key, session.key);
        // Selecting is local intent + a read, not permission to send to this
        // channel. The client's generation fence cancels the previous GET.
        auto *row = button(list, session.name[0] ? session.name : "未命名会话", 0, 0, _width - 6, 54,
                           Action::SelectSession, i, s.authed && session.key[0], selected);
        auto *caption = lv_obj_get_child(row, 0);
        lv_obj_align(caption, LV_ALIGN_TOP_LEFT, 10, 7);
        lv_obj_set_width(caption, _width - 28);
        lv_label_set_long_mode(caption, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_text_align(caption, LV_TEXT_ALIGN_LEFT, 0);
        char source[72];
        snprintf(source, sizeof(source), "%s%s%s", !strcmp(session.channel, "qqbot") ? "QQ" :
                 session.channel[0] ? session.channel : "未知", session.active ? " · 运行中" : "",
                 selected ? " · 当前会话" : "");
        auto *subtitle = label(row, source, 10, 29, _width - 28, &hosino_chat_font_16,
                               selected ? 0xe1f2ff : kMuted);
        lv_label_set_long_mode(subtitle, LV_LABEL_LONG_MODE_DOTS);
    }
    button(_root, "上一页", 0, _height - 40, 118, 40, Action::Prev, 0, s.session_offset > 0);
    button(_root, "刷新", 126, _height - 40, _width - 252, 40, Action::Refresh);
    button(_root, "下一页", _width - 118, _height - 40, 118, 40, Action::Next, 0, s.sessions_have_more);
}

void HosinoConsole::renderManage(int y)
{
    _status = label(_root, "", 2, y, _width - 4, &hosino_chat_font_16, kMuted);
    lv_obj_set_height(_status, 18);
    lv_label_set_long_mode(_status, LV_LABEL_LONG_MODE_DOTS);
    auto *list = scrollList(y + 24, 0);
    lv_obj_set_style_pad_row(list, 5, 0);
    const int w = _width - 6;
    const bool owner = _snapshot->is_owner && !_snapshot->device_authenticated;
    auto group = [&](const char *title) { label(list, title, 0, 0, w, &hosino_chat_font_16, kMuted); };
    auto entry = [&](const char *title, Action action, bool enabled = true) {
        auto *item = button(list, title, 0, 0, w, 42, action, 0, enabled);
        auto *caption = lv_obj_get_child(item, 0);
        lv_obj_set_width(caption, w - 28);
        lv_obj_align(caption, LV_ALIGN_LEFT_MID, 10, 0);
        lv_obj_set_style_text_align(caption, LV_TEXT_ALIGN_LEFT, 0);
    };
    group("会话与记忆");
    entry("会话管理", Action::SessionAdmin);
    entry("会话分组", Action::SessionGroups, owner);
    entry("记忆搜索", Action::Memory);
    group("服务");
    entry("运行总览", Action::Overview);
    entry("渠道状态", Action::Channels, owner);
    entry("定时服务", Action::Cron);
    entry("模型列表", Action::Models);
    entry("用量查询", Action::Usage);
    entry("语音服务", Action::Asr);
    group("本机与账号");
    entry("功能与权限", Action::Features);
    entry("顶部快捷键", Action::Shortcuts);
    entry("刷新状态", Action::Refresh);
    const bool paired = _snapshot->device_authenticated || _snapshot->device_saved;
    entry(paired ? "本机授权" : "退出登录", paired ? Action::DeviceIdentity : Action::Logout);
}

void HosinoConsole::renderDetail(int y)
{
    button(_root, "返回", 0, y, 90, 44, Action::Back);
    const char *title = "记忆搜索";
    switch (_view) {
    case View::SessionAdmin: title = "会话管理"; break;
    case View::Overview: title = "运行总览"; break;
    case View::FeatureStatus: title = "功能与权限"; break;
    case View::Channels: title = "渠道状态"; break;
    case View::SessionGroups: title = "会话分组"; break;
    case View::Cron: title = "定时服务"; break;
    case View::CronList: title = "定时任务"; break;
    case View::CronRuns: title = "运行记录"; break;
    case View::Asr: title = "语音服务"; break;
    case View::Models: title = "模型列表"; break;
    case View::Usage: title = "用量查询"; break;
    case View::UsageCost: title = "费用统计"; break;
    default: break;
    }
    label(_root, title, 102, y + 12, _width - 200, &hosino_font_18);
    button(_root, _view == View::Memory ? "搜索" : "刷新", _width - 90, y, 90, 44,
           _view == View::Memory ? Action::Search : Action::Refresh);
    _status = label(_root, "", 2, y + 48, _width - 4, &hosino_chat_font_16, kMuted);
    lv_obj_set_height(_status, 18);
    lv_label_set_long_mode(_status, LV_LABEL_LONG_MODE_DOTS);
    const bool cost = _view == View::UsageCost;
    if (cost) {
        constexpr unsigned days[] = {7, 30, 90};
        const int width = (_width - 12) / 3;
        for (unsigned i = 0; i < 3; ++i) {
            char caption[16]; snprintf(caption, sizeof(caption), "%u 天", days[i]);
            button(_root, caption, i * (width + 6), y + 70, width, 40, Action::CostRange,
                   days[i], true, _costDays == days[i]);
        }
    }
    auto *list = scrollList(y + (cost ? 116 : 71), 0);
    if (_view == View::SessionAdmin) {
        const auto &s = *_snapshot;
        char info[192];
        if (s.selected) snprintf(info, sizeof(info), "%s\n%s · %s", s.selected_name[0] ? s.selected_name : "未命名会话",
                                 s.selected_channel[0] ? s.selected_channel : "未知渠道", s.selected_active ? "运行中" : "空闲");
        else copy_text(info, sizeof(info), "请选择一个会话。");
        detailCard(list, "当前会话", info);
        button(list, "会话属性", 0, 0, _width - 6, 44, Action::SessionProperties, 0, s.selected);
        button(list, "切换会话", 0, 0, _width - 6, 44, Action::Sessions);
        button(list, "新建会话", 0, 0, _width - 6, 44, Action::CreateSession, 0, true, true);
        button(list, "停止当前生成", 0, 0, _width - 6, 44, Action::Abort, 0, s.selected && s.selected_active);
    } else if (_view == View::Overview) {
        if (_snapshot->overview_available) {
            const auto &s = *_snapshot;
            const char *health = !s.gateway_health_known ? "健康状态未报告" :
                s.gateway_healthy ? "健康检查通过" : "健康检查未通过";
            char state[116];
            if (s.gateway_version[0]) snprintf(state, sizeof(state), "%s\n版本 %s", health, s.gateway_version);
            else copy_text(state, sizeof(state), health);
            detailCard(list, "网关运行状态", state, s.gateway_health_known && s.gateway_healthy);
        }
        detailCard(list, "服务与主机", _snapshot->overview_available ? _snapshot->overview : "尚无总览数据，请刷新。缺失字段不会显示为零。");
    }
    else if (_view == View::FeatureStatus) {
        using hosino_console::FeatureFlag;
        using hosino_console::FeatureState;
        const auto &s = *_snapshot;
        const char *identity = s.device_authenticated ? "设备配对" : s.is_owner ? "管理账号" : "普通账号";
        detailCard(list, "当前身份", identity);
        label(list, "以下为服务器开关，各项操作仍受登录权限限制。", 0, 0, _width - 8, &hosino_chat_font_16, kMuted);
        constexpr const char *captions[] = {"QQ 直发", "媒体代理", "消息撤回", "重新生成",
                                           "插件开关", "技能开关", "凭据写入", "静默窗口"};
        static_assert(sizeof(captions) / sizeof(captions[0]) == static_cast<unsigned>(FeatureFlag::Count));
        for (unsigned i = 0; i < static_cast<unsigned>(FeatureFlag::Count); ++i) {
            const auto state = s.features_available ? s.feature_states[i] : FeatureState::Unknown;
            const bool quiet = i == static_cast<unsigned>(FeatureFlag::Quiet);
            const char *value = state == FeatureState::Unknown ? "未报告" :
                state == FeatureState::Enabled ? (quiet ? "静默中" : "已启用") : (quiet ? "未进入" : "未启用");
            detailCard(list, captions[i], value);
        }
    } else if (_view == View::Channels) {
        using hosino_console::ChannelState;
        if (!_snapshot->channels_available) detailCard(list, "渠道状态", "正在等候服务，读取失败时可刷新。");
        else if (!_snapshot->channel_count) detailCard(list, "渠道状态", "服务器未返回渠道。");
        for (unsigned i = 0; i < _snapshot->channel_count && i < hosino_console::kChannelStatusCount; ++i) {
            const auto &channel = _snapshot->channels[i];
            const char *status = "未知";
            switch (channel.state) {
            case ChannelState::Online: status = "已连接"; break;
            case ChannelState::Offline: status = "未连接"; break;
            case ChannelState::Running: status = "运行中"; break;
            case ChannelState::Unconfigured: status = "未配置"; break;
            case ChannelState::Disabled: status = "已关闭"; break;
            case ChannelState::Error: status = "异常"; break;
            default: break;
            }
            detailCard(list, channel.label, status, channel.state == ChannelState::Online);
        }
        if (_snapshot->channels_truncated) label(list, "仅显示前 12 个渠道", 0, 0, _width - 8, &hosino_chat_font_16, kMuted);
    } else if (_view == View::SessionGroups) {
        if (!_snapshot->groups_available) detailCard(list, "会话分组", "正在等候服务，读取失败时可刷新。");
        else if (!_snapshot->group_count) detailCard(list, "会话分组", "暂无分组。");
        for (unsigned i = 0; i < _snapshot->group_count && i < hosino_console::kSessionGroupCount; ++i) {
            const auto &group = _snapshot->groups[i];
            char count[48];
            snprintf(count, sizeof(count), "%u 个会话", static_cast<unsigned>(group.session_count));
            detailCard(list, group.name, group.count_known ? count : "会话数量未知");
        }
        if (_snapshot->groups_truncated) label(list, "仅显示前 16 个分组", 0, 0, _width - 8, &hosino_chat_font_16, kMuted);
    }
    else if (_view == View::Cron) {
        button(list, "查看任务列表", 0, 0, _width - 6, 46, Action::CronList, 0,
               _snapshot->is_owner && !_snapshot->device_authenticated, true);
        detailCard(list, "定时任务状态", _snapshot->cron_available ? _snapshot->cron : "尚无定时服务状态，请刷新。");
    } else if (_view == View::CronList) {
        const auto &s = *_snapshot;
        if (!s.cron_list_available) detailCard(list, "任务列表待读取", "等待服务响应，或点刷新重试。");
        else if (!s.cron_item_count) detailCard(list, "暂无任务", "服务器当前没有返回定时任务。");
        for (unsigned i = 0; i < s.cron_item_count && i < hosino_console::kCronItemCount; ++i) {
            const auto &item = s.cron_items[i];
            char description[240];
            snprintf(description, sizeof(description), "%s · %s%s%s",
                     item.enabled_known ? item.enabled ? "启用" : "停用" : "状态未知",
                     item.schedule[0] ? item.schedule : "调度规则未返回",
                     item.detail[0] ? "\n" : "", item.detail);
            detailCard(list, item.name[0] ? item.name : "未命名任务", description, item.enabled_known && item.enabled);
            if (item.id[0]) {
                auto *card = lv_obj_get_child(list, -1);
                button(card, "查看运行记录", 0, 0, _width - 36, 40, Action::CronRuns, i);
            }
        }
        if (s.cron_list_truncated)
            label(list, "只显示服务端返回的前 12 项。", 0, 0, _width - 8, &hosino_chat_font_16, kMuted);
    } else if (_view == View::CronRuns) {
        using hosino_console::CronRunState;
        const auto &s = *_snapshot;
        detailCard(list, "当前任务", _cronRunsName);
        const bool loaded = s.cron_runs_available && !strcmp(s.cron_runs_job_id, _cronRunsId);
        if (!loaded) detailCard(list, "记录待读取", "等待服务响应，或点刷新重试。");
        else if (!s.cron_run_count) detailCard(list, "暂无运行记录", "服务器未返回这个任务的记录。");
        for (unsigned i = 0; loaded && i < s.cron_run_count && i < hosino_console::kCronRunCount; ++i) {
            const auto &run = s.cron_runs[i];
            const char *status = run.state == CronRunState::Success ? "成功" : run.state == CronRunState::Failed ? "失败" :
                run.state == CronRunState::Skipped ? "已跳过" : "结果未知";
            char summary[72];
            if (run.duration_known) snprintf(summary, sizeof(summary), "%s · %.2f 秒", status, run.duration_ms / 1000.0);
            else copy_text(summary, sizeof(summary), status);
            detailCard(list, run.time[0] ? run.time : "时间未报告", summary, run.state == CronRunState::Success);
        }
        if (loaded && s.cron_runs_more) label(list, "仅显示最近 12 条记录。", 0, 0, _width - 8, &hosino_chat_font_16, kMuted);
    }
    else if (_view == View::Asr) detailCard(list, "语音转文字", _snapshot->asr_available ? _snapshot->asr : "尚无语音服务状态，请刷新。");
    else if (_view == View::Usage) {
        button(list, "费用统计 · 7 / 30 / 90 天", 0, 0, _width - 6, 44, Action::UsageCost);
        detailCard(list, "供应商用量", _snapshot->usage_available ? _snapshot->usage : "尚无用量数据，请刷新。不同供应商可能不提供相同统计。");
    } else if (cost) {
        const bool loaded = _snapshot->usage_cost_available && _snapshot->usage_cost_days == _costDays;
        detailCard(list, "费用与用量", loaded ? _snapshot->usage_cost : "等待读取所选周期的统计。可点刷新重试。");
    }
    else if (_view == View::Models) {
        if (!_snapshot->models_available) detailCard(list, "模型", "暂无可用列表，请刷新。");
        for (unsigned i = 0; i < _snapshot->model_count && i < hosino_console::kModelCount; ++i) {
            const auto &model = _snapshot->models[i];
            const char *availability = !strcmp(model.availability, "available") ? "可用" : !strcmp(model.availability, "unavailable") ? "不可用" : "状态未知";
            char body[256]; snprintf(body, sizeof(body), "%s\n供应商：%s\n%s", model.id, model.provider[0] ? model.provider : "未提供", availability);
            detailCard(list, model.name[0] ? model.name : model.id, body);
        }
        label(list, _snapshot->models_truncated ? "列表已截取，完整内容请到控制台查看" : "此页仅查看模型，不修改当前会话",
              0, 0, _width - 8, &hosino_chat_font_16, kMuted);
    } else {
        if (!_snapshot->memory_available) detailCard(list, "搜索记忆", "输入关键词搜索。查询范围由服务接口决定，结果按服务返回显示。");
        else if (!_snapshot->memory_count) detailCard(list, "搜索结果", "没有匹配的记忆。");
        for (unsigned i = 0; i < _snapshot->memory_count && i < hosino_console::kMemoryCount; ++i) {
            const auto &memory = _snapshot->memories[i];
            char caption[128];
            if (memory.has_score) snprintf(caption, sizeof(caption), "%s · %.3f", memory.user[0] ? memory.user : "记忆", static_cast<double>(memory.score));
            else copy_text(caption, sizeof(caption), memory.user[0] ? memory.user : "记忆");
            detailCard(list, caption, memory.text);
            if (memory.truncated) label(list, "内容已截取", 0, 0, _width - 8, &hosino_chat_font_16, kMuted);
        }
    }
}

void HosinoConsole::renderSessionProperties()
{
    const auto &s = *_snapshot;
    button(_root, "返回", 0, 0, 70, 42, Action::Back);
    label(_root, "会话属性", 84, 10, _width - 174, &hosino_font_20);
    button(_root, "刷新", _width - 76, 0, 76, 42, Action::Refresh);
    _status = label(_root, "", 2, 48, _width - 4, &hosino_chat_font_16, kMuted);
    lv_label_set_long_mode(_status, LV_LABEL_LONG_MODE_DOTS); lv_obj_set_height(_status, 20);
    auto *list = scrollList(72, 0);
    if (!s.selected) { detailCard(list, "请选择会话", "返回会话列表选择要管理的会话。"); return; }

    char properties[360];
    snprintf(properties, sizeof(properties), "模型：%s\n思考强度：%s", s.selected_model[0] ? s.selected_model : "跟随默认",
             thinking_caption(s.selected_thinking));
    detailCard(list, s.selected_name[0] ? s.selected_name : "当前会话", properties);
    const bool writable = s.session_tune_available;
    button(list, "修改名称", 0, 0, _width - 6, 46, Action::RenameSession, 0, writable);
    button(list, "更换模型", 0, 0, _width - 6, 46, Action::PickModel, 0,
           writable && !s.selected_active && !s.selected_model_locked);
    button(list, "调整思考强度", 0, 0, _width - 6, 46, Action::PickThinking, 0,
           writable && !s.selected_active && s.selected_thinking_options);
    if (!writable) label(list, "请用主人身份登录后修改。", 0, 0, _width - 8, &hosino_chat_font_16, kMuted);
    else if (s.selected_active) label(list, "生成结束后可调整模型与思考强度。", 0, 0, _width - 8, &hosino_chat_font_16, kMuted);
    else if (s.selected_model_locked) label(list, "当前会话固定使用指定模型。", 0, 0, _width - 8, &hosino_chat_font_16, kMuted);
}

void HosinoConsole::renderSessionModels()
{
    const auto &s = *_snapshot;
    button(_root, "返回", 0, 0, 70, 42, Action::Back);
    label(_root, "选择模型", 84, 10, _width - 174, &hosino_font_20);
    button(_root, "刷新", _width - 76, 0, 76, 42, Action::Refresh);
    _status = label(_root, "", 2, 48, _width - 4, &hosino_chat_font_16, kMuted);
    lv_label_set_long_mode(_status, LV_LABEL_LONG_MODE_DOTS); lv_obj_set_height(_status, 20);
    auto *list = scrollList(72, 0);
    if (_modelForNewSession)
        button(list, "跟随默认模型", 0, 0, _width - 6, 46, Action::ChooseModel, hosino_console::kModelCount,
               true, !_newSessionModel[0]);
    if (!s.models_available) detailCard(list, "模型列表", "等待读取模型列表，可点刷新重试。");
    const bool canChoose = _modelForNewSession || (s.selected && s.session_tune_available && !s.selected_active && !s.selected_model_locked);
    for (unsigned i = 0; i < s.model_count && i < hosino_console::kModelCount; ++i) {
        const auto &model = s.models[i];
        const bool unavailable = !strcmp(model.availability, "unavailable");
        char caption[192];
        snprintf(caption, sizeof(caption), "%s\n%s%s", model.name[0] ? model.name : model.id,
                 model.provider, unavailable ? " · 不可用" : "");
        button(list, caption, 0, 0, _width - 6, 54, Action::ChooseModel, i, canChoose && model.id[0] && !unavailable);
    }
    if (s.models_truncated) label(list, "仅显示前 32 个模型。", 0, 0, _width - 8, &hosino_chat_font_16, kMuted);
}

void HosinoConsole::renderSessionThinking()
{
    const auto &s = *_snapshot;
    button(_root, "返回", 0, 0, 70, 42, Action::Back);
    label(_root, "思考强度", 84, 10, _width - 88, &hosino_font_20);
    auto *list = scrollList(50, 0);
    for (unsigned i = 0; i < sizeof(kThinkingCaptions) / sizeof(kThinkingCaptions[0]); ++i) {
        if (!(s.selected_thinking_options & (1U << i))) continue;
        button(list, kThinkingCaptions[i], 0, 0, _width - 6, 48, Action::ChooseThinking, i,
               s.selected && s.session_tune_available && !s.selected_active,
               !strcmp(s.selected_thinking, hosino_console::kThinkingLevels[i]));
    }
    if (!s.selected_thinking_options) detailCard(list, "当前会话暂无可选档位", "可返回会话属性查看其他选项。");
}

void HosinoConsole::renderTuneConfirmation()
{
    using hosino_console::SessionTuneField;
    const auto &s = *_snapshot;
    const bool same = s.selected && _tuneKey[0] && !strcmp(_tuneKey, s.selected_key);
    const bool canApply = same && s.session_tune_available &&
        (_tuneField == SessionTuneField::Label || (!s.selected_active &&
         (_tuneField != SessionTuneField::Model || !s.selected_model_locked)));
    button(_root, "取消", 0, 0, 70, 42, Action::Back);
    label(_root, "确认修改", 84, 10, _width - 88, &hosino_font_20);
    _status = label(_root, "", 2, 48, _width - 4, &hosino_chat_font_16, kMuted);
    lv_label_set_long_mode(_status, LV_LABEL_LONG_MODE_DOTS); lv_obj_set_height(_status, 20);
    auto *list = scrollList(72, 52);
    if (same) {
        const char *title = _tuneField == SessionTuneField::Label ? "会话名称" :
                            _tuneField == SessionTuneField::Model ? "模型" : "思考强度";
        const char *value = _tuneField == SessionTuneField::Thinking ? thinking_caption(_tuneValue) :
                           _tuneValue[0] ? _tuneValue : "恢复原名称";
        detailCard(list, "目标会话", s.selected_name[0] ? s.selected_name : "当前会话");
        detailCard(list, title, value);
    } else detailCard(list, "会话已变化", "请返回重新选择会话。");
    button(_root, "确认修改", 0, _height - 46, _width, 46, Action::ConfirmTune, 0, canApply, true);
}

void HosinoConsole::showEditor(EditKind kind)
{
    _edit = kind;
    _passwordPage = 0;
    _passwordVisible = false;
    _nextInputMode = kind == EditKind::Password ? InputMode::English : InputMode::Chinese;
    if ((kind == EditKind::Message || kind == EditKind::SessionAlias) && _snapshot)
        copy_text(_editSession, sizeof(_editSession), _snapshot->selected_key);
    else _editSession[0] = 0;
    queueView(View::Edit);
}

void HosinoConsole::renderSendOptions()
{
    button(_root, "返回", 0, 0, 64, 36, Action::Back);
    label(_root, "发送方式", 78, 8, _width - 80, &hosino_chat_font_16);
    const bool selected = _snapshot && _snapshot->authed && _snapshot->selected;
    const bool qq = selected && !strcmp(_snapshot->selected_channel, "qqbot");
    const bool ai = selected && _snapshot->send_available;
    label(_root, selected ? _snapshot->selected_name : "未选择会话", 0, 48, _width, &hosino_chat_font_16, kMuted);
    button(_root, "AI·设备：不自动投递到渠道", 0, 96, _width, 48, Action::ChooseDeviceAI, 0, ai, _sendMode == SendMode::DeviceAI);
    button(_root, "AI·QQ：让 AI 回复到 QQ", 0, 154, _width, 48, Action::ChooseChannelAI, 0, qq && ai, _sendMode == SendMode::ChannelAI);
    button(_root, qq && _snapshot->qq_send_available ? "直发QQ：直接发送这段文字" : "直发QQ：当前未启用",
           0, 212, _width, 48, Action::ChooseDirectQQ, 0,
           qq && _snapshot->qq_send_available, _sendMode == SendMode::DirectQQ);
    label(_root, "AI·设备不自动投递到渠道，但不会限制模型工具。\nAI·QQ和直发QQ发送前都需要确认。",
          0, 276, _width, &hosino_chat_font_16, kMuted);
    if (_snapshot && _snapshot->send_uncertain)
        button(_root, "核对上次发送结果", 0, _height - 40, _width, 40, Action::ReviewSend, 0, true, true);
    else _status = label(_root, "", 0, _height - 36, _width, &hosino_chat_font_16, kMuted);
}

void HosinoConsole::renderSendConfirmation()
{
    button(_root, "返回", 0, 0, 64, 36, Action::Back);
    label(_root, _sendMode == SendMode::DirectQQ ? "确认直发 QQ" : "确认让 AI 回复 QQ",
          78, 8, _width - 80, &hosino_chat_font_16);
    const bool same = _snapshot && _snapshot->authed && _snapshot->selected &&
        !strcmp(_snapshot->selected_key, _confirmSession) && !strcmp(_snapshot->selected_channel, "qqbot");
    char target[160]; snprintf(target, sizeof(target), "目标：%s · QQ", same ? _snapshot->selected_name : "会话已改变");
    label(_root, target, 0, 48, _width, &hosino_chat_font_16);
    _status = label(_root, "", 0, 90, _width, &hosino_chat_font_16, kMuted);
    lv_label_set_long_mode(_status, LV_LABEL_LONG_MODE_DOTS); lv_obj_set_height(_status, 18);
    detailCard(scrollList(114, 62), "发送预览", _confirmText);
    const bool allowed = same && !_snapshot->send_uncertain &&
        (_sendMode == SendMode::DirectQQ ? _snapshot->qq_send_available : _snapshot->send_available);
    button(_root, "确认发送到 QQ", 0, _height - 48, _width, 48, Action::ConfirmSend, 0, allowed, true);
}

void HosinoConsole::renderSendReview()
{
    button(_root, "返回", 0, 0, 64, 36, Action::Back);
    label(_root, "核对发送结果", 78, 8, _width - 80, &hosino_chat_font_16);
    const bool same = _snapshot && _snapshot->authed && _snapshot->selected &&
        !strcmp(_snapshot->selected_key, _confirmSession);
    const bool hasResult = same && !strcmp(_snapshot->selected_key, _snapshot->send_result_key);
    auto *list = scrollList(46, 108);
    detailCard(list, same ? _snapshot->selected_name : "会话已改变",
        hasResult && _snapshot->send_status[0] ? _snapshot->send_status : "上次发送未获成功确认，草稿已保留。");
    if (hasResult && _snapshot->send_http_status) {
        char code[64]; snprintf(code, sizeof(code), "HTTP %d · %s", _snapshot->send_http_status,
                              _snapshot->send_error_code);
        label(list, code, 0, 0, _width - 8, &hosino_chat_font_16, kMuted);
    }
    detailCard(list, "先核对，再恢复", "请先查看 QQ 或会话历史，确认上次是否送达。恢复只解除发送限制，不会发送或重试草稿；编辑、语音和返回仍可使用。");
    button(_root, "返回查看会话历史", 0, _height - 98, _width, 42, Action::Refresh, 0, same);
    button(_root, "已核对，恢复发送", 0, _height - 48, _width, 48, Action::ResolveSend, 0,
           canResolveSend(), true);
}

void HosinoConsole::renderPairing()
{
    button(_root, "取消", 0, 0, 64, 36, Action::PairCancel);
    label(_root, "设备配对", 82, 8, _width - 84, &hosino_chat_font_16);
    label(_root, "用电脑或手机打开控制台网页，批准这台设备。", 0, 50, _width, &hosino_chat_font_16, kMuted);
    const bool waiting = _snapshot && _snapshot->pairing_state == hosino_console::PairState::Waiting;
    auto *code = label(_root, waiting && _snapshot->user_code[0] ? _snapshot->user_code : "---- ----",
                       0, 102, _width, &lv_font_montserrat_40);
    lv_obj_set_style_text_align(code, LV_TEXT_ALIGN_CENTER, 0);
    label(_root, "console.example.com/pair.html\n网页登录后输入上方短码", 0, 160, _width, &hosino_chat_font_16);
    _pairCountdown = label(_root, "", 0, 214, _width, &hosino_chat_font_16, kMuted);
    _status = label(_root, "", 0, 246, _width, &hosino_chat_font_16, kMuted);
    lv_obj_set_height(_status, 76);
    button(_root, "重新获取配对码", 0, _height - 48, _width, 48, Action::PairStart, 0, true, true);
}

void HosinoConsole::renderDeviceIdentity(bool confirm)
{
    button(_root, "返回", 0, 0, 64, 36, Action::Back);
    label(_root, confirm ? "解除本机授权" : "设备身份", 82, 8, _width - 84, &hosino_chat_font_16);
    auto *list = scrollList(48, 62);
    const bool saved = _snapshot && _snapshot->device_saved;
    detailCard(list, saved && _snapshot->device_label[0] ? _snapshot->device_label : "这台设备",
               saved && _snapshot->device_id[0] ? _snapshot->device_id : "未保存设备身份");
    if (confirm) {
        detailCard(list, "确认仅清除本机", "将删除这台设备保存的授权凭证，需要重新配对才能使用设备授权。服务器上的设备记录不会在此吊销；需要吊销时请到网页登录后操作。");
        button(_root, "确认解除本机授权", 0, _height - 48, _width, 48, Action::ConfirmForgetDevice, 0, true, true);
    } else {
        detailCard(list, "授权状态", saved ? (_snapshot->device_authenticated ?
                   "正在使用设备授权。凭证自动保存在本机，不需要记住密码。" :
                   "本机保存了设备凭证，当前未以此身份连接。") : "本机没有设备凭证。");
        button(_root, "解除本机授权…", 0, _height - 48, _width, 48, Action::ForgetDevice, 0, saved);
    }
}

void HosinoConsole::renderEditor()
{
    if (_edit == EditKind::Password) { renderPasswordEditor(); return; }
    constexpr int headerHeight = 38;
    const bool message = _edit == EditKind::Message;
    const bool sessionSearch = _edit == EditKind::SessionSearch;
    const bool chatSearch = _edit == EditKind::ChatSearch;
    const bool sessionName = _edit == EditKind::SessionName;
    const bool alias = _edit == EditKind::SessionAlias;
    button(_root, "返回", 0, 0, 68, headerHeight, Action::Back);
    if (message) {
        auto *mode = button(_root, _sendMode == SendMode::DeviceAI ? "AI·设备" : _sendMode == SendMode::ChannelAI ? "AI·QQ" : "直发QQ",
                            74, 0, _width - 162, headerHeight, Action::SendOptions);
        lv_obj_set_style_text_color(lv_obj_get_child(mode, 0), lv_color_hex(0xbfdef0), 0);
        _status = label(_root, _snapshot->selected_name, 2, headerHeight + 2, _width - 4, &hosino_chat_font_16, kMuted);
    } else if (sessionName) {
        auto *model = button(_root, _newSessionModelName[0] ? _newSessionModelName : "选择模型（默认）",
                             74, 0, _width - 162, headerHeight, Action::PickModel);
        lv_label_set_long_mode(lv_obj_get_child(model, 0), LV_LABEL_LONG_MODE_DOTS);
        _status = label(_root, "新建会话 · 名称可留空", 2, headerHeight + 2,
                        _width - 4, &hosino_chat_font_16, kMuted);
    } else {
        label(_root, sessionSearch ? "搜索会话" : chatSearch ? "搜索消息" : alias ? "修改名称" : "搜索记忆", 76, 9,
              _width - 162, &hosino_chat_font_16);
        _status = label(_root, alias ? "留空恢复原名称" : "", 2, headerHeight + 2,
                        _width - 4, &hosino_chat_font_16, kMuted);
    }
    lv_label_set_long_mode(_status, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_height(_status, 18);
    button(_root, message ? "发送" : sessionName ? "创建" : alias ? "下一步" : "搜索",
           _width - 80, 0, 80, headerHeight, Action::EditAccept, 0, true, true);
    _textarea = lv_textarea_create(_root);
    if (chatSearch) lv_textarea_set_one_line(_textarea, true);
    lv_obj_set_pos(_textarea, 0, 60); lv_obj_set_size(_textarea, _width, 72);
    lv_obj_set_style_text_font(_textarea, &hosino_chat_font_16, 0);
    lv_obj_set_style_text_font(_textarea, &hosino_chat_font_16, LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_style_text_color(_textarea, lv_color_hex(0xffffff), 0);
    lv_obj_set_style_bg_color(_textarea, lv_color_hex(kSurface), 0);
    lv_obj_set_style_border_color(_textarea, lv_color_hex(kAccent), 0);
    lv_obj_set_style_pad_all(_textarea, 8, 0);
    lv_textarea_set_max_length(_textarea, sessionName ? 32 : sessionSearch ? hosino_console::kSessionQuerySize - 1 :
                              chatSearch ? hosino_console::kChatSearchQuerySize - 1 :
                              message ? hosino_console::kCommandTextSize - 1 : alias ? 40 : 120);
    lv_textarea_set_placeholder_text(_textarea, sessionName || alias ? "会话名称" : sessionSearch ? "会话名或渠道" :
                                     message ? "输入消息" : "输入关键词");
    lv_textarea_set_text(_textarea, sessionName ? _newSessionName : sessionSearch ? _snapshot->session_query :
                         chatSearch ? _activeChatQuery : alias ? _snapshot->selected_name : message ? _draft : _query);
    const int modeWidth = (_width - 12) / 3;
    button(_root, "全键拼音", 0, 138, modeWidth, 36, Action::Chinese);
    button(_root, "英文", modeWidth + 6, 138, modeWidth, 36, Action::English);
    button(_root, "数字", (modeWidth + 6) * 2, 138, modeWidth, 36, Action::Number);
    createKeyboard(_nextInputMode);
}

void HosinoConsole::renderPasswordEditor()
{
    const auto &keyFont=hosino_font_20;
    button(_root, "返回", 0, 0, 84, 40, Action::Back);
    _status = label(_root, "登录星野", 96, 8, _width - 210, &hosino_chat_font_16);
    lv_obj_set_height(_status, 32);
    button(_root, "登录", _width - 104, 0, 104, 40, Action::EditAccept, 0, true, true);
    _textarea = lv_textarea_create(_root);
    lv_textarea_set_one_line(_textarea, true);
    lv_obj_set_pos(_textarea, 0, 46);
    lv_obj_set_size(_textarea, _width - 96, 48);
    lv_obj_set_style_pad_all(_textarea, 8, 0);
    lv_obj_set_style_text_font(_textarea, &hosino_chat_font_16, 0);
    lv_obj_set_style_text_font(_textarea, &hosino_chat_font_16, LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_style_text_color(_textarea, lv_color_hex(0xffffff), 0);
    lv_obj_set_style_bg_color(_textarea, lv_color_hex(kSurface), 0);
    lv_obj_set_style_border_color(_textarea, lv_color_hex(kAccent), 0);
    lv_textarea_set_max_length(_textarea, 256);
    lv_textarea_set_password_mode(_textarea, true);
    lv_textarea_set_password_show_time(_textarea, 0);
    lv_textarea_set_placeholder_text(_textarea, "请输入密码");
    _passwordVisible = false;
    _passwordReveal = button(_root, "显示", _width - 88, 46, 88, 48, Action::PasswordVisibility);
    _passwordInfo = label(_root, "", 0, 98, _width, &hosino_chat_font_16, kMuted);
    lv_obj_set_height(_passwordInfo, 20);
    _keyboard = lv_keyboard_create(_root);
    // Only our handler inserts characters; the stock handler would insert control labels too.
    lv_obj_remove_event_cb(_keyboard, lv_keyboard_def_event_cb);
    lv_obj_set_align(_keyboard, LV_ALIGN_TOP_LEFT);
    lv_obj_set_pos(_keyboard, 0, 120);
    lv_obj_set_size(_keyboard, _width, std::max(1, _height - 120));
    lv_obj_set_style_pad_all(_keyboard, 0, 0);
    lv_obj_set_style_pad_gap(_keyboard, 4, 0);
    lv_obj_set_style_border_width(_keyboard, 0, 0);
    lv_obj_set_style_bg_color(_keyboard, lv_color_hex(kBackground), 0);
    lv_obj_set_style_text_font(_keyboard, &keyFont, LV_PART_ITEMS);
    lv_obj_set_style_text_color(_keyboard, lv_color_hex(0xffffff), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(_keyboard, lv_color_hex(kSurface), LV_PART_ITEMS);
    lv_keyboard_set_textarea(_keyboard, _textarea);
    updatePasswordKeyboard();
    lv_obj_add_event_cb(_keyboard, keyboardCallback, LV_EVENT_ALL, this);
}

void HosinoConsole::updatePasswordKeyboard()
{
    const char *page = kPasswordPages[_passwordPage];
    const size_t count = strlen(page);
    unsigned mapIndex = 0;
    for (unsigned i = 0; i < 18; ++i) {
        _passwordKeys[i][0] = i < count ? page[i] : ' ';
        _passwordKeys[i][1] = 0;
        _passwordMap[mapIndex++] = _passwordKeys[i];
        if (i % 6 == 5) _passwordMap[mapIndex++] = "\n";
    }
    for (const char *key : {"Aa", "123", "符号", "空格", "翻页", LV_SYMBOL_BACKSPACE})
        _passwordMap[mapIndex++] = key;
    _passwordMap[mapIndex] = "";
    for (unsigned i = 0; i < 24; ++i) {
        _passwordControls[i] = static_cast<lv_buttonmatrix_ctrl_t>(LV_BUTTONMATRIX_CTRL_WIDTH_1 |
            LV_BUTTONMATRIX_CTRL_NO_REPEAT | LV_BUTTONMATRIX_CTRL_CLICK_TRIG |
            (i < 18 && i >= count ? LV_BUTTONMATRIX_CTRL_DISABLED : 0));
    }
    lv_keyboard_set_map(_keyboard, LV_KEYBOARD_MODE_USER_1, _passwordMap, _passwordControls);
    lv_keyboard_set_mode(_keyboard, LV_KEYBOARD_MODE_USER_1);
    lv_label_set_text(_passwordInfo, kPasswordPageNames[_passwordPage]);
    _inputPending = false;
}

void HosinoConsole::onPasswordKey(unsigned index)
{
    if (_viewPending || _inputPending || !_textarea) return;
    if (index < 18) {
        const char *page = kPasswordPages[_passwordPage];
        if (index < strlen(page)) {
            const char character[2] = {page[index], 0};
            lv_textarea_add_text(_textarea, character);
        }
        return;
    }
    switch (index) {
    case 18: _passwordPage = _passwordPage < 2 ? _passwordPage + 2 : _passwordPage < 4 ? _passwordPage - 2 : 0; break;
    case 19: _passwordPage = 4; break;
    case 20: _passwordPage = 5; break;
    case 21: lv_textarea_add_text(_textarea, " "); return;
    case 22: _passwordPage = _passwordPage < 4 ? _passwordPage ^ 1u : _passwordPage == 5 ? 6 : _passwordPage == 6 ? 5 : 4; break;
    case 23: lv_textarea_delete_char(_textarea); return;
    default: return;
    }
    // Do not rebuild a button map from inside its VALUE_CHANGED callback.
    _inputPending = true;
}

void HosinoConsole::createKeyboard(InputMode mode)
{
    destroyKeyboard();
    _inputMode = mode;
    _inputPending = false;
    _keyboard = lv_keyboard_create(_root);
    // Keyboard defaults to BOTTOM_MID: set_pos alone would put it below this root.
    lv_obj_set_align(_keyboard, LV_ALIGN_TOP_LEFT);
    const int keyboardY = mode == InputMode::Chinese ? 226 : 180;
    lv_obj_set_pos(_keyboard, 0, keyboardY);
    lv_obj_set_size(_keyboard, _width, std::max(1, _height - keyboardY));
    lv_obj_set_style_pad_all(_keyboard, 0, 0);
    lv_obj_set_style_pad_gap(_keyboard, 3, 0);
    lv_obj_set_style_bg_color(_keyboard, lv_color_hex(kBackground), 0);
    lv_obj_set_style_text_font(_keyboard, &lv_font_montserrat_20, LV_PART_ITEMS);
    lv_obj_set_style_text_color(_keyboard, lv_color_hex(0xffffff), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(_keyboard, lv_color_hex(0x243349), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(_keyboard, lv_color_hex(kAccent),
                              static_cast<lv_style_selector_t>(LV_PART_ITEMS) | LV_STATE_PRESSED);
    lv_keyboard_set_textarea(_keyboard, _textarea);
    lv_keyboard_set_mode(_keyboard, mode == InputMode::Number ? LV_KEYBOARD_MODE_NUMBER : LV_KEYBOARD_MODE_TEXT_LOWER);
    lv_obj_add_event_cb(_keyboard, keyboardCallback, LV_EVENT_ALL, this);
    for (unsigned i = 0; i < _bindingCount; ++i) {
        const auto &binding = _bindings[i];
        if (binding.action != Action::Chinese && binding.action != Action::English && binding.action != Action::Number) continue;
        const bool active = (mode == InputMode::Chinese && binding.action == Action::Chinese) ||
                            (mode == InputMode::English && binding.action == Action::English) ||
                            (mode == InputMode::Number && binding.action == Action::Number);
        lv_obj_set_style_bg_color(binding.object, lv_color_hex(active ? kAccent : kSurface), 0);
    }
#if LV_USE_IME_PINYIN
    if (mode == InputMode::Chinese) {
        // Per-widget map: ten equal-width columns fit all letters without
        // shrinking the top row to squeeze in punctuation and backspace.
        static const char *const pinyinKeys[] = {
            "q", "w", "e", "r", "t", "y", "u", "i", "o", "p", "\n",
            "a", "s", "d", "f", "g", "h", "j", "k", "l", LV_SYMBOL_BACKSPACE, "\n",
            "z", "x", "c", "v", "b", "n", "m", ",", ".", "\n",
            "1#", LV_SYMBOL_LEFT, " ", LV_SYMBOL_RIGHT, LV_SYMBOL_NEW_LINE, "",
        };
        lv_buttonmatrix_set_map(_keyboard, pinyinKeys);
        lv_buttonmatrix_set_button_width(_keyboard, 31, 4); // Space in the bottom row.
        _ime = lv_ime_pinyin_create(_root);
        lv_obj_set_style_text_font(_ime, &hosino_chat_font_16, 0);
        lv_ime_pinyin_set_keyboard(_ime, _keyboard);
        // LVGL's dictionary provides single-character candidates, not phrase prediction.
        lv_ime_pinyin_set_mode(_ime, LV_IME_PINYIN_MODE_K26);
        auto *candidates = lv_ime_pinyin_get_cand_panel(_ime);
        lv_obj_set_align(candidates, LV_ALIGN_TOP_LEFT);
        lv_obj_set_pos(candidates, 0, 180); lv_obj_set_size(candidates, _width, 40);
        lv_obj_set_style_pad_all(candidates, 0, 0);
        lv_obj_set_style_text_font(candidates, &hosino_chat_font_16, 0);
        lv_obj_set_style_text_font(candidates, &hosino_chat_font_16, LV_PART_ITEMS);
        lv_obj_set_style_text_color(candidates, lv_color_hex(0xffffff), LV_PART_ITEMS);
        lv_obj_set_style_bg_color(candidates, lv_color_hex(kAccent), LV_PART_ITEMS);
    }
#else
    if (mode == InputMode::Chinese) setNotice("当前固件未启用拼音输入");
#endif
}

bool HosinoConsole::submit(hosino_console::CommandType type, const char *text, unsigned index,
                           hosino_console::SessionFilter sessionFilter)
{
    using hosino_console::CommandType;
    if (!canNavigate() || !_clientReady || !_client || !_command || !_snapshot) return false;
    if (pendingWrite()) { setNotice("上次操作正在处理，请勿重复提交"); return false; }
    if (!selectionReady() && (type == CommandType::Send || type == CommandType::Abort ||
        type == CommandType::LoadOlderHistory || type == CommandType::SearchChat ||
        type == CommandType::SendQQ || type == CommandType::ResolveUncertain || type == CommandType::TranscribeMic)) {
        setNotice("正在切换到所选会话，请稍候"); return false;
    }
    if (_requestPending && type == _pendingType && type != CommandType::SelectSession && !writes_state(type)) {
        setNotice("正在读取，可先选择会话或编辑消息"); return false;
    }
    if ((type == CommandType::Send || type == CommandType::Abort || type == CommandType::TranscribeMic) && !_snapshot->send_available) {
        setNotice(_snapshot->quiet ? "当前处于静默窗口，请稍后发送" : "当前会话暂不能发送，请检查登录和会话");
        return false;
    }
    if (type == CommandType::SendQQ && !_snapshot->qq_send_available) { setNotice("当前会话未启用 QQ 直发"); return false; }
    if (text && strlen(text) >= sizeof(_command->text)) { setNotice("输入过长，请缩短后重试"); return false; }
    *_command = {};
    _command->type = type;
    _command->deliver = type == CommandType::Send && _sendMode == SendMode::ChannelAI;
    _command->confirm = type == CommandType::SendQQ || type == CommandType::ResolveUncertain || type == CommandType::PairStart || type == CommandType::ForgetDevice;
    if (++_nextRequestId == 0) ++_nextRequestId;
    _command->request_id = _nextRequestId;
    if (text) copy_text(_command->text, sizeof(_command->text), text);
    if (type == CommandType::PairStart) copy_text(_command->text, sizeof(_command->text), "星野桌面助手");
    if (type == CommandType::CreateSession) copy_text(_command->model, sizeof(_command->model), _newSessionModel);
    if (type == CommandType::SelectSession) {
        if (index >= _snapshot->session_count || index >= hosino_console::kSessionCount) return false;
        const auto &session = _snapshot->sessions[index];
        copy_text(_command->session_key, sizeof(_command->session_key), session.key);
        copy_text(_command->label, sizeof(_command->label), session.name);
        copy_text(_command->channel, sizeof(_command->channel), session.channel);
    } else if (type == CommandType::MessageImage) {
        if(!_snapshot->selected || strcmp(_imageSession,_snapshot->selected_key))return false;
        copy_text(_command->session_key,sizeof(_command->session_key),_imageSession);
        _command->offset=index;
    } else if (type == CommandType::RefreshSessions) {
        _command->offset = index;
        _command->session_filter = sessionFilter;
        _command->session_batch_offset = _snapshot->session_batch_offset;
    } else if (type == CommandType::UsageCost) {
        _command->offset = index;
    } else if (type == CommandType::TuneSession) {
        if (!_snapshot->session_tune_available || !_snapshot->selected || !_tuneKey[0] ||
            strcmp(_tuneKey, _snapshot->selected_key)) return false;
        copy_text(_command->session_key, sizeof(_command->session_key), _tuneKey);
        _command->tune_field = _tuneField;
        _command->confirm = true;
    } else if (type == CommandType::Send || type == CommandType::SendQQ || type == CommandType::Abort ||
               type == CommandType::RefreshHistory || type == CommandType::LoadOlderHistory || type == CommandType::SearchChat ||
               type == CommandType::TranscribeMic || type == CommandType::ResolveUncertain) {
        if (!_snapshot->selected) { setNotice("请先选择会话"); return false; }
        copy_text(_command->session_key, sizeof(_command->session_key), _snapshot->selected_key);
    }
    const esp_err_t result = _client->submit(*_command);
    erase_text(reinterpret_cast<char *>(_command), sizeof(*_command));
    if (result != ESP_OK) {
        setNotice(result == ESP_ERR_TIMEOUT ? "请求繁忙，请稍后再试" : "请求未提交，请检查连接状态");
        return false;
    }
    _notice[0] = 0;
    _requestPending = true;
    _pendingType = type;
    _pendingRequestId = _nextRequestId;
    if (type == CommandType::SelectSession)
        copy_text(_selectingKey, sizeof(_selectingKey), _snapshot->sessions[index].key);
    else if (writes_state(type))
        _selectingKey[0] = 0; // A successful POST may supersede an unapplied queued SelectSession.
    if (type == CommandType::Send || type == CommandType::SendQQ) {
        _sentRequestId = _pendingRequestId;
        copy_text(_sentDraft, sizeof(_sentDraft), text);
        copy_text(_sentSession, sizeof(_sentSession), _snapshot->selected_key);
    }
    return true;
}

void HosinoConsole::reviewTune(hosino_console::SessionTuneField field, const char *value)
{
    if (!_snapshot || !_snapshot->session_tune_available || !_snapshot->selected ||
        !_tuneKey[0] || strcmp(_tuneKey, _snapshot->selected_key)) {
        setNotice("会话已变化，请返回核对"); return;
    }
    _tuneField = field;
    copy_text(_tuneValue, sizeof(_tuneValue), value);
    _notice[0] = 0;
    queueView(View::ConfirmTune);
}

void HosinoConsole::onAction(Action action, unsigned index)
{
    using hosino_console::CommandType;
    if (!canNavigate()) return;
    if (_viewPending || actionBlocked(action)) return;
    switch (action) {
    case Action::Image:
        if(_view==View::Image && _imageFailed){requestImage(_imageIndex);break;}
        if(_view==View::Chat && _snapshot && selectionReady() && index<_snapshot->message_count) {
            const auto &msg=_snapshot->messages[index];
            if(!msg.image_count)break;
            _searchReturnScroll=_list?lv_obj_get_scroll_y(_list):0;
            _searchReturnFollow=_list && lv_obj_get_scroll_bottom(_list)<=8 && !_snapshot->history_browsing;
            copy_text(_imageSession,sizeof(_imageSession),_snapshot->selected_key);
            copy_text(_imageTag,sizeof(_imageTag),msg.image_tag);
            _imageCount=msg.image_count;
            requestImage(0);
        }
        break;
    case Action::PreviousImage: if(_imageIndex>0)requestImage(_imageIndex-1);break;
    case Action::NextImage: if(_imageIndex+1<_imageCount)requestImage(_imageIndex+1);break;
    case Action::Chat:
        if (_view != View::Chat) queueView(View::Chat, ViewMotion::Back);
        break;
    case Action::ChatMenu: if (_view != View::ChatMenu) queueView(View::ChatMenu); break;
    case Action::Shortcuts:
        _shortcutBack = _view == View::Manage ? View::Manage : View::ChatMenu;
        queueView(View::Shortcuts);
        break;
    case Action::KeyPick:
        if (_view == View::Shortcuts && index < 3) {
            _editingKey = index;
            _keyNotice[0] = 0;
            queueView(View::KeyPicker);
        }
        break;
    case Action::KeySet:
        if (_view == View::KeyPicker && _editingKey < 3 && index < static_cast<unsigned>(KeyAction::Count)) {
            _keyActions[_editingKey] = static_cast<KeyAction>(index);
            updateShortcutEdits();
            queueView(View::Shortcuts, ViewMotion::Back);
        }
        break;
    case Action::KeyReset:
        if (_view == View::Shortcuts) {
            _keyActions[0] = KeyAction::Menu;
            _keyActions[1] = KeyAction::Back;
            _keyActions[2] = KeyAction::Voice;
            updateShortcutEdits();
        }
        break;
    case Action::KeySave:
        if (_view == View::Shortcuts) saveShortcuts();
        break;
    case Action::Voice: onVoiceRequested(); break;
    case Action::VoiceFinish: onVoiceRequested(); break;
    case Action::VoiceCancel: queueView(View::Chat, ViewMotion::Back); break;
    case Action::SendOptions:
        if (_view == View::Edit && _edit == EditKind::Message) {
            preserveEditor(); wipeEditor(); _notice[0] = 0; queueView(View::SendOptions);
        }
        break;
    case Action::ChooseDeviceAI: case Action::ChooseChannelAI: case Action::ChooseDirectQQ:
        if (_view == View::SendOptions && _snapshot && _snapshot->selected) {
            const bool qq = !strcmp(_snapshot->selected_channel, "qqbot");
            if ((action != Action::ChooseDeviceAI && !qq) ||
                (action == Action::ChooseDirectQQ ? !_snapshot->qq_send_available : !_snapshot->send_available)) {
                setNotice("当前会话不支持这种发送方式"); break;
            }
            _sendMode = action == Action::ChooseDeviceAI ? SendMode::DeviceAI :
                action == Action::ChooseChannelAI ? SendMode::ChannelAI : SendMode::DirectQQ;
            _notice[0] = 0; queueView(View::Edit);
        }
        break;
    case Action::ConfirmSend:
        if (_view == View::ConfirmSend && _snapshot && _snapshot->selected && _confirmText[0] &&
            !_snapshot->send_uncertain && !strcmp(_snapshot->selected_key, _confirmSession) &&
            !strcmp(_snapshot->selected_channel, "qqbot") && _sendMode != SendMode::DeviceAI) {
            if (submit(_sendMode == SendMode::DirectQQ ? CommandType::SendQQ : CommandType::Send, _confirmText)) {
                erase_text(_confirmText, sizeof(_confirmText)); erase_text(_confirmSession, sizeof(_confirmSession));
                queueView(View::Chat);
            }
        } else setNotice("目标会话已改变，请返回重新核对");
        break;
    case Action::ReviewSend:
        if (_snapshot && _snapshot->selected && _snapshot->send_uncertain) {
            preserveEditor(); wipeEditor();
            copy_text(_confirmSession, sizeof(_confirmSession), _snapshot->selected_key);
            _notice[0] = 0; queueView(View::ReviewSend);
        }
        break;
    case Action::ResolveSend:
        if (canResolveSend() && submit(CommandType::ResolveUncertain)) {
            erase_text(_confirmSession, sizeof(_confirmSession));
            setNotice("正在恢复发送权限，不会重发草稿"); queueView(View::Chat);
        }
        break;
    case Action::RememberLogin:
        if (_client && _snapshot && !pendingWrite() && !_snapshot->remember_busy) {
            _client->setRememberLogin(_snapshot->remember_error != ESP_OK ?
                _client->rememberLogin() : !_client->rememberLogin());
        }
        break;
    case Action::Manage:
        if (_view != View::Manage) queueView(View::Manage);
        break;
    case Action::PairStart:
        if (canStartPairing() && submit(CommandType::PairStart)) queueView(View::Pairing);
        break;
    case Action::PairCancel:
        _notice[0] = 0; queueView(View::Chat, ViewMotion::Back); break;
    case Action::DeviceIdentity:
        _deviceBack = _view == View::Manage ? View::Manage : View::ChatMenu;
        queueView(View::DeviceIdentity);
        break;
    case Action::ForgetDevice:
        if (_snapshot && _snapshot->device_saved && !_snapshot->device_credential_busy) {
            copy_text(_confirmDeviceId, sizeof(_confirmDeviceId), _snapshot->device_id);
            _notice[0] = 0; queueView(View::ForgetDevice);
        }
        break;
    case Action::ConfirmForgetDevice:
        if (canForgetDevice() && submit(CommandType::ForgetDevice)) {
            _confirmDeviceId[0] = 0; erase_text(_draft, sizeof(_draft));
            queueView(View::Chat);
        }
        break;
    case Action::Login: cancelPairingUi(); showEditor(EditKind::Password); break;
    case Action::Logout:
        if (submit(CommandType::Logout)) { erase_text(_draft, sizeof(_draft)); erase_text(_query, sizeof(_query)); queueView(View::Chat); }
        break;
    case Action::Sessions:
        if (_snapshot && _snapshot->authed) {
            if (_view == View::Sessions) break;
            _sessionsBack = _view == View::SessionAdmin ? View::SessionAdmin : _view == View::Manage ? View::Manage : View::Chat;
            if (!_snapshot->sessions_available) submit(CommandType::RefreshSessions);
            queueView(View::Sessions);
        }
        break;
    case Action::SessionSearch:
        if (_view == View::Sessions && _snapshot && _snapshot->authed) showEditor(EditKind::SessionSearch);
        break;
    case Action::SessionFilter:
        if (_view == View::Sessions && _snapshot && index <= static_cast<unsigned>(hosino_console::SessionFilter::Active)) {
            const auto filter = static_cast<hosino_console::SessionFilter>(index);
            if (filter != _snapshot->session_filter) {
                const uint32_t offset = filter == hosino_console::SessionFilter::All && !_snapshot->session_query[0] ?
                    _snapshot->session_batch_offset : 0;
                if (submit(CommandType::RefreshSessions, _snapshot->session_query, offset, filter)) queueView(View::Sessions);
            }
        }
        break;
    case Action::CreateSession:
        if (_snapshot && _snapshot->authed) {
            _sessionNameBack = _view;
            _newSessionName[0] = _newSessionModel[0] = _newSessionModelName[0] = 0;
            showEditor(EditKind::SessionName);
        }
        break;
    case Action::SelectSession:
        if (submit(CommandType::SelectSession, nullptr, index)) {
            _sendMode = SendMode::DeviceAI; erase_text(_draft, sizeof(_draft)); queueView(View::Chat);
        }
        break;
    case Action::Prev:
        if (_snapshot && _snapshot->session_offset > 0 &&
            submit(CommandType::RefreshSessions, _snapshot->session_query,
                   _snapshot->session_offset >= hosino_console::kSessionCount ? _snapshot->session_offset - hosino_console::kSessionCount : 0,
                   _snapshot->session_filter)) queueView(View::Sessions);
        break;
    case Action::Next:
        if (_snapshot && _snapshot->sessions_have_more &&
            submit(CommandType::RefreshSessions, _snapshot->session_query, _snapshot->session_offset + hosino_console::kSessionCount,
                   _snapshot->session_filter)) queueView(View::Sessions);
        break;
    case Action::Compose:
        if (_snapshot && selectionReady() && _snapshot->selected && _snapshot->send_available &&
            !actionBlocked(Action::Compose)) showEditor(EditKind::Message);
        break;
    case Action::Abort:
        if (submit(CommandType::Abort) && (_view == View::ChatMenu || _view == View::ReviewSend)) queueView(View::Chat);
        break;
    case Action::SessionAdmin: queueView(View::SessionAdmin); break;
    case Action::SessionProperties:
        if (_snapshot && _snapshot->selected && selectionReady()) queueView(View::SessionProperties);
        break;
    case Action::RenameSession:
        if (_view == View::SessionProperties && _snapshot && _snapshot->selected && _snapshot->session_tune_available) {
            copy_text(_tuneKey, sizeof(_tuneKey), _snapshot->selected_key);
            showEditor(EditKind::SessionAlias);
        }
        break;
    case Action::PickModel:
        if (!_snapshot) break;
        if (_view == View::Edit && _edit == EditKind::SessionName && _textarea) {
            const char *name = lv_textarea_get_text(_textarea);
            if (strlen(name) >= sizeof(_newSessionName)) { setNotice("名称过长，请缩短后再选模型"); break; }
            copy_text(_newSessionName, sizeof(_newSessionName), name);
            _modelForNewSession = true;
        } else if (_view == View::SessionProperties && _snapshot->selected && _snapshot->session_tune_available &&
                   !_snapshot->selected_active && !_snapshot->selected_model_locked) {
            _modelForNewSession = false;
            copy_text(_tuneKey, sizeof(_tuneKey), _snapshot->selected_key);
        } else break;
        if (!_snapshot->models_available) submit(CommandType::Models);
        queueView(View::SessionModels);
        break;
    case Action::ChooseModel:
        if (_view != View::SessionModels || !_snapshot) break;
        if (_modelForNewSession && index == hosino_console::kModelCount) {
            _newSessionModel[0] = _newSessionModelName[0] = 0;
            queueView(View::Edit);
        } else if (index < _snapshot->model_count && index < hosino_console::kModelCount) {
            const auto &model = _snapshot->models[index];
            if (!model.id[0] || !strcmp(model.availability, "unavailable")) break;
            char ref[sizeof(_newSessionModel)];
            snprintf(ref, sizeof(ref), "%s%s%s", model.provider, model.provider[0] ? "/" : "", model.id);
            if (_modelForNewSession) {
                copy_text(_newSessionModel, sizeof(_newSessionModel), ref);
                copy_text(_newSessionModelName, sizeof(_newSessionModelName), model.name[0] ? model.name : model.id);
                queueView(View::Edit);
            } else reviewTune(hosino_console::SessionTuneField::Model, ref);
        }
        break;
    case Action::PickThinking:
        if (_view == View::SessionProperties && _snapshot && _snapshot->selected && _snapshot->session_tune_available &&
            !_snapshot->selected_active && _snapshot->selected_thinking_options) {
            copy_text(_tuneKey, sizeof(_tuneKey), _snapshot->selected_key);
            queueView(View::SessionThinking);
        }
        break;
    case Action::ChooseThinking:
        if (_view == View::SessionThinking && _snapshot &&
            index < sizeof(kThinkingCaptions) / sizeof(kThinkingCaptions[0]) &&
            (_snapshot->selected_thinking_options & (1U << index)))
            reviewTune(hosino_console::SessionTuneField::Thinking, hosino_console::kThinkingLevels[index]);
        break;
    case Action::ConfirmTune:
        if (_view == View::ConfirmTune && submit(CommandType::TuneSession, _tuneValue)) {
            _tuneKey[0] = _tuneValue[0] = 0;
            queueView(View::SessionProperties);
        }
        break;
    case Action::Overview: submit(CommandType::Overview); queueView(View::Overview); break;
    case Action::Features:
        if (_snapshot && _snapshot->authed) {
            submit(CommandType::RefreshStatus);
            queueView(View::FeatureStatus);
        }
        break;
    case Action::Channels:
        if (_snapshot && _snapshot->authed && _snapshot->is_owner && !_snapshot->device_authenticated && submit(CommandType::ChannelStatus))
            queueView(View::Channels);
        break;
    case Action::SessionGroups:
        if (_snapshot && _snapshot->authed && _snapshot->is_owner && !_snapshot->device_authenticated && submit(CommandType::SessionGroups))
            queueView(View::SessionGroups);
        break;
    case Action::Cron: submit(CommandType::CronStatus); queueView(View::Cron); break;
    case Action::CronList:
        if (_snapshot && _snapshot->is_owner && !_snapshot->device_authenticated) {
            submit(CommandType::CronList);
            queueView(View::CronList);
        }
        break;
    case Action::CronRuns:
        if (_view == View::CronList && _snapshot && _snapshot->authed && _snapshot->is_owner &&
            !_snapshot->device_authenticated && index < _snapshot->cron_item_count && index < hosino_console::kCronItemCount) {
            const auto &job = _snapshot->cron_items[index];
            if (job.id[0] && submit(CommandType::CronRuns, job.id)) {
                copy_text(_cronRunsId, sizeof(_cronRunsId), job.id);
                copy_text(_cronRunsName, sizeof(_cronRunsName), job.name);
                queueView(View::CronRuns);
            }
        }
        break;
    case Action::Asr: submit(CommandType::AsrStatus); queueView(View::Asr); break;
    case Action::Models: submit(CommandType::Models); queueView(View::Models); break;
    case Action::Usage: submit(CommandType::Usage); queueView(View::Usage); break;
    case Action::UsageCost:
        submit(CommandType::UsageCost, nullptr, _costDays);
        queueView(View::UsageCost);
        break;
    case Action::OlderHistory:
        if (_view == View::Chat && _snapshot && _snapshot->authed && _snapshot->selected &&
            _snapshot->history_next_before[0])
            submit(CommandType::LoadOlderHistory, _snapshot->history_next_before);
        break;
    case Action::LatestHistory:
        if (_view == View::Chat && _snapshot && _snapshot->selected) submit(CommandType::RefreshHistory);
        break;
    case Action::ChatSearch:
        if (!_snapshot || !_snapshot->authed || !_snapshot->selected || !_snapshot->is_owner ||
            _snapshot->device_authenticated || !selectionReady()) break;
        if (_view == View::Chat) {
            if (strcmp(_chatSearchKey, _snapshot->selected_key)) _activeChatQuery[0] = 0;
            copy_text(_chatSearchKey, sizeof(_chatSearchKey), _snapshot->selected_key);
            _searchReturnScroll = _list ? lv_obj_get_scroll_y(_list) : 0;
            _searchReturnFollow = _list && !_snapshot->history_browsing && lv_obj_get_scroll_bottom(_list) <= 8;
        } else if (_view != View::ChatSearchResults) break;
        _searchEditorBack = _view;
        showEditor(EditKind::ChatSearch);
        break;
    case Action::OpenChatMatch:
        if (_view == View::ChatSearchResults && _snapshot && _snapshot->chat_search_available &&
            !strcmp(_chatSearchKey, _snapshot->selected_key) && !strcmp(_activeChatQuery, _snapshot->chat_search_query) &&
            index < _snapshot->chat_match_count && index < hosino_console::kChatMatchCount) {
            _searchResultsScroll = _list ? lv_obj_get_scroll_y(_list) : 0;
            _chatMatch = index;
            queueView(View::ChatSearchPreview);
        }
        break;
    case Action::QuoteChatMatch:
        if (_view == View::ChatSearchPreview && _snapshot && _snapshot->send_available && selectionReady() &&
            _snapshot->chat_search_available && !strcmp(_chatSearchKey, _snapshot->selected_key) &&
            !strcmp(_activeChatQuery, _snapshot->chat_search_query) && index == _chatMatch &&
            index < _snapshot->chat_match_count && index < hosino_console::kChatMatchCount) {
            const char *snippet = _snapshot->chat_matches[index].text;
            const size_t old = strlen(_draft), length = strlen(snippet);
            size_t prefixes = 2;
            for (size_t i = 0; i < length; ++i) if (snippet[i] == '\n') prefixes += 2;
            if (!length || old + length + prefixes + (old ? 2 : 0) + 2 >= sizeof(_draft)) {
                setNotice("草稿空间不足，请先缩短原草稿"); break;
            }
            char *out = _draft + old;
            if (old) { *out++ = '\n'; *out++ = '\n'; }
            *out++ = '>'; *out++ = ' ';
            for (size_t i = 0; i < length; ++i) {
                *out++ = snippet[i];
                if (snippet[i] == '\n') { *out++ = '>'; *out++ = ' '; }
            }
            *out++ = '\n'; *out++ = '\n'; *out = 0;
            showEditor(EditKind::Message);
        }
        break;
    case Action::CostRange:
        if (_view == View::UsageCost && (index == 7 || index == 30 || index == 90) &&
            submit(CommandType::UsageCost, nullptr, index)) {
            _costDays = index;
            queueView(View::UsageCost);
        }
        break;
    case Action::Memory: queueView(View::Memory); break;
    case Action::Search: showEditor(EditKind::Memory); break;
    case Action::Refresh:
        if (_view == View::Chat || _view == View::ChatMenu || _view == View::ReviewSend) {
            if (submit(CommandType::RefreshHistory) && (_view == View::ChatMenu || _view == View::ReviewSend)) queueView(View::Chat);
        }
        else if ((_view == View::Sessions || _view == View::SessionProperties) && _snapshot)
            submit(CommandType::RefreshSessions, _snapshot->session_query, _snapshot->session_offset, _snapshot->session_filter);
        else if (_view == View::SessionAdmin && _snapshot && _snapshot->selected) submit(CommandType::RefreshHistory);
        else if (_view == View::Overview) submit(CommandType::Overview);
        else if (_view == View::Channels) submit(CommandType::ChannelStatus);
        else if (_view == View::SessionGroups) submit(CommandType::SessionGroups);
        else if (_view == View::Cron) submit(CommandType::CronStatus);
        else if (_view == View::CronList) submit(CommandType::CronList);
        else if (_view == View::CronRuns && _cronRunsId[0]) submit(CommandType::CronRuns, _cronRunsId);
        else if (_view == View::FeatureStatus) submit(CommandType::RefreshStatus);
        else if (_view == View::Asr) submit(CommandType::AsrStatus);
        else if (_view == View::Models || _view == View::SessionModels) submit(CommandType::Models);
        else if (_view == View::Usage) submit(CommandType::Usage);
        else if (_view == View::UsageCost) submit(CommandType::UsageCost, nullptr, _costDays);
        else submit(CommandType::RefreshStatus);
        break;
    case Action::Back: back(); break;
    case Action::PasswordVisibility:
        if (_view == View::Edit && _edit == EditKind::Password && _textarea && _passwordReveal) {
            _passwordVisible = !_passwordVisible;
            lv_textarea_set_password_mode(_textarea, !_passwordVisible);
            lv_label_set_text(lv_obj_get_child(_passwordReveal, 0), _passwordVisible ? "隐藏" : "显示");
        }
        break;
    case Action::Chinese: case Action::English: case Action::Number:
        if (_view == View::Edit) {
            _nextInputMode = action == Action::Chinese ? InputMode::Chinese : action == Action::English ? InputMode::English : InputMode::Number;
            _inputPending = true;
        }
        break;
    case Action::EditAccept:
        if (_view != View::Edit || !_textarea) break;
        {
            const char *text = lv_textarea_get_text(_textarea);
            if (!text) break;
            if (_edit == EditKind::ChatSearch) {
                if (!_snapshot || strcmp(_chatSearchKey, _snapshot->selected_key)) { setNotice("会话已切换，请返回重试"); break; }
                const char *first = text + strspn(text, " ");
                size_t length = strlen(first);
                while (length && first[length - 1] == ' ') --length;
                if (!length || length >= sizeof(_activeChatQuery)) { setNotice("请输入简短的关键词"); break; }
                char query[sizeof(_activeChatQuery)];
                memcpy(query, first, length);
                query[length] = 0;
                if (submit(CommandType::SearchChat, query)) {
                    copy_text(_activeChatQuery, sizeof(_activeChatQuery), query);
                    _searchResultsScroll = 0;
                    wipeEditor();
                    queueView(View::ChatSearchResults);
                }
                break;
            }
            if (_edit == EditKind::SessionAlias) {
                if (strlen(text) >= sizeof(_snapshot->selected_name)) { setNotice("名称过长，请缩短后保存"); break; }
                if (!_snapshot || strcmp(_editSession, _snapshot->selected_key)) { setNotice("会话已变化，请返回核对"); break; }
                reviewTune(hosino_console::SessionTuneField::Label, text);
                break;
            }
            if (_edit == EditKind::SessionName && _snapshot) {
                if (strlen(text) >= sizeof(_snapshot->selected_name)) {
                    setNotice("名称过长，请缩短后创建"); break;
                }
                if (submit(CommandType::CreateSession, text)) {
                    _sendMode = SendMode::DeviceAI;
                    erase_text(_draft, sizeof(_draft));
                    wipeEditor();
                    queueView(View::Chat);
                }
                break;
            }
            if (_edit == EditKind::SessionSearch && _snapshot) {
                if (strlen(text) >= hosino_console::kSessionQuerySize) {
                    setNotice("关键词过长，请缩短后搜索"); break;
                }
                const auto filter = _snapshot->session_filter;
                const uint32_t offset = filter == hosino_console::SessionFilter::All && !text[0] ? _snapshot->session_batch_offset : 0;
                if (submit(CommandType::RefreshSessions, text, offset, filter)) { wipeEditor(); queueView(View::Sessions); }
                break;
            }
            if (!text || !text[0]) { setNotice("请先输入内容"); break; }
            if (_edit == EditKind::Message && _snapshot->send_uncertain) {
                preserveEditor(); wipeEditor();
                copy_text(_confirmSession, sizeof(_confirmSession), _snapshot->selected_key);
                _notice[0] = 0; queueView(View::ReviewSend); break;
            }
            if (_edit == EditKind::Message && (!_snapshot->selected ||
                (_sendMode == SendMode::DirectQQ ? !_snapshot->qq_send_available : !_snapshot->send_available) ||
                strcmp(_editSession, _snapshot->selected_key) || _snapshot->send_uncertain)) {
                setNotice("会话状态已改变，请返回核对后再发送"); break;
            }
            if (_edit == EditKind::Message) copy_text(_draft, sizeof(_draft), text);
            if (_edit == EditKind::Memory) copy_text(_query, sizeof(_query), text);
            if (_edit == EditKind::Message && _sendMode != SendMode::DeviceAI) {
                if (strcmp(_snapshot->selected_channel, "qqbot")) { setNotice("这不是 QQ 会话，请改为 AI·设备"); break; }
                copy_text(_confirmText, sizeof(_confirmText), text);
                copy_text(_confirmSession, sizeof(_confirmSession), _snapshot->selected_key);
                _notice[0] = 0; wipeEditor(); queueView(View::ConfirmSend); break;
            }
            if (submit(_edit == EditKind::Password ? CommandType::Login : _edit == EditKind::Memory ? CommandType::SearchMemory : CommandType::Send, text)) {
                wipeEditor();
                // Keep a recoverable draft until this request's validated
                // server acceptance arrives; a queue acknowledgment is not it.
                queueView(_edit == EditKind::Memory ? View::Memory : View::Chat);
            }
        }
        break;
    }
}

void HosinoConsole::update()
{
    if (!canNavigate()) return;
    // Keep the visible row's index and its snapshot/key together until release.
    // Freezing only the redraw would still let a pressed old row select a new key.
    if (touch_down()) return;
    if (_view == View::Chat && !_viewPending && _list && lv_obj_is_scrolling(_list)) return;
    if (!_clientReady && static_cast<int32_t>(lv_tick_get() - _nextClientAttempt) >= 0) {
        _nextClientAttempt = lv_tick_get() + 1000;
        if (ensureClient()) { _client->setForeground(true); _renderPending = true; }
    }
    if (_clientReady && _client && _snapshot && _client->copySnapshot(*_snapshot)) {
        if (_selectingKey[0] && selectionReady()) _selectingKey[0] = 0;
        acceptSentDraft();
        if (_requestPending && _snapshot->completed_request_id == _pendingRequestId) {
            _requestPending = false;
            if (_pendingType == hosino_console::CommandType::SelectSession) _selectingKey[0] = 0;
            if (_pendingType == hosino_console::CommandType::ResolveUncertain)
                setNotice(_snapshot->completed_request_error == ESP_OK ?
                    "已恢复发送，草稿保留；没有自动重发" : "恢复未完成，请核对会话后再试");
            if (_pendingType == hosino_console::CommandType::TuneSession && _snapshot->completed_request_error == ESP_OK)
                setNotice("会话属性已保存");
            if (_snapshot->completed_request_error != ESP_OK && !_notice[0]) {
                const bool send = _pendingType == hosino_console::CommandType::Send ||
                    _pendingType == hosino_console::CommandType::SendQQ;
                setNotice(send ? (!strcmp(_snapshot->selected_key, _snapshot->send_result_key) && _snapshot->send_status[0] ? _snapshot->send_status :
                    "发送未成功确认，草稿已保留，请核对结果") :
                    _snapshot->completed_request_status[0] ? _snapshot->completed_request_status :
                    _pendingType == hosino_console::CommandType::Login ? "登录未完成，可重试或上滑返回" : "操作未完成，可返回或重新选择");
                _noticeIsLogin = _pendingType == hosino_console::CommandType::Login;
            }
            if ((_pendingType == hosino_console::CommandType::Send || _pendingType == hosino_console::CommandType::SendQQ) &&
                _sentRequestId == _pendingRequestId) {
                // Definite rejection or an uncertain result keeps _draft.
                _sentRequestId = 0;
                erase_text(_sentDraft, sizeof(_sentDraft)); erase_text(_sentSession, sizeof(_sentSession));
            }
        }
        if (_authedBefore && !_snapshot->authed) {
            if (_view == View::Edit && _edit != EditKind::Password) { wipeEditor(); queueView(View::Chat, ViewMotion::None); }
            erase_text(_draft, sizeof(_draft));
            erase_text(_activeChatQuery, sizeof(_activeChatQuery));
            erase_text(_chatSearchKey, sizeof(_chatSearchKey));
        }
        if (!_authedBefore && _snapshot->authed && _noticeIsLogin) {
            _notice[0] = 0; _noticeIsLogin = false;
        }
        _authedBefore = _snapshot->authed;
        if (_view == View::Pairing && !_viewPending && _snapshot->authed &&
            _snapshot->device_authenticated && _snapshot->pairing_state == hosino_console::PairState::Ready) {
            _notice[0] = 0; queueView(View::Chat, ViewMotion::None);
        }
        if (_voiceAwaiting && _snapshot->voice_state == hosino_console::VoiceState::Ready &&
            _snapshot->voice_result_revision != _voiceResultSeen) {
            _voiceResultSeen = _snapshot->voice_result_revision;
            _voiceAwaiting = false;
            if (_snapshot->authed && _snapshot->selected &&
                !strcmp(_voiceKey, _snapshot->selected_key) &&
                !strcmp(_voiceKey, _snapshot->voice_session_key)) {
                const size_t previous = strlen(_draft), incoming = strlen(_snapshot->voice_text);
                const size_t separator = previous ? 1 : 0;
                if (previous + separator + incoming < sizeof(_draft)) {
                    if (separator) _draft[previous] = '\n';
                    memcpy(_draft + previous + separator, _snapshot->voice_text, incoming + 1);
                    _notice[0] = 0;
                    showEditor(EditKind::Message);
                } else {
                    setNotice("原草稿加识别文字过长。原草稿已保留，请分段输入。");
                    queueView(View::Chat, ViewMotion::None);
                }
            } else { setNotice("会话已改变，本次识别已丢弃"); queueView(View::Chat, ViewMotion::None); }
        } else if (_voiceAwaiting && !pendingWrite() &&
                   (_snapshot->voice_state == hosino_console::VoiceState::Error ||
                    _snapshot->voice_state == hosino_console::VoiceState::Cancelled)) {
            _voiceAwaiting = false;
            setNotice(_snapshot->status);
        }
        if(_view==View::Image && !_viewPending && _imageRequest &&
           _snapshot->completed_request_id==_imageRequest) {
            if(_snapshot->completed_request_error!=ESP_OK){_imageFailed=true;_imageRequest=0;_renderPending=true;}
            else if(_client->takePreview(_imageRequest,_image)){_imageRequest=0;_renderPending=true;}
        }
        if (contentSignature() != _renderedContent) _renderPending = true;
    }
    if (_viewPending) {
        _viewPending = false;
        const ViewMotion motion = _viewMotion;
        _viewMotion = ViewMotion::None;
        _view = _nextView;
        _savedScroll = 0;
        if (_returnFromSearch && _view == View::Chat) {
            _savedScroll = _searchReturnScroll;
            _followChat = _searchReturnFollow;
        }
        _returnFromSearch = false;
        const bool hadTabs = _tabIndicator != nullptr;
        hosino_ui_motion_stop(_root);
        render();
        if (!(hadTabs && _tabIndicator)) {
            if (motion == ViewMotion::Forward && _view == View::ChatMenu) hosino_ui_motion_lift_in(_root);
            else if (motion != ViewMotion::None) hosino_ui_motion_slide_in(_root, static_cast<int>(motion));
        }
        refreshControls();
        return;
    }
    if (_inputPending && _view == View::Edit) {
        if (_edit == EditKind::Password) updatePasswordKeyboard();
        else createKeyboard(_nextInputMode);
    }
    if (_view == View::Edit) { refreshControls(); return; } // Keep text/candidate composition intact.
    if (_olderOnScrollEnd) {
        _olderOnScrollEnd = false;
        onAction(Action::OlderHistory, 0);
    }
    if (_renderPending) {
        if (_list) {
            _savedScroll = lv_obj_get_scroll_y(_list);
            if (_view == View::Chat && _snapshot) {
                const bool pageChanged = _renderedHistoryPage != _snapshot->history_page_revision;
                _followChat = !_snapshot->history_browsing && (pageChanged || lv_obj_get_scroll_bottom(_list) <= 8);
                if (pageChanged && _snapshot->history_browsing && _snapshot->history_last_prepend && _chatFirstBody) {
                    lv_area_t body{}, viewport{};
                    lv_obj_get_coords(_chatFirstBody, &body);
                    lv_obj_get_content_coords(_list, &viewport);
                    _chatAnchorTop = body.y1 - viewport.y1;
                    _anchorPrependCount = _snapshot->history_last_prepend;
                }
            }
        }
        render();
    }
    if (_view == View::Chat && _list) {_chatScrollY = lv_obj_get_scroll_y(_list); cacheVisibleBody();}
    refreshControls();
}

void HosinoConsole::eventCallback(lv_event_t *event)
{
    if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
    auto *binding = static_cast<Binding *>(lv_event_get_user_data(event));
    if (binding && binding->owner) binding->owner->onAction(binding->action, binding->index);
}

void HosinoConsole::chatScrollEndCallback(lv_event_t *event)
{
    auto *self = static_cast<HosinoConsole *>(lv_event_get_user_data(event));
    // LVGL passes the input device for a physical scroll. Layout and anchor
    // restoration generate a scroll-end event with a null parameter.
    if (!self || !lv_event_get_param(event) || !self->_list || self->_viewPending ||
        self->_view != View::Chat || self->_chatScrollY <= 4) return;
    if (lv_obj_get_scroll_y(self->_list) <= 4) self->_olderOnScrollEnd = true;
}

void HosinoConsole::keyboardCallback(lv_event_t *event)
{
    auto *self = static_cast<HosinoConsole *>(lv_event_get_user_data(event));
    if (!self || !self->canNavigate()) return;
    if (self->_view == View::Edit && self->_edit == EditKind::Password &&
        lv_event_get_code(event) == LV_EVENT_VALUE_CHANGED) {
        self->onPasswordKey(lv_keyboard_get_selected_button(self->_keyboard));
        return;
    }
    if (lv_event_get_code(event) == LV_EVENT_CANCEL) self->back();
    // Keyboard READY does not send/login: only the clearly labelled top button does.
}

void HosinoConsole::timerCallback(lv_timer_t *timer)
{
    auto *self = static_cast<HosinoConsole *>(lv_timer_get_user_data(timer));
    if (self) self->update();
}

void HosinoConsole::buttonTimerCallback(lv_timer_t *timer)
{
    auto *self = static_cast<HosinoConsole *>(lv_timer_get_user_data(timer));
    if (!self || timer != self->_buttonTimer || !self->_buttonsReady) return;
    if (!self->canNavigate()) {
        hosino_buttons_set_active(false);
        return;
    }
    hosino_buttons_set_active(true);
    hosino_buttons_poll(lv_tick_get());
    hosino_button_event_t event;
    if (self->_viewPending || touch_down()) {
        // Never carry a release into a different view or interrupt a touch edit.
        while (hosino_buttons_take_event(&event)) {}
        return;
    }
    if (hosino_buttons_take_event(&event)) {
        // Back can close the app and hand timer cleanup to Brookesia. Do not
        // access self, the timer, or any UI object after dispatching this event.
        self->onHardwareButton(event.button);
    }
}

ESP_UTILS_REGISTER_PLUGIN_WITH_CONSTRUCTOR(systems::base::App, HosinoConsole, "HosinoConsole", []() {
    return std::make_shared<HosinoConsole>();
})
} // namespace esp_brookesia::apps
