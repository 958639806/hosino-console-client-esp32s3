// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdint.h>

namespace desk {
enum class State : uint8_t { Unpaired, Ready, Importing, Connecting, Streaming, Error };

struct Info {
    State state = State::Unpaired;
    char host[64]{};
    char message[112]{};
    bool control = false;
    int fps = 0;
    int latency = 0;
};

// All public calls run on the GUI task; network, SD, NVS and JPEG run on a worker.
bool start();
void shutdown();
void connect();
void disconnect();
void importPair();
void forget();
Info info();
void view(int zoom, int cx, int cy, int fps);
bool click(int x, int y, bool right);

// A non-null result is one aligned 480 x 272 RGB565-LE bitmap. Keep it until
// LVGL and the synchronous display presenter are finished, then recycle once.
uint8_t *takeFrame();
void recycle(uint8_t *pixels);
} // namespace desk
