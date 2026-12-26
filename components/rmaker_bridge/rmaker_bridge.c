#include "rmaker_bridge.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include <esp_event.h>
#include <esp_log.h>
#include <esp_rmaker_core.h>
#include <esp_rmaker_mqtt.h>
#include <esp_rmaker_standard_types.h>
#include <esp_rmaker_standard_params.h>
#include <esp_rmaker_schedule.h>
#include <esp_rmaker_scenes.h>
#include <esp_rmaker_ota.h>
#include <esp_rmaker_connectivity.h>
#include <esp_rmaker_user_mapping.h>
#include <esp_rmaker_common_events.h>
#include <esp_rmaker_utils.h>
#include <esp_ota_ops.h>
#include "board_config.h"
#include "device_registry.h"
#include "health_diag.h"
#include "hw_driver.h"
#include "state_store.h"

static const char *TAG = "rmaker_bridge";

#define PARAM_POWER_ON_BEHAVIOR     "Power-On Behavior"
#define PARAM_LED_BRIGHTNESS        "LED Brightness"

static const char *s_pob_valid_strs[] = {
    "Restore Last State",
    "Always OFF",
    "Always ON",
};

static TaskHandle_t s_sync_task = NULL;
static SemaphoreHandle_t s_rmaker_api_mutex = NULL;
static volatile bool s_rmaker_started = false;
static volatile bool s_mqtt_connected = false;
static volatile bool s_user_paired = false;
static rmaker_pairing_cb_t s_pairing_cb = NULL;

static void emit_pairing_state(bool paired)
{
    s_user_paired = paired;
    if (s_pairing_cb) {
        s_pairing_cb(paired);
    }
}

static bool parse_pob_str(const char *str, power_on_behavior_t *out_pob)
{
    if (!str || !out_pob) {
        return false;
    }
    if (strcmp(str, s_pob_valid_strs[POWER_ON_RESTORE]) == 0) {
        *out_pob = POWER_ON_RESTORE;
        return true;
    }
    if (strcmp(str, s_pob_valid_strs[POWER_ON_ALWAYS_OFF]) == 0) {
        *out_pob = POWER_ON_ALWAYS_OFF;
        return true;
    }
    if (strcmp(str, s_pob_valid_strs[POWER_ON_ALWAYS_ON]) == 0) {
        *out_pob = POWER_ON_ALWAYS_ON;
        return true;
    }
    return false;
}

static esp_err_t rmaker_bulk_write_cb(const esp_rmaker_device_t *device,
                                      const esp_rmaker_param_write_req_t write_req[],
                                      uint8_t count, void *priv_data, esp_rmaker_write_ctx_t *ctx)
{
    (void)priv_data;
    uint8_t dev_id = 0;
    size_t dev_count = device_registry_count();
    const char *dev_name = esp_rmaker_device_get_name(device);
    for (size_t d = 0; d < dev_count; d++) {
        const board_device_cfg_t *cfg = device_registry_get_cfg((uint8_t)d);
        if (cfg && dev_name && strcmp(cfg->rmaker_name, dev_name) == 0) {
            dev_id = cfg->id;
            break;
        }
    }

    const char *src_str = ctx ? esp_rmaker_device_cb_src_to_str(ctx->src) : "Unknown";
    bool from_cloud = (ctx && ctx->src == ESP_RMAKER_REQ_SRC_CLOUD);
    bool from_schedule = (ctx && ctx->src == ESP_RMAKER_REQ_SRC_SCHEDULE);
    bool mqtt_online = esp_rmaker_is_mqtt_connected();
    /* Preserve dirty flag if write arrived offline (Local Ctrl / Schedule / Console) */
    bool mark_dirty = (!from_cloud && !mqtt_online);

    for (uint8_t i = 0; i < count; i++) {
        const esp_rmaker_param_t *param = write_req[i].param;
        esp_rmaker_param_val_t val = write_req[i].val;
        const char *param_name = esp_rmaker_param_get_name(param);
        if (!param_name) {
            continue;
        }

        if (strcmp(param_name, ESP_RMAKER_DEF_POWER_NAME) == 0 &&
            val.type == RMAKER_VAL_TYPE_BOOLEAN) {
            device_change_src_t reg_src = from_cloud ? DEVICE_SRC_CLOUD :
                                          (from_schedule ? DEVICE_SRC_SCHEDULE : DEVICE_SRC_LOCAL_CTRL);
            ESP_LOGI(TAG, "Write [%s] -> %s.%s = %s",
                     src_str ? src_str : "?", dev_name ? dev_name : "?",
                     param_name, val.val.b ? "true" : "false");

            (void)device_registry_set_state(dev_id, val.val.b, reg_src, mark_dirty);
            if (s_rmaker_api_mutex) {
                xSemaphoreTake(s_rmaker_api_mutex, portMAX_DELAY);
                (void)esp_rmaker_param_update(param, val);
                xSemaphoreGive(s_rmaker_api_mutex);
            }
        } else if (strcmp(param_name, PARAM_POWER_ON_BEHAVIOR) == 0 &&
                   val.type == RMAKER_VAL_TYPE_STRING && val.val.s) {
            power_on_behavior_t new_pob = POWER_ON_RESTORE;
            if (!parse_pob_str(val.val.s, &new_pob)) {
                ESP_LOGW(TAG, "Ignoring invalid %s value: '%s'", PARAM_POWER_ON_BEHAVIOR, val.val.s);
                continue;
            }
            ESP_LOGI(TAG, "Write [%s] -> %s.%s = '%s'",
                     src_str ? src_str : "?", dev_name ? dev_name : "?",
                     param_name, s_pob_valid_strs[new_pob]);
            (void)device_registry_set_pob(dev_id, new_pob, mark_dirty);
            if (s_rmaker_api_mutex) {
                xSemaphoreTake(s_rmaker_api_mutex, portMAX_DELAY);
                (void)esp_rmaker_param_update(param, val);
                xSemaphoreGive(s_rmaker_api_mutex);
            }
        } else if (strcmp(param_name, PARAM_LED_BRIGHTNESS) == 0 &&
                   val.type == RMAKER_VAL_TYPE_INTEGER) {
            uint8_t bri = hw_driver_led_snap_pct(val.val.i);
            uint32_t duty = hw_driver_led_pct_to_duty(bri);
            ESP_LOGI(TAG, "Write [%s] -> %s.%s = %u%% (duty=%lu/1023)",
                     src_str ? src_str : "?", dev_name ? dev_name : "?",
                     param_name, (unsigned)bri, (unsigned long)duty);
            (void)device_registry_set_led_bri(dev_id, bri, mark_dirty);
            if (s_rmaker_api_mutex) {
                xSemaphoreTake(s_rmaker_api_mutex, portMAX_DELAY);
                (void)esp_rmaker_param_update(param, esp_rmaker_int((int)bri));
                xSemaphoreGive(s_rmaker_api_mutex);
            }
        }
    }
    return ESP_OK;
}

static void rmaker_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == RMAKER_EVENT) {
        switch (id) {
            case RMAKER_EVENT_INIT_DONE:
                ESP_LOGI(TAG, "RainMaker Initialized.");
                break;
            case RMAKER_EVENT_CLAIM_STARTED:
                ESP_LOGI(TAG, "Self-Claiming Started (eFuse HMAC + ECDSA CSR)...");
                break;
            case RMAKER_EVENT_CLAIM_SUCCESSFUL:
                ESP_LOGI(TAG, "Self-Claiming Successful!");
                break;
            case RMAKER_EVENT_CLAIM_FAILED:
                ESP_LOGE(TAG, "Self-Claiming Failed! Check internet reachability & ESP_EFUSE_OPTIONAL_UNIQUE_ID.");
                break;
            case RMAKER_EVENT_LOCAL_CTRL_STARTED:
                ESP_LOGI(TAG, "Local Control (Sec1) Started: %s", data ? (const char *)data : "");
                rmaker_bridge_request_sync();
                break;
            case RMAKER_EVENT_LOCAL_CTRL_STOPPED:
                ESP_LOGW(TAG, "Local Control Stopped.");
                break;
            case RMAKER_EVENT_USER_NODE_MAPPING_DONE:
                ESP_LOGI(TAG, "User-Node Mapping DONE -> device linked to RainMaker account.");
                emit_pairing_state(true);
                break;
            case RMAKER_EVENT_USER_NODE_MAPPING_RESET:
                ESP_LOGW(TAG, "User-Node Mapping RESET -> device unlinked from RainMaker account.");
                emit_pairing_state(false);
                break;
            case RMAKER_EVENT_STARTED:
                ESP_LOGI(TAG, "RainMaker Agent Started.");
                s_rmaker_started = true;
                rmaker_bridge_request_sync();
                break;
            default:
                break;
        }
    } else if (base == RMAKER_COMMON_EVENT) {
        switch (id) {
            case RMAKER_MQTT_EVENT_CONNECTED: {
                const esp_partition_t *running = esp_ota_get_running_partition();
                esp_ota_img_states_t ota_state = ESP_OTA_IMG_UNDEFINED;
                if (running) {
                    (void)esp_ota_get_state_partition(running, &ota_state);
                }
                ESP_LOGI(TAG, "MQTT Connected to RainMaker Cloud (OTA state=%s).",
                         (ota_state == ESP_OTA_IMG_PENDING_VERIFY) ? "PENDING_VERIFY->VALIDATING" :
                         ((ota_state == ESP_OTA_IMG_VALID) ? "VALID" : "READY"));
                health_diag_log_heap("mqtt_connected_ota_ready");
                s_mqtt_connected = true;
                rmaker_bridge_request_sync();
                break;
            }
            case RMAKER_MQTT_EVENT_DISCONNECTED:
                ESP_LOGW(TAG, "MQTT Disconnected.");
                s_mqtt_connected = false;
                break;
            case RMAKER_EVENT_WIFI_RESET:
                ESP_LOGW(TAG, "Wi-Fi Reset Event -> flushing NVS state.");
                state_store_flush_sync();
                break;
            case RMAKER_EVENT_FACTORY_RESET:
                ESP_LOGW(TAG, "Factory Reset Event -> relays OFF, suspending NVS store & sending cloud unlink.");
                emit_pairing_state(false);
                for (size_t d = 0; d < device_registry_count(); d++) {
                    (void)device_registry_set_state((uint8_t)d, false, DEVICE_SRC_PHYSICAL, false);
                }
                state_store_suspend_for_factory_reset();
                break;
            case RMAKER_EVENT_REBOOT:
                ESP_LOGW(TAG, "Rebooting in %d s...", data ? (int)(*((uint8_t *)data)) : 0);
                state_store_flush_sync();
                break;
            default:
                break;
        }
    } else if (base == RMAKER_OTA_EVENT) {
        switch (id) {
            case RMAKER_OTA_EVENT_STARTING:
                ESP_LOGI(TAG, "OTA Starting...");
                break;
            case RMAKER_OTA_EVENT_IN_PROGRESS:
                ESP_LOGI(TAG, "OTA In Progress: %s", data ? (const char *)data : "");
                break;
            case RMAKER_OTA_EVENT_SUCCESSFUL:
                ESP_LOGI(TAG, "OTA Successful! Flushing NVS before reboot.");
                state_store_flush_sync();
                break;
            case RMAKER_OTA_EVENT_FAILED:
                ESP_LOGE(TAG, "OTA Failed: %s", data ? (const char *)data : "");
                break;
            case RMAKER_OTA_EVENT_REJECTED:
                ESP_LOGW(TAG, "OTA Rejected: %s", data ? (const char *)data : "");
                break;
            default:
                break;
        }
    }
}

static void cloud_sync_task(void *arg)
{
    (void)arg;
    device_sync_snapshot_t snaps[BOARD_MAX_DEVICES];

    for (;;) {
        (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        /* 20 ms coalescing window for rapid physical toggles */
        vTaskDelay(pdMS_TO_TICKS(20));

        size_t n = device_registry_snapshot(snaps, BOARD_MAX_DEVICES);
        bool any_dirty = false;
        bool reported_ok = false;

        if (s_rmaker_api_mutex) {
            xSemaphoreTake(s_rmaker_api_mutex, portMAX_DELAY);
        }
        for (size_t i = 0; i < n; i++) {
            if (snaps[i].dirty_power_cloud && snaps[i].power_param) {
                (void)esp_rmaker_param_update(snaps[i].power_param,
                                              esp_rmaker_bool(snaps[i].state));
                any_dirty = true;
            }
            if (snaps[i].dirty_pob_cloud && snaps[i].pob_param) {
                (void)esp_rmaker_param_update(snaps[i].pob_param,
                                              esp_rmaker_str(s_pob_valid_strs[snaps[i].pob]));
                any_dirty = true;
            }
            if (snaps[i].dirty_led_bri_cloud && snaps[i].led_bri_param) {
                (void)esp_rmaker_param_update(snaps[i].led_bri_param,
                                              esp_rmaker_int((int)snaps[i].led_bri_pct));
                any_dirty = true;
            }
        }

        if (any_dirty && s_rmaker_started && esp_rmaker_is_mqtt_connected()) {
            if (esp_rmaker_report_updated_params() == ESP_OK && esp_rmaker_is_mqtt_connected()) {
                reported_ok = true;
            }
        }
        if (s_rmaker_api_mutex) {
            xSemaphoreGive(s_rmaker_api_mutex);
        }

        if (reported_ok) {
            for (size_t i = 0; i < n; i++) {
                if (snaps[i].dirty_power_cloud || snaps[i].dirty_pob_cloud || snaps[i].dirty_led_bri_cloud) {
                    device_registry_clear_dirty_if_match(snaps[i].dev_id,
                                                         snaps[i].state,
                                                         snaps[i].pob,
                                                         snaps[i].led_bri_pct,
                                                         snaps[i].dirty_power_cloud,
                                                         snaps[i].dirty_pob_cloud,
                                                         snaps[i].dirty_led_bri_cloud);
                }
            }
            ESP_LOGI(TAG, "Cloud/local state synchronized.");
        }
    }
}

void rmaker_bridge_request_sync(void)
{
    if (s_sync_task) {
        xTaskNotifyGive(s_sync_task);
    }
}

void rmaker_bridge_register_pairing_cb(rmaker_pairing_cb_t cb)
{
    s_pairing_cb = cb;
}

bool rmaker_bridge_is_mqtt_connected(void)
{
    return s_mqtt_connected;
}

bool rmaker_bridge_is_user_paired(void)
{
    return s_user_paired;
}

static esp_rmaker_device_t *create_plug_device(const board_device_cfg_t *cfg,
                                               bool initial_power,
                                               power_on_behavior_t initial_pob,
                                               uint8_t initial_led_bri,
                                               esp_rmaker_param_t **out_power,
                                               esp_rmaker_param_t **out_pob,
                                               esp_rmaker_param_t **out_led_bri)
{
    esp_rmaker_device_t *dev = esp_rmaker_device_create(cfg->rmaker_name,
                                                        cfg->rmaker_type,
                                                        (void *)(uintptr_t)cfg->id);
    if (!dev) {
        return NULL;
    }

    (void)esp_rmaker_device_add_param(dev,
        esp_rmaker_name_param_create(ESP_RMAKER_DEF_NAME_PARAM, cfg->rmaker_name));

    esp_rmaker_param_t *power = esp_rmaker_power_param_create(ESP_RMAKER_DEF_POWER_NAME, initial_power);
    if (!power) {
        return NULL;
    }
    (void)esp_rmaker_device_add_param(dev, power);
    (void)esp_rmaker_device_assign_primary_param(dev, power);

    esp_rmaker_param_t *pob = esp_rmaker_param_create(PARAM_POWER_ON_BEHAVIOR,
                                                      ESP_RMAKER_PARAM_MODE,
                                                      esp_rmaker_str(s_pob_valid_strs[initial_pob]),
                                                      PROP_FLAG_READ | PROP_FLAG_WRITE);
    if (pob) {
        (void)esp_rmaker_param_add_valid_str_list(pob, s_pob_valid_strs, 3U);
        (void)esp_rmaker_param_add_ui_type(pob, ESP_RMAKER_UI_DROPDOWN);
        (void)esp_rmaker_device_add_param(dev, pob);
    }

    /* Custom NULL type keeps Alexa treating this strictly as a Smart Plug, NOT a dimmable light */
    esp_rmaker_param_t *bri = esp_rmaker_param_create(PARAM_LED_BRIGHTNESS,
                                                      NULL,
                                                      esp_rmaker_int((int)initial_led_bri),
                                                      PROP_FLAG_READ | PROP_FLAG_WRITE | PROP_FLAG_PERSIST);
    if (bri) {
        (void)esp_rmaker_param_add_bounds(bri, esp_rmaker_int(0), esp_rmaker_int(100), esp_rmaker_int(10));
        (void)esp_rmaker_param_add_ui_type(bri, ESP_RMAKER_UI_SLIDER);
        (void)esp_rmaker_device_add_param(dev, bri);
    }

    if (out_power) {
        *out_power = power;
    }
    if (out_pob) {
        *out_pob = pob;
    }
    if (out_led_bri) {
        *out_led_bri = bri;
    }
    return dev;
}

esp_err_t rmaker_bridge_init_and_start(void)
{
    ESP_ERROR_CHECK(esp_event_handler_register(RMAKER_EVENT, ESP_EVENT_ANY_ID, &rmaker_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(RMAKER_COMMON_EVENT, ESP_EVENT_ANY_ID, &rmaker_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(RMAKER_OTA_EVENT, ESP_EVENT_ANY_ID, &rmaker_event_handler, NULL));

    esp_rmaker_config_t rm_cfg = {
        .enable_time_sync = false, /* Non-blocking MQTT startup; schedule/OTA sync SNTP async */
        .local_only = false,
    };

    esp_rmaker_node_t *node = esp_rmaker_node_init(&rm_cfg, BOARD_NODE_NAME, BOARD_NODE_TYPE);
    if (!node) {
        ESP_LOGE(TAG, "esp_rmaker_node_init failed");
        return ESP_FAIL;
    }

    bool paired = (esp_rmaker_user_node_mapping_get_state() == ESP_RMAKER_USER_MAPPING_DONE);
    ESP_LOGI(TAG, "User-Node Mapping state: %s", paired ? "PAIRED" : "UNPAIRED");
    emit_pairing_state(paired);

    size_t count = device_registry_count();
    for (size_t i = 0; i < count; i++) {
        const board_device_cfg_t *cfg = device_registry_get_cfg((uint8_t)i);
        bool init_pwr = device_registry_get_state((uint8_t)i);
        power_on_behavior_t init_pob = device_registry_get_pob((uint8_t)i);
        uint8_t init_bri = device_registry_get_led_bri((uint8_t)i);

        esp_rmaker_param_t *pwr = NULL;
        esp_rmaker_param_t *pob = NULL;
        esp_rmaker_param_t *bri = NULL;
        esp_rmaker_device_t *dev = create_plug_device(cfg, init_pwr, init_pob, init_bri, &pwr, &pob, &bri);
        if (!dev) {
            ESP_LOGE(TAG, "Failed to create RainMaker device '%s'", cfg->rmaker_name);
            return ESP_ERR_NO_MEM;
        }
        ESP_ERROR_CHECK(esp_rmaker_device_add_bulk_cb(dev, rmaker_bulk_write_cb, NULL));
        ESP_ERROR_CHECK(esp_rmaker_node_add_device(node, dev));
        device_registry_bind_rmaker((uint8_t)i, dev, pwr, pob, bri);
        ESP_LOGI(TAG, "Device '%s' (%s) registered: Power=%s, %s='%s', %s=%u%% (duty=%lu/1023)",
                 cfg->rmaker_name, cfg->rmaker_type,
                 init_pwr ? "ON" : "OFF",
                 PARAM_POWER_ON_BEHAVIOR, s_pob_valid_strs[init_pob],
                 PARAM_LED_BRIGHTNESS, (unsigned)init_bri,
                 (unsigned long)hw_driver_led_pct_to_duty(init_bri));
    }

    ESP_ERROR_CHECK(esp_rmaker_ota_enable_default());
    /* Apply default timezone BEFORE enabling timezone service so initial config publishes it */
    char *cur_tz = esp_rmaker_time_get_timezone();
    if (!cur_tz) {
        (void)esp_rmaker_time_set_timezone(BOARD_DEFAULT_TIMEZONE);
        ESP_LOGI(TAG, "Default timezone set to '%s'", BOARD_DEFAULT_TIMEZONE);
    } else {
        ESP_LOGI(TAG, "Using persisted timezone '%s'", cur_tz);
        free(cur_tz);
    }
    ESP_ERROR_CHECK(esp_rmaker_timezone_service_enable());
    ESP_ERROR_CHECK(esp_rmaker_schedule_enable());
    ESP_ERROR_CHECK(esp_rmaker_scenes_enable());
    ESP_ERROR_CHECK(esp_rmaker_connectivity_enable());

    esp_rmaker_system_serv_config_t sys_cfg = {
        .flags = SYSTEM_SERV_FLAGS_ALL,
        .reboot_seconds = 2,
        .reset_seconds = 2,
        .reset_reboot_seconds = 3,
    };
    ESP_ERROR_CHECK(esp_rmaker_system_service_enable(&sys_cfg));
    ESP_LOGI(TAG, "Services enabled: Schedules, Scenes, LocalCtrl(Sec1), OTA, Timezone, Connectivity, System");

    s_rmaker_api_mutex = xSemaphoreCreateMutex();
    if (!s_rmaker_api_mutex) {
        ESP_LOGE(TAG, "Failed to create rmaker api mutex");
        return ESP_ERR_NO_MEM;
    }

    if (xTaskCreate(cloud_sync_task, "rmaker_sync", 4096, NULL, 4, &s_sync_task) != pdPASS) {
        ESP_LOGE(TAG, "Failed to create rmaker_sync task");
        return ESP_ERR_NO_MEM;
    }

    device_registry_register_sync_cb(rmaker_bridge_request_sync);

    esp_err_t err = esp_rmaker_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_rmaker_start failed: %s", esp_err_to_name(err));
        return err;
    }

    return ESP_OK;
}
