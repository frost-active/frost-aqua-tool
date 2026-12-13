/*
 * FROST Aqua - application layer: composition root and the two app-owned tasks.
 */
#pragma once

#include "aq_core.h"

/* Task priorities and stacks (see the architecture doc, "RTOS task model"). */
#define AQ_PRIO_UI       8
#define AQ_PRIO_BUZZER   7
#define AQ_PRIO_APP      6
#define AQ_PRIO_COMM     5
#define AQ_PRIO_USB_RX   4
#define AQ_PRIO_STORAGE  3
#define AQ_PRIO_MONITOR  1

#define AQ_STACK_UI      3072
#define AQ_STACK_APP     6144
#define AQ_STACK_COMM    8192
#define AQ_STACK_STORAGE 4096

/* ui task: renders the latest indication snapshot at 50 Hz */
void ui_start(const uint8_t led_map[AQ_SYM_COUNT]);
void ui_set_indication(const aq_indication_t *ind);

/* app task: sole owner of aq_core_t */
void app_task_start(const aq_config_t *cfg, const aq_stats_today_t *today, bool safe_mode);
