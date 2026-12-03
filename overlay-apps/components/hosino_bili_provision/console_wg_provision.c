/* SPDX-License-Identifier: Apache-2.0 */
#include "console_wg_provision.h"
#include "provision_parser.h"

#include <string.h>

static int base64_digit(unsigned char digit)
{
    if (digit >= 'A' && digit <= 'Z') return digit - 'A';
    if (digit >= 'a' && digit <= 'z') return digit - 'a' + 26;
    if (digit >= '0' && digit <= '9') return digit - '0' + 52;
    if (digit == '+') return 62;
    if (digit == '/') return 63;
    return -1;
}

static bool valid_key(const char key[45])
{
    if (key[43] != '=' || key[44] != '\0') return false;
    unsigned partial = 0, bits = 0, nonzero = 0;
    for (size_t i = 0; i < 43; ++i) {
        const int digit = base64_digit((unsigned char)key[i]);
        if (digit < 0) return false;
        partial = (partial << 6) | (unsigned)digit;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            nonzero |= partial >> bits;
            partial &= (1u << bits) - 1;
        }
    }
    /* 43 sextets decode exactly 32 bytes with two zero padding bits. */
    return bits == 2 && partial == 0 && nonzero != 0;
}

static bool private_ipv4(const unsigned octet[4])
{
    return octet[0] == 10 || (octet[0] == 172 && octet[1] >= 16 && octet[1] <= 31)
        || (octet[0] == 192 && octet[1] == 168);
}

static bool valid_ipv4(const char text[16], bool inside_tunnel)
{
    unsigned octet[4] = {0};
    const char *cursor = text;
    const char *end = text + 16;
    for (size_t i = 0; i < 4; ++i) {
        if (cursor == end || *cursor < '0' || *cursor > '9') return false;
        const char *first = cursor;
        do {
            if (cursor - first >= 3 || (*first == '0' && cursor != first)) return false;
            octet[i] = octet[i] * 10 + (unsigned)(*cursor++ - '0');
        } while (cursor < end && *cursor >= '0' && *cursor <= '9');
        if (octet[i] > 255 || cursor == end || *cursor++ != (i < 3 ? '.' : '\0')) return false;
    }
    while (cursor < end) if (*cursor++) return false;
    if (inside_tunnel) return private_ipv4(octet);
    return !private_ipv4(octet) && octet[0] != 0 && octet[0] != 127 && octet[0] < 224
        && !(octet[0] == 169 && octet[1] == 254);
}

bool hosino_console_wg_validate(const hosino_console_wg_profile_t *profile)
{
    return profile && profile->port && valid_key(profile->private_key) && valid_key(profile->public_key)
        && memcmp(profile->private_key, profile->public_key, sizeof(profile->public_key)) != 0
        && valid_ipv4(profile->endpoint, false) && valid_ipv4(profile->address, true)
        && valid_ipv4(profile->target, true) && strcmp(profile->address, profile->target) != 0;
}

static bool read_word(const char **cursor, char *out, size_t capacity, char delimiter)
{
    size_t length = 0;
    const char *text = *cursor;
    while (*text && *text != delimiter && *text != '\r') {
        if ((unsigned char)*text < 33 || (unsigned char)*text > 126 || length + 1 >= capacity) return false;
        out[length++] = *text++;
    }
    if (!length || (delimiter && *text != delimiter)) return false;
    out[length] = '\0';
    *cursor = text + (delimiter ? 1 : 0);
    return true;
}

static bool valid_id(const char *id)
{
    for (size_t i = 0; i < HOSINO_WG_REQUEST_ID_SIZE - 1; ++i) {
        if ((id[i] < '0' || id[i] > '9') && (id[i] < 'a' || id[i] > 'f')) return false;
    }
    return true;
}

static bool end_of_line(const char *cursor)
{
    if (*cursor == '\r') ++cursor;
    return *cursor == '\0';
}

bool hosino_console_wg_sync_id(const char *line, char request_id[HOSINO_WG_REQUEST_ID_SIZE])
{
    bili_provision_clear(request_id, HOSINO_WG_REQUEST_ID_SIZE);
    const size_t prefix = sizeof(HOSINO_WG_SYNC_PREFIX) - 1;
    if (strncmp(line, HOSINO_WG_SYNC_PREFIX, prefix) != 0) return false;
    const char *cursor = line + prefix;
    if (read_word(&cursor, request_id, HOSINO_WG_REQUEST_ID_SIZE, '\0')
        && valid_id(request_id) && end_of_line(cursor)) return true;
    bili_provision_clear(request_id, HOSINO_WG_REQUEST_ID_SIZE);
    return false;
}

bool hosino_console_wg_frame(const char *line, hosino_console_wg_profile_t *profile,
                             char request_id[HOSINO_WG_REQUEST_ID_SIZE])
{
    bili_provision_clear(profile, sizeof(*profile));
    bili_provision_clear(request_id, HOSINO_WG_REQUEST_ID_SIZE);
    const size_t prefix = sizeof(HOSINO_WG_CONFIG_PREFIX) - 1;
    if (strncmp(line, HOSINO_WG_CONFIG_PREFIX, prefix) != 0) return false;
    const char *cursor = line + prefix;
    char port[6] = {0};
    if (!read_word(&cursor, request_id, HOSINO_WG_REQUEST_ID_SIZE, ' ') || !valid_id(request_id)) {
        bili_provision_clear(request_id, HOSINO_WG_REQUEST_ID_SIZE);
        return false;
    }
    if (!read_word(&cursor, profile->private_key, sizeof(profile->private_key), ' ')
        || !read_word(&cursor, profile->public_key, sizeof(profile->public_key), ' ')
        || !read_word(&cursor, profile->endpoint, sizeof(profile->endpoint), ' ')
        || !read_word(&cursor, profile->address, sizeof(profile->address), ' ')
        || !read_word(&cursor, profile->target, sizeof(profile->target), ' ')
        || !read_word(&cursor, port, sizeof(port), '\0') || !end_of_line(cursor) || port[0] == '0') goto invalid;
    unsigned value = 0;
    for (size_t i = 0; port[i]; ++i) {
        if (port[i] < '0' || port[i] > '9') goto invalid;
        value = value * 10 + (unsigned)(port[i] - '0');
    }
    if (value > UINT16_MAX) goto invalid;
    profile->port = (uint16_t)value;
    if (hosino_console_wg_validate(profile)) return true;
invalid:
    bili_provision_clear(profile, sizeof(*profile));
    return false;
}
