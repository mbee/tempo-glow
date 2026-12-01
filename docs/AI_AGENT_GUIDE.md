# AI Agent Control Guide — Tempo Glow

This document is designed for an **AI agent piloting Home Assistant** (e.g. Home Assistant Assist, Claude/Gemini MCP, OpenClaw, or custom LLM automations).

The device also publishes a live machine-readable capabilities manifest at:
- **MQTT (retained):** `tempo-glow/capabilities`
- **HTTP:** `GET http://tempo-glow.local/api/capabilities`

---

## Device Summary

**Tempo Glow** is an **8×8 RGB LED matrix** (64 pixels) with an **HC-SR501 PIR motion sensor** mounted in a hallway/living area. By default it shows France's **EDF Tempo** electricity tariff for today & tomorrow, dims when idle, and smoothly undims when someone walks past.

Because it has only 8×8 pixels, **keep text alerts short (1–3 words)** and pair them with a built-in **8×8 icon** whenever possible.

---

## Home Assistant Entities (Auto-Discovered via MQTT)

| Entity | Domain | Purpose |
| :--- | :--- | :--- |
| **Matrix** | `light` | Turn display ON/OFF, set solid RGB color + brightness, or pick an **Effect** |
| **Motion** | `binary_sensor` | Live PIR presence sensor (`ON` when someone passes by) |
| **Reminder Pending** | `binary_sensor` | `ON` when a sticky PIR-gated reminder is active |
| **Tempo Today / Tomorrow** | `sensor` | `BLUE`, `WHITE`, `RED`, or `UNKNOWN` |
| **Tempo Period** | `sensor` | `HP` (06:00–22:00 peak) or `HC` (22:00–06:00 off-peak) |
| **Tempo Red / White Days Left** | `sensor` | Remaining Red/White days in the current EDF Tempo season |
| **Visual Timer State** | `sensor` | `idle`, `running`, or `done` |
| **Smart Night Mode** | `switch` | Quiet night mode (23:00–06:30: dark idle, gentle 3% red hallway glow on motion) |
| **Send Message** | `text` | Send plain text or JSON alert to scroll across the 8×8 matrix |
| **Clear Reminder** | `button` | Dismiss the current sticky PIR-gated reminder |
| **Start Visual Timer** | `number` | Start 64-LED draining hourglass timer (`1..180` min; `0` cancels) |
| **Power Solar Gauge** | `number` | Push `-100..100` % sample (`<0` = solar surplus green, `>0` = draw cyan/orange/red) |
| **Active / Dim Brightness, PIR Hold** | `number` | Tune brightness & hold timeout (persisted in NVS) |
| **Firmware** | `update` | Shows installed vs latest GitHub Release; press **Install** for OTA |

---

## Available `light` Effects

Set via Home Assistant `light.turn_on` with `effect: "<name>"`:

- **Core:** `Tempo` (default EDF Tempo display), `Solid` (solid RGB color), `Gauge` (8-column power/solar history bar graph), `Canvas` (custom 8×8 pixel art)
- **Colorful Smileys:** `Smile`, `Wink` (animated), `Love` (pulsing red heart eyes), `Cool` (sunglasses), `Party` (rainbow confetti)
- **Generative Eye Candy:** `Fire` (fireplace embers), `Matrix` (green digital rain), `Plasma` (lava-lamp waves), `Life` (colorful Conway's Game of Life), `Rain` (blue raindrops + splashes)

Always switch back to `effect: "Tempo"` when a temporary mood/mode ends.

---

## Built-in 8×8 Icons (for Notifications)

`bell`, `mail`, `warn`, `check`, `heart`, `washer`, `rain`, `sun`, `trash`, `door`, `moon`, `bolt`

---

## MQTT Topics & Payloads for AI Automations (`mqtt.publish`)

### 1. Scrolling Notification & Sticky PIR Reminders (`tempo-glow/notify`)
- **One-shot alert** (undims, scrolls `repeat` times, returns to Tempo):
  ```json
  {"text": "21°C", "color": "#00D2FF", "icon": "sun", "repeat": 2}
  ```
- **Sticky PIR-gated reminder** (`"sticky": true` — replays automatically every time someone walks past the PIR sensor, with a 30 s cooldown, until cleared!):
  ```json
  {"text": "LAVAGE FINI", "color": "#00FF88", "icon": "washer", "repeat": 2, "sticky": true}
  ```
  Great for: *washing machine done*, *rain forecast ("PARAPLUIE", icon: "rain")*, *trash bin evening ("POUBELLE", icon: "trash")*, *garage door left open ("GARAGE", icon: "door", color: "#FF3300")*.
- **Clear sticky reminder:** publish anything to `tempo-glow/reminder/clear` (or press `button.tempo_glow_clear_reminder`).

*(French accents like `é, è, à, ç, °` are normalized automatically for the 5×7 font.)*

### 2. Visual 64-LED Hourglass Timer (`tempo-glow/timer`)
- Start a 10-minute timer (all 64 LEDs drain pixel-by-pixel, turn amber <25%, pulse red <10%, and celebrate with `Party` when done):
  ```json
  {"seconds": 600, "color": "#00FFAA"}
  ```
- Cancel timer: `{"seconds": 0}`

### 3. Live Power / Solar Bar Gauge (`tempo-glow/gauge`)
- Push a power reading (`-100..100` %, where negative = exporting solar in green, positive = consuming in cyan/orange/red):
  ```json
  {"value": 65, "solar": false, "show": true}
  ```
  Set `"show": false` to silently record history in the background and switch to `effect: "Gauge"` only when desired.

### 4. Arbitrary 8×8 Pixel Art Canvas (`tempo-glow/canvas`)
- Draw a single pixel (`x: 0..7`, `y: 0..7`):
  ```json
  {"x": 3, "y": 4, "color": "#FF00AA"}
  ```
- Draw a full 8×8 frame at once (64 row-major pixels = 384 hex chars `RRGGBB...`):
  ```json
  {"pixels": "000000..."}
  ```

---

## Prompt Snippet for Home Assistant LLM / MCP Agents

You can paste this directly into your Home Assistant AI agent's system instructions:

> You have a hallway 8×8 RGB LED matrix called **Tempo Glow** (`light.tempo_glow_matrix`, MQTT prefix `tempo-glow`). For full schema read `tempo-glow/capabilities`. Keep text alerts short (1–3 words) and include an icon (`bell, mail, warn, check, heart, washer, rain, sun, trash, door, moon, bolt`). Use `sticky: true` on `tempo-glow/notify` for reminders the user should see next time they walk past (clear with `tempo-glow/reminder/clear` once handled). Use `tempo-glow/timer` for visual countdowns, `tempo-glow/gauge` for power/solar bars, `tempo-glow/canvas` to draw custom 8×8 art, and `light.tempo_glow_matrix` effects (`Tempo, Smile, Wink, Love, Cool, Party, Fire, Matrix, Plasma, Life, Rain, Gauge, Canvas`) for ambient modes. Return to `effect: "Tempo"` when done.
