// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "dy_control.hpp"

namespace dy::library {
enum class Shelf : uint8_t { Likes, Later, Recent };
struct Prefs {
    Profile quality = Profile::Standard;
    bool autoNext = true;
    bool resume = true;
};

// Call from the UI task. Reading and writing the TF card happens off the UI
// task. In the absence of a usable card the current boot keeps an in-RAM copy.
void init();
bool ready();
bool persistent();
void flush();
void shutdown();

// Newest first, 16 items per shelf. set() reports success, not membership.
bool contains(Shelf shelf, const char *id);
bool set(Shelf shelf, const Item &clip, bool enabled);
int list(Shelf shelf, Item *out, int limit);
void clear(Shelf shelf);
void remember(const Item &clip, uint32_t positionMs);
uint32_t position(const char *id);

void search(const char *query);
int searches(char out[][104], int limit);
void clearSearches();
Prefs prefs();
void savePrefs(Prefs value);
} // namespace dy::library
