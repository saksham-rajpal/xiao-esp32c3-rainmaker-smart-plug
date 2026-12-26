idf_component_register(
    SRCS "rmaker_bridge.c"
    INCLUDE_DIRS "include"
    REQUIRES board_config device_registry state_store health_diag esp_rainmaker rmaker_common esp_event esp_timer app_update
)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror)
