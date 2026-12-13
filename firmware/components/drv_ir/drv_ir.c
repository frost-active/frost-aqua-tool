#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_check.h"
#include "esp_attr.h"
#include "drv_ir.h"

static const char *TAG = "ir";
static int s_gpio;
static bool s_active_low;
static uint16_t s_debounce_ms;
static esp_timer_handle_t s_timer;
static drv_ir_cb_t s_cb;
static void *s_arg;
static volatile int s_stable = -1;
static drv_ir_stats_t s_stats;

static inline bool level_is_present(int lvl) { return s_active_low ? lvl == 0 : lvl == 1; }

static void IRAM_ATTR isr(void *arg)
{
    (void)arg;
    s_stats.raw_edges++;
    gpio_intr_disable(s_gpio);                      /* re-armed after debounce */
    esp_timer_start_once(s_timer, (uint64_t)s_debounce_ms * 1000u);
}

static void debounce_done(void *arg)
{
    (void)arg;
    int lvl = gpio_get_level(s_gpio);
    gpio_intr_enable(s_gpio);
    if (lvl == s_stable) { s_stats.glitches++; return; }
    s_stable = lvl;
    s_stats.stable_changes++;
    if (s_cb) s_cb(level_is_present(lvl), s_arg);
}

esp_err_t drv_ir_init(int gpio, bool active_low, uint16_t debounce_ms, drv_ir_cb_t cb, void *arg)
{
    s_gpio = gpio; s_active_low = active_low; s_debounce_ms = debounce_ms; s_cb = cb; s_arg = arg;
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << gpio, .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE, .intr_type = GPIO_INTR_ANYEDGE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&io), TAG, "gpio");
    esp_timer_create_args_t ta = { .callback = debounce_done, .name = "ir_db" };
    ESP_RETURN_ON_ERROR(esp_timer_create(&ta, &s_timer), TAG, "timer");
    esp_err_t e = gpio_install_isr_service(0);
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) return e;   /* already installed is fine */
    ESP_RETURN_ON_ERROR(gpio_isr_handler_add(gpio, isr, NULL), TAG, "isr");
    /* report the first reading after one debounce period */
    return esp_timer_start_once(s_timer, (uint64_t)debounce_ms * 1000u);
}

bool drv_ir_present(void) { return s_stable >= 0 && level_is_present(s_stable); }
void drv_ir_get_stats(drv_ir_stats_t *out) { *out = s_stats; }
