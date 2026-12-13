/*
 * FROST Aqua - event bus.
 *
 * Active-object model: every task that owns state has one static queue of
 * fixed 24-byte events. Producers never block; a full queue is counted and
 * reported by get_diag, never silently ignored.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    AQ_Q_APP = 0,      /**< domain core owner */
    AQ_Q_COMM,         /**< protocol: replies and notifications to send */
    AQ_Q_STORAGE,      /**< flash writes */
    AQ_Q_COUNT
} aq_queue_id_t;

typedef enum {
    /* to app */
    EV_TICK = 1,           /**< 1 s tick (coalesced) */
    EV_BOTTLE,             /**< u.b: debounced IR state */
    EV_SENSOR_FAULT,
    EV_REQUEST,            /**< u.ptr: aq_req_t* from comm (ownership moves to app) */
    EV_LINK,               /**< u.link: BLE connected / bonded / pairing window */
    EV_PAIRING_GESTURE,
    /* to comm */
    EV_REPLY,              /**< u.ptr: aq_req_t* back from app (ownership moves to comm) */
    EV_STATUS_CHANGED,     /**< send an unsolicited status notification */
    /* to storage */
    EV_STORE_CONFIG,       /**< config changed: save (coalesced) */
    EV_STORE_TODAY,        /**< today's counters changed: save (coalesced) */
    EV_STORE_LOG,          /**< u.log: append to the event log */
    EV_STORE_FLUSH,        /**< write everything now (before a planned restart) */
} aq_event_type_t;

typedef struct {
    uint16_t type;             /**< aq_event_type_t */
    uint16_t source;
    uint32_t t_ms;             /**< low 32 bits of monotonic ms, for tracing only */
    union {
        bool b;
        void *ptr;
        struct { uint32_t utc; uint8_t type; uint8_t arg; } log;
        struct { bool connected, encrypted, bonded, pairing_open; } link;
        uint8_t raw[16];
    } u;
} aq_event_t;

_Static_assert(sizeof(aq_event_t) <= 24, "event must stay small");

esp_err_t aq_evt_init(void);
/** Post from task context. Never blocks. Returns false (and counts) if the queue is full. */
bool      aq_evt_post(aq_queue_id_t q, const aq_event_t *e);
/** Post from ISR context. */
bool      aq_evt_post_isr(aq_queue_id_t q, const aq_event_t *e, bool *woken);
/** Wait for the next event on q, up to timeout_ms (UINT32_MAX = forever). */
bool      aq_evt_wait(aq_queue_id_t q, aq_event_t *out, uint32_t timeout_ms);
/** The 1 s tick: sets a flag and posts EV_TICK only if the last one was consumed. */
void      aq_evt_tick_from_timer(void);
void      aq_evt_tick_consumed(void);
uint32_t  aq_evt_overflows(aq_queue_id_t q);

#ifdef __cplusplus
}
#endif
