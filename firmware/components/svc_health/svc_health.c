#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_system.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "aq_events.h"
#include "svc_storage.h"
#include "svc_health.h"

#define LOOP_LIMIT     3
#define LOOP_WINDOW_S  600
#define HEAP_LOW_BYTES (30 * 1024)
#define RTC_MAGIC      0x48454C54u   /* "HELT" */

static const char *TAG = "health";

/* survives soft resets: counts abnormal resets for the boot-loop guard */
static RTC_NOINIT_ATTR struct { uint32_t magic, abnormal, first_uptime_epoch, boots; } s_rtc;

static esp_reset_reason_t s_reason;
static bool s_abnormal, s_safe;
static svc_fault_rec_t s_ring[SVC_HEALTH_FAULTS];
static uint8_t s_n, s_next;
static int s_slot = -1;
static SemaphoreHandle_t s_lock;

static const char *reason_name(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON:  return "power_on";
    case ESP_RST_SW:       return "software";
    case ESP_RST_PANIC:    return "panic";
    case ESP_RST_INT_WDT:  return "int_wdt";
    case ESP_RST_TASK_WDT: return "task_wdt";
    case ESP_RST_WDT:      return "rtc_wdt";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_DEEPSLEEP:return "deep_sleep";
    case ESP_RST_USB:      return "usb";
    case ESP_RST_JTAG:     return "jtag";
    default:               return "other";
    }
}

typedef struct { uint8_t n, next; svc_fault_rec_t ring[SVC_HEALTH_FAULTS]; } fault_blob_t;

esp_err_t svc_health_early_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_reason = esp_reset_reason();
    s_abnormal = s_reason == ESP_RST_PANIC || s_reason == ESP_RST_INT_WDT || s_reason == ESP_RST_TASK_WDT ||
                 s_reason == ESP_RST_WDT || s_reason == ESP_RST_BROWNOUT;
    if (s_rtc.magic != RTC_MAGIC || s_reason == ESP_RST_POWERON) memset(&s_rtc, 0, sizeof(s_rtc));
    s_rtc.magic = RTC_MAGIC;
    s_rtc.boots++;
    if (s_abnormal) s_rtc.abnormal++;
    s_safe = s_rtc.abnormal >= LOOP_LIMIT;

    fault_blob_t b;
    if (svc_storage_load("sys", "faults", 1, &b, sizeof(b), NULL) == ESP_OK) {
        memcpy(s_ring, b.ring, sizeof(s_ring)); s_n = b.n; s_next = b.next;
    }
    s_slot = svc_storage_slot("sys", "faults", 1, sizeof(fault_blob_t), 1000);

    if (s_reason == ESP_RST_BROWNOUT) svc_health_fault(F_BROWNOUT, 0, 0);
    if (s_reason == ESP_RST_PANIC) svc_health_fault(F_PANIC, 0, 0);
    if (s_reason == ESP_RST_TASK_WDT || s_reason == ESP_RST_INT_WDT) svc_health_fault(F_WDT, 0, 0);
    if (s_safe) svc_health_fault(F_BOOT_LOOP, (uint16_t)s_rtc.abnormal, 0);
    ESP_LOGI(TAG, "reset: %s, boots %lu, abnormal %lu%s", reason_name(s_reason),
             (unsigned long)s_rtc.boots, (unsigned long)s_rtc.abnormal, s_safe ? " -> SAFE MODE" : "");
    return ESP_OK;
}

bool svc_health_safe_mode(void) { return s_safe; }

void svc_health_mark_stable(void) { s_rtc.abnormal = 0; }

void svc_health_fault(aq_fault_t code, uint16_t arg, uint32_t utc)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_ring[s_next] = (svc_fault_rec_t){ utc, (uint32_t)(esp_timer_get_time() / 1000000), (uint16_t)code, arg };
    s_next = (uint8_t)((s_next + 1) % SVC_HEALTH_FAULTS);
    if (s_n < SVC_HEALTH_FAULTS) s_n++;
    fault_blob_t b = { .n = s_n, .next = s_next };
    memcpy(b.ring, s_ring, sizeof(s_ring));
    xSemaphoreGive(s_lock);
    ESP_LOGW(TAG, "fault %u arg %u", (unsigned)code, (unsigned)arg);
    svc_storage_stage(s_slot, &b);
}

int svc_health_faults(svc_fault_rec_t *out, int max)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int n = s_n < max ? s_n : max;
    for (int i = 0; i < n; i++) out[i] = s_ring[(s_next + SVC_HEALTH_FAULTS - 1 - i) % SVC_HEALTH_FAULTS];
    xSemaphoreGive(s_lock);
    return n;
}

void svc_health_get(svc_health_info_t *o)
{
    o->reset_reason = reason_name(s_reason);
    o->abnormal_reset = s_abnormal;
    o->safe_mode = s_safe;
    o->boot_count = s_rtc.boots;
    o->abnormal_count = s_rtc.abnormal;
    o->free_heap = (uint32_t)esp_get_free_heap_size();
    o->min_free_heap = (uint32_t)esp_get_minimum_free_heap_size();
    o->largest_block = (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    o->uptime_s = (uint32_t)(esp_timer_get_time() / 1000000);
    o->n_faults = s_n;
}

static void monitor_task(void *arg)
{
    (void)arg;
    esp_task_wdt_add(NULL);
    uint32_t last_ovf[AQ_Q_COUNT] = { 0 };
    bool heap_low = false;
    for (int n = 0;; n++) {
        vTaskDelay(pdMS_TO_TICKS(10000));
        esp_task_wdt_reset();
        uint32_t fh = (uint32_t)esp_get_free_heap_size();
        if (fh < HEAP_LOW_BYTES && !heap_low) svc_health_fault(F_HEAP_LOW, (uint16_t)(fh / 1024), 0);
        heap_low = fh < HEAP_LOW_BYTES;
        for (int q = 0; q < AQ_Q_COUNT; q++) {
            uint32_t o = aq_evt_overflows((aq_queue_id_t)q);
            if (o != last_ovf[q]) { svc_health_fault(F_QUEUE_OVF, (uint16_t)q, 0); last_ovf[q] = o; }
        }
        if (n % 60 == 0)
            ESP_LOGI(TAG, "heap %lu (min %lu), uptime %llus", (unsigned long)fh,
                     (unsigned long)esp_get_minimum_free_heap_size(), esp_timer_get_time() / 1000000);
    }
}

esp_err_t svc_health_start_monitor(uint8_t prio)
{
    return xTaskCreate(monitor_task, "monitor", 3072, NULL, prio, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
