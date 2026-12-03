/* Host check for the same-origin contract shared by the player and HTTP layer. */
#include <assert.h>
#include "hosino_network_policy.h"
int main(void) {
    const char *ticket="https://a.example/ncm/v1/relay/0123456789abcdef0123456789abcdef/audio.mp3";
    assert(!hosino_ncm_relay_mime(ticket));
    assert(!hosino_music_bind("http://a.example/bili"));
    assert(!hosino_music_bind("https://a.example@b.example/bili"));
    assert(!hosino_music_bind("https://a.example/bili?query"));
    assert(hosino_music_bind("https://a.example/bili"));
    assert(!strcmp(hosino_music_base(),"https://a.example/ncm"));
    assert(hosino_music_bind("https://a.example/bili"));
    assert(!hosino_music_bind("https://other.example/bili"));
    assert(!strcmp(hosino_ncm_relay_mime(ticket),"audio/mpeg"));
    assert(!hosino_ncm_relay_mime("https://a.example.evil.example/ncm/v1/relay/0123456789abcdef0123456789abcdef/audio.mp3"));
    assert(!hosino_ncm_relay_mime("https://a.example/ncm/v1/relay/1/audio.mp3"));
    return 0;
}
