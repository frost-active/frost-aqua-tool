idf_component_register(SRCS "app_main.c" "app_task.c" "ui_task.c"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES aqua_bsp aqua_core svc_events svc_storage svc_time svc_health svc_ota
                                     drv_ws2812 drv_ir drv_buzzer comm_protocol comm_ble comm_usb
                                     nvs_flash esp_timer esp_app_format)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror)
