#include "board_config.h"

#include <string.h>
#include <esp_log.h>
#include <esp_rmaker_standard_types.h>

static const char *TAG = "board_config";

/* false = Momentary Push Button (default), true = SPST Wall Rocker Switch */
const bool USE_SPST_SWITCH = false;

/*
 * Declarative hardware channel table for Seeed Studio XIAO ESP32C3.
 *   D1 (GPIO3)  -> Relay output, active-low (High-Z at reset, zero glitch, LOW=ON, HIGH=OFF, CAP_3)
 *   D2 (GPIO4)  -> UNUSED (never initialized or driven)
 *   D3 (GPIO5)  -> UNUSED (never initialized or driven)
 *   D4 (GPIO6)  -> UNUSED (never initialized or driven)
 *   D5 (GPIO7)  -> Unused / spare
 *   D7 (GPIO20) -> External status LED via 330 ohm resistor (U0RXD detached, LEDC 5 kHz, CAP_2)
 *   D10 (GPIO10)-> External push button / SPST switch to GND (toggle + 3s/10s reset)
 *   D9 (GPIO9)  -> Onboard BOOT button (dedicated 3s Wi-Fi reset / 10s Factory Reset + unlink)
 */
static const board_device_cfg_t s_board_devices[] = {
    {
        .id = 0,
        .nvs_key = "plug_1",
        .nvs_pob_key = "plug_1_pob",
        .nvs_led_bri_key = "plug_1_bri",
        .rmaker_name = BOARD_NODE_NAME,
        .rmaker_type = ESP_RMAKER_DEVICE_SOCKET,
        .output_gpio = GPIO_NUM_3,             /* XIAO D1 */
        .output_active_high = RELAY_ACTIVE_HIGH,
        .switch_gpio = GPIO_NUM_10,            /* XIAO D10 */
        .switch_active_low = true,
        .switch_pullup_en = true,
        .reset_hold_enabled = true,
        .default_state = false,
        .default_pob = POWER_ON_RESTORE,
        .default_led_bri_pct = BOARD_LED_BRIGHTNESS_DEFAULT_PCT,
    },
};

_Static_assert((sizeof(s_board_devices) / sizeof(s_board_devices[0])) <= BOARD_MAX_DEVICES,
               "Configured devices exceed BOARD_MAX_DEVICES");
_Static_assert((sizeof(s_board_devices) / sizeof(s_board_devices[0])) > 0,
               "At least one device must be configured");

bool board_gpio_is_strapping(gpio_num_t gpio)
{
    /* ESP32-C3 strapping pins: GPIO2 (D0), GPIO8 (D8), GPIO9 (D9/BOOT) */
    return (gpio == GPIO_NUM_2 || gpio == GPIO_NUM_8 || gpio == GPIO_NUM_9);
}

bool board_gpio_is_uart0(gpio_num_t gpio)
{
    /* ESP32-C3 UART0 pins: GPIO20 (D7/RX), GPIO21 (D6/TX boot ROM chatter) */
    return (gpio == GPIO_NUM_20 || gpio == GPIO_NUM_21);
}

bool board_gpio_is_usb(gpio_num_t gpio)
{
    /* ESP32-C3 native USB Serial/JTAG: GPIO18 (D-), GPIO19 (D+) */
    return (gpio == GPIO_NUM_18 || gpio == GPIO_NUM_19);
}

const board_device_cfg_t *board_config_get_devices(size_t *out_count)
{
    if (out_count) {
        *out_count = sizeof(s_board_devices) / sizeof(s_board_devices[0]);
    }
    return s_board_devices;
}

static void audit_single_pin(const char *role, uint8_t ch, gpio_num_t gpio)
{
    if (gpio == GPIO_NUM_NC) {
        return;
    }
    if (board_gpio_is_strapping(gpio)) {
        ESP_LOGW(TAG, "[STRAPPING HAZARD] ch%u %s on ESP32-C3 strapping GPIO %d!",
                 (unsigned)ch, role, (int)gpio);
    }
    if (board_gpio_is_uart0(gpio)) {
        ESP_LOGW(TAG, "[UART0 HAZARD] ch%u %s on UART0 GPIO %d (boot chatter/RX conflict)!",
                 (unsigned)ch, role, (int)gpio);
    }
    if (board_gpio_is_usb(gpio)) {
        ESP_LOGE(TAG, "[USB HAZARD] ch%u %s on native USB Serial/JTAG GPIO %d!",
                 (unsigned)ch, role, (int)gpio);
    }
}

void board_config_audit_pins(void)
{
    size_t count = 0;
    const board_device_cfg_t *devs = board_config_get_devices(&count);
    ESP_LOGI(TAG, "Board: XIAO ESP32C3 | Mode: %s | Channels: %u | Relay: %s | LED: GPIO %d | ResetBtn: GPIO %d",
             USE_SPST_SWITCH ? "SPST_ROCKER" : "PUSH_BUTTON",
             (unsigned)count,
             RELAY_ACTIVE_HIGH ? "ACTIVE_HIGH" : "ACTIVE_LOW",
             (int)BOARD_LED_GPIO,
             (int)BOARD_DEDICATED_RESET_GPIO);

    if (BOARD_LED_GPIO != GPIO_NUM_NC) {
        if (!GPIO_IS_VALID_OUTPUT_GPIO(BOARD_LED_GPIO)) {
            ESP_LOGE(TAG, "[CONFIG ERROR] BOARD_LED_GPIO %d cannot drive output", (int)BOARD_LED_GPIO);
        }
#if defined(CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG) && !defined(CONFIG_ESP_CONSOLE_UART_DEFAULT)
        if (BOARD_LED_GPIO == GPIO_NUM_20) {
            ESP_LOGI(TAG, "Status LED intentionally uses D7/GPIO 20 (U0RXD unused under USB Serial/JTAG console)");
        } else {
            audit_single_pin("status_led", 0, BOARD_LED_GPIO);
        }
#else
        audit_single_pin("status_led", 0, BOARD_LED_GPIO);
#endif
    }

    for (size_t i = 0; i < count; i++) {
        const board_device_cfg_t *d = &devs[i];
        if (d->id != i) {
            ESP_LOGE(TAG, "[CONFIG ERROR] Channel index %u has mismatched id=%u",
                     (unsigned)i, (unsigned)d->id);
        }
        if (!d->nvs_key || d->nvs_key[0] == '\0' || strlen(d->nvs_key) > 15U) {
            ESP_LOGE(TAG, "[CONFIG ERROR] Channel %u has invalid nvs_key", (unsigned)i);
        }
        if (!d->nvs_pob_key || d->nvs_pob_key[0] == '\0' || strlen(d->nvs_pob_key) > 15U) {
            ESP_LOGE(TAG, "[CONFIG ERROR] Channel %u has invalid nvs_pob_key", (unsigned)i);
        }
        if (!d->nvs_led_bri_key || d->nvs_led_bri_key[0] == '\0' || strlen(d->nvs_led_bri_key) > 15U) {
            ESP_LOGE(TAG, "[CONFIG ERROR] Channel %u has invalid nvs_led_bri_key", (unsigned)i);
        }
        if (d->nvs_key && d->nvs_pob_key && strcmp(d->nvs_key, d->nvs_pob_key) == 0) {
            ESP_LOGE(TAG, "[CONFIG ERROR] Channel %u nvs_key collides with nvs_pob_key", (unsigned)i);
        }
        if (d->nvs_led_bri_key &&
            ((d->nvs_key && strcmp(d->nvs_led_bri_key, d->nvs_key) == 0) ||
             (d->nvs_pob_key && strcmp(d->nvs_led_bri_key, d->nvs_pob_key) == 0))) {
            ESP_LOGE(TAG, "[CONFIG ERROR] Channel %u nvs_led_bri_key collides with existing key", (unsigned)i);
        }
        if (!GPIO_IS_VALID_OUTPUT_GPIO(d->output_gpio)) {
            ESP_LOGE(TAG, "[CONFIG ERROR] Channel %u output GPIO %d invalid",
                     (unsigned)i, (int)d->output_gpio);
        }
        audit_single_pin("relay", d->id, d->output_gpio);
        audit_single_pin("switch", d->id, d->switch_gpio);

        if (BOARD_LED_GPIO != GPIO_NUM_NC &&
            (d->output_gpio == BOARD_LED_GPIO || d->switch_gpio == BOARD_LED_GPIO)) {
            ESP_LOGE(TAG, "[CONFIG ERROR] Channel %u collides with BOARD_LED_GPIO %d",
                     (unsigned)i, (int)BOARD_LED_GPIO);
        }
        for (size_t j = i + 1; j < count; j++) {
            if (devs[j].output_gpio == d->output_gpio) {
                ESP_LOGE(TAG, "[CONFIG ERROR] Duplicate output GPIO %d", (int)d->output_gpio);
            }
            if (d->switch_gpio != GPIO_NUM_NC && devs[j].switch_gpio == d->switch_gpio) {
                ESP_LOGE(TAG, "[CONFIG ERROR] Duplicate switch GPIO %d", (int)d->switch_gpio);
            }
            if (d->nvs_key && devs[j].nvs_key && strcmp(d->nvs_key, devs[j].nvs_key) == 0) {
                ESP_LOGE(TAG, "[CONFIG ERROR] Duplicate nvs_key '%s'", d->nvs_key);
            }
            if (d->nvs_pob_key && devs[j].nvs_pob_key && strcmp(d->nvs_pob_key, devs[j].nvs_pob_key) == 0) {
                ESP_LOGE(TAG, "[CONFIG ERROR] Duplicate nvs_pob_key '%s'", d->nvs_pob_key);
            }
            if (d->nvs_led_bri_key && devs[j].nvs_led_bri_key && strcmp(d->nvs_led_bri_key, devs[j].nvs_led_bri_key) == 0) {
                ESP_LOGE(TAG, "[CONFIG ERROR] Duplicate nvs_led_bri_key '%s'", d->nvs_led_bri_key);
            }
            if (d->rmaker_name && devs[j].rmaker_name && strcmp(d->rmaker_name, devs[j].rmaker_name) == 0) {
                ESP_LOGE(TAG, "[CONFIG ERROR] Duplicate rmaker_name '%s'", d->rmaker_name);
            }
        }
    }
}
