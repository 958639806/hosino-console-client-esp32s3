// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "dy_control.hpp"

namespace dy {
struct HgNote {
    char sid[20]{};
    uint32_t ms=0;
    uint16_t episode=0;
    char text[104]{};
};

// All calls are from the UI task. No NVS operations run on that task.
// First call starts loading. Edits return false until loading succeeds.
bool hgJournalReady();
bool hgLiked(const char *sid);
bool hgToggleLike(const Item &v);
int hgLikes(Item *out,int limit);
int hgNotes(const char *sid,HgNote *out,int limit);
bool hgAddNote(const HgNote &note);
bool hgRemoveNote(const HgNote &note);
} // namespace dy
