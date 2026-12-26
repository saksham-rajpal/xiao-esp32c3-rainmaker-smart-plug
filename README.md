# ⚡ XIAO ESP32C3 RainMaker Smart Plug

Production-grade **ESP RainMaker Classic** Smart Plug firmware built natively on **ESP-IDF v6.0.1** for the **Seeed Studio XIAO ESP32C3** (single-core RISC-V, 160 MHz, 4 MB Flash). Engineered for zero boot-glitch relay safety, smooth 10-bit gamma-corrected LED dimming, dual reset buttons, resilient Wi-Fi/MQTT recovery, and fail-safe OTA updates.

![MCU: XIAO ESP32C3](https://img.shields.io/badge/MCU-XIAO%20ESP32C3-blue?style=flat-square)
![Framework: ESP-IDF v6.0.1](https://img.shields.io/badge/ESP--IDF-v6.0.1-red?style=flat-square)
![Cloud: ESP RainMaker](https://img.shields.io/badge/Cloud-ESP%20RainMaker-orange?style=flat-square)
![Voice: Alexa & Google Home](https://img.shields.io/badge/Voice-Alexa%20%26%20Google%20Home-00CAFF?style=flat-square)
![License: MIT](https://img.shields.io/badge/License-MIT-green?style=flat-square)

---

## ✨ Feature Highlights

- **Zero Boot-Glitch Relay (`D1` / `GPIO3`):** Active-low output preloads `HIGH` (OFF) with `GPIO_DRIVE_CAP_3` *before* enabling output direction, plus a **500 ms anti-chatter cooldown** to protect relay contacts.
- **10-Bit Gamma-2.5 Dimmable Status LED (`D7` / `GPIO20`):** `5 kHz` hardware LEDC PWM mapped through a gamma-2.5 lookup table with an in-app **`LED Brightness`** slider (`0%` stealth → `100%` full, default `30%` = `50/1023`), while Wi-Fi drops and reset holds remain bright and unmissable.
- **Smart-Plug-Only Alexa Schema:** Uses `esp.device.socket` and gives `LED Brightness` a custom `NULL` type so **Amazon Alexa** and **Google Home** keep treating it strictly as a **Smart Plug** — never a dimmable light.
- **Dual Reset Buttons + Cloud Unlink:** External momentary button (`D10`) and onboard `BOOT` button (`D9`, reset-only) both support **3 s Wi-Fi reset** and **10 s Factory Reset** with automatic MQTT account unlinking (`CONFIG_ESP_RMAKER_FACTORY_RESET_REPORTING=y`).
- **Power-Cut Recovery & Flash Safety:** Configurable **`Power-On Behavior`** (`Restore Last State`, `Always OFF`, `Always ON`) applied *before* Wi-Fi starts, backed by write-on-change **750 ms deferred NVS commits**.
- **Resilient Networking & Self-Claiming:** Zero manual certs (ESP32-C3 eFuse HMAC + ECDSA Self-Claiming), Security 2 BLE provisioning (`FREE_BLE` reclaims BLE RAM post-setup), exponential backoff with jitter, 45 s DHCP-stall recovery, and **Local Control (Sec1)**.
- **Schedules, Scenes & Fail-Safe OTA:** Native RainMaker **Schedules** (`Asia/Kolkata` default), **Scenes**, **System Service** (remote reboot/reset), and dual-slot OTA with automatic **hardware rollback** on crash.

---

## 🛠️ Hardware & Wiring

### Bill of Materials (BOM)

| Qty | Component | Notes |
| :---: | :--- | :--- |
| 1 | **Seeed Studio XIAO ESP32C3** | Single-core RISC-V, 4 MB Flash, native USB-C |
| 1 | **5 V Active-Low Optocoupler Relay Module** | 1-channel (`LOW` = ON, `HIGH` = OFF), rated ≥ 10 A / 250 V AC |
| 1 | **5 V Isolated AC-DC Module** *(e.g. Hi-Link HLK-PM01)* | Powers the XIAO (`5V` pin) + relay coil; add an inline fuse + MOV for mains safety |
| 1 | **5 mm Indicator LED + 330 Ω Resistor** | Required (XIAO ESP32C3 has no onboard user LED) |
| 1 | **Momentary Push Button** | Active-low tactile switch to `GND` *(optional: `D9` onboard `BOOT` covers resets)* |
| 1 | **2.4 GHz U.FL Antenna** | Included with XIAO ESP32C3 — attach firmly before powering on |

### Pinout Table

| Signal | XIAO Pin | GPIO | Configuration | Notes |
| :--- | :---: | :---: | :--- | :--- |
| **Relay Control** | `D1` | `GPIO3` | Output, active-low (`CAP_3`) | Zero boot glitch (`LOW` = ON, `HIGH` = OFF) |
| **Status LED** | `D7` | `GPIO20` | Output, LEDC `5 kHz` 10-bit (`CAP_2`) | `U0RXD` detached automatically; add 330 Ω resistor |
| **Push Button** | `D10` | `GPIO10` | Input, internal pull-up | Short press toggle · `3 s` Wi-Fi reset · `10 s` Factory Reset |
| **Onboard `BOOT`** | `D9` | `GPIO9` | Input (post-boot), internal pull-up | Reset-only (`3 s` / `10 s`); ROM download mode stays intact |
| **Unused** | `D2`, `D3`, `D4` | `GPIO4`, `5`, `6` | — | Intentionally untouched / uninitialized |
| **Reserved** | `D6` | `GPIO21` | `U0TXD` | Emits boot ROM chatter — never connect a relay here |

### 5 V DC Control Wiring

| From | To | Notes |
| :--- | :--- | :--- |
| HLK-PM01 `+Vo` (5 V) | XIAO `5V` & Relay `VCC` | Shared regulated 5 V rail |
| HLK-PM01 `-Vo` (GND) | XIAO `GND`, Relay `GND`, LED Cathode, Button Pin 2 | Common DC ground |
| XIAO `D1` (`GPIO3`) | Relay `IN` | Active-low signal |
| XIAO `D7` (`GPIO20`) | 330 Ω Resistor → LED Anode (+) | Short leg (cathode) goes to `GND` |
| XIAO `D10` (`GPIO10`) | Button Pin 1 | Internal pull-up enabled in firmware |

### 230 V AC Mains Wiring

| AC Connection | Relay / Module Terminal | Notes |
| :--- | :--- | :--- |
| Mains **Live (L)** | Inline Fuse → HLK-PM01 `AC/L` **and** Relay **`COM`** | Protect with fuse rated for load + module |
| Relay **`NO`** (Normally Open) | Socket **Live (L)** terminal | **Never use `NC`** (keeps load safely OFF during reset/outage) |
| Mains **Neutral (N)** | HLK-PM01 `AC/N` **and** Socket **Neutral (N)** | Direct neutral bus |
| Mains **Earth (PE)** | Socket **Earth (PE)** *(if 3-pin)* | Keep completely isolated from low-voltage DC side |

> [!WARNING]
> **Mains Safety First:** Always **disconnect 230 V AC mains** before plugging in USB-C, wiring pins, or flashing firmware. Maintain proper creepage/clearance between high-voltage AC traces and low-voltage DC wiring, and enclose the assembly in a flame-retardant ABS/PC housing.

---

## 🧠 How It Works & Code Architecture

```mermaid
flowchart LR
    subgraph Hardware["XIAO ESP32C3 Hardware"]
        BTN["Push Button (D10) & BOOT (D9)"]
        RLY["Active-Low Relay (D1 / GPIO3)"]
        LED["Status LED (D7 / GPIO20, 10-bit PWM)"]
        NVS["NVS Flash (plug_1, pob, bri)"]
    end

    subgraph Firmware["Modular ESP-IDF v6.0.1 Firmware"]
        MAIN["app_main (s_ui_mutex arbiter)"]
        SW["switch_engine (ISR + state machine)"]
        REG["device_registry (mutex coordinator)"]
        HW["hw_driver (anti-chatter + gamma LEDC)"]
        ST["state_store (750 ms deferred commit)"]
        NET["network_manager (Wi-Fi + NimBLE Sec2)"]
        RM["rmaker_bridge (Smart-Plug + OTA)"]
        DIAG["health_diag (TWDT + USB CLI + temp)"]
    end

    subgraph Ecosystem["Cloud & Local Clients"]
        CLOUD["ESP RainMaker Cloud (AWS IoT MQTT)"]
        VOICE["Alexa & Google Home"]
        LOCAL["Local Control (mDNS + Sec1)"]
    end

    BTN --> SW --> REG
    REG --> HW
    HW --> RLY
    MAIN --> HW
    HW --> LED
    REG --> ST --> NVS
    REG <--> RM
    SW --> MAIN
    NET --> MAIN
    RM --> MAIN
    NET <--> CLOUD
    RM <--> CLOUD
    RM <--> LOCAL
    CLOUD <--> VOICE
    DIAG -.telemetry.-> MAIN
```

**Why these engineering choices matter:**
- **Zero boot click:** On reset, `GPIO3` starts High-Z. `hw_driver` calls `gpio_reset_pin()`, preloads the inactive level (`HIGH` = OFF), sets `GPIO_DRIVE_CAP_3`, and *only then* enables output mode — no brief click on reboot.
- **Gamma-2.5 10-bit LED dimming:** Human eyes perceive brightness logarithmically, so linear `30%` duty looks almost as blinding as `100%` on a green LED. Mapping `0–100%` (step `10`) through `{0, 3, 18, 50, 104, 181, 285, 420, 586, 787, 1023}` makes default **`30%` = `50/1023` (`~4.9%` raw duty)** — subtle in a dark bedroom, still clear up close. Max duty is clamped at `1023` to avoid the ESP32-C3 `2^n` overflow quirk.
- **Single-core RISC-V safety:** Wi-Fi, LwIP, TLS, NimBLE, and app tasks share Core 0. Strict mutex DAG ordering (`device_registry` → release → `s_rmaker_api_mutex`), `s_ui_mutex` around LED arbitration, non-blocking ISR/timer callbacks, and a `10 s` Task Watchdog keep button presses instantaneous (`< 2 ms`).
- **Self-Claiming (no cert files):** The XIAO ESP32C3's factory-fused `ESP_EFUSE_OPTIONAL_UNIQUE_ID` signs an HMAC-SHA512 challenge and fetches a unique AWS IoT X.509 certificate automatically over HTTPS on first Wi-Fi join — so everyone who flashes this repo gets a unique Node ID.

---

## 🎛️ Controls, LED Indicators & App Parameters

### LED Behavior Priority Table (`D7` / `GPIO20`, `5 kHz` 10-bit PWM)

Highest active priority always wins:

| Priority | Device State | Pattern | Duty Cycle |
| :---: | :--- | :--- | :--- |
| **1** | `10 s` Factory Reset hold armed | Rapid blink (`80 ms` toggle) | **`1023/1023`** (`100%`) |
| **2** | `3 s` Wi-Fi Reset hold armed | Brisk blink (`250 ms` toggle) | **`1023/1023`** (`100%`) |
| **3** | Unpaired / BLE Provisioning (`PROV_Smart_Plug`) | **`0.5 s` ON / `0.5 s` OFF** | **`1023/1023`** (`100%`) |
| **4** | Wi-Fi Disconnected / Reconnecting *(paired)* | **`2 s` ON / `2 s` OFF** | **Fixed `512/1023`** (`~50%`)* |
| **5** | Normal Operation *(paired & connected)* | Relay **ON**: Steady ON · Relay **OFF**: OFF | Gamma **`LED Brightness`** (default `30%` → `50/1023`) / `0/1023` |

*\*Independent of the user slider so Wi-Fi outages stay obvious even if `LED Brightness` is set to `0%` or `10%`.*

### Button Controls

| Action | `D10` (External Button) | `D9` (Onboard `BOOT`) | Result |
| :--- | :---: | :---: | :--- |
| **Short press (< 3 s)** | Toggle Relay *(on clean release)* | Ignored *(reset-only)* | Instant local switch + cloud sync |
| **Hold 3–9 s** | Wi-Fi Reset | Wi-Fi Reset | Clears Wi-Fi creds, keeps account link, opens `PROV_Smart_Plug` |
| **Hold 10 s+** | Factory Reset + Unlink | Factory Reset + Unlink | Drives relay OFF, sends MQTT User-Node Mapping Reset (`FACTORY_RESET_REPORTING=y`), erases NVS, reboots fresh |

### RainMaker & Alexa Parameters (`Smart-Plug`)

| Parameter | Type / UI | Options / Range | Default | Behavior |
| :--- | :--- | :--- | :--- | :--- |
| **`Power`** | Boolean (Primary) | `false` / `true` | `false` | Controls relay + Alexa/Google Home voice toggle |
| **`Power-On Behavior`** | Dropdown (`esp.param.mode`) | `Restore Last State`, `Always OFF`, `Always ON` | `Restore Last State` | Applied immediately on boot *before* Wi-Fi/BLE starts |
| **`LED Brightness`** | Custom Slider (`type = NULL`) | `0–100` (step `10`) | `30` (`50/1023`) | Persisted gamma-2.5 dimming; live update without toggling relay |
| **Schedules & Scenes** | Native RainMaker Service | Time / day-of-week (`Asia/Kolkata`) | Enabled | Handled natively by ESP RainMaker & Alexa routines |

---

## 🚀 OTA Updates (Over-the-Air)

The 4 MB flash uses a **dual-slot OTA layout** (`ota_0` and `ota_1`, `1.875 MB` each, **`~24%` free headroom**) with `CONFIG_ESP_RMAKER_OTA_AUTOFETCH=y` and hardware rollback (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`).

- On boot after an OTA update, the bootloader runs the new image in `PENDING_VERIFY` state.
- The firmware marks the image **`VALID`** only after healthy startup and MQTT connection (if it crashes or fails to validate within the `90 s` rollback window, the bootloader automatically reverts to the previous working slot!).

**Push an OTA update in 4 steps:**
1. Bump `PROJECT_VER` in `CMakeLists.txt` (e.g., `"1.0.1"`) and run `idf.py build`.
2. Open the [ESP RainMaker Dashboard](https://dashboard.rainmaker.espressif.com/) → **Firmware Images** → **Add Image**.
3. Upload `build/esp_rainmaker_smart_plug_c3.bin` and verify its version matches.
4. Create an **OTA Job** targeting your node — the plug fetches, flashes, verifies, and reboots automatically.

---

## 💻 Flashing Guide — Two Easy Paths

### Option A: Flash Using Antigravity or Any AI Coding Agent (Easiest — 1 Prompt)

Using **Antigravity**, **Cursor**, **Windsurf**, **Claude Code**, or **GitHub Copilot**? Paste this single prompt:

```markdown
Clone `https://github.com/saksham-rajpal/xiao-esp32c3-rainmaker-smart-plug` into a new local folder on my machine and flash it onto my connected Seeed Studio XIAO ESP32C3.
1. Read the repository README and `sdkconfig.defaults`, and verify my local ESP-IDF (`v6.0.1` or compatible v5.x/v6.x) environment is ready (if ESP-IDF is missing, guide me through installing it first).
2. Before building, ask me if I want to keep the defaults (`Smart-Plug`, `PROV_Smart_Plug`, PoP `12345678`, active-low relay on `D1`, LED on `D7`, button on `D10`, timezone `Asia/Kolkata`) or customize my timezone, PoP password, or relay polarity.
3. Run `idf.py set-target esp32c3` and `idf.py build`, confirming 0 errors.
4. Remind me to disconnect any AC mains power, auto-detect my XIAO ESP32C3 USB serial port (and guide me through holding the onboard `BOOT` button while plugging in USB-C if the chip is stuck in boot mode), then run `idf.py -p <port> erase-flash` followed by `idf.py -p <port> flash`.
5. Capture live serial boot logs to verify clean boot, `OTA: VALID`, `Relay[0]` on `GPIO3 (D1)`, `Status LED` PWM on `GPIO20 (D7)`, and `PROV_Smart_Plug` BLE provisioning active, then show me the pairing QR details and close the serial port.
```

### Option B: Manual Flash

#### VS Code + Espressif IDF Extension
1. Run `git clone https://github.com/saksham-rajpal/xiao-esp32c3-rainmaker-smart-plug.git` and open the folder in VS Code.
2. In the bottom ESP-IDF status bar, set **Target** → `esp32c3` and select your XIAO USB port (`/dev/cu.usbmodem*` on macOS, `COMx` on Windows, `/dev/ttyACM*` on Linux).
3. Click **Build** (cylinder icon) and confirm `0` errors.
4. Run **Erase Flash** (first time / clean setup), then click **Flash** (lightning icon) and **Monitor** (screen icon).

#### Terminal CLI (4 Commands)
```bash
git clone https://github.com/saksham-rajpal/xiao-esp32c3-rainmaker-smart-plug.git && cd xiao-esp32c3-rainmaker-smart-plug
source scripts/idf_env.sh                                  # or your local ESP-IDF export.sh
idf.py set-target esp32c3 && idf.py build
idf.py -p /dev/cu.usbmodem* erase-flash flash monitor      # replace port on Windows/Linux
```

---

## 📱 Pairing & QR Code

Once flashed, the `D7` LED blinks **`0.5 s` ON / `0.5 s` OFF at 100% brightness** and the plug advertises BLE provisioning. Open the **ESP RainMaker** app (iOS / Android) → **Add Device** → scan this QR code:

<p align="center">
  <img src="docs/assets/pairing-qr.png" alt="ESP RainMaker QR Code for PROV_Smart_Plug" width="240" />
  <br />
  <a href="https://rainmaker.espressif.com/qrcode.html?data=%7B%22ver%22%3A%22v1%22%2C%22name%22%3A%22PROV_Smart_Plug%22%2C%22username%22%3A%22wifiprov%22%2C%22pop%22%3A%2212345678%22%2C%22transport%22%3A%22ble%22%7D">Open Official RainMaker QR Page</a>
</p>

| Manual BLE Fallback Field | Value |
| :--- | :--- |
| **Device Name** | `PROV_Smart_Plug` |
| **Transport / Security** | BLE · Security 2 (SRP6a) |
| **Username** | `wifiprov` |
| **PoP (Proof of Possession)** | `12345678` |

This single QR works for anyone who flashes this repo because each XIAO ESP32C3 automatically generates its own unique **Node ID** and AWS IoT certificate via **Self-Claiming** after joining your 2.4 GHz Wi-Fi.

> [!TIP]
> Want a private PoP password before permanently enclosing your plug? Edit `BOARD_PROV_POP` in [`components/board_config/include/board_config.h`](components/board_config/include/board_config.h) — the firmware detects the change automatically via an FNV-1a `sec2_tag` hash and regenerates fresh SRP6a credentials on boot.

**Voice Assistants:** Inside the ESP RainMaker app, go to **Profile → Voice Assistants** and link **Amazon Alexa** or **Google Home** — **`Smart-Plug`** will auto-discover as a standard smart plug.

---

## 🔍 Deep Dives & Troubleshooting

<details>
<summary><strong>Partition Table & Memory Footprint (4 MB Flash)</strong></summary>

| Partition / Metric | Value | Notes |
| :--- | :--- | :--- |
| `nvs` / `fctry` | `0xC000` (`48 KB`) / `0x6000` (`24 KB`) | App state (`plug_1`, `plug_1_pob`, `plug_1_bri`) & RainMaker claiming data |
| `ota_0` / `ota_1` | `0x1E0000` (`1,966,080` B) each | Dual-slot rollback-safe OTA partitions |
| App Binary | `0x16f170` B (`1,503,600` B) | **`~462 KB` (`24%`) free headroom** |
| Bootloader | `0x4970` B (`18,800` B) | **`62%` free** |
| Static DRAM / IRAM | `140,069 / 321,296` B (`43.6%`) | **`181,227` B free** |
| Live Free Heap | `~89.4 KB` (BLE idle) / `~111 KB` (Wi-Fi+MQTT) | `65.5 KB`+ contiguous block (`FREE_BLE` reclaims BLE RAM) |

</details>

<details>
<summary><strong>USB Serial CLI Diagnostics (0% CPU when unplugged)</strong></summary>

Connect over USB-C at `115200` baud (the custom `usj_cli` task sleeps whenever USB-C is detached so it never busy-loops on AC-DC power):

```text
diag                                       # Heap, die temp, relay, POB, LED brightness, pairing, RSSI, OTA
get-node-id                                # Print unique Self-Claimed Node ID
get-param Smart-Plug "LED Brightness"      # Read current slider value
set-param Smart-Plug "LED Brightness" 50   # Live gamma update (duty 181/1023) + 750 ms NVS persist
set-param Smart-Plug Power true            # Toggle relay ON (drives GPIO3 LOW)
reset-to-factory                           # Trigger factory reset + cloud unlink
```

</details>

<details>
<summary><strong>Quick Troubleshooting</strong></summary>

- **`Wrong boot mode detected (0x2)` during flashing:** Something is pulling a strapping pin (`D0`/`GPIO2`, `D8`/`GPIO8`, or `D9`/`GPIO9`) during reset. Disconnect external loads from those pins, or hold `BOOT` (`D9`) while plugging in USB-C, release, and flash again.
- **Status LED doesn't light or seems inverted:** Confirm the LED long leg (anode) connects to `D7` (`GPIO20`) through a **330 Ω** resistor and short leg (cathode) to `GND`. Confirm `BOARD_LED_ACTIVE_HIGH = true` in `components/board_config/include/board_config.h`.
- **Relay clicks ON briefly at power-up or works backwards:** Set `RELAY_ACTIVE_HIGH = false` for active-low optocoupler modules (default) or `true` for active-high modules, and verify the load is wired to **`COM` + `NO`**.
- **Step 2 ("Wi-Fi Connecting") fails in the app:** ESP32-C3 supports **2.4 GHz Wi-Fi only**. If your router uses combined 2.4 GHz + 5 GHz band-steering, temporarily connect your phone to the 2.4 GHz SSID during pairing.
- **Stale device in Alexa after re-flashing:** Delete the old plug in the Alexa app (and unlink from the old RainMaker account if needed), then run a fresh **10 s Factory Reset** on `D10` or `D9` and re-discover.

</details>

---

## 📚 Further Reading & License

- [ESP RainMaker Engineering Reference](docs/ESP_RAINMAKER_RESEARCH.md) — Verified ESP-IDF v6.0.1 Kconfig flags, Self-Claiming notes, BLE 31-byte rules, XIAO ESP32C3 `IO_MUX` safety, and edge-case defenses.
- [Audit & Changelog](docs/AUDIT_AND_CHANGELOG.md) — Bug-fix log (`BUG-01`–`C3-BUG-21`), footprint/heap metrics, and roadmap.
- Released under the [MIT License](LICENSE).
