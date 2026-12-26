#include "switch_engine.h"

#include <stdbool.h>
#include <stdint.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <driver/gpio.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <esp_rmaker_utils.h>
#include "board_config.h"
#include "device_registry.h"
#include "state_store.h"

static const char *TAG = "switch_engine";

#define SWITCH_POLL_PERIOD_MS       5U
#define SWITCH_DEBOUNCE_SAMPLES     5U      /* 5 * 5 ms = 25 ms glitch-free debounce */
#define SWITCH_IDLE_SETTLE_POLLS    20U     /* 100 ms quiet before sleeping on ISR */
#define SWITCH_WIFI_RESET_MS        3000LL
#define SWITCH_FACTORY_RESET_MS     10000LL
#define SWITCH_RESET_DELAY_SEC      2
#define SWITCH_WIFI_REBOOT_SEC      2
#define SWITCH_FACTORY_REBOOT_SEC   3       /* Gives MQTT time to send User-Node unlink before reboot */
#define MAX_SWITCH_INPUTS           (BOARD_MAX_DEVICES + 1U)

typedef struct {
    uint8_t dev_id;
    gpio_num_t gpio;
    bool active_low;
    bool spst_mode;
    bool reset_hold_enabled;
    bool is_dedicated_reset;

    bool stable_active;
    bool armed_on_press;
    uint8_t debounce_cnt;
    uint8_t hold_stage;     /* 0 = none, 1 = >=3s Wi-Fi reset, 2 = >=10s Factory reset */
    int64_t press_start_us;
} switch_input_t;

static switch_input_t s_inputs[MAX_SWITCH_INPUTS];
static size_t s_input_count = 0;
static TaskHandle_t s_switch_task = NULL;
static bool s_reset_in_progress = false;
static switch_feedback_cb_t s_feedback_cb = NULL;

static void IRAM_ATTR switch_gpio_isr(void *arg)
{
    (void)arg;
    BaseType_t hp_woken = pdFALSE;
    if (s_switch_task != NULL) {
        vTaskNotifyGiveFromISR(s_switch_task, &hp_woken);
        portYIELD_FROM_ISR(hp_woken);
    }
}

static inline bool read_raw_active(const switch_input_t *in)
{
    int lvl = gpio_get_level(in->gpio);
    return in->active_low ? (lvl == 0) : (lvl != 0);
}

static esp_err_t configure_switch_gpio(gpio_num_t gpio, bool pullup_en)
{
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << gpio),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = pullup_en ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_ANYEDGE,
    };
    esp_err_t err = gpio_config(&io_conf);
    if (err != ESP_OK) {
        return err;
    }
    return gpio_isr_handler_add(gpio, switch_gpio_isr, NULL);
}

static void emit_feedback(switch_feedback_t fb)
{
    if (s_feedback_cb) {
        s_feedback_cb(fb);
    }
}

static void handle_momentary_release(switch_input_t *in)
{
    if (in->hold_stage > 0) {
        emit_feedback(SWITCH_FEEDBACK_NONE);
    }

    if (!in->armed_on_press) {
        in->hold_stage = 0;
        return;
    }
    in->armed_on_press = false;

    if (s_reset_in_progress) {
        in->hold_stage = 0;
        return;
    }

    if (in->hold_stage == 0) {
        if (!in->is_dedicated_reset) {
            bool new_state = false;
            if (device_registry_toggle(in->dev_id, &new_state) == ESP_OK) {
                const board_device_cfg_t *cfg = device_registry_get_cfg(in->dev_id);
                ESP_LOGI(TAG, "Button (GPIO %d) -> '%s' %s",
                         (int)in->gpio, cfg ? cfg->rmaker_name : "dev",
                         new_state ? "ON" : "OFF");
            }
        }
    } else if (in->hold_stage == 1) {
        s_reset_in_progress = true;
        ESP_LOGW(TAG, "Wi-Fi Reset confirmed via GPIO %d! Flushing NVS & resetting Wi-Fi...",
                 (int)in->gpio);
        state_store_flush_sync();
        esp_rmaker_wifi_reset(SWITCH_RESET_DELAY_SEC, SWITCH_WIFI_REBOOT_SEC);
    } else {
        s_reset_in_progress = true;
        ESP_LOGW(TAG, "Factory Reset + Account Unlink confirmed via GPIO %d! Turning relay OFF & resetting...",
                 (int)in->gpio);
        /* Drive relay safely OFF without scheduling a conflicting NVS commit before erase */
        (void)device_registry_set_state(in->dev_id, false, DEVICE_SRC_PHYSICAL, false);
        /* Non-zero (2s, 3s) delay lets RMAKER_EVENT_FACTORY_RESET publish MQTT user-node
         * mapping reset while online BEFORE NVS erase and reboot. */
        esp_rmaker_factory_reset(SWITCH_RESET_DELAY_SEC, SWITCH_FACTORY_REBOOT_SEC);
    }

    in->hold_stage = 0;
}

static void handle_momentary_held(switch_input_t *in)
{
    if (!in->armed_on_press || !in->reset_hold_enabled || s_reset_in_progress) {
        return;
    }

    int64_t held_ms = (esp_timer_get_time() - in->press_start_us) / 1000LL;
    if (held_ms >= SWITCH_FACTORY_RESET_MS && in->hold_stage < 2) {
        in->hold_stage = 2;
        emit_feedback(SWITCH_FEEDBACK_FACTORY_RESET);
        ESP_LOGW(TAG, "[HOLD >= 10s] Release GPIO %d NOW for FACTORY RESET!", (int)in->gpio);
    } else if (held_ms >= SWITCH_WIFI_RESET_MS && in->hold_stage < 1) {
        in->hold_stage = 1;
        emit_feedback(SWITCH_FEEDBACK_WIFI_RESET);
        ESP_LOGW(TAG, "[HOLD >= 3s] Release GPIO %d for Wi-Fi Reset (keep holding 10s for Factory Reset)",
                 (int)in->gpio);
    }
}

static void switch_task(void *arg)
{
    (void)arg;
    uint32_t idle_polls = 0;

    for (;;) {
        bool any_active = false;
        for (size_t i = 0; i < s_input_count; i++) {
            switch_input_t *in = &s_inputs[i];
            bool raw = read_raw_active(in);

            if (raw != in->stable_active) {
                any_active = true;
                in->debounce_cnt++;
                if (in->debounce_cnt >= SWITCH_DEBOUNCE_SAMPLES) {
                    in->debounce_cnt = 0;
                    in->stable_active = raw;

                    if (in->spst_mode) {
                        bool new_state = false;
                        if (device_registry_toggle(in->dev_id, &new_state) == ESP_OK) {
                            const board_device_cfg_t *cfg = device_registry_get_cfg(in->dev_id);
                            ESP_LOGI(TAG, "SPST edge (GPIO %d -> %s) -> '%s' %s",
                                     (int)in->gpio, raw ? "CLOSED" : "OPEN",
                                     cfg ? cfg->rmaker_name : "dev",
                                     new_state ? "ON" : "OFF");
                        }
                    } else {
                        if (raw) {
                            in->armed_on_press = true;
                            in->press_start_us = esp_timer_get_time();
                            in->hold_stage = 0;
                        } else {
                            handle_momentary_release(in);
                        }
                    }
                }
            } else {
                in->debounce_cnt = 0;
                if (!in->spst_mode && in->stable_active && in->armed_on_press) {
                    any_active = true;
                    handle_momentary_held(in);
                }
            }
        }

        TickType_t poll_ticks = pdMS_TO_TICKS(SWITCH_POLL_PERIOD_MS);
        if (poll_ticks == 0) {
            poll_ticks = 1;
        }

        if (any_active) {
            idle_polls = 0;
            vTaskDelay(poll_ticks);
        } else if (idle_polls < SWITCH_IDLE_SETTLE_POLLS) {
            idle_polls++;
            vTaskDelay(poll_ticks);
        } else {
            idle_polls = 0;
            (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        }
    }
}

void switch_engine_register_feedback_cb(switch_feedback_cb_t cb)
{
    s_feedback_cb = cb;
}

esp_err_t switch_engine_init(void)
{
    size_t dev_count = 0;
    const board_device_cfg_t *devs = board_config_get_devices(&dev_count);
    if (!devs || dev_count == 0) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t isr_err = gpio_install_isr_service(0);
    if (isr_err != ESP_OK && isr_err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "gpio_install_isr_service failed: %s", esp_err_to_name(isr_err));
        return isr_err;
    }

    s_input_count = 0;
    bool reset_gpio_claimed = false;

    for (size_t i = 0; i < dev_count; i++) {
        if (devs[i].switch_gpio == GPIO_NUM_NC) {
            continue;
        }
        if (BOARD_DEDICATED_RESET_GPIO != GPIO_NUM_NC &&
            devs[i].switch_gpio == BOARD_DEDICATED_RESET_GPIO) {
            reset_gpio_claimed = true;
        }

        switch_input_t *in = &s_inputs[s_input_count++];
        in->dev_id = devs[i].id;
        in->gpio = devs[i].switch_gpio;
        in->active_low = devs[i].switch_active_low;
        in->spst_mode = USE_SPST_SWITCH;
        in->reset_hold_enabled = (!USE_SPST_SWITCH) && devs[i].reset_hold_enabled;
        in->is_dedicated_reset = false;
        in->debounce_cnt = 0;
        in->hold_stage = 0;
        in->armed_on_press = false;

        esp_err_t err = configure_switch_gpio(in->gpio, devs[i].switch_pullup_en);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to configure switch GPIO %d: %s",
                     (int)in->gpio, esp_err_to_name(err));
            return err;
        }
    }

    /* Always attach onboard BOOT (D9 / GPIO9) as a dedicated reset-only button when not already
     * assigned to a channel. Safe post-boot: ROM download mode only samples GPIO9 during reset. */
    if (BOARD_DEDICATED_RESET_GPIO != GPIO_NUM_NC &&
        !reset_gpio_claimed && s_input_count < MAX_SWITCH_INPUTS) {
        switch_input_t *rst = &s_inputs[s_input_count++];
        rst->dev_id = 0;
        rst->gpio = BOARD_DEDICATED_RESET_GPIO;
        rst->active_low = BOARD_DEDICATED_RESET_ACTIVE_LOW;
        rst->spst_mode = false;
        rst->reset_hold_enabled = true;
        rst->is_dedicated_reset = true;
        rst->debounce_cnt = 0;
        rst->hold_stage = 0;
        rst->armed_on_press = false;

        esp_err_t err = configure_switch_gpio(rst->gpio, true);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Failed to attach dedicated reset GPIO %d: %s",
                     (int)rst->gpio, esp_err_to_name(err));
            s_input_count--;
        } else {
            ESP_LOGI(TAG, "Dedicated reset button enabled on GPIO %d (BOOT: 3s Wi-Fi, 10s Factory+Unlink)",
                     (int)rst->gpio);
        }
    }

    vTaskDelay(pdMS_TO_TICKS(20));
    for (size_t i = 0; i < s_input_count; i++) {
        s_inputs[i].stable_active = read_raw_active(&s_inputs[i]);
        ESP_LOGI(TAG, "Input[%u] GPIO %d (%s) baseline=%s",
                 (unsigned)i, (int)s_inputs[i].gpio,
                 s_inputs[i].spst_mode ? "SPST" : (s_inputs[i].is_dedicated_reset ? "RESET_ONLY" : "MOMENTARY"),
                 s_inputs[i].stable_active ? "ACTIVE" : "INACTIVE");
    }

    if (xTaskCreate(switch_task, "switch_eng", 3072, NULL, 6, &s_switch_task) != pdPASS) {
        ESP_LOGE(TAG, "Failed to create switch_eng task");
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}
