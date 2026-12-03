// SPDX-License-Identifier: Apache-2.0
#include "BiliSpeech.hpp"

#include <cstdio>
#include <cstring>

#include "esp_timer.h"
#include "hosino_console_client.hpp"

namespace esp_brookesia::apps {

using hosino_console::Client;
using hosino_console::VoiceState;

BiliSpeech::~BiliSpeech()
{
    release();
}

bool BiliSpeech::start()
{
    if (_state != State::Idle && _state != State::Error) return false;
    _snapshot = Client::allocSnapshot();
    if (_snapshot) _client = Client::createVoiceInput();
    if (!_client) {
        fail("语音输入内存不足，请稍后重试");
        return false;
    }
    _client->setForeground(true);
    _state = State::Connecting;
    _connectDeadline = esp_timer_get_time() + 18000000;
    std::snprintf(_message, sizeof(_message), "%s", "正在连接星野语音服务");
    return true;
}

BiliSpeech::State BiliSpeech::poll()
{
    if (!_client) return _state;
    if (!_client->copySnapshot(*_snapshot)) return _state;
    if (_state == State::Connecting) {
        if (_snapshot->authed) {
            hosino_console::Command command{};
            command.type = hosino_console::CommandType::TranscribeMic;
            if (_client->submit(command) == ESP_OK) {
                _state = State::Preparing;
                std::snprintf(_message, sizeof(_message), "%s", "正在准备麦克风");
            } else {
                fail("暂时无法启动语音输入，请重试");
            }
        } else if (esp_timer_get_time() >= _connectDeadline) {
            fail("请先在星野控制台完成设备配对或记住登录");
        }
        return _state;
    }
    switch (_snapshot->voice_state) {
    case VoiceState::Idle: return _state;
    case VoiceState::Preparing: _state = State::Preparing; break;
    case VoiceState::Recording: _state = State::Recording; break;
    case VoiceState::Uploading: _state = State::Recognizing; break;
    case VoiceState::Ready: _state = State::Ready; break;
    case VoiceState::Cancelled:
    case VoiceState::Error:
        fail(_snapshot->status[0] ? _snapshot->status : "语音识别失败，请重试");
        return _state;
    }
    const char *message = _state == State::Recording ? "正在录音，最长 15 秒" : _snapshot->status;
    std::snprintf(_message, sizeof(_message), "%s", message);
    return _state;
}

void BiliSpeech::finish()
{
    if (_client && _state == State::Recording) _client->stopVoice(false);
}

void BiliSpeech::cancel()
{
    release();
    _state = State::Idle;
    _message[0] = '\0';
}

bool BiliSpeech::take(char *out, size_t capacity)
{
    if (_state != State::Ready || !_snapshot || !out || capacity == 0) return false;
    const size_t size = std::strlen(_snapshot->voice_text);
    if (!size || size >= capacity) {
        std::snprintf(_message, sizeof(_message), "%s", "输入框空间不足，请删减原文或取消本次语音");
        return false;
    }
    std::memcpy(out, _snapshot->voice_text, size + 1);
    cancel();
    return true;
}

void BiliSpeech::fail(const char *message)
{
    std::snprintf(_message, sizeof(_message), "%s", message);
    release();
    _state = State::Error;
}

void BiliSpeech::release()
{
    if (_client) {
        _client->stopVoice(true);
        _client->release();
        _client = nullptr;
    }
    if (_snapshot) {
        Client::freeSnapshot(_snapshot);
        _snapshot = nullptr;
    }
}

}
