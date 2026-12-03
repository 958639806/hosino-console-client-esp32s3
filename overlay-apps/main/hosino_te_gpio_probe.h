#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t hosino_te_gpio_probe_start(void);
/** ISR timestamp of the first available fresh qualified edge, or zero on timeout. */
int64_t hosino_te_gpio_wait_for_edge(void);
/** Single display waiter. Did another qualified edge fall before the drain timestamp? */
bool hosino_te_gpio_crossed_edge(int64_t matched_us, int64_t drain_us);

#ifdef __cplusplus
}
#endif
