idf_component_register(
    SRCS "hw_driver.c"
    INCLUDE_DIRS "include"
    REQUIRES board_config esp_driver_gpio esp_driver_ledc esp_timer
    PRIV_REQUIRES soc
)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror)
