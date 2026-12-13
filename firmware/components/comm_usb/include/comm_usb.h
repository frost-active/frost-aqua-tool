/*
 * FROST Aqua - USB Serial/JTAG transport (native USB on GPIO18/19).
 * Physical access = admin. Logs and protocol lines share the port; protocol
 * lines always start with '{'.
 */
#pragma once
#include "esp_err.h"

esp_err_t comm_usb_start(uint8_t rx_prio);
