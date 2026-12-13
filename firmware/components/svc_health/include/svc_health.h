/*
 * FROST Aqua - health service: reset classification, boot-loop guard, fault
 * ring, watchdog wiring, heap/stack monitor, diagnostics snapshot.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Stable fault codes. Stored and shown in the app: append only. */
typedef enum {
    F_NONE = 0,
    F_IR_STUCK = 1,
    F_IR_CHATTER = 2,
    F_CFG_CRC = 3,
    F_CFG_MIGRATED = 4,
    F_NVS_FULL = 5,
    F_HEAP_LOW = 6,
    F_QUEUE_OVF = 7,
    F_BROWNOUT = 8,
    F_OTA_ROLLBACK = 9,
    F_PANIC = 10,
    F_WDT = 11,
    F_SELFTEST = 12,
    F_BOOT_LOOP = 13,
} aq_fault_t;

#define SVC_HEALTH_FAULTS 32

typedef struct __attribute__((packed)) {
    uint32_t utc;
    uint32_t uptime_s;
    uint16_t code;
    uint16_t arg;
} svc_fault_rec_t;

typedef struct {
    const char *reset_reason;
    bool        abnormal_reset;
    bool        safe_mode;          /**< boot-loop guard tripped */
    uint32_t    boot_count;
    uint32_t    abnormal_count;
    uint32_t    free_heap, min_free_heap, largest_block;
    uint32_t    uptime_s;
    uint8_t     n_faults;
} svc_health_info_t;

/** Call first in app_main: classifies the reset and updates the boot-loop counter. */
esp_err_t svc_health_early_init(void);
/** Abnormal resets within the window reached the limit: run in safe mode. */
bool      svc_health_safe_mode(void);
/** Record a fault (any task). utc may be 0 when the clock is unsynced. */
void      svc_health_fault(aq_fault_t code, uint16_t arg, uint32_t utc);
/** Copy the fault ring, newest first. Returns the count. */
int       svc_health_faults(svc_fault_rec_t *out, int max);
void      svc_health_get(svc_health_info_t *out);
/** Starts the monitor task (heap, stacks, queue overflow -> faults). */
esp_err_t svc_health_start_monitor(uint8_t prio);
/** The image has run long enough: clear the boot-loop counter. */
void      svc_health_mark_stable(void);

#ifdef __cplusplus
}
#endif
