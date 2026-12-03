// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "lvgl.h"
#include "hosino_console_client.hpp"
#include "hosino_buttons.h"
#include "systems/phone/esp_brookesia_phone_app.hpp"

namespace esp_brookesia::apps {

class HosinoConsole final : public systems::phone::App {
public:
    HosinoConsole();
    ~HosinoConsole();
    bool run() override;
protected:
    bool init() override;
    bool deinit() override;
    bool back() override;
    bool close() override;
    bool pause() override;
    bool resume() override;
    bool cleanResource() override;
private:
    enum class View { Chat, ChatMenu, ChatSearchResults, ChatSearchPreview, Shortcuts, KeyPicker, Voice, Sessions, Manage, SessionAdmin, SessionProperties, SessionModels,
                      SessionThinking, ConfirmTune, Overview, FeatureStatus, Channels, SessionGroups, Cron, CronList, CronRuns, Asr, Models, Usage, UsageCost, Memory,
                      Edit, SendOptions, ConfirmSend, ReviewSend, Pairing, DeviceIdentity, ForgetDevice, Image };
    enum class EditKind { Password, Message, Memory, SessionSearch, SessionName, SessionAlias, ChatSearch };
    enum class SendMode { DeviceAI, ChannelAI, DirectQQ };
    enum class InputMode { Chinese, English, Number };
    enum class ViewMotion : int8_t { None = 0, Forward = 1, Back = -1 };
    enum class KeyAction : uint8_t { None, Back, Menu, Compose, Voice, Sessions, Manage, Search, Latest, Count };
    enum class Action {
        Chat, Manage, Login, Logout, Sessions, CreateSession, SelectSession, SessionSearch, SessionFilter, Refresh, Prev, Next,
        Compose, ChatMenu, Voice, Abort, SessionAdmin, Overview, Cron, Asr, Models, Usage, Memory, Search, Back,
        SessionProperties, RenameSession, PickModel, ChooseModel, PickThinking, ChooseThinking, ConfirmTune, UsageCost, CostRange,
        OlderHistory, LatestHistory, Image, PreviousImage, NextImage,
        ChatSearch, OpenChatMatch, QuoteChatMatch, CronList, CronRuns, Features, Channels, SessionGroups,
        EditAccept, Chinese, English, Number, PasswordVisibility,
        Shortcuts, KeyPick, KeySet, KeyReset, KeySave, VoiceFinish, VoiceCancel, RememberLogin,
        SendOptions, ChooseDeviceAI, ChooseChannelAI, ChooseDirectQQ, ConfirmSend, ReviewSend, ResolveSend, PairStart, PairCancel, DeviceIdentity, ForgetDevice, ConfirmForgetDevice,
    };
    struct Binding { HosinoConsole *owner; Action action; unsigned index; lv_obj_t *object; bool enabled; };
    static constexpr unsigned kBindings = 40;
    Binding _bindings[kBindings] = {};
    unsigned _bindingCount = 0;
    hosino_console::Client *_client = nullptr;
    hosino_console::Snapshot *_snapshot = nullptr;
    hosino_console::Command *_command = nullptr;
    lv_obj_t *_screen = nullptr, *_root = nullptr, *_status = nullptr, *_list = nullptr;
    lv_obj_t *_textarea = nullptr, *_keyboard = nullptr, *_ime = nullptr;
    lv_obj_t *_voiceElapsed = nullptr, *_pairCountdown = nullptr;
    lv_obj_t *_chatFirstBody = nullptr, *_chatAnchorBody = nullptr;
    lv_obj_t *_tabIndicator = nullptr;
    int32_t _tabX = 0, _tabTargetX = -1;
    static void moveTabIndicator(void *owner, int32_t x);
    void resetTabIndicator();
    hosino_console::Preview _image{};
    lv_obj_t *_imageWidget=nullptr;
    lv_image_dsc_t _imageDesc{};
    char _imageTag[25]{}, _imageSession[hosino_console::kSessionKeySize]{};
    unsigned _imageIndex=0, _imageCount=0;
    uint32_t _imageRequest=0;
    bool _imageFailed=false;
    struct CachedBody { lv_obj_t *label=nullptr; lv_draw_buf_t buffer{}; lv_image_dsc_t image{}; };
    CachedBody _cachedBodies[8]{};
    lv_obj_t *_messageBodies[hosino_console::kMessageCount]{};
    void clearChatCache();
    void cacheVisibleBody();
    void releaseImage();
    void renderImage();
    void requestImage(unsigned index);
    lv_obj_t *_passwordInfo = nullptr, *_passwordReveal = nullptr;
    char _passwordKeys[18][2] = {};
    const char *_passwordMap[28] = {};
    lv_buttonmatrix_ctrl_t _passwordControls[24] = {};
    unsigned _passwordPage = 0;
    bool _passwordVisible = false;
    lv_timer_t *_timer = nullptr;
    lv_timer_t *_buttonTimer = nullptr;
    KeyAction _keyActions[3] = {KeyAction::Menu, KeyAction::Back, KeyAction::Voice};
    KeyAction _savedKeyActions[3] = {KeyAction::Menu, KeyAction::Back, KeyAction::Voice};
    bool _keysLoaded = false, _keysDirty = false, _buttonsReady = false;
    unsigned _editingKey = 0;
    View _shortcutBack = View::ChatMenu;
    char _keyNotice[160] = {};
    View _view = View::Chat, _nextView = View::Chat;
    ViewMotion _viewMotion = ViewMotion::None;
    View _sessionsBack = View::Chat, _sessionNameBack = View::Sessions;
    View _deviceBack = View::ChatMenu;
    View _searchEditorBack = View::Chat;
    bool _modelForNewSession = false;
    uint16_t _costDays = 30;
    hosino_console::SessionTuneField _tuneField = hosino_console::SessionTuneField::Label;
    char _newSessionName[96] = {};
    char _newSessionModel[192] = {};
    char _newSessionModelName[96] = {};
    char _tuneValue[192] = {};
    char _tuneKey[hosino_console::kSessionKeySize] = {};
    EditKind _edit = EditKind::Message;
    InputMode _inputMode = InputMode::Chinese, _nextInputMode = InputMode::Chinese;
    bool _foreground = false, _viewPending = false, _inputPending = false;
    bool _renderPending = false, _authedBefore = false;
    bool _clientReady = false, _closingClient = false;
    bool _requestPending = false, _noticeIsLogin = false;
    hosino_console::CommandType _pendingType = hosino_console::CommandType::RefreshStatus;
    uint32_t _nextRequestId = 0, _pendingRequestId = 0, _sentRequestId = 0;
    char _sentDraft[hosino_console::kCommandTextSize] = {};
    char _sentSession[hosino_console::kSessionKeySize] = {};
    char _selectingKey[hosino_console::kSessionKeySize] = {};
    SendMode _sendMode = SendMode::DeviceAI;
    char _confirmText[hosino_console::kCommandTextSize] = {};
    char _confirmSession[hosino_console::kSessionKeySize] = {};
    char _confirmDeviceId[96] = {};
    bool _voiceAwaiting = false;
    uint32_t _voiceResultSeen = 0;
    char _voiceKey[hosino_console::kSessionKeySize] = {};
    bool _followChat = true;
    bool _olderOnScrollEnd = false;
    uint32_t _renderedHistoryPage = 0;
    uint8_t _anchorPrependCount = 0;
    int32_t _chatScrollY = 0, _chatAnchorTop = 0;
    int32_t _searchReturnScroll = 0, _searchResultsScroll = 0;
    bool _searchReturnFollow = true, _returnFromSearch = false;
    unsigned _chatMatch = 0;
    char _cronRunsId[hosino_console::kCronJobIdSize] = {};
    char _cronRunsName[96] = {};
    char _activeChatQuery[128] = {};
    char _chatSearchKey[hosino_console::kSessionKeySize] = {};
    uint32_t _nextClientAttempt = 0;
    uint64_t _renderedContent = 0;
    int _width = 400, _height = 364;
    int32_t _savedScroll = 0;
    char _draft[hosino_console::kCommandTextSize] = {};
    char _query[hosino_console::kCommandTextSize] = {};
    char _editSession[hosino_console::kSessionKeySize] = {};
    char _notice[160] = {};

    bool canNavigate() const;
    bool pendingWrite() const;
    const char *pendingWriteStatus() const;
    bool selectionReady() const;
    bool canResolveSend() const;
    bool canStartPairing() const;
    bool canForgetDevice() const;
    void cancelPairingUi();
    bool actionBlocked(Action action) const;
    uint64_t contentSignature() const;
    void refreshControls();
    void acceptSentDraft();
    bool ensureClient();
    void destroyUi();
    void destroyKeyboard();
    void wipeEditor();
    void preserveEditor();
    void queueView(View view, ViewMotion motion = ViewMotion::Forward);
    void showEditor(EditKind kind);
    void render();
    void renderNavigation();
    void renderChat(int y);
    void restoreChatScroll();
    void renderChatSearch(bool preview);
    void returnToChatFromSearch();
    void renderChatMenu();
    void renderShortcuts();
    void renderKeyPicker();
    void updateShortcutEdits();
    static const char *keyCaption(KeyAction action);
    void loadShortcuts();
    void saveShortcuts();
    void onHardwareButton(hosino_button_id_t button);
    void onVoiceRequested();
    void renderVoice();
    void renderSessions(int y);
    void renderManage(int y);
    void renderDetail(int y);
    void renderSessionProperties();
    void renderSessionModels();
    void renderSessionThinking();
    void renderTuneConfirmation();
    void renderEditor();
    void renderSendOptions();
    void renderSendConfirmation();
    void renderSendReview();
    void renderPairing();
    void renderDeviceIdentity(bool confirm);
    void renderPasswordEditor();
    void updatePasswordKeyboard();
    void onPasswordKey(unsigned index);
    void createKeyboard(InputMode mode);
    void update();
    void onAction(Action action, unsigned index);
    void reviewTune(hosino_console::SessionTuneField field, const char *value);
    bool submit(hosino_console::CommandType type, const char *text = nullptr, unsigned index = 0,
                hosino_console::SessionFilter sessionFilter = hosino_console::SessionFilter::All);
    void setNotice(const char *text);
    lv_obj_t *label(lv_obj_t *parent, const char *text, int x, int y, int w,
                    const lv_font_t *font, uint32_t color = 0xf4f5f7);
    lv_obj_t *button(lv_obj_t *parent, const char *text, int x, int y, int w, int h,
                     Action action, unsigned index = 0, bool enabled = true, bool accent = false);
    lv_obj_t *scrollList(int y, int bottomReserve);
    void detailCard(lv_obj_t *parent, const char *title, const char *body, bool secondary = false);
    static void eventCallback(lv_event_t *event);
    static void chatScrollEndCallback(lv_event_t *event);
    static void keyboardCallback(lv_event_t *event);
    static void timerCallback(lv_timer_t *timer);
    static void buttonTimerCallback(lv_timer_t *timer);
};

} // namespace esp_brookesia::apps
