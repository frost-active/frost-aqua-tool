/*
 * FROST Aqua - product configuration model.
 *
 * This struct is what the app edits (through comm_protocol's JSON mapping)
 * and what svc_storage persists as a versioned, CRC-checked blob.
 * Bump AQ_CONFIG_VERSION and add a migration in svc_storage whenever the
 * layout changes.
 */
#pragma once

#include "aq_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AQ_CONFIG_VERSION 2u     /* v1 = 0.3.x JSON string, imported once */
#define AQ_MAX_TIMES      8
#define AQ_NO_TIME        ((int16_t)-1)

typedef enum { AQ_MODE_INTERVAL = 0, AQ_MODE_DAILY = 1 } aq_rem_mode_t;

/** What acknowledges an active reminder. */
typedef enum {
    AQ_ACK_ON_LIFT = 0,   /**< bottle leaves the dock (0.3.x behaviour, instant feedback) */
    AQ_ACK_ON_DRINK,      /**< bottle returns after a qualifying drink                    */
} aq_ack_mode_t;

typedef struct {
    bool          enabled;
    aq_rem_mode_t mode;
    uint16_t      interval_min;             /**< interval mode: minutes between reminders */
    int16_t       window_start;             /**< minute of day or AQ_NO_TIME */
    int16_t       window_end;               /**< minute of day or AQ_NO_TIME */
    uint8_t       n_times;                  /**< daily mode: number of entries in times[] */
    int16_t       times[AQ_MAX_TIMES];      /**< daily mode: minutes of day */
    uint16_t      yellow_after_min;
    uint16_t      red_after_min;
    aq_sound_t    sound;
} aq_rem_cfg_t;

typedef struct {
    uint16_t     version;                   /**< == AQ_CONFIG_VERSION */
    aq_rem_cfg_t rem[AQ_REM_COUNT];

    struct {
        aq_ack_mode_t ack_mode;
        bool     ack_all;                   /**< one ack clears every active reminder */
        uint16_t min_lift_s;                /**< shorter lifts are bumps, not drinks */
        uint16_t away_after_min;            /**< longer lifts mean the bottle is away */
        uint16_t clean_off_dock_s;          /**< off-dock time that completes a clean */
    } dock;

    struct {
        bool     enabled;
        uint16_t goal_ml;
        uint16_t sip_ml;
        uint16_t celebrate_s;
    } goal;

    struct {
        bool     enabled;
        uint8_t  volume;                    /**< 0..100, % of the driver's ceiling */
        int16_t  quiet_start;               /**< minute of day or AQ_NO_TIME */
        int16_t  quiet_end;
        uint8_t  red_repeat_min;            /**< 0 = play once on turning red */
        bool     ack_sound;
    } sound;

    struct {
        uint8_t  brightness;                /**< 0..255 global ceiling */
        uint8_t  night_dim_pct;             /**< applied inside quiet hours */
        uint8_t  dock_level_pct;            /**< ambient dock light level */
        aq_rgb_t green, yellow, red, clean, docked, lifted;
    } display;
} aq_config_t;

/** Fill with factory defaults (matches firmware 0.3.1 behaviour). */
void aq_config_defaults(aq_config_t *cfg);

/**
 * Range-check every field.
 * @param[out] bad_field  name of the first invalid field, or NULL
 * @return true if the whole config is valid
 */
bool aq_config_validate(const aq_config_t *cfg, const char **bad_field);

#ifdef __cplusplus
}
#endif
