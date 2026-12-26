idf_component_register(
    SRCS "health_diag.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_system
    PRIV_REQUIRES esp_driver_tsens esp_driver_usb_serial_jtag esp_wifi app_update console efuse spi_flash esp_app_format device_registry hw_driver esp_rainmaker rmaker_console
)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror)
