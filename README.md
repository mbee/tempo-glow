# Tempo Glow

[![CI](https://github.com/mbee/tempo-glow/actions/workflows/ci.yml/badge.svg)](https://github.com/mbee/tempo-glow/actions/workflows/ci.yml)
![ESP-IDF](https://img.shields.io/badge/ESP--IDF-v5.5-E7352C?logo=espressif&logoColor=white)
![Target](https://img.shields.io/badge/target-ESP32--C6-blue)
![License](https://img.shields.io/badge/license-MIT-green)

**Tempo Glow** is a presence-aware **EDF Tempo** electricity tariff display for **ESP32-C6** driving an **8×8 WS2812B RGB LED matrix** and an **HC-SR501 PIR motion sensor** — with **Home Assistant MQTT Auto-Discovery**, **scrolling notifications**, and **dual-slot OTA updates** (both local push and GitHub Releases).

It connects to Wi-Fi, fetches **today's** and **tomorrow's** French EDF Tempo colors from [`api-couleur-tempo.fr`](https://www.api-couleur-tempo.fr), and glows softly until someone walks by — smoothly **undimming** on presence and gently **dimming** back down after a configurable hold timeout.

---

## Features

- **Modern ESP-IDF v5.5 + official `espressif/led_strip` v3 & `espressif/mdns`** — built reproducibly via Podman or Docker (`espressif/idf:release-v5.5`) with zero host toolchain install.
- **Verified HTTPS Tempo Client** — queries `https://www.api-couleur-tempo.fr/api/jourTempo/today` and `/tomorrow` using ESP-IDF's Mozilla root CA bundle (`esp_crt_bundle_attach`).
- **Tempo-Aware Refresh Schedule** (`Europe/Paris` timezone via SNTP):
  - Fetches immediately on Wi-Fi connect.
  - Polls every **5 min** during RTE's announcement window (10:30–15:00 Paris time) while tomorrow is unknown.
  - Polls hourly once both colors are known, always waking right at **06:01** after the 06:00 Tempo day rollover.
  - Exponential backoff (30 s → 5 min) on transient errors while keeping the last known colors visible.
- **Smooth Presence-Based Dim / Undim** (HC-SR501 PIR):
  - `IRAM_ATTR` edge interrupt + non-blocking hold timer (default: **20 s** after motion ends).
  - Gamma-corrected 50 FPS smoothstep fade-in (~500 ms) and fade-out (~1.8 s) between idle dim brightness (default **6%**, or `0%` for off) and active brightness (default **45%**).
  - Sleeps at 0% CPU and zero RMT traffic once steady state is reached.
- **Home Assistant Native Integration (MQTT Auto-Discovery) + AI-Ready Capabilities**:
  - Auto-exposes **PIR Motion** (`binary_sensor`), **Reminder Pending** (`binary_sensor`), **Tempo Today / Tomorrow / Period (HP/HC) / Remaining Red & White Days** (`sensor`), **Visual Timer State** (`sensor`), **Smart Night Mode** (`switch`), **Matrix Light** (RGB + brightness + 14 effects: `Tempo`, `Solid`, `Smile`, `Wink`, `Love`, `Cool`, `Party`, `Fire`, `Matrix`, `Plasma`, `Life`, `Rain`, `Gauge`, `Canvas`), **Active/Dim Brightness, PIR Hold, Visual Timer & Power/Solar Gauge** (`number`), **Send Message** (`text`), **Clear Reminder / Check Updates / Reboot** (`button`), and **Firmware** (`update`).
  - Supports **sticky PIR-gated reminders** (`sticky: true` replays an unread alert whenever someone walks past until cleared), a **64-LED draining hourglass timer**, an **8-column power/solar bar gauge**, **smart night mode** (23:00–06:30), **HP/HC peak shimmer**, and **12 built-in 8×8 icons**.
  - Publishes a machine-readable capabilities manifest at `GET /api/capabilities` and retained MQTT topic `tempo-glow/capabilities` — see [docs/AI_AGENT_GUIDE.md](docs/AI_AGENT_GUIDE.md) for wiring an AI agent to pilot Tempo Glow via Home Assistant.
- **Built-in 8×8 Pixel Painter Web UI (`http://tempo-glow.local/`)** — tap or drag on your phone to paint live on the 8×8 matrix, switch effects, send alerts, or start a visual timer with zero external apps.
- **Dual-Slot OTA Updates with Automatic Rollback**:
  - **Local HTTP push**: `make ota` streams `build/tempo-glow.bin` to `http://tempo-glow.local/ota` (token-authenticated) with a live 8×8 LED progress bar.
  - **GitHub Releases pull**: checks `mbee/tempo-glow` latest release over verified HTTPS and installs on demand (one click from Home Assistant's native **Firmware** update entity, or `POST /ota/github`).
  - **Credentials survive OTA**: Wi-Fi, MQTT, and OTA secrets live in the separate **`nvs`** partition — never overwritten by generic GitHub Release binaries.

---

## LED Matrix Visual Guide (8×8)

```text
  x: 0 1 2 3 4 5 6 7
y=0: . # . . . . . !   # = Arrows: ↓ Today (left), → Tomorrow (right)
y=1: . # . . . . # .   T = Today's Tempo color (2×2 block)
y=2: # # # . # # # #   M = Tomorrow's Tempo color (2×2 block, or 2 dim dots if unknown)
y=3: . # . . . . # .   ! = Tiny orange pixel at (7,0) when Wi-Fi is offline / data stale
y=4: . . . . . . . .
y=5: . T T . . M M .
y=6: . T T . . M M .
y=7: . . . . . . . .
```

| State | Display |
| :--- | :--- |
| **Boot / Connecting** | Soft breathing 2×2 center square (orange before Wi-Fi, cyan while fetching Tempo) |
| **Blue / White / Red** | Vivid 2×2 color block |
| **Tomorrow not yet known** | Dimmed `→` arrow + 2 dim warm-amber diagonal pixels (never confused with White) |
| **Notification** | Undims, scrolls 5×7 message (+ optional 8×8 icon) across the matrix, then returns to Tempo |
| **OTA Flashing** | Cyan progress bar filling all 64 LEDs row-by-row (turns green at 100%) |
| **Offline / Stale** | Last known colors remain visible + subtle orange pixel at `(7, 0)` |

---

## Hardware & Wiring

| Component | ESP32-C6 Pin (Default) | Notes |
| :--- | :--- | :--- |
| **WS2812B 8×8 Matrix** (`DIN`) | **GPIO 2** (`CONFIG_DOMO_LED_GPIO`) | 5 V power + common GND; default 180° rotation (configurable `0°`/`90°`/`180°`/`270°` + linear/serpentine) |
| **HC-SR501 PIR Sensor** (`OUT`) | **GPIO 4** (`CONFIG_DOMO_PIR_GPIO`) | Active-HIGH 3.3 V output; internal pull-down enabled; jumper **H** (repeatable trigger), time pot near minimum |
| **Flash** | 4 MB (`partitions.csv`) | `nvs` + `otadata` + `ota_0` (1.875 MB) + `ota_1` (1.875 MB) with rollback |

---

## Quick Start

### Prerequisites

- **Podman** (default) or **Docker** (`make CONTAINER_ENGINE=docker ...`)
- An **ESP32-C6** (4 MB flash) connected over USB (default `/dev/ttyACM0`)

### 1. First-Time Configuration & USB Flash

> You only need USB **once** to write the 4 MB dual-OTA partition table and seed your credentials into NVS. After that, all updates can be done over Wi-Fi.

```bash
make menuconfig
```

Under **Tempo Glow Configuration**:
- **Wi-Fi Settings**: set your SSID and password
- **Home Assistant / MQTT**: set your broker URI (e.g. `mqtt://192.168.1.50:1883`), username, and password *(leave URI empty for standalone mode)*
- **OTA Updates & Local HTTP**: set a secret `Local OTA / Config HTTP Token`
- **LED Matrix / PIR**: tweak GPIOs, rotation, brightness, or hold time if needed

Then build and flash over USB:

```bash
make flash-monitor PORT=/dev/ttyACM0
```

> `sdkconfig` is git-ignored so your credentials are never committed. On first boot, the firmware seeds your credentials into the **`nvs`** partition so future OTA updates (including generic GitHub Release binaries) preserve them automatically.

### 2. OTA User Guide

Once the 4 MB dual-OTA partition table has been flashed over USB once, all future updates can be performed over Wi-Fi without opening your enclosure or plugging in USB.

#### How Dual-Slot OTA & Credentials Work
- Your ESP32-C6 flash is split into **`nvs`** (credentials & settings), **`otadata`**, **`ota_0`** (1.875 MB), and **`ota_1`** (1.875 MB).
- New firmware is always written to the **inactive** slot while the current firmware keeps running.
- On reboot, the bootloader boots the new slot in `PENDING_VERIFY` state. Once Wi-Fi and core peripherals initialize cleanly, Tempo Glow marks the image valid (`esp_ota_mark_app_valid_cancel_rollback()`). If a broken image crashes before Wi-Fi connects, the bootloader **automatically rolls back** to the previous working slot.
- Your Wi-Fi, MQTT, and OTA token live in **`nvs`** (never touched by OTA), so flashing a credential-free binary from GitHub Releases preserves all your settings.

#### Check Device Status & Active Partition
```bash
curl http://tempo-glow.local/health
```
Example response:
```json
{"app":"tempo-glow","version":"1.0.0","latest_version":"1.0.0","update_available":false,"partition":"ota_0","uptime_s":142}
```
*(If `.local` mDNS does not resolve on your network, replace `tempo-glow.local` with the ESP32's IP address.)*

#### Method A — Local Wi-Fi Push OTA (`make ota`)
Ideal for rapid local development and testing changes:
```bash
make ota OTA_HOST=tempo-glow.local OTA_TOKEN=your-secret-token
```
What happens:
1. Compiles `build/tempo-glow.bin` inside the ESP-IDF container.
2. Streams the binary via `POST http://tempo-glow.local/ota` with header `X-OTA-Token`.
3. The 8×8 LED matrix displays a **cyan progress bar** filling all 64 LEDs row-by-row, flashes green at 100%, and reboots into the new slot (~5 seconds total).

*(If you did not configure an `OTA_TOKEN`, omit `OTA_TOKEN=...`. You can also pass an IP address via `OTA_HOST=192.168.1.x`.)*

#### Method B — GitHub Releases OTA (One-Click in Home Assistant)
Ideal for clean, reproducible releases:
1. Tag and push a release on GitHub:
   ```bash
   git tag v1.0.1
   git push origin v1.0.1
   ```
2. GitHub Actions (`.github/workflows/release.yml`) automatically builds a secret-free `tempo-glow.bin` with version `1.0.1` and attaches it to the GitHub Release.
3. Wait for Tempo Glow's periodic check (default every 12 h) or press **Check for Updates** on the **Tempo Glow** device page in Home Assistant.
4. Home Assistant's native **Firmware** update entity will display `1.0.0 → 1.0.1` — click **Install** (or trigger over HTTP):
   ```bash
   curl -X POST -H "X-OTA-Token: your-secret-token" http://tempo-glow.local/ota/github
   ```
5. The ESP32 downloads `tempo-glow.bin` over verified HTTPS, displays the cyan LED progress bar, and reboots into the new version.

#### Rotating Wi-Fi / MQTT / OTA Credentials Over Wi-Fi (No USB)
Send a JSON payload with only the fields you want to change (omitted fields stay unchanged; set `"reboot": false` to skip automatic reboot):
```bash
curl -X POST \
  -H "X-OTA-Token: your-secret-token" \
  -H "Content-Type: application/json" \
  -d '{"mqtt_uri":"mqtt://192.168.1.50:1883","mqtt_username":"ha","mqtt_password":"new-password"}' \
  http://tempo-glow.local/config
```
Supported keys: `wifi_ssid`, `wifi_password`, `mqtt_uri`, `mqtt_username`, `mqtt_password`, `ota_token`, `reboot`.

---

## Home Assistant Notifications & Control

Once connected to your MQTT broker, Home Assistant automatically discovers the **Tempo Glow** device under **Settings → Devices & Services → MQTT**.

Send a scrolling alert from any Home Assistant automation via `mqtt.publish`:

```yaml
action: mqtt.publish
data:
  topic: tempo-glow/notify
  payload: '{"text": "Lavage fini!", "color": "#00FF88", "icon": "washer", "repeat": 2}'
```

Available built-in icons: `bell`, `mail`, `warn`, `check`, `heart`, `washer`. Plain text payloads (e.g. `"21°C"`) also work directly, or use the **Send Message** text box on the Home Assistant device page.

---

## Host Unit Tests

```bash
make test
```

Verifies Tempo JSON parsing, refresh window scheduling, 8×8 rotation/serpentine mapping, gamma brightness scaling, semver & GitHub Release JSON parsing, and UTF-8 French font normalization.

---

## Project Layout

```text
.
├── .github/workflows/
│   ├── ci.yml                # Host unit tests + ESP-IDF v5.5 build check
│   └── release.yml           # Auto-builds & publishes tempo-glow.bin on v* tags
├── CMakeLists.txt            # Top-level ESP-IDF project (tempo-glow)
├── partitions.csv            # 4 MB dual-OTA partition table (2 × 1.875 MB)
├── version.txt               # Firmware semver string
├── sdkconfig.defaults        # ESP32-C6 4 MB flash, rollback, -Os, Mozilla CA bundle
├── Makefile                  # Podman/Docker wrapper (menuconfig/build/flash/ota/test)
├── main/
│   ├── idf_component.yml     # Managed deps: espressif/led_strip ^3.0, espressif/mdns ^1.8
│   ├── Kconfig.projbuild     # Menuconfig options
│   ├── app_main.c            # Wires NVS, Display, OTA, Tempo, MQTT, Wi-Fi, PIR
│   ├── app_config.c/.h       # NVS settings store (survives OTA, seeded from menuconfig)
│   ├── wifi_manager.c/.h     # STA-only Wi-Fi with exponential-backoff reconnect
│   ├── tempo_client.c/.h     # Verified HTTPS Tempo fetcher + SNTP (Europe/Paris)
│   ├── tempo_logic.c/.h      # Pure C JSON parser & refresh-window calculator
│   ├── pir_sensor.c/.h       # HC-SR501 IRAM_ATTR ISR + live-configurable hold timer
│   ├── font5x7.c/.h          # 5×7 pixel font, French UTF-8 normalizer, 8×8 icons
│   ├── display_logic.c/.h    # Pure C rotation/serpentine mapping & gamma/easing math
│   ├── display.c/.h          # 8×8 renderer (Tempo, Solid Light, Scrolling Notify, OTA bar)
│   ├── ota_logic.c/.h        # Pure C semver compare & GitHub Release parser
│   ├── ota_manager.c/.h      # Local HTTP push OTA, mDNS, /config, GitHub HTTPS OTA
│   └── ha_mqtt.c/.h          # Home Assistant MQTT Auto-Discovery & command handler
├── test_host/
│   └── test_logic.c          # Host-side gcc unit tests
└── LICENSE                   # MIT License
```

---

## License

Released under the [MIT License](LICENSE).
