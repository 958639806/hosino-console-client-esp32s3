/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <strings.h>

/* Local filenames aid TF diagnostics. Transport URIs may contain signed
 * paths or queries even when no Authorization header is used. */
static inline bool hosino_media_log_local_path(const char *url)
{
    return url && (!strncasecmp(url, "file:", 5) || strstr(url, "://") == NULL);
}
static inline const char *hosino_media_log_uri(const char *url)
{
    return !url ? "(null)" : hosino_media_log_local_path(url) ? url : "(redacted)";
}

/* /source issues an opaque, short-lived playback ticket for one media file.
 * Require the exact origin and two fixed path segments; never parse a signed
 * route as a generic proxy target or forward an account/device credential. */
#ifdef __cplusplus
extern "C" {
#endif
bool hosino_music_bind(const char *paired_bili_base);
const char *hosino_music_base(void);
#ifdef __cplusplus
}
#endif
static inline const char *hosino_ncm_relay_mime(const char *url)
{
    const char *base = hosino_music_base();
    if (!base || !url) return NULL;
    size_t n = strlen(base);
    if (strncmp(url,base,n) || strncmp(url+n,"/v1/relay/",10)) return NULL;
    const char *p = url+n+10;
    for (unsigned i = 0; i < 32; ++i, ++p)
        if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f'))) return NULL;
    if (strcmp(p, "/audio.mp3") == 0) return "audio/mpeg";
    if (strcmp(p, "/audio.flac") == 0) return "audio/flac";
    return NULL;
}
/* Signed NetEase media URLs use a numbered CDN host. Account cookies are
 * sent only to music.163.com by the catalog client, never by this reader. */
static inline bool hosino_ncm_audio_url(const char *url)
{
    if (!url || strncmp(url, "https://m", 9)) return false;
    const char *p = url + 9;
    if (*p < '0' || *p > '9') return false;
    while (*p >= '0' && *p <= '9') ++p;
    if (strncmp(p, ".music.126.net/", 15)) return false;
    for (; *p; ++p)
        if ((unsigned char)*p <= 32 || *p == '\\' || *p == '#') return false;
    return true;
}
static inline size_t hosino_network_length(const char *value, size_t limit)
{
    size_t n = 0;
    while (n < limit && value[n]) ++n;
    return n;
}

static inline bool hosino_network_path_plain(const char *path)
{
    const char *segment = path;
    for (const char *p = path;; ++p) {
        const unsigned char c = (unsigned char)*p;
        if (c == '/' || c == 0) {
            const size_t n = (size_t)(p - segment);
            if ((n == 1 && segment[0] == '.') ||
                (n == 2 && segment[0] == '.' && segment[1] == '.')) return false;
            segment = p + 1;
        }
        if (c == 0) break;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '/' || c == '_' || c == '-' || c == '.')) return false;
    }
    return true;
}

/* Managed bridge URLs are deliberately simple: HTTPS, an exact configured
 * base path, and opaque unescaped stream paths. No credentials in a URL. */
static inline bool hosino_network_url_allowed(const char *url, const char *base)
{
    if (!url || !base || strncmp(base, "https://", 8) != 0) return false;
    const size_t n = hosino_network_length(base, 512), m = hosino_network_length(url, 512);
    if (n <= 8 || n >= 512 || m <= n || m >= 512 || base[n - 1] == '/' ||
        strncmp(url, base, n) != 0 || url[n] != '/') return false;
    const char *end = strchr(base + 8, '/');
    if (!end) end = base + n;
    if (end == base + 8) return false;
    for (const char *p = base + 8; p < end; ++p) {
        const unsigned char c = (unsigned char)*p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '.' || c == '-' || c == ':')) return false;
    }
    for (const char *p = base; *p; ++p)
        if ((unsigned char)*p <= 32 || (unsigned char)*p >= 127 || strchr("?#@%\\", *p)) return false;
    for (const char *p = url + n; *p; ++p)
        if ((unsigned char)*p <= 32 || (unsigned char)*p >= 127 || strchr("?#@%\\", *p)) return false;
    return hosino_network_path_plain(end) && hosino_network_path_plain(url + (end - base));
}

static inline bool hosino_network_token_valid(const char *token)
{
    if (!token) return false;
    const size_t n = hosino_network_length(token, 193);
    if (n < 24 || n > 192) return false;
    for (size_t i = 0; i < n; ++i)
        if ((unsigned char)token[i] <= 32 || (unsigned char)token[i] >= 127) return false;
    return true;
}
