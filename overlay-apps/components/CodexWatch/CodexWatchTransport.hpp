// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <atomic>
#include <cstddef>
#include "esp_http_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace codex_watch {

enum class Op { List, History, Start, Events, Interrupt, Approve, Import, Forget };
enum class LocalResult { None, Unpaired, MissingFile, BadPairing, Saved, Forgotten, StorageError, NetworkError };

class Transport {
public:
    static Transport *create();
    // The task owns the instance. Release requests asynchronous cleanup.
    void release();
    bool submit(Op op, const char *json);
    bool idle() const;
    struct Reply {
        Op op = Op::List;
        LocalResult local = LocalResult::None;
        int status = 0;
        size_t length = 0;
        char body[16 * 1024 + 1] = {};
    };
    const Reply *reply() const;
    void consume();

private:
    enum class State { Idle, Running, Ready };
    static constexpr size_t kPairFileSize = 4096;
    struct Pair {
        char endpoint[220] = {};
        char auth[72] = {};
        char caPem[3200] = {};
    };

    Transport() = default;
    void run();
    void perform();
    void importPairing();
    void forgetPairing();
    void loadPairing();
    bool parsePairing(const char *json, size_t size);
    void closeHttp();
    static void taskMain(void *arg);
    static esp_err_t httpEvent(esp_http_client_event_t *event);

    std::atomic<State> _state{State::Idle};
    TaskHandle_t _task = nullptr;
    Pair _pair, _candidate;
    char _pairFile[kPairFileSize + 1] = {};
    char _body[8192 + 1] = {};
    Reply _reply;
    esp_http_client_handle_t _http = nullptr;
    bool _overflow = false, _sawHeader = false;
};

} // namespace codex_watch
