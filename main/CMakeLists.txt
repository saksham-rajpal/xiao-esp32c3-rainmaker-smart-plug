idf_component_register(
    SRCS "app_main.c"
    INCLUDE_DIRS "."
    REQUIRES board_config hw_driver device_registry switch_engine network_manager rmaker_bridge health_diag nvs_flash esp_rainmaker
)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror)
