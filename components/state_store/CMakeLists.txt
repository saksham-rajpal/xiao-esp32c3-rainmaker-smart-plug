idf_component_register(
    SRCS "state_store.c"
    INCLUDE_DIRS "include"
    REQUIRES board_config nvs_flash esp_timer
)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror)
