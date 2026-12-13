idf_component_register(SRCS "svc_storage.c" INCLUDE_DIRS "include"
                       REQUIRES svc_events
                       PRIV_REQUIRES nvs_flash esp_partition esp_rom esp_system)
