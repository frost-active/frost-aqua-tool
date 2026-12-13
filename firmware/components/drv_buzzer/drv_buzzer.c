// FROST Aqua - speaker driver (ported from fw 0.3.1 sound.c).
// A square wave from the LEDC peripheral; pitch = PWM frequency, loudness = duty (max 50 %).
// Sounds are lists of tones; a tone can glide from one pitch to another.
// Played by a low-priority task so the main loop never blocks.

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "driver/ledc.h"
#include "esp_random.h"
#include "esp_log.h"
#include "drv_buzzer.h"

#define SPK_MODE   LEDC_LOW_SPEED_MODE
#define SPK_TIMER  LEDC_TIMER_1
#define SPK_CHAN   LEDC_CHANNEL_0
#define SPK_RES    LEDC_TIMER_10_BIT
static uint32_t s_duty_max = 512;     // set from the board ceiling; 512 = 50 % = loudest
#define GLIDE_STEP_MS 5

static const char *TAG = "buzzer";
static QueueHandle_t q;
static volatile bool abort_flag;
static volatile uint8_t volume = 70;
static bool ready;

typedef struct { uint16_t f0, f1, ms; } tone_t;   // f0 == 0 means a rest

static const tone_t T_CHIME[]   = {{1319, 1319, 170}, {0, 0, 30}, {1047, 1047, 330}};
static const tone_t T_BUBBLE[]  = {{420, 1300, 70}, {0, 0, 45}, {520, 1500, 70}, {0, 0, 45}, {650, 1800, 90}};
static const tone_t T_BEEP[]    = {{2000, 2000, 110}, {0, 0, 90}, {2000, 2000, 110}};
static const tone_t T_MELODY[]  = {{1047, 1047, 120}, {0, 0, 20}, {1319, 1319, 120}, {0, 0, 20},
                                   {1568, 1568, 120}, {0, 0, 20}, {2093, 2093, 260}};
static const tone_t T_ALARM[]   = {{1800, 1800, 140}, {1200, 1200, 140}, {1800, 1800, 140}, {1200, 1200, 140},
                                   {1800, 1800, 140}, {1200, 1200, 140}};
static const tone_t T_HAPPY[]   = {{800, 1600, 90}, {0, 0, 30}, {1600, 2400, 110}};
static const tone_t T_STARTUP[] = {{600, 1800, 160}, {0, 0, 40}, {1800, 1800, 60}};


static void out(uint32_t freq)
{
    if (!freq || !volume) {
        ledc_set_duty(SPK_MODE, SPK_CHAN, 0);
    } else {
        ledc_set_freq(SPK_MODE, SPK_TIMER, freq);
        ledc_set_duty(SPK_MODE, SPK_CHAN, s_duty_max * volume / 100);
    }
    ledc_update_duty(SPK_MODE, SPK_CHAN);
}

// play one tone; returns false if aborted
static bool tone(uint16_t f0, uint16_t f1, uint16_t ms)
{
    if (f0 == 0 || f0 == f1) {
        out(f0);
        for (uint16_t t = 0; t < ms; t += GLIDE_STEP_MS) {
            if (abort_flag) return false;
            vTaskDelay(pdMS_TO_TICKS(GLIDE_STEP_MS));
        }
        return true;
    }
    for (uint16_t t = 0; t < ms; t += GLIDE_STEP_MS) {
        if (abort_flag) return false;
        out(f0 + (int32_t)(f1 - f0) * t / ms);
        vTaskDelay(pdMS_TO_TICKS(GLIDE_STEP_MS));
    }
    return true;
}

static void play_list(const tone_t *t, int n)
{
    for (int i = 0; i < n; i++) if (!tone(t[i].f0, t[i].f1, t[i].ms)) return;
}

static uint32_t rnd(uint32_t lo, uint32_t hi) { return lo + esp_random() % (hi - lo + 1); }

// robot babble: 5-9 "syllables" of beeps, glides and warbles
static void play_robot(void)
{
    int n = rnd(5, 9);
    for (int i = 0; i < n; i++) {
        uint16_t f = rnd(500, 2200);
        switch (esp_random() % 4) {
        case 0: if (!tone(f, f, rnd(40, 90))) return; break;                       // blip
        case 1: if (!tone(f, f * 3 / 2, rnd(60, 120))) return; break;              // question up
        case 2: if (!tone(f * 3 / 2, f, rnd(60, 120))) return; break;              // answer down
        default:                                                                   // warble
            for (int k = 0; k < 4; k++) if (!tone(k & 1 ? f * 13 / 10 : f, k & 1 ? f * 13 / 10 : f, 18)) return;
        }
        if (!tone(0, 0, rnd(15, 45))) return;
    }
}

#define PLAY(arr) play_list(arr, sizeof(arr) / sizeof(arr[0]))

static void sound_task(void *arg)
{
    uint8_t s;
    while (1) {
        if (xQueueReceive(q, &s, portMAX_DELAY) != pdTRUE) continue;
        abort_flag = false;
        switch ((buz_sound_t)s) {
        case BUZ_CHIME:   PLAY(T_CHIME); break;
        case BUZ_BUBBLE:  PLAY(T_BUBBLE); break;
        case BUZ_BEEP:    PLAY(T_BEEP); break;
        case BUZ_MELODY:  PLAY(T_MELODY); break;
        case BUZ_ROBOT:   play_robot(); break;
        case BUZ_ALARM:   PLAY(T_ALARM); break;
        case BUZ_HAPPY:   PLAY(T_HAPPY); break;
        case BUZ_STARTUP: PLAY(T_STARTUP); break;
        default: break;
        }
        out(0);
        vTaskDelay(pdMS_TO_TICKS(120));   // small gap between queued sounds
    }
}

esp_err_t drv_buzzer_init(int gpio, uint8_t max_duty_pct, uint8_t task_prio)
{
    if (max_duty_pct > 50) max_duty_pct = 50;
    s_duty_max = 1024u * max_duty_pct / 100u;
    ledc_timer_config_t tc = {
        .speed_mode = SPK_MODE, .duty_resolution = SPK_RES, .timer_num = SPK_TIMER,
        .freq_hz = 2000, .clk_cfg = LEDC_AUTO_CLK,
    };
    esp_err_t e = ledc_timer_config(&tc);
    if (e != ESP_OK) return e;
    ledc_channel_config_t cc = {
        .gpio_num = gpio, .speed_mode = SPK_MODE, .channel = SPK_CHAN,
        .timer_sel = SPK_TIMER, .duty = 0, .hpoint = 0,
    };
    e = ledc_channel_config(&cc);
    if (e != ESP_OK) return e;
    q = xQueueCreate(6, sizeof(uint8_t));
    xTaskCreate(sound_task, "buzzer", 3072, NULL, task_prio, NULL);
    ready = true;
    ESP_LOGI(TAG, "speaker on GPIO %d", gpio);
    return ESP_OK;
}

void drv_buzzer_set_volume(uint8_t p) { volume = p > 100 ? 100 : p; }

void drv_buzzer_play(buz_sound_t s)
{
    if (!ready || s == BUZ_NONE || s >= BUZ_COUNT) return;
    uint8_t v = s;
    xQueueSend(q, &v, 0);   // drop if the queue is full
}

void drv_buzzer_stop(void)
{
    if (!ready) return;
    xQueueReset(q);
    abort_flag = true;
}
