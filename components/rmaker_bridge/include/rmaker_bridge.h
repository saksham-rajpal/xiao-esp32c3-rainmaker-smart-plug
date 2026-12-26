#pragma once

#include <stdbool.h>
#include <esp_err.h>

typedef void (*rmaker_pairing_cb_t)(bool is_paired);

esp_err_t rmaker_bridge_init_and_start(void);
void rmaker_bridge_register_pairing_cb(rmaker_pairing_cb_t cb);
void rmaker_bridge_request_sync(void);
bool rmaker_bridge_is_mqtt_connected(void);
bool rmaker_bridge_is_user_paired(void);
