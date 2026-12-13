idf_component_register(SRCS "svc_health.c" INCLUDE_DIRS "include"
                       PRIV_REQUIRES svc_events svc_storage esp_timer esp_system heap)
