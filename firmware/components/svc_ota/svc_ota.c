#include <string.h>
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_check.h"
#include "mbedtls/sha256.h"
#include "svc_ota.h"

static const char *TAG = "ota";
static esp_ota_handle_t s_h;
static const esp_partition_t *s_part;
static uint32_t s_size, s_rx;
static uint8_t s_sha[32];
static mbedtls_sha256_context s_ctx;
static svc_ota_state_t s_state;

esp_err_t svc_ota_begin(uint32_t size, const uint8_t sha256[32])
{
    if (s_state != OTA_IDLE) svc_ota_abort();
    s_part = esp_ota_get_next_update_partition(NULL);
    ESP_RETURN_ON_FALSE(s_part, ESP_ERR_NOT_FOUND, TAG, "no OTA slot");
    ESP_RETURN_ON_FALSE(size > 0 && size <= s_part->size, ESP_ERR_INVALID_SIZE, TAG, "image too big");
    ESP_RETURN_ON_ERROR(esp_ota_begin(s_part, size, &s_h), TAG, "begin");
    memcpy(s_sha, sha256, 32);
    mbedtls_sha256_init(&s_ctx);
    mbedtls_sha256_starts(&s_ctx, 0);
    s_size = size; s_rx = 0; s_state = OTA_RECEIVING;
    ESP_LOGI(TAG, "receiving %lu bytes into %s", (unsigned long)size, s_part->label);
    return ESP_OK;
}

esp_err_t svc_ota_write(uint32_t offset, const void *data, size_t len)
{
    ESP_RETURN_ON_FALSE(s_state == OTA_RECEIVING, ESP_ERR_INVALID_STATE, TAG, "not receiving");
    ESP_RETURN_ON_FALSE(offset == s_rx, ESP_ERR_INVALID_ARG, TAG, "offset %lu, expected %lu",
                        (unsigned long)offset, (unsigned long)s_rx);
    ESP_RETURN_ON_FALSE(s_rx + len <= s_size, ESP_ERR_INVALID_SIZE, TAG, "past end");
    ESP_RETURN_ON_ERROR(esp_ota_write(s_h, data, len), TAG, "write");
    mbedtls_sha256_update(&s_ctx, data, len);
    s_rx += (uint32_t)len;
    return ESP_OK;
}

esp_err_t svc_ota_end(void)
{
    ESP_RETURN_ON_FALSE(s_state == OTA_RECEIVING && s_rx == s_size, ESP_ERR_INVALID_STATE, TAG, "incomplete");
    uint8_t got[32];
    mbedtls_sha256_finish(&s_ctx, got);
    mbedtls_sha256_free(&s_ctx);
    if (memcmp(got, s_sha, 32) != 0) { svc_ota_abort(); ESP_LOGE(TAG, "sha256 mismatch"); return ESP_ERR_INVALID_CRC; }
    esp_err_t e = esp_ota_end(s_h);          /* validates the image (and signature with secure boot) */
    if (e != ESP_OK) { s_state = OTA_IDLE; return e; }
    ESP_RETURN_ON_ERROR(esp_ota_set_boot_partition(s_part), TAG, "set boot");
    s_state = OTA_READY;
    ESP_LOGI(TAG, "image ready, reboot to run it");
    return ESP_OK;
}

void svc_ota_abort(void)
{
    if (s_state == OTA_RECEIVING) { esp_ota_abort(s_h); mbedtls_sha256_free(&s_ctx); }
    s_state = OTA_IDLE;
}

svc_ota_state_t svc_ota_state(void) { return s_state; }
uint32_t svc_ota_received(void) { return s_rx; }

bool svc_ota_pending_verify(void)
{
    esp_ota_img_states_t st;
    return esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) == ESP_OK &&
           st == ESP_OTA_IMG_PENDING_VERIFY;
}

esp_err_t svc_ota_confirm(void)
{
    if (!svc_ota_pending_verify()) return ESP_OK;
    ESP_LOGI(TAG, "self-test passed: image confirmed");
    return esp_ota_mark_app_valid_cancel_rollback();
}

const char *svc_ota_running_version(void) { return esp_app_get_description()->version; }
