idf_component_register(SRCS "comm_protocol.c" "comm_json.c"
                       INCLUDE_DIRS "include"
                       REQUIRES aqua_core
                       PRIV_REQUIRES cjson svc_events svc_time svc_storage svc_health svc_ota
                                     esp_app_format esp_system esp_timer mbedtls)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror)
