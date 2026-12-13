/*
 * FROST Aqua - OTA service: write the inactive slot, verify, switch, confirm.
 * Transport-agnostic: comm_ble / comm_protocol feed it bytes.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { OTA_IDLE = 0, OTA_RECEIVING, OTA_READY } svc_ota_state_t;

esp_err_t       svc_ota_begin(uint32_t size, const uint8_t sha256[32]);
/** Bytes must arrive in order; offset is checked so a resumed transfer can't corrupt the image. */
esp_err_t       svc_ota_write(uint32_t offset, const void *data, size_t len);
/** Verify SHA-256 (and signature when secure boot is on) and select the new slot. */
esp_err_t       svc_ota_end(void);
void            svc_ota_abort(void);
svc_ota_state_t svc_ota_state(void);
uint32_t        svc_ota_received(void);
/** This boot runs a new image that is not confirmed yet. */
bool            svc_ota_pending_verify(void);
/** Self-test passed: cancel rollback. */
esp_err_t       svc_ota_confirm(void);
const char     *svc_ota_running_version(void);

#ifdef __cplusplus
}
#endif
