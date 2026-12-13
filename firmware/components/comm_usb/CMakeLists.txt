idf_component_register(SRCS "comm_usb.c" INCLUDE_DIRS "include"
                       PRIV_REQUIRES comm_protocol esp_driver_usb_serial_jtag vfs)
