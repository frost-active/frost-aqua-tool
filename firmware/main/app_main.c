/*
 * FROST Aqua - composition root.
 *
 * Boot order matters: health first (classifies the reset before anything can
 * crash again), then storage, time, drivers, the app-owned tasks, and the
 * transports last so no request can arrive before the core exists.
 */
#include <string.h>
#include "esp_log.h"
#include "esp_app_desc.h"
#include "nvs.h"
#include "aqua_bsp.h"
#include "aq_events.h"
#include "svc_storage.h"
#include "svc_time.h"
#include "svc_health.h"
#include "svc_ota.h"
#include "drv_ws2812.h"
#include "drv_ir.h"
#include "drv_buzzer.h"
#include "comm_protocol.h"
#include "comm_ble.h"
#include "comm_usb.h"
#include "app.h"

static const char *TAG = "main";

/* IR callback: runs in the esp_timer task, posts only */
static void on_ir(bool present, void *arg)
{
    (void)arg;
    aq_event_t e = { .type = EV_BOTTLE, .u.b = present };
    aq_evt_post(AQ_Q_APP, &e);
}

static void on_link(bool connected, bool secure, void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "link %s%s", connected ? "up" : "down", secure ? " (bonded, encrypted)" : "");
}

/* Load config: current blob, or migrate the 0.3.x JSON string once, or defaults. */
static void load_config(aq_config_t *cfg)
{
    aq_config_defaults(cfg);
    uint16_t found = 0;
    esp_err_t e = svc_storage_load("cfg", "main", AQ_CONFIG_VERSION, cfg, sizeof(*cfg), &found);
    const char *bad = NULL;
    if (e == ESP_OK && aq_config_validate(cfg, &bad)) return;
    if (e == ESP_OK || e == ESP_ERR_INVALID_CRC || e == ESP_ERR_INVALID_VERSION) {
        ESP_LOGW(TAG, "stored config unusable (%s, v%u, %s): defaults", esp_err_to_name(e), found, bad ? bad : "-");
        svc_health_fault(F_CFG_CRC, found, 0);
        aq_config_defaults(cfg);
        return;
    }
    /* not found: look for the fw 0.3.x JSON config under aqua/cfg */
    nvs_handle_t h;
    if (nvs_open("aqua", NVS_READWRITE, &h) != ESP_OK) return;
    size_t len = 0;
    if (nvs_get_str(h, "cfg", NULL, &len) == ESP_OK && len > 1 && len < AQ_LINE_MAX) {
        static char json[AQ_LINE_MAX];
        if (nvs_get_str(h, "cfg", json, &len) == ESP_OK && comm_config_from_json(json, cfg, &bad)) {
            svc_storage_save_now("cfg", "main", AQ_CONFIG_VERSION, cfg, sizeof(*cfg));
            nvs_erase_all(h);
            nvs_commit(h);
            svc_health_fault(F_CFG_MIGRATED, 1, 0);
            ESP_LOGI(TAG, "imported 0.3.x config");
        } else {
            aq_config_defaults(cfg);
        }
    }
    nvs_close(h);
}

void app_main(void)
{
    ESP_LOGI(TAG, "FROST Aqua fw %s, board rev %d", esp_app_get_description()->version, AQ_BSP_BOARD_REV);

    ESP_ERROR_CHECK(aq_evt_init());
    ESP_ERROR_CHECK(svc_storage_init());
    ESP_ERROR_CHECK(svc_health_early_init());
    ESP_ERROR_CHECK(svc_time_init());
    ESP_ERROR_CHECK(svc_storage_start(AQ_PRIO_STORAGE, AQ_STACK_STORAGE));

    aq_config_t cfg;
    load_config(&cfg);
    aq_stats_today_t today = { .day = INT32_MIN };
    bool have_today = svc_storage_load("stats", "today", 1, &today, sizeof(today), NULL) == ESP_OK;

    /* drivers */
    uint8_t map[AQ_SYM_COUNT];
    aq_bsp_default_led_map(map);
    ESP_ERROR_CHECK(drv_ws2812_init(AQ_BSP_LED_GPIO, AQ_BSP_LED_COUNT, AQ_BSP_LED_CURRENT_MA));
    ESP_ERROR_CHECK(drv_buzzer_init(AQ_BSP_SPK_GPIO, AQ_BSP_SPK_MAX_DUTY_PCT, AQ_PRIO_BUZZER));
    drv_buzzer_set_volume(cfg.sound.volume);
    if (cfg.sound.enabled && cfg.sound.volume) drv_buzzer_play(BUZ_STARTUP);

    /* app-owned tasks */
    ui_start(map);
    app_task_start(&cfg, have_today ? &today : NULL, svc_health_safe_mode());
    ESP_ERROR_CHECK(drv_ir_init(AQ_BSP_IR_GPIO, AQ_BSP_IR_ACTIVE_LOW, AQ_BSP_IR_DEBOUNCE_MS, on_ir, NULL));

    /* transports last */
    ESP_ERROR_CHECK(comm_usb_start(AQ_PRIO_USB_RX));
    ESP_ERROR_CHECK(comm_ble_start(on_link, NULL));
    ESP_ERROR_CHECK(comm_start(&cfg, AQ_PRIO_COMM, AQ_STACK_COMM));
    ESP_ERROR_CHECK(svc_health_start_monitor(AQ_PRIO_MONITOR));

    if (svc_ota_pending_verify()) ESP_LOGW(TAG, "new image: confirming after 60 s of healthy running");
}
