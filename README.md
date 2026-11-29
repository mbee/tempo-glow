# Tempo Glow

[![CI](https://github.com/mbee/tempo-glow/actions/workflows/ci.yml/badge.svg)](https://github.com/mbee/tempo-glow/actions/workflows/ci.yml)
![ESP-IDF](https://img.shields.io/badge/ESP--IDF-v5.5-E7352C?logo=espressif&logoColor=white)
![Target](https://img.shields.io/badge/target-ESP32--C6-blue)
![License](https://img.shields.io/badge/license-MIT-green)

**Tempo Glow** is a presence-aware **EDF Tempo** electricity tariff display for **ESP32-C6** driving an **8×8 WS2812B RGB LED matrix** and an **HC-SR501 PIR motion sensor**.

It connects to Wi-Fi, fetches **today's** and **tomorrow's** French EDF Tempo colors from [`api-couleur-tempo.fr`](https://www.api-couleur-tempo.fr), and gently glows at a low ambient level until someone walks by — smoothly **undimming** on presence and softly **dimming** back down after a configurable hold timeout.

---

## Features

- **Modern ESP-IDF v5.5 + official `espressif/led_strip` v3** — zero hand-rolled RMT code, built reproducibly via Podman or Docker (`espressif/idf:release-v5.5`) with no host toolchain install needed.
- **Verified HTTPS Tempo Client** — queries `https://www.api-couleur-tempo.fr/api/jourTempo/today` and `/tomorrow` using ESP-IDF's built-in Mozilla root CA bundle (`esp_crt_bundle_attach`).
- **Tempo-Aware Refresh Schedule** (`Europe/Paris` timezone via SNTP):
  - Fetches immediately once Wi-Fi connects.
  - Polls every **5 minutes** during RTE's publication window (10:30–15:00 Paris time) while tomorrow's color is not yet announced.
  - Polls gently once per **hour** once both colors are known, always aligning to wake at **06:01** right after the 06:00 Tempo day rollover.
  - Exponential backoff (30 s → 5 min) on transient errors while keeping the last known colors visible.
- **Smooth Presence-Based Dim / Undim** (HC-SR501 PIR):
  - `IRAM_ATTR` edge interrupt + non-blocking hold timer (default: **20 s** after motion ends).
  - Gamma-corrected 50 FPS smoothstep fade-in (~500 ms) and fade-out (~1.8 s) between idle brightness (default **6%**, or `0%` for full off) and active brightness (default **45%**).
  - Sleeps at 0% CPU and zero RMT traffic once steady state is reached.
- **Self-Healing Wi-Fi** — Station-only mode with automatic exponential-backoff reconnection (1 s → 30 s) so router restarts never require manual intervention.
- **Host-Side Unit Tests & CI** — pure-C JSON parser, refresh scheduler, matrix rotation/mapping, and gamma math verified with `gcc -Wall -Wextra -Werror`.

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
| **Blue day** (`codeJour = 1`) | Vivid Blue 2×2 block |
| **White day** (`codeJour = 2`) | Crisp White 2×2 block |
| **Red day** (`codeJour = 3`) | Vivid Red 2×2 block |
| **Tomorrow not yet announced** (`codeJour = 0`) | Dimmed `→` arrow + 2 dim warm-amber diagonal pixels (never confused with White) |
| **Offline / Stale** | Last known colors remain visible + subtle orange pixel at `(7, 0)` |

---

## Hardware & Wiring

| Component | ESP32-C6 Pin (Default) | Notes |
| :--- | :--- | :--- |
| **WS2812B 8×8 Matrix** (`DIN`) | **GPIO 2** (`CONFIG_DOMO_LED_GPIO`) | 5 V power + common GND; default 180° rotation (configurable `0°`/`90°`/`180°`/`270°` + linear/serpentine) |
| **HC-SR501 PIR Sensor** (`OUT`) | **GPIO 4** (`CONFIG_DOMO_PIR_GPIO`) | Active-HIGH 3.3 V output; internal pull-down enabled; set jumper to **H** (repeatable trigger) and time pot near minimum |

All pins, matrix orientation, brightness levels, fade durations, and PIR hold/warm-up delays are configurable via `make menuconfig` under **Tempo Glow Configuration**.

---

## Quick Start

### Prerequisites

- **Podman** (default) or **Docker** (`make CONTAINER_ENGINE=docker ...`)
- An **ESP32-C6** connected over USB (default `/dev/ttyACM0`)

### 1. Configure Wi-Fi & Hardware

```bash
make menuconfig
```

Under **Tempo Glow Configuration**:
- **Wi-Fi Settings**: enter your Wi-Fi SSID and password
- **LED Matrix (WS2812B 8x8)**: tweak GPIO, rotation, active/dim brightness, fade durations
- **PIR Motion Sensor (HC-SR501)**: tweak GPIO, hold timeout, warm-up delay, or disable PIR

> `sdkconfig` is git-ignored so your Wi-Fi credentials are never committed.

### 2. Build, Flash & Monitor

```bash
make build
make flash-monitor PORT=/dev/ttyACM0
```

> On Linux, ensure your user belongs to the `dialout` group (`sudo usermod -aG dialout $USER`). On SELinux hosts (e.g. Fedora), the `Makefile` already passes `:Z` and `--security-opt label=disable` for serial device access.

### 3. Run Host Unit Tests

```bash
make test
```

---

## Project Layout

```text
.
├── .github/workflows/ci.yml  # GitHub Actions CI (unit tests + ESP-IDF v5.5 build)
├── CMakeLists.txt            # Top-level ESP-IDF project (tempo-glow)
├── Makefile                  # Podman/Docker wrapper for menuconfig/build/flash/monitor/test
├── sdkconfig.defaults        # ESP32-C6 target, 1.5 MB app partition, -Os, TLS CA bundle
├── main/
│   ├── idf_component.yml     # Managed dependency: espressif/led_strip ^3.0.0
│   ├── Kconfig.projbuild     # Menuconfig options
│   ├── app_main.c            # Wires NVS, Display, Tempo, Wi-Fi, and PIR callbacks
│   ├── wifi_manager.c/.h     # STA-only Wi-Fi with exponential-backoff reconnect
│   ├── tempo_client.c/.h     # HTTPS fetcher + SNTP (Europe/Paris) + background scheduler
│   ├── tempo_logic.c/.h      # Pure C JSON parser & refresh-window calculator
│   ├── pir_sensor.c/.h       # HC-SR501 IRAM_ATTR ISR + non-blocking hold timer
│   ├── display.c/.h          # 8×8 renderer + 50 FPS gamma-corrected dim/undim engine
│   └── display_logic.c/.h    # Pure C rotation/serpentine mapping & gamma/easing math
├── test_host/
│   └── test_logic.c          # Host-side gcc unit tests for tempo_logic & display_logic
└── LICENSE                   # MIT License
```

---

## License

Released under the [MIT License](LICENSE).
