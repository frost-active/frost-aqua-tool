/*
 * FROST Aqua - shared domain types.
 *
 * Pure C11, no ESP-IDF headers. Everything in aqua_core builds and runs on a
 * host PC for unit tests (see firmware/test/host).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Monotonic milliseconds since boot. 64 bit: never wraps in the product's life. */
typedef int64_t aq_ms_t;

#define AQ_MS_PER_S   1000LL
#define AQ_MS_PER_MIN 60000LL

/** Front-window symbols, in the order the app and the JSON protocol use. */
typedef enum {
    AQ_SYM_DROP = 0,   /**< drink water        (top left)     */
    AQ_SYM_BELL,       /**< general reminder   (top right)    */
    AQ_SYM_BOTTLE,     /**< dock / clean       (bottom left)  */
    AQ_SYM_TROPHY,     /**< goal reached       (bottom right) */
    AQ_SYM_COUNT
} aq_symbol_t;

/** The three configurable reminders. */
typedef enum {
    AQ_REM_DRINK = 0,
    AQ_REM_CLEAN,
    AQ_REM_BELL,
    AQ_REM_COUNT
} aq_rem_id_t;

#define AQ_REM_ALL ((aq_rem_id_t)0xFF)

typedef struct {
    uint8_t r, g, b;
} aq_rgb_t;

#define AQ_RGB(hex) ((aq_rgb_t){ (uint8_t)((hex) >> 16), (uint8_t)((hex) >> 8), (uint8_t)(hex) })

/** Sounds. Values are part of the stored config: append only, never reorder. */
typedef enum {
    AQ_SND_NONE = 0,
    AQ_SND_CHIME,
    AQ_SND_BUBBLE,
    AQ_SND_BEEP,
    AQ_SND_MELODY,
    AQ_SND_ROBOT,
    AQ_SND_ALARM,
    AQ_SND_HAPPY,
    AQ_SND_STARTUP,
    AQ_SND_COUNT
} aq_sound_t;

/** Wall-clock view handed to the core. Only valid when the clock is synced. */
typedef struct {
    bool    valid;
    int32_t day;        /**< local days since 1970-01-01 */
    int16_t minute;     /**< local minute of day, 0..1439 */
    int64_t utc;        /**< UTC seconds */
} aq_wall_t;

/** Event-log record types. Stored in flash: append only, never reorder. */
typedef enum {
    AQ_LOG_BOOT = 1,
    AQ_LOG_DRINK,
    AQ_LOG_REM_FIRED,
    AQ_LOG_REM_ACK,
    AQ_LOG_REM_RED,
    AQ_LOG_GOAL,
    AQ_LOG_AWAY,
    AQ_LOG_CLEANED,
    AQ_LOG_FAULT,
} aq_log_type_t;

#ifdef __cplusplus
}
#endif
