#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_partition.h"
#include "esp_rom_crc.h"
#include "esp_task_wdt.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "aq_events.h"
#include "svc_storage.h"

#define BLOB_MAGIC   0x41514231u      /* "AQB1" */
#define MAX_SLOTS    4
#define MAX_SLOT_LEN 1024
#define SECTOR       4096u
#define REC_PER_SEC  (SECTOR / sizeof(svc_log_rec_t))
#define EMPTY_UTC    0xFFFFFFFFu

static const char *TAG = "storage";

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t version;
    uint16_t len;
    uint32_t crc;
} blob_hdr_t;

typedef struct {
    const char *ns, *key;
    uint16_t version;
    size_t len;
    uint32_t delay_ms;
    bool dirty;
    TickType_t due;
    uint8_t buf[MAX_SLOT_LEN];
} slot_t;

static slot_t s_slots[MAX_SLOTS];
static int s_nslots;
static SemaphoreHandle_t s_lock;
static TaskHandle_t s_task;

static const esp_partition_t *s_log;
static uint32_t s_log_recs, s_head;      /* head = index of the next free record */
static uint16_t s_seq;

/* ------------------------------------------------------------------ blobs */

esp_err_t svc_storage_save_now(const char *ns, const char *key, uint16_t version, const void *buf, size_t len)
{
    uint8_t tmp[sizeof(blob_hdr_t) + MAX_SLOT_LEN];
    ESP_RETURN_ON_FALSE(len <= MAX_SLOT_LEN, ESP_ERR_INVALID_SIZE, TAG, "blob too big");
    blob_hdr_t h = { BLOB_MAGIC, version, (uint16_t)len, esp_rom_crc32_le(0, buf, len) };
    memcpy(tmp, &h, sizeof(h));
    memcpy(tmp + sizeof(h), buf, len);
    nvs_handle_t nh;
    ESP_RETURN_ON_ERROR(nvs_open(ns, NVS_READWRITE, &nh), TAG, "open %s", ns);
    esp_err_t e = nvs_set_blob(nh, key, tmp, sizeof(h) + len);
    if (e == ESP_OK) e = nvs_commit(nh);
    nvs_close(nh);
    return e;
}

esp_err_t svc_storage_load(const char *ns, const char *key, uint16_t version, void *buf, size_t len,
                           uint16_t *found_version)
{
    uint8_t tmp[sizeof(blob_hdr_t) + MAX_SLOT_LEN];
    size_t n = sizeof(tmp);
    nvs_handle_t nh;
    if (nvs_open(ns, NVS_READONLY, &nh) != ESP_OK) return ESP_ERR_NOT_FOUND;
    esp_err_t e = nvs_get_blob(nh, key, tmp, &n);
    nvs_close(nh);
    if (e == ESP_ERR_NVS_NOT_FOUND) return ESP_ERR_NOT_FOUND;
    ESP_RETURN_ON_ERROR(e, TAG, "read %s/%s", ns, key);
    blob_hdr_t h;
    if (n < sizeof(h)) return ESP_ERR_INVALID_CRC;
    memcpy(&h, tmp, sizeof(h));
    if (h.magic != BLOB_MAGIC || h.len != n - sizeof(h) ||
        esp_rom_crc32_le(0, tmp + sizeof(h), h.len) != h.crc) return ESP_ERR_INVALID_CRC;
    if (found_version) *found_version = h.version;
    if (h.version != version || h.len != len) return ESP_ERR_INVALID_VERSION;   /* caller migrates */
    memcpy(buf, tmp + sizeof(h), len);
    return ESP_OK;
}

int svc_storage_slot(const char *ns, const char *key, uint16_t version, size_t len, uint32_t delay_ms)
{
    if (s_nslots >= MAX_SLOTS || len > MAX_SLOT_LEN) return -1;
    s_slots[s_nslots] = (slot_t){ .ns = ns, .key = key, .version = version, .len = len, .delay_ms = delay_ms };
    return s_nslots++;
}

void svc_storage_stage(int slot, const void *buf)
{
    if (slot < 0 || slot >= s_nslots) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memcpy(s_slots[slot].buf, buf, s_slots[slot].len);
    s_slots[slot].dirty = true;
    s_slots[slot].due = xTaskGetTickCount() + pdMS_TO_TICKS(s_slots[slot].delay_ms);
    xSemaphoreGive(s_lock);
    if (s_task) xTaskNotifyGive(s_task);
}

static void flush_slots(bool force)
{
    static uint8_t copy[MAX_SLOT_LEN];
    for (int i = 0; i < s_nslots; i++) {
        slot_t *s = &s_slots[i];
        xSemaphoreTake(s_lock, portMAX_DELAY);
        bool go = s->dirty && (force || (int32_t)(xTaskGetTickCount() - s->due) >= 0);
        if (go) { memcpy(copy, s->buf, s->len); s->dirty = false; }
        xSemaphoreGive(s_lock);
        if (!go) continue;
        esp_err_t e = svc_storage_save_now(s->ns, s->key, s->version, copy, s->len);
        if (e != ESP_OK) ESP_LOGE(TAG, "save %s/%s: %s", s->ns, s->key, esp_err_to_name(e));
    }
}

/* ------------------------------------------------------------------ event log */

static bool rec_read(uint32_t idx, svc_log_rec_t *r)
{
    return esp_partition_read(s_log, idx * sizeof(*r), r, sizeof(*r)) == ESP_OK;
}

static void log_find_head(void)
{
    /* newest non-empty sector by first-record sequence, then its first empty slot */
    uint32_t sectors = s_log->size / SECTOR, best = 0;
    bool any = false;
    uint16_t best_seq = 0;
    for (uint32_t s = 0; s < sectors; s++) {
        svc_log_rec_t r;
        if (!rec_read(s * REC_PER_SEC, &r) || r.utc == EMPTY_UTC) continue;
        if (!any || (int16_t)(r.seq - best_seq) > 0) { best = s; best_seq = r.seq; any = true; }
    }
    if (!any) { s_head = 0; s_seq = 0; return; }
    uint32_t i = best * REC_PER_SEC;
    svc_log_rec_t r;
    for (; i < (best + 1) * REC_PER_SEC; i++) {
        if (!rec_read(i, &r) || r.utc == EMPTY_UTC) break;
        s_seq = (uint16_t)(r.seq + 1);
    }
    s_head = i % s_log_recs;
}

static void log_write(uint32_t utc, uint8_t type, uint8_t arg)
{
    if (!s_log) return;
    if (s_head % REC_PER_SEC == 0) esp_partition_erase_range(s_log, s_head * sizeof(svc_log_rec_t), SECTOR);
    svc_log_rec_t r = { utc ? utc : 0, type, arg, s_seq++ };
    if (r.utc == EMPTY_UTC) r.utc = 0;
    esp_partition_write(s_log, s_head * sizeof(r), &r, sizeof(r));
    s_head = (s_head + 1) % s_log_recs;
}

void svc_storage_log_append(uint32_t utc, uint8_t type, uint8_t arg)
{
    aq_event_t e = { .type = EV_STORE_LOG, .u.log = { utc, type, arg } };
    aq_evt_post(AQ_Q_STORAGE, &e);
}

size_t svc_storage_log_read(uint32_t from, uint32_t to, svc_log_rec_t *out, size_t max)
{
    if (!s_log || !max) return 0;
    /* oldest live record is the start of the sector after the head's sector */
    uint32_t start = ((s_head / REC_PER_SEC + 1) % (s_log_recs / REC_PER_SEC)) * REC_PER_SEC;
    size_t n = 0;
    for (uint32_t k = 0; k < s_log_recs && n < max; k++) {
        uint32_t i = (start + k) % s_log_recs;
        if (i == s_head) break;
        svc_log_rec_t r;
        if (!rec_read(i, &r) || r.utc == EMPTY_UTC) continue;
        if (r.utc >= from && r.utc <= to) out[n++] = r;
    }
    return n;
}

uint32_t svc_storage_log_capacity(void) { return s_log_recs; }

/* ------------------------------------------------------------------ task */

static void storage_task(void *arg)
{
    (void)arg;
    esp_task_wdt_add(NULL);
    for (;;) {
        aq_event_t e;
        if (aq_evt_wait(AQ_Q_STORAGE, &e, 500)) {
            if (e.type == EV_STORE_LOG) log_write(e.u.log.utc, e.u.log.type, e.u.log.arg);
            else if (e.type == EV_STORE_FLUSH) { flush_slots(true); xTaskNotifyGive((TaskHandle_t)e.u.ptr); }
        }
        ulTaskNotifyTake(pdTRUE, 0);
        flush_slots(false);
        esp_task_wdt_reset();
    }
}

esp_err_t svc_storage_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS layout changed, erasing");
        ESP_RETURN_ON_ERROR(nvs_flash_erase(), TAG, "erase");
        e = nvs_flash_init();
    }
    ESP_RETURN_ON_ERROR(e, TAG, "nvs init");
    s_log = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x40, "evlog");
    if (s_log) {
        s_log_recs = s_log->size / sizeof(svc_log_rec_t);
        log_find_head();
        ESP_LOGI(TAG, "event log: %lu records, head %lu", (unsigned long)s_log_recs, (unsigned long)s_head);
    } else {
        ESP_LOGW(TAG, "no evlog partition: history disabled");
    }
    return ESP_OK;
}

esp_err_t svc_storage_start(uint8_t prio, uint32_t stack)
{
    return xTaskCreate(storage_task, "storage", stack, NULL, prio, &s_task) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

void svc_storage_flush(void)
{
    if (!s_task) { flush_slots(true); return; }
    aq_event_t e = { .type = EV_STORE_FLUSH, .u.ptr = xTaskGetCurrentTaskHandle() };
    if (aq_evt_post(AQ_Q_STORAGE, &e)) ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(2000));
}

esp_err_t svc_storage_erase_user_data(void)
{
    static const char *const NS[] = { "cfg", "stats", "sys" };
    for (size_t i = 0; i < sizeof(NS) / sizeof(NS[0]); i++) {
        nvs_handle_t h;
        if (nvs_open(NS[i], NVS_READWRITE, &h) == ESP_OK) { nvs_erase_all(h); nvs_commit(h); nvs_close(h); }
    }
    if (s_log) esp_partition_erase_range(s_log, 0, s_log->size);
    s_head = 0; s_seq = 0;
    return ESP_OK;
}
