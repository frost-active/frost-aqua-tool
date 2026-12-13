#include <stdatomic.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "esp_timer.h"
#include "aq_events.h"

static const uint8_t DEPTH[AQ_Q_COUNT] = { [AQ_Q_APP] = 32, [AQ_Q_COMM] = 8, [AQ_Q_STORAGE] = 16 };

static StaticQueue_t s_qbuf[AQ_Q_COUNT];
static uint8_t s_app_store[32 * sizeof(aq_event_t)];
static uint8_t s_comm_store[8 * sizeof(aq_event_t)];
static uint8_t s_store_store[16 * sizeof(aq_event_t)];
static uint8_t *const STORE[AQ_Q_COUNT] = { s_app_store, s_comm_store, s_store_store };
static QueueHandle_t s_q[AQ_Q_COUNT];
static atomic_uint s_overflow[AQ_Q_COUNT];
static atomic_bool s_tick_pending;

esp_err_t aq_evt_init(void)
{
    for (int i = 0; i < AQ_Q_COUNT; i++) {
        s_q[i] = xQueueCreateStatic(DEPTH[i], sizeof(aq_event_t), STORE[i], &s_qbuf[i]);
        if (!s_q[i]) return ESP_FAIL;
    }
    return ESP_OK;
}

static void stamp(aq_event_t *e) { e->t_ms = (uint32_t)(esp_timer_get_time() / 1000); }

bool aq_evt_post(aq_queue_id_t q, const aq_event_t *e)
{
    aq_event_t c = *e;
    stamp(&c);
    if (xQueueSend(s_q[q], &c, 0) == pdTRUE) return true;
    atomic_fetch_add(&s_overflow[q], 1);
    return false;
}

bool aq_evt_post_isr(aq_queue_id_t q, const aq_event_t *e, bool *woken)
{
    BaseType_t w = pdFALSE;
    bool ok = xQueueSendFromISR(s_q[q], e, &w) == pdTRUE;
    if (!ok) atomic_fetch_add(&s_overflow[q], 1);
    if (woken) *woken = w == pdTRUE;
    return ok;
}

bool aq_evt_wait(aq_queue_id_t q, aq_event_t *out, uint32_t timeout_ms)
{
    TickType_t t = timeout_ms == UINT32_MAX ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    return xQueueReceive(s_q[q], out, t) == pdTRUE;
}

void aq_evt_tick_from_timer(void)
{
    bool expected = false;
    if (!atomic_compare_exchange_strong(&s_tick_pending, &expected, true)) return;   /* coalesce */
    aq_event_t e = { .type = EV_TICK };
    if (!aq_evt_post(AQ_Q_APP, &e)) atomic_store(&s_tick_pending, false);
}

void aq_evt_tick_consumed(void) { atomic_store(&s_tick_pending, false); }

uint32_t aq_evt_overflows(aq_queue_id_t q) { return atomic_load(&s_overflow[q]); }
