# ESP RainMaker Classic — Reusable Engineering Reference (ESP32-C3 / XIAO)

> A verified, copy-ready guide for humans and AI agents building production **ESP RainMaker Classic** firmware on **ESP-IDF v6.0.1** and the **Seeed Studio XIAO ESP32C3**. Every API signature, Kconfig symbol, and hardware limit below was verified against official documentation, the ESP32-C3 datasheet/TRM, and upstream component source code (`espressif/esp_rainmaker` `v2.3.1`, `espressif/rmaker_common` `v1.13.1`, `espressif/network_provisioning` `v1.5.0`).

---

## 1. ESP RainMaker Classic vs. Neo

| Dimension | ESP RainMaker Classic | ESP RainMaker Neo |
| :--- | :--- | :--- |
| Firmware SDK | `espressif/esp_rainmaker` (`^2.3.1`) | `esp-rainmaker-neo-firmware` (ground-up rewrite) |
| Cloud Backend | Espressif Public Cloud (`api.rainmaker.espressif.com`) or managed private deployment | Fully open-source Apache 2.0 serverless stack deployed in your own AWS account |
| Shadow / State Model | Classic RainMaker node config/params & MQTT topics | Group-scoped named shadows (`params-<groupID>...`) & batched `hello` queries |
| Compatibility | Production-supported for existing fleets & Public RainMaker app/Alexa/REST API | **Not directly compatible** with Classic; no automated migration path |
| When to Choose | Hobby/eval on Public RainMaker, existing Classic apps & Apple Shortcuts REST flows | New commercial products owning their own AWS account end-to-end |

Reference: [ESP RainMaker Documentation](https://rainmaker.espressif.com/docs/get-started/) · [Espressif esp-rainmaker GitHub](https://github.com/espressif/esp-rainmaker)

---

## 2. Verified Toolchain & ESP-IDF v6.0.1 Stack

- **Native ESP-IDF v6.0.1** is strongly preferred over Arduino-ESP32 (`2.0.17` / `3.1.3`) because prebuilt `libesp_rainmaker.a` inside Arduino disables `CONFIG_ESP_RMAKER_LOCAL_CTRL_FEATURE_ENABLE` and prevents `menuconfig` tuning (NimBLE-only, `FREERTOS_HZ=1000`, rollback, optimization flags).
- **Local storage override pitfall:** When using EIM's `activate_idf_v6.0.1.sh`, `IDF_COMPONENT_LOCAL_STORAGE_URL` points to a local cache lacking `esp_rainmaker`. Always `unset IDF_COMPONENT_LOCAL_STORAGE_URL` before running `idf.py` (handled by `scripts/idf_env.sh`).
- **Compiler flags:** `-Os` (`CONFIG_COMPILER_OPTIMIZATION_SIZE=y`) plus `-Wall -Wextra -Werror` on all project components.
- **Core managed components (`main/idf_component.yml`):**
  ```yaml
  dependencies:
    idf: ">=5.1"
    espressif/esp_rainmaker: "^2.3.1"
    espressif/rmaker_common: ">=1.13.0"
    espressif/network_provisioning: ">=1.4.0"
    espressif/qrcode: "^0.1.0"
  ```
- **ESP-IDF v6.0 / mbedTLS v4.0 compatibility:** `esp_rainmaker v2.3.1` uses PSA Crypto (`psa_import_key` / `psa_mac_compute`) for HMAC-SHA512 self-claiming. Removed Kconfig symbols from IDF v5.x such as `CONFIG_FREERTOS_PLACE_FUNCTIONS_INTO_FLASH` must be omitted.

---

## 3. ESP32-C3 Kconfig Cheat Sheet (Single-Core RISC-V)

Do **not** blindly copy ESP32 (dual-core Xtensa) `sdkconfig.defaults` onto ESP32-C3:

| Concern | ESP32 (Dual-Core Xtensa) | ESP32-C3 (Single-Core RISC-V) |
| :--- | :--- | :--- |
| CPU Frequency | `CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_240=y` | `CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_160=y` |
| Task Watchdog | `CHECK_IDLE_TASK_CPU0=y` + `CPU1=y` | `CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0=y` only |
| Bluetooth Mode | `CONFIG_BTDM_CTRL_MODE_BLE_ONLY=y` | BLE-only silicon (`CONFIG_BT_CTRL_MODE_EFF=1`, NimBLE host) |
| Provisioning RAM Free Handler | `NETWORK_PROV_SCHEME_BLE_EVENT_HANDLER_FREE_BTDM` | `NETWORK_PROV_SCHEME_BLE_EVENT_HANDLER_FREE_BLE` |
| Claiming | Assisted Claiming only (`!IDF_TARGET_ESP32`) | **Self-Claiming** (`CONFIG_ESP_RMAKER_SELF_CLAIM=y`) supported! |
| Console Port | UART0 (CP2102 bridge) | `CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y` + `SECONDARY_NONE=y` |
| Rollback | `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y` | `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y` |

Verified RainMaker Classic Kconfig keys (IDF v6.0.1 + `esp_rainmaker v2.3.1`):
- `CONFIG_ESP_RMAKER_SELF_CLAIM=y` + `CONFIG_ESP_RMAKER_CLAIM_KEY_ECDSA=y`
- `CONFIG_ESP_RMAKER_ENABLE_CHALLENGE_RESPONSE=n` (**CRITICAL:** `esp_rmaker_core.c` returns `ESP_FAIL` at boot if both `SELF_CLAIM` and `ENABLE_CHALLENGE_RESPONSE` are enabled while unclaimed!)
- `CONFIG_ESP_RMAKER_FACTORY_RESET_REPORTING=y` + `CONFIG_ESP_RMAKER_USER_ID_CHECK=y` (**CRITICAL:** without `FACTORY_RESET_REPORTING`, `esp_rmaker_core.c` skips `esp_rmaker_reset_user_node_mapping()` on factory reset, leaving the node bound to the old RainMaker account!)
- `CONFIG_ESP_RMAKER_USE_NVS=y`
- ESP32-C3 simultaneous BLE + Wi-Fi + TLS heap tuning: `CONFIG_ESP_WIFI_SOFTAP_SUPPORT=n`, `CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM=6`, `CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM=16`, `CONFIG_ESP_WIFI_DYNAMIC_TX_BUFFER_NUM=16`, `CONFIG_LWIP_TCPIP_RECVMBOX_SIZE=16`, `CONFIG_BT_NIMBLE_MAX_CONNECTIONS=1`, `CONFIG_BT_NIMBLE_MSYS_1_BLOCK_COUNT=8`, `CONFIG_BT_NIMBLE_MSYS_2_BLOCK_COUNT=12`, `CONFIG_BT_NIMBLE_TASK_STACK_SIZE=3584` (keeps `MBEDTLS_SSL_IN_CONTENT_LEN=16384` + `DYNAMIC_BUFFER=y` for OTA/AWS compatibility).
- `CONFIG_ESP_RMAKER_LOCAL_CTRL_AUTO_ENABLE=y` (replaces deprecated `LOCAL_CTRL_ENABLE`)
- `CONFIG_ESP_RMAKER_LOCAL_CTRL_SECURITY_1=y` + `CONFIG_ESP_PROTOCOMM_SUPPORT_SECURITY_VERSION_1=y`
- `CONFIG_ESP_PROTOCOMM_SUPPORT_SECURITY_VERSION_2=y` (for BLE provisioning Sec2 + PoP)
- `CONFIG_ESP_RMAKER_MQTT_PORT_443=y`, `CONFIG_ESP_RMAKER_MQTT_KEEP_ALIVE_INTERVAL=60`, `CONFIG_ESP_RMAKER_MQTT_TCP_KEEPALIVE_ENABLE=y`, `CONFIG_ESP_RMAKER_MQTT_NETWORK_TIMEOUT_MS=10000`
- `CONFIG_ESP_RMAKER_OTA_AUTOFETCH=y`, `CONFIG_ESP_RMAKER_OTA_PROGRESS_SUPPORT=y`, `CONFIG_ESP_RMAKER_OTA_ROLLBACK_WAIT_PERIOD=90`
- `CONFIG_ESP_RMAKER_USE_CERT_BUNDLE=y` + `CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_DEFAULT_CMN=y`
- mbedTLS heap savings: `CONFIG_MBEDTLS_DYNAMIC_BUFFER=y`, `CONFIG_MBEDTLS_DYNAMIC_FREE_CONFIG_DATA=y`, `CONFIG_MBEDTLS_DYNAMIC_FREE_CA_CERT=y`, `CONFIG_MBEDTLS_SSL_KEEP_PEER_CERTIFICATE=n`
- Stack sizing verified on RainMaker + SRP + QR + NVS: `CONFIG_ESP_SYSTEM_EVENT_TASK_STACK_SIZE=4096`, `CONFIG_ESP_MAIN_TASK_STACK_SIZE=4608`, `CONFIG_FREERTOS_TIMER_TASK_STACK_DEPTH=4096`, `CONFIG_LWIP_TCPIP_TASK_STACK_SIZE=4096`, `CONFIG_ESP_RMAKER_WORK_QUEUE_TASK_STACK=6144`, `CONFIG_ESP_RMAKER_LOCAL_CTRL_STACK_SIZE=6144`.

---

## 4. Self-Claiming vs. Assisted Claiming on ESP32-C3

| Criterion | Self-Claiming (`CONFIG_ESP_RMAKER_SELF_CLAIM=y`) | Assisted Claiming (`CONFIG_ESP_RMAKER_ASSISTED_CLAIM=y`) |
| :--- | :--- | :--- |
| Hardware Requirement | Factory-fused 16-byte `ESP_EFUSE_OPTIONAL_UNIQUE_ID` (present on ESP32-C3/S2/S3) | BLE hardware (no eFuse secret needed) |
| Cryptographic Flow | After Wi-Fi connects, device signs HMAC-SHA512 challenge (PSA Crypto in IDF v6.0) & fetches X.509 cert directly from `https://esp-claiming.rainmaker.espressif.com` | Mobile app proxies CSR/cert over BLE before Wi-Fi connects |
| Public RainMaker Quota | **Avoids the 5-node Assisted Claiming user quota** (root-of-trust tied to chip eFuse) | Bound to Public RainMaker's strict 5-node per-user limit |
| Admin / OTA Ownership | Primary user who pairs the node automatically becomes admin and can trigger dashboard OTA (`esp_rmaker_core.h`) | User who assists claiming |
| BLE QR Provisioning | Seamless on iOS & Android: app sends Wi-Fi creds + user-node mapping over BLE Sec2; device self-claims immediately after getting IP | Seamless over BLE, slightly longer BLE handshake |
| Caveat / Defense | Requires internet reachability on the router after provisioning; if `claim_verify` fails, local relay/button control MUST continue working and firmware logs a clear `RMAKER_EVENT_CLAIM_FAILED` diagnostic | Can hit `"User does not have available quota"` after 5 nodes/resets |

**Decision for Smart Plug C3:** **Self-Claiming (`CONFIG_ESP_RMAKER_SELF_CLAIM=y`)** with **ECDSA P-256** (`CONFIG_ESP_RMAKER_CLAIM_KEY_ECDSA=y`) and **BLE Security 2 QR Provisioning**.

---

## 5. BLE Provisioning Naming & 31-Byte Payload Rules

Legacy BLE advertising limits both primary `ADV_IND` and `SCAN_RSP` packets to **31 bytes each**:
- **Primary `ADV_IND`:** Flags (`3 B`) + 128-bit RainMaker UUID `b4df5a1c-3f6b-f4bf-ea4a-820304901a02` (`18 B`) = `21 B` (safe margin: `10 B`).
- **Scan Response `SCAN_RSP`:** Verified constraint from `network_provisioning/scheme_ble.h`:
  `(mfg_data_len + 2) < 31 - (device_name_length + 2)`
- **App discovery rule:** ESP RainMaker iOS and Android apps scan for the **`PROV_`** prefix. Avoid spaces, punctuation other than `_`, or long names.
- **Chosen format:** static `PROV_Smart_Plug` (**15 chars**, exact case, zero spaces, no MAC hex suffix).
  - Verified against `protocomm_ble.h` (`MAX_BLE_DEVNAME_LEN = 29`) and `network_provisioning/src/scheme_ble.c`: with custom `mfg_data` omitted (`NULL`), the scan response holds `15 + 2 = 17 B` out of `31 B` (**`14 B` spare**). Compile-time `_Static_assert` guards both limits.
  - *(Note: Even if adding the optional 12-byte Espressif `"Nova"` `mfg_data` later, `(12 + 2) + (15 + 2) = 31 B` hits the exact limit, so keep `mfg_data = NULL` for headroom.)*
- **PoP Configuration & Security 2 (SRP6a) Cache Guard:**
  - Configurable via `BOARD_PROV_NAME` and `BOARD_PROV_POP` in `components/board_config/include/board_config.h` (currently fixed `"12345678"` for bench convenience — **security note:** replace with unique per-device CSPRNG PoP before commercial/field deployment).
  - An FNV-1a `sec2_tag` hash of `"<username>:<pop>"` stored in `fctry` NVS ensures cached SRP6a `sec2_salt`/`sec2_verifier` blobs are **never reused** if `BOARD_PROV_POP` changes; mismatch forces fresh `esp_srp_gen_salt_verifier()`.
- **QR JSON payload (Security 2, `95 B` — fits QR Version 6 capacity `134 B`):**
  ```json
  {"ver":"v1","name":"PROV_Smart_Plug","username":"wifiprov","pop":"<BOARD_PROV_POP>","transport":"ble"}
  ```
  Print with `max_qrcode_version = 6` plus the clickable `https://rainmaker.espressif.com/qrcode.html?data=...` URL.

---

## 6. Seeed Studio XIAO ESP32C3 Pinout & Boot-Glitch Safety

Verified against [Seeed Studio XIAO ESP32C3 Wiki](https://wiki.seeedstudio.com/XIAO_ESP32C3_Getting_Started/) and the [ESP32-C3 Datasheet](https://www.espressif.com/sites/default/files/documentation/esp32-c3_datasheet_en.pdf) (`IO_MUX` Reset State Table & Power-Up Glitches Table).

**Note:** XIAO ESP32C3 has **no onboard user-controllable LED** (only an amber battery-charging indicator). An external LED + series resistor is required for status feedback.

| XIAO Pin | Alias | GPIO | Power Domain | Reset State | Power-Up Glitch | Max Drive | Safety Verdict |
| :---: | :--- | :---: | :--- | :--- | :--- | :---: | :--- |
| `D0` | A0 | `GPIO2` | `VDD3P3_RTC` | Strapping | — | 20 mA | **Avoid** — strapping pin (external pull-down prevents boot) |
| **`D1`** | A1 | **`GPIO3`** | `VDD3P3_RTC` | `1` (IE=1, High-Z) | **None** | 10 mA (nom.) / `CAP_3` | **Safe — Relay Output (Active-Low)** (`LOW`=ON, `HIGH`=OFF; preload `HIGH` before output enable) |
| `D2` | A2 | `GPIO4` | `VDD3P3_RTC` | `1` (IE=1, High-Z) | **None** | 20 mA | Unused (never initialized or driven; JTAG `MTMS` spare) |
| `D3` | A3 | `GPIO5` | `VDD3P3_RTC` | `1` (IE=1, High-Z) | **None** | 20 mA | Unused (never initialized or driven; JTAG `MTDI` spare) |
| `D4` | SDA | `GPIO6` | `VDD3P3_CPU` | `1*` (JTAG `MTCK` WPU) | 5 ns low | 20 mA | Unused (never initialized or driven) |
| `D5` | SCL | `GPIO7` | `VDD3P3_CPU` | `1*` (JTAG `MTDO` WPU) | **None** | 20 mA | Unused / spare |
| `D6` | TX | `GPIO21` | `VDD3P3_CPU` | `U0TXD` | Boot chatter | 20 mA | **Avoid** — outputs ROM boot chatter |
| **`D7`** | RX | **`GPIO20`** | `VDD3P3_CPU` | `U0RXD` | 5 ns low | **20 mA (`CAP_2`)** | **Safe for LED only (under USB Serial/JTAG console)** — call `gpio_reset_pin(GPIO_NUM_20)` + verify `MCU_SEL == PIN_FUNC_GPIO (1)` before/after `ledc_channel_config()`. Never use for relays. |
| `D8` | SCK | `GPIO8` | `VDD3P3_CPU` | Strapping | — | 20 mA | **Avoid** — strapping pin (must be HIGH for download boot) |
| `D9` | MISO/`BOOT` | `GPIO9` | `VDD3P3_CPU` | Strapping + WPU | — | 20 mA | **Keep untouched** — onboard `BOOT` / download-mode pin |
| **`D10`** | MOSI | **`GPIO10`** | `VDD3P3_CPU` | `3` (IE=1, **WPU=1**) | 5 ns low | 20 mA | **Safe — Push Button / SPST** (internal pull-up active at reset; adjacent to `GND`) |
| USB-C | D-/D+ | `18`/`19` | USB | USB Serial/JTAG | 50 µs WPU (18) | — | **Never touch** — native flash/console/JTAG |

---

## 7. Verified RainMaker Classic APIs Used in Smart Plug

- **Device creation:** `esp_rmaker_device_create("Smart-Plug", ESP_RMAKER_DEVICE_SOCKET, priv)` (note: `esp_rmaker_standard_devices.h` only ships helpers for switch/lightbulb/fan/temp_sensor, so use `esp_rmaker_device_create` + `esp_rmaker_name_param_create` + `esp_rmaker_power_param_create` + `esp_rmaker_device_assign_primary_param` for `ESP_RMAKER_DEVICE_SOCKET`).
- **Custom `LED Brightness` slider (non-light type):** Pass `type = NULL` (never `esp.param.brightness`, so Alexa treats the node strictly as a smart plug rather than a dimmable light), bounds `0..100` step `10`, `ESP_RMAKER_UI_SLIDER`, flags `PROP_FLAG_READ | PROP_FLAG_WRITE | PROP_FLAG_PERSIST`, default `30`. Map through gamma-2.5 LUT `{0, 3, 18, 50, 104, 181, 285, 420, 586, 787, 1023}` onto 10-bit LEDC (`5 kHz`, max clamped at `1023` to avoid ESP32-C3 `2^n` overflow).
- **Custom dropdown (`Power-On Behavior`):**
  ```c
  static const char *s_power_on_opts[] = {"Restore Last State", "Always OFF", "Always ON"};
  esp_rmaker_param_t *p = esp_rmaker_param_create(
      "Power-On Behavior", ESP_RMAKER_PARAM_MODE,
      esp_rmaker_str(s_power_on_opts[0]), PROP_FLAG_READ | PROP_FLAG_WRITE);
  esp_rmaker_param_add_valid_str_list(p, s_power_on_opts, 3);
  esp_rmaker_param_add_ui_type(p, ESP_RMAKER_UI_DROPDOWN);
  ```
- **Timed control via native Schedules (no custom Countdown param):** `Smart-Plug` keeps its schema minimal (`Name`, primary `Power`, `Power-On Behavior`, and `LED Brightness`). Wall-clock/recurring timers use native RainMaker `esp_rmaker_schedule_enable()` (`Asia/Kolkata`) and Alexa timers/routines cleanly without extra firmware timer state.
- **Timezone:** Call `esp_rmaker_timezone_service_enable()`, and if `esp_rmaker_time_get_timezone()` returns `NULL` (first boot / no user override), call `esp_rmaker_time_set_timezone("Asia/Kolkata")`.
- **OTA + Rollback:** `esp_rmaker_ota_enable_default()` checks `ESP_OTA_IMG_PENDING_VERIFY` and calls `esp_ota_mark_app_valid_cancel_rollback()` on `RMAKER_MQTT_EVENT_CONNECTED` (or rolls back after `CONFIG_ESP_RMAKER_OTA_ROLLBACK_WAIT_PERIOD = 90 s` on failure).
- **Strict init sequence:**
  1. `nvs_flash_init()` (with `NO_FREE_PAGES` / `NEW_VERSION_FOUND` auto-erase)
  2. `state_store_init()` + `hw_driver_init()` (apply `Power-On Behavior` & drive relay GPIO **before** Wi-Fi/BLE)
  3. `switch_engine_init()` (instant local control before cloud starts)
  4. `network_manager_init()` (`esp_event_loop`, `esp_netif`, `esp_wifi_init`)
  5. `rmaker_bridge_init_and_start()` (`esp_rmaker_node_init`, devices, services, `esp_rmaker_start`)
  6. `network_manager_start()` (BLE Sec2 provisioning if unprovisioned, else `network_prov_mgr_deinit()` + `esp_wifi_start()`)
  7. `health_diag_start_monitor()`

- **Verified Classic Cloud REST API (for Alexa / Apple Shortcuts, no credentials stored):**
  - `POST https://api.rainmaker.espressif.com/v1/login2` (login & refresh token flow)
  - `GET /v1/user/nodes`, `/v1/user/nodes/config?node_id=<id>`, `/v1/user/nodes/params?node_id=<id>`
  - `PUT /v1/user/nodes/params?node_id=<id>` with body `{"Smart-Plug":{"Power":true}}` (`HTTP 200`, ~870–900 ms end-to-end RTT observed on prior node)

---

## 8. Production Smart Plug Edge Cases & Engineering Defenses

| Category | Failure Mode | Exact Firmware Defense |
| :--- | :--- | :--- |
| **Single-Core Scheduling** | Wi-Fi/LwIP/TLS/NimBLE crypto bursts starve button response, LED animation, or TWDT on Core 0 | Strict FreeRTOS priorities: `switch_eng=6` (interrupt-driven, sleeps when idle), `rmaker_sync=4`, `led_anim=3` (LEDC hardware fades/timer-driven), `nvs_persist=2`, `health_diag=1`; zero busy loops; zero blocking calls in ISRs/`esp_timer` callbacks; TWDT monitors Idle CPU0 + `health_diag` (`10 s` timeout). |
| **Wi-Fi Resilience** | Router power outage > MCU boot, AP channel change, low RSSI | Exponential backoff (`1 s → 2 s → 4 s → 8 s → 16 s → 30 s` + ±25% random jitter via `esp_random()` to prevent retry storms) + periodic full Wi-Fi reset cycle (`esp_wifi_stop()`/`start()`) after prolonged failures. |
| **DHCP Stall / Lost IP** | Associated at L2 without IPv4 lease or lease NAK | Handle `IP_EVENT_STA_LOST_IP` + 45 s DHCP-stall `esp_timer` forcing clean `esp_wifi_disconnect()` + backoff reconnect. |
| **Half-Open / Zombie MQTT** | Broker drop leaves dead TCP socket appearing open | `CONFIG_ESP_RMAKER_MQTT_KEEP_ALIVE_INTERVAL=60`, `TCP_KEEPALIVE_ENABLE=y`, `NETWORK_TIMEOUT_MS=10000` (port 443 TLS ALPN). |
| **SNTP Sync Stalls** | TLS/schedule blocked waiting for NTP when offline | `enable_time_sync = false` in `esp_rmaker_config_t`; schedules/OTA sync SNTP asynchronously; default TZ `"Asia/Kolkata"` applied only if unset. |
| **Low Latency vs. Thermals** | `WIFI_PS_NONE` draws ~75 mA average (~0.25 W) vs ~25 mA in modem sleep on compact 21×17.5 mm XIAO C3 (5–15 °C rise) | Enable `WIFI_PS_NONE` strictly post-provisioning (`!s_prov_active && s_wifi_connected`), and monitor internal ESP32-C3 die temperature (`driver/temperature_sensor.h`) every 60 s in `health_diag`. |
| **BLE Coexistence & Cached Peripherals** | Wi-Fi + BLE RF contention; iOS stale GATT cache; wrong Wi-Fi creds; 30 min timeout; leaked BLE RAM | Keep modem sleep active during provisioning; reset Wi-Fi SM after 3 auth/AP-not-found errors (`network_prov_mgr_reset_wifi_sm_state_on_failure()`); 30 min timeout timer; cap PoP mismatches (`5`); `FREE_BLE` + `network_prov_mgr_deinit()` immediately frees BLE stack RAM post-provisioning; log heap delta. |
| **Relay Boot Glitch & Chatter** | Transient HIGH/LOW pulse at boot; contact welding from rapid MQTT/button spam | Preload `gpio_set_level()` (`HIGH` for active-low OFF) + `GPIO_DRIVE_CAP_3` *before* `gpio_config()`; High-Z reset pin (`GPIO3`/`D1`) supports external 10 kΩ pull-up for active-low relays; **500 ms minimum relay anti-chatter cooldown** in `hw_driver` with trailing-edge deferred application so the final desired state is never lost! |
| **Power-On Surge / Brownout** | Inductive spikes trigger brownout reset; simultaneous grid-restore surge | Configurable `Power-On Behavior` (`Restore Last State` default, `Always OFF`, `Always ON`) persisted in NVS and applied pre-Wi-Fi; log `ESP_RST_BROWNOUT` prominently on boot. |
| **Flash Wear & Corrupt NVS** | Rapid switching wears flash; power cut mid-compaction corrupts NVS | O(1) static RAM mirror, write-on-change (`new != persisted`), 750 ms debounced deferred commit in `nvs_persist` task; auto-erase/recover on `ESP_ERR_NVS_NO_FREE_PAGES` / `ESP_ERR_NVS_NEW_VERSION_FOUND`. |
| **Step 2 ("Wi-Fi Connecting") Provisioning Failure** | Simultaneous NimBLE + default Wi-Fi (`32 RX/TX`) + SoftAP + Self-Claim TLS squeezes C3 heap (`~60 KB` / `51 KB` blk); Indian ISP routers (Jio/Airtel/ACT) with WPA2/WPA3 transition or band-steering can cause transient auth retries; `autostop=30 s` keeps BLE alive after IP acquisition | Tuned Wi-Fi/NimBLE/LwIP buffers + disabled `SOFTAP_SUPPORT` (reclaims ~35–45 KB contiguous SRAM); bumped `PROV_MAX_WIFI_RETRIES=5`; kept `ALL_CHANNEL_SCAN=y`, `NETWORK_PROV_AUTOSTOP_TIMEOUT=30` (iOS safe), default `pmf_cfg` (`capable=true, required=false`); reset provisioning SM cleanly on `NETWORK_PROV_WIFI_CRED_FAIL`. Note: separate 2.4 GHz/5 GHz SSIDs if router band-steering interferes. |
| **Factory Reset Account Lock-In** | `CONFIG_ESP_RMAKER_FACTORY_RESET_REPORTING=n` (default) causes `esp_rmaker_core.c` to skip `esp_rmaker_reset_user_node_mapping()` during factory reset | Enabled `FACTORY_RESET_REPORTING=y` + `USER_ID_CHECK=y`, use `esp_rmaker_factory_reset(2, 3)` (non-zero delay transmits MQTT unlink while online before NVS erase & reboot), and attached **both** `D9`/`GPIO9` (`BOOT`, dedicated reset) and `D10`/`GPIO10` (toggle + reset) post-boot safely. |
| **USB Serial/JTAG Unplugged** | Native USB-C disconnected on 5 V AC-DC supply stalls `ESP_LOG` or causes `linenoise` REPL to spin at 100% CPU | Verified in IDF v6.0.1 `usb_serial_jtag_vfs.c`: `write()` returns `-1` immediately when `!usb_serial_jtag_is_connected()`, and `TX_FLUSH_TIMEOUT_US` fails fast at `50 ms`. **Avoid `esp_rmaker_console_init()`** (hijacks UART0 when `USE_REPL=n`, spins `linenoise` on `-1` when `USE_REPL=y`). Use a custom `usj_cli` task that sleeps `250 ms` whenever `!usb_serial_jtag_is_connected()` (0% CPU when unplugged). |
| **Indicator LED Priority & Pairing Detection (`D7`/`GPIO20`, `5 kHz` 10-bit PWM)** | Multiple tasks updating LED priority can race on single-core preemption; RainMaker Classic does **not** push cloud-side app removals to the device; low green-LED duty needs gamma correction; dim user slider must not hide Wi-Fi drops | Priority-ordered mutex-guarded arbiter (`s_ui_mutex` in `app_main.c`): `10 s` reset (`80 ms`, `1023/1023`) > `3 s` reset (`250 ms`, `1023/1023`) > BLE prov or `!paired` (`500 ms` ON / `500 ms` OFF, `1023/1023`) > Wi-Fi disconnected/connecting (`2000 ms` ON / `2000 ms` OFF, fixed `512/1023` ~50%) > Relay ON (gamma-2.5 `LED Brightness` LUT, default `30%`→`50/1023`) / OFF (`0/1023`). Max duty clamped at `1023` (never `1024`). Pairing uses official `esp_rmaker_user_node_mapping_get_state()` + `RMAKER_EVENT_USER_NODE_MAPPING_DONE` / `_RESET` / `FACTORY_RESET`. *(Note: upstream `esp_rmaker_user_mapping.c:198` writes `USER_RESET_ID` into `USER_ID_NVS_NAME` after a non-erasing mapping reset, so full factory reset is the guaranteed NVS clear path.)* |
| **ESP32-C3 `U0RXD` Mux (`D7`/`GPIO20`)** | `GPIO20` boots attached to `U0RXD` (`MCU_SEL=0`) | Valid under `CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y` + `SECONDARY_NONE=y`: call `gpio_reset_pin(GPIO_NUM_20)`, disable pulls, preload OFF level, set `CAP_2`, and verify `REG_GET_FIELD(GPIO_PIN_MUX_REG[GPIO_NUM_20], MCU_SEL) == PIN_FUNC_GPIO (1)` before & after `ledc_channel_config()`. |
| **Offline-to-Online Sync & Echo Loops** | `esp_rmaker_param_update_and_report()` clears `VALUE_CHANGE` even when MQTT is offline; core unregisters initial `MQTT_CONNECTED` handler | Maintain `dirty_cloud` per device in `device_registry`; `rmaker_bridge` flushes all dirty states on `RMAKER_EVENT_STARTED` and every `RMAKER_MQTT_EVENT_CONNECTED`, serialized via `s_rmaker_api_mutex`. Never clear `dirty_cloud` on non-cloud writes while offline. |
| **False Toggle on Long-Press** | Short-press firing at press-down triggers relay before 3 s / 10 s reset hold | Momentary mode triggers toggle **only** on clean release `< 3000 ms`; 3 s/10 s hold locks out toggle and drives distinct LED feedback without chattering the relay. |
