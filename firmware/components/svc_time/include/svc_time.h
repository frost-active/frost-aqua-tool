/*
 * FROST Aqua - time service.
 *
 * Two clocks that never mix:
 *  - monotonic: svc_time_mono_ms(), 64-bit, for every duration and timeout
 *  - wall: UTC set by the app + POSIX TZ, for calendar rules only
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "aq_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    AQ_TIME_UNSYNCED = 0,  /**< never set since power-on */
    AQ_TIME_ESTIMATED,     /**< restored from the last saved value after a power cut */
    AQ_TIME_SYNCED,        /**< set by the app (or kept across a soft reset) */
} aq_time_sync_t;

esp_err_t      svc_time_init(void);
aq_ms_t        svc_time_mono_ms(void);
/** Set UTC seconds. tz: POSIX TZ string ("IST-5:30"), or NULL to keep; offset_min used if tz is NULL and != INT16_MIN. */
esp_err_t      svc_time_set(int64_t utc, const char *tz, int16_t offset_min);
aq_wall_t      svc_time_wall(void);         /**< .valid only when SYNCED */
aq_time_sync_t svc_time_sync_state(void);
int64_t        svc_time_age_s(void);        /**< seconds since the last sync, -1 if never */
const char    *svc_time_tz(void);
/** Save the current UTC to NVS (called hourly and before a planned restart). */
void           svc_time_checkpoint(void);

#ifdef __cplusplus
}
#endif
