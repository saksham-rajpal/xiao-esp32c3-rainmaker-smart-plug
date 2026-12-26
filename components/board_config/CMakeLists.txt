idf_component_register(
    SRCS "board_config.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_gpio esp_rainmaker
)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror)
