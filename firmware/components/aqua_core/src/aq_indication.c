/*
 * FROST Aqua - indication renderer (pattern + time -> colour).
 *
 * Integer-only so it is cheap at 50 Hz and identical on host and target.
 */
#include "aq_indication.h"

/* 0..255 triangle-ish sine approximation over one period */
static uint8_t breathe(aq_ms_t t, uint16_t period)
{
    uint32_t p = (uint32_t)(t % period) * 512u / period;          /* 0..511 */
    uint32_t tri = p < 256 ? p : 511 - p;                          /* 0..255..0 */
    return (uint8_t)(tri * tri / 255u);                            /* ease in/out */
}

static aq_rgb_t hue(uint32_t h)                                    /* h: 0..1535 */
{
    uint8_t x = (uint8_t)(h & 0xFF);
    switch (h >> 8) {
    case 0:  return (aq_rgb_t){ 255, x, 0 };
    case 1:  return (aq_rgb_t){ (uint8_t)(255 - x), 255, 0 };
    case 2:  return (aq_rgb_t){ 0, 255, x };
    case 3:  return (aq_rgb_t){ 0, (uint8_t)(255 - x), 255 };
    case 4:  return (aq_rgb_t){ x, 0, 255 };
    default: return (aq_rgb_t){ 255, 0, (uint8_t)(255 - x) };
    }
}

static uint8_t scale(uint8_t v, uint32_t k) { return (uint8_t)((v * k) / (255u * 255u)); }

aq_rgb_t aq_indication_render(const aq_led_cmd_t *cmd, uint8_t global_level, aq_ms_t t)
{
    if (t < 0) t = 0;
    uint16_t period = cmd->period_ms ? cmd->period_ms : 1000;
    aq_rgb_t c = cmd->color;
    uint32_t k = (uint32_t)cmd->level * global_level;               /* 0..65025 */

    switch (cmd->pattern) {
    case AQ_PAT_OFF:
        return (aq_rgb_t){ 0, 0, 0 };
    case AQ_PAT_STEADY:
        break;
    case AQ_PAT_PULSE: {
        uint32_t b = 38u + (uint32_t)breathe(t, period) * 217u / 255u;  /* 15 %..100 % */
        k = k * b / 255u;
        break;
    }
    case AQ_PAT_BLINK:
        if ((t % period) >= period / 2) return (aq_rgb_t){ 0, 0, 0 };
        break;
    case AQ_PAT_RAINBOW:
        c = hue((uint32_t)((t % period) * 1536 / period));
        break;
    case AQ_PAT_CHASE:
        /* the ui task offsets t per symbol; here it is a short flash per period */
        if ((t % period) >= period / 4) return (aq_rgb_t){ 0, 0, 0 };
        break;
    }
    return (aq_rgb_t){ scale(c.r, k), scale(c.g, k), scale(c.b, k) };
}
