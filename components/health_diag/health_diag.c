#include "health_diag.h"

#include <inttypes.h>
#include <stdio.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <driver/temperature_sensor.h>
#include <driver/usb_serial_jtag.h>
#include <esp_app_desc.h>
#include <esp_chip_info.h>
#include <esp_console.h>
#include <esp_efuse.h>
#include <esp_efuse_table.h>
#include <esp_flash.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_ota_ops.h>
#include <esp_rmaker_common_console.h>
#include <esp_rmaker_console.h>
#include <esp_rmaker_user_mapping.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include <esp_wifi.h>
#include "device_registry.h"
#include "hw_driver.h"

static const char *TAG = "health_diag";
static TaskHandle_t s_diag_task = NULL;
static temperature_sensor_handle_t s_tsens = NULL;

static const char *reset_reason_to_str(esp_reset_reason_t reason)
{
    switch (reason) {
        case ESP_RST_POWERON:   return "POWERON";
        case ESP_RST_EXT:       return "EXTERNAL_PIN";
        case ESP_RST_SW:        return "SOFTWARE";
        case ESP_RST_PANIC:     return "PANIC";
        case ESP_RST_INT_WDT:   return "INTERRUPT_WDT";
        case ESP_RST_TASK_WDT:  return "TASK_WDT";
        case ESP_RST_WDT:       return "OTHER_WDT";
        case ESP_RST_DEEPSLEEP: return "DEEPSLEEP";
        case ESP_RST_BROWNOUT:  return "BROWNOUT";
        case ESP_RST_USB:       return "USB_RESET";
        default:                return "UNKNOWN";
    }
}

static const char *ota_state_to_str(esp_ota_img_states_t st)
{
    switch (st) {
        case ESP_OTA_IMG_NEW:            return "NEW";
        case ESP_OTA_IMG_PENDING_VERIFY: return "PENDING_VERIFY";
        case ESP_OTA_IMG_VALID:          return "VALID";
        case ESP_OTA_IMG_INVALID:        return "INVALID";
        case ESP_OTA_IMG_ABORTED:        return "ABORTED";
        default:                         return "UNDEFINED";
    }
}

static bool efuse_unique_id_present(void)
{
    uint8_t uid[16] = {0};
    if (esp_efuse_read_field_blob(ESP_EFUSE_OPTIONAL_UNIQUE_ID, uid, 128) != ESP_OK) {
        return false;
    }
    uint8_t acc = 0;
    for (size_t i = 0; i < sizeof(uid); i++) {
        acc |= uid[i];
    }
    return (acc != 0U);
}

static bool read_die_temp_c(float *out_c)
{
    if (!s_tsens || !out_c) {
        return false;
    }
    return (temperature_sensor_get_celsius(s_tsens, out_c) == ESP_OK);
}

void health_diag_log_boot_banner(void)
{
    esp_chip_info_t chip_info;
    esp_chip_info(&chip_info);

    uint32_t flash_size = 0;
    (void)esp_flash_get_size(NULL, &flash_size);

    esp_reset_reason_t rr = esp_reset_reason();
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_app_desc_t *app_desc = esp_app_get_description();
    esp_ota_img_states_t ota_state = ESP_OTA_IMG_UNDEFINED;
    if (running) {
        (void)esp_ota_get_state_partition(running, &ota_state);
    }

    ESP_LOGI(TAG, "============================================================");
    ESP_LOGI(TAG, "Project: %s v%s | Cores: %d | Rev: v%d.%d | Flash: %" PRIu32 " MB",
             app_desc ? app_desc->project_name : "smart_plug_c3",
             app_desc ? app_desc->version : "1.0.0",
             chip_info.cores,
             chip_info.revision / 100, chip_info.revision % 100,
             flash_size / (1024U * 1024U));
    ESP_LOGI(TAG, "Reset: %s (%d) | Part: %s @ 0x%06" PRIx32 " | OTA: %s | SelfClaim eFuse: %s",
             reset_reason_to_str(rr), (int)rr,
             running ? running->label : "?",
             running ? running->address : 0,
             ota_state_to_str(ota_state),
             efuse_unique_id_present() ? "READY" : "MISSING");

    if (rr == ESP_RST_BROWNOUT) {
        ESP_LOGW(TAG, "Previous reset was BROWNOUT! Check 5V/3.3V supply & relay decoupling.");
    } else if (rr == ESP_RST_PANIC || rr == ESP_RST_TASK_WDT || rr == ESP_RST_INT_WDT) {
        ESP_LOGW(TAG, "Previous reset was abnormal (%s)!", reset_reason_to_str(rr));
    }
    health_diag_log_heap("boot");
    ESP_LOGI(TAG, "============================================================");
}

void health_diag_log_heap(const char *stage)
{
    size_t free_int = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t min_int = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t largest_int = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);

    ESP_LOGI(TAG, "[HEAP @ %s] free=%u B | min_ever=%u B | largest_blk=%u B",
             stage ? stage : "?",
             (unsigned)free_int, (unsigned)min_int, (unsigned)largest_int);
}

static const char *led_mode_to_str(led_status_mode_t m)
{
    switch (m) {
        case LED_MODE_RELAY_OFF:          return "RELAY_OFF";
        case LED_MODE_RELAY_ON:           return "RELAY_ON_GAMMA";
        case LED_MODE_WIFI_DISCONNECTED:  return "WIFI_DISC_2S_50%";
        case LED_MODE_UNPAIRED_BLE:       return "UNPAIRED_0.5S_100%";
        case LED_MODE_RESET_WIFI_HOLD:    return "RST_WIFI_250MS_100%";
        case LED_MODE_RESET_FACTORY_HOLD: return "RST_FACT_80MS_100%";
        default:                          return "UNKNOWN";
    }
}

static int cmd_diag(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    size_t free_int = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t min_int = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t largest_int = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    float temp_c = 0.0f;
    bool has_temp = read_die_temp_c(&temp_c);

    wifi_ap_record_t ap_info;
    int rssi = 0;
    bool has_rssi = (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK);
    if (has_rssi) {
        rssi = ap_info.rssi;
    }

    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t ota_state = ESP_OTA_IMG_UNDEFINED;
    if (running) {
        (void)esp_ota_get_state_partition(running, &ota_state);
    }

    printf("heap_free=%u heap_min=%u largest_blk=%u | die_temp=%.1fC (%s)\n",
           (unsigned)free_int, (unsigned)min_int, (unsigned)largest_int,
           has_temp ? (double)temp_c : 0.0, has_temp ? "ok" : "n/a");
    bool paired = (esp_rmaker_user_node_mapping_get_state() == ESP_RMAKER_USER_MAPPING_DONE);
    uint8_t bri = device_registry_get_led_bri(0);
    uint32_t duty = hw_driver_led_pct_to_duty(bri);
    printf("plug_power=%s relay_phys=%s pob='%s' led_bri=%u%%(%lu/1023) paired=%s led=%s | rssi=%d (%s) | part=%s ota=%s\n",
           device_registry_get_state(0) ? "ON" : "OFF",
           hw_driver_get_cached(0) ? "ON" : "OFF",
           device_pob_to_str(device_registry_get_pob(0)),
           (unsigned)bri, (unsigned long)duty,
           paired ? "yes" : "no",
           led_mode_to_str(hw_driver_led_get_mode()),
           rssi, has_rssi ? "assoc" : "none",
           running ? running->label : "?",
           ota_state_to_str(ota_state));
    return 0;
}

static void usj_console_task(void *arg)
{
    (void)arg;
    char line[192];
    size_t pos = 0;

    for (;;) {
        if (!usb_serial_jtag_is_connected()) {
            pos = 0;
            vTaskDelay(pdMS_TO_TICKS(250));
            continue;
        }

        uint8_t ch = 0;
        int n = usb_serial_jtag_read_bytes(&ch, 1, pdMS_TO_TICKS(100));
        if (n <= 0) {
            continue;
        }
        if (ch == '\r' || ch == '\n') {
            if (pos > 0U) {
                line[pos] = '\0';
                int cmd_ret = 0;
                esp_err_t err = esp_console_run(line, &cmd_ret);
                if (err == ESP_ERR_NOT_FOUND) {
                    printf("Unknown command: '%s'\n", line);
                } else if (err == ESP_ERR_INVALID_ARG) {
                    /* Empty/whitespace line */
                } else if (err != ESP_OK) {
                    printf("Console error: %s\n", esp_err_to_name(err));
                }
                fflush(stdout);
                pos = 0;
            }
        } else if ((ch == '\b' || ch == 0x7FU) && pos > 0U) {
            pos--;
        } else if (ch >= 0x20U && ch <= 0x7EU && pos < (sizeof(line) - 1U)) {
            line[pos++] = (char)ch;
        }
    }
}

void health_diag_start_usj_console(void)
{
    /* Avoid esp_rmaker_console_init(): without USE_REPL it hijacks UART0 (GPIO20/21);
     * with USE_REPL, linenoise spins at 100% CPU when USB-C is unplugged. */
    usb_serial_jtag_driver_config_t usj_cfg = {
        .rx_buffer_size = 256,
        .tx_buffer_size = 256,
    };
    esp_err_t err = usb_serial_jtag_driver_install(&usj_cfg);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "USJ driver install failed: %s (console disabled)", esp_err_to_name(err));
        return;
    }

    esp_console_config_t con_cfg = {
        .max_cmdline_args = 10,
        .max_cmdline_length = 192,
    };
    if (esp_console_init(&con_cfg) != ESP_OK) {
        ESP_LOGW(TAG, "esp_console_init failed");
        return;
    }

    esp_rmaker_common_register_commands();
    esp_rmaker_register_commands();

    const esp_console_cmd_t cmd = {
        .command = "diag",
        .help = "Print heap, die temperature, relay/POB/LED brightness, Wi-Fi RSSI, and OTA state",
        .hint = NULL,
        .func = &cmd_diag,
    };
    (void)esp_console_cmd_register(&cmd);

    if (xTaskCreate(usj_console_task, "usj_cli", 4096, NULL, 1, NULL) != pdPASS) {
        ESP_LOGW(TAG, "Failed to create usj_cli task");
    } else {
        ESP_LOGI(TAG, "USB Serial/JTAG CLI ready (0%% CPU when USB unplugged)");
    }
}

static void health_diag_task(void *arg)
{
    (void)arg;
    esp_err_t wdt_err = esp_task_wdt_add(NULL);
    if (wdt_err != ESP_OK) {
        ESP_LOGW(TAG, "esp_task_wdt_add failed: %s", esp_err_to_name(wdt_err));
    }

    uint32_t tick_cycles = 0;
    for (;;) {
        if (wdt_err == ESP_OK) {
            (void)esp_task_wdt_reset();
        }
        vTaskDelay(pdMS_TO_TICKS(3000));
        tick_cycles++;

        if ((tick_cycles % 20U) == 0U) {
            UBaseType_t hwm = uxTaskGetStackHighWaterMark(NULL);
            size_t free_int = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
            size_t min_int = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
            size_t largest_int = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
            float temp_c = 0.0f;
            bool has_temp = read_die_temp_c(&temp_c);
            wifi_ap_record_t ap_info;
            int rssi = (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) ? ap_info.rssi : 0;

            ESP_LOGI(TAG, "[DIAG] up=%" PRIu32 "s | heap=%u(min=%u,blk=%u) | temp=%.1fC | rssi=%d | hwm=%uB",
                     tick_cycles * 3U,
                     (unsigned)free_int, (unsigned)min_int, (unsigned)largest_int,
                     has_temp ? (double)temp_c : 0.0,
                     rssi,
                     (unsigned)(hwm * sizeof(StackType_t)));
        }
    }
}

esp_err_t health_diag_start_monitor(void)
{
    if (!s_tsens) {
        temperature_sensor_config_t cfg = TEMPERATURE_SENSOR_CONFIG_DEFAULT(10, 80);
        if (temperature_sensor_install(&cfg, &s_tsens) == ESP_OK) {
            if (temperature_sensor_enable(s_tsens) != ESP_OK) {
                (void)temperature_sensor_uninstall(s_tsens);
                s_tsens = NULL;
            }
        }
    }

    if (s_diag_task != NULL) {
        return ESP_OK;
    }
    if (xTaskCreate(health_diag_task, "health_diag", 3072, NULL, 1, &s_diag_task) != pdPASS) {
        ESP_LOGE(TAG, "Failed to create health_diag task");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
