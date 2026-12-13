/*
 * FROST Aqua - app task: the only owner of the domain core.
 *
 * Wires aq_core_t ports to the real services, runs the system-mode logic
 * (pairing gesture, safe mode, OTA confirm), and executes requests from the
 * protocol layer.
 */
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "aq_events.h"
#include "svc_time.h"
#include "svc_storage.h"
#include "svc_health.h"
#include "svc_ota.h"
#include "drv_buzzer.h"
#include "comm_protocol.h"
#include "comm_ble.h"
#include "app.h"

_Static_assert((int)BUZ_COUNT == (int)AQ_SND_COUNT, "buzzer and core sound ids must match");

#define SELFTEST_CONFIRM_MS   60000     /* new OTA image confirmed after 60 s healthy */
#define STABLE_MS             600000    /* boot-loop counter cleared after 10 min */
#define CHECKPOINT_MS         3600000   /* save last-known time hourly */
#define STATUS_MIN_GAP_MS     200       /* rate limit for unsolicited status */
#define GESTURE_LIFTS         3
#define GESTURE_WINDOW_MS     10000
#define PAIRING_WINDOW_S      120

static const char *TAG = "app";

static aq_core_t s_core;
static int s_cfg_slot, s_today_slot;
static bool s_status_dirty;
static aq_ms_t s_last_status;
static aq_ms_t s_lifts[GESTURE_LIFTS];
static bool s_safe;

/* ------------------------------------------------------------------ ports */

static aq_wall_t p_wall(void *x) { (void)x; return svc_time_wall(); }
static void p_indicate(void *x, const aq_indication_t *i) { (void)x; ui_set_indication(i); }
static void p_play(void *x, aq_sound_t s)
{
    (void)x;
    drv_buzzer_set_volume(s_core.cfg.sound.volume);
    drv_buzzer_play((buz_sound_t)s);
}
static void p_stop(void *x) { (void)x; drv_buzzer_stop(); }
static void p_log(void *x, aq_log_type_t t, uint8_t a)
{
    (void)x;
    aq_wall_t w = svc_time_wall();
    svc_storage_log_append(w.valid ? (uint32_t)w.utc : 0, (uint8_t)t, a);
}
static void p_save_today(void *x, const aq_stats_today_t *t) { (void)x; svc_storage_stage(s_today_slot, t); }
static void p_status(void *x) { (void)x; s_status_dirty = true; }

static const aq_core_ports_t PORTS = { NULL, p_wall, p_indicate, p_play, p_stop, p_log, p_save_today, p_status };

/* ------------------------------------------------------------------ helpers */

static aq_ms_t now_ms(void) { return esp_timer_get_time() / 1000; }

static void flush_status(aq_ms_t now)
{
    if (!s_status_dirty || now - s_last_status < STATUS_MIN_GAP_MS) return;
    aq_status_t st;
    aq_core_get_status(&s_core, now, &st);
    if (comm_send_status(&st)) { s_status_dirty = false; s_last_status = now; }
}

/* lift and return the bottle 3 times within 10 s: open the BLE pairing window */
static void pairing_gesture(bool present, aq_ms_t now)
{
    if (present) return;
    memmove(s_lifts, s_lifts + 1, sizeof(s_lifts) - sizeof(s_lifts[0]));
    s_lifts[GESTURE_LIFTS - 1] = now;
    if (s_lifts[0] && now - s_lifts[0] <= GESTURE_WINDOW_MS) {
        memset(s_lifts, 0, sizeof(s_lifts));
        comm_ble_open_pairing(PAIRING_WINDOW_S);
        aq_core_set_overlay(&s_core, AQ_OVERLAY_PAIRING, true, now);
    }
}

static void execute(aq_req_t *r, aq_ms_t now)
{
    r->result = ESP_OK;
    r->message = NULL;
    switch (r->cmd) {
    case CMD_GET_STATUS:
        aq_core_get_status(&s_core, now, &r->status);
        break;
    case CMD_SET_CONFIG:
        if (s_safe) { r->result = ESP_ERR_INVALID_STATE; r->message = "safe mode: config locked"; break; }
        aq_core_set_config(&s_core, &r->cfg, now);
        svc_storage_stage(s_cfg_slot, &r->cfg);
        r->message = "config saved";
        break;
    case CMD_TIME_CHANGED:
        aq_core_tick(&s_core, now);
        r->message = "time set";
        break;
    case CMD_ACK:       aq_core_ack(&s_core, r->arg.rem, now); r->message = "acknowledged"; break;
    case CMD_TRIGGER:   aq_core_trigger(&s_core, r->arg.rem, now); r->message = "triggered"; break;
    case CMD_IDENTIFY:  aq_core_identify(&s_core, r->arg.identify.sym, r->arg.identify.ms, now); r->message = "flashing"; break;
    case CMD_CELEBRATE: aq_core_celebrate(&s_core, now); r->message = "celebrating"; break;
    case CMD_GOAL_RESET:aq_core_goal_reset(&s_core, now); r->message = "goal count reset"; break;
    case CMD_PLAY:      /* explicit test: ignores mute and quiet hours */
        drv_buzzer_stop();
        drv_buzzer_set_volume(r->arg.play.volume >= 0 ? (uint8_t)r->arg.play.volume : 50);
        drv_buzzer_play((buz_sound_t)r->arg.play.s);
        r->message = r->arg.play.s == AQ_SND_NONE ? "sound stopped" : "playing";
        break;
    case CMD_FACTORY_RESET:
        svc_storage_erase_user_data();
        comm_ble_unpair_all();
        r->message = "reset, restarting";
        break;
    default:
        r->result = ESP_ERR_NOT_SUPPORTED;
        r->message = "not supported";
        break;
    }
}

/* ------------------------------------------------------------------ task */

static void tick_timer_cb(void *arg) { (void)arg; aq_evt_tick_from_timer(); }

static void app_task(void *arg)
{
    (void)arg;
    esp_task_wdt_add(NULL);
    aq_ms_t boot = now_ms(), last_checkpoint = boot;
    bool confirmed = false, stable = false;

    for (;;) {
        aq_event_t e;
        bool got = aq_evt_wait(AQ_Q_APP, &e, 1000);
        aq_ms_t now = now_ms();
        esp_task_wdt_reset();
        if (got) switch (e.type) {
        case EV_TICK:
            aq_evt_tick_consumed();
            aq_core_tick(&s_core, now);
            if (s_core.overlays & AQ_OVERLAY_PAIRING && !comm_ble_pairing_open())
                aq_core_set_overlay(&s_core, AQ_OVERLAY_PAIRING, false, now);
            if (!confirmed && now - boot >= SELFTEST_CONFIRM_MS) { svc_ota_confirm(); confirmed = true; }
            if (!stable && now - boot >= STABLE_MS) { svc_health_mark_stable(); stable = true; }
            if (now - last_checkpoint >= CHECKPOINT_MS) { svc_time_checkpoint(); last_checkpoint = now; }
            break;
        case EV_BOTTLE:
            aq_core_on_bottle(&s_core, e.u.b, now);
            pairing_gesture(e.u.b, now);
            break;
        case EV_SENSOR_FAULT:
            aq_core_on_sensor_fault(&s_core, now);
            svc_health_fault(F_IR_CHATTER, 0, 0);
            break;
        case EV_REQUEST: {
            aq_req_t *r = e.u.ptr;
            execute(r, now);
            bool reset = r->cmd == CMD_FACTORY_RESET;
            aq_event_t back = { .type = EV_REPLY, .u.ptr = r };
            aq_evt_post(AQ_Q_COMM, &back);
            if (reset) { vTaskDelay(pdMS_TO_TICKS(300)); esp_restart(); }
            break;
        }
        default:
            break;
        }
        flush_status(now);
    }
}

void app_task_start(const aq_config_t *cfg, const aq_stats_today_t *today, bool safe_mode)
{
    s_safe = safe_mode;
    s_cfg_slot = svc_storage_slot("cfg", "main", AQ_CONFIG_VERSION, sizeof(aq_config_t), 2000);
    s_today_slot = svc_storage_slot("stats", "today", 1, sizeof(aq_stats_today_t), 300000);

    aq_config_t run = *cfg;
    if (safe_mode) for (int i = 0; i < AQ_REM_COUNT; i++) run.rem[i].enabled = false;   /* reminders off */
    aq_core_init(&s_core, &run, &PORTS, today, now_ms());
    if (safe_mode) aq_core_set_overlay(&s_core, AQ_OVERLAY_FAULT, true, now_ms());

    static esp_timer_handle_t tick;
    esp_timer_create_args_t ta = { .callback = tick_timer_cb, .name = "app_tick" };
    esp_timer_create(&ta, &tick);
    esp_timer_start_periodic(tick, 1000000);
    xTaskCreate(app_task, "app", AQ_STACK_APP, NULL, AQ_PRIO_APP, NULL);
    ESP_LOGI(TAG, "started%s", safe_mode ? " in SAFE MODE" : "");
}
