idf_component_register(
    SRCS "device_registry.c"
    INCLUDE_DIRS "include"
    REQUIRES board_config hw_driver state_store esp_rainmaker
)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror)
