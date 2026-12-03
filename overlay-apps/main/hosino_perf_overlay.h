#pragma once

#include "lvgl.h"
#include "sdkconfig.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Call once with the GUI lock held. The monitored display must outlive the HUD. */
void hosino_perf_overlay_init(lv_display_t *disp);

/* GUI-task snapshot for scene benchmarks; counts completed display refreshes.
 * Call with non-NULL outputs. It does not change the global HUD's sampling. */
void hosino_perf_overlay_get_snapshot(uint32_t *completed_frames, int64_t *time_us);

#ifdef HOSINO_TE_ASYNC
#if CONFIG_HOSINO_PERF_DEMO
/* Switch to measuring the worker once async display setup has succeeded. */
void hosino_perf_overlay_set_te_presenter(lv_display_t *disp);
/* Called by the async worker only after DMA completes successfully. */
void hosino_perf_overlay_te_presented(lv_display_t *disp);
#else
static inline void hosino_perf_overlay_set_te_presenter(lv_display_t *disp) { (void)disp; }
static inline void hosino_perf_overlay_te_presented(lv_display_t *disp) { (void)disp; }
#endif
#endif

#ifdef __cplusplus
}
#endif
