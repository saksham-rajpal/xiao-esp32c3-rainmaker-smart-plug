#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <esp_err.h>
#include "board_config.h"

/* Load persisted Power, Power-On Behavior & LED Brightness from NVS and compute effective boot state */
esp_err_t state_store_init(const board_device_cfg_t *devices, size_t count,
                           bool *out_boot_states, power_on_behavior_t *out_pobs,
                           uint8_t *out_led_bris);

/* Non-blocking write-on-change notification (750 ms deferred NVS commit) */
void state_store_notify_state(uint8_t dev_id, bool new_state);
void state_store_notify_pob(uint8_t dev_id, power_on_behavior_t new_pob);
void state_store_notify_led_bri(uint8_t dev_id, uint8_t pct);

/* Synchronously flush pending dirty keys (pre-reboot / pre-Wi-Fi-reset / pre-OTA) */
void state_store_flush_sync(void);

/* Suspend future writes and wait for any in-flight commit before NVS erase */
void state_store_suspend_for_factory_reset(void);
