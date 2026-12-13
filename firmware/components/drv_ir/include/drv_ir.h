/*
 * FROST Aqua - IR proximity sensor (digital output).
 *
 * Edge interrupt + one-shot debounce timer. The callback runs in the esp_timer
 * task, never in the ISR, and must only post an event (no blocking).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*drv_ir_cb_t)(bool present, void *arg);

typedef struct {
    uint32_t raw_edges;      /**< ISR edges since boot (before debounce) */
    uint32_t stable_changes; /**< debounced changes reported */
    uint32_t glitches;       /**< edges that settled back within the debounce time */
} drv_ir_stats_t;

esp_err_t drv_ir_init(int gpio, bool active_low, uint16_t debounce_ms, drv_ir_cb_t cb, void *arg);
/** Current debounced state. */
bool      drv_ir_present(void);
void      drv_ir_get_stats(drv_ir_stats_t *out);

#ifdef __cplusplus
}
#endif
