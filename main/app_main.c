#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <esp_err.h>
#include <esp_log.h>
#include <nvs_flash.h>

#include "board_config.h"
#include "device_registry.h"
#include "health_diag.h"
#include "hw_driver.h"
#include "network_manager.h"
#include "rmaker_bridge.h"
#include "switch_engine.h"

static const char *TAG = "app_main";

static SemaphoreHandle_t s_ui_mutex = NULL;
static switch_feedback_t s_ui_reset_fb = SWITCH_FEEDBACK_NONE;
static net_led_state_t s_ui_net_state = NET_LED_STATE_IDLE;
static bool s_ui_pairing_known = false;
static bool s_ui_user_paired = false;
static bool s_ui_relay_on = false;

static void refresh_status_led_locked(void)
{
    if (s_ui_reset_fb == SWITCH_FEEDBACK_FACTORY_RESET) {
        hw_driver_led_set_mode(LED_MODE_RESET_FACTORY_HOLD);
    } else if (s_ui_reset_fb == SWITCH_FEEDBACK_WIFI_RESET) {
        hw_driver_led_set_mode(LED_MODE_RESET_WIFI_HOLD);
    } else if (s_ui_net_state == NET_LED_STATE_PROV_BLE ||
               (s_ui_pairing_known && !s_ui_user_paired)) {
        hw_driver_led_set_mode(LED_MODE_UNPAIRED_BLE);
    } else if (s_ui_net_state == NET_LED_STATE_CONNECTING ||
               s_ui_net_state == NET_LED_STATE_DISCONNECTED) {
        hw_driver_led_set_mode(LED_MODE_WIFI_DISCONNECTED);
    } else {
        hw_driver_led_set_mode(s_ui_relay_on ? LED_MODE_RELAY_ON : LED_MODE_RELAY_OFF);
    }
}

static void on_pairing_state(bool is_paired)
{
    if (s_ui_mutex) {
        xSemaphoreTake(s_ui_mutex, portMAX_DELAY);
    }
    s_ui_user_paired = is_paired;
    s_ui_pairing_known = true;
    refresh_status_led_locked();
    if (s_ui_mutex) {
        xSemaphoreGive(s_ui_mutex);
    }
}

static void on_relay_ui_change(uint8_t dev_id, bool is_on)
{
    if (dev_id == 0U) {
        if (s_ui_mutex) {
            xSemaphoreTake(s_ui_mutex, portMAX_DELAY);
        }
        s_ui_relay_on = is_on;
        refresh_status_led_locked();
        if (s_ui_mutex) {
            xSemaphoreGive(s_ui_mutex);
        }
    }
}

static void on_switch_feedback(switch_feedback_t fb)
{
    if (s_ui_mutex) {
        xSemaphoreTake(s_ui_mutex, portMAX_DELAY);
    }
    s_ui_reset_fb = fb;
    refresh_status_led_locked();
    if (s_ui_mutex) {
        xSemaphoreGive(s_ui_mutex);
    }
}

static void on_network_state(net_led_state_t st)
{
    if (s_ui_mutex) {
        xSemaphoreTake(s_ui_mutex, portMAX_DELAY);
    }
    s_ui_net_state = st;
    refresh_status_led_locked();
    if (s_ui_mutex) {
        xSemaphoreGive(s_ui_mutex);
    }
}

static void init_nvs_with_recovery(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS partition invalid (%s); erasing and reinitializing...",
                 esp_err_to_name(err));
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

void app_main(void)
{
    /* 1. Startup hardware, reset reason, OTA state & eFuse self-claim diagnostics */
    health_diag_log_boot_banner();
    board_config_audit_pins();

    /* 2. Initialize NVS with auto-recovery on blank/corrupted flash */
    init_nvs_with_recovery();

    /* 3. Restore Power-On Behavior + last state & drive relay GPIO BEFORE Wi-Fi/BLE starts */
    size_t dev_count = 0;
    const board_device_cfg_t *devs = board_config_get_devices(&dev_count);
    ESP_ERROR_CHECK(device_registry_init(devs, dev_count));

    /* 4. Start LEDC non-blocking indicator LED & bind mutex-serialized UI priority arbiter */
    ESP_ERROR_CHECK(hw_driver_led_init());
    s_ui_mutex = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(s_ui_mutex ? ESP_OK : ESP_ERR_NO_MEM);
    xSemaphoreTake(s_ui_mutex, portMAX_DELAY);
    s_ui_relay_on = device_registry_get_state(0);
    refresh_status_led_locked();
    xSemaphoreGive(s_ui_mutex);
    device_registry_register_relay_ui_cb(on_relay_ui_change);
    switch_engine_register_feedback_cb(on_switch_feedback);
    network_manager_register_state_cb(on_network_state);

    /* 5. Start physical push-button engine immediately for <2 ms local control */
    ESP_ERROR_CHECK(switch_engine_init());

    /* 6. Start USB-aware non-blocking serial CLI ('diag', 'set-param', etc.) */
    health_diag_start_usj_console();

    /* 7. Initialize Wi-Fi/netif BEFORE esp_rmaker_node_init() */
    ESP_ERROR_CHECK(network_manager_init());

    /* 8. Initialize RainMaker Classic Smart-Plug node, services & agent */
    rmaker_bridge_register_pairing_cb(on_pairing_state);
    ESP_ERROR_CHECK(rmaker_bridge_init_and_start());

    /* 9. Start BLE Sec2 provisioning (if unprovisioned) or Wi-Fi STA (freeing BLE RAM) */
    ESP_ERROR_CHECK(network_manager_start());

    /* 10. Start TWDT + die temperature + periodic heap/stack telemetry monitor */
    ESP_ERROR_CHECK(health_diag_start_monitor());

    health_diag_log_heap("startup_complete");
    ESP_LOGI(TAG, "Smart Plug C3 boot complete.");
}
