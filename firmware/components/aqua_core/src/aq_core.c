/*
 * FROST Aqua - domain core: reminders, dock/drink detection, goal, arbiter.
 *
 * Rules for this file:
 *  - no ESP-IDF or FreeRTOS includes, no heap, no globals
 *  - time only from the `now` argument and ports.wall_now()
 *  - side effects only through c->ports
 */
#include <limits.h>
#include <string.h>
#include "aq_core.h"

#define CHATTER_EDGES_PER_MIN 20
#define IDENTIFY_PERIOD_MS    400

/* ================================================================== helpers */

static aq_wall_t wall(const aq_core_t *c)
{
    if (c->ports.wall_now) return c->ports.wall_now(c->ports.ctx);
    return (aq_wall_t){ .valid = false };
}

static void emit_log(aq_core_t *c, aq_log_type_t t, uint8_t arg)
{
    if (c->ports.log_event) c->ports.log_event(c->ports.ctx, t, arg);
}

static void emit_status(aq_core_t *c)
{
    if (c->ports.status_changed) c->ports.status_changed(c->ports.ctx);
}

/* minute m inside [start, end), handling windows that cross midnight */
static bool in_span(int16_t m, int16_t start, int16_t end)
{
    if (start == AQ_NO_TIME || start == end) return false;
    return start < end ? (m >= start && m < end) : (m >= start || m < end);
}

static bool quiet_now(const aq_core_t *c, const aq_wall_t *w)
{
    return w->valid && in_span(w->minute, c->cfg.sound.quiet_start, c->cfg.sound.quiet_end);
}

static bool sound_allowed(const aq_core_t *c)
{
    aq_wall_t w = wall(c);
    return c->cfg.sound.enabled && c->cfg.sound.volume > 0 && !quiet_now(c, &w);
}

static void play(aq_core_t *c, aq_sound_t s)
{
    if (s != AQ_SND_NONE && c->ports.play && sound_allowed(c)) c->ports.play(c->ports.ctx, s);
}

static void stop_sound(aq_core_t *c)
{
    if (c->ports.stop_sound) c->ports.stop_sound(c->ports.ctx);
}

static bool active(const aq_rem_state_t *r)
{
    return r->stage == AQ_STAGE_GREEN || r->stage == AQ_STAGE_YELLOW || r->stage == AQ_STAGE_RED;
}

/* ================================================================== goal */

static void save_today(aq_core_t *c)
{
    if (!c->ports.save_today) return;
    aq_stats_today_t t = { c->goal.day, c->goal.drinks, c->goal.ml, c->goal.reached };
    c->ports.save_today(c->ports.ctx, &t);
}

/* Day rolls over only on a synced clock; while unsynced the day is held open. */
static void goal_check_day(aq_core_t *c)
{
    aq_wall_t w = wall(c);
    if (!w.valid || w.day == c->goal.day) return;
    c->goal.day = w.day;
    c->goal.drinks = 0;
    c->goal.ml = 0;
    c->goal.reached = false;
    c->goal.celebrate_until = 0;
    save_today(c);
    emit_status(c);
}

static void goal_add_drink(aq_core_t *c, aq_ms_t now)
{
    goal_check_day(c);
    c->goal.drinks++;
    uint32_t ml = (uint32_t)c->goal.ml + c->cfg.goal.sip_ml;
    c->goal.ml = ml > UINT16_MAX ? UINT16_MAX : (uint16_t)ml;
    emit_log(c, AQ_LOG_DRINK, 0);
    if (c->cfg.goal.enabled && !c->goal.reached && c->goal.ml >= c->cfg.goal.goal_ml) {
        c->goal.reached = true;
        c->goal.celebrate_until = now + (aq_ms_t)c->cfg.goal.celebrate_s * AQ_MS_PER_S;
        emit_log(c, AQ_LOG_GOAL, 0);
        play(c, AQ_SND_MELODY);
    }
    save_today(c);
}

/* ================================================================== reminders */

static void schedule_next(aq_core_t *c, aq_rem_id_t id, aq_ms_t now)
{
    const aq_rem_cfg_t *rc = &c->cfg.rem[id];
    aq_rem_state_t *r = &c->rem[id];
    if (!rc->enabled) { r->stage = AQ_STAGE_DISABLED; return; }
    r->stage = AQ_STAGE_SCHEDULED;
    if (rc->mode == AQ_MODE_INTERVAL) r->next_due = now + (aq_ms_t)rc->interval_min * AQ_MS_PER_MIN;
}

static void stage_sound(aq_core_t *c, aq_rem_id_t id, aq_stage_t st, aq_ms_t now)
{
    aq_sound_t s = c->cfg.rem[id].sound;
    if (st == AQ_STAGE_RED) play(c, AQ_SND_ALARM);
    play(c, s);
    if (st == AQ_STAGE_YELLOW) play(c, s);
    c->rem[id].last_nag = now;
}

static void fire(aq_core_t *c, aq_rem_id_t id, aq_ms_t now)
{
    aq_rem_state_t *r = &c->rem[id];
    r->stage = AQ_STAGE_GREEN;
    r->fired_at = now;
    r->fired++;
    emit_log(c, AQ_LOG_REM_FIRED, (uint8_t)id);
    stage_sound(c, id, AQ_STAGE_GREEN, now);
    emit_status(c);
}

static void acknowledge(aq_core_t *c, aq_rem_id_t id, aq_ms_t now)
{
    aq_rem_state_t *r = &c->rem[id];
    if (!active(r)) return;
    r->acked++;
    r->last_ack_s = (uint32_t)((now - r->fired_at) / AQ_MS_PER_S);
    emit_log(c, id == AQ_REM_CLEAN ? AQ_LOG_CLEANED : AQ_LOG_REM_ACK, (uint8_t)id);
    schedule_next(c, id, now);
}

/* A clean reminder is not cleared by a quick lift, only by clean_off_dock_s off the dock. */
static bool ackable_by_bottle(const aq_core_t *c, aq_rem_id_t id)
{
    return active(&c->rem[id]) && (id != AQ_REM_CLEAN || c->cfg.dock.clean_off_dock_s == 0);
}

/* The bottle acknowledged: either every active reminder or the oldest one. */
static void bottle_ack(aq_core_t *c, aq_ms_t now)
{
    int n = 0;
    for (int i = 0; i < AQ_REM_COUNT; i++) n += ackable_by_bottle(c, (aq_rem_id_t)i);
    if (!n) return;
    stop_sound(c);
    if (c->cfg.sound.ack_sound) play(c, AQ_SND_HAPPY);
    if (c->cfg.dock.ack_all) {
        for (int i = 0; i < AQ_REM_COUNT; i++)
            if (ackable_by_bottle(c, (aq_rem_id_t)i)) acknowledge(c, (aq_rem_id_t)i, now);
    } else {
        int oldest = -1;
        for (int i = 0; i < AQ_REM_COUNT; i++)
            if (ackable_by_bottle(c, (aq_rem_id_t)i) && (oldest < 0 || c->rem[i].fired_at < c->rem[oldest].fired_at))
                oldest = i;
        acknowledge(c, (aq_rem_id_t)oldest, now);
    }
    emit_status(c);
}

static void tick_reminder(aq_core_t *c, aq_rem_id_t id, aq_ms_t now, const aq_wall_t *w)
{
    const aq_rem_cfg_t *rc = &c->cfg.rem[id];
    aq_rem_state_t *r = &c->rem[id];
    if (!rc->enabled) { r->stage = AQ_STAGE_DISABLED; return; }
    if (r->stage == AQ_STAGE_DISABLED) schedule_next(c, id, now);

    if (rc->mode == AQ_MODE_DAILY) {
        /* daily slots need the wall clock; unsynced = suspended, never guessed */
        if (w->valid) {
            for (int k = 0; k < rc->n_times; k++) {
                int32_t slot = w->day * 1440 + rc->times[k];
                if (rc->times[k] != w->minute || r->last_slot == slot) continue;
                r->last_slot = slot;
                if (active(r)) r->missed++;           /* still unacked: count, don't stack */
                else fire(c, id, now);
                break;
            }
        }
    } else if (r->stage == AQ_STAGE_SCHEDULED && now >= r->next_due) {
        bool in_window = !w->valid || rc->window_start == AQ_NO_TIME ||
                         in_span(w->minute, rc->window_start, rc->window_end);
        if (in_window) fire(c, id, now);
        else r->next_due = now + AQ_MS_PER_MIN;        /* look again in a minute */
    }

    if (!active(r) || id == AQ_REM_CLEAN) return;      /* clean blinks until done, no escalation */
    aq_ms_t mins = (now - r->fired_at) / AQ_MS_PER_MIN;
    aq_stage_t want = mins >= rc->red_after_min ? AQ_STAGE_RED
                    : mins >= rc->yellow_after_min ? AQ_STAGE_YELLOW : AQ_STAGE_GREEN;
    if (want != r->stage) {
        if (want == AQ_STAGE_RED) { r->reached_red++; emit_log(c, AQ_LOG_REM_RED, (uint8_t)id); }
        r->stage = want;
        stage_sound(c, id, want, now);
        emit_status(c);
    } else if (r->stage == AQ_STAGE_RED && c->cfg.sound.red_repeat_min &&
               now - r->last_nag >= (aq_ms_t)c->cfg.sound.red_repeat_min * AQ_MS_PER_MIN) {
        stage_sound(c, id, AQ_STAGE_RED, now);
    }
}

/* ================================================================== dock */

static void dock_set(aq_core_t *c, aq_dock_state_t s, aq_ms_t now)
{
    c->dock.state = s;
    c->dock.since = now;
}

static bool chatter(aq_core_t *c, aq_ms_t now)
{
    if (now - c->dock.edge_window >= AQ_MS_PER_MIN) { c->dock.edge_window = now; c->dock.edges_this_min = 0; }
    return ++c->dock.edges_this_min > CHATTER_EDGES_PER_MIN;
}

static void publish_indication(aq_core_t *c, aq_ms_t now);

static void on_bottle(aq_core_t *c, bool present, aq_ms_t now);

void aq_core_on_bottle(aq_core_t *c, bool present, aq_ms_t now)
{
    on_bottle(c, present, now);
    publish_indication(c, now);        /* dock light must follow the bottle at once */
}

static void on_bottle(aq_core_t *c, bool present, aq_ms_t now)
{
    aq_dock_state_t prev = c->dock.state;

    if (prev == AQ_DOCK_FAULT) {
        /* recovery is decided by the IR driver (clean readings); just track the level */
        c->dock.since = now;
        return;
    }
    if (chatter(c, now)) { aq_core_on_sensor_fault(c, now); return; }

    if (prev == AQ_DOCK_UNKNOWN) {
        dock_set(c, present ? AQ_DOCK_DOCKED : AQ_DOCK_LIFTED, now);
        emit_status(c);
        return;
    }
    if (!present && prev == AQ_DOCK_DOCKED) {
        dock_set(c, AQ_DOCK_LIFTED, now);
        c->dock.lifts++;
        if (c->cfg.dock.ack_mode == AQ_ACK_ON_LIFT) bottle_ack(c, now);
        emit_status(c);
    } else if (present && (prev == AQ_DOCK_LIFTED || prev == AQ_DOCK_AWAY)) {
        aq_ms_t off = now - c->dock.since;
        dock_set(c, AQ_DOCK_DOCKED, now);
        if (prev == AQ_DOCK_LIFTED && off >= (aq_ms_t)c->cfg.dock.min_lift_s * AQ_MS_PER_S) {
            c->dock.drinks++;
            goal_add_drink(c, now);
            if (c->cfg.dock.ack_mode == AQ_ACK_ON_DRINK) bottle_ack(c, now);
        } else if (prev == AQ_DOCK_LIFTED) {
            c->dock.bumps++;
        }
        emit_status(c);
    }
}

void aq_core_on_sensor_fault(aq_core_t *c, aq_ms_t now)
{
    if (c->dock.state == AQ_DOCK_FAULT) return;
    dock_set(c, AQ_DOCK_FAULT, now);
    emit_log(c, AQ_LOG_FAULT, 1);
    emit_status(c);
    publish_indication(c, now);
}

static void tick_dock(aq_core_t *c, aq_ms_t now)
{
    aq_ms_t off = now - c->dock.since;
    if (c->dock.state == AQ_DOCK_LIFTED && off >= (aq_ms_t)c->cfg.dock.away_after_min * AQ_MS_PER_MIN) {
        c->dock.state = AQ_DOCK_AWAY;            /* keep `since` = lift time */
        emit_log(c, AQ_LOG_AWAY, 0);
        emit_status(c);
    }
    bool off_dock = c->dock.state == AQ_DOCK_LIFTED || c->dock.state == AQ_DOCK_AWAY;
    if (off_dock && active(&c->rem[AQ_REM_CLEAN]) && c->cfg.dock.clean_off_dock_s &&
        off >= (aq_ms_t)c->cfg.dock.clean_off_dock_s * AQ_MS_PER_S) {
        stop_sound(c);
        if (c->cfg.sound.ack_sound) play(c, AQ_SND_HAPPY);
        acknowledge(c, AQ_REM_CLEAN, now);
        emit_status(c);
    }
}

/* ================================================================== arbiter */

static aq_led_cmd_t steady(aq_rgb_t col, uint8_t level) { return (aq_led_cmd_t){ AQ_PAT_STEADY, col, 0, level }; }

static void build_indication(const aq_core_t *c, aq_ms_t now, aq_indication_t *o)
{
    const aq_config_t *k = &c->cfg;
    aq_wall_t w = wall(c);
    memset(o, 0, sizeof(*o));

    /* 6: ambient */
    uint8_t dock_lvl = (uint8_t)(255u * k->display.dock_level_pct / 100u);
    if (c->dock.state == AQ_DOCK_DOCKED) o->led[AQ_SYM_BOTTLE] = steady(k->display.docked, dock_lvl);
    else if (c->dock.state == AQ_DOCK_LIFTED || c->dock.state == AQ_DOCK_AWAY)
        o->led[AQ_SYM_BOTTLE] = steady(k->display.lifted, dock_lvl);
    if (c->goal.reached) o->led[AQ_SYM_TROPHY] = (aq_led_cmd_t){ AQ_PAT_RAINBOW, { 0 }, 8000, 90 };

    /* 5: reminders */
    static const aq_symbol_t sym[AQ_REM_COUNT] = { AQ_SYM_DROP, AQ_SYM_BOTTLE, AQ_SYM_BELL };
    for (int i = 0; i < AQ_REM_COUNT; i++) {
        const aq_rem_state_t *r = &c->rem[i];
        aq_led_cmd_t *l = &o->led[sym[i]];
        if (i == AQ_REM_CLEAN) {
            if (active(r)) *l = (aq_led_cmd_t){ AQ_PAT_BLINK, k->display.clean, 1000, 255 };
            continue;
        }
        switch (r->stage) {
        case AQ_STAGE_GREEN:  *l = steady(k->display.green, 255); break;
        case AQ_STAGE_YELLOW: *l = (aq_led_cmd_t){ AQ_PAT_PULSE, k->display.yellow, 2000, 255 }; break;
        case AQ_STAGE_RED:    *l = (aq_led_cmd_t){ AQ_PAT_BLINK, k->display.red, 800, 255 }; break;
        default: break;
        }
    }

    /* 4: goal celebration */
    if (c->goal.reached && now < c->goal.celebrate_until)
        o->led[AQ_SYM_TROPHY] = (aq_led_cmd_t){ AQ_PAT_RAINBOW, { 0 }, 1200, 255 };

    /* 3: pairing / OTA */
    if (c->overlays & AQ_OVERLAY_PAIRING) o->led[AQ_SYM_BELL] = (aq_led_cmd_t){ AQ_PAT_BLINK, { 0, 80, 255 }, 500, 255 };
    if (c->overlays & AQ_OVERLAY_OTA)
        for (int s = 0; s < AQ_SYM_COUNT; s++) o->led[s] = (aq_led_cmd_t){ AQ_PAT_CHASE, { 0, 80, 255 }, 800, 255 };

    /* 2: fault (sensor fault shows on the bottle; system fault on all) */
    if (c->dock.state == AQ_DOCK_FAULT) o->led[AQ_SYM_BOTTLE] = (aq_led_cmd_t){ AQ_PAT_PULSE, { 255, 0, 0 }, 3000, 160 };
    if (c->overlays & AQ_OVERLAY_FAULT)
        for (int s = 0; s < AQ_SYM_COUNT; s++) o->led[s] = (aq_led_cmd_t){ AQ_PAT_PULSE, { 255, 0, 0 }, 3000, 120 };

    /* 1: identify */
    if (c->identify_sym >= 0 && now < c->identify_until)
        o->led[c->identify_sym] = (aq_led_cmd_t){ AQ_PAT_BLINK, { 255, 255, 255 }, IDENTIFY_PERIOD_MS, 255 };

    /* 7: night filter, applied last; never dims a fault below visibility */
    uint32_t g = k->display.brightness;
    if (quiet_now(c, &w) && !(c->overlays & AQ_OVERLAY_FAULT)) g = g * k->display.night_dim_pct / 100u;
    o->global_level = (uint8_t)g;
}

static void publish_indication(aq_core_t *c, aq_ms_t now)
{
    aq_indication_t ind;
    build_indication(c, now, &ind);
    if (c->ind_valid && memcmp(&ind, &c->last_ind, sizeof(ind)) == 0) return;
    c->last_ind = ind;
    c->ind_valid = true;
    if (c->ports.indicate) c->ports.indicate(c->ports.ctx, &ind);
}

/* ================================================================== public API */

void aq_core_init(aq_core_t *c, const aq_config_t *cfg, const aq_core_ports_t *ports,
                  const aq_stats_today_t *restored, aq_ms_t now)
{
    memset(c, 0, sizeof(*c));
    c->cfg = *cfg;
    if (ports) c->ports = *ports;
    c->identify_sym = -1;
    c->goal.day = INT32_MIN;
    if (restored) {
        c->goal.day = restored->day;
        c->goal.drinks = restored->drinks;
        c->goal.ml = restored->ml;
        c->goal.reached = restored->reached;
    }
    for (int i = 0; i < AQ_REM_COUNT; i++) {
        c->rem[i].last_slot = INT32_MIN;
        schedule_next(c, (aq_rem_id_t)i, now);
    }
    dock_set(c, AQ_DOCK_UNKNOWN, now);
    c->dock.edge_window = now;
    emit_log(c, AQ_LOG_BOOT, 0);
    publish_indication(c, now);
}

void aq_core_set_config(aq_core_t *c, const aq_config_t *cfg, aq_ms_t now)
{
    aq_config_t old = c->cfg;
    c->cfg = *cfg;
    for (int i = 0; i < AQ_REM_COUNT; i++) {
        const aq_rem_cfg_t *a = &old.rem[i], *b = &cfg->rem[i];
        bool timing_changed = a->enabled != b->enabled || a->mode != b->mode || a->interval_min != b->interval_min;
        if (timing_changed || !b->enabled) schedule_next(c, (aq_rem_id_t)i, now);
    }
    publish_indication(c, now);
    emit_status(c);
}

void aq_core_tick(aq_core_t *c, aq_ms_t now)
{
    aq_wall_t w = wall(c);
    goal_check_day(c);
    tick_dock(c, now);
    for (int i = 0; i < AQ_REM_COUNT; i++) tick_reminder(c, (aq_rem_id_t)i, now, &w);
    if (c->identify_sym >= 0 && now >= c->identify_until) c->identify_sym = -1;
    publish_indication(c, now);
}

void aq_core_ack(aq_core_t *c, aq_rem_id_t id, aq_ms_t now)
{
    stop_sound(c);
    if (id == AQ_REM_ALL) {
        for (int i = 0; i < AQ_REM_COUNT; i++) acknowledge(c, (aq_rem_id_t)i, now);
    } else if (id < AQ_REM_COUNT) {
        acknowledge(c, id, now);
    }
    publish_indication(c, now);
    emit_status(c);
}

void aq_core_trigger(aq_core_t *c, aq_rem_id_t id, aq_ms_t now)
{
    if (id >= AQ_REM_COUNT || !c->cfg.rem[id].enabled) return;
    fire(c, id, now);
    publish_indication(c, now);
}

void aq_core_identify(aq_core_t *c, aq_symbol_t sym, uint32_t ms, aq_ms_t now)
{
    if (sym >= AQ_SYM_COUNT) return;
    c->identify_sym = (int8_t)sym;
    c->identify_until = now + ms;
    publish_indication(c, now);
}

void aq_core_celebrate(aq_core_t *c, aq_ms_t now)
{
    c->goal.reached = true;
    c->goal.celebrate_until = now + (aq_ms_t)c->cfg.goal.celebrate_s * AQ_MS_PER_S;
    play(c, AQ_SND_MELODY);
    publish_indication(c, now);
    emit_status(c);
}

void aq_core_goal_reset(aq_core_t *c, aq_ms_t now)
{
    aq_wall_t w = wall(c);
    if (w.valid) c->goal.day = w.day;
    c->goal.drinks = 0;
    c->goal.ml = 0;
    c->goal.reached = false;
    c->goal.celebrate_until = 0;
    save_today(c);
    publish_indication(c, now);
    emit_status(c);
}

void aq_core_set_overlay(aq_core_t *c, aq_overlay_t ov, bool on, aq_ms_t now)
{
    if (on) c->overlays |= ov; else c->overlays &= ~(uint32_t)ov;
    publish_indication(c, now);
}

void aq_core_get_status(const aq_core_t *c, aq_ms_t now, aq_status_t *o)
{
    memset(o, 0, sizeof(*o));
    o->dock = c->dock.state;
    o->bottle_present = c->dock.state == AQ_DOCK_DOCKED;
    o->goal = c->goal;
    o->drinks_since_boot = c->dock.drinks;
    o->bumps_since_boot = c->dock.bumps;
    for (int i = 0; i < AQ_REM_COUNT; i++) {
        const aq_rem_state_t *r = &c->rem[i];
        o->rem[i].stage = r->stage;
        o->rem[i].active_s = active(r) ? (int32_t)((now - r->fired_at) / AQ_MS_PER_S) : -1;
        o->rem[i].next_in_s = (r->stage == AQ_STAGE_SCHEDULED && c->cfg.rem[i].mode == AQ_MODE_INTERVAL)
                              ? (int32_t)((r->next_due - now) / AQ_MS_PER_S) : -1;
        o->rem[i].acked = r->acked;
        o->rem[i].reached_red = r->reached_red;
        o->rem[i].missed = r->missed;
        o->rem[i].last_ack_s = r->last_ack_s;
    }
}

/* ================================================================== names */

static const char *const REM_NAMES[AQ_REM_COUNT] = { "drink", "clean", "bell" };
static const char *const STAGE_NAMES[] = { "disabled", "off", "green", "yellow", "red" };
static const char *const DOCK_NAMES[] = { "unknown", "docked", "lifted", "away", "fault" };
static const char *const SOUND_NAMES[AQ_SND_COUNT] = {
    "none", "chime", "bubble", "beep", "melody", "robot", "alarm", "happy", "startup",
};

const char *aq_rem_name(aq_rem_id_t id) { return id < AQ_REM_COUNT ? REM_NAMES[id] : "?"; }
const char *aq_stage_name(aq_stage_t s) { return (unsigned)s < 5 ? STAGE_NAMES[s] : "?"; }
const char *aq_dock_name(aq_dock_state_t s) { return (unsigned)s < 5 ? DOCK_NAMES[s] : "?"; }
const char *aq_sound_name(aq_sound_t s) { return s < AQ_SND_COUNT ? SOUND_NAMES[s] : "none"; }

bool aq_rem_from_name(const char *s, aq_rem_id_t *out)
{
    for (int i = 0; s && i < AQ_REM_COUNT; i++)
        if (strcmp(s, REM_NAMES[i]) == 0) { *out = (aq_rem_id_t)i; return true; }
    return false;
}

bool aq_sound_from_name(const char *s, aq_sound_t *out)
{
    for (int i = 0; s && i < AQ_SND_COUNT; i++)
        if (strcmp(s, SOUND_NAMES[i]) == 0) { *out = (aq_sound_t)i; return true; }
    return false;
}
