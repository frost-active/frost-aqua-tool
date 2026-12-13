/*
 * FROST Aqua - speaker driver: LEDC square wave, tone sequences on its own task.
 * Sound ids match aq_sound_t in aqua_core (checked by a static assert in app).
 */
#pragma once

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BUZ_NONE = 0, BUZ_CHIME, BUZ_BUBBLE, BUZ_BEEP, BUZ_MELODY,
    BUZ_ROBOT, BUZ_ALARM, BUZ_HAPPY, BUZ_STARTUP, BUZ_COUNT
} buz_sound_t;

esp_err_t drv_buzzer_init(int gpio, uint8_t max_duty_pct, uint8_t task_prio);
void      drv_buzzer_set_volume(uint8_t percent);   /* 0..100 of the duty ceiling */
void      drv_buzzer_play(buz_sound_t s);           /* queued, returns at once */
void      drv_buzzer_stop(void);                    /* stop current and queued */

#ifdef __cplusplus
}
#endif
