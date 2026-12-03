// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>
#include "systems/phone/esp_brookesia_phone_app.hpp"

struct cJSON;

namespace codex_watch {
enum class Op;
class Transport;
}

namespace esp_brookesia::apps {

class CodexWatch final : public systems::phone::App {
public:
    static CodexWatch *requestInstance();
    bool run() override;

protected:
    bool init() override { return true; }
    bool deinit() override { return close(); }
    bool cleanResource() override { return close(); }
    bool pause() override;
    bool resume() override;
    bool back() override;
    bool close() override;

private:
    CodexWatch();
    enum class View { List, Chat, Edit, Approval, Pair, Forget };
    enum class Action {
        Back, Refresh, Next, Pair, Open, Older, Latest, Compose, Chinese, English, Send,
        Retry, Discard, Interrupt, Approval, Allow, Decline, Import, Forget, ForgetConfirm,
    };
    struct Binding { CodexWatch *app; Action action; size_t index; };
    struct Thread { std::string id, title; bool active; };
    struct Message { std::string role, text; };
    struct Approval { std::string id, text; bool canAccept = false; };
    struct Request { codex_watch::Op op; std::string json, page; uint32_t epoch = 0; };

    View _view = View::List, _visibleView = View::List;
    std::vector<Thread> _threads;
    std::vector<Message> _messages;
    Approval _approval;
    std::string _shownApproval;
    std::string _listCursor, _listPage, _before, _historyPage;
    std::string _threadId, _title, _turnId, _liveText, _liveStatus, _notice, _draft;
    std::string _sentText, _latestCompletion;
    std::string _pendingId, _pendingThread, _pendingTitle, _pendingText, _outstandingPage;
    uint32_t _after = 0, _epoch = 0, _outstandingEpoch = 0, _pollAt = 0;
    uint32_t _historyRefreshAt = 0;
    bool _olderPage = false, _busy = false, _liveClipped = false;
    bool _queued = false, _repaint = false, _follow = true, _chinese = true;
    bool _uncertain = false, _sendInFlight = false, _pairingBusy = false;
    bool _historyReady = false, _externalBusy = false;
    Request _request{};
    codex_watch::Transport *_transport = nullptr;
    lv_obj_t *_root = nullptr, *_scroll = nullptr, *_status = nullptr;
    lv_obj_t *_textarea = nullptr, *_keyboard = nullptr, *_ime = nullptr;
    lv_timer_t *_timer = nullptr;
    int _width = 400, _height = 400;
    int32_t _scrollY = 0;
    std::array<Binding, 32> _bindings{};
    size_t _bindingCount = 0;

    void switchView(View view);
    void setNotice(const char *text);
    void saveScroll();
    void clearHistory();
    void clearPending();
    void onAction(Action action, size_t index);
    void onTick();
    void applyList(const cJSON *result);
    void applyHistory(const cJSON *result);
    void applyEvents(const cJSON *result);
    void applyStart(const cJSON *result);
    void handleReply();
    bool request(codex_watch::Op op, std::string arg = {}, bool flag = false);
    bool send();
    void render();
    void renderList();
    void renderChat();
    void renderEditor();
    void renderApproval();
    void renderPair();
    void deleteKeyboard();
    lv_obj_t *makeScroll(int top, int bottom);
    void messageCard(const char *speaker, const std::string &text, uint32_t color);
    lv_obj_t *button(lv_obj_t *parent, const char *caption, int x, int y, int w, int h,
                     Action action, size_t index = 0, bool enabled = true, bool primary = false);
    lv_obj_t *label(lv_obj_t *parent, const char *text, int x, int y, int w,
                    uint32_t color, bool title = false, bool singleLine = false);
    static void onEvent(lv_event_t *event);
    static void onTimer(lv_timer_t *timer);
};

} // namespace esp_brookesia::apps
