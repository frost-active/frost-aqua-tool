/*
 * FROST Aqua - board support: the only place that knows pins and wiring.
 */
#pragma once

#include <stdint.h>
#include "sdkconfig.h"

#define AQ_BSP_LED_GPIO          CONFIG_AQ_LED_GPIO
#define AQ_BSP_LED_COUNT         CONFIG_AQ_LED_COUNT
#define AQ_BSP_LED_CURRENT_MA    CONFIG_AQ_LED_CURRENT_LIMIT_MA
#define AQ_BSP_IR_GPIO           CONFIG_AQ_IR_GPIO
#define AQ_BSP_IR_DEBOUNCE_MS    CONFIG_AQ_IR_DEBOUNCE_MS
#define AQ_BSP_SPK_GPIO          CONFIG_AQ_SPK_GPIO
#define AQ_BSP_SPK_MAX_DUTY_PCT  CONFIG_AQ_SPK_MAX_DUTY_PCT
#define AQ_BSP_BOARD_REV         CONFIG_AQ_BOARD_REV

#ifdef CONFIG_AQ_IR_ACTIVE_LOW
#define AQ_BSP_IR_ACTIVE_LOW 1
#else
#define AQ_BSP_IR_ACTIVE_LOW 0
#endif

#ifdef __cplusplus
extern "C" {
#endif

/** Default symbol -> chain position map (drop, bell, bottle, trophy). */
void aq_bsp_default_led_map(uint8_t map[4]);

#ifdef __cplusplus
}
#endif
