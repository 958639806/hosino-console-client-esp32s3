// SPDX-License-Identifier: Apache-2.0
#include "CodexWatch.hpp"
#include "CodexWatchTransport.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include "cJSON.h"
#include "esp_log.h"
#include "esp_random.h"
#include "hosino_chat_fonts.h"
#include "hosino_ui_fonts.h"

namespace esp_brookesia::apps {
namespace {
using codex_watch::LocalResult;
using codex_watch::Op;
using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
constexpr uint32_t kBackground = 0x0c1120, kSurface = 0x172237, kText = 0xf4f7ff;
constexpr uint32_t kQuiet = 0xadc1d9, kAccent = 0x8be3cd, kAlert = 0xffc084;
constexpr size_t kPromptLimit = 1024, kLiveLimit = 4096;
constexpr int kHeader = 48, kFooter = 50, kGap = 8, kIconSize = 48;

constexpr auto makeIcon()
{
    std::array<uint16_t, kIconSize * kIconSize> pixels{};
    for (int y = 0; y < kIconSize; ++y) {
        for (int x = 0; x < kIconSize; ++x) {
            const int edge = y > 22 ? y - 22 : 22 - y;
            const bool angle = edge <= 9 && x >= 24 - edge && x < 28 - edge;
            const bool caret = y >= 29 && y < 33 && x >= 28 && x < 38;
            pixels[y * kIconSize + x] = (angle || caret) ? 0xa77b : 0x194a;
        }
    }
    return pixels;
}

constexpr auto kIconPixels = makeIcon();
const auto kIcon = [] {
    lv_image_dsc_t icon = {};
    icon.header.magic = LV_IMAGE_HEADER_MAGIC;
    icon.header.cf = LV_COLOR_FORMAT_RGB565;
    icon.header.w = icon.header.h = kIconSize;
    icon.header.stride = 2 * kIconSize;
    icon.data_size = sizeof(kIconPixels);
    icon.data = reinterpret_cast<const uint8_t *>(kIconPixels.data());
    return icon;
}();

const cJSON *get(const cJSON *obj, const char *key)
{
    return cJSON_GetObjectItemCaseSensitive(obj, key);
}

std::string utf8Prefix(const char *text, size_t limit)
{
    if (!text) return {};
    size_t length = std::min(strlen(text), limit);
    while (length && (static_cast<unsigned char>(text[length]) & 0xc0) == 0x80) --length;
    return std::string(text, length);
}

std::string getText(const cJSON *obj, const char *key, size_t limit)
{
    return utf8Prefix(cJSON_GetStringValue(get(obj, key)), limit);
}

bool getBool(const cJSON *obj, const char *key)
{
    return cJSON_IsTrue(get(obj, key));
}

uint32_t getSeq(const cJSON *obj, const char *key, uint32_t fallback = 0)
{
    const cJSON *item = get(obj, key);
    if (!cJSON_IsNumber(item) || item->valuedouble < 0 || item->valuedouble > UINT32_MAX) return fallback;
    return static_cast<uint32_t>(item->valuedouble);
}

bool touchDown()
{
    for (auto *input = lv_indev_get_next(nullptr); input; input = lv_indev_get_next(input)) {
        if (lv_indev_get_type(input) == LV_INDEV_TYPE_POINTER &&
            lv_indev_get_state(input) == LV_INDEV_STATE_PRESSED) return true;
    }
    return false;
}

bool readableApproval(const std::string &text)
{
    // Approval needs a literal preview. Reject display substitutions and missing glyphs.
    if (text.empty() || text.size() > 4000) return false;
    std::string display(text.size() + 1, '\0');
    if (hosino_chat_format_display(display.data(), display.size(), text.c_str()) != text.size() ||
        memcmp(display.data(), text.data(), text.size()) != 0) return false;
    for (uint32_t i = 0; i < text.size();) {
        uint32_t letter = lv_text_encoded_next(text.c_str(), &i);
        if (letter == '\n' || letter == '\t') continue;
        lv_font_glyph_dsc_t glyph = {};
        if (!letter || !lv_font_get_glyph_dsc(&hosino_chat_font_16, &glyph, letter, 0) ||
            glyph.is_placeholder) return false;
    }
    return true;
}

std::string requestId()
{
    uint8_t bytes[16];
    esp_fill_random(bytes, sizeof(bytes));
    char text[sizeof(bytes) * 2 + 1];
    for (size_t i = 0; i < sizeof(bytes); ++i) snprintf(text + 2 * i, 3, "%02x", unsigned(bytes[i]));
    return text;
}

const char *opName(Op op)
{
    switch (op) {
    case Op::List: return "list";
    case Op::History: return "history";
    case Op::Start: return "start";
    case Op::Events: return "events";
    case Op::Interrupt: return "interrupt";
    case Op::Approve: return "approve";
    default: return nullptr;
    }
}

void box(lv_obj_t *obj, uint32_t color)
{
    lv_obj_remove_style_all(obj);
    lv_obj_set_style_radius(obj, 10, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
}

const lv_font_t *headingFont()
{
    return &hosino_font_20;
}
} // namespace

CodexWatch::CodexWatch() : App("Codex", &kIcon, true, true, false) {}

CodexWatch *CodexWatch::requestInstance()
{
    static auto *instance = new (std::nothrow) CodexWatch;
    return instance;
}

bool CodexWatch::run()
{
    auto *screen = lv_screen_active();
    const auto &area = getVisualArea();
    _width = std::max(240, static_cast<int>(area.x2 - area.x1 + 1) - 80);
    _height = std::max(290, static_cast<int>(area.y2 - area.y1 + 1) - 44);
    lv_obj_set_style_bg_color(screen, lv_color_hex(kBackground), 0);
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    _root = lv_obj_create(screen);
    lv_obj_remove_style_all(_root);
    lv_obj_remove_flag(_root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(_root, 40, 8);
    lv_obj_set_size(_root, _width, _height);
    _transport = codex_watch::Transport::create();
    _view = View::List;
    if (_transport && request(Op::List)) setNotice("正在连接配对端…");
    else setNotice("连接任务无法启动");
    render();
    _timer = lv_timer_create(onTimer, 120, this);
    if (!_timer) close();
    return _timer != nullptr;
}

bool CodexWatch::pause()
{
    if (_timer) lv_timer_pause(_timer);
    return true;
}

bool CodexWatch::resume()
{
    if (_timer) {
        lv_timer_resume(_timer);
        lv_timer_ready(_timer);
    }
    return true;
}

bool CodexWatch::back()
{
    if (_pairingBusy) return true;
    switch (_view) {
    case View::List: return notifyCoreClosed();
    case View::Chat:
        ++_epoch;
        clearHistory();
        if (_queued && _request.op != Op::Start) _queued = false;
        switchView(View::List);
        request(Op::List, _listPage);
        return true;
    case View::Edit:
        if (_textarea) _draft = lv_textarea_get_text(_textarea);
        switchView(View::Chat);
        return true;
    case View::Approval:
        switchView(View::Chat);
        return true;
    case View::Pair:
        switchView(View::List);
        return true;
    case View::Forget:
        switchView(View::Pair);
        return true;
    }
    return true;
}

bool CodexWatch::close()
{
    if (_timer) {
        // Brookesia owns timers created during run().
        lv_timer_pause(_timer);
        _timer = nullptr;
    }
    deleteKeyboard();
    if (_root) lv_obj_delete(_root);
    _root = _scroll = _textarea = _status = nullptr;
    if (_transport) _transport->release();
    _transport = nullptr;
    if (_sendInFlight) _uncertain = true;
    _sendInFlight = false;
    _pairingBusy = false;
    _queued = false;
    _request.json.clear();
    _threads.clear();
    _listPage.clear();
    _listCursor.clear();
    _notice.clear();
    clearHistory();
    return true;
}

void CodexWatch::clearHistory()
{
    _messages.clear();
    _approval = {};
    _shownApproval.clear();
    _before.clear();
    _historyPage.clear();
    _threadId.clear();
    _title.clear();
    _turnId.clear();
    _liveText.clear();
    _liveStatus.clear();
    _sentText.clear();
    _latestCompletion.clear();
    _draft.clear();
    _busy = _olderPage = _liveClipped = false;
    _historyReady = _externalBusy = false;
    _after = _pollAt = 0;
}

void CodexWatch::clearPending()
{
    _pendingId.clear();
    _pendingThread.clear();
    _pendingTitle.clear();
    _pendingText.clear();
    _uncertain = _sendInFlight = false;
}

void CodexWatch::saveScroll()
{
    if (_scroll) {
        _scrollY = lv_obj_get_scroll_y(_scroll);
        _follow = lv_obj_get_scroll_bottom(_scroll) < 24;
    }
}

void CodexWatch::switchView(View view)
{
    _view = view;
    _scrollY = 0;
    _follow = true;
    _notice.clear();
    _repaint = true;
}

void CodexWatch::setNotice(const char *text)
{
    _notice = utf8Prefix(text, 400);
    if (_status) lv_label_set_text(_status, _notice.c_str());
}

bool CodexWatch::request(Op op, std::string arg, bool flag)
{
    if (!_transport || _queued) return false;
    if (const char *name = opName(op)) {
        Json body(cJSON_CreateObject(), cJSON_Delete);
        if (!body || !cJSON_AddStringToObject(body.get(), "action", name)) return false;
        auto add = [&](const char *key, const std::string &value) {
            return cJSON_AddStringToObject(body.get(), key, value.c_str()) != nullptr;
        };
        if (op == Op::List) {
            if (!arg.empty() && !add("cursor", arg)) return false;
        } else if (!add("threadId", op == Op::Start ? _pendingThread : _threadId)) {
            return false;
        }
        switch (op) {
        case Op::History:
            if (!arg.empty() && !add("before", arg)) return false;
            break;
        case Op::Events:
            if (!cJSON_AddNumberToObject(body.get(), "after", _after)) return false;
            break;
        case Op::Start:
            if (!add("requestId", _pendingId) || !add("text", _pendingText)) return false;
            break;
        case Op::Interrupt:
            if (!add("turnId", _turnId)) return false;
            break;
        case Op::Approve:
            if (!add("approvalId", arg) || !cJSON_AddBoolToObject(body.get(), "accept", flag)) return false;
            break;
        default: break;
        }
        std::unique_ptr<char, decltype(&cJSON_free)> json(cJSON_PrintUnformatted(body.get()), cJSON_free);
        if (!json) return false;
        _request.json.assign(json.get());
    } else {
        _request.json.clear();
    }
    _request.op = op;
    _request.epoch = _epoch;
    _queued = true;
    _request.page = op == Op::List || op == Op::History ? std::move(arg) : std::string{};
    return true;
}

bool CodexWatch::send()
{
    if (_sendInFlight || _pendingId.empty() || _pendingThread != _threadId) return false;
    if (!request(Op::Start)) return false;
    _sendInFlight = true;
    _uncertain = false;
    switchView(View::Chat);
    setNotice("正在发送跟进…");
    return true;
}

void CodexWatch::onAction(Action action, size_t index)
{
    if (_visibleView != _view || _pairingBusy) return;
    if (action == Action::Back) { back(); return; }
    switch (action) {
    case Action::Refresh:
        if (!_transport) _transport = codex_watch::Transport::create();
        if (request(Op::List)) setNotice("正在读取会话…");
        break;
    case Action::Next:
        if (!_listCursor.empty() && request(Op::List, _listCursor)) setNotice("正在翻页…");
        break;
    case Action::Pair:
        if (!_sendInFlight && !_uncertain) switchView(View::Pair);
        break;
    case Action::Open:
        if (_repaint || index > _threads.size() || _queued) break;
        if (index == _threads.size() && !_uncertain) break;
        ++_epoch;
        clearHistory();
        if (index == _threads.size()) {
            _threadId = _pendingThread;
            _title = _pendingTitle;
        } else {
            _threadId = _threads[index].id;
            _title = _threads[index].title;
        }
        switchView(View::Chat);
        setNotice(request(Op::History) ? "正在读取历史…" : "无法读取历史");
        break;
    case Action::Older:
    case Action::Latest:
        if (request(Op::History, action == Action::Older ? _before : "")) setNotice("正在读取历史…");
        break;
    case Action::Compose:
        if (_historyReady && !_busy && !_sendInFlight && !_uncertain) switchView(View::Edit);
        break;
    case Action::Chinese:
    case Action::English:
        if (!_textarea || _chinese == (action == Action::Chinese)) break;
        _draft = lv_textarea_get_text(_textarea);
        _chinese = action == Action::Chinese;
        _repaint = true;
        break;
    case Action::Send: {
        if (!_textarea || _busy || _sendInFlight || _uncertain) break;
        const char *text = lv_textarea_get_text(_textarea);
        if (strlen(text) > kPromptLimit) {
            setNotice("消息超过 1024 字节");
            break;
        }
        if (!text[strspn(text, " \t\r\n")]) break;
        _pendingText = text;
        _pendingId = requestId();
        _pendingThread = _threadId;
        _pendingTitle = _title;
        if (send()) _draft = _pendingText;
        else {
            clearPending();
            setNotice("连接繁忙，请稍后重试");
        }
        break;
    }
    case Action::Retry:
        if (_uncertain && !send()) setNotice("连接繁忙，请稍后重试");
        break;
    case Action::Discard:
        if (_uncertain && _pendingThread == _threadId) {
            clearPending();
            if (!_queued) request(Op::History);
            setNotice("已结束确认，正在读取最新历史…");
            _repaint = true;
        }
        break;
    case Action::Interrupt:
        if (!_turnId.empty() && request(Op::Interrupt)) setNotice("正在请求中断…");
        break;
    case Action::Approval:
        if (!_approval.id.empty()) switchView(View::Approval);
        break;
    case Action::Allow:
    case Action::Decline:
        if (!_repaint && !_shownApproval.empty() && _shownApproval == _approval.id &&
            (action == Action::Decline || (_approval.canAccept && readableApproval(_approval.text))) &&
            request(Op::Approve, _shownApproval, action == Action::Allow)) setNotice("正在提交决定…");
        break;
    case Action::Import:
        if (!_transport) _transport = codex_watch::Transport::create();
        if (request(Op::Import)) {
            _pairingBusy = true;
            setNotice("正在读取存储卡…");
        }
        else setNotice("现在无法读取配对文件");
        break;
    case Action::Forget:
        switchView(View::Forget);
        break;
    case Action::ForgetConfirm:
        if (request(Op::Forget)) {
            _pairingBusy = true;
            setNotice("正在清除配对…");
        }
        break;
    case Action::Back:
        break;
    }
}

void CodexWatch::applyList(const cJSON *result)
{
    _listPage = _outstandingPage;
    _threads.clear();
    _listCursor = getText(result, "cursor", 512);
    const cJSON *item = nullptr;
    cJSON_ArrayForEach(item, get(result, "threads")) {
        auto id = getText(item, "id", 128);
        if (id.empty()) continue;
        auto title = getText(item, "title", 180);
        _threads.push_back({std::move(id), title.empty() ? "未命名会话" : std::move(title), getBool(item, "active")});
        if (_threads.size() >= 16) break;
    }
    if (_view == View::List) {
        _scrollY = 0;
        setNotice(_threads.empty() ? "配对端没有可查看的会话" : "");
        _repaint = true;
    }
}

void CodexWatch::applyHistory(const cJSON *result)
{
    _historyReady = true;
    _historyPage = _outstandingPage;
    _messages.clear();
    const cJSON *item = nullptr;
    cJSON_ArrayForEach(item, get(result, "messages")) {
        _messages.push_back({getText(item, "role", 32), getText(item, "text", 1400)});
        if (_messages.size() >= 5) break;
    }
    _before = getText(result, "before", 512);
    _olderPage = !_historyPage.empty();
    if (!_olderPage) {
        _after = getSeq(result, "after");
        _liveClipped = false;
        _liveText.clear();
        _liveStatus.clear();
    }
    _turnId = getText(result, "turnId", 128);
    if (_turnId.empty() && !_olderPage) _sentText.clear();
    if (!_olderPage) _externalBusy = getBool(result, "busy") && _turnId.empty();
    _busy = _externalBusy || getBool(result, "busy") || !_turnId.empty();
    _historyRefreshAt = lv_tick_get() + 8000;
    _scrollY = 0;
    _follow = !_olderPage;
    _pollAt = lv_tick_get();
    setNotice(_latestCompletion.c_str());
    if (_view == View::Chat) _repaint = true;
}

void CodexWatch::applyEvents(const cJSON *result)
{
    const bool reset = getBool(result, "reset");
    const bool busy = getBool(result, "busy");
    std::string turn = getText(result, "turnId", 128);
    const bool wasBusy = _busy;
    const bool hadTurn = !_turnId.empty();
    const bool nowBusy = _externalBusy || busy || !turn.empty();
    bool changed = (_busy != nowBusy) || (!turn.empty() && _turnId != turn) || reset;
    if (!turn.empty() && _turnId != turn) {
        _turnId = turn;
        _liveText.clear();
        _liveStatus.clear();
        _liveClipped = false;
        _latestCompletion.clear();
    }
    _busy = nowBusy;
    if (reset) {
        _after = 0;
        _liveText.clear();
        _liveStatus.clear();
        _liveClipped = true;
    }

    const cJSON *approval = get(result, "approval");
    const char *approvalText = cJSON_GetStringValue(get(approval, "text"));
    Approval current{getText(approval, "approvalId", 128), utf8Prefix(approvalText, 4000),
                     getBool(approval, "canAccept") && approvalText && strlen(approvalText) <= 4000};
    const bool approvalChanged = _approval.id != current.id || _approval.canAccept != current.canAccept ||
                                 _approval.text != current.text;
    _approval = std::move(current);
    const cJSON *item = nullptr;
    bool completed = false;
    cJSON_ArrayForEach(item, get(result, "events")) {
        const auto seq = getSeq(item, "seq");
        if (seq <= _after) continue;
        const auto eventTurn = getText(item, "turnId", 128);
        if (!_turnId.empty() && eventTurn != _turnId) continue;
        const auto kind = getText(item, "type", 32);
        const auto text = getText(item, "text", 1400);
        if (kind == "delta") {
            if (_liveText.empty()) ESP_LOGI("codex_watch", "Live text update");
            _liveText.append(text);
            if (_liveText.size() > kLiveLimit) {
                size_t remove = _liveText.size() - kLiveLimit;
                while ((static_cast<unsigned char>(_liveText[remove]) & 0xc0) == 0x80) ++remove;
                _liveText.erase(0, remove);
                _liveClipped = true;
            }
            changed = true;
        } else if (kind == "status" || kind == "completed") {
            _liveStatus = text;
            changed = true;
            if (kind == "completed") {
                completed = true;
                _latestCompletion = text;
                ESP_LOGI("codex_watch", "Live turn ended");
            }
        }
    }
    _after = getSeq(result, "after", _after);
    if (turn.empty() && !getBool(result, "more")) {
        changed |= !_turnId.empty();
        _turnId.clear();
    }
    if (_notice == "连接失败，正在重新读取…" ||
        (wasBusy && !_busy && (_notice == "正在请求中断…" || _notice == "已请求中断，等待 Codex…"))) setNotice("");
    if (completed) setNotice(_latestCompletion.c_str());
    if ((changed || approvalChanged) && _view == View::Chat) {
        saveScroll();
        _repaint = true;
    }
    if (approvalChanged && _view == View::Approval) {
        saveScroll();
        _repaint = true;
    }
    const bool managedFinished = (hadTurn && _turnId.empty()) || completed || (wasBusy && !_busy);
    if ((managedFinished || (reset && turn.empty())) && !_olderPage && !_queued &&
        _view == View::Chat && !getBool(result, "more")) request(Op::History);
    _pollAt = lv_tick_get() + (getBool(result, "more") ? 120 : _busy ? 850 : 2200);
}

void CodexWatch::applyStart(const cJSON *result)
{
    const auto thread = _pendingThread;
    if (_threadId == thread) _sentText = _pendingText;
    clearPending();
    if (_threadId != thread) return;
    _turnId = getText(result, "turnId", 128);
    _after = getSeq(result, "after", _after);
    _busy = !_turnId.empty();
    if (!_busy) {
        setNotice("配对端未返回轮次，请刷新历史");
        return;
    }
    _draft.clear();
    _liveText.clear();
    _liveClipped = false;
    _latestCompletion.clear();
    _liveStatus = "等待 Codex 回复…";
    _pollAt = lv_tick_get();
    setNotice("");
    _repaint = true;
}

void CodexWatch::handleReply()
{
    const auto *reply = _transport->reply();
    if (!reply) return;
    const auto op = reply->op;
    const auto local = reply->local;
    const int status = reply->status;
    Json result(status ? cJSON_ParseWithLengthOpts(reply->body, reply->length + 1, nullptr, true) : nullptr,
                cJSON_Delete);
    _transport->consume();
    if (op == Op::Import || op == Op::Forget) _pairingBusy = false;
    if (_outstandingEpoch != _epoch && op != Op::Start) return;
    if (op == Op::Start) _sendInFlight = false;

    switch (local) {
    case LocalResult::Unpaired:
        if (op == Op::Start) {
            clearPending();
            _repaint = true;
        }
        setNotice("打开配对页导入配对文件");
        return;
    case LocalResult::MissingFile:
        setNotice("存储卡根目录缺少 codex-watch.json");
        return;
    case LocalResult::BadPairing:
        setNotice("配对文件无法读取或格式有误");
        return;
    case LocalResult::Saved:
        _threads.clear();
        _listCursor.clear();
        switchView(View::List);
        request(Op::List);
        setNotice("已导入配对，正在读取会话…");
        ESP_LOGI("codex_watch", "Pairing imported");
        return;
    case LocalResult::Forgotten:
        _threads.clear();
        _listCursor.clear();
        switchView(View::Pair);
        setNotice("已清除本地配对");
        return;
    case LocalResult::StorageError:
        setNotice("板载存储操作失败");
        return;
    case LocalResult::NetworkError:
        if (op == Op::Start) {
            _uncertain = true;
            if (_view == View::Chat) _repaint = true;
            setNotice("发送结果未知，请用原请求重试");
        } else if (op == Op::Events) {
            setNotice("连接失败，正在重新读取…");
            _pollAt = lv_tick_get() + 3000;
        } else {
            setNotice("连接失败，请检查 Wi-Fi 与配对端");
        }
        return;
    case LocalResult::None:
        break;
    }

    if (status < 200 || status >= 300 || !getBool(result.get(), "ok")) {
        const auto code = getText(result.get(), "code", 64);
        if (op == Op::Start) {
            _uncertain = (!result && status != 401) || code == "send_pending" || code == "send_uncertain";
            if (!_uncertain) clearPending();
            if (_view == View::Chat) _repaint = true;
        }
        auto error = getText(result.get(), "error", 400);
        if (error.empty()) error = status == 401 ? "凭据已失效，请重新配对" : "服务返回异常";
        setNotice(error.c_str());
        _pollAt = lv_tick_get() + 3000;
        return;
    }
    switch (op) {
    case Op::List: applyList(result.get()); break;
    case Op::History: applyHistory(result.get()); break;
    case Op::Events: applyEvents(result.get()); break;
    case Op::Start: applyStart(result.get()); break;
    case Op::Interrupt:
        setNotice("已请求中断，等待 Codex…");
        _pollAt = lv_tick_get();
        break;
    case Op::Approve:
        _approval = {};
        switchView(View::Chat);
        setNotice("已提交审批决定");
        _pollAt = lv_tick_get();
        break;
    default:
        break;
    }
    if (op != Op::Events) ESP_LOGI("codex_watch", "Paired request %s returned %d", opName(op), status);
}

void CodexWatch::onTick()
{
    if (!_root) return;
    if (_transport) {
        handleReply();
        const bool reading = _view == View::Chat || _view == View::Approval || _view == View::Edit;
        const uint32_t now = lv_tick_get();
        if (reading && _historyReady && !_queued && _transport->idle() && !_threadId.empty()) {
            if (_view == View::Chat && _externalBusy && !_olderPage &&
                static_cast<int32_t>(now - _historyRefreshAt) >= 0) {
                _historyRefreshAt = now + 8000;
                request(Op::History);
            } else if (static_cast<int32_t>(now - _pollAt) >= 0) {
                request(Op::Events);
            }
        }
        if (_queued && _transport->idle()) {
            _outstandingEpoch = _request.epoch;
            if (_transport->submit(_request.op, _request.json.c_str())) {
                _outstandingPage = std::move(_request.page);
                _queued = false;
                if (_request.op == Op::Start) _request.json.clear();
            }
        }
    }
    if (_repaint && !touchDown()) render();
}

void CodexWatch::onEvent(lv_event_t *event)
{
    auto *binding = static_cast<Binding *>(lv_event_get_user_data(event));
    binding->app->onAction(binding->action, binding->index);
}

void CodexWatch::onTimer(lv_timer_t *timer)
{
    static_cast<CodexWatch *>(lv_timer_get_user_data(timer))->onTick();
}

lv_obj_t *CodexWatch::label(lv_obj_t *parent, const char *text, int x, int y, int w,
                           uint32_t color, bool title, bool singleLine)
{
    auto *object = lv_label_create(parent);
    lv_obj_set_pos(object, x, y);
    lv_obj_set_width(object, w);
    lv_obj_set_style_text_color(object, lv_color_hex(color), 0);
    lv_obj_set_style_text_font(object, title ? headingFont() : &hosino_chat_font_16, 0);
    lv_obj_set_style_text_line_space(object, 4, 0);
    if (singleLine) {
        lv_obj_set_height(object, title ? 31 : 26);
        lv_label_set_long_mode(object, LV_LABEL_LONG_MODE_DOTS);
    }
    if (lv_obj_get_style_text_font(object, LV_PART_MAIN) == &hosino_chat_font_16) {
        const size_t formattedSize = hosino_chat_format_display(nullptr, 0, text);
        if (formattedSize < 12 * 1024) {
            std::string display(formattedSize + 1, '\0');
            hosino_chat_format_display(display.data(), display.size(), text);
            lv_label_set_text(object, display.c_str());
            return object;
        }
    }
    lv_label_set_text(object, text);
    return object;
}

lv_obj_t *CodexWatch::button(lv_obj_t *parent, const char *caption, int x, int y, int w, int h,
                            Action action, size_t index, bool enabled, bool primary)
{
    auto *object = lv_button_create(parent);
    box(object, primary && enabled ? kAccent : kSurface);
    lv_obj_set_pos(object, x, y);
    lv_obj_set_size(object, w, h);
    lv_obj_set_style_bg_color(object, lv_color_hex(0x344662), LV_STATE_PRESSED);
    lv_obj_set_style_pad_hor(object, 8, 0);
    auto *text = label(object, caption, 0, 0, w - 16, !enabled ? 0x63758f : primary ? kBackground : kText,
                       false, true);
    lv_obj_set_style_text_align(text, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(text, LV_ALIGN_CENTER, 0, 1);
    if (enabled && _bindingCount < _bindings.size()) {
        auto &binding = _bindings[_bindingCount++];
        binding = {this, action, index};
        lv_obj_add_event_cb(object, onEvent, LV_EVENT_CLICKED, &binding);
    } else {
        lv_obj_remove_flag(object, LV_OBJ_FLAG_CLICKABLE);
    }
    return object;
}

lv_obj_t *CodexWatch::makeScroll(int top, int bottom)
{
    _scroll = lv_obj_create(_root);
    lv_obj_remove_style_all(_scroll);
    lv_obj_set_pos(_scroll, 0, top);
    lv_obj_set_size(_scroll, _width, _height - top - bottom);
    lv_obj_add_flag(_scroll, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(_scroll, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(_scroll, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_bg_color(_scroll, lv_color_hex(kQuiet), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(_scroll, 130, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(_scroll, 3, LV_PART_SCROLLBAR);
    lv_obj_set_flex_flow(_scroll, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(_scroll, kGap, 0);
    return _scroll;
}

void CodexWatch::messageCard(const char *speaker, const std::string &text, uint32_t color)
{
    auto *card = lv_obj_create(_scroll);
    box(card, kSurface);
    lv_obj_set_width(card, _width - 4);
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_all(card, 10, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 4, 0);
    label(card, speaker, 0, 0, _width - 24, color);
    if (!text.empty()) label(card, text.c_str(), 0, 0, _width - 24, kText);
}

void CodexWatch::renderList()
{
    label(_root, "Codex", 0, 7, _width - 168, kText, true);
    button(_root, "刷新", _width - 156, 0, 74, 44, Action::Refresh);
    button(_root, "配对", _width - 74, 0, 74, 44, Action::Pair, 0, !_sendInFlight && !_uncertain);
    makeScroll(78, kFooter);
    if (_uncertain) {
        auto *row = button(_scroll, "上次发送待确认", 0, 0, _width - 4, 48, Action::Open,
                           _threads.size(), true, true);
        lv_obj_set_style_border_width(row, 1, 0);
        lv_obj_set_style_border_color(row, lv_color_hex(kAccent), 0);
    }
    for (size_t i = 0; i < _threads.size(); ++i) {
        const auto &thread = _threads[i];
        auto *row = button(_scroll, "", 0, 0, _width - 4, 66, Action::Open, i);
        label(row, thread.title.c_str(), 7, 10, _width - 60, kText, true, true);
        label(row, thread.active ? "进行中" : "查看会话", 7, 38, _width - 52, thread.active ? kAccent : kQuiet);
    }
    if (_uncertain) setNotice("上次发送未确认，请打开原会话处理");
    button(_root, "下一页", _width - 98, _height - 44, 98, 44, Action::Next, 0, !_listCursor.empty());
}

void CodexWatch::renderChat()
{
    button(_root, "返回", 0, 0, 64, 44, Action::Back);
    label(_root, _title.c_str(), 74, 8, _width - 76, kText, true, true);
    makeScroll(78, 2 * kFooter);
    for (const auto &message : _messages) {
        if (message.role == "user") messageCard("我", message.text, kAccent);
        else if (message.role == "assistant" || message.role == "agent") messageCard("Codex", message.text, kQuiet);
        else messageCard("进度", message.text, kQuiet);
    }
    if (!_olderPage && (!_liveText.empty() || !_liveStatus.empty() || !_turnId.empty())) {
        if (!_sentText.empty()) messageCard("我", _sentText, kAccent);
        if (!_liveStatus.empty()) messageCard("进度", _liveStatus, kAccent);
        if (!_liveText.empty()) messageCard(_liveClipped ? "Codex 最近输出" : "Codex", _liveText, kAccent);
    }
    if (const bool same = _pendingThread == _threadId; same && _uncertain) {
        messageCard("发送结果待确认", _pendingText, kAlert);
    }
    lv_obj_update_layout(_scroll);
    if (_follow) lv_obj_scroll_to_y(_scroll, lv_obj_get_scroll_y(_scroll) + lv_obj_get_scroll_bottom(_scroll), LV_ANIM_OFF);
    else lv_obj_scroll_to_y(_scroll, _scrollY, LV_ANIM_OFF);

    const int y = _height - 2 * kFooter;
    const int w = (_width - 2 * kGap) / 3;
    button(_root, "更早", 0, y, w, 44, Action::Older, 0, !_before.empty());
    button(_root, "最新", w + kGap, y, w, 44, Action::Latest);
    button(_root, "中断", 2 * (w + kGap), y, w, 44, Action::Interrupt, 0, !_turnId.empty());
    if (_uncertain && _pendingThread == _threadId) {
        const int half = (_width - kGap) / 2;
        button(_root, "原请求重试", 0, y + kFooter, half, 44, Action::Retry, 0, true, true);
        button(_root, "结束确认", half + kGap, y + kFooter, half, 44, Action::Discard);
    } else if (!_approval.id.empty()) {
        button(_root, "查看审批", 0, y + kFooter, _width, 44, Action::Approval, 0, true, true);
    } else {
        const char *caption = _sendInFlight ? "正在发送…" : _busy ? "Codex 正在运行" : "回复";
        button(_root, caption, 0, y + kFooter, _width, 44, Action::Compose, 0,
               _historyReady && !_busy && !_sendInFlight && !_uncertain, true);
    }
}

void CodexWatch::renderEditor()
{
    button(_root, "返回", 0, 0, 64, 44, Action::Back);
    label(_root, "发送跟进", 74, 8, _width - 154, kText, true, true);
    button(_root, "发送", _width - 70, 0, 70, 44, Action::Send, 0, !_busy, true);
    const int keyboardY = std::max(225, _height - 168);
    const int candidateY = keyboardY - 45;
    _textarea = lv_textarea_create(_root);
    lv_obj_set_pos(_textarea, 0, 79);
    lv_obj_set_size(_textarea, _width, candidateY - 115);
    lv_obj_set_style_bg_color(_textarea, lv_color_hex(kSurface), 0);
    lv_obj_set_style_text_color(_textarea, lv_color_hex(kText), 0);
    lv_obj_set_style_text_font(_textarea, &hosino_chat_font_16, 0);
    lv_obj_set_style_text_line_space(_textarea, 4, 0);
    lv_textarea_set_max_length(_textarea, kPromptLimit);
    lv_textarea_set_placeholder_text(_textarea, "写给当前 Codex 会话");
    lv_textarea_set_text(_textarea, _draft.c_str());
    lv_textarea_set_cursor_pos(_textarea, LV_TEXTAREA_CURSOR_LAST);
    button(_root, "拼音", 0, candidateY - 36, 68, 35, Action::Chinese, 0, true, _chinese);
    button(_root, "ABC", 76, candidateY - 36, 68, 35, Action::English, 0, true, !_chinese);

    _keyboard = lv_keyboard_create(_root);
    lv_obj_set_align(_keyboard, LV_ALIGN_TOP_LEFT);
    lv_obj_set_pos(_keyboard, 0, keyboardY);
    lv_obj_set_size(_keyboard, _width, _height - keyboardY);
    lv_obj_set_style_pad_all(_keyboard, 0, 0);
    lv_obj_set_style_pad_gap(_keyboard, 3, 0);
    lv_obj_set_style_bg_color(_keyboard, lv_color_hex(kBackground), 0);
    lv_obj_set_style_bg_color(_keyboard, lv_color_hex(kSurface), LV_PART_ITEMS);
    lv_obj_set_style_text_color(_keyboard, lv_color_hex(kText), LV_PART_ITEMS);
    lv_obj_set_style_text_font(_keyboard, &lv_font_montserrat_20, LV_PART_ITEMS);
    lv_keyboard_set_textarea(_keyboard, _textarea);
    lv_keyboard_set_mode(_keyboard, LV_KEYBOARD_MODE_TEXT_LOWER);
    lv_obj_add_event_cb(_keyboard, [](lv_event_t *e) {
        static_cast<CodexWatch *>(lv_event_get_user_data(e))->back();
    }, LV_EVENT_CANCEL, this);
#if LV_USE_IME_PINYIN
    if (_chinese) {
        static const char *const keys[] = {
            "q", "w", "e", "r", "t", "y", "u", "i", "o", "p", "\n",
            "a", "s", "d", "f", "g", "h", "j", "k", "l", LV_SYMBOL_BACKSPACE, "\n",
            "z", "x", "c", "v", "b", "n", "m", ",", ".", "\n",
            "1#", LV_SYMBOL_LEFT, " ", LV_SYMBOL_RIGHT, LV_SYMBOL_NEW_LINE, "",
        };
        lv_buttonmatrix_set_map(_keyboard, keys);
        lv_buttonmatrix_set_button_width(_keyboard, 31, 4);
        _ime = lv_ime_pinyin_create(_root);
        lv_obj_set_style_text_font(_ime, &hosino_chat_font_16, 0);
        lv_ime_pinyin_set_keyboard(_ime, _keyboard);
        lv_ime_pinyin_set_mode(_ime, LV_IME_PINYIN_MODE_K26);
        auto *candidates = lv_ime_pinyin_get_cand_panel(_ime);
        lv_obj_set_align(candidates, LV_ALIGN_TOP_LEFT);
        lv_obj_set_pos(candidates, 0, candidateY + 2);
        lv_obj_set_size(candidates, _width, 40);
        lv_obj_set_style_pad_all(candidates, 0, 0);
        lv_obj_set_style_text_font(candidates, &hosino_chat_font_16, 0);
        lv_obj_set_style_text_font(candidates, &hosino_chat_font_16, LV_PART_ITEMS);
        lv_obj_set_style_text_color(candidates, lv_color_hex(kText), LV_PART_ITEMS);
        lv_obj_set_style_bg_color(candidates, lv_color_hex(kSurface), LV_PART_ITEMS);
    }
#endif
}

void CodexWatch::renderApproval()
{
    button(_root, "返回", 0, 0, 64, 44, Action::Back);
    label(_root, "Codex 审批", 74, 8, _width - 78, kText, true, true);
    _shownApproval = _approval.id;
    const bool canAccept = _approval.canAccept && readableApproval(_approval.text);
    makeScroll(78, kFooter);
    if (_approval.id.empty()) messageCard("审批已结束", "", kQuiet);
    else {
        messageCard("请核对 Codex 请求", _approval.text, kAlert);
        if (!canAccept) messageCard("请在电脑上查看完整内容", "", kQuiet);
    }
    lv_obj_update_layout(_scroll);
    lv_obj_scroll_to_y(_scroll, _scrollY, LV_ANIM_OFF);
    const int half = (_width - kGap) / 2;
    button(_root, "拒绝", 0, _height - 44, half, 44, Action::Decline, 0, !_approval.id.empty());
    button(_root, "仅本次批准", half + kGap, _height - 44, half, 44, Action::Allow, 0,
           !_approval.id.empty() && canAccept, true);
}

void CodexWatch::renderPair()
{
    button(_root, "返回", 0, 0, 64, 44, Action::Back);
    label(_root, "配对", 74, 8, _width - 78, kText, true, true);
    makeScroll(78, 2 * kFooter);
    if (_view == View::Forget) {
        messageCard("清除本地配对", "再次连接时需要从存储卡导入配对文件。", kAlert);
        button(_root, "确认清除", 0, _height - 44, _width, 44, Action::ForgetConfirm);
    } else {
        messageCard("从存储卡连接", "请先将配对端生成的 codex-watch.json 放在存储卡根目录。", kAccent);
        messageCard("Wi-Fi", "将手表连到可访问电脑的网络。", kQuiet);
        button(_root, "导入配对文件", 0, _height - 2 * kFooter, _width, 44, Action::Import, 0, true, true);
        button(_root, "清除本地配对", 0, _height - 44, _width, 44, Action::Forget);
    }
}

void CodexWatch::deleteKeyboard()
{
    // The Pinyin widget destroys its candidate panel and associated keyboard.
    if (_ime) {
        lv_obj_delete(_ime);
        _ime = _keyboard = nullptr;
    }
    if (_keyboard) {
        lv_obj_delete(_keyboard);
        _keyboard = nullptr;
    }
}

void CodexWatch::render()
{
    _repaint = false;
    _visibleView = _view;
    deleteKeyboard();
    lv_obj_clean(_root);
    _scroll = _textarea = nullptr;
    _bindingCount = 0;
    _status = label(_root, _notice.c_str(), 0, kHeader + 4, _width, kQuiet, false, true);
    switch (_view) {
    case View::List: renderList(); break;
    case View::Chat: renderChat(); break;
    case View::Edit: renderEditor(); break;
    case View::Approval: renderApproval(); break;
    case View::Pair:
    case View::Forget: renderPair(); break;
    }
}

} // namespace esp_brookesia::apps
