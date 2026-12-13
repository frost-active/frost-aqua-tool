#include "aqua_bsp.h"

void aq_bsp_default_led_map(uint8_t map[4])
{
    map[0] = CONFIG_AQ_LED_POS_DROP;
    map[1] = CONFIG_AQ_LED_POS_BELL;
    map[2] = CONFIG_AQ_LED_POS_BOTTLE;
    map[3] = CONFIG_AQ_LED_POS_TROPHY;
}
