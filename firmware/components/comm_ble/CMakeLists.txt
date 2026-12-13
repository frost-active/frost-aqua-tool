idf_component_register(SRCS "comm_ble.c" INCLUDE_DIRS "include"
                       PRIV_REQUIRES bt comm_protocol svc_ota esp_timer)
