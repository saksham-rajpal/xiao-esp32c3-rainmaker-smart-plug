# Audit & Changelog — ESP RainMaker Smart Plug (XIAO ESP32C3)

Engineering log summarizing audited bug fixes, core design defenses, verified build/runtime metrics, and roadmap items. All device-specific identifiers use generic placeholders (`<YOUR_NODE_ID>`, `/dev/cu.usbmodem*`).

---

## 1. Core Robustness Defenses (`BUG-01`–`BUG-12`)

Built into the firmware from the first commit:

- **BUG-01:** Never blink the AC relay for reset-hold feedback — all cues run solely on the dedicated status LED (`D7` / `GPIO20`).
- **BUG-02:** Clamp `pdMS_TO_TICKS(5)` to minimum `1` tick to prevent busy-loop watchdog starvation.
- **BUG-03:** Arm/stop the deferred NVS commit timer strictly inside `s_ram_mutex` in `state_store`.
- **BUG-04:** Release `s_flash_io_mutex` only after a successful `pdTRUE` take during factory-reset suspend.
- **BUG-05:** Serialize `esp_rmaker_param_*` calls behind `s_rmaker_api_mutex` (strict lock ordering after releasing `device_registry` mutex).
- **BUG-06:** Only clear `dirty_cloud` when `ctx->src == ESP_RMAKER_REQ_SRC_CLOUD` or `esp_rmaker_is_mqtt_connected()`.
- **BUG-07:** Use bounded `%.*s` (`strnlen`) when logging `sta->ssid[32]`.
- **BUG-08:** Free Sec2 SRP buffers in `NETWORK_PROV_DEINIT` and error paths, validate cached Sec2 salt/verifier via FNV-1a `"sec2_tag"`, reschedule backoff on sync `esp_wifi_connect()` error, handle `IP_EVENT_STA_LOST_IP` + 45 s DHCP stall timer, and cap QR generation at `max_qrcode_version = 6`.
- **BUG-09:** Size `sys_evt` (`4096 B`) and `main` (`4608 B`) stacks cleanly for `network_prov_mgr_deinit`, `nvs_commit`, `esp_srp`, and `qrcode`.
- **BUG-10:** Enforce runtime validation of channel `id == index`, NVS key length `1..15`, valid output GPIOs, and duplicate pins/keys/names.
- **BUG-11:** Include `<esp_rmaker_mqtt.h>` explicitly and omit removed ESP-IDF v6.0 Kconfig symbols (`FREERTOS_PLACE_FUNCTIONS_INTO_FLASH`).
- **BUG-12:** Compile all project components with `-Os` (`CONFIG_COMPILER_OPTIMIZATION_SIZE=y`) and `-Wall -Wextra -Werror`.

---

## 2. ESP32-C3 Audit Bug Tracker

| Bug ID | File / Component | Root Cause | Fix Applied | Status |
| :--- | :--- | :--- | :--- | :--- |
| **C3-BUG-01** | `hw_driver.c` | `ESP_LOGD` ran while holding `s_relay_mutex`; `led_anim` stack tight at `2560 B` on RISC-V | Moved logging outside mutex; raised `led_anim` stack to `3072 B` | Verified |
| **C3-BUG-06** | `device_registry.c` | Releasing `s_reg_mutex` before `hw_driver_set()` / `state_store_notify_*()` risked RAM vs. GPIO vs. NVS inversion on single-core preemption | Held `s_reg_mutex` across fast RAM-only updates; released before UI/sync callbacks | Verified |
| **C3-BUG-09** | `rmaker_bridge.c` | Enabling timezone service before setting default `"Asia/Kolkata"` omitted it from initial config report | Applied default timezone *before* `esp_rmaker_timezone_service_enable()` | Verified |
| **C3-BUG-13** | `network_manager.c` | Background `claim_task` seeds `"random"` in `fctry` concurrently with provisioning setup | Called `esp_rmaker_factory_init()` and pre-seeded `"random"` *before* `esp_rmaker_node_init()` | Verified |
| **C3-BUG-14** | `sdkconfig.defaults` | `ENABLE_CHALLENGE_RESPONSE=y` is rejected by `esp_rmaker_core.c` alongside `SELF_CLAIM=y` on unclaimed nodes | Set `CONFIG_ESP_RMAKER_ENABLE_CHALLENGE_RESPONSE=n` | Verified |
| **C3-BUG-15** | `app_main.c`, `health_diag.c` | `esp_rmaker_console_init()` hijacks UART0 (`GPIO20`/`21`) without `USE_REPL`, or busy-loops `linenoise` at 100% CPU when USB-C is unplugged | Replaced with USB-aware `usj_cli` task sleeping `250 ms` when `!usb_serial_jtag_is_connected()` | Verified |
| **C3-BUG-16** | `sdkconfig.defaults`, `switch_engine.c`, `rmaker_bridge.c` | Unset `FACTORY_RESET_REPORTING` skipped MQTT user-node mapping reset during factory reset | Enabled `FACTORY_RESET_REPORTING=y` + `USER_ID_CHECK=y`; used `esp_rmaker_factory_reset(2, 3)` and safe relay OFF | Verified |
| **C3-BUG-17** | `sdkconfig.defaults`, `network_manager.c` | Simultaneous NimBLE + default Wi-Fi + SoftAP + Self-Claiming TLS squeezed C3 heap during Step 2 provisioning | Disabled `SOFTAP_SUPPORT`, tuned Wi-Fi (`6/16/16`), LwIP (`16`), NimBLE (`1 conn`, `8/12 msys`, `3584 B` host stack); raised Wi-Fi retries to `5` | Verified (`+14.3 KB` contiguous heap) |
| **C3-BUG-18** | `board_config.h`, `switch_engine.c` | Onboard `BOOT` (`D9`/`GPIO9`) unused when no external button is wired | Configured `GPIO9` post-boot as dedicated reset-only button (`3 s` Wi-Fi / `10 s` Factory+Unlink); ROM download mode intact | Verified |
| **C3-BUG-19** | `hw_driver.c` | `GPIO20` (`D7`) boots muxed as `U0RXD` in `IO_MUX` | Called `gpio_reset_pin()`, disabled pulls, preloaded OFF, enforced/verified `MCU_SEL == PIN_FUNC_GPIO (1)` before and after `ledc_channel_config()`, set `GPIO_DRIVE_CAP_2` | Verified |
| **C3-BUG-20** | `health_diag.c`, `app_main.c`, `board_config.c` | Potential circular `health_diag`→`rmaker_bridge` dep; unsynchronized LED priority writes; false `[UART0 HAZARD]` warning for deliberate `D7` LED | Read `esp_rmaker_user_node_mapping_get_state()` directly in `health_diag`; serialized LED arbitration under `s_ui_mutex`; scoped informational log for `GPIO20` LED under USB Serial/JTAG | Verified |
| **C3-BUG-21** | `board_config/*`, `hw_driver/*`, `state_store/*`, `device_registry/*`, `rmaker_bridge/*`, `health_diag/*`, `CMakeLists.txt`, `app_main.c` | Low brightness on green LED needed smooth gamma dimming; Alexa must treat device strictly as a plug; Wi-Fi drops must stay visible even when LED slider is dimmed | Upgraded LEDC to 10-bit `5 kHz` (`max=1023`) with gamma-2.5 LUT `{0,3,18,50,104,181,285,420,586,787,1023}`, fixed `512/1023` Wi-Fi disconnect blink, added custom `LED Brightness` slider (`type=NULL`, `0–100` step `10`, default `30`, `PROP_FLAG_PERSIST`), and finalized `Smart-Plug` / `PROV_Smart_Plug` naming. *(Note: `W esp_rmaker_device: No write callback` on subsequent boots is benign when `PROP_FLAG_PERSIST` restores before `add_bulk_cb`; `state_store` restores `plug_1_bri` at boot without redundant NVS writes.)* | Verified |

---

## 3. Verified Build & Runtime Metrics (ESP-IDF v6.0.1, `-Os`, `-Wall -Wextra -Werror`)

| Metric | Value | Notes |
| :--- | :--- | :--- |
| Target / Chip | `ESP32-C3 (QFN32)` | Single-core RISC-V `160 MHz`, `4 MB` Flash, Node ID `<YOUR_NODE_ID>` |
| Serial Port | `/dev/cu.usbmodem*` | Native USB Serial/JTAG |
| Bootloader Size | `0x4970` B (`18,800` B) | **`0x7690` B (`62%`) free** |
| App Binary Size | `0x16f170` B (`1,503,600` B) | `ota_0`/`ota_1` = `0x1e0000` B each — **`0x70e90` B (`462,480` B / `24%`) free** |
| Flash Code / Data | `1,074,768` B `.text` / `312,652` B data | Total image `1,503,221` B; `0` warnings/errors |
| Unified DRAM (IRAM+DRAM) | `140,069 / 321,296` B (`43.60%`) | **`181,227` B free** |
| RTC SLOW | `60 / 8,192` B (`0.73%`) | `8,132` B free |
| Free Heap @ `boot` | `235,312` B | `min_ever = 235,232` B, `largest_blk = 114,688` B |
| Free Heap @ `startup_complete` (BLE + SelfClaim pending) | `73,752` B | `largest_blk = 65,536` B |
| Free Heap @ steady-state BLE idle (`diag`) | `89,404` B | `largest_blk = 65,536` B |
| Internal Die Temperature | `~32–41 °C` (BLE idle) / `~51 °C` (Wi-Fi+MQTT) | Internal temperature sensor (`driver/temperature_sensor.h`) |
| Self-Claiming eFuse | `READY` | `ESP_EFUSE_OPTIONAL_UNIQUE_ID` verified non-zero (never logged) |
| BLE Provisioning | `PROV_Smart_Plug` (`len=15`) | Sec2 (`wifiprov` / `12345678`), `17/31 B` scan response (`14 B` spare) |
| Device Schema (`Smart-Plug`) | `Power`, `Power-On Behavior`, `LED Brightness` | Custom `type=NULL` slider (`0–100` step `10`, default `30%` → `50/1023`); native Schedules enabled |
| NVS Persistence Round-Trip | `751–753 ms` deferred commit | Verified `plug_1`, `plug_1_pob`, and `plug_1_bri` (`70%`, `0%`, `100%`, `30%`) across reboots |
| OTA & Rollback | `part=ota_0 @ 0x020000 \| ota=VALID` | `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`, `AUTOFETCH=y`, `90 s` wait period |

---

## 4. Changelog

- **v1.0.0 — Final `Smart-Plug` Production Release (`2026-12-26`):**
  - Finalized `Smart-Plug` (`esp.device.socket`), static BLE provisioning `PROV_Smart_Plug` (`wifiprov` / `12345678`), and `esp_rainmaker_smart_plug_c3`.
  - Upgraded `D7`/`GPIO20` status LED to `5 kHz` 10-bit LEDC PWM with gamma-2.5 LUT, fixed `512/1023` Wi-Fi disconnect blink, and added persisted `LED Brightness` slider (`type=NULL`, default `30%` → `50/1023`).
  - Removed custom `Countdown` parameter in favor of native RainMaker Schedules (`Asia/Kolkata`) and Alexa routines.
  - Verified full `erase-flash`, clean flash, `OTA: VALID`, `diag` telemetry, and reboot persistence on real XIAO ESP32C3 hardware.
- **Pre-Release Milestones (`2026-12-18` – `2026-12-25`):**
  - Modularized 8 ESP-IDF v6.0.1 components (`board_config`, `hw_driver`, `state_store`, `device_registry`, `switch_engine`, `network_manager`, `rmaker_bridge`, `health_diag`).
  - Resolved Step 2 provisioning heap pressure (`C3-BUG-17`), cloud account unlink on factory reset (`C3-BUG-16`), dual reset buttons (`D10` + `D9`, `C3-BUG-18`), non-blocking USB Serial/JTAG CLI (`C3-BUG-15`), `U0RXD` mux detach on `D7` (`C3-BUG-19`), and mutex-guarded LED priority arbitration (`C3-BUG-20`).

---

## 5. Future Roadmap

- Optional I2C power-metering IC (`INA219` / `INA226` / `BL0942`) on unused spare pins (e.g., `D2`/`D3` or `D5` + spare).
- Multi-socket power strip build by appending entries to `s_board_devices[]` in `components/board_config/board_config.c`.
- Optional per-device unique CSPRNG PoP generation script for commercial batch manufacturing.
