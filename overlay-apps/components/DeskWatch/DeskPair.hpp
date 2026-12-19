// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stddef.h>

namespace desk {
// Loaded on a worker from the same pinned, LAN-only record used by DeskWatch.
struct Pair {
    char host[16]{};
    char endpoint[64]{};
    char auth[72]{};
    char ca[3200]{};
};
const char *loadPair(Pair &pair, char *scratch, size_t capacity);
}
