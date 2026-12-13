/*
 * FROST Aqua - WS2812B driver on the RMT peripheral.
 * Knows nothing about symbols or colours' meaning; it shows pixels safely.
 */
#pragma once

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t drv_ws2812_init(int gpio, int count, uint16_t current_limit_ma);
/** Set one pixel by chain position (not symbol). */
void      drv_ws2812_set(int index, uint8_t r, uint8_t g, uint8_t b);
void      drv_ws2812_clear(void);
/** Send the frame. Scales all pixels down if the frame would exceed the current budget. */
esp_err_t drv_ws2812_show(void);
/** Estimated current of the last frame in mA (after limiting). */
uint16_t  drv_ws2812_last_ma(void);

#ifdef __cplusplus
}
#endif
