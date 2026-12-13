/*
 * FROST Aqua - JSON mapping of config and status.
 *
 * Field names stay compatible with schema frost-aqua-reminders/1 (fw 0.3.x),
 * so the current desktop tool and console keep working. New fields are added
 * under the same objects.
 */
#include <stdio.h>
#include <string.h>
#include "cJSON.h"
#include "comm_json.h"

/* ------------------------------------------------------------------ helpers */

static const cJSON *jget(const cJSON *o, const char *k) { return o ? cJSON_GetObjectItemCaseSensitive(o, k) : NULL; }
static const char *jstr(const cJSON *o, const char *k) { const cJSON *v = jget(o, k); return cJSON_IsString(v) ? v->valuestring : NULL; }
static bool jnum(const cJSON *o, const char *k, double *out)
{
    const cJSON *v = jget(o, k);
    if (!cJSON_IsNumber(v)) return false;
    *out = v->valuedouble;
    return true;
}
static void jbool(const cJSON *o, const char *k, bool *out) { const cJSON *v = jget(o, k); if (cJSON_IsBool(v)) *out = cJSON_IsTrue(v); }

static int16_t parse_hhmm(const char *s)
{
    int h, m;
    if (!s || sscanf(s, "%d:%d", &h, &m) != 2 || h < 0 || h > 23 || m < 0 || m > 59) return -2;
    return (int16_t)(h * 60 + m);
}
static void fmt_hhmm(int16_t v, char out[6])
{
    unsigned m = (unsigned)v % 1440u;
    snprintf(out, 6, "%02u:%02u", (m / 60u) % 24u, m % 60u);
}

static bool parse_color(const char *s, aq_rgb_t *out)
{
    unsigned v;
    if (!s) return true;                       /* absent = unchanged */
    if (s[0] == '#') s++;
    if (strlen(s) != 6 || sscanf(s, "%6x", &v) != 1) return false;
    *out = AQ_RGB(v);
    return true;
}
static void add_color(cJSON *o, const char *k, aq_rgb_t c)
{
    char b[8];
    snprintf(b, sizeof(b), "#%02X%02X%02X", c.r, c.g, c.b);
    cJSON_AddStringToObject(o, k, b);
}

/* window/quiet: object {start,end} sets it, false clears it, absent keeps it */
static bool parse_span(const cJSON *o, int16_t *start, int16_t *end)
{
    if (!o) return true;
    if (cJSON_IsFalse(o)) { *start = *end = AQ_NO_TIME; return true; }
    if (!cJSON_IsObject(o)) return false;
    int16_t a = parse_hhmm(jstr(o, "start")), b = parse_hhmm(jstr(o, "end"));
    if (a < 0 || b < 0) return false;
    *start = a; *end = b;
    return true;
}
static void add_span(cJSON *parent, const char *k, int16_t s, int16_t e)
{
    if (s == AQ_NO_TIME) { cJSON_AddFalseToObject(parent, k); return; }
    char b[6];
    cJSON *o = cJSON_AddObjectToObject(parent, k);
    fmt_hhmm(s, b); cJSON_AddStringToObject(o, "start", b);
    fmt_hhmm(e, b); cJSON_AddStringToObject(o, "end", b);
}

#define FAIL(msg) do { *err = (msg); return false; } while (0)

/* ------------------------------------------------------------------ config in */

bool comm_json_to_config(const cJSON *d, aq_config_t *c, const char **err)
{
    double v;
    const char *s = jstr(d, "schema");
    if (s && strcmp(s, "frost-aqua-reminders/1") && strcmp(s, "frost-aqua-config/2")) FAIL("schema");

    if (jnum(d, "brightness", &v)) { if (v < 0 || v > 255) FAIL("brightness"); c->display.brightness = (uint8_t)v; }
    const cJSON *col = jget(d, "colors");
    if (!parse_color(jstr(col, "green"), &c->display.green) || !parse_color(jstr(col, "yellow"), &c->display.yellow) ||
        !parse_color(jstr(col, "red"), &c->display.red)) FAIL("colors");

    const cJSON *ack = jget(d, "ack");
    if (ack) {
        if ((s = jstr(ack, "edge"))) {
            if (!strcmp(s, "lift") || !strcmp(s, "any")) c->dock.ack_mode = AQ_ACK_ON_LIFT;
            else if (!strcmp(s, "drink") || !strcmp(s, "place")) c->dock.ack_mode = AQ_ACK_ON_DRINK;
            else FAIL("ack.edge");
        }
        if ((s = jstr(ack, "clears"))) {
            if (!strcmp(s, "all")) c->dock.ack_all = true;
            else if (!strcmp(s, "oldest")) c->dock.ack_all = false;
            else FAIL("ack.clears");
        }
        if (jnum(ack, "min_lift_s", &v)) c->dock.min_lift_s = (uint16_t)v;
        if (jnum(ack, "away_after_min", &v)) c->dock.away_after_min = (uint16_t)v;
    }

    const cJSON *snd = jget(d, "sound");
    if (snd) {
        jbool(snd, "enabled", &c->sound.enabled);
        if (jnum(snd, "volume", &v)) { if (v < 0 || v > 100) FAIL("sound.volume"); c->sound.volume = (uint8_t)v; }
        if (!parse_span(jget(snd, "quiet"), &c->sound.quiet_start, &c->sound.quiet_end)) FAIL("sound.quiet");
        if (jnum(snd, "red_repeat_min", &v)) { if (v < 0 || v > 255) FAIL("sound.red_repeat_min"); c->sound.red_repeat_min = (uint8_t)v; }
        jbool(snd, "ack_sound", &c->sound.ack_sound);
    }

    const cJSON *go = jget(d, "goal");
    if (go) {
        jbool(go, "enabled", &c->goal.enabled);
        if (jnum(go, "sip_ml", &v)) c->goal.sip_ml = (uint16_t)v;
        if (jnum(go, "goal_ml", &v)) c->goal.goal_ml = (uint16_t)v;
        else if (jnum(go, "count", &v)) {                       /* v1: drinks per day */
            if (v < 1 || v > 50) FAIL("goal.count");
            c->goal.goal_ml = (uint16_t)(v * c->goal.sip_ml);
        }
        if (jnum(go, "celebrate_s", &v)) c->goal.celebrate_s = (uint16_t)v;
    }

    const cJSON *dk = jget(d, "dock");
    if (dk) {
        if (!parse_color(jstr(dk, "present"), &c->display.docked) || !parse_color(jstr(dk, "lifted"), &c->display.lifted))
            FAIL("dock colors");
        if (jnum(dk, "level_pct", &v)) { if (v < 0 || v > 100) FAIL("dock.level_pct"); c->display.dock_level_pct = (uint8_t)v; }
    }
    const cJSON *cl = jget(d, "clean");
    if (cl) {
        if (!parse_color(jstr(cl, "color"), &c->display.clean)) FAIL("clean.color");
        if (jnum(cl, "off_dock_s", &v)) c->dock.clean_off_dock_s = (uint16_t)v;
    }
    const cJSON *disp = jget(d, "display");
    if (disp && jnum(disp, "night_dim_pct", &v)) c->display.night_dim_pct = (uint8_t)v;

    const cJSON *o;
    cJSON_ArrayForEach(o, jget(d, "reminders")) {
        aq_rem_id_t id;
        if (!aq_rem_from_name(jstr(o, "id"), &id)) FAIL("reminders.id");
        aq_rem_cfg_t *r = &c->rem[id];
        jbool(o, "enabled", &r->enabled);
        if ((s = jstr(o, "mode"))) {
            if (!strcmp(s, "interval")) r->mode = AQ_MODE_INTERVAL;
            else if (!strcmp(s, "daily")) r->mode = AQ_MODE_DAILY;
            else FAIL("reminders.mode");
        }
        if (jnum(o, "interval_min", &v)) r->interval_min = (uint16_t)v;
        const cJSON *tt = jget(o, "times");
        if (cJSON_IsArray(tt)) {
            uint8_t n = 0;
            const cJSON *t;
            cJSON_ArrayForEach(t, tt) {
                int16_t m = cJSON_IsString(t) ? parse_hhmm(t->valuestring) : -2;
                if (m < 0 || n >= AQ_MAX_TIMES) FAIL("reminders.times");
                r->times[n++] = m;
            }
            r->n_times = n;
        }
        if (!parse_span(jget(o, "window"), &r->window_start, &r->window_end)) FAIL("reminders.window");
        if (jnum(o, "yellow_after_min", &v)) r->yellow_after_min = (uint16_t)v;
        if (jnum(o, "red_after_min", &v)) r->red_after_min = (uint16_t)v;
        if ((s = jstr(o, "sound")) && !aq_sound_from_name(s, &r->sound)) FAIL("reminders.sound");
    }
    return aq_config_validate(c, err);
}

/* ------------------------------------------------------------------ config out */

cJSON *comm_config_to_json(const aq_config_t *c, uint8_t v)
{
    char b[6];
    cJSON *d = cJSON_CreateObject();
    cJSON_AddStringToObject(d, "schema", v >= 2 ? "frost-aqua-config/2" : "frost-aqua-reminders/1");
    cJSON_AddNumberToObject(d, "brightness", c->display.brightness);
    cJSON *col = cJSON_AddObjectToObject(d, "colors");
    add_color(col, "green", c->display.green);
    add_color(col, "yellow", c->display.yellow);
    add_color(col, "red", c->display.red);
    cJSON *ack = cJSON_AddObjectToObject(d, "ack");
    cJSON_AddStringToObject(ack, "edge", c->dock.ack_mode == AQ_ACK_ON_LIFT ? "lift" : "drink");
    cJSON_AddStringToObject(ack, "clears", c->dock.ack_all ? "all" : "oldest");
    cJSON_AddNumberToObject(ack, "min_lift_s", c->dock.min_lift_s);
    cJSON_AddNumberToObject(ack, "away_after_min", c->dock.away_after_min);
    cJSON *snd = cJSON_AddObjectToObject(d, "sound");
    cJSON_AddBoolToObject(snd, "enabled", c->sound.enabled);
    cJSON_AddNumberToObject(snd, "volume", c->sound.volume);
    add_span(snd, "quiet", c->sound.quiet_start, c->sound.quiet_end);
    cJSON_AddNumberToObject(snd, "red_repeat_min", c->sound.red_repeat_min);
    cJSON_AddBoolToObject(snd, "ack_sound", c->sound.ack_sound);
    cJSON *go = cJSON_AddObjectToObject(d, "goal");
    cJSON_AddBoolToObject(go, "enabled", c->goal.enabled);
    cJSON_AddNumberToObject(go, "goal_ml", c->goal.goal_ml);
    cJSON_AddNumberToObject(go, "sip_ml", c->goal.sip_ml);
    cJSON_AddNumberToObject(go, "count", (c->goal.goal_ml + c->goal.sip_ml - 1) / c->goal.sip_ml);
    cJSON_AddNumberToObject(go, "celebrate_s", c->goal.celebrate_s);
    cJSON *dk = cJSON_AddObjectToObject(d, "dock");
    add_color(dk, "present", c->display.docked);
    add_color(dk, "lifted", c->display.lifted);
    cJSON_AddNumberToObject(dk, "level_pct", c->display.dock_level_pct);
    cJSON *cl = cJSON_AddObjectToObject(d, "clean");
    add_color(cl, "color", c->display.clean);
    cJSON_AddNumberToObject(cl, "off_dock_s", c->dock.clean_off_dock_s);
    cJSON *disp = cJSON_AddObjectToObject(d, "display");
    cJSON_AddNumberToObject(disp, "night_dim_pct", c->display.night_dim_pct);
    cJSON *arr = cJSON_AddArrayToObject(d, "reminders");
    for (int i = 0; i < AQ_REM_COUNT; i++) {
        const aq_rem_cfg_t *r = &c->rem[i];
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", aq_rem_name((aq_rem_id_t)i));
        cJSON_AddBoolToObject(o, "enabled", r->enabled);
        cJSON_AddStringToObject(o, "mode", r->mode == AQ_MODE_INTERVAL ? "interval" : "daily");
        if (r->mode == AQ_MODE_INTERVAL) cJSON_AddNumberToObject(o, "interval_min", r->interval_min);
        cJSON *tt = cJSON_AddArrayToObject(o, "times");
        for (int k = 0; k < r->n_times; k++) { fmt_hhmm(r->times[k], b); cJSON_AddItemToArray(tt, cJSON_CreateString(b)); }
        add_span(o, "window", r->window_start, r->window_end);
        cJSON_AddNumberToObject(o, "yellow_after_min", r->yellow_after_min);
        cJSON_AddNumberToObject(o, "red_after_min", r->red_after_min);
        cJSON_AddStringToObject(o, "sound", aq_sound_name(r->sound));
        cJSON_AddItemToArray(arr, o);
    }
    return d;
}

/* ------------------------------------------------------------------ status out */

cJSON *comm_status_to_json(const aq_status_t *st, const aq_config_t *c, uint8_t v)
{
    cJSON *d = cJSON_CreateObject();
    cJSON_AddStringToObject(d, "schema", v >= 2 ? "frost-aqua-status/2" : "frost-aqua-status/1");
    cJSON_AddBoolToObject(d, "bottle_present", st->bottle_present);
    cJSON_AddStringToObject(d, "dock", aq_dock_name(st->dock));
    cJSON *go = cJSON_AddObjectToObject(d, "goal");
    cJSON_AddNumberToObject(go, "today", st->goal.drinks);
    cJSON_AddNumberToObject(go, "ml", st->goal.ml);
    cJSON_AddNumberToObject(go, "target_ml", c->goal.goal_ml);
    cJSON_AddNumberToObject(go, "target", (c->goal.goal_ml + c->goal.sip_ml - 1) / c->goal.sip_ml);
    cJSON_AddBoolToObject(go, "reached", st->goal.reached);
    cJSON *arr = cJSON_AddArrayToObject(d, "reminders");
    for (int i = 0; i < AQ_REM_COUNT; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", aq_rem_name((aq_rem_id_t)i));
        cJSON_AddStringToObject(o, "state", aq_stage_name(st->rem[i].stage));
        if (st->rem[i].active_s >= 0) cJSON_AddNumberToObject(o, "active_s", st->rem[i].active_s);
        if (st->rem[i].next_in_s >= 0) cJSON_AddNumberToObject(o, "next_in_s", st->rem[i].next_in_s);
        cJSON_AddNumberToObject(o, "acks", st->rem[i].acked);
        cJSON_AddNumberToObject(o, "reached_red", st->rem[i].reached_red);
        cJSON_AddNumberToObject(o, "missed", st->rem[i].missed);
        cJSON_AddNumberToObject(o, "last_ack_s", st->rem[i].last_ack_s);
        cJSON_AddItemToArray(arr, o);
    }
    return d;
}
