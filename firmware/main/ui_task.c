/*
 * FROST Aqua - ui task: 50 Hz LED renderer.
 *
 * Reads only the latest snapshot from a length-1 mailbox (xQueueOverwrite), so
 * it can never lag behind the core and never touches core state.
 */
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "drv_ws2812.h"
#include "app.h"

#define FRAME_MS 20

static QueueHandle_t s_box;
static uint8_t s_map[AQ_SYM_COUNT];

void ui_set_indication(const aq_indication_t *ind) { xQueueOverwrite(s_box, ind); }

static void boot_chase(void)
{
    static const uint8_t order[AQ_SYM_COUNT] = { AQ_SYM_DROP, AQ_SYM_BELL, AQ_SYM_TROPHY, AQ_SYM_BOTTLE };
    for (int lap = 0; lap < 2; lap++)
        for (int i = 0; i < AQ_SYM_COUNT; i++) {
            drv_ws2812_clear();
            drv_ws2812_set(s_map[order[i]], 80, 80, 80);
            drv_ws2812_show();
            vTaskDelay(pdMS_TO_TICKS(150));
        }
}

static void ui_task(void *arg)
{
    (void)arg;
    esp_task_wdt_add(NULL);
    boot_chase();
    aq_indication_t ind;
    memset(&ind, 0, sizeof(ind));
    TickType_t wake = xTaskGetTickCount();
    for (;;) {
        xQueueReceive(s_box, &ind, 0);                 /* newest snapshot, if any */
        aq_ms_t t = esp_timer_get_time() / 1000;
        drv_ws2812_clear();
        for (int s = 0; s < AQ_SYM_COUNT; s++) {
            const aq_led_cmd_t *c = &ind.led[s];
            aq_ms_t ts = t;
            if (c->pattern == AQ_PAT_CHASE) ts += (aq_ms_t)(c->period_ms / AQ_SYM_COUNT) * (AQ_SYM_COUNT - s);
            aq_rgb_t px = aq_indication_render(c, ind.global_level, ts);
            drv_ws2812_set(s_map[s], px.r, px.g, px.b);
        }
        drv_ws2812_show();
        esp_task_wdt_reset();
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(FRAME_MS));
    }
}

void ui_start(const uint8_t led_map[AQ_SYM_COUNT])
{
    memcpy(s_map, led_map, sizeof(s_map));
    s_box = xQueueCreate(1, sizeof(aq_indication_t));
    xTaskCreate(ui_task, "ui", AQ_STACK_UI, NULL, AQ_PRIO_UI, NULL);
}
