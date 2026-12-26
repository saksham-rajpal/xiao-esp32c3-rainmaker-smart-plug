idf_component_register(
    SRCS "network_manager.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_event esp_wifi esp_netif
    PRIV_REQUIRES board_config network_provisioning protocomm qrcode nvs_flash esp_timer esp_hw_support rmaker_common health_diag
)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror)
