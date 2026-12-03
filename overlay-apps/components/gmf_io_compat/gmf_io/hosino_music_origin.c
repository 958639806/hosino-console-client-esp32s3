/* SPDX-License-Identifier: Apache-2.0 */
#include "hosino_network_policy.h"
#include <stdatomic.h>

/* Publish once per boot: a pending cover, form or audio request can never
 * observe a new origin with credentials from the previous endpoint. */
static char base[256];
static atomic_uint state;

const char *hosino_music_base(void)
{
    return atomic_load_explicit(&state, memory_order_acquire) == 2 ? base : NULL;
}

bool hosino_music_bind(const char *bili)
{
    if (!bili || strncmp(bili, "https://", 8)) return false;
    const char *path = strchr(bili + 8, '/');
    if (!path || strcmp(path, "/bili") || path <= bili + 8) return false;
    const size_t n = (size_t)(path - bili);
    if (n + sizeof("/ncm") > sizeof(base)) return false;
    for (const char *p=bili+8; p<path; ++p) {
        const char c=*p;
        if (!((c>='0'&&c<='9')||(c>='a'&&c<='z')||(c>='A'&&c<='Z')||c=='.'||c=='-'||c==':')) return false;
    }
    unsigned expected = 0;
    if (atomic_compare_exchange_strong(&state, &expected, 1)) {
        memcpy(base,bili,n);
        memcpy(base+n,"/ncm",sizeof("/ncm"));
        atomic_store_explicit(&state,2,memory_order_release);
        return true;
    }
    return expected == 2 && strlen(base) == n+4 && !memcmp(base,bili,n);
}
