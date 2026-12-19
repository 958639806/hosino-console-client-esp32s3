// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdint.h>

namespace station {
enum class Mode : uint8_t { Monitor, Deck };
enum class State : uint8_t { Connecting, Ready, Unpaired, Denied, Offline, Version, Error };
enum class Result : uint8_t { None, Pending, Ok, Denied, Changed, Unknown, Failed, Busy };
struct Stats {
    int cpu=-1, ram=-1, gpu=-1, temp=-1, down=-1, up=-1;
    int used=-1, total=-1, freq=-1, watts=-1, fps=-1;
};
struct Key { char name[32]{}; char icon[16]{}; uint32_t tag=0; };
struct Favorite { uint32_t signature=0; int slot=-1; };
struct Favorites { Favorite items[9]{}; };
struct Snapshot {
    uint32_t change=0, sample=0, rev=0, event=0;
    State state=State::Connecting;
    Result result=Result::None;
    char host[16]{}, message[112]{};
    Stats stats{};
    bool enabled=false;
    Key keys[27]{};
    Favorites favorites{};
    bool favorites_error=false;
};
// A lease belongs to one foreground view. Store Snapshot in PSRAM, not on the stack.
// Start also initiates the first load. Returns 0 on allocation failure.
uint32_t start(Mode mode);
void stop(uint32_t lease);
void refresh(uint32_t lease);
// Copies a fresh snapshot only if 'change' differs. Initialise the caller's change to 0 on start.
bool poll(uint32_t lease, Snapshot &out);
// Enqueues one action against the exact layout on screen. A rejected tap is never queued.
bool press(uint32_t lease, uint32_t rev, int page, int slot);
bool saveFavorites(uint32_t lease, uint32_t rev, const Favorites &list);
}
