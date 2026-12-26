idf_component_register(
    SRCS "switch_engine.c"
    INCLUDE_DIRS "include"
    REQUIRES board_config device_registry state_store esp_driver_gpio esp_timer rmaker_common
)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror)
