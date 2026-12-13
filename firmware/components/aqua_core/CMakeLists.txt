# aqua_core: pure C domain logic. No REQUIRES on purpose: if anyone adds an
# ESP-IDF include here the build fails, which keeps the core host-testable.
if(ESP_PLATFORM)
    idf_component_register(SRCS "src/aq_core.c" "src/aq_config.c" "src/aq_indication.c"
                           INCLUDE_DIRS "include")
    target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror -Wconversion -Wno-sign-conversion)
else()
    # host build (firmware/test/host)
    add_library(aqua_core STATIC src/aq_core.c src/aq_config.c src/aq_indication.c)
    target_include_directories(aqua_core PUBLIC include)
    target_compile_options(aqua_core PRIVATE -Wall -Wextra -Werror)
endif()
