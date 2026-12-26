#include "state_store.h"

#include <string.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <nvs.h>
#include <nvs_flash.h>

static const char *TAG = "state_store";

#define STATE_NVS_NAMESPACE      "sm_state"
#define STATE_SCHEMA_KEY         "_ver"
#define STATE_SCHEMA_VERSION     ((uint8_t)1U)
#define STATE_COMMIT_DEBOUNCE_US ((uint64_t)BOARD_NVS_COMMIT_DEBOUNCE_MS * 1000ULL)

static const board_device_cfg_t *s_devices = NULL;
static size_t s_count = 0;

/* O(1) static state tracking arrays (zero heap allocation in hot path) */
static bool s_pending_state[BOARD_MAX_DEVICES];
static bool s_persisted_state[BOARD_MAX_DEVICES];
static uint8_t s_pending_pob[BOARD_MAX_DEVICES];
static uint8_t s_persisted_pob[BOARD_MAX_DEVICES];
static uint8_t s_pending_led_bri[BOARD_MAX_DEVICES];
static uint8_t s_persisted_led_bri[BOARD_MAX_DEVICES];
static bool s_suspended = false;
static bool s_initialized = false;

static SemaphoreHandle_t s_ram_mutex = NULL;
static SemaphoreHandle_t s_flash_io_mutex = NULL;
static TaskHandle_t s_persist_task = NULL;
static esp_timer_handle_t s_commit_timer = NULL;

static const char *pob_to_str(power_on_behavior_t pob)
{
    switch (pob) {
        case POWER_ON_ALWAYS_OFF: return "Always OFF";
        case POWER_ON_ALWAYS_ON:  return "Always ON";
        case POWER_ON_RESTORE:
        default:                  return "Restore Last State";
    }
}

static uint8_t snap_led_bri(uint8_t raw)
{
    if (raw > 100U) {
        return 100U;
    }
    return (uint8_t)(((raw + 5U) / 10U) * 10U);
}

static bool has_dirty_locked(void)
{
    for (size_t i = 0; i < s_count; i++) {
        if (s_pending_state[i] != s_persisted_state[i] ||
            s_pending_pob[i] != s_persisted_pob[i] ||
            s_pending_led_bri[i] != s_persisted_led_bri[i]) {
            return true;
        }
    }
    return false;
}

static void arm_or_stop_timer_locked(void)
{
    if (s_suspended || !s_commit_timer) {
        return;
    }
    (void)esp_timer_stop(s_commit_timer);
    if (has_dirty_locked()) {
        esp_err_t err = esp_timer_start_once(s_commit_timer, STATE_COMMIT_DEBOUNCE_US);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Failed to arm NVS commit timer: %s", esp_err_to_name(err));
        }
    }
}

static void commit_timer_cb(void *arg)
{
    (void)arg;
    if (s_persist_task) {
        xTaskNotifyGive(s_persist_task);
    }
}

static void perform_nvs_commit_if_needed(void)
{
    if (!s_initialized) {
        return;
    }

    xSemaphoreTake(s_flash_io_mutex, portMAX_DELAY);

    bool target_state[BOARD_MAX_DEVICES];
    uint8_t target_pob[BOARD_MAX_DEVICES];
    uint8_t target_bri[BOARD_MAX_DEVICES];
    bool dirty_state[BOARD_MAX_DEVICES] = {false};
    bool dirty_pob[BOARD_MAX_DEVICES] = {false};
    bool dirty_bri[BOARD_MAX_DEVICES] = {false};
    size_t dirty_count = 0;

    xSemaphoreTake(s_ram_mutex, portMAX_DELAY);
    if (s_suspended) {
        xSemaphoreGive(s_ram_mutex);
        xSemaphoreGive(s_flash_io_mutex);
        return;
    }
    for (size_t i = 0; i < s_count; i++) {
        target_state[i] = s_pending_state[i];
        target_pob[i] = s_pending_pob[i];
        target_bri[i] = s_pending_led_bri[i];
        if (s_pending_state[i] != s_persisted_state[i]) {
            dirty_state[i] = true;
            dirty_count++;
        }
        if (s_pending_pob[i] != s_persisted_pob[i]) {
            dirty_pob[i] = true;
            dirty_count++;
        }
        if (s_pending_led_bri[i] != s_persisted_led_bri[i]) {
            dirty_bri[i] = true;
            dirty_count++;
        }
    }
    xSemaphoreGive(s_ram_mutex);

    if (dirty_count == 0) {
        xSemaphoreGive(s_flash_io_mutex);
        return;
    }

    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open(STATE_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open('%s') failed: %s", STATE_NVS_NAMESPACE, esp_err_to_name(err));
        xSemaphoreGive(s_flash_io_mutex);
        return;
    }

    size_t written = 0;
    bool wrote_state[BOARD_MAX_DEVICES] = {false};
    bool wrote_pob[BOARD_MAX_DEVICES] = {false};
    bool wrote_bri[BOARD_MAX_DEVICES] = {false};

    for (size_t i = 0; i < s_count; i++) {
        if (dirty_state[i]) {
            uint8_t val = target_state[i] ? 1U : 0U;
            err = nvs_set_u8(handle, s_devices[i].nvs_key, val);
            if (err == ESP_OK) {
                wrote_state[i] = true;
                written++;
            } else {
                ESP_LOGE(TAG, "nvs_set_u8('%s') failed: %s", s_devices[i].nvs_key, esp_err_to_name(err));
            }
        }
        if (dirty_pob[i]) {
            err = nvs_set_u8(handle, s_devices[i].nvs_pob_key, target_pob[i]);
            if (err == ESP_OK) {
                wrote_pob[i] = true;
                written++;
            } else {
                ESP_LOGE(TAG, "nvs_set_u8('%s') failed: %s", s_devices[i].nvs_pob_key, esp_err_to_name(err));
            }
        }
        if (dirty_bri[i]) {
            err = nvs_set_u8(handle, s_devices[i].nvs_led_bri_key, target_bri[i]);
            if (err == ESP_OK) {
                wrote_bri[i] = true;
                written++;
            } else {
                ESP_LOGE(TAG, "nvs_set_u8('%s') failed: %s", s_devices[i].nvs_led_bri_key, esp_err_to_name(err));
            }
        }
    }

    if (written > 0) {
        err = nvs_commit(handle);
        if (err == ESP_OK) {
            xSemaphoreTake(s_ram_mutex, portMAX_DELAY);
            for (size_t i = 0; i < s_count; i++) {
                if (wrote_state[i]) {
                    s_persisted_state[i] = target_state[i];
                    ESP_LOGI(TAG, "NVS persisted: %s = %u",
                             s_devices[i].nvs_key, target_state[i] ? 1U : 0U);
                }
                if (wrote_pob[i]) {
                    s_persisted_pob[i] = target_pob[i];
                    ESP_LOGI(TAG, "NVS persisted: %s = %u (%s)",
                             s_devices[i].nvs_pob_key, (unsigned)target_pob[i],
                             pob_to_str((power_on_behavior_t)target_pob[i]));
                }
                if (wrote_bri[i]) {
                    s_persisted_led_bri[i] = target_bri[i];
                    ESP_LOGI(TAG, "NVS persisted: %s = %u%%",
                             s_devices[i].nvs_led_bri_key, (unsigned)target_bri[i]);
                }
            }
            xSemaphoreGive(s_ram_mutex);
        } else {
            ESP_LOGE(TAG, "nvs_commit failed: %s", esp_err_to_name(err));
        }
    }

    nvs_close(handle);
    xSemaphoreGive(s_flash_io_mutex);
}

static void nvs_persist_task(void *arg)
{
    (void)arg;
    for (;;) {
        (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        perform_nvs_commit_if_needed();
    }
}

esp_err_t state_store_init(const board_device_cfg_t *devices, size_t count,
                           bool *out_boot_states, power_on_behavior_t *out_pobs,
                           uint8_t *out_led_bris)
{
    if (!devices || count == 0 || count > BOARD_MAX_DEVICES ||
        !out_boot_states || !out_pobs || !out_led_bris) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    s_devices = devices;
    s_count = count;
    s_suspended = false;

    s_ram_mutex = xSemaphoreCreateMutex();
    s_flash_io_mutex = xSemaphoreCreateMutex();
    if (!s_ram_mutex || !s_flash_io_mutex) {
        return ESP_ERR_NO_MEM;
    }

    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open(STATE_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open('%s') failed: %s (using defaults)",
                 STATE_NVS_NAMESPACE, esp_err_to_name(err));
        for (size_t i = 0; i < count; i++) {
            uint8_t def_bri = snap_led_bri(devices[i].default_led_bri_pct);
            s_persisted_state[i] = devices[i].default_state;
            s_pending_state[i] = devices[i].default_state;
            s_persisted_pob[i] = (uint8_t)devices[i].default_pob;
            s_pending_pob[i] = (uint8_t)devices[i].default_pob;
            s_persisted_led_bri[i] = def_bri;
            s_pending_led_bri[i] = def_bri;
            out_boot_states[i] = devices[i].default_state;
            out_pobs[i] = devices[i].default_pob;
            out_led_bris[i] = def_bri;
        }
    } else {
        uint8_t ver = 0;
        if (nvs_get_u8(handle, STATE_SCHEMA_KEY, &ver) == ESP_ERR_NVS_NOT_FOUND) {
            if (nvs_set_u8(handle, STATE_SCHEMA_KEY, STATE_SCHEMA_VERSION) == ESP_OK) {
                (void)nvs_commit(handle);
            }
            ESP_LOGI(TAG, "Initialized state store schema v%u", (unsigned)STATE_SCHEMA_VERSION);
        } else {
            ESP_LOGI(TAG, "Opened state store schema v%u", (unsigned)ver);
        }

        for (size_t i = 0; i < count; i++) {
            uint8_t stored_pob = (uint8_t)devices[i].default_pob;
            err = nvs_get_u8(handle, devices[i].nvs_pob_key, &stored_pob);
            if (err == ESP_OK && stored_pob <= (uint8_t)POWER_ON_ALWAYS_ON) {
                s_persisted_pob[i] = stored_pob;
            } else {
                stored_pob = (uint8_t)devices[i].default_pob;
                s_persisted_pob[i] = stored_pob;
                if (err != ESP_ERR_NVS_NOT_FOUND && err != ESP_OK) {
                    ESP_LOGW(TAG, "NVS read failed for '%s' (%s); defaulting to %s",
                             devices[i].nvs_pob_key, esp_err_to_name(err),
                             pob_to_str((power_on_behavior_t)stored_pob));
                }
            }
            s_pending_pob[i] = stored_pob;
            power_on_behavior_t pob = (power_on_behavior_t)stored_pob;
            out_pobs[i] = pob;

            uint8_t stored_bri = snap_led_bri(devices[i].default_led_bri_pct);
            err = nvs_get_u8(handle, devices[i].nvs_led_bri_key, &stored_bri);
            if (err == ESP_OK && stored_bri <= 100U) {
                stored_bri = snap_led_bri(stored_bri);
            } else {
                stored_bri = snap_led_bri(devices[i].default_led_bri_pct);
                if (err != ESP_ERR_NVS_NOT_FOUND && err != ESP_OK) {
                    ESP_LOGW(TAG, "NVS read failed for '%s' (%s); defaulting to %u%%",
                             devices[i].nvs_led_bri_key, esp_err_to_name(err), (unsigned)stored_bri);
                }
            }
            s_persisted_led_bri[i] = stored_bri;
            s_pending_led_bri[i] = stored_bri;
            out_led_bris[i] = stored_bri;

            uint8_t stored_pwr = devices[i].default_state ? 1U : 0U;
            err = nvs_get_u8(handle, devices[i].nvs_key, &stored_pwr);
            bool saved_on = devices[i].default_state;
            if (err == ESP_OK) {
                saved_on = (stored_pwr != 0);
            } else if (err != ESP_ERR_NVS_NOT_FOUND) {
                ESP_LOGW(TAG, "NVS read failed for '%s' (%s); defaulting to %u",
                         devices[i].nvs_key, esp_err_to_name(err), saved_on ? 1U : 0U);
            }
            s_persisted_state[i] = saved_on;

            bool boot_on = saved_on;
            if (pob == POWER_ON_ALWAYS_OFF) {
                boot_on = false;
            } else if (pob == POWER_ON_ALWAYS_ON) {
                boot_on = true;
            }
            s_pending_state[i] = boot_on;
            out_boot_states[i] = boot_on;

            ESP_LOGI(TAG, "Boot restore '%s': pob=%s | saved=%u | effective=%u | led_bri=%u%%",
                     devices[i].nvs_key, pob_to_str(pob),
                     saved_on ? 1U : 0U, boot_on ? 1U : 0U, (unsigned)stored_bri);
        }
        nvs_close(handle);
    }

    esp_timer_create_args_t tm_args = {
        .callback = commit_timer_cb,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "state_nvs_tm",
    };
    err = esp_timer_create(&tm_args, &s_commit_timer);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_timer_create failed: %s", esp_err_to_name(err));
        return err;
    }

    if (xTaskCreate(nvs_persist_task, "nvs_persist", 3072, NULL, 2, &s_persist_task) != pdPASS) {
        ESP_LOGE(TAG, "Failed to create nvs_persist task");
        return ESP_ERR_NO_MEM;
    }

    s_initialized = true;
    return ESP_OK;
}

void state_store_notify_state(uint8_t dev_id, bool new_state)
{
    if (!s_initialized || dev_id >= s_count) {
        return;
    }
    xSemaphoreTake(s_ram_mutex, portMAX_DELAY);
    s_pending_state[dev_id] = new_state;
    arm_or_stop_timer_locked();
    xSemaphoreGive(s_ram_mutex);
}

void state_store_notify_pob(uint8_t dev_id, power_on_behavior_t new_pob)
{
    if (!s_initialized || dev_id >= s_count || new_pob > POWER_ON_ALWAYS_ON) {
        return;
    }
    xSemaphoreTake(s_ram_mutex, portMAX_DELAY);
    s_pending_pob[dev_id] = (uint8_t)new_pob;
    arm_or_stop_timer_locked();
    xSemaphoreGive(s_ram_mutex);
}

void state_store_notify_led_bri(uint8_t dev_id, uint8_t pct)
{
    if (!s_initialized || dev_id >= s_count) {
        return;
    }
    uint8_t snapped = snap_led_bri(pct);
    xSemaphoreTake(s_ram_mutex, portMAX_DELAY);
    s_pending_led_bri[dev_id] = snapped;
    arm_or_stop_timer_locked();
    xSemaphoreGive(s_ram_mutex);
}

void state_store_flush_sync(void)
{
    if (!s_initialized) {
        return;
    }
    if (s_commit_timer) {
        xSemaphoreTake(s_ram_mutex, portMAX_DELAY);
        (void)esp_timer_stop(s_commit_timer);
        xSemaphoreGive(s_ram_mutex);
    }
    perform_nvs_commit_if_needed();
}

void state_store_suspend_for_factory_reset(void)
{
    if (!s_initialized) {
        return;
    }
    xSemaphoreTake(s_ram_mutex, portMAX_DELAY);
    s_suspended = true;
    if (s_commit_timer) {
        (void)esp_timer_stop(s_commit_timer);
    }
    xSemaphoreGive(s_ram_mutex);

    if (xSemaphoreTake(s_flash_io_mutex, pdMS_TO_TICKS(2000)) == pdTRUE) {
        xSemaphoreGive(s_flash_io_mutex);
    } else {
        ESP_LOGW(TAG, "Timed out waiting for in-flight NVS commit before erase");
    }
}
