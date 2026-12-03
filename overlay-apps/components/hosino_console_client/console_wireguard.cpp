// SPDX-License-Identifier: Apache-2.0
#include "console_wireguard.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <ctime>
#include <new>
#include "console_protocol.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "hosino_console_wg_profile.h"
#include "lwip/ip.h"
#include "lwip/tcpip.h"
#include "lwip/timeouts.h"
#include "mbedtls/sha256.h"
#include "nvs.h"
#include "wireguard-platform.h"
#include "wireguardif.h"

namespace hosino_console {
namespace {

constexpr char kTag[] = "hosino_wg";
constexpr char kWifiStation[] = "WIFI_STA_DEF";
constexpr uint16_t kTunnelMtu = 1280;
constexpr int64_t kHandshakeTimeoutUs = 8000000;
constexpr uint32_t kPollMs = 100;
constexpr std::time_t kMinClock = 1704067200; // 2024-01-01 UTC

// Only the TCP/IP thread accesses the active tunnel. Wi-Fi restart can
// re-register the same STA netif under a different lwIP interface index.
struct Tunnel {
    struct netif interface{};
    uint8_t fingerprint[32]{};
    u8_t peer = WIREGUARDIF_INVALID_INDEX;
    u8_t wifi_index = NETIF_NO_INDEX;
    bool crypto_initialized = false;
    bool profile_configured = false;
    bool handshake_reported = false;
};
Tunnel s_tunnel;

struct Request {
    hosino_console_wg_profile_t profile{};
    WireGuardRoute route{};
    int64_t deadline = 0;
    esp_err_t result = ESP_FAIL;
    SemaphoreHandle_t ready = nullptr;
    std::atomic_uint references{1};
    std::atomic_bool cancelled{false};

    ~Request() {
        hs_secure_zero(&profile, sizeof(profile));
        if (ready) vSemaphoreDelete(ready);
    }
};

void release(Request *request)
{
    if (request->references.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        request->~Request();
        heap_caps_free(request);
    }
}

void finish(Request *request, esp_err_t result)
{
    hs_secure_zero(&request->profile, sizeof(request->profile));
    request->result = result;
    xSemaphoreGive(request->ready);
    release(request);
}

bool parse_ipv4(const char *text, ip4_addr_t &address)
{
    struct in_addr ipv4{};
    if (inet_pton(AF_INET, text, &ipv4) != 1 || ipv4.s_addr == 0) return false;
    ip4_addr_set_u32(&address, ipv4.s_addr);
    return true;
}

void remove_tunnel()
{
    if (s_tunnel.peer != WIREGUARDIF_INVALID_INDEX) {
        wireguardif_disconnect(&s_tunnel.interface, s_tunnel.peer);
        wireguardif_remove_peer(&s_tunnel.interface, s_tunnel.peer);
        s_tunnel.peer = WIREGUARDIF_INVALID_INDEX;
    }
    wireguardif_shutdown(&s_tunnel.interface);
    netif_remove(&s_tunnel.interface);
    wireguardif_fini(&s_tunnel.interface);
    s_tunnel.interface = {};
    s_tunnel.wifi_index = NETIF_NO_INDEX;
    s_tunnel.handshake_reported = false;
}

esp_err_t start_tunnel(const hosino_console_wg_profile_t &profile, u8_t wifi_index)
{
    ip4_addr_t client{}, target{}, endpoint{};
    if (!parse_ipv4(profile.address, client) || !parse_ipv4(profile.target, target) ||
        !parse_ipv4(profile.endpoint, endpoint) || ip4_addr_cmp(&client, &target) ||
        ip4_addr_cmp(&client, &endpoint) || ip4_addr_cmp(&target, &endpoint) || !profile.port) {
        return ESP_ERR_INVALID_ARG;
    }

    const auto *bytes = reinterpret_cast<const unsigned char *>(&profile);
    uint8_t fingerprint[32]{};
    if (mbedtls_sha256(bytes, sizeof(profile), fingerprint, 0) != 0) return ESP_FAIL;
    // A profile update takes effect on restart. No socket can silently
    // route over a tunnel made with different credentials or addresses.
    if (s_tunnel.profile_configured && memcmp(s_tunnel.fingerprint, fingerprint, sizeof(fingerprint)) != 0) {
        return ESP_ERR_INVALID_VERSION;
    }
    if (s_tunnel.peer != WIREGUARDIF_INVALID_INDEX) {
        if (s_tunnel.wifi_index == wifi_index) return ESP_OK;
        remove_tunnel();
    }

    if (!s_tunnel.crypto_initialized) {
        const esp_err_t error = wireguard_platform_init();
        if (error != ESP_OK) return error;
        s_tunnel.crypto_initialized = true;
    }
    struct wireguardif_init_data init{};
    init.private_key = profile.private_key;
    init.listen_port = 0; // lwIP allocates an ephemeral source port.
    ip4_addr_t mask{};
    IP4_ADDR(&mask, 255, 255, 255, 255);
    // ESP-IDF's IPv4 change callback expects esp_netif-owned state. Register
    // this raw interface with zero addresses to avoid that callback, then
    // install its fixed IPv4 configuration before bringing it up.
    if (!netif_add(&s_tunnel.interface, nullptr, nullptr, nullptr, &init, wireguardif_init, ip_input)) {
        return ESP_ERR_NO_MEM;
    }
    ip_addr_copy_from_ip4(s_tunnel.interface.ip_addr, client);
    ip_addr_copy_from_ip4(s_tunnel.interface.netmask, mask);
    s_tunnel.interface.mtu = kTunnelMtu;
    struct wireguardif_peer peer{};
    wireguardif_peer_init(&peer);
    peer.public_key = profile.public_key;
    ip_addr_copy_from_ip4(peer.allowed_ip, target);
    ip_addr_copy_from_ip4(peer.allowed_mask, mask);
    ip_addr_copy_from_ip4(peer.endpoint_ip, endpoint);
    peer.endport_port = profile.port;

    const err_t result = wireguardif_add_peer(&s_tunnel.interface, &peer, &s_tunnel.peer);
    if (result != ERR_OK || wireguardif_connect(&s_tunnel.interface, s_tunnel.peer) != ERR_OK) {
        remove_tunnel();
        return result == ERR_MEM ? ESP_ERR_NO_MEM : ESP_ERR_INVALID_ARG;
    }
    netif_set_up(&s_tunnel.interface);
    memcpy(s_tunnel.fingerprint, fingerprint, sizeof(fingerprint));
    s_tunnel.profile_configured = true;
    s_tunnel.wifi_index = wifi_index;
    ESP_LOGI(kTag, "WireGuard interface initialized (UDP port %u)", profile.port);
    return ESP_OK;
}

u8_t wifi_interface_index()
{
    auto *station = esp_netif_get_handle_from_ifkey(kWifiStation);
    esp_netif_ip_info_t ip{};
    if (!station || !esp_netif_is_netif_up(station) ||
        esp_netif_get_ip_info(station, &ip) != ESP_OK || ip.ip.addr == 0) {
        return NETIF_NO_INDEX;
    }
    const int index = esp_netif_get_netif_impl_index(station);
    return index > 0 && index <= UINT8_MAX ? static_cast<u8_t>(index) : NETIF_NO_INDEX;
}

void poll_handshake(void *context)
{
    auto *request = static_cast<Request *>(context);
    if (request->cancelled.load(std::memory_order_acquire) ||
        wifi_interface_index() != s_tunnel.wifi_index) {
        finish(request, ESP_ERR_INVALID_STATE);
        return;
    }
    if (wireguardif_peer_is_up(&s_tunnel.interface, s_tunnel.peer, nullptr, nullptr) == ERR_OK) {
        auto *name = request->route.interface.ifr_name;
        const bool found = netif_index_to_name(netif_get_index(&s_tunnel.interface), name);
        if (found && !s_tunnel.handshake_reported) {
            ESP_LOGI(kTag, "WireGuard peer established on %s", name);
            s_tunnel.handshake_reported = true;
        }
        finish(request, found ? ESP_OK : ESP_ERR_INVALID_STATE);
        return;
    }
    if (esp_timer_get_time() >= request->deadline) {
        finish(request, ESP_ERR_TIMEOUT);
        return;
    }
    sys_timeout(kPollMs, poll_handshake, request);
}

void begin_handshake(void *context)
{
    auto *request = static_cast<Request *>(context);
    const u8_t wifi_index = wifi_interface_index();
    if (request->cancelled.load(std::memory_order_acquire) ||
        wifi_index == NETIF_NO_INDEX || std::time(nullptr) < kMinClock) {
        finish(request, ESP_ERR_INVALID_STATE);
        return;
    }
    const esp_err_t error = start_tunnel(request->profile, wifi_index);
    hs_secure_zero(&request->profile, sizeof(request->profile));
    if (error != ESP_OK) {
        finish(request, error);
        return;
    }
    poll_handshake(request);
}

} // namespace

esp_err_t prepare_wireguard(WireGuardRoute &route, int64_t deadline,
                            bool (*request_active)(void *), void *context)
{
    route = {};
    hosino_console_wg_profile_t profile{};
    const esp_err_t config = hosino_console_wg_config_load(&profile);
    if (config != ESP_OK) {
        hs_secure_zero(&profile, sizeof(profile));
        return config;
    }
    // The worker and the TCP/IP thread can run on different CPU cores.
    void *storage = heap_caps_malloc(sizeof(Request), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!storage) {
        hs_secure_zero(&profile, sizeof(profile));
        return ESP_ERR_NO_MEM;
    }
    auto *request = new (storage) Request;
    request->ready = xSemaphoreCreateBinary();
    // These records remain alive until both the worker and the deferred
    // lwIP callback release them, even on timeout or app cancellation.
    request->profile = profile;
    memcpy(request->route.target, profile.target, sizeof(profile.target));
    hs_secure_zero(&profile, sizeof(profile));
    request->deadline = std::min(deadline, esp_timer_get_time() + kHandshakeTimeoutUs);
    if (!request->ready) {
        release(request);
        return ESP_ERR_NO_MEM;
    }
    request->references.fetch_add(1, std::memory_order_relaxed);
    if (tcpip_try_callback(begin_handshake, request) != ERR_OK) {
        release(request);
        release(request);
        return ESP_ERR_NO_MEM;
    }

    esp_err_t result = ESP_ERR_TIMEOUT;
    while (esp_timer_get_time() < request->deadline) {
        if (!request_active(context)) {
            result = ESP_ERR_INVALID_STATE;
            break;
        }
        if (xSemaphoreTake(request->ready, pdMS_TO_TICKS(50)) == pdTRUE) {
            result = request->result;
            route = request->route;
            break;
        }
    }
    request->cancelled.store(true, std::memory_order_release);
    release(request);
    return result;
}

} // namespace hosino_console
