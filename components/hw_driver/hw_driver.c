#include "hw_driver.h"

#include <inttypes.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include <driver/gpio.h>
#include <driver/ledc.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <soc/gpio_periph.h>
#include <soc/io_mux_reg.h>
#include <soc/soc.h>

static const char *TAG = "hw_driver";

/* LEDC configuration for external status LED on D7 (GPIO20; U0RXD detached in init) */
#define LED_PWM_TIMER            LEDC_TIMER_0
#define LED_PWM_MODE             LEDC_LOW_SPEED_MODE
#define LED_PWM_CHANNEL          LEDC_CHANNEL_0
#define LED_PWM_RESOLUTION       LEDC_TIMER_10_BIT
#define LED_PWM_MAX_DUTY         ((1U << 10) - 1U)   /* 1023 (guards ESP32-C3 2^n overflow quirk) */
#define LED_PWM_FREQ_HZ          5000U
#define LED_WIFI_DISC_DUTY       512U                /* Fixed ~50% duty, independent of user slider */

/* Gamma-2.5 LUT mapping 0%, 10%, 20%, ..., 100% onto 10-bit LEDC duty (0..1023) */
static const uint16_t s_led_gamma_lut[11] = {
    0U, 3U, 18U, 50U, 104U, 181U, 285U, 420U, 586U, 787U, 1023U,
};

static const board_device_cfg_t *s_devices = NULL;
static size_t s_count = 0;
static bool s_physical_state[BOARD_MAX_DEVICES];
static bool s_desired_state[BOARD_MAX_DEVICES];
static int64_t s_last_switch_us[BOARD_MAX_DEVICES];
static esp_timer_handle_t s_chatter_timer[BOARD_MAX_DEVICES];
static SemaphoreHandle_t s_relay_mutex = NULL;

static TaskHandle_t s_led_task = NULL;
static volatile led_status_mode_t s_led_mode = LED_MODE_RELAY_OFF;
static volatile uint8_t s_led_normal_pct = BOARD_LED_BRIGHTNESS_DEFAULT_PCT;
static volatile uint32_t s_led_normal_duty = 50U;   /* 30% -> 50/1023 (~4.9% raw duty) */
static bool s_led_initialized = false;

uint8_t hw_driver_led_snap_pct(int raw_pct)
{
    if (raw_pct < 0) {
        return 0U;
    }
    if (raw_pct > 100) {
        return 100U;
    }
    return (uint8_t)(((raw_pct + 5) / 10) * 10);
}

uint32_t hw_driver_led_pct_to_duty(uint8_t pct)
{
    uint8_t snapped = hw_driver_led_snap_pct((int)pct);
    uint32_t idx = (uint32_t)(snapped / 10U);
    if (idx > 10U) {
        idx = 10U;
    }
    uint32_t duty = s_led_gamma_lut[idx];
    return (duty > LED_PWM_MAX_DUTY) ? LED_PWM_MAX_DUTY : duty;
}

static inline uint32_t logical_to_level(const board_device_cfg_t *cfg, bool logical_on)
{
    return (logical_on == cfg->output_active_high) ? 1U : 0U;
}

static inline uint32_t led_logical_duty(uint32_t brightness_duty)
{
    if (brightness_duty > LED_PWM_MAX_DUTY) {
        brightness_duty = LED_PWM_MAX_DUTY;
    }
    return BOARD_LED_ACTIVE_HIGH ? brightness_duty : (LED_PWM_MAX_DUTY - brightness_duty);
}

static void led_apply_duty(uint32_t duty)
{
    if (!s_led_initialized) {
        return;
    }
    (void)ledc_set_duty(LED_PWM_MODE, LED_PWM_CHANNEL, led_logical_duty(duty));
    (void)ledc_update_duty(LED_PWM_MODE, LED_PWM_CHANNEL);
}

static void apply_relay_physical_locked(uint8_t dev_id, bool target_on)
{
    const board_device_cfg_t *cfg = &s_devices[dev_id];
    uint32_t level = logical_to_level(cfg, target_on);
    (void)gpio_set_level(cfg->output_gpio, level);
    s_physical_state[dev_id] = target_on;
    s_last_switch_us[dev_id] = esp_timer_get_time();
}

static void chatter_timer_cb(void *arg)
{
    uint8_t dev_id = (uint8_t)(uintptr_t)arg;
    if (!s_relay_mutex || dev_id >= s_count) {
        return;
    }
    bool applied = false;
    bool new_state = false;
    xSemaphoreTake(s_relay_mutex, portMAX_DELAY);
    if (s_desired_state[dev_id] != s_physical_state[dev_id]) {
        apply_relay_physical_locked(dev_id, s_desired_state[dev_id]);
        applied = true;
        new_state = s_physical_state[dev_id];
    }
    xSemaphoreGive(s_relay_mutex);

    if (applied) {
        ESP_LOGD(TAG, "Anti-chatter deferred apply: ch%u -> %s",
                 (unsigned)dev_id, new_state ? "ON" : "OFF");
    }
}

esp_err_t hw_driver_init(const board_device_cfg_t *devices, size_t count, const bool *initial_states)
{
    if (!devices || count == 0 || count > BOARD_MAX_DEVICES || !initial_states) {
        return ESP_ERR_INVALID_ARG;
    }

    s_relay_mutex = xSemaphoreCreateMutex();
    if (!s_relay_mutex) {
        return ESP_ERR_NO_MEM;
    }

    s_devices = devices;
    s_count = count;
    int64_t now_us = esp_timer_get_time();

    for (size_t i = 0; i < count; i++) {
        const board_device_cfg_t *cfg = &devices[i];
        bool on = initial_states[i];
        uint32_t level = logical_to_level(cfg, on);

        /* Preload output register & set high drive strength BEFORE enabling output driver
         * so active-low relays start strictly at HIGH (OFF) with zero boot click. */
        gpio_reset_pin(cfg->output_gpio);
        gpio_set_level(cfg->output_gpio, level);
        esp_err_t drv_err = gpio_set_drive_capability(cfg->output_gpio, GPIO_DRIVE_CAP_3);
        if (drv_err != ESP_OK) {
            ESP_LOGW(TAG, "gpio_set_drive_capability(GPIO %d, CAP_3) failed: %s",
                     (int)cfg->output_gpio, esp_err_to_name(drv_err));
        }

        gpio_config_t io_conf = {
            .pin_bit_mask = (1ULL << cfg->output_gpio),
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        esp_err_t err = gpio_config(&io_conf);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to configure output GPIO %d for %s: %s",
                     (int)cfg->output_gpio, cfg->rmaker_name, esp_err_to_name(err));
            return err;
        }
        gpio_set_level(cfg->output_gpio, level);

        s_physical_state[i] = on;
        s_desired_state[i] = on;
        /* Allow immediate first transition after boot without artificial delay */
        s_last_switch_us[i] = now_us - ((int64_t)BOARD_RELAY_MIN_TOGGLE_COOLDOWN_MS * 1000LL);

        esp_timer_create_args_t tm_args = {
            .callback = chatter_timer_cb,
            .arg = (void *)(uintptr_t)i,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "relay_guard",
        };
        err = esp_timer_create(&tm_args, &s_chatter_timer[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to create anti-chatter timer for ch%u: %s",
                     (unsigned)i, esp_err_to_name(err));
            return err;
        }

        ESP_LOGI(TAG, "Relay[%u] '%s' -> GPIO %d (%s, level=%s, drive=%s), initial=%s, cooldown=%ums",
                 (unsigned)cfg->id, cfg->rmaker_name, (int)cfg->output_gpio,
                 cfg->output_active_high ? "active-high" : "active-low",
                 level ? "HIGH" : "LOW",
                 (drv_err == ESP_OK) ? "CAP_3" : "DEFAULT",
                 on ? "ON" : "OFF",
                 (unsigned)BOARD_RELAY_MIN_TOGGLE_COOLDOWN_MS);
    }
    return ESP_OK;
}

esp_err_t hw_driver_set(uint8_t dev_id, bool logical_on)
{
    if (!s_devices || !s_relay_mutex || dev_id >= s_count) {
        return ESP_ERR_INVALID_ARG;
    }

    const int64_t cooldown_us = (int64_t)BOARD_RELAY_MIN_TOGGLE_COOLDOWN_MS * 1000LL;
    bool deferred = false;
    uint32_t wait_ms = 0;

    xSemaphoreTake(s_relay_mutex, portMAX_DELAY);
    s_desired_state[dev_id] = logical_on;

    if (logical_on == s_physical_state[dev_id]) {
        /* Desired matches physical; cancel any pending bounce transition */
        if (s_chatter_timer[dev_id]) {
            (void)esp_timer_stop(s_chatter_timer[dev_id]);
        }
        xSemaphoreGive(s_relay_mutex);
        return ESP_OK;
    }

    int64_t elapsed_us = esp_timer_get_time() - s_last_switch_us[dev_id];
    if (elapsed_us >= cooldown_us) {
        if (s_chatter_timer[dev_id]) {
            (void)esp_timer_stop(s_chatter_timer[dev_id]);
        }
        apply_relay_physical_locked(dev_id, logical_on);
    } else {
        int64_t rem_us = cooldown_us - elapsed_us;
        if (rem_us < 1000LL) {
            rem_us = 1000LL;
        }
        if (s_chatter_timer[dev_id]) {
            (void)esp_timer_stop(s_chatter_timer[dev_id]);
            (void)esp_timer_start_once(s_chatter_timer[dev_id], (uint64_t)rem_us);
        }
        deferred = true;
        wait_ms = (uint32_t)(rem_us / 1000LL);
    }
    xSemaphoreGive(s_relay_mutex);

    if (deferred) {
        ESP_LOGW(TAG, "Anti-chatter guard: ch%u -> %s deferred by %" PRIu32 " ms",
                 (unsigned)dev_id, logical_on ? "ON" : "OFF", wait_ms);
    }
    return ESP_OK;
}

bool hw_driver_get_cached(uint8_t dev_id)
{
    if (dev_id >= s_count || !s_relay_mutex) {
        return false;
    }
    xSemaphoreTake(s_relay_mutex, portMAX_DELAY);
    bool val = s_physical_state[dev_id];
    xSemaphoreGive(s_relay_mutex);
    return val;
}

bool hw_driver_get_desired(uint8_t dev_id)
{
    if (dev_id >= s_count || !s_relay_mutex) {
        return false;
    }
    xSemaphoreTake(s_relay_mutex, portMAX_DELAY);
    bool val = s_desired_state[dev_id];
    xSemaphoreGive(s_relay_mutex);
    return val;
}

static void led_anim_task(void *arg)
{
    (void)arg;
    uint32_t phase = 0;
    led_status_mode_t last_mode = (led_status_mode_t)(-1);

    for (;;) {
        led_status_mode_t mode = s_led_mode;
        if (mode != last_mode) {
            last_mode = mode;
            phase = 0;
        }

        TickType_t wait_ticks = portMAX_DELAY;
        switch (mode) {
            case LED_MODE_RELAY_OFF:
                led_apply_duty(0U);
                wait_ticks = portMAX_DELAY;
                break;

            case LED_MODE_RELAY_ON:
                led_apply_duty(s_led_normal_duty);
                wait_ticks = portMAX_DELAY;
                break;

            case LED_MODE_UNPAIRED_BLE:
                /* 500 ms ON / 500 ms OFF at full 1023/1023 PWM brightness */
                led_apply_duty((phase & 1U) ? 0U : LED_PWM_MAX_DUTY);
                phase++;
                wait_ticks = pdMS_TO_TICKS(500);
                break;

            case LED_MODE_WIFI_DISCONNECTED:
                /* 2000 ms ON / 2000 ms OFF at fixed medium 512/1023 (~50%) brightness */
                led_apply_duty((phase & 1U) ? 0U : LED_WIFI_DISC_DUTY);
                phase++;
                wait_ticks = pdMS_TO_TICKS(2000);
                break;

            case LED_MODE_RESET_WIFI_HOLD:
                /* 250 ms toggle at 100% full PWM brightness */
                led_apply_duty((phase & 1U) ? 0U : LED_PWM_MAX_DUTY);
                phase++;
                wait_ticks = pdMS_TO_TICKS(250);
                break;

            case LED_MODE_RESET_FACTORY_HOLD:
                /* 80 ms rapid toggle at 100% full PWM brightness */
                led_apply_duty((phase & 1U) ? 0U : LED_PWM_MAX_DUTY);
                phase++;
                wait_ticks = pdMS_TO_TICKS(80);
                break;

            default:
                led_apply_duty(0U);
                wait_ticks = portMAX_DELAY;
                break;
        }

        if (wait_ticks == 0) {
            wait_ticks = 1;
        }
        (void)ulTaskNotifyTake(pdTRUE, wait_ticks);
    }
}

esp_err_t hw_driver_led_init(void)
{
    if (BOARD_LED_GPIO == GPIO_NUM_NC) {
        return ESP_OK;
    }

    /* Detach default peripheral function (e.g., GPIO20/D7 boots as U0RXD; unused under USB Serial/JTAG)
     * and verify IO_MUX is explicitly switched to PIN_FUNC_GPIO before routing LEDC PWM. */
    esp_err_t err = gpio_reset_pin(BOARD_LED_GPIO);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "gpio_reset_pin(GPIO %d) failed: %s",
                 (int)BOARD_LED_GPIO, esp_err_to_name(err));
        return err;
    }
    (void)gpio_pullup_dis(BOARD_LED_GPIO);
    (void)gpio_pulldown_dis(BOARD_LED_GPIO);
    (void)gpio_set_level(BOARD_LED_GPIO, BOARD_LED_ACTIVE_HIGH ? 0U : 1U);

    uint32_t mcu_sel = REG_GET_FIELD(GPIO_PIN_MUX_REG[BOARD_LED_GPIO], MCU_SEL);
    if (mcu_sel != PIN_FUNC_GPIO) {
        PIN_FUNC_SELECT(GPIO_PIN_MUX_REG[BOARD_LED_GPIO], PIN_FUNC_GPIO);
        mcu_sel = REG_GET_FIELD(GPIO_PIN_MUX_REG[BOARD_LED_GPIO], MCU_SEL);
    }
    /* CAP_2 (DEFAULT) is nominal 20 mA drive on ESP32-C3 */
    esp_err_t drv_err = gpio_set_drive_capability(BOARD_LED_GPIO, GPIO_DRIVE_CAP_2);
    if (drv_err != ESP_OK) {
        ESP_LOGW(TAG, "gpio_set_drive_capability(GPIO %d, CAP_2) failed: %s",
                 (int)BOARD_LED_GPIO, esp_err_to_name(drv_err));
    }

    ledc_timer_config_t timer_cfg = {
        .speed_mode = LED_PWM_MODE,
        .duty_resolution = LED_PWM_RESOLUTION,
        .timer_num = LED_PWM_TIMER,
        .freq_hz = LED_PWM_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    err = ledc_timer_config(&timer_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ledc_timer_config failed: %s", esp_err_to_name(err));
        return err;
    }

    ledc_channel_config_t ch_cfg = {
        .gpio_num = BOARD_LED_GPIO,
        .speed_mode = LED_PWM_MODE,
        .channel = LED_PWM_CHANNEL,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LED_PWM_TIMER,
        .duty = led_logical_duty(0U),
        .hpoint = 0,
    };
    err = ledc_channel_config(&ch_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ledc_channel_config failed: %s", esp_err_to_name(err));
        return err;
    }

    mcu_sel = REG_GET_FIELD(GPIO_PIN_MUX_REG[BOARD_LED_GPIO], MCU_SEL);
    if (mcu_sel != PIN_FUNC_GPIO) {
        ESP_LOGE(TAG, "GPIO %d IO_MUX failed to stay in GPIO mode (mcu_sel=%" PRIu32 ")",
                 (int)BOARD_LED_GPIO, mcu_sel);
        return ESP_FAIL;
    }

    s_led_initialized = true;
    s_led_mode = LED_MODE_RELAY_OFF;

    if (xTaskCreate(led_anim_task, "led_anim", 3072, NULL, 3, &s_led_task) != pdPASS) {
        ESP_LOGE(TAG, "Failed to create led_anim task");
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "Status LED -> GPIO %d (mux detached, iomux_fn=%" PRIu32 " [GPIO], drive=%s, LEDC %u Hz 10-bit, %s, bri=%u%% [duty=%" PRIu32 "/%u], wifi_disc=%u/%u, full=%u/%u)",
             (int)BOARD_LED_GPIO, mcu_sel,
             (drv_err == ESP_OK) ? "CAP_2" : "DEFAULT",
             (unsigned)LED_PWM_FREQ_HZ,
             BOARD_LED_ACTIVE_HIGH ? "active-high" : "active-low",
             (unsigned)s_led_normal_pct,
             s_led_normal_duty, (unsigned)LED_PWM_MAX_DUTY,
             (unsigned)LED_WIFI_DISC_DUTY, (unsigned)LED_PWM_MAX_DUTY,
             (unsigned)LED_PWM_MAX_DUTY, (unsigned)LED_PWM_MAX_DUTY);
    return ESP_OK;
}

void hw_driver_led_set_brightness_pct(uint8_t pct)
{
    uint8_t snapped = hw_driver_led_snap_pct((int)pct);
    uint32_t duty = hw_driver_led_pct_to_duty(snapped);
    s_led_normal_pct = snapped;
    s_led_normal_duty = duty;
    if (s_led_task && s_led_mode == LED_MODE_RELAY_ON) {
        xTaskNotifyGive(s_led_task);
    }
}

uint8_t hw_driver_led_get_brightness_pct(void)
{
    return s_led_normal_pct;
}

uint32_t hw_driver_led_get_normal_duty(void)
{
    return s_led_normal_duty;
}

void hw_driver_led_set_mode(led_status_mode_t mode)
{
    if (s_led_mode == mode) {
        return;
    }
    s_led_mode = mode;
    if (s_led_task) {
        xTaskNotifyGive(s_led_task);
    }
}

led_status_mode_t hw_driver_led_get_mode(void)
{
    return s_led_mode;
}
