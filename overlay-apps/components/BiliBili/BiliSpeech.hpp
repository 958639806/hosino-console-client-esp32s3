// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>

namespace hosino_console { class Client; struct Snapshot; }

namespace esp_brookesia::apps {

class BiliSpeech {
public:
    enum class State { Idle, Connecting, Preparing, Recording, Recognizing, Ready, Error };

    BiliSpeech() = default;
    ~BiliSpeech();
    BiliSpeech(const BiliSpeech &) = delete;
    BiliSpeech &operator=(const BiliSpeech &) = delete;

    bool start();
    State poll();
    void finish();
    void cancel();
    bool take(char *out, size_t capacity);
    const char *message() const { return _message; }

private:
    void fail(const char *);
    void release();

    hosino_console::Client *_client = nullptr;
    hosino_console::Snapshot *_snapshot = nullptr;
    State _state = State::Idle;
    int64_t _connectDeadline = 0;
    char _message[160]{};
};

}
