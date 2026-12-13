/*
 * FROST Aqua - BLE transport (NimBLE peripheral).
 *
 * GATT: service f7a0a001-..., RX a002 (write, encrypted), TX a003 (read/notify),
 * OTA a004 (write-without-response + notify, encrypted).
 * Security: LE Secure Connections, bonding, Just Works; new bonds only while
 * the pairing window is open.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef void (*comm_ble_link_cb_t)(bool connected, bool secure, void *arg);

esp_err_t comm_ble_start(comm_ble_link_cb_t cb, void *arg);
/** Accept new bonds for `seconds` (0 closes the window). */
void      comm_ble_open_pairing(uint16_t seconds);
bool      comm_ble_pairing_open(void);
/** Forget every bonded phone. */
esp_err_t comm_ble_unpair_all(void);
/** Number of stored bonds. */
int       comm_ble_bond_count(void);
