#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <esp_err.h>
#include "board_config.h"

typedef enum {
    LED_MODE_RELAY_OFF = 0,          /* Steady OFF (0/1023) */
    LED_MODE_RELAY_ON,               /* Steady ON at gamma-2.5 user brightness (default 30% -> 50/1023) */
    LED_MODE_WIFI_DISCONNECTED,      /* 2000 ms ON / 2000 ms OFF (fixed 512/1023 ~50% duty) */
    LED_MODE_UNPAIRED_BLE,           /* 500 ms ON / 500 ms OFF (full 1023/1023 duty) */
    LED_MODE_RESET_WIFI_HOLD,        /* Brisk warning blink (250 ms toggle, full 1023/1023 duty) */
    LED_MODE_RESET_FACTORY_HOLD,     /* Urgent rapid blink (80 ms toggle, full 1023/1023 duty) */
} led_status_mode_t;

esp_err_t hw_driver_init(const board_device_cfg_t *devices, size_t count, const bool *initial_states);

/*
 * Request relay logical state change.
 * Executes IMMEDIATELY (< 1 ms) if min_toggle_cooldown_ms has elapsed since the last
 * physical transition; otherwise defers the final desired state via one-shot esp_timer
 * so relay contacts never chatter and rapid toggling never drops the final state.
 */
esp_err_t hw_driver_set(uint8_t dev_id, bool logical_on);

/* Current physical GPIO output state (cached) */
bool hw_driver_get_cached(uint8_t dev_id);

/* Latest requested logical state (may differ briefly from cached during anti-chatter cooldown) */
bool hw_driver_get_desired(uint8_t dev_id);

/* Non-blocking LEDC-driven indicator LED state machine (10-bit gamma-2.5 dimming) */
esp_err_t hw_driver_led_init(void);
void hw_driver_led_set_mode(led_status_mode_t mode);
led_status_mode_t hw_driver_led_get_mode(void);
uint8_t hw_driver_led_snap_pct(int raw_pct);
uint32_t hw_driver_led_pct_to_duty(uint8_t pct);
void hw_driver_led_set_brightness_pct(uint8_t pct);
uint8_t hw_driver_led_get_brightness_pct(void);
uint32_t hw_driver_led_get_normal_duty(void);
