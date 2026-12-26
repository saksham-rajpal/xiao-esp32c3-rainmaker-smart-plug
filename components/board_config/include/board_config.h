#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <driver/gpio.h>

#define BOARD_MAX_DEVICES                    8U

/* Device & Provisioning Identity */
#define BOARD_NODE_NAME                      "Smart-Plug"
#define BOARD_NODE_TYPE                      "Smart Plug"
#define BOARD_PROV_NAME                      "PROV_Smart_Plug"  /* Static 15-char BLE name (<=29B, exact case) */
#define BOARD_PROV_POP                       "12345678"         /* Fixed Sec2 PoP PIN (change before mass deployment) */
#define BOARD_DEFAULT_TIMEZONE               "Asia/Kolkata"

/* Relay Polarity (false = active-low optocoupler relay: LOW=ON, HIGH=OFF) */
#define RELAY_ACTIVE_HIGH                    false

/* Dedicated External Indicator LED (XIAO ESP32C3 has NO onboard user LED) */
#define BOARD_LED_GPIO                       GPIO_NUM_20 /* XIAO D7 (U0RXD detached via gpio_reset_pin(), LEDC 10-bit PWM, 20 mA) */
#define BOARD_LED_ACTIVE_HIGH                true
#define BOARD_LED_BRIGHTNESS_DEFAULT_PCT     30U         /* Default gamma-2.5 slider value (30% -> 50/1023 duty) */

/* Dedicated Reset Button: onboard BOOT (D9 / GPIO9, active-low).
 * Safely configured as input AFTER ROM boot; never breaks hold-BOOT+RESET download mode.
 * Short press is ignored on D9 (reset-only: 3s Wi-Fi reset, 10s Factory Reset + account unlink). */
#define BOARD_DEDICATED_RESET_GPIO           GPIO_NUM_9
#define BOARD_DEDICATED_RESET_ACTIVE_LOW     true

/* Timing & Protection Parameters */
#define BOARD_RELAY_MIN_TOGGLE_COOLDOWN_MS   500U        /* Anti-chatter protection for AC relay contacts */
#define BOARD_NVS_COMMIT_DEBOUNCE_MS         750U        /* Deferred flash commit for wear-leveling */

/* Compile-time toggle: false = Momentary Push Button, true = SPST Wall Rocker Switch */
extern const bool USE_SPST_SWITCH;

typedef enum {
    POWER_ON_RESTORE = 0,
    POWER_ON_ALWAYS_OFF = 1,
    POWER_ON_ALWAYS_ON = 2,
} power_on_behavior_t;

typedef struct {
    uint8_t id;
    const char *nvs_key;              /* Immutable key, 1..15 chars (e.g. "plug_1") */
    const char *nvs_pob_key;          /* Power-on behavior key, 1..15 chars (e.g. "plug_1_pob") */
    const char *nvs_led_bri_key;      /* LED brightness key, 1..15 chars (e.g. "plug_1_bri") */
    const char *rmaker_name;          /* Device name shown in RainMaker / Alexa */
    const char *rmaker_type;          /* e.g. ESP_RMAKER_DEVICE_SOCKET */
    gpio_num_t output_gpio;
    bool output_active_high;
    gpio_num_t switch_gpio;           /* GPIO_NUM_NC if no physical switch attached */
    bool switch_active_low;
    bool switch_pullup_en;
    bool reset_hold_enabled;          /* 3s Wi-Fi reset / 10s factory reset in momentary mode */
    bool default_state;               /* Initial power state when NVS is empty */
    power_on_behavior_t default_pob;  /* Initial power-on policy when NVS is empty */
    uint8_t default_led_bri_pct;      /* Initial LED brightness slider (0..100, step 10) */
} board_device_cfg_t;

const board_device_cfg_t *board_config_get_devices(size_t *out_count);
bool board_gpio_is_strapping(gpio_num_t gpio);
bool board_gpio_is_uart0(gpio_num_t gpio);
bool board_gpio_is_usb(gpio_num_t gpio);
void board_config_audit_pins(void);
