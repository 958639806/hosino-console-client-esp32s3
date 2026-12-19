// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdint.h>

namespace star_speech {
enum class State : uint8_t { Preparing, Playing, Done, Error, Stopped };
struct Status {
    State state=State::Preparing;
    int part=0, total=0;
    bool truncated=false;
    char message[112]{};
};
// Only call after explicit consent. Copies at most 240 UTF-8 characters.
uint32_t start(const char *assistantReply); // 0 means unavailable/busy
Status status(uint32_t id);
void cancel(uint32_t id); // safe to call after completion
}
