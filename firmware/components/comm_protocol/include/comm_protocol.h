/*
 * FROST Aqua - protocol layer (the only component that knows JSON).
 *
 * Transports (BLE, USB) deliver raw bytes with comm_rx(). Lines are assembled
 * here, parsed on the comm task, checked against the link's access level and
 * turned into typed aq_req_t requests. Requests that touch domain state go to
 * the app task as EV_REQUEST and come back as EV_REPLY; ownership of the
 * request buffer moves with the event, so no buffer is ever shared.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "aq_core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AQ_LINE_MAX       4096
#define AQ_MAX_TRANSPORTS 2

/** What a link is allowed to do. */
typedef enum {
    AQ_ACCESS_NONE = 0,
    AQ_ACCESS_READ,      /**< unbonded BLE peer: status only */
    AQ_ACCESS_USER,      /**< bonded + encrypted BLE */
    AQ_ACCESS_ADMIN,     /**< USB cable (physical access) */
} aq_access_t;

typedef struct {
    const char *name;
    /** Send one complete line (protocol adds the '\n'). May block briefly for flow control. */
    esp_err_t (*send)(const char *data, size_t len);
    aq_access_t (*access)(void);
    bool (*is_open)(void);
} aq_transport_t;

typedef enum {
    CMD_NONE = 0,
    CMD_GET_STATUS,
    CMD_SET_CONFIG,
    CMD_TIME_CHANGED,
    CMD_ACK,
    CMD_TRIGGER,
    CMD_IDENTIFY,
    CMD_CELEBRATE,
    CMD_GOAL_RESET,
    CMD_PLAY,
    CMD_FACTORY_RESET,
    CMD_OVERLAY,
} aq_cmd_t;

typedef struct aq_req {
    /* request */
    uint8_t   transport;
    int32_t   id;              /**< request id echoed in the reply, -1 = none (v1 client) */
    uint8_t   v;               /**< protocol version of the request: 1 or 2 */
    aq_cmd_t  cmd;
    union {
        aq_rem_id_t rem;
        struct { aq_symbol_t sym; uint32_t ms; } identify;
        struct { aq_sound_t s; int16_t volume; } play;
        struct { aq_overlay_t ov; bool on; } overlay;
    } arg;
    aq_config_t cfg;           /**< CMD_SET_CONFIG: the full merged config */
    /* reply, filled by the app task */
    esp_err_t   result;
    const char *message;       /**< static string */
    aq_status_t status;
    bool        with_status;
    /* line buffer */
    char        line[AQ_LINE_MAX];
} aq_req_t;

/** Register a transport; returns its index. Call before comm_start(). */
int       comm_register_transport(const aq_transport_t *t);
/** Feed received bytes (any task, one producer per transport). */
void      comm_rx(int transport, const uint8_t *data, size_t len);
/** Start the comm task. `cfg` seeds the protocol's copy of the active config. */
esp_err_t comm_start(const aq_config_t *cfg, uint8_t prio, uint32_t stack);
/** Send an unsolicited status to every open transport (called by the app task). */
bool      comm_send_status(const aq_status_t *st);

/** Config <-> JSON (also used once at boot to import the 0.3.x JSON config). */
bool      comm_config_from_json(const char *json, aq_config_t *inout, const char **err);

#ifdef __cplusplus
}
#endif
