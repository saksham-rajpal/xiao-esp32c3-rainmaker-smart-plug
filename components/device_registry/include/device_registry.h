#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <esp_err.h>
#include <esp_rmaker_core.h>
#include "board_config.h"

typedef enum {
    DEVICE_SRC_BOOT_RESTORE = 0,
    DEVICE_SRC_PHYSICAL,
    DEVICE_SRC_CLOUD,
    DEVICE_SRC_LOCAL_CTRL,
    DEVICE_SRC_SCHEDULE,
} device_change_src_t;

typedef struct {
    uint8_t dev_id;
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
} device_sync_snapshot_t;

typedef void (*device_cloud_sync_cb_t)(void);
typedef void (*device_relay_ui_cb_t)(uint8_t dev_id, bool is_on);

esp_err_t device_registry_init(const board_device_cfg_t *cfgs, size_t count);
void device_registry_register_sync_cb(device_cloud_sync_cb_t cb);
void device_registry_register_relay_ui_cb(device_relay_ui_cb_t cb);

esp_err_t device_registry_set_state(uint8_t dev_id, bool new_state,
                                    device_change_src_t src, bool mark_dirty_cloud);
esp_err_t device_registry_toggle(uint8_t dev_id, bool *out_new_state);

esp_err_t device_registry_set_pob(uint8_t dev_id, power_on_behavior_t new_pob,
                                  bool mark_dirty_cloud);
power_on_behavior_t device_registry_get_pob(uint8_t dev_id);

esp_err_t device_registry_set_led_bri(uint8_t dev_id, uint8_t pct,
                                      bool mark_dirty_cloud);
uint8_t device_registry_get_led_bri(uint8_t dev_id);

bool device_registry_get_state(uint8_t dev_id);
size_t device_registry_count(void);
const board_device_cfg_t *device_registry_get_cfg(uint8_t dev_id);

void device_registry_bind_rmaker(uint8_t dev_id, esp_rmaker_device_t *dev,
                                 esp_rmaker_param_t *power_param,
                                 esp_rmaker_param_t *pob_param,
                                 esp_rmaker_param_t *led_bri_param);

size_t device_registry_snapshot(device_sync_snapshot_t *out_items, size_t max_items);
void device_registry_clear_dirty_if_match(uint8_t dev_id, bool synced_state,
                                          power_on_behavior_t synced_pob,
                                          uint8_t synced_led_bri,
                                          bool clear_power, bool clear_pob,
                                          bool clear_led_bri);
const char *device_src_to_str(device_change_src_t src);
const char *device_pob_to_str(power_on_behavior_t pob);
