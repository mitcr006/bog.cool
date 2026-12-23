# Bog — Expressive Round-Screen Fidget Companion

[![License: GPLv3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)

Open-source ESP-IDF firmware and embedded **Bog Studio** web app for the **Waveshare ESP32-S3-Touch-AMOLED-1.75C** (466×466 round AMOLED).

> **Want a premade Bog kit?** Don't want to source parts or flash firmware yourself? Sign up at **[www.bog.cool](https://www.bog.cool)** to get notified when premade kits are available.

---

## Hardware Required

### Core Hardware
- **[Waveshare ESP32-S3-Touch-AMOLED-1.75C](https://www.waveshare.com/esp32-s3-touch-amoled-1.75c.htm)**
  - ESP32-S3 (240 MHz dual-core, 32 MB QIO Flash, 8 MB Octal PSRAM)
  - 1.75" 466×466 round CO5300 AMOLED display (QSPI)
  - CST9217 capacitive touch controller
  - QMI8658 6-axis IMU (tilt & shake sensing)
  - AXP2101 PMIC (battery management & charging telemetry)
  - ES8311 audio codec + onboard speaker amplifier
- **USB-C data cable** (for flashing firmware and optional serial console)

### Optional Add-Ons
- **3.7 V LiPo battery** (plugs into the board's JST battery header; managed by the AXP2101 PMIC)
- **Haptic vibration motor** (ERM/coin motor via a transistor/MOSFET driver connected to **GPIO 17**, driven with 20 kHz PWM; disabled by default and toggleable in Settings or Bog Studio)

### Pin Map

| Subsystem | Device / Interface | GPIOs / I2C Addr |
|---|---|---|
| MCU | ESP32-S3 (32 MB QIO Flash, 8 MB Octal PSRAM) | — |
| Display | CO5300 466×466 Round AMOLED (QSPI) | CS=12, SCLK=38, D0–D3=4/5/6/7, RST=1, TE=13 |
| Touch | CST9217 Capacitive (I2C) | Addr `0x5A`, INT=11, RST=2 |
| Shared I2C | Touch, IMU, PMIC, Audio Codec (400 kHz) | SDA=15, SCL=14 |
| IMU | QMI8658 6-axis | Addr `0x6B` |
| PMIC | AXP2101 | Addr `0x34` |
| Audio DAC | ES8311 + Speaker Amp PA | Addr `0x18`, MCLK=16, BCLK=9, WS=45, DOUT=8, PA_EN=46 |
| Haptics (Optional) | PWM Motor Driver (20 kHz LEDC) | GPIO 17 |
| Buttons | BOOT / PMIC Power Key | GPIO 0 / AXP2101 POK |

---

## Features

- **Expressive Procedural Face Engine (`main/face/`)**: Spring-physics character with 13 expressions, organic blinking, saccades, IMU tilt head-tracking, and tap/poke/giggle/shake reactions.
- **32 Built-In Tactile Fidgets + 8 Custom Slots (`main/fidgets/`)**:
  - **Classic:** Ball, Spinner, Ratchet, Spring, Slider, Newton's Cradle, Loading Bar
  - **Tactile:** Zipper, Cracked Glass, Bendy Strings, Lightning, Bubble Wrap, Jelly Blob, Dominoes
  - **IMU / Motion:** Spiral Maze, Kinetic Sand, Virtual Lighter, Snow Globe, Tilt Labyrinth, Hourglass
  - **Calm:** Ripples, Breathing Pacer, Rain Window, Kaleidoscope, Fireflies
  - **Utility & Games:** Flappy, Stopwatch, Countdown Timer, Dice Roller, Coin / Decision Spinner, Clicker Counter, Simon
  - **Custom Fidgets:** Build and save up to 8 custom interactive fidgets directly from Bog Studio.
- **Synthesized Audio Engine (`main/audio/`)**: 6-voice polyphonic real-time synth (sine/triangle/square/noise, ADSR, pitch envelopes, LPF) over the ES8311 I2S DAC, auto-muted face-down or in sleep.
- **Bog Studio Web App (`main/web/`)**: Hosted right on Bog at **`http://bog.local/`** — reorder and toggle fidgets, design custom fidgets, adjust brightness/volume/haptics/accent colour, and push **OTA firmware updates** from any browser.
- **Security Built In**: WPA2 `Bog-Setup` provisioning hotspot with per-session passphrase on Bog's screen, hardware-backed AES-256-XTS NVS encryption (ESP32-S3 HMAC eFuse), and 6-digit on-screen PIN pairing for LAN OTA and Wi-Fi changes.

---

## How to Flash

### 1. Prerequisites
- Install **[ESP-IDF v5.5+](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/get-started/)** (developed and tested on **ESP-IDF v6.0.3**).
- Connect your **Waveshare ESP32-S3-Touch-AMOLED-1.75C** to your computer with a USB-C data cable.

### 2. Clone & Build
```bash
git clone https://github.com/mitcr006/bog.cool.git
cd bog.cool

# Activate your ESP-IDF environment (adjust path for your installation)
source ~/esp/esp-idf/export.sh
# macOS example: source ~/.espressif/esp-idf-v6.0.3/export.sh

# Configure target & build (ESP-IDF automatically fetches locked components)
idf.py set-target esp32s3
idf.py build
```

### 3. Flash to Your Board
Replace `<PORT>` with your board's serial port:
- **macOS:** `/dev/cu.usbmodem*` (e.g. `/dev/cu.usbmodem101`)
- **Linux:** `/dev/ttyACM0`
- **Windows:** `COM3` (check Device Manager)

```bash
idf.py -p <PORT> flash monitor
```

> **Tip:** If your computer doesn't detect the serial port or flashing fails to connect, hold **BOOT**, tap **RESET** (or plug in USB-C while holding **BOOT**), release **BOOT**, and run the flash command again.

> **Note on NVS Encryption:** Default builds enable hardware-backed NVS encryption (`CONFIG_NVS_ENCRYPTION=y` via ESP32-S3 HMAC eFuse block 0). On first boot, ESP-IDF generates an internal HMAC key for encrypting NVS storage; USB/JTAG flashing remains unlocked.

---

## Wi-Fi Setup & Bog Studio

1. On first boot (with no saved Wi-Fi), Bog opens a WPA2 setup hotspot named **`Bog-Setup`** and displays its temporary passphrase on screen.
2. Connect your phone or laptop to **`Bog-Setup`** — the captive portal opens automatically (or browse to `http://bog.fidget/`).
3. Choose your 2.4 GHz Wi-Fi network and connect.
4. Once connected, open **`http://bog.local/`** (or the IP shown at the top of Bog's on-screen Settings menu).

Alternatively, you can configure Wi-Fi over USB-Serial at `115200` baud:

```text
SET_WIFI YourNetworkName YourWifiPassword
GET_CONFIG
```

### Future OTA Updates
After initial USB flashing, you can update Bog wirelessly:
1. Rebuild locally with `idf.py build` to produce `build/bog_fidget.bin`.
2. Open **`http://bog.local/`**, go to the **Firmware / OTA** section, upload `build/bog_fidget.bin`, and enter the 6-digit PIN shown on Bog's screen.

---

## Controls

- **Face (Home):**
  - Tap eyes → squeeze shut / annoyed (poke 3× → angry).
  - Tap mouth → giggle + sparkles.
  - Tap elsewhere → surprised.
  - Shake → dizzy spirals.
  - Swipe left/right (or tap left/right edge) → enter fidgets.
  - **Swipe down** (or short-press **PWR**) → open **Settings** (brightness, volume, accent colour, mute, haptics, sleep timeout, battery & Bog Studio IP).
- **Inside Fidgets:**
  - Swipe from left/right rim (or tap outer rim) → cycle through enabled fidgets in your custom order.
  - Short-press **BOOT** → return immediately to Face.

---

## Premade Kits

Prefer a finished Bog ready out of the box? Sign up at **[www.bog.cool](https://www.bog.cool)** to reserve or buy a premade kit.

---

## License

This project is open-source software licensed under the **GNU General Public License v3.0** — see [LICENSE](LICENSE) for details.
