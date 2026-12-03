// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stddef.h>
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
bool hs_utf8_copy(char *out, size_t cap, const char *in, size_t n);
#ifdef __cplusplus
}
#endif
