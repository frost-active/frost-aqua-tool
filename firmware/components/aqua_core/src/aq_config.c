/*
 * FROST Aqua - configuration defaults and validation.
 */
#include <string.h>
#include "aq_config.h"

#define HHMM(h, m) ((int16_t)((h) * 60 + (m)))

void aq_config_defaults(aq_config_t *c)
{
    memset(c, 0, sizeof(*c));
    c->version = AQ_CONFIG_VERSION;

    c->rem[AQ_REM_DRINK] = (aq_rem_cfg_t){
        .enabled = true, .mode = AQ_MODE_INTERVAL, .interval_min = 45,
        .window_start = HHMM(8, 0), .window_end = HHMM(20, 0),
        .n_times = 0, .yellow_after_min = 10, .red_after_min = 20, .sound = AQ_SND_BUBBLE,
    };
    c->rem[AQ_REM_CLEAN] = (aq_rem_cfg_t){
        .enabled = true, .mode = AQ_MODE_DAILY, .interval_min = 0,
        .window_start = AQ_NO_TIME, .window_end = AQ_NO_TIME,
        .n_times = 1, .times = { HHMM(9, 0) },
        .yellow_after_min = 60, .red_after_min = 180, .sound = AQ_SND_CHIME,
    };
    c->rem[AQ_REM_BELL] = (aq_rem_cfg_t){
        .enabled = false, .mode = AQ_MODE_DAILY, .interval_min = 0,
        .window_start = AQ_NO_TIME, .window_end = AQ_NO_TIME,
        .n_times = 1, .times = { HHMM(13, 0) },
        .yellow_after_min = 5, .red_after_min = 15, .sound = AQ_SND_ROBOT,
    };
    for (int r = 0; r < AQ_REM_COUNT; r++)
        for (int i = c->rem[r].n_times; i < AQ_MAX_TIMES; i++) c->rem[r].times[i] = AQ_NO_TIME;

    c->dock.ack_mode = AQ_ACK_ON_LIFT;
    c->dock.ack_all = true;
    c->dock.min_lift_s = 3;
    c->dock.away_after_min = 30;
    c->dock.clean_off_dock_s = 60;

    c->goal.enabled = true;
    c->goal.goal_ml = 2000;
    c->goal.sip_ml = 250;          /* 8 drinks, same as 0.3.x goal.count = 8 */
    c->goal.celebrate_s = 30;

    c->sound.enabled = true;
    c->sound.volume = 70;
    c->sound.quiet_start = HHMM(22, 0);
    c->sound.quiet_end = HHMM(7, 0);
    c->sound.red_repeat_min = 10;
    c->sound.ack_sound = true;

    c->display.brightness = 120;
    c->display.night_dim_pct = 25;
    c->display.dock_level_pct = 40;
    c->display.green = AQ_RGB(0x00FF40);
    c->display.yellow = AQ_RGB(0xFFB000);
    c->display.red = AQ_RGB(0xFF1000);
    c->display.clean = AQ_RGB(0xA000FF);
    c->display.docked = AQ_RGB(0x00FF40);
    c->display.lifted = AQ_RGB(0xFF1000);
}

static bool tod_ok(int16_t v, bool allow_none)
{
    return (allow_none && v == AQ_NO_TIME) || (v >= 0 && v < 1440);
}

#define CHECK(cond, name) do { if (!(cond)) { if (bad) *bad = (name); return false; } } while (0)

bool aq_config_validate(const aq_config_t *c, const char **bad)
{
    if (bad) *bad = NULL;
    CHECK(c->version == AQ_CONFIG_VERSION, "version");
    for (int r = 0; r < AQ_REM_COUNT; r++) {
        const aq_rem_cfg_t *x = &c->rem[r];
        CHECK(x->mode == AQ_MODE_INTERVAL || x->mode == AQ_MODE_DAILY, "reminders.mode");
        CHECK(x->mode != AQ_MODE_INTERVAL || (x->interval_min >= 1 && x->interval_min <= 1440), "reminders.interval_min");
        CHECK(tod_ok(x->window_start, true) && tod_ok(x->window_end, true), "reminders.window");
        CHECK((x->window_start == AQ_NO_TIME) == (x->window_end == AQ_NO_TIME), "reminders.window");
        CHECK(x->n_times <= AQ_MAX_TIMES, "reminders.times");
        CHECK(x->mode != AQ_MODE_DAILY || !x->enabled || x->n_times >= 1, "reminders.times");
        for (int i = 0; i < x->n_times; i++) CHECK(tod_ok(x->times[i], false), "reminders.times");
        CHECK(x->yellow_after_min >= 1 && x->red_after_min > x->yellow_after_min && x->red_after_min <= 1440,
              "reminders.red_after_min");
        CHECK(x->sound < AQ_SND_COUNT, "reminders.sound");
    }
    CHECK(c->dock.ack_mode == AQ_ACK_ON_LIFT || c->dock.ack_mode == AQ_ACK_ON_DRINK, "dock.ack");
    CHECK(c->dock.min_lift_s <= 120, "dock.min_lift_s");
    CHECK(c->dock.away_after_min >= 1 && c->dock.away_after_min <= 24 * 60, "dock.away_after_min");
    CHECK(c->dock.clean_off_dock_s <= 3600, "clean.off_dock_s");
    CHECK(c->goal.sip_ml >= 10 && c->goal.sip_ml <= 2000, "goal.sip_ml");
    CHECK(c->goal.goal_ml >= c->goal.sip_ml && c->goal.goal_ml <= 10000, "goal.goal_ml");
    CHECK(c->goal.celebrate_s <= 600, "goal.celebrate_s");
    CHECK(c->sound.volume <= 100, "sound.volume");
    CHECK(tod_ok(c->sound.quiet_start, true) && tod_ok(c->sound.quiet_end, true), "sound.quiet");
    CHECK(c->display.night_dim_pct <= 100 && c->display.dock_level_pct <= 100, "display");
    return true;
}
