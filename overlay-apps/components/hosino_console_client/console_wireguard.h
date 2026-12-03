// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include "esp_err.h"
#include "lwip/sockets.h"

namespace hosino_console {

struct WireGuardRoute {
    char target[16];
    struct ifreq interface;
};

// The caller stays on the console worker. ESP_ERR_NVS_NOT_FOUND means
// there is no WireGuard profile. All other errors must stop the request.
esp_err_t prepare_wireguard(WireGuardRoute &route, int64_t deadline,
                            bool (*request_active)(void *), void *context);

} // namespace hosino_console
