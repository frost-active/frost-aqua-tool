#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include "esp_timer.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "nvs.h"
#include "svc_time.h"

#define NS "sys"
#define RTC_MAGIC 0xA9A7C10Cu

static const char *TAG = "time";
static char s_tz[48] = "UTC0";
static aq_time_sync_t s_state = AQ_TIME_UNSYNCED;
static aq_ms_t s_synced_at = -1;

/* survives a soft reset (panic, watchdog, OTA reboot) but not a power cut */
static RTC_NOINIT_ATTR uint32_t s_rtc_magic;

static void apply_tz(void) { setenv("TZ", s_tz, 1); tzset(); }

esp_err_t svc_time_init(void)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        size_t n = sizeof(s_tz);
        if (nvs_get_str(h, "tz", s_tz, &n) != ESP_OK) strcpy(s_tz, "UTC0");
        int64_t last = 0;
        if (s_rtc_magic == RTC_MAGIC) {
            s_state = AQ_TIME_SYNCED;          /* RTC timer kept the system time */
        } else if (nvs_get_i64(h, "ltime", &last) == ESP_OK && last > 0) {
            struct timeval tv = { .tv_sec = (time_t)last };
            settimeofday(&tv, NULL);
            s_state = AQ_TIME_ESTIMATED;       /* outage length unknown */
        }
        nvs_close(h);
    }
    apply_tz();
    ESP_LOGI(TAG, "tz %s, state %d", s_tz, s_state);
    return ESP_OK;
}

aq_ms_t svc_time_mono_ms(void) { return esp_timer_get_time() / 1000; }

esp_err_t svc_time_set(int64_t utc, const char *tz, int16_t offset_min)
{
    if (utc < 1700000000LL) return ESP_ERR_INVALID_ARG;   /* before Nov 2023: not a real time */
    if (tz && *tz && strlen(tz) < sizeof(s_tz)) {
        strcpy(s_tz, tz);
    } else if (!tz && offset_min != INT16_MIN) {
        /* legacy tz_offset_min: POSIX sign is inverted (IST = UTC+5:30 -> "UTC-5:30") */
        int a = abs(offset_min);
        snprintf(s_tz, sizeof(s_tz), "UTC%c%d:%02d", offset_min >= 0 ? '-' : '+', a / 60, a % 60);
    }
    apply_tz();
    struct timeval tv = { .tv_sec = (time_t)utc };
    settimeofday(&tv, NULL);
    s_state = AQ_TIME_SYNCED;
    s_synced_at = svc_time_mono_ms();
    s_rtc_magic = RTC_MAGIC;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) == ESP_OK) {
        char old[sizeof(s_tz)]; size_t n = sizeof(old);
        if (nvs_get_str(h, "tz", old, &n) != ESP_OK || strcmp(old, s_tz) != 0) nvs_set_str(h, "tz", s_tz);
        nvs_commit(h);
        nvs_close(h);
    }
    return ESP_OK;
}

/* days since 1970-01-01 for a proleptic Gregorian date (H. Hinnant's algorithm) */
static int32_t days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    int era = (y >= 0 ? y : y - 399) / 400;
    int yoe = y - era * 400;
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

aq_wall_t svc_time_wall(void)
{
    aq_wall_t w = { .valid = false };
    if (s_state != AQ_TIME_SYNCED) return w;
    time_t now = time(NULL);
    struct tm lt;
    localtime_r(&now, &lt);
    w.valid = true;
    w.utc = now;
    w.minute = (int16_t)(lt.tm_hour * 60 + lt.tm_min);
    w.day = days_from_civil(lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday);
    return w;
}

aq_time_sync_t svc_time_sync_state(void) { return s_state; }
int64_t svc_time_age_s(void) { return s_synced_at < 0 ? -1 : (svc_time_mono_ms() - s_synced_at) / 1000; }
const char *svc_time_tz(void) { return s_tz; }

void svc_time_checkpoint(void)
{
    if (s_state == AQ_TIME_UNSYNCED) return;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_i64(h, "ltime", (int64_t)time(NULL));
        nvs_commit(h);
        nvs_close(h);
    }
}
