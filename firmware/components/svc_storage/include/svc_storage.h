/*
 * FROST Aqua - storage service.
 *
 *  - Versioned, CRC-checked binary records in NVS ("blobs")
 *  - Coalesced background writes from the storage task, so flash stalls never
 *    land in the app or ui tick
 *  - Append-only circular event log in the `evlog` partition
 *
 * This service knows nothing about JSON or about what the records mean.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** One event-log record: 8 bytes, written atomically within one flash page. */
typedef struct __attribute__((packed)) {
    uint32_t utc;      /**< UTC seconds, 0 if the clock was unsynced */
    uint8_t  type;     /**< aq_log_type_t */
    uint8_t  arg;
    uint16_t seq;      /**< wrapping sequence, finds the head after a reset */
} svc_log_rec_t;

esp_err_t svc_storage_init(void);

/** Load a blob. ESP_ERR_NOT_FOUND, ESP_ERR_INVALID_CRC or ESP_ERR_INVALID_VERSION (*found_version set). */
esp_err_t svc_storage_load(const char *ns, const char *key, uint16_t version,
                           void *buf, size_t len, uint16_t *found_version);
/** Write a blob now, from the calling task. Use for rare writes only. */
esp_err_t svc_storage_save_now(const char *ns, const char *key, uint16_t version, const void *buf, size_t len);

/** Register a coalesced slot: the storage task saves it `delay_ms` after the last stage() call. */
int       svc_storage_slot(const char *ns, const char *key, uint16_t version, size_t len, uint32_t delay_ms);
/** Copy new content into a slot (any task). The write happens later on the storage task. */
void      svc_storage_stage(int slot, const void *buf);

/** Start the storage task. */
esp_err_t svc_storage_start(uint8_t prio, uint32_t stack);
/** Write all staged slots now and wait (before a planned restart). */
void      svc_storage_flush(void);

/** Event log. append() is non-blocking: it goes through the storage task. */
void      svc_storage_log_append(uint32_t utc, uint8_t type, uint8_t arg);
/** Read records with utc in [from, to], oldest first. Returns the number delivered. */
size_t    svc_storage_log_read(uint32_t from, uint32_t to, svc_log_rec_t *out, size_t max);
uint32_t  svc_storage_log_capacity(void);

/** Erase every namespace this firmware owns (factory reset). Bonds are kept by the BLE layer's own call. */
esp_err_t svc_storage_erase_user_data(void);

#ifdef __cplusplus
}
#endif
