#pragma once

#include <stdbool.h>
#include <esp_err.h>

typedef enum {
    NET_LED_STATE_IDLE = 0,
    NET_LED_STATE_PROV_BLE,
    NET_LED_STATE_CONNECTING,
    NET_LED_STATE_CONNECTED,
    NET_LED_STATE_DISCONNECTED,
} net_led_state_t;

typedef void (*network_state_cb_t)(net_led_state_t state);

void network_manager_register_state_cb(network_state_cb_t cb);
esp_err_t network_manager_init(void);
esp_err_t network_manager_start(void);
void network_manager_prepare_reset(void);
bool network_manager_is_wifi_connected(void);
bool network_manager_is_provisioning(void);
net_led_state_t network_manager_get_state(void);
