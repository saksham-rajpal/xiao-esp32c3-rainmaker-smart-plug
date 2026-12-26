#include "device_registry.h"

#include <string.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <esp_log.h>
#include "hw_driver.h"
#include "state_store.h"

static const char *TAG = "device_reg";

typedef struct {
    const board_device_cfg_t *cfg;
    bool state;
    power_on_behavior_t pob;
    uint8_t led_bri_pct;
    bool dirty_power_cloud;
    bool dirty_pob_cloud;
    bool dirty_led_bri_cloud;
    esp_rmaker_device_t *rmaker_dev;
    esp_rmaker_param_t *power_param;
    esp_rmaker_param_t *pob_param;
    esp_rmaker_param_t *led_bri_param;
} device_runtime_t;

static device_runtime_t s_runtime[BOARD_MAX_DEVICES];
static size_t s_count = 0;
static SemaphoreHandle_t s_reg_mutex = NULL;
static device_cloud_sync_cb_t s_sync_cb = NULL;
static device_relay_ui_cb_t s_relay_ui_cb = NULL;

const char *device_src_to_str(device_change_src_t src)
{
    switch (src) {
        case DEVICE_SRC_BOOT_RESTORE: return "BootRestore";
        case DEVICE_SRC_PHYSICAL:     return "Physical";
        case DEVICE_SRC_CLOUD:        return "Cloud";
        case DEVICE_SRC_LOCAL_CTRL:   return "LocalCtrl";
        case DEVICE_SRC_SCHEDULE:     return "Schedule";
        default:                      return "Unknown";
    }
}

const char *device_pob_to_str(power_on_behavior_t pob)
{
    switch (pob) {
        case POWER_ON_ALWAYS_OFF: return "Always OFF";
        case POWER_ON_ALWAYS_ON:  return "Always ON";
        case POWER_ON_RESTORE:
        default:                  return "Restore Last State";
    }
}

esp_err_t device_registry_init(const board_device_cfg_t *cfgs, size_t count)
{
    if (!cfgs || count == 0 || count > BOARD_MAX_DEVICES) {
        return ESP_ERR_INVALID_ARG;
    }

    for (size_t i = 0; i < count; i++) {
        if (cfgs[i].id != i || !cfgs[i].nvs_key || cfgs[i].nvs_key[0] == '\0' ||
            strlen(cfgs[i].nvs_key) > 15U || !cfgs[i].nvs_pob_key ||
            cfgs[i].nvs_pob_key[0] == '\0' || strlen(cfgs[i].nvs_pob_key) > 15U ||
            !cfgs[i].nvs_led_bri_key || cfgs[i].nvs_led_bri_key[0] == '\0' ||
            strlen(cfgs[i].nvs_led_bri_key) > 15U ||
            strcmp(cfgs[i].nvs_key, cfgs[i].nvs_pob_key) == 0 ||
            strcmp(cfgs[i].nvs_key, cfgs[i].nvs_led_bri_key) == 0 ||
            strcmp(cfgs[i].nvs_pob_key, cfgs[i].nvs_led_bri_key) == 0 ||
            !cfgs[i].rmaker_name || !cfgs[i].rmaker_type ||
            !GPIO_IS_VALID_OUTPUT_GPIO(cfgs[i].output_gpio)) {
            ESP_LOGE(TAG, "Invalid board config at index %u", (unsigned)i);
            return ESP_ERR_INVALID_ARG;
        }
    }

    s_reg_mutex = xSemaphoreCreateMutex();
    if (!s_reg_mutex) {
        return ESP_ERR_NO_MEM;
    }

    bool restored_states[BOARD_MAX_DEVICES] = {false};
    power_on_behavior_t restored_pobs[BOARD_MAX_DEVICES] = {POWER_ON_RESTORE};
    uint8_t restored_bris[BOARD_MAX_DEVICES] = {BOARD_LED_BRIGHTNESS_DEFAULT_PCT};
    esp_err_t err = state_store_init(cfgs, count, restored_states, restored_pobs, restored_bris);
    if (err != ESP_OK) {
        return err;
    }

    err = hw_driver_init(cfgs, count, restored_states);
    if (err != ESP_OK) {
        return err;
    }

    /* Seed status LED gamma brightness before hw_driver_led_init() logs & starts PWM */
    hw_driver_led_set_brightness_pct(restored_bris[0]);

    s_count = count;
    for (size_t i = 0; i < count; i++) {
        s_runtime[i].cfg = &cfgs[i];
        s_runtime[i].state = restored_states[i];
        s_runtime[i].pob = restored_pobs[i];
        s_runtime[i].led_bri_pct = restored_bris[i];
        s_runtime[i].dirty_power_cloud = false;
        s_runtime[i].dirty_pob_cloud = false;
        s_runtime[i].dirty_led_bri_cloud = false;
        s_runtime[i].rmaker_dev = NULL;
        s_runtime[i].power_param = NULL;
        s_runtime[i].pob_param = NULL;
        s_runtime[i].led_bri_param = NULL;
    }

    ESP_LOGI(TAG, "Device registry ready (%u device(s))", (unsigned)s_count);
    return ESP_OK;
}

void device_registry_register_sync_cb(device_cloud_sync_cb_t cb)
{
    if (!s_reg_mutex) {
        s_sync_cb = cb;
        return;
    }
    xSemaphoreTake(s_reg_mutex, portMAX_DELAY);
    s_sync_cb = cb;
    xSemaphoreGive(s_reg_mutex);
}

void device_registry_register_relay_ui_cb(device_relay_ui_cb_t cb)
{
    if (!s_reg_mutex) {
        s_relay_ui_cb = cb;
        return;
    }
    xSemaphoreTake(s_reg_mutex, portMAX_DELAY);
    s_relay_ui_cb = cb;
    xSemaphoreGive(s_reg_mutex);
}

esp_err_t device_registry_set_state(uint8_t dev_id, bool new_state,
                                    device_change_src_t src, bool mark_dirty_cloud)
{
    if (dev_id >= s_count || !s_reg_mutex) {
        return ESP_ERR_INVALID_ARG;
    }

    device_cloud_sync_cb_t sync_cb = NULL;
    device_relay_ui_cb_t ui_cb = NULL;
    bool notify_cloud = false;

    xSemaphoreTake(s_reg_mutex, portMAX_DELAY);
    bool changed = (s_runtime[dev_id].state != new_state);
    s_runtime[dev_id].state = new_state;

    /* Hold s_reg_mutex across fast RAM-only hw_driver + state_store timer calls so
     * concurrent updates cannot invert RAM vs GPIO vs NVS order on single-core preemption. */
    (void)hw_driver_set(dev_id, new_state);
    if (changed) {
        state_store_notify_state(dev_id, new_state);
    }

    if (mark_dirty_cloud) {
        s_runtime[dev_id].dirty_power_cloud = true;
        notify_cloud = true;
        sync_cb = s_sync_cb;
    } else if (src == DEVICE_SRC_CLOUD) {
        s_runtime[dev_id].dirty_power_cloud = false;
    }
    ui_cb = s_relay_ui_cb;
    xSemaphoreGive(s_reg_mutex);

    if (ui_cb) {
        ui_cb(dev_id, new_state);
    }
    if (notify_cloud && sync_cb) {
        sync_cb();
    }
    return ESP_OK;
}

esp_err_t device_registry_toggle(uint8_t dev_id, bool *out_new_state)
{
    if (dev_id >= s_count || !s_reg_mutex) {
        return ESP_ERR_INVALID_ARG;
    }

    device_cloud_sync_cb_t sync_cb = NULL;
    device_relay_ui_cb_t ui_cb = NULL;
    bool new_state = false;

    xSemaphoreTake(s_reg_mutex, portMAX_DELAY);
    new_state = !s_runtime[dev_id].state;
    s_runtime[dev_id].state = new_state;
    (void)hw_driver_set(dev_id, new_state);
    state_store_notify_state(dev_id, new_state);
    s_runtime[dev_id].dirty_power_cloud = true;
    sync_cb = s_sync_cb;
    ui_cb = s_relay_ui_cb;
    xSemaphoreGive(s_reg_mutex);

    if (ui_cb) {
        ui_cb(dev_id, new_state);
    }
    if (out_new_state) {
        *out_new_state = new_state;
    }
    if (sync_cb) {
        sync_cb();
    }
    return ESP_OK;
}

esp_err_t device_registry_set_pob(uint8_t dev_id, power_on_behavior_t new_pob,
                                  bool mark_dirty_cloud)
{
    if (dev_id >= s_count || !s_reg_mutex || new_pob > POWER_ON_ALWAYS_ON) {
        return ESP_ERR_INVALID_ARG;
    }

    device_cloud_sync_cb_t sync_cb = NULL;
    bool changed = false;

    xSemaphoreTake(s_reg_mutex, portMAX_DELAY);
    changed = (s_runtime[dev_id].pob != new_pob);
    s_runtime[dev_id].pob = new_pob;
    if (changed) {
        state_store_notify_pob(dev_id, new_pob);
    }
    if (mark_dirty_cloud) {
        s_runtime[dev_id].dirty_pob_cloud = true;
        sync_cb = s_sync_cb;
    } else {
        s_runtime[dev_id].dirty_pob_cloud = false;
    }
    xSemaphoreGive(s_reg_mutex);

    if (sync_cb) {
        sync_cb();
    }
    return ESP_OK;
}

power_on_behavior_t device_registry_get_pob(uint8_t dev_id)
{
    if (dev_id >= s_count || !s_reg_mutex) {
        return POWER_ON_RESTORE;
    }
    xSemaphoreTake(s_reg_mutex, portMAX_DELAY);
    power_on_behavior_t pob = s_runtime[dev_id].pob;
    xSemaphoreGive(s_reg_mutex);
    return pob;
}

esp_err_t device_registry_set_led_bri(uint8_t dev_id, uint8_t pct,
                                      bool mark_dirty_cloud)
{
    if (dev_id >= s_count || !s_reg_mutex) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t snapped = hw_driver_led_snap_pct((int)pct);
    device_cloud_sync_cb_t sync_cb = NULL;
    bool changed = false;

    xSemaphoreTake(s_reg_mutex, portMAX_DELAY);
    changed = (s_runtime[dev_id].led_bri_pct != snapped);
    s_runtime[dev_id].led_bri_pct = snapped;
    if (dev_id == 0U) {
        hw_driver_led_set_brightness_pct(snapped);
    }
    if (changed) {
        state_store_notify_led_bri(dev_id, snapped);
    }
    if (mark_dirty_cloud) {
        s_runtime[dev_id].dirty_led_bri_cloud = true;
        sync_cb = s_sync_cb;
    } else {
        s_runtime[dev_id].dirty_led_bri_cloud = false;
    }
    xSemaphoreGive(s_reg_mutex);

    if (sync_cb) {
        sync_cb();
    }
    return ESP_OK;
}

uint8_t device_registry_get_led_bri(uint8_t dev_id)
{
    if (dev_id >= s_count || !s_reg_mutex) {
        return BOARD_LED_BRIGHTNESS_DEFAULT_PCT;
    }
    xSemaphoreTake(s_reg_mutex, portMAX_DELAY);
    uint8_t pct = s_runtime[dev_id].led_bri_pct;
    xSemaphoreGive(s_reg_mutex);
    return pct;
}

bool device_registry_get_state(uint8_t dev_id)
{
    if (dev_id >= s_count || !s_reg_mutex) {
        return false;
    }
    xSemaphoreTake(s_reg_mutex, portMAX_DELAY);
    bool val = s_runtime[dev_id].state;
    xSemaphoreGive(s_reg_mutex);
    return val;
}

size_t device_registry_count(void)
{
    return s_count;
}

const board_device_cfg_t *device_registry_get_cfg(uint8_t dev_id)
{
    if (dev_id >= s_count) {
        return NULL;
    }
    return s_runtime[dev_id].cfg;
}

void device_registry_bind_rmaker(uint8_t dev_id, esp_rmaker_device_t *dev,
                                 esp_rmaker_param_t *power_param,
                                 esp_rmaker_param_t *pob_param,
                                 esp_rmaker_param_t *led_bri_param)
{
    if (dev_id >= s_count || !s_reg_mutex) {
        return;
    }
    xSemaphoreTake(s_reg_mutex, portMAX_DELAY);
    s_runtime[dev_id].rmaker_dev = dev;
    s_runtime[dev_id].power_param = power_param;
    s_runtime[dev_id].pob_param = pob_param;
    s_runtime[dev_id].led_bri_param = led_bri_param;
    xSemaphoreGive(s_reg_mutex);
}

size_t device_registry_snapshot(device_sync_snapshot_t *out_items, size_t max_items)
{
    if (!out_items || max_items == 0 || !s_reg_mutex) {
        return 0;
    }
    size_t n = (s_count < max_items) ? s_count : max_items;
    xSemaphoreTake(s_reg_mutex, portMAX_DELAY);
    for (size_t i = 0; i < n; i++) {
        out_items[i].dev_id = (uint8_t)i;
        out_items[i].state = s_runtime[i].state;
        out_items[i].pob = s_runtime[i].pob;
        out_items[i].led_bri_pct = s_runtime[i].led_bri_pct;
        out_items[i].dirty_power_cloud = s_runtime[i].dirty_power_cloud;
        out_items[i].dirty_pob_cloud = s_runtime[i].dirty_pob_cloud;
        out_items[i].dirty_led_bri_cloud = s_runtime[i].dirty_led_bri_cloud;
        out_items[i].rmaker_dev = s_runtime[i].rmaker_dev;
        out_items[i].power_param = s_runtime[i].power_param;
        out_items[i].pob_param = s_runtime[i].pob_param;
        out_items[i].led_bri_param = s_runtime[i].led_bri_param;
    }
    xSemaphoreGive(s_reg_mutex);
    return n;
}

void device_registry_clear_dirty_if_match(uint8_t dev_id, bool synced_state,
                                          power_on_behavior_t synced_pob,
                                          uint8_t synced_led_bri,
                                          bool clear_power, bool clear_pob,
                                          bool clear_led_bri)
{
    if (dev_id >= s_count || !s_reg_mutex) {
        return;
    }
    xSemaphoreTake(s_reg_mutex, portMAX_DELAY);
    if (clear_power && s_runtime[dev_id].state == synced_state) {
        s_runtime[dev_id].dirty_power_cloud = false;
    }
    if (clear_pob && s_runtime[dev_id].pob == synced_pob) {
        s_runtime[dev_id].dirty_pob_cloud = false;
    }
    if (clear_led_bri && s_runtime[dev_id].led_bri_pct == synced_led_bri) {
        s_runtime[dev_id].dirty_led_bri_cloud = false;
    }
    xSemaphoreGive(s_reg_mutex);
}
