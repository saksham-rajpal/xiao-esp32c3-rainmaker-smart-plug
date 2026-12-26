# ⚡ XIAO ESP32C3 RainMaker Smart Plug

Production-grade **ESP RainMaker Classic** Smart Plug firmware built natively on **ESP-IDF v6.0.1** for the **Seeed Studio XIAO ESP32C3**. Engineered for zero-glitch relay switching, dimmable status LED feedback, reliable Wi-Fi recovery, voice control, and safe over-the-air updates.

![MCU: XIAO ESP32C3](https://img.shields.io/badge/MCU-XIAO%20ESP32C3-blue?style=flat-square)
![Framework: ESP-IDF v6.0.1](https://img.shields.io/badge/ESP--IDF-v6.0.1-red?style=flat-square)
![Cloud: ESP RainMaker](https://img.shields.io/badge/Cloud-ESP%20RainMaker-orange?style=flat-square)
![Voice: Alexa & Google Home](https://img.shields.io/badge/Voice-Alexa%20%26%20Google%20Home-00CAFF?style=flat-square)
![License: MIT](https://img.shields.io/badge/License-MIT-green?style=flat-square)

- **Silent, safe relay startup:** No brief click or false power-on during boot, reset, or outages.
- **Dimmable status LED:** Adjust brightness right in the app while keeping Wi-Fi drops and resets unmissable.
- **Strict smart-plug experience:** Works with Amazon Alexa and Google Home as a plug, never as a dimmable light.
- **Dual reset & power-cut memory:** External and onboard buttons unlink cleanly from your account; power-on state restores automatically.
- **Zero-certificate setup & safe OTA:** Each board claims its own cloud identity and rolls back automatically if an update crashes.

---

## 🛠️ Quick Start: Hardware & Wiring

> [!WARNING]
> **Mains Safety First:** Always **disconnect 230 V AC mains** before wiring, enclosing, or plugging in USB-C. Use a fuse on Live (L), keep high-voltage AC physically isolated from low-voltage DC, and enclose everything in a flame-retardant housing.

**Parts Needed**
- **Seeed Studio XIAO ESP32C3** + included **2.4 GHz U.FL antenna** *(attach firmly before powering on)*
- **5 V active-low optocoupler relay module** *(1-channel, rated ≥ 10 A / 250 V AC)*
- **5 V isolated AC-DC converter** *(e.g. Hi-Link HLK-PM01)* + inline fuse
- **5 mm indicator LED + 330 Ω resistor** *(XIAO has no onboard user LED)*
- **Momentary push button** *(optional — onboard `BOOT` also handles resets)*

### Pinout & 5 V DC Wiring

| Signal | XIAO Pin | Connects To |
| :--- | :---: | :--- |
| **Power / Ground** | `5V` / `GND` | HLK-PM01 `+Vo` / `-Vo`, Relay `VCC` / `GND`, LED short leg, Button |
| **Relay Control** | `D1` (`GPIO3`) | Relay `IN` *(active-low: `LOW` = ON, `HIGH` = OFF)* |
| **Status LED** | `D7` (`GPIO20`) | 330 Ω resistor → LED long leg *(anode)* |
| **Push Button** | `D10` (`GPIO10`) | Momentary switch to `GND` *(internal pull-up enabled)* |
| **Onboard `BOOT`** | `D9` (`GPIO9`) | Built-in button *(reset-only; download mode stays intact)* |

*Pins `D2`, `D3`, and `D4` are intentionally unused. Leave `D6` (`U0TXD`) unconnected to relays.*

### 230 V AC Mains Wiring

| AC Wire | Connects To | Note |
| :--- | :--- | :--- |
| **Live (L)** | Fuse → HLK-PM01 `AC/L` & Relay `COM` | Inline fuse required |
| **Switched Live** | Relay `NO` → Socket Live (L) | Never use `NC` |
| **Neutral (N)** | HLK-PM01 `AC/N` & Socket Neutral (N) | Direct bus |
| **Earth (PE)** | Socket Earth (PE) *(if 3-pin)* | Keep isolated from DC |

---

## 💻 Flashing Guide

### Option A: AI Coding Agent (1 Prompt — Easiest)

Paste this prompt into **Antigravity**, **Cursor**, **Windsurf**, **Claude Code**, or **GitHub Copilot**:

```markdown
Clone `https://github.com/saksham-rajpal/xiao-esp32c3-rainmaker-smart-plug` into a new local folder on my machine and flash it onto my connected Seeed Studio XIAO ESP32C3.
1. Read the repository README and `sdkconfig.defaults`, and verify my local ESP-IDF (`v6.0.1` or compatible v5.x/v6.x) environment is ready (if ESP-IDF is missing, guide me through installing it first).
2. Before building, ask me if I want to keep the defaults (`Smart-Plug`, `PROV_Smart_Plug`, PoP `12345678`, active-low relay on `D1`, LED on `D7`, button on `D10`, timezone `Asia/Kolkata`) or customize my timezone, PoP password, or relay polarity.
3. Run `idf.py set-target esp32c3` and `idf.py build`, confirming 0 errors.
4. Remind me to disconnect any AC mains power, auto-detect my XIAO ESP32C3 USB serial port (and guide me through holding the onboard `BOOT` button while plugging in USB-C if the chip is stuck in boot mode), then run `idf.py -p <port> erase-flash` followed by `idf.py -p <port> flash`.
5. Capture live serial boot logs to verify clean boot, `OTA: VALID`, `Relay[0]` on `GPIO3 (D1)`, `Status LED` PWM on `GPIO20 (D7)`, and `PROV_Smart_Plug` BLE provisioning active, then show me the pairing QR details and close the serial port.
```

### Option B: Manual Flash

**VS Code (Espressif IDF Extension):**
1. Clone this repository and open the folder in VS Code.
2. Select target **`esp32c3`** and your USB port in the bottom status bar.
3. Click **Build**, then **Erase Flash**, **Flash**, and **Monitor**.

**Terminal CLI:**
```bash
git clone https://github.com/saksham-rajpal/xiao-esp32c3-rainmaker-smart-plug.git && cd xiao-esp32c3-rainmaker-smart-plug
source scripts/idf_env.sh                               # or your ESP-IDF export.sh
idf.py set-target esp32c3 && idf.py build
idf.py -p /dev/cu.usbmodem* erase-flash flash monitor   # use COMx / /dev/ttyACM* as needed
```

---

## 📱 Pairing, QR Code & Voice Assistants

After flashing, the `D7` LED blinks **twice per second at full brightness**. Open the **ESP RainMaker** app → **Add Device** → scan this code:

<p align="center">
  <img src="docs/assets/pairing-qr.png" alt="ESP RainMaker QR Code for PROV_Smart_Plug" width="240" />
  <br />
  <a href="https://rainmaker.espressif.com/qrcode.html?data=%7B%22ver%22%3A%22v1%22%2C%22name%22%3A%22PROV_Smart_Plug%22%2C%22username%22%3A%22wifiprov%22%2C%22pop%22%3A%2212345678%22%2C%22transport%22%3A%22ble%22%7D">Open Official RainMaker QR Page</a>
</p>

| Manual BLE Fallback | Value |
| :--- | :--- |
| **Device Name** | `PROV_Smart_Plug` |
| **Transport / Security** | BLE · Security 2 |
| **Username** | `wifiprov` |
| **PoP Password** | `12345678` |

This single QR works for every builder because each XIAO ESP32C3 automatically creates its own unique cloud identity once it joins your 2.4 GHz Wi-Fi.

> [!TIP]
> To set a private pairing password before sealing the enclosure, edit `BOARD_PROV_POP` in [`components/board_config/include/board_config.h`](components/board_config/include/board_config.h) — the plug automatically updates its pairing security on reboot.

**Voice Assistants:** In the ESP RainMaker app, open **Profile → Voice Assistants** and link **Amazon Alexa** or **Google Home** to discover **`Smart-Plug`**.

---

## 🎛️ Everyday Controls & LED Indicators

### LED Behavior (`D7`, Highest Priority Wins)

| State | LED Pattern | Brightness |
| :--- | :--- | :--- |
| **10 s Factory Reset armed** | Rapid blink (`80 ms`) | Full (`100%`) |
| **3 s Wi-Fi Reset armed** | Fast blink (`250 ms`) | Full (`100%`) |
| **Unpaired / BLE Pairing** | `0.5 s` ON / `0.5 s` OFF | Full (`100%`) |
| **Wi-Fi Disconnected** *(paired)* | `2 s` ON / `2 s` OFF | Fixed medium (`~50%`) |
| **Normal Operation** | Steady ON with relay · OFF when off | Your `LED Brightness` setting |

### Button Controls

| Press | `D10` (External) | `D9` (Onboard `BOOT`) |
| :--- | :--- | :--- |
| **Short press (< 3 s)** | Toggle relay *(on release)* | Ignored *(reset-only)* |
| **Hold 3–9 s** | Wi-Fi reset *(keeps account link)* | Wi-Fi reset *(keeps account link)* |
| **Hold 10 s+** | Factory reset & unlink | Factory reset & unlink |

*A 10 s reset safely turns the relay off, unlinks the plug from your RainMaker account automatically, clears saved settings, and reboots into pairing mode.*

### App Controls (`Smart-Plug`)

- **`Power`:** Primary ON/OFF switch for the app, local network control, and Alexa / Google Home.
- **`Power-On Behavior`:** Choose `Restore Last State` *(default)*, `Always OFF`, or `Always ON` after a power outage.
- **`LED Brightness`:** Saved `0–100%` slider *(default `30%`, `0%` = stealth off)* that updates live without toggling the relay. Uses native RainMaker **Schedules** and **Scenes** for timers.

---

## 🚀 OTA Updates

Two equal firmware slots live side by side in flash so updates download safely in the background. If a new firmware fails to connect or crashes during startup, the bootloader automatically rolls back to the last working version.

1. Bump `PROJECT_VER` in `CMakeLists.txt` (e.g. `"1.0.1"`) and run `idf.py build`.
2. Open the [ESP RainMaker Dashboard](https://dashboard.rainmaker.espressif.com/) → **Firmware Images** → **Add Image**.
3. Upload `build/esp_rainmaker_smart_plug_c3.bin` and confirm the version matches.
4. Create an **OTA Job** for your plug — it updates, verifies, and reboots automatically.

---

## 🧠 Architecture (High-Level)

```mermaid
flowchart TB
    HW["Hardware (D1, D7, D10)"]
    CORE["Firmware Core"]
    STORE["State Storage"]
    NET["RainMaker & OTA"]
    APP["App & Local Control"]
    VOICE["Alexa & Google Home"]

    HW <--> CORE
    CORE <--> STORE
    CORE <--> NET
    NET <--> APP
    NET <--> VOICE
```

Modular components live under `components/` (`board_config`, `hw_driver`, `state_store`, `device_registry`, `switch_engine`, `network_manager`, `rmaker_bridge`, `health_diag`). See [`docs/`](docs/ESP_RAINMAKER_RESEARCH.md) for full technical internals.

---

## 🔍 Deep Dives & Troubleshooting

<details>
<summary><strong>Engineering Design Notes (Zero-Glitch Relay, Gamma PWM, Mutex Safety & Self-Claiming)</strong></summary>

- **Zero boot click:** `GPIO3` starts High-Z at reset. `hw_driver` calls `gpio_reset_pin()`, preloads the inactive level (`HIGH` = OFF), sets `GPIO_DRIVE_CAP_3`, and *only then* enables output direction, with a `500 ms` anti-chatter cooldown.
- **Gamma-2.5 10-bit LED dimming:** `5 kHz` 10-bit LEDC PWM maps `0–100%` (step `10`) through `{0, 3, 18, 50, 104, 181, 285, 420, 586, 787, 1023}` so default `30%` drives `50/1023` (`~4.9%` raw duty), capped at `1023` to avoid the ESP32-C3 `2^n` overflow quirk. Wi-Fi disconnect blinks at fixed `512/1023`.
- **Single-core RISC-V concurrency:** `device_registry` releases its mutex before callbacks, `s_rmaker_api_mutex` serializes RainMaker updates, `s_ui_mutex` arbitrates LED priorities, `FREE_BLE` reclaims BLE RAM after setup, and a `10 s` Task Watchdog protects Core 0.
- **Self-Claiming & Alexa plug schema:** Uses `ESP_EFUSE_OPTIONAL_UNIQUE_ID` HMAC-SHA512 + ECDSA claiming (no manual certs) and gives `LED Brightness` a custom `NULL` parameter type so Alexa treats `Smart-Plug` strictly as a plug.
- **Resilient networking & flash:** Exponential backoff with jitter, `45 s` DHCP-stall watchdog, `750 ms` deferred write-on-change NVS commits, and `CONFIG_ESP_RMAKER_FACTORY_RESET_REPORTING=y` for clean cloud unlinking.

</details>

<details>
<summary><strong>Partition Table & Memory Footprint (4 MB Flash)</strong></summary>

- **`nvs` / `fctry`:** `48 KB` / `24 KB` — saved plug state (`plug_1`, `plug_1_pob`, `plug_1_bri`) and claiming credentials.
- **`ota_0` / `ota_1`:** `1.875 MB` each — dual rollback-safe OTA slots (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`, `CONFIG_ESP_RMAKER_OTA_AUTOFETCH=y`, `90 s` verify window).
- **App / Bootloader:** `1,503,600 B` (`~462 KB` / `24%` free) · bootloader `18,800 B` (`62%` free).
- **RAM / Heap:** `140,069 / 321,296 B` static DRAM (`43.6%`) · `~89.4 KB` free heap (BLE idle) / `~111 KB` (Wi-Fi + MQTT).

</details>

<details>
<summary><strong>USB Serial CLI Diagnostics (0% CPU when unplugged)</strong></summary>

Open USB-C serial at `115200` baud (sleeps automatically when unplugged so AC-DC operation draws zero wasted CPU):

```text
diag                                       # Heap, die temp, relay, POB, LED brightness, pairing, RSSI, OTA
get-node-id                                # Unique Self-Claimed Node ID
get-param Smart-Plug "LED Brightness"      # Read saved slider value
set-param Smart-Plug "LED Brightness" 50   # Live gamma update + deferred NVS save
set-param Smart-Plug Power true            # Toggle relay ON
reset-to-factory                           # Factory reset + cloud unlink
```

</details>

<details>
<summary><strong>Quick Troubleshooting</strong></summary>

- **`Wrong boot mode detected (0x2)`:** A strapping pin (`D0`, `D8`, or `D9`) is pulled low during reset. Clear external wiring on those pins, or hold `BOOT` (`D9`) while plugging in USB-C, release, and flash again.
- **LED doesn't light:** Check polarity (long leg → 330 Ω → `D7`, short leg → `GND`).
- **Relay clicks wrong way or flickers at boot:** Confirm `RELAY_ACTIVE_HIGH` in `components/board_config/include/board_config.h` matches your module and the load uses `COM` + `NO`.
- **Wi-Fi fails at Step 2:** ESP32-C3 uses **2.4 GHz Wi-Fi only**. Temporarily join your phone to the 2.4 GHz SSID if your router combines bands.
- **Stale device in Alexa after re-flashing:** Remove the old device in Alexa, run a **10 s Factory Reset** on `D10` or `D9`, re-pair, and re-discover.

</details>

---

## 📚 Further Reading & License

- [ESP RainMaker Engineering Reference](docs/ESP_RAINMAKER_RESEARCH.md) — Kconfig flags, Self-Claiming, BLE 31-byte limits, XIAO pin safety, and edge-case defenses.
- [Audit & Changelog](docs/AUDIT_AND_CHANGELOG.md) — Full bug-fix tracker (`BUG-01`–`C3-BUG-21`) and verified metrics.
- Licensed under the [MIT License](LICENSE).
