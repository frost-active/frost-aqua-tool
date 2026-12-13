/*
 * Host unit tests for aqua_core: drives the real core with a fake clock and
 * fake ports, and checks the product behaviour described in the architecture doc.
 */
#include <stdio.h>
#include <string.h>
#include "aq_core.h"

static int g_fail, g_pass;
#define EXPECT(c) do { if (c) g_pass++; else { g_fail++; printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

/* ---------------------------------------------------------------- fakes */
typedef struct {
    aq_wall_t wall;
    aq_indication_t ind;
    int indications, statuses, stops, saves;
    aq_sound_t sounds[64]; int n_sounds;
    aq_log_type_t logs[128]; int n_logs;
    aq_stats_today_t saved;
} fake_t;

static aq_wall_t f_wall(void *x) { return ((fake_t *)x)->wall; }
static void f_ind(void *x, const aq_indication_t *i) { fake_t *f = x; f->ind = *i; f->indications++; }
static void f_play(void *x, aq_sound_t s) { fake_t *f = x; if (f->n_sounds < 64) f->sounds[f->n_sounds++] = s; }
static void f_stop(void *x) { ((fake_t *)x)->stops++; }
static void f_log(void *x, aq_log_type_t t, uint8_t a) { (void)a; fake_t *f = x; if (f->n_logs < 128) f->logs[f->n_logs++] = t; }
static void f_save(void *x, const aq_stats_today_t *t) { fake_t *f = x; f->saved = *t; f->saves++; }
static void f_status(void *x) { ((fake_t *)x)->statuses++; }

static fake_t F;
static aq_core_t C;
static aq_config_t CFG;

static int count_logs(aq_log_type_t t) { int n = 0; for (int i = 0; i < F.n_logs; i++) n += F.logs[i] == t; return n; }
static int count_sounds(aq_sound_t s) { int n = 0; for (int i = 0; i < F.n_sounds; i++) n += F.sounds[i] == s; return n; }

static void set_wall(int32_t day, int hh, int mm)
{
    F.wall = (aq_wall_t){ .valid = true, .day = day, .minute = (int16_t)(hh * 60 + mm), .utc = (int64_t)day * 86400 + hh * 3600 + mm * 60 };
}

static void setup(void)
{
    memset(&F, 0, sizeof(F));
    aq_config_defaults(&CFG);
    aq_core_ports_t p = { &F, f_wall, f_ind, f_play, f_stop, f_log, f_save, f_status };
    aq_core_init(&C, &CFG, &p, NULL, 0);
}

/* run the 1 s tick from t0 to t1 */
static aq_ms_t run(aq_ms_t t0, aq_ms_t t1) { for (aq_ms_t t = t0; t <= t1; t += 1000) aq_core_tick(&C, t); return t1; }

#define MIN(x) ((aq_ms_t)(x) * 60000)
#define SEC(x) ((aq_ms_t)(x) * 1000)

/* ---------------------------------------------------------------- tests */
static void test_defaults_valid(void)
{
    aq_config_t c; const char *bad = "x";
    aq_config_defaults(&c);
    EXPECT(aq_config_validate(&c, &bad));
    EXPECT(bad == NULL);
    c.rem[AQ_REM_DRINK].red_after_min = 5;   /* below yellow */
    EXPECT(!aq_config_validate(&c, &bad));
    EXPECT(bad && strcmp(bad, "reminders.red_after_min") == 0);
}

static void test_interval_escalation_without_clock(void)
{
    setup();                                  /* wall clock unsynced */
    aq_core_on_bottle(&C, true, 0);
    run(0, MIN(44));
    EXPECT(C.rem[AQ_REM_DRINK].stage == AQ_STAGE_SCHEDULED);
    run(MIN(44), MIN(45));
    EXPECT(C.rem[AQ_REM_DRINK].stage == AQ_STAGE_GREEN);
    EXPECT(count_sounds(AQ_SND_BUBBLE) == 1);
    EXPECT(F.ind.led[AQ_SYM_DROP].pattern == AQ_PAT_STEADY);
    run(MIN(45), MIN(55));
    EXPECT(C.rem[AQ_REM_DRINK].stage == AQ_STAGE_YELLOW);
    EXPECT(F.ind.led[AQ_SYM_DROP].pattern == AQ_PAT_PULSE);
    run(MIN(55), MIN(65));
    EXPECT(C.rem[AQ_REM_DRINK].stage == AQ_STAGE_RED);
    EXPECT(C.rem[AQ_REM_DRINK].reached_red == 1);
    EXPECT(count_sounds(AQ_SND_ALARM) == 1);
    run(MIN(65), MIN(75));                     /* red repeat every 10 min */
    EXPECT(count_sounds(AQ_SND_ALARM) == 2);
    /* daily reminders must not fire without a clock */
    EXPECT(C.rem[AQ_REM_CLEAN].fired == 0);
}

static void test_lift_acks_and_drink_counts(void)
{
    setup();
    set_wall(20000, 10, 0);
    aq_core_on_bottle(&C, true, 0);
    aq_core_trigger(&C, AQ_REM_DRINK, SEC(1));
    EXPECT(C.rem[AQ_REM_DRINK].stage == AQ_STAGE_GREEN);
    aq_core_on_bottle(&C, false, SEC(10));     /* lift: ack (default ack-on-lift) */
    EXPECT(C.rem[AQ_REM_DRINK].stage == AQ_STAGE_SCHEDULED);
    EXPECT(C.rem[AQ_REM_DRINK].acked == 1);
    EXPECT(count_sounds(AQ_SND_HAPPY) == 1);
    EXPECT(C.goal.drinks == 0);                /* not a drink until it comes back */
    aq_core_on_bottle(&C, true, SEC(20));      /* 10 s off the dock: a drink */
    EXPECT(C.goal.drinks == 1);
    EXPECT(C.goal.ml == 250);
    EXPECT(count_logs(AQ_LOG_DRINK) == 1);
    aq_core_on_bottle(&C, false, SEC(30));
    aq_core_on_bottle(&C, true, SEC(31));      /* 1 s: a bump */
    EXPECT(C.goal.drinks == 1);
    EXPECT(C.dock.bumps == 1);
}

static void test_drink_without_reminder_counts(void)
{
    setup();
    set_wall(20000, 10, 0);
    aq_core_on_bottle(&C, true, 0);
    aq_core_on_bottle(&C, false, SEC(5));
    aq_core_on_bottle(&C, true, SEC(15));
    EXPECT(C.goal.drinks == 1);
    EXPECT(F.saves >= 1 && F.saved.drinks == 1);
}

static void test_goal_reached_and_day_rollover(void)
{
    setup();
    set_wall(20000, 10, 0);
    aq_core_on_bottle(&C, true, 0);
    aq_ms_t t = SEC(1);
    for (int i = 0; i < 8; i++) {
        aq_core_on_bottle(&C, false, t); t += SEC(5);
        aq_core_on_bottle(&C, true, t);
        if (i < 7) t += SEC(70);                          /* stay under the chatter limit */
    }
    EXPECT(C.goal.reached);
    EXPECT(count_logs(AQ_LOG_GOAL) == 1);
    EXPECT(count_sounds(AQ_SND_MELODY) == 1);
    aq_core_tick(&C, t);
    EXPECT(F.ind.led[AQ_SYM_TROPHY].pattern == AQ_PAT_RAINBOW);
    EXPECT(F.ind.led[AQ_SYM_TROPHY].period_ms == 1200);   /* celebrating */
    run(t, t + SEC(31));
    EXPECT(F.ind.led[AQ_SYM_TROPHY].period_ms == 8000);   /* soft rainbow afterwards */
    set_wall(20001, 0, 0);                                /* midnight */
    aq_core_tick(&C, t + SEC(40));
    EXPECT(!C.goal.reached && C.goal.drinks == 0);
    EXPECT(F.ind.led[AQ_SYM_TROPHY].pattern == AQ_PAT_OFF);
}

static void test_day_held_open_without_clock(void)
{
    setup();
    aq_stats_today_t r = { 20000, 3, 750, false };
    aq_core_ports_t p = { &F, f_wall, f_ind, f_play, f_stop, f_log, f_save, f_status };
    aq_core_init(&C, &CFG, &p, &r, 0);
    run(0, SEC(5));                                       /* clock unsynced after power cut */
    EXPECT(C.goal.drinks == 3);                           /* not reset at a guessed time */
}

static void test_clean_needs_off_dock_time(void)
{
    setup();
    set_wall(20000, 8, 59);
    aq_core_on_bottle(&C, true, 0);
    aq_core_tick(&C, SEC(1));
    set_wall(20000, 9, 0);
    aq_core_tick(&C, SEC(2));
    EXPECT(C.rem[AQ_REM_CLEAN].stage == AQ_STAGE_GREEN);
    EXPECT(F.ind.led[AQ_SYM_BOTTLE].pattern == AQ_PAT_BLINK);
    aq_core_on_bottle(&C, false, SEC(10));                /* quick lift does not clear */
    aq_core_on_bottle(&C, true, SEC(15));
    EXPECT(C.rem[AQ_REM_CLEAN].stage == AQ_STAGE_GREEN);
    aq_core_on_bottle(&C, false, SEC(20));
    run(SEC(20), SEC(79));
    EXPECT(C.rem[AQ_REM_CLEAN].stage == AQ_STAGE_GREEN);
    run(SEC(80), SEC(81));                                /* 60 s off the dock */
    EXPECT(C.rem[AQ_REM_CLEAN].stage == AQ_STAGE_SCHEDULED);
    EXPECT(count_logs(AQ_LOG_CLEANED) == 1);
    /* the same slot does not fire twice in the same minute */
    aq_core_tick(&C, SEC(82));
    EXPECT(C.rem[AQ_REM_CLEAN].fired == 1);
}

static void test_daily_missed_not_stacked(void)
{
    setup();
    CFG.rem[AQ_REM_BELL].enabled = true;
    CFG.rem[AQ_REM_BELL].n_times = 2;
    CFG.rem[AQ_REM_BELL].times[0] = 13 * 60;
    CFG.rem[AQ_REM_BELL].times[1] = 14 * 60;
    aq_core_set_config(&C, &CFG, 0);
    set_wall(20000, 13, 0);
    aq_core_tick(&C, SEC(1));
    EXPECT(C.rem[AQ_REM_BELL].stage == AQ_STAGE_GREEN);
    set_wall(20000, 14, 0);
    aq_core_tick(&C, MIN(60));
    EXPECT(C.rem[AQ_REM_BELL].missed == 1);
    EXPECT(C.rem[AQ_REM_BELL].fired == 1);
}

static void test_window_and_quiet_hours(void)
{
    setup();
    set_wall(20000, 21, 0);                               /* outside 08-20 window, inside no quiet */
    aq_core_on_bottle(&C, true, 0);
    run(0, MIN(46));
    EXPECT(C.rem[AQ_REM_DRINK].stage == AQ_STAGE_SCHEDULED);
    set_wall(20000, 23, 0);                               /* quiet hours: dimmed, muted */
    aq_core_trigger(&C, AQ_REM_DRINK, MIN(47));
    EXPECT(C.rem[AQ_REM_DRINK].stage == AQ_STAGE_GREEN);
    EXPECT(count_sounds(AQ_SND_BUBBLE) == 0);
    EXPECT(F.ind.global_level == 120 * 25 / 100);
}

static void test_sensor_chatter_fault(void)
{
    setup();
    aq_core_on_bottle(&C, true, 0);
    for (int i = 1; i <= 30; i++) aq_core_on_bottle(&C, i & 1 ? false : true, i * 100);
    EXPECT(C.dock.state == AQ_DOCK_FAULT);
    EXPECT(count_logs(AQ_LOG_FAULT) == 1);
    EXPECT(F.ind.led[AQ_SYM_BOTTLE].color.r == 255 && F.ind.led[AQ_SYM_BOTTLE].pattern == AQ_PAT_PULSE);
}

static void test_overlays_priority(void)
{
    setup();
    aq_core_trigger(&C, AQ_REM_DRINK, 0);
    aq_core_identify(&C, AQ_SYM_DROP, 3000, 0);
    EXPECT(F.ind.led[AQ_SYM_DROP].color.g == 255 && F.ind.led[AQ_SYM_DROP].color.b == 255);  /* white */
    aq_core_set_overlay(&C, AQ_OVERLAY_FAULT, true, 0);
    EXPECT(F.ind.led[AQ_SYM_BELL].color.r == 255 && F.ind.led[AQ_SYM_BELL].color.g == 0);
    EXPECT(F.ind.led[AQ_SYM_DROP].color.b == 255);  /* identify still wins */
    aq_core_tick(&C, SEC(4));                       /* identify expired */
    EXPECT(F.ind.led[AQ_SYM_DROP].color.r == 255 && F.ind.led[AQ_SYM_DROP].color.g == 0);
}

static void test_long_uptime(void)
{
    /* 60 days of uptime: past the 49.7-day uint32 wrap of the 0.3.x millis() */
    setup();
    aq_ms_t base = (aq_ms_t)60 * 24 * 3600 * 1000;
    aq_core_ports_t p = { &F, f_wall, f_ind, f_play, f_stop, f_log, f_save, f_status };
    aq_core_init(&C, &CFG, &p, NULL, base);
    run(base, base + MIN(45));
    EXPECT(C.rem[AQ_REM_DRINK].stage == AQ_STAGE_GREEN);
}

static void test_render(void)
{
    aq_led_cmd_t blink = { AQ_PAT_BLINK, { 255, 0, 0 }, 800, 255 };
    EXPECT(aq_indication_render(&blink, 255, 100).r > 250);
    EXPECT(aq_indication_render(&blink, 255, 500).r == 0);
    aq_led_cmd_t st = { AQ_PAT_STEADY, { 200, 100, 0 }, 0, 255 };
    aq_rgb_t half = aq_indication_render(&st, 128, 0);
    EXPECT(half.r == 100 && half.g == 50);
}

int main(void)
{
    struct { const char *name; void (*fn)(void); } tests[] = {
        { "defaults_valid", test_defaults_valid },
        { "interval_escalation_without_clock", test_interval_escalation_without_clock },
        { "lift_acks_and_drink_counts", test_lift_acks_and_drink_counts },
        { "drink_without_reminder_counts", test_drink_without_reminder_counts },
        { "goal_reached_and_day_rollover", test_goal_reached_and_day_rollover },
        { "day_held_open_without_clock", test_day_held_open_without_clock },
        { "clean_needs_off_dock_time", test_clean_needs_off_dock_time },
        { "daily_missed_not_stacked", test_daily_missed_not_stacked },
        { "window_and_quiet_hours", test_window_and_quiet_hours },
        { "sensor_chatter_fault", test_sensor_chatter_fault },
        { "overlays_priority", test_overlays_priority },
        { "long_uptime", test_long_uptime },
        { "render", test_render },
    };
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        int before = g_fail;
        tests[i].fn();
        printf("%s %s\n", g_fail == before ? "PASS" : "FAIL", tests[i].name);
    }
    printf("\n%d checks passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
