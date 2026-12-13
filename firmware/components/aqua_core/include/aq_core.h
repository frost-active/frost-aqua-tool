/*
 * FROST Aqua - domain core.
 *
 * Holds every product decision: reminder state machines, dock and drink
 * detection, daily goal, and the indication arbiter that turns all of that
 * into one LED/sound snapshot.
 *
 * Threading: NOT thread safe by design. Exactly one task (the app task) calls
 * these functions. Other tasks talk to it through the event bus.
 *
 * Side effects leave the core only through aq_core_ports_t, so tests can run
 * the whole product on a host PC with a fake clock.
 */
#pragma once

#include "aq_types.h"
#include "aq_config.h"
#include "aq_indication.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ reminder */

typedef enum {
    AQ_STAGE_DISABLED = 0,
    AQ_STAGE_SCHEDULED,
    AQ_STAGE_GREEN,
    AQ_STAGE_YELLOW,
    AQ_STAGE_RED,
} aq_stage_t;

typedef struct {
    aq_stage_t stage;
    aq_ms_t    fired_at;        /**< when it became due */
    aq_ms_t    next_due;        /**< interval mode: next due time */
    aq_ms_t    last_nag;        /**< last red repeat sound */
    int32_t    last_slot;       /**< daily mode: day*1440+minute of the last fired slot */
    uint32_t   fired;           /**< counters since boot */
    uint32_t   acked;
    uint32_t   reached_red;
    uint32_t   missed;
    uint32_t   last_ack_s;      /**< seconds from due to ack, last time */
} aq_rem_state_t;

/* ------------------------------------------------------------------ dock */

typedef enum {
    AQ_DOCK_UNKNOWN = 0,
    AQ_DOCK_DOCKED,
    AQ_DOCK_LIFTED,
    AQ_DOCK_AWAY,
    AQ_DOCK_FAULT,
} aq_dock_state_t;

typedef struct {
    aq_dock_state_t state;
    aq_ms_t         since;          /**< time of the last state change */
    uint16_t        edges_this_min; /**< chatter detection */
    aq_ms_t         edge_window;
    uint32_t        lifts;
    uint32_t        drinks;
    uint32_t        bumps;
} aq_dock_t;

/* ------------------------------------------------------------------ goal */

typedef struct {
    int32_t  day;            /**< local day index the counters belong to, INT32_MIN = none */
    uint16_t drinks;
    uint16_t ml;
    bool     reached;
    aq_ms_t  celebrate_until;
} aq_goal_t;

/** Daily counters that must survive a reboot (persisted by svc_storage). */
typedef struct {
    int32_t  day;
    uint16_t drinks;
    uint16_t ml;
    bool     reached;
} aq_stats_today_t;

/* ------------------------------------------------------------------ overlays */

typedef enum {
    AQ_OVERLAY_NONE    = 0,
    AQ_OVERLAY_FAULT   = 1u << 0,   /**< system fault / safe mode */
    AQ_OVERLAY_OTA     = 1u << 1,   /**< firmware update in progress */
    AQ_OVERLAY_PAIRING = 1u << 2,   /**< BLE pairing window open */
} aq_overlay_t;

/* ------------------------------------------------------------------ ports */

/** Everything the core needs from the outside world. All callbacks are optional. */
typedef struct {
    void *ctx;
    /** Current wall clock. Return .valid=false while unsynced. */
    aq_wall_t (*wall_now)(void *ctx);
    /** New LED snapshot. Called only when it changes. */
    void (*indicate)(void *ctx, const aq_indication_t *ind);
    /** Queue a sound (core has already applied mute and quiet hours). */
    void (*play)(void *ctx, aq_sound_t s);
    /** Stop the current and queued sounds. */
    void (*stop_sound)(void *ctx);
    /** Append to the flash event log. */
    void (*log_event)(void *ctx, aq_log_type_t type, uint8_t arg);
    /** Persist today's counters (the storage service coalesces writes). */
    void (*save_today)(void *ctx, const aq_stats_today_t *today);
    /** Something visible to the app changed: send a status notification. */
    void (*status_changed)(void *ctx);
} aq_core_ports_t;

/* ------------------------------------------------------------------ core */

typedef struct {
    aq_config_t     cfg;
    aq_core_ports_t ports;
    aq_rem_state_t  rem[AQ_REM_COUNT];
    aq_dock_t       dock;
    aq_goal_t       goal;
    uint32_t        overlays;
    int8_t          identify_sym;        /**< -1 = none */
    aq_ms_t         identify_until;
    aq_indication_t last_ind;
    bool            ind_valid;
} aq_core_t;

/** Status snapshot for the protocol layer (no pointers into core state). */
typedef struct {
    aq_dock_state_t dock;
    bool            bottle_present;
    aq_goal_t       goal;
    struct {
        aq_stage_t stage;
        int32_t    active_s;     /**< seconds since due, or -1 */
        int32_t    next_in_s;    /**< interval mode: seconds until due, or -1 */
        uint32_t   acked, reached_red, missed, last_ack_s;
    } rem[AQ_REM_COUNT];
    uint32_t drinks_since_boot;
    uint32_t bumps_since_boot;
} aq_status_t;

void aq_core_init(aq_core_t *c, const aq_config_t *cfg, const aq_core_ports_t *ports,
                  const aq_stats_today_t *restored, aq_ms_t now);

/** Replace the configuration (already validated). Reschedules reminders. */
void aq_core_set_config(aq_core_t *c, const aq_config_t *cfg, aq_ms_t now);

/** Debounced IR reading changed (or first reading after boot). */
void aq_core_on_bottle(aq_core_t *c, bool present, aq_ms_t now);

/** IR driver reports chatter or a failed self-test. */
void aq_core_on_sensor_fault(aq_core_t *c, aq_ms_t now);

/** Periodic tick, at least once a second. Also re-renders animations' state. */
void aq_core_tick(aq_core_t *c, aq_ms_t now);

/** Acknowledge one reminder or AQ_REM_ALL (from the app). */
void aq_core_ack(aq_core_t *c, aq_rem_id_t id, aq_ms_t now);

/** Make a reminder due now (testing from the app). */
void aq_core_trigger(aq_core_t *c, aq_rem_id_t id, aq_ms_t now);

void aq_core_identify(aq_core_t *c, aq_symbol_t sym, uint32_t ms, aq_ms_t now);
void aq_core_celebrate(aq_core_t *c, aq_ms_t now);
void aq_core_goal_reset(aq_core_t *c, aq_ms_t now);
void aq_core_set_overlay(aq_core_t *c, aq_overlay_t ov, bool on, aq_ms_t now);

void aq_core_get_status(const aq_core_t *c, aq_ms_t now, aq_status_t *out);

const char *aq_rem_name(aq_rem_id_t id);          /* "drink", "clean", "bell" */
bool        aq_rem_from_name(const char *s, aq_rem_id_t *out);
const char *aq_stage_name(aq_stage_t s);
const char *aq_dock_name(aq_dock_state_t s);
const char *aq_sound_name(aq_sound_t s);
bool        aq_sound_from_name(const char *s, aq_sound_t *out);

#ifdef __cplusplus
}
#endif
