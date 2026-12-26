#include "network_manager.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_event.h>
#include <esp_log.h>
#include <esp_netif.h>
#include <esp_random.h>
#include <esp_srp.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <nvs.h>
#include <nvs_flash.h>
#include <qrcode.h>
#include <network_provisioning/manager.h>
#include <network_provisioning/scheme_ble.h>
#include <protocomm_ble.h>
#include <esp_rmaker_factory.h>
#include <esp_rmaker_common_events.h>
#include "board_config.h"
#include "health_diag.h"

static const char *TAG = "network_mgr";

#define PROV_QR_VERSION                 "v1"
#define QRCODE_BASE_URL                 "https://rainmaker.espressif.com/qrcode.html"
#define PROV_SEC2_USERNAME              "wifiprov"
#define PROV_TIMEOUT_MINUTES            30U
#define PROV_MAX_WIFI_RETRIES           5U
#define PROV_MAX_POP_MISMATCH           5U

#define RECONNECT_BASE_MS               1000U
#define RECONNECT_MAX_MS                30000U
#define FULL_RECOVERY_FAIL_THRESHOLD    10U
#define FULL_RECOVERY_STOP_DELAY_US     (1500ULL * 1000ULL)
#define DHCP_STALL_TIMEOUT_US           (45ULL * 1000ULL * 1000ULL)

#define RANDOM_NVS_KEY                  "random"
#define RANDOM_SEED_BYTES               8U
#define SEC2_SALT_KEY                   "sec2_salt"
#define SEC2_VERIFIER_KEY               "sec2_verifier"
#define SEC2_TAG_KEY                    "sec2_tag"
#define SEC2_SALT_LEN                   16U
#define BLE_LEGACY_ADV_MAX_BYTES        31U
#define POP_STR_SIZE                    (sizeof(BOARD_PROV_POP) + 8U)

/* Official ESP RainMaker BLE Provisioning 128-bit Service UUID */
static uint8_t s_ble_service_uuid[16] = {
    0xb4, 0xdf, 0x5a, 0x1c, 0x3f, 0x6b, 0xf4, 0xbf,
    0xea, 0x4a, 0x82, 0x03, 0x04, 0x90, 0x1a, 0x02,
};

static volatile bool s_prov_active = false;
static volatile bool s_wifi_connected = false;
static volatile bool s_resetting = false;
static bool s_post_prov_registered = false;
static bool s_full_recovery_pending = false;
static uint32_t s_backoff_ms = RECONNECT_BASE_MS;
static uint32_t s_fail_streak = 0U;
static int s_pop_mismatch_cnt = 0;

static volatile net_led_state_t s_net_state = NET_LED_STATE_IDLE;
static network_state_cb_t s_state_cb = NULL;

static esp_timer_handle_t s_prov_timeout_timer = NULL;
static esp_timer_handle_t s_reconnect_timer = NULL;
static esp_timer_handle_t s_dhcp_stall_timer = NULL;
static esp_timer_handle_t s_recovery_restart_timer = NULL;
static network_prov_security2_params_t s_sec2_params;
static const char *s_sec2_salt = NULL;
static const char *s_sec2_verifier = NULL;

static void schedule_wifi_reconnect(void);

static void emit_net_state(net_led_state_t st)
{
    if (s_net_state == st) {
        return;
    }
    s_net_state = st;
    if (s_state_cb) {
        s_state_cb(st);
    }
}

static void free_sec2_params(void)
{
    free((void *)s_sec2_salt);
    s_sec2_salt = NULL;
    free((void *)s_sec2_verifier);
    s_sec2_verifier = NULL;
    memset(&s_sec2_params, 0, sizeof(s_sec2_params));
}

static void apply_low_latency_wifi_ps(void)
{
    /* Strictly gate WIFI_PS_NONE behind BLE provisioning stopped & freed */
    if (!s_prov_active && s_wifi_connected) {
        esp_err_t err = esp_wifi_set_ps(WIFI_PS_NONE);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "Wi-Fi power save set to WIFI_PS_NONE (zero DTIM sleep lag)");
        } else {
            ESP_LOGW(TAG, "esp_wifi_set_ps(WIFI_PS_NONE) failed: %s", esp_err_to_name(err));
        }
    }
}

static uint32_t add_jitter_ms(uint32_t base_ms)
{
    /* ±25% random jitter prevents thundering-herd retry storms after router outage */
    uint32_t span = base_ms / 2U;
    if (span == 0U) {
        return base_ms;
    }
    uint32_t r = esp_random() % (span + 1U);
    return (base_ms - (base_ms / 4U)) + r;
}

static void dhcp_stall_cb(void *arg)
{
    (void)arg;
    if (s_resetting || s_prov_active || s_wifi_connected) {
        return;
    }
    ESP_LOGW(TAG, "DHCP stall detected (associated without IP > 45 s); cycling reconnect...");
    esp_err_t err = esp_wifi_disconnect();
    if (err != ESP_OK) {
        schedule_wifi_reconnect();
    }
}

static void recovery_restart_cb(void *arg)
{
    (void)arg;
    if (s_resetting || s_prov_active) {
        return;
    }
    ESP_LOGW(TAG, "Restarting Wi-Fi stack after prolonged disconnect streak...");
    esp_err_t err = esp_wifi_start();
    if (err != ESP_OK && err != ESP_ERR_WIFI_CONN) {
        ESP_LOGE(TAG, "esp_wifi_start recovery failed: %s", esp_err_to_name(err));
        s_full_recovery_pending = false;
        schedule_wifi_reconnect();
    }
}

static void reconnect_timer_cb(void *arg)
{
    (void)arg;
    if (s_resetting || s_prov_active) {
        return;
    }
    emit_net_state(NET_LED_STATE_CONNECTING);
    ESP_LOGI(TAG, "Attempting Wi-Fi reconnect (streak=%" PRIu32 ")...", s_fail_streak);
    esp_err_t err = esp_wifi_connect();
    if (err != ESP_OK && err != ESP_ERR_WIFI_CONN) {
        ESP_LOGW(TAG, "esp_wifi_connect returned %s; rescheduling retry", esp_err_to_name(err));
        schedule_wifi_reconnect();
    }
}

static void schedule_wifi_reconnect(void)
{
    if (s_resetting || s_prov_active || !s_reconnect_timer) {
        return;
    }
    s_fail_streak++;

    /* Periodic full Wi-Fi stack recovery clears stuck PHY/channel state after router changes */
    if (s_fail_streak >= FULL_RECOVERY_FAIL_THRESHOLD && s_recovery_restart_timer) {
        s_fail_streak = 0U;
        s_full_recovery_pending = true;
        (void)esp_timer_stop(s_reconnect_timer);
        (void)esp_timer_stop(s_recovery_restart_timer);
        ESP_LOGW(TAG, "Prolonged outage; performing full Wi-Fi stop/start recovery cycle");
        if (esp_wifi_stop() == ESP_OK &&
            esp_timer_start_once(s_recovery_restart_timer, FULL_RECOVERY_STOP_DELAY_US) == ESP_OK) {
            emit_net_state(NET_LED_STATE_DISCONNECTED);
            return;
        }
        s_full_recovery_pending = false;
    }

    uint32_t delay_ms = add_jitter_ms(s_backoff_ms);
    (void)esp_timer_stop(s_reconnect_timer);
    ESP_LOGW(TAG, "Wi-Fi disconnected; retrying in %" PRIu32 " ms", delay_ms);
    if (esp_timer_start_once(s_reconnect_timer, (uint64_t)delay_ms * 1000ULL) == ESP_OK) {
        s_backoff_ms *= 2U;
        if (s_backoff_ms > RECONNECT_MAX_MS) {
            s_backoff_ms = RECONNECT_MAX_MS;
        }
    }
}

static void prov_timeout_cb(void *arg)
{
    (void)arg;
    ESP_LOGW(TAG, "Provisioning timed out after %u min. Reboot or hold button 3 s to restart.",
             (unsigned)PROV_TIMEOUT_MINUTES);
    network_prov_mgr_stop_provisioning();
}

static void post_prov_wifi_event_handler(void *arg, esp_event_base_t base,
                                         int32_t id, void *data)
{
    (void)arg;
    (void)data;
    if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_STA_START) {
            if (!s_full_recovery_pending) {
                s_backoff_ms = RECONNECT_BASE_MS;
                s_fail_streak = 0U;
            }
            s_full_recovery_pending = false;
            emit_net_state(NET_LED_STATE_CONNECTING);
            esp_err_t err = esp_wifi_connect();
            if (err != ESP_OK && err != ESP_ERR_WIFI_CONN) {
                schedule_wifi_reconnect();
            }
        } else if (id == WIFI_EVENT_STA_CONNECTED) {
            if (!s_wifi_connected && !s_prov_active && s_dhcp_stall_timer) {
                (void)esp_timer_stop(s_dhcp_stall_timer);
                (void)esp_timer_start_once(s_dhcp_stall_timer, DHCP_STALL_TIMEOUT_US);
            }
        } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
            if (s_dhcp_stall_timer) {
                (void)esp_timer_stop(s_dhcp_stall_timer);
            }
            s_wifi_connected = false;
            if (!s_resetting && !s_prov_active && !s_full_recovery_pending) {
                emit_net_state(NET_LED_STATE_DISCONNECTED);
                schedule_wifi_reconnect();
            }
        }
    }
}

static void register_post_prov_wifi_handler(void)
{
    if (!s_post_prov_registered) {
        ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                   &post_prov_wifi_event_handler, NULL));
        s_post_prov_registered = true;
    }
}

static void mask_passphrase(const uint8_t *pass, size_t max_len, char *out, size_t out_len)
{
    size_t len = strnlen((const char *)pass, max_len);
    if (len == 0U) {
        snprintf(out, out_len, "(none)");
        return;
    }
    if (len >= out_len) {
        len = out_len - 1U;
    }
    for (size_t i = 0; i < len; i++) {
        out[i] = '*';
    }
    if (len > 2U) {
        out[0] = (char)pass[0];
        out[len - 1U] = (char)pass[len - 1U];
    }
    out[len] = '\0';
}

static void sys_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == IP_EVENT) {
        if (id == IP_EVENT_STA_GOT_IP) {
            ip_event_got_ip_t *ev = (ip_event_got_ip_t *)data;
            ESP_LOGI(TAG, "Got IP Address: " IPSTR, IP2STR(&ev->ip_info.ip));
            s_wifi_connected = true;
            s_backoff_ms = RECONNECT_BASE_MS;
            s_fail_streak = 0U;
            s_full_recovery_pending = false;
            if (s_reconnect_timer) {
                (void)esp_timer_stop(s_reconnect_timer);
            }
            if (s_dhcp_stall_timer) {
                (void)esp_timer_stop(s_dhcp_stall_timer);
            }
            if (s_recovery_restart_timer) {
                (void)esp_timer_stop(s_recovery_restart_timer);
            }
            emit_net_state(NET_LED_STATE_CONNECTED);
            apply_low_latency_wifi_ps();
        } else if (id == IP_EVENT_STA_LOST_IP) {
            ESP_LOGW(TAG, "Lost IP Address (DHCP lease lost/NAK)");
            s_wifi_connected = false;
            emit_net_state(NET_LED_STATE_DISCONNECTED);
            if (!s_prov_active && s_dhcp_stall_timer) {
                (void)esp_timer_stop(s_dhcp_stall_timer);
                (void)esp_timer_start_once(s_dhcp_stall_timer, DHCP_STALL_TIMEOUT_US);
            }
        }
    } else if (base == PROTOCOMM_SECURITY_SESSION_EVENT) {
        if (id == PROTOCOMM_SECURITY_SESSION_SETUP_OK) {
            ESP_LOGI(TAG, "Provisioning secure session established.");
            s_pop_mismatch_cnt = 0;
        } else if (id == PROTOCOMM_SECURITY_SESSION_INVALID_SECURITY_PARAMS ||
                   id == PROTOCOMM_SECURITY_SESSION_CREDENTIALS_MISMATCH) {
            s_pop_mismatch_cnt++;
            ESP_LOGE(TAG, "Incorrect PoP / security mismatch (%d/%u)",
                     s_pop_mismatch_cnt, (unsigned)PROV_MAX_POP_MISMATCH);
            if (s_pop_mismatch_cnt >= (int)PROV_MAX_POP_MISMATCH) {
                ESP_LOGW(TAG, "Max PoP failures reached; stopping provisioning for security.");
                network_prov_mgr_stop_provisioning();
            }
        }
    } else if (base == NETWORK_PROV_EVENT) {
        switch (id) {
            case NETWORK_PROV_START:
                ESP_LOGI(TAG, "BLE Provisioning started.");
                emit_net_state(NET_LED_STATE_PROV_BLE);
                break;
            case NETWORK_PROV_WIFI_CRED_RECV: {
                wifi_sta_config_t *sta = (wifi_sta_config_t *)data;
                char masked[65];
                int ssid_len = (int)strnlen((const char *)sta->ssid, sizeof(sta->ssid));
                mask_passphrase(sta->password, sizeof(sta->password), masked, sizeof(masked));
                ESP_LOGI(TAG, "Received Wi-Fi credentials -> SSID: '%.*s' | Pass: %s",
                         ssid_len, (const char *)sta->ssid, masked);
                break;
            }
            case NETWORK_PROV_WIFI_CRED_FAIL: {
                network_prov_wifi_sta_fail_reason_t *reason =
                    (network_prov_wifi_sta_fail_reason_t *)data;
                ESP_LOGE(TAG, "Wi-Fi Provisioning Failed (%s). Resetting state machine for retry!",
                         (*reason == NETWORK_PROV_WIFI_STA_AUTH_ERROR) ?
                         "Authentication error / wrong password" : "AP not found");
                (void)network_prov_mgr_reset_wifi_sm_state_on_failure();
                break;
            }
            case NETWORK_PROV_WIFI_CRED_SUCCESS:
                ESP_LOGI(TAG, "Wi-Fi Provisioning Credentials Verified!");
                register_post_prov_wifi_handler();
                break;
            case NETWORK_PROV_END:
                if (s_prov_timeout_timer) {
                    (void)esp_timer_stop(s_prov_timeout_timer);
                    (void)esp_timer_delete(s_prov_timeout_timer);
                    s_prov_timeout_timer = NULL;
                }
                (void)esp_event_handler_unregister(PROTOCOMM_SECURITY_SESSION_EVENT, ESP_EVENT_ANY_ID,
                                                   &sys_event_handler);
                health_diag_log_heap("before_ble_deinit");
                network_prov_mgr_deinit();
                break;
            case NETWORK_PROV_DEINIT:
                s_prov_active = false;
                free_sec2_params();
                health_diag_log_heap("after_ble_deinit");
                emit_net_state(s_wifi_connected ? NET_LED_STATE_CONNECTED : NET_LED_STATE_CONNECTING);
                apply_low_latency_wifi_ps();
                break;
            default:
                break;
        }
    } else if (base == RMAKER_COMMON_EVENT) {
        if (id == RMAKER_EVENT_WIFI_RESET || id == RMAKER_EVENT_FACTORY_RESET) {
            network_manager_prepare_reset();
        }
    }
}

static esp_err_t read_factory_blob(const char *key, uint8_t **out_buf, size_t *out_len)
{
    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open_from_partition(CONFIG_ESP_RMAKER_FACTORY_PARTITION_NAME,
                                            CONFIG_ESP_RMAKER_FACTORY_NAMESPACE,
                                            NVS_READONLY, &handle);
    if (err != ESP_OK) {
        return err;
    }
    size_t len = 0;
    err = nvs_get_blob(handle, key, NULL, &len);
    if (err != ESP_OK || len == 0U) {
        nvs_close(handle);
        return ESP_ERR_NOT_FOUND;
    }
    uint8_t *buf = calloc(1, len);
    if (!buf) {
        nvs_close(handle);
        return ESP_ERR_NO_MEM;
    }
    err = nvs_get_blob(handle, key, buf, &len);
    nvs_close(handle);
    if (err != ESP_OK) {
        free(buf);
        return err;
    }
    *out_buf = buf;
    *out_len = len;
    return ESP_OK;
}

static uint32_t compute_sec2_pop_tag(const char *username, const char *pop)
{
    uint32_t hash = 2166136261UL;
    for (const char *p = username; p && *p; p++) {
        hash ^= (uint8_t)*p;
        hash *= 16777619UL;
    }
    hash ^= (uint8_t)':';
    hash *= 16777619UL;
    for (const char *p = pop; p && *p; p++) {
        hash ^= (uint8_t)*p;
        hash *= 16777619UL;
    }
    return hash;
}

static esp_err_t get_or_gen_sec2_params(const char *pop, network_prov_security2_params_t *out)
{
    uint8_t *salt = NULL;
    uint8_t *verifier = NULL;
    uint8_t *tag_buf = NULL;
    size_t salt_len = 0;
    size_t verifier_len = 0;
    size_t tag_len = 0;
    uint32_t expected_tag = compute_sec2_pop_tag(PROV_SEC2_USERNAME, pop);
    bool tag_matches = false;

    if (read_factory_blob(SEC2_TAG_KEY, &tag_buf, &tag_len) == ESP_OK && tag_len == sizeof(expected_tag)) {
        uint32_t stored_tag = 0;
        memcpy(&stored_tag, tag_buf, sizeof(stored_tag));
        tag_matches = (stored_tag == expected_tag);
    }
    free(tag_buf);

    if (tag_matches &&
        read_factory_blob(SEC2_SALT_KEY, &salt, &salt_len) == ESP_OK &&
        read_factory_blob(SEC2_VERIFIER_KEY, &verifier, &verifier_len) == ESP_OK) {
        ESP_LOGI(TAG, "Reusing verified Sec2 salt/verifier matching configured username/PoP");
    } else {
        ESP_LOGI(TAG, "Generating fresh Sec2 SRP6a salt/verifier for username='%s' & configured PoP",
                 PROV_SEC2_USERNAME);
        free(salt);
        free(verifier);
        salt = NULL;
        verifier = NULL;
        char *salt_c = NULL;
        char *verifier_c = NULL;
        int gen_ver_len = 0;
        esp_err_t err = esp_srp_gen_salt_verifier(PROV_SEC2_USERNAME, (int)strlen(PROV_SEC2_USERNAME),
                                                  pop, (int)strlen(pop),
                                                  &salt_c, (int)SEC2_SALT_LEN,
                                                  &verifier_c, &gen_ver_len);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_srp_gen_salt_verifier failed: %s", esp_err_to_name(err));
            return err;
        }
        salt = (uint8_t *)salt_c;
        verifier = (uint8_t *)verifier_c;
        salt_len = SEC2_SALT_LEN;
        verifier_len = (size_t)gen_ver_len;
        (void)esp_rmaker_factory_set(SEC2_SALT_KEY, salt, salt_len);
        (void)esp_rmaker_factory_set(SEC2_VERIFIER_KEY, verifier, verifier_len);
        (void)esp_rmaker_factory_set(SEC2_TAG_KEY, &expected_tag, sizeof(expected_tag));
    }

    s_sec2_salt = (const char *)salt;
    s_sec2_verifier = (const char *)verifier;
    out->salt = s_sec2_salt;
    out->salt_len = (uint16_t)salt_len;
    out->verifier = s_sec2_verifier;
    out->verifier_len = (uint16_t)verifier_len;
    return ESP_OK;
}

_Static_assert((sizeof(BOARD_PROV_NAME) - 1U) <= MAX_BLE_DEVNAME_LEN,
               "BOARD_PROV_NAME exceeds MAX_BLE_DEVNAME_LEN (29)");
_Static_assert((sizeof(BOARD_PROV_NAME) - 1U + 2U) <= BLE_LEGACY_ADV_MAX_BYTES,
               "BOARD_PROV_NAME exceeds 31-byte legacy BLE scan response");

static void build_service_name_and_pop(char *service_name, size_t svc_max, char *pop, size_t pop_max)
{
    strlcpy(service_name, BOARD_PROV_NAME, svc_max);

    /* Use fixed configured PoP (SRP6a salt/verifier tag check prevents reusing old random PoP) */
    strlcpy(pop, BOARD_PROV_POP, pop_max);
}

static void print_provisioning_qr(const char *service_name, const char *pop)
{
    char payload[160];
    snprintf(payload, sizeof(payload),
             "{\"ver\":\"%s\",\"name\":\"%s\",\"username\":\"%s\",\"pop\":\"%s\",\"transport\":\"ble\"}",
             PROV_QR_VERSION, service_name, PROV_SEC2_USERNAME, pop);

    ESP_LOGI(TAG, "============================================================");
    ESP_LOGI(TAG, "BLE Provisioning Ready (Security 2, Self-Claiming)");
    ESP_LOGI(TAG, "Device Name : %s (len=%u, <=31B scan resp OK)",
             service_name, (unsigned)strlen(service_name));
    ESP_LOGI(TAG, "PoP PIN     : %s", pop);
    ESP_LOGI(TAG, "Scan this QR code in the ESP RainMaker app:");
    esp_qrcode_config_t qr_cfg = ESP_QRCODE_CONFIG_DEFAULT();
    qr_cfg.max_qrcode_version = 6;
    (void)esp_qrcode_generate(&qr_cfg, payload);
    ESP_LOGI(TAG, "QR URL: %s?data=%s", QRCODE_BASE_URL, payload);
    ESP_LOGI(TAG, "============================================================");
}

void network_manager_register_state_cb(network_state_cb_t cb)
{
    s_state_cb = cb;
}

esp_err_t network_manager_init(void)
{
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }

    err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }

    esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&cfg);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }

    esp_timer_create_args_t rc_args = {
        .callback = reconnect_timer_cb,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "wifi_reconn_tm",
    };
    err = esp_timer_create(&rc_args, &s_reconnect_timer);
    if (err != ESP_OK) {
        return err;
    }

    esp_timer_create_args_t dhcp_args = {
        .callback = dhcp_stall_cb,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "dhcp_stall_tm",
    };
    err = esp_timer_create(&dhcp_args, &s_dhcp_stall_timer);
    if (err != ESP_OK) {
        return err;
    }

    esp_timer_create_args_t rec_args = {
        .callback = recovery_restart_cb,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "wifi_recov_tm",
    };
    err = esp_timer_create(&rec_args, &s_recovery_restart_timer);
    if (err != ESP_OK) {
        return err;
    }

    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, &sys_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(NETWORK_PROV_EVENT, ESP_EVENT_ANY_ID, &sys_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(RMAKER_COMMON_EVENT, ESP_EVENT_ANY_ID, &sys_event_handler, NULL));

    /* Pre-seed factory "random" bytes BEFORE esp_rmaker_node_init() spawns claim_task
     * so RainMaker internal randomness initialization never races. */
    if (esp_rmaker_factory_init() == ESP_OK) {
        uint8_t *existing_rnd = esp_rmaker_factory_get(RANDOM_NVS_KEY);
        size_t existing_len = existing_rnd ? esp_rmaker_factory_get_size(RANDOM_NVS_KEY) : 0U;
        if (!existing_rnd || existing_len < 4U) {
            uint8_t seed[RANDOM_SEED_BYTES];
            esp_fill_random(seed, sizeof(seed));
            (void)esp_rmaker_factory_set(RANDOM_NVS_KEY, seed, sizeof(seed));
        }
        free(existing_rnd);
    }

    return ESP_OK;
}

esp_err_t network_manager_start(void)
{
    network_prov_mgr_config_t mgr_cfg = {
        .scheme = network_prov_scheme_ble,
        /* ESP32-C3 is BLE-only silicon: use FREE_BLE to reclaim all BLE controller/host RAM */
        .scheme_event_handler = NETWORK_PROV_SCHEME_BLE_EVENT_HANDLER_FREE_BLE,
        .app_event_handler = NETWORK_PROV_EVENT_HANDLER_NONE,
        .network_prov_wifi_conn_cfg = {
            .wifi_conn_attempts = PROV_MAX_WIFI_RETRIES,
        },
        .mode = NETWORK_PROV_MODE_FULL,
    };

    esp_err_t err = network_prov_mgr_init(mgr_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "network_prov_mgr_init failed: %s", esp_err_to_name(err));
        return err;
    }

    bool provisioned = false;
    err = network_prov_mgr_is_wifi_provisioned(&provisioned);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "network_prov_mgr_is_wifi_provisioned failed: %s", esp_err_to_name(err));
        return err;
    }

    if (!provisioned) {
        char service_name[MAX_BLE_DEVNAME_LEN + 1U];
        char pop[POP_STR_SIZE];
        build_service_name_and_pop(service_name, sizeof(service_name), pop, sizeof(pop));

        err = get_or_gen_sec2_params(pop, &s_sec2_params);
        if (err != ESP_OK) {
            return err;
        }

        (void)network_prov_scheme_ble_set_service_uuid(s_ble_service_uuid);

        ESP_ERROR_CHECK(esp_event_handler_register(PROTOCOMM_SECURITY_SESSION_EVENT,
                                                   ESP_EVENT_ANY_ID, &sys_event_handler, NULL));

        s_prov_active = true;
        s_pop_mismatch_cnt = 0;
        emit_net_state(NET_LED_STATE_PROV_BLE);

        err = network_prov_mgr_start_provisioning(NETWORK_PROV_SECURITY_2,
                                                  (const void *)&s_sec2_params,
                                                  service_name, NULL);
        if (err != ESP_OK) {
            s_prov_active = false;
            free_sec2_params();
            (void)network_prov_mgr_deinit();
            emit_net_state(NET_LED_STATE_DISCONNECTED);
            ESP_LOGE(TAG, "network_prov_mgr_start_provisioning failed: %s", esp_err_to_name(err));
            return err;
        }

        print_provisioning_qr(service_name, pop);

        esp_timer_create_args_t to_args = {
            .callback = prov_timeout_cb,
            .arg = NULL,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "prov_timeout_tm",
        };
        if (esp_timer_create(&to_args, &s_prov_timeout_timer) == ESP_OK) {
            (void)esp_timer_start_once(s_prov_timeout_timer,
                                       (uint64_t)PROV_TIMEOUT_MINUTES * 60ULL * 1000000ULL);
        }
    } else {
        char next_name[MAX_BLE_DEVNAME_LEN + 1U];
        char next_pop[POP_STR_SIZE];
        build_service_name_and_pop(next_name, sizeof(next_name), next_pop, sizeof(next_pop));
        ESP_LOGI(TAG, "Device already provisioned; freeing BLE resources & starting Wi-Fi STA");
        ESP_LOGI(TAG, "Next-reset provisioning config -> name='%s' (len=%u) | user='%s' | pop='%s'",
                 next_name, (unsigned)strlen(next_name), PROV_SEC2_USERNAME, next_pop);
        ESP_LOGI(TAG, "Next-reset QR URL: %s?data={\"ver\":\"%s\",\"name\":\"%s\",\"username\":\"%s\",\"pop\":\"%s\",\"transport\":\"ble\"}",
                 QRCODE_BASE_URL, PROV_QR_VERSION, next_name, PROV_SEC2_USERNAME, next_pop);
        s_prov_active = false;
        health_diag_log_heap("before_ble_deinit");
        network_prov_mgr_deinit();
        register_post_prov_wifi_handler();
        emit_net_state(NET_LED_STATE_CONNECTING);
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
        ESP_ERROR_CHECK(esp_wifi_start());
    }

    return ESP_OK;
}

void network_manager_prepare_reset(void)
{
    s_resetting = true;
    if (s_reconnect_timer) {
        (void)esp_timer_stop(s_reconnect_timer);
    }
    if (s_dhcp_stall_timer) {
        (void)esp_timer_stop(s_dhcp_stall_timer);
    }
    if (s_recovery_restart_timer) {
        (void)esp_timer_stop(s_recovery_restart_timer);
    }
    if (s_prov_timeout_timer) {
        (void)esp_timer_stop(s_prov_timeout_timer);
    }
}

bool network_manager_is_wifi_connected(void)
{
    return s_wifi_connected;
}

bool network_manager_is_provisioning(void)
{
    return s_prov_active;
}

net_led_state_t network_manager_get_state(void)
{
    return s_net_state;
}
