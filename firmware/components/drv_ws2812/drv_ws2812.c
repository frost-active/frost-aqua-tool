/*
 * FROST Aqua - WS2812B on RMT with a frame current limiter.
 *
 * A WS2812B 5050 draws about 20 mA per colour channel at full duty, so four
 * LEDs at full white take about 240 mA. The limiter keeps the sum under the
 * board budget whatever the app or the core asks for.
 */
#include <string.h>
#include "driver/rmt_tx.h"
#include "esp_check.h"
#include "drv_ws2812.h"

#define RMT_RES_HZ        10000000      /* 0.1 us per tick */
#define MA_PER_CHANNEL_FS 20u           /* mA at 255 on one channel */
#define MAX_LEDS          16

static const char *TAG = "ws2812";
static rmt_channel_handle_t s_chan;
static rmt_encoder_handle_t s_enc;
static uint8_t s_rgb[MAX_LEDS * 3];     /* requested, R G B */
static uint8_t s_grb[MAX_LEDS * 3];     /* sent, G R B, after limiting */
static int s_count;
static uint16_t s_limit_ma, s_last_ma;

esp_err_t drv_ws2812_init(int gpio, int count, uint16_t current_limit_ma)
{
    ESP_RETURN_ON_FALSE(count > 0 && count <= MAX_LEDS, ESP_ERR_INVALID_ARG, TAG, "bad count");
    s_count = count;
    s_limit_ma = current_limit_ma;
    rmt_tx_channel_config_t cc = {
        .gpio_num = gpio,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = RMT_RES_HZ,
        .mem_block_symbols = 64,
        .trans_queue_depth = 2,
    };
    ESP_RETURN_ON_ERROR(rmt_new_tx_channel(&cc, &s_chan), TAG, "rmt channel");
    rmt_bytes_encoder_config_t ec = {
        .bit0 = { .level0 = 1, .duration0 = 3, .level1 = 0, .duration1 = 9 },   /* 0.3 us / 0.9 us */
        .bit1 = { .level0 = 1, .duration0 = 9, .level1 = 0, .duration1 = 3 },   /* 0.9 us / 0.3 us */
        .flags.msb_first = 1,
    };
    ESP_RETURN_ON_ERROR(rmt_new_bytes_encoder(&ec, &s_enc), TAG, "encoder");
    return rmt_enable(s_chan);
}

void drv_ws2812_set(int i, uint8_t r, uint8_t g, uint8_t b)
{
    if (i < 0 || i >= s_count) return;
    s_rgb[i * 3] = r; s_rgb[i * 3 + 1] = g; s_rgb[i * 3 + 2] = b;
}

void drv_ws2812_clear(void) { memset(s_rgb, 0, sizeof(s_rgb)); }

esp_err_t drv_ws2812_show(void)
{
    uint32_t sum = 0;
    for (int i = 0; i < s_count * 3; i++) sum += s_rgb[i];
    uint32_t ma = sum * MA_PER_CHANNEL_FS / 255u;
    uint32_t k = 256;                                     /* 8.8 fixed point scale */
    if (s_limit_ma && ma > s_limit_ma) k = (uint32_t)s_limit_ma * 256u / ma;
    for (int i = 0; i < s_count; i++) {
        s_grb[i * 3]     = (uint8_t)(s_rgb[i * 3 + 1] * k / 256u);
        s_grb[i * 3 + 1] = (uint8_t)(s_rgb[i * 3] * k / 256u);
        s_grb[i * 3 + 2] = (uint8_t)(s_rgb[i * 3 + 2] * k / 256u);
    }
    s_last_ma = (uint16_t)(ma * k / 256u);
    rmt_transmit_config_t tc = { .loop_count = 0 };
    esp_err_t e = rmt_transmit(s_chan, s_enc, s_grb, (size_t)s_count * 3, &tc);
    if (e == ESP_OK) e = rmt_tx_wait_all_done(s_chan, 10);
    return e;   /* the ui frame period (20 ms) gives the >50 us latch gap */
}

uint16_t drv_ws2812_last_ma(void) { return s_last_ma; }
