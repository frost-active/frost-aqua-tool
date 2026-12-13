/*
 * FROST Aqua - indication snapshot.
 *
 * The core decides WHAT each symbol shows (pattern, colour, level); the ui
 * task decides HOW to animate it frame by frame. Keeping the snapshot small
 * and immutable means the ui task never reads core state directly.
 */
#pragma once

#include "aq_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    AQ_PAT_OFF = 0,
    AQ_PAT_STEADY,
    AQ_PAT_PULSE,      /**< smooth sine breathing over period_ms */
    AQ_PAT_BLINK,      /**< 50 % on/off over period_ms */
    AQ_PAT_RAINBOW,    /**< hue cycle over period_ms, colour ignored */
    AQ_PAT_CHASE,      /**< used on all symbols together: rotating dot */
} aq_pattern_t;

typedef struct {
    aq_pattern_t pattern;
    aq_rgb_t     color;
    uint16_t     period_ms;
    uint8_t      level;      /**< 0..255, multiplied by the global level */
} aq_led_cmd_t;

typedef struct {
    aq_led_cmd_t led[AQ_SYM_COUNT];   /**< indexed by symbol, not chain position */
    uint8_t      global_level;        /**< brightness x night dimming */
} aq_indication_t;

/** Pure renderer shared by firmware and host tests: colour of one LED at time t. */
aq_rgb_t aq_indication_render(const aq_led_cmd_t *cmd, uint8_t global_level, aq_ms_t t);

#ifdef __cplusplus
}
#endif
