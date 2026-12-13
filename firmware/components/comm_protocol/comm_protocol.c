/*
 * FROST Aqua - protocol task: framing, auth, dispatch, replies.
 *
 * Request lifecycle (no shared buffers):
 *   transport rx -> comm_rx() assembles a line into a pool request
 *   -> EV_REPLY-less path: comm task parses and handles read-only commands itself
 *   -> or EV_REQUEST to the app task, which fills the reply and returns EV_REPLY
 *   -> comm task serialises the reply, sends it, frees the request
 */
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_app_desc.h"
#include "esp_task_wdt.h"
#include "esp_mac.h"
#include "mbedtls/base64.h"
#include "cJSON.h"
#include "aq_events.h"
#include "svc_time.h"
#include "svc_storage.h"
#include "svc_health.h"
#include "svc_ota.h"
#include "comm_protocol.h"
#include "comm_json.h"

#define POOL 3
#define HISTORY_MAX 64

static const char *TAG = "comm";

static const aq_transport_t *s_tp[AQ_MAX_TRANSPORTS];
static int s_ntp;

static aq_req_t s_pool[POOL];
static bool s_used[POOL];
static SemaphoreHandle_t s_pool_lock;

/* per-transport line assembly: written only by that transport's rx context */
static struct { aq_req_t *req; size_t len; bool overflow; } s_rx[AQ_MAX_TRANSPORTS];

static aq_config_t s_cfg;          /* the protocol's copy of the active config (comm task only) */
static uint32_t s_dropped_lines;

/* ------------------------------------------------------------------ pool */

static aq_req_t *req_alloc(void)
{
    aq_req_t *r = NULL;
    xSemaphoreTake(s_pool_lock, portMAX_DELAY);
    for (int i = 0; i < POOL; i++) if (!s_used[i]) { s_used[i] = true; r = &s_pool[i]; break; }
    xSemaphoreGive(s_pool_lock);
    return r;
}

static void req_free(aq_req_t *r)
{
    xSemaphoreTake(s_pool_lock, portMAX_DELAY);
    s_used[r - s_pool] = false;
    xSemaphoreGive(s_pool_lock);
}

/* ------------------------------------------------------------------ rx */

int comm_register_transport(const aq_transport_t *t)
{
    if (s_ntp >= AQ_MAX_TRANSPORTS) return -1;
    s_tp[s_ntp] = t;
    return s_ntp++;
}

void comm_rx(int tp, const uint8_t *data, size_t n)
{
    if (tp < 0 || tp >= s_ntp) return;
    for (size_t i = 0; i < n; i++) {
        char ch = (char)data[i];
        if (ch == '\n' || ch == '\r') {
            aq_req_t *r = s_rx[tp].req;
            if (r && s_rx[tp].len && !s_rx[tp].overflow) {
                r->line[s_rx[tp].len] = 0;
                r->transport = (uint8_t)tp;
                aq_event_t e = { .type = EV_REQUEST, .source = 1, .u.ptr = r };
                if (aq_evt_post(AQ_Q_COMM, &e)) s_rx[tp].req = NULL;
            } else if (s_rx[tp].overflow) {
                s_dropped_lines++;
            }
            s_rx[tp].len = 0;
            s_rx[tp].overflow = false;
            continue;
        }
        if (!s_rx[tp].req && !(s_rx[tp].req = req_alloc())) { s_dropped_lines++; return; }   /* busy: drop */
        if (s_rx[tp].len < AQ_LINE_MAX - 1) s_rx[tp].req->line[s_rx[tp].len++] = ch;
        else s_rx[tp].overflow = true;
    }
}

/* ------------------------------------------------------------------ tx */

static void send_doc(int tp, cJSON *d)
{
    char *s = cJSON_PrintUnformatted(d);
    cJSON_Delete(d);
    if (!s) return;
    if (tp >= 0) {
        if (s_tp[tp]->is_open()) s_tp[tp]->send(s, strlen(s));
    } else {
        for (int i = 0; i < s_ntp; i++) if (s_tp[i]->is_open()) s_tp[i]->send(s, strlen(s));
    }
    cJSON_free(s);
}

static cJSON *reply_doc(const aq_req_t *r, bool ok, const char *code, const char *msg)
{
    cJSON *d = cJSON_CreateObject();
    if (r->id >= 0) cJSON_AddNumberToObject(d, "id", r->id);
    cJSON_AddBoolToObject(d, "ok", ok);
    if (!ok && r->v >= 2 && code) cJSON_AddStringToObject(d, "code", code);
    if (msg) cJSON_AddStringToObject(d, ok ? "info" : "error", msg);
    return d;
}

static void reply(aq_req_t *r, bool ok, const char *code, const char *msg)
{
    send_doc(r->transport, reply_doc(r, ok, code, msg));
}

/* ------------------------------------------------------------------ commands handled here */

static void device_id(char out[13]);

static void do_get_info(aq_req_t *r)
{
    const esp_app_desc_t *a = esp_app_get_description();
    char id[13];
    device_id(id);
    cJSON *d = reply_doc(r, true, NULL, NULL);
    cJSON_AddStringToObject(d, "schema", "frost-aqua-info/1");
    cJSON_AddStringToObject(d, "fw", a->version);
    cJSON_AddStringToObject(d, "build", a->date);
    cJSON_AddStringToObject(d, "idf", a->idf_ver);
    cJSON_AddStringToObject(d, "device_id", id);
    cJSON_AddNumberToObject(d, "protocol", 2);
    send_doc(r->transport, d);
}

static void do_get_diag(aq_req_t *r)
{
    svc_health_info_t h;
    svc_health_get(&h);
    cJSON *d = reply_doc(r, true, NULL, NULL);
    cJSON_AddStringToObject(d, "schema", "frost-aqua-diag/1");
    cJSON_AddStringToObject(d, "reset_reason", h.reset_reason);
    cJSON_AddNumberToObject(d, "boots", h.boot_count);
    cJSON_AddNumberToObject(d, "abnormal_resets", h.abnormal_count);
    cJSON_AddBoolToObject(d, "safe_mode", h.safe_mode);
    cJSON_AddNumberToObject(d, "uptime_s", h.uptime_s);
    cJSON_AddNumberToObject(d, "heap_free", h.free_heap);
    cJSON_AddNumberToObject(d, "heap_min", h.min_free_heap);
    cJSON_AddNumberToObject(d, "heap_largest", h.largest_block);
    cJSON_AddNumberToObject(d, "time_sync", svc_time_sync_state());
    cJSON_AddNumberToObject(d, "time_age_s", (double)svc_time_age_s());
    cJSON_AddNumberToObject(d, "dropped_lines", s_dropped_lines);
    cJSON *q = cJSON_AddArrayToObject(d, "queue_overflows");
    for (int i = 0; i < AQ_Q_COUNT; i++) cJSON_AddItemToArray(q, cJSON_CreateNumber(aq_evt_overflows((aq_queue_id_t)i)));
    svc_fault_rec_t f[SVC_HEALTH_FAULTS];
    int n = svc_health_faults(f, SVC_HEALTH_FAULTS);
    cJSON *fa = cJSON_AddArrayToObject(d, "faults");
    for (int i = 0; i < n; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "code", f[i].code);
        cJSON_AddNumberToObject(o, "arg", f[i].arg);
        cJSON_AddNumberToObject(o, "utc", f[i].utc);
        cJSON_AddNumberToObject(o, "uptime_s", f[i].uptime_s);
        cJSON_AddItemToArray(fa, o);
    }
    send_doc(r->transport, d);
}

static void do_get_history(aq_req_t *r, const cJSON *d)
{
    static svc_log_rec_t recs[HISTORY_MAX];
    const cJSON *f = cJSON_GetObjectItem(d, "from"), *t = cJSON_GetObjectItem(d, "to");
    uint32_t from = cJSON_IsNumber(f) ? (uint32_t)f->valuedouble : 0;
    uint32_t to = cJSON_IsNumber(t) ? (uint32_t)t->valuedouble : UINT32_MAX - 1;
    size_t n = svc_storage_log_read(from, to, recs, HISTORY_MAX);
    cJSON *o = reply_doc(r, true, NULL, NULL);
    cJSON_AddStringToObject(o, "schema", "frost-aqua-history/1");
    cJSON *ev = cJSON_AddArrayToObject(o, "events");
    for (size_t i = 0; i < n; i++) {
        cJSON *a = cJSON_CreateArray();             /* compact: [utc, type, arg] */
        cJSON_AddItemToArray(a, cJSON_CreateNumber(recs[i].utc));
        cJSON_AddItemToArray(a, cJSON_CreateNumber(recs[i].type));
        cJSON_AddItemToArray(a, cJSON_CreateNumber(recs[i].arg));
        cJSON_AddItemToArray(ev, a);
    }
    cJSON_AddBoolToObject(o, "more", n == HISTORY_MAX);
    send_doc(r->transport, o);
}

static bool hex32(const char *s, uint8_t out[32])
{
    if (!s || strlen(s) != 64) return false;
    for (int i = 0; i < 32; i++) { unsigned v; if (sscanf(s + 2 * i, "%2x", &v) != 1) return false; out[i] = (uint8_t)v; }
    return true;
}

static void do_ota(aq_req_t *r, const char *cmd, const cJSON *d)
{
    static uint8_t chunk[3072];
    if (!strcmp(cmd, "ota_begin")) {
        const cJSON *sz = cJSON_GetObjectItem(d, "size");
        uint8_t sha[32];
        if (!cJSON_IsNumber(sz) || !hex32(cJSON_GetStringValue(cJSON_GetObjectItem(d, "sha256")), sha)) {
            reply(r, false, "E_SCHEMA", "size and sha256 (hex) required"); return;
        }
        esp_err_t e = svc_ota_begin((uint32_t)sz->valuedouble, sha);
        reply(r, e == ESP_OK, "E_OTA", e == ESP_OK ? "send ota_data" : esp_err_to_name(e));
    } else if (!strcmp(cmd, "ota_data")) {        /* USB path: base64 chunks; BLE uses its own characteristic */
        const char *b64 = cJSON_GetStringValue(cJSON_GetObjectItem(d, "data"));
        const cJSON *off = cJSON_GetObjectItem(d, "offset");
        size_t n = 0;
        if (!b64 || !cJSON_IsNumber(off) ||
            mbedtls_base64_decode(chunk, sizeof(chunk), &n, (const unsigned char *)b64, strlen(b64)) != 0) {
            reply(r, false, "E_SCHEMA", "offset and base64 data required"); return;
        }
        esp_err_t e = svc_ota_write((uint32_t)off->valuedouble, chunk, n);
        cJSON *o = reply_doc(r, e == ESP_OK, "E_OTA", e == ESP_OK ? NULL : esp_err_to_name(e));
        cJSON_AddNumberToObject(o, "received", svc_ota_received());
        send_doc(r->transport, o);
    } else if (!strcmp(cmd, "ota_end")) {
        esp_err_t e = svc_ota_end();
        reply(r, e == ESP_OK, "E_OTA", e == ESP_OK ? "verified, restarting" : esp_err_to_name(e));
        if (e == ESP_OK) {
            svc_time_checkpoint();
            svc_storage_flush();
            vTaskDelay(pdMS_TO_TICKS(300));
            esp_restart();
        }
    } else {
        svc_ota_abort();
        reply(r, true, NULL, "aborted");
    }
}

/* ------------------------------------------------------------------ dispatch */

typedef struct { const char *name; aq_access_t need; } cmd_rule_t;

static const cmd_rule_t RULES[] = {
    { "get_status", AQ_ACCESS_READ }, { "get_config", AQ_ACCESS_READ }, { "get_info", AQ_ACCESS_READ },
    { "get_diag", AQ_ACCESS_READ },   { "get_history", AQ_ACCESS_READ },
    { "set_time", AQ_ACCESS_USER },   { "ack", AQ_ACCESS_USER },        { "trigger", AQ_ACCESS_USER },
    { "identify", AQ_ACCESS_USER },   { "celebrate", AQ_ACCESS_USER },  { "goal_reset", AQ_ACCESS_USER },
    { "play", AQ_ACCESS_USER },
    { "factory_reset", AQ_ACCESS_USER }, { "ota_begin", AQ_ACCESS_USER }, { "ota_data", AQ_ACCESS_USER },
    { "ota_end", AQ_ACCESS_USER },    { "ota_abort", AQ_ACCESS_USER },
};

static int needed(const char *cmd)
{
    for (size_t i = 0; i < sizeof(RULES) / sizeof(RULES[0]); i++) if (!strcmp(RULES[i].name, cmd)) return (int)RULES[i].need;
    return -1;   /* unknown */
}

static void device_id(char out[13])
{
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_BT);
    snprintf(out, 13, "%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

/* returns true if the request was forwarded to the app task (ownership moved) */
static bool handle_line(aq_req_t *r)
{
    cJSON *d = cJSON_Parse(r->line);
    r->id = -1; r->v = 1; r->cmd = CMD_NONE;
    if (!d || !cJSON_IsObject(d)) { reply(r, false, "E_PARSE", "invalid JSON"); cJSON_Delete(d); return false; }
    const cJSON *idj = cJSON_GetObjectItem(d, "id"), *vj = cJSON_GetObjectItem(d, "v");
    if (cJSON_IsNumber(idj)) r->id = (int32_t)idj->valuedouble;
    if (cJSON_IsNumber(vj)) r->v = (uint8_t)vj->valuedouble;
    aq_access_t have = s_tp[r->transport]->access();
    const char *cmd = cJSON_GetStringValue(cJSON_GetObjectItem(d, "cmd"));
    bool forward = false;

    if (!cmd) {                                            /* a (partial) config document */
        const char *err = NULL;
        if (have < AQ_ACCESS_USER) reply(r, false, "E_AUTH", "pair the app to change settings");
        else {
            r->cfg = s_cfg;
            if (comm_json_to_config(d, &r->cfg, &err)) {
                /* v1 documents may carry the time too */
                const cJSON *t = cJSON_GetObjectItem(d, "time"), *tz = cJSON_GetObjectItem(d, "tz_offset_min");
                if (cJSON_IsNumber(t))
                    svc_time_set((int64_t)t->valuedouble, NULL, cJSON_IsNumber(tz) ? (int16_t)tz->valuedouble : INT16_MIN);
                r->cmd = CMD_SET_CONFIG; forward = true;
            } else reply(r, false, "E_RANGE", err ? err : "invalid config");
        }
        cJSON_Delete(d);
        if (forward) { aq_event_t e = { .type = EV_REQUEST, .u.ptr = r }; forward = aq_evt_post(AQ_Q_APP, &e); }
        if (!forward && r->cmd == CMD_SET_CONFIG) reply(r, false, "E_BUSY", "busy, retry");
        return forward;
    }

    int need = needed(cmd);
    if (need < 0) { reply(r, false, "E_UNKNOWN_CMD", "unknown cmd"); cJSON_Delete(d); return false; }
    if ((int)have < need) { reply(r, false, "E_AUTH", "pair the app to do this"); cJSON_Delete(d); return false; }

    const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(d, "id_name"));
    if (!id) id = cJSON_GetStringValue(cJSON_GetObjectItem(d, "id"));   /* v1 uses "id" for the reminder */
    const cJSON *num;

    if (!strcmp(cmd, "get_config")) send_doc(r->transport, comm_config_to_json(&s_cfg, r->v));
    else if (!strcmp(cmd, "get_info")) do_get_info(r);
    else if (!strcmp(cmd, "get_diag")) do_get_diag(r);
    else if (!strcmp(cmd, "get_history")) do_get_history(r, d);
    else if (!strncmp(cmd, "ota_", 4)) do_ota(r, cmd, d);
    else if (!strcmp(cmd, "set_time")) {
        const cJSON *t = cJSON_GetObjectItem(d, "time"), *tzo = cJSON_GetObjectItem(d, "tz_offset_min");
        const char *tz = cJSON_GetStringValue(cJSON_GetObjectItem(d, "tz"));
        if (!cJSON_IsNumber(t)) reply(r, false, "E_SCHEMA", "time (unix seconds) missing");
        else if (svc_time_set((int64_t)t->valuedouble, tz, cJSON_IsNumber(tzo) ? (int16_t)tzo->valuedouble : INT16_MIN) != ESP_OK)
            reply(r, false, "E_RANGE", "time out of range");
        else { r->cmd = CMD_TIME_CHANGED; forward = true; }
    } else if (!strcmp(cmd, "get_status")) { r->cmd = CMD_GET_STATUS; forward = true; }
    else if (!strcmp(cmd, "ack")) {
        r->arg.rem = AQ_REM_ALL;
        if (id && !aq_rem_from_name(id, &r->arg.rem)) reply(r, false, "E_RANGE", "unknown id");
        else { r->cmd = CMD_ACK; forward = true; }
    } else if (!strcmp(cmd, "trigger")) {
        if (!aq_rem_from_name(id, &r->arg.rem)) reply(r, false, "E_RANGE", "unknown id");
        else { r->cmd = CMD_TRIGGER; forward = true; }
    } else if (!strcmp(cmd, "identify")) {
        num = cJSON_GetObjectItem(d, "led");
        if (!cJSON_IsNumber(num) || num->valueint < 0 || num->valueint >= AQ_SYM_COUNT)
            reply(r, false, "E_RANGE", "led must be 0-3 (drop, bell, bottle, trophy)");
        else { r->arg.identify.sym = (aq_symbol_t)num->valueint; r->arg.identify.ms = 3000; r->cmd = CMD_IDENTIFY; forward = true; }
    } else if (!strcmp(cmd, "celebrate")) { r->cmd = CMD_CELEBRATE; forward = true; }
    else if (!strcmp(cmd, "goal_reset")) { r->cmd = CMD_GOAL_RESET; forward = true; }
    else if (!strcmp(cmd, "play")) {
        num = cJSON_GetObjectItem(d, "volume");
        if (!aq_sound_from_name(cJSON_GetStringValue(cJSON_GetObjectItem(d, "sound")), &r->arg.play.s))
            reply(r, false, "E_RANGE", "unknown sound");
        else { r->arg.play.volume = cJSON_IsNumber(num) ? (int16_t)num->valueint : -1; r->cmd = CMD_PLAY; forward = true; }
    } else if (!strcmp(cmd, "factory_reset")) {
        /* admin action: over BLE the app must echo the device id from get_info, so a stray write can't wipe a unit */
        char devid[13];
        device_id(devid);
        const char *confirm = cJSON_GetStringValue(cJSON_GetObjectItem(d, "confirm"));
        if (have < AQ_ACCESS_ADMIN && (!confirm || strcmp(confirm, devid) != 0))
            reply(r, false, "E_AUTH", "confirm must be the device_id from get_info");
        else { r->cmd = CMD_FACTORY_RESET; forward = true; }
    }

    cJSON_Delete(d);
    if (forward) {
        aq_event_t e = { .type = EV_REQUEST, .u.ptr = r };
        if (!aq_evt_post(AQ_Q_APP, &e)) { reply(r, false, "E_BUSY", "busy, retry"); forward = false; }
    }
    return forward;
}

static void handle_reply(aq_req_t *r)
{
    bool ok = r->result == ESP_OK;
    if (r->cmd == CMD_SET_CONFIG && ok) s_cfg = r->cfg;
    if (r->cmd == CMD_GET_STATUS && ok) {
        cJSON *d = comm_status_to_json(&r->status, &s_cfg, r->v);
        if (r->id >= 0) cJSON_AddNumberToObject(d, "id", r->id);
        send_doc(r->transport, d);
    } else {
        reply(r, ok, ok ? NULL : "E_RANGE", r->message);
    }
}

static void comm_task(void *arg)
{
    (void)arg;
    esp_task_wdt_add(NULL);
    for (;;) {
        aq_event_t e;
        esp_task_wdt_reset();
        if (!aq_evt_wait(AQ_Q_COMM, &e, 1000)) continue;
        aq_req_t *r = e.u.ptr;
        switch (e.type) {
        case EV_REQUEST:                 /* a line from a transport */
            if (!handle_line(r)) req_free(r);
            break;
        case EV_REPLY:                   /* the app task finished a request */
            handle_reply(r);
            req_free(r);
            break;
        case EV_STATUS_CHANGED: {
            if (!r) break;               /* status snapshot arrives in a pool request */
            cJSON *d = comm_status_to_json(&r->status, &s_cfg, 1);
            send_doc(-1, d);
            req_free(r);
            break;
        }
        default:
            break;
        }
    }
}

esp_err_t comm_start(const aq_config_t *cfg, uint8_t prio, uint32_t stack)
{
    s_cfg = *cfg;
    s_pool_lock = xSemaphoreCreateMutex();
    ESP_LOGI(TAG, "%d transports, %d request buffers of %d bytes", s_ntp, POOL, AQ_LINE_MAX);
    return xTaskCreate(comm_task, "comm", stack, NULL, prio, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

bool comm_send_status(const aq_status_t *st)
{
    aq_req_t *r = req_alloc();
    if (!r) return false;                 /* all buffers busy: the next change sends a fresh one */
    r->status = *st;
    aq_event_t e = { .type = EV_STATUS_CHANGED, .u.ptr = r };
    if (aq_evt_post(AQ_Q_COMM, &e)) return true;
    req_free(r);
    return false;
}

bool comm_config_from_json(const char *json, aq_config_t *inout, const char **err)
{
    cJSON *d = cJSON_Parse(json);
    if (!d) { *err = "invalid JSON"; return false; }
    bool ok = comm_json_to_config(d, inout, err);
    cJSON_Delete(d);
    return ok;
}

