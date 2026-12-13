/*
 * FROST Aqua - BLE transport on NimBLE.
 *
 * Callbacks run in the NimBLE host task and only copy bytes out (comm_rx) or
 * flip flags; JSON never runs here.
 */
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_store.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "comm_protocol.h"
#include "svc_ota.h"
#include "comm_ble.h"

void ble_store_config_init(void);   /* from NimBLE's store/config */

#define FAST_ADV_MS     30000
#define NOTIFY_RETRIES  20

static const char *TAG = "ble";

/* f7a0a00X-6c1e-4f0a-9b1e-a9ad0c0a0001, little-endian */
#define AQ_UUID(x) BLE_UUID128_INIT(0x01, 0x00, 0x0a, 0x0c, 0xad, 0xa9, 0x1e, 0x9b, 0x0a, 0x4f, 0x1e, 0x6c, x, 0xa0, 0xa0, 0xf7)
static const ble_uuid128_t SVC = AQ_UUID(0x01), RX = AQ_UUID(0x02), TX = AQ_UUID(0x03), OTA = AQ_UUID(0x04);

static uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static uint16_t s_tx_handle, s_ota_handle;
static uint8_t s_addr_type;
static char s_name[24];
static volatile bool s_secure, s_known_peer;
static int64_t s_pair_until;           /* us, esp_timer time */
static SemaphoreHandle_t s_tx_free;
static int s_idx = -1;
static comm_ble_link_cb_t s_cb;
static void *s_cb_arg;
static char s_last_tx[256];            /* readable copy of the last line, for unbonded readers */

static void advertise(bool fast);

/* ------------------------------------------------------------------ transport */

static esp_err_t ble_send(const char *data, size_t len)
{
    uint16_t conn = s_conn;
    if (conn == BLE_HS_CONN_HANDLE_NONE) return ESP_ERR_INVALID_STATE;
    size_t keep = len < sizeof(s_last_tx) - 1 ? len : sizeof(s_last_tx) - 1;
    memcpy(s_last_tx, data, keep); s_last_tx[keep] = 0;
    uint16_t mtu = ble_att_mtu(conn);
    size_t chunk = mtu > 3 ? mtu - 3u : 20u;
    size_t total = len + 1;                                   /* + '\n' */
    for (size_t off = 0; off < total;) {
        size_t n = total - off < chunk ? total - off : chunk;
        struct os_mbuf *om = ble_hs_mbuf_from_flat(NULL, 0);
        if (!om) return ESP_ERR_NO_MEM;
        size_t from_data = off < len ? (len - off < n ? len - off : n) : 0;
        if (from_data) os_mbuf_append(om, data + off, from_data);
        if (from_data < n) os_mbuf_append(om, "\n", 1);
        int rc;
        int tries = 0;
        /* flow control: wait for the stack to free a buffer instead of a fixed sleep */
        while ((rc = ble_gatts_notify_custom(conn, s_tx_handle, om)) == BLE_HS_ENOMEM && tries++ < NOTIFY_RETRIES) {
            om = ble_hs_mbuf_from_flat(NULL, 0);
            if (!om) return ESP_ERR_NO_MEM;
            if (from_data) os_mbuf_append(om, data + off, from_data);
            if (from_data < n) os_mbuf_append(om, "\n", 1);
            xSemaphoreTake(s_tx_free, pdMS_TO_TICKS(50));
        }
        if (rc != 0) return ESP_FAIL;
        off += n;
    }
    return ESP_OK;
}

static aq_access_t ble_access(void) { return s_secure ? AQ_ACCESS_USER : AQ_ACCESS_READ; }
static bool ble_open(void) { return s_conn != BLE_HS_CONN_HANDLE_NONE; }

static const aq_transport_t BLE_TP = { "ble", ble_send, ble_access, ble_open };

/* ------------------------------------------------------------------ GATT */

static void ota_notify(uint8_t status)
{
    uint8_t b[5] = { status };
    uint32_t rx = svc_ota_received();
    memcpy(b + 1, &rx, 4);
    struct os_mbuf *om = ble_hs_mbuf_from_flat(b, sizeof(b));
    if (om) ble_gatts_notify_custom(s_conn, s_ota_handle, om);
}

static int gatt_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn; (void)arg;
    uint8_t buf[256];
    uint16_t len = 0;
    switch (ctxt->op) {
    case BLE_GATT_ACCESS_OP_WRITE_CHR:
        if (ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof(buf), &len) != 0) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        if (attr == s_ota_handle) {
            /* [u32 offset LE][image bytes] */
            if (len < 5) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
            uint32_t off;
            memcpy(&off, buf, 4);
            esp_err_t e = svc_ota_write(off, buf + 4, len - 4u);
            if (e != ESP_OK || (off + len - 4u) / 4096u != off / 4096u) ota_notify(e == ESP_OK ? 0 : 1);   /* ack every 4 KB */
            return 0;
        }
        comm_rx(s_idx, buf, len);
        return 0;
    case BLE_GATT_ACCESS_OP_READ_CHR:
        return os_mbuf_append(ctxt->om, s_last_tx, strlen(s_last_tx)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    default:
        return BLE_ATT_ERR_UNLIKELY;
    }
}

static const struct ble_gatt_svc_def SVCS[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &SVC.u,
        .characteristics = (struct ble_gatt_chr_def[]){
            { .uuid = &RX.u, .access_cb = gatt_access,
              .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE_ENC },
            { .uuid = &TX.u, .access_cb = gatt_access,
              .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY, .val_handle = &s_tx_handle },
            { .uuid = &OTA.u, .access_cb = gatt_access,
              .flags = BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE_ENC | BLE_GATT_CHR_F_NOTIFY,
              .val_handle = &s_ota_handle },
            { 0 },
        },
    },
    { 0 },
};

/* ------------------------------------------------------------------ GAP */

static bool peer_bonded(const ble_addr_t *addr)
{
    struct ble_store_key_sec key = { .peer_addr = *addr };
    struct ble_store_value_sec val;
    return ble_store_read_peer_sec(&key, &val) == 0;
}

static int gap_event(struct ble_gap_event *ev, void *arg)
{
    (void)arg;
    struct ble_gap_conn_desc d;
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status != 0) { advertise(true); break; }
        s_conn = ev->connect.conn_handle;
        s_secure = false;
        s_known_peer = ble_gap_conn_find(s_conn, &d) == 0 && peer_bonded(&d.peer_id_addr);
        ESP_LOGI(TAG, "connected (%s peer)", s_known_peer ? "bonded" : "new");
        if (s_cb) s_cb(true, false, s_cb_arg);
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        s_conn = BLE_HS_CONN_HANDLE_NONE;
        s_secure = false;
        if (svc_ota_state() == OTA_RECEIVING) svc_ota_abort();
        if (s_cb) s_cb(false, false, s_cb_arg);
        advertise(true);
        break;
    case BLE_GAP_EVENT_ENC_CHANGE:
        if (ev->enc_change.status != 0 || ble_gap_conn_find(ev->enc_change.conn_handle, &d) != 0) break;
        if (!s_known_peer && !comm_ble_pairing_open()) {
            /* bonded outside the pairing window: refuse */
            ESP_LOGW(TAG, "new bond outside pairing window, rejected");
            ble_store_util_delete_peer(&d.peer_id_addr);
            ble_gap_terminate(ev->enc_change.conn_handle, BLE_ERR_AUTH_FAIL);
            break;
        }
        s_secure = d.sec_state.encrypted && d.sec_state.bonded;
        if (s_secure) s_pair_until = 0;                  /* one bond per window */
        if (s_cb) s_cb(true, s_secure, s_cb_arg);
        break;
    case BLE_GAP_EVENT_REPEAT_PAIRING:
        /* phone lost its keys: forget the old bond and pair again (window rules still apply) */
        if (ble_gap_conn_find(ev->repeat_pairing.conn_handle, &d) == 0) ble_store_util_delete_peer(&d.peer_id_addr);
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    case BLE_GAP_EVENT_NOTIFY_TX:
        xSemaphoreGive(s_tx_free);
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        if (s_conn == BLE_HS_CONN_HANDLE_NONE) advertise(false);   /* fast phase over: slow */
        break;
    default:
        break;
    }
    return 0;
}

static void advertise(bool fast)
{
    struct ble_hs_adv_fields f = { 0 };
    f.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    f.uuids128 = &SVC;
    f.num_uuids128 = 1;
    f.uuids128_is_complete = 1;
    ble_gap_adv_set_fields(&f);
    struct ble_hs_adv_fields rsp = { 0 };
    rsp.name = (const uint8_t *)s_name;
    rsp.name_len = (uint8_t)strlen(s_name);
    rsp.name_is_complete = 1;
    ble_gap_adv_rsp_set_fields(&rsp);
    struct ble_gap_adv_params p = {
        .conn_mode = BLE_GAP_CONN_MODE_UND, .disc_mode = BLE_GAP_DISC_MODE_GEN,
        .itvl_min = fast ? BLE_GAP_ADV_ITVL_MS(100) : BLE_GAP_ADV_ITVL_MS(1000),
        .itvl_max = fast ? BLE_GAP_ADV_ITVL_MS(150) : BLE_GAP_ADV_ITVL_MS(1200),
    };
    ble_gap_adv_stop();
    int rc = ble_gap_adv_start(s_addr_type, NULL, fast ? FAST_ADV_MS : BLE_HS_FOREVER, &p, gap_event, NULL);
    if (rc && rc != BLE_HS_EALREADY) ESP_LOGE(TAG, "adv start: %d", rc);
}

static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &s_addr_type);
    advertise(true);
    ESP_LOGI(TAG, "advertising as %s, %d bond(s)", s_name, comm_ble_bond_count());
}

static void host_task(void *p)
{
    (void)p;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

/* ------------------------------------------------------------------ API */

esp_err_t comm_ble_start(comm_ble_link_cb_t cb, void *arg)
{
    s_cb = cb; s_cb_arg = arg;
    s_tx_free = xSemaphoreCreateBinary();
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_BT);
    snprintf(s_name, sizeof(s_name), "FROST Aqua-%02X%02X", mac[4], mac[5]);
    esp_err_t e = nimble_port_init();
    if (e != ESP_OK) return e;
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;   /* bond table full: drop the oldest */
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;              /* no display, no keypad: Just Works */
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 1;                                    /* LE Secure Connections */
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    if (ble_gatts_count_cfg(SVCS) || ble_gatts_add_svcs(SVCS)) return ESP_FAIL;
    ble_svc_gap_device_name_set(s_name);
    ble_store_config_init();
    s_idx = comm_register_transport(&BLE_TP);
    if (comm_ble_bond_count() == 0) comm_ble_open_pairing(120);   /* first boot: allow the first phone */
    nimble_port_freertos_init(host_task);
    return ESP_OK;
}

void comm_ble_open_pairing(uint16_t seconds)
{
    s_pair_until = seconds ? esp_timer_get_time() + (int64_t)seconds * 1000000 : 0;
    ESP_LOGI(TAG, "pairing window %s", seconds ? "open" : "closed");
}

bool comm_ble_pairing_open(void) { return esp_timer_get_time() < s_pair_until; }

esp_err_t comm_ble_unpair_all(void)
{
    if (s_conn != BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
    return ble_store_clear() == 0 ? ESP_OK : ESP_FAIL;
}

int comm_ble_bond_count(void)
{
    int n = 0;
    ble_store_util_count(BLE_STORE_OBJ_TYPE_PEER_SEC, &n);
    return n;
}
