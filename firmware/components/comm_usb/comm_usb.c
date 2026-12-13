#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "comm_protocol.h"
#include "comm_usb.h"

static int s_idx = -1;

static esp_err_t usb_send(const char *data, size_t len)
{
    /* through stdout so protocol lines and log lines never interleave mid-line */
    fwrite(data, 1, len, stdout);
    fputc('\n', stdout);
    fflush(stdout);
    return ESP_OK;
}
static aq_access_t usb_access(void) { return AQ_ACCESS_ADMIN; }
static bool usb_open(void) { return true; }

static const aq_transport_t USB = { "usb", usb_send, usb_access, usb_open };

static void usb_rx_task(void *arg)
{
    (void)arg;
    uint8_t buf[128];
    for (;;) {
        int n = usb_serial_jtag_read_bytes(buf, sizeof(buf), portMAX_DELAY);
        if (n > 0) comm_rx(s_idx, buf, (size_t)n);
    }
}

esp_err_t comm_usb_start(uint8_t rx_prio)
{
    usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    esp_err_t e = usb_serial_jtag_driver_install(&cfg);
    if (e != ESP_OK) return e;
    usb_serial_jtag_vfs_use_driver();
    setvbuf(stdout, NULL, _IOLBF, 0);
    s_idx = comm_register_transport(&USB);
    return xTaskCreate(usb_rx_task, "usb_rx", 3072, NULL, rx_prio, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
