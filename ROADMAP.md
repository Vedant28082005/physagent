# PhysAgent — Roadmap to "Arduino for AI Agents"

## Vision (reframed)

PhysAgent is **not a finished IoT product**. It's a **universal MCP control surface
for ESP32** — a robust firmware that any AI agent (Claude, ChatGPT, local Llama,
custom) can drive over WebSocket JSON-RPC, plus optional reference clients
(terminal HMI, web dashboard) for humans.

The end goal: a maker plugs in an ESP32, flashes one binary, and *any* MCP-aware
agent or webpage can talk to the board's full peripheral set — the same way
Arduino gave everyone a uniform C API for every common sensor and actuator.

```
Maker plugs in ESP32 → flashes physagent.bin → opens any MCP client
   ↓
"Read DS18B20 on pin 4, when temp > 25C turn on the relay on pin 13"
   ↓
Agent calls onewire_search → onewire_read_temp → loop deploy → gpio_write
```

---

## Current coverage (Phase 0–6 firmware)

17 MCP tools across 4 peripheral families:

| Family | Tools | Use cases unlocked |
|---|---|---|
| GPIO | configure, write, read | LEDs, relays, buttons (no interrupts yet) |
| PWM (LEDC) | configure, set_duty, stop | LED dimming, motor speed, fan PWM |
| ADC | read (calibrated mV) | Potentiometers, analog sensors |
| I2C | init, scan, write, read + chip-ID dashboard registry | AHT21, ENS160, BME280, MPU6050, BH1750, OLED, RTC |
| Task runtime | deploy, list, pause, resume, delete | Autonomous loops with NVS persistence |
| Manifest | get | Live state introspection |

**Verdict: covers ~30% of common ESP32 hobby projects.** Enough for digital I/O,
PWM, ADC, and I2C sensors. Misses everything else.

---

## What's missing — by use case

Surveyed via web research (June 2026) and ESP-IDF v5.2 peripheral inventory.
The Arduino ecosystem confirms these are the "must-have" capabilities for the
~70% of projects we don't currently cover.

### 🔴 Tier 1 — Universal maker peripherals (covers ~80% of hobby ESP32 projects)

| Capability | ESP-IDF API | Common projects | New MCP tools |
|---|---|---|---|
| **GPIO interrupts** | `gpio_isr_handler_add` (HAL has it, no MCP tool) | Buttons, PIR motion, door sensors, rotary encoders | `gpio_watch(pin, edge)`, event stream |
| **OneWire / DS18B20** | bit-bang on RMT or GPIO | Aquarium temp, smoker probes, weather station, thermostat | `onewire_init`, `onewire_search`, `ds18b20_read` |
| **Servo motor** | LEDC with specialized config (50 Hz, 1-2 ms) | Robot arms, pan-tilt cameras, locks | `servo_configure`, `servo_set_angle` |
| **NeoPixel / WS2812B** | RMT peripheral | LED strips/matrices, status indicators, decorations | `neopixel_configure`, `neopixel_set_pixel`, `neopixel_fill` |
| **IR transmit/receive** | RMT peripheral | Universal remote, AC control | `ir_send_nec`, `ir_receive` |
| **Stepper motor** | Software step generation | 3D printers, CNC, blinds | `stepper_configure`, `stepper_move`, `stepper_speed` |
| **Pulse counter** | PCNT peripheral | Wheel encoders, flow meters, anemometers | `pcnt_configure`, `pcnt_read` |
| **Capacitive touch** | Touch sensor peripheral | Touch buttons on the SoC pins, no extra hardware | `touch_configure`, `touch_read` |
| **DAC** | DAC peripheral (2 ch) | Audio out, analog control voltages | `dac_write` |
| **SPI master** | spi_master driver | TFT displays, e-paper, SD card, MAX31855 thermocouple | `spi_bus_init`, `spi_transfer` |
| **UART (1, 2)** | uart_driver | GPS modules, fingerprint readers, modbus, SBUS | `uart_init`, `uart_write`, `uart_read` |
| **HX711 load cell** | bit-bang | Scales, force sensing | `hx711_read` |
| **DHT11/DHT22** | bit-bang | Old-school temp/humidity (still ubiquitous) | `dht_read` |
| **Ultrasonic HC-SR04** | trigger + echo timing | Distance sensing, parking sensors | `ultrasonic_read` |

**Tier 1 outcome:** ~14 new tool families. After this, PhysAgent can drive 80% of
projects you'd find on randomnerdtutorials.com or hackster.io.

### 🟡 Tier 2 — Connectivity & cloud (covers most IoT projects)

| Capability | Use cases | New MCP tools |
|---|---|---|
| **WiFi runtime config** | Provisioning without re-flash | `wifi_scan`, `wifi_connect`, `wifi_status`, `wifi_ap_mode` |
| **mDNS** | Auto-discover as `physagent.local` instead of typing IPs | (advertise on boot, no tool needed) |
| **NTP time** | Scheduled tasks ("turn on at 7am") | `time_sync`, `time_now` |
| **HTTP client** | Webhooks, IFTTT, Slack, custom APIs | `http_get`, `http_post` |
| **MQTT client** | Home Assistant, AWS IoT, Mosquitto | `mqtt_connect`, `mqtt_publish`, `mqtt_subscribe` |
| **NVS key-value** | User-configurable settings | `nvs_set`, `nvs_get`, `nvs_list` |
| **SPIFFS / LittleFS** | Local file storage (logs, configs) | `fs_write`, `fs_read`, `fs_list` |
| **WebSocket auth** | Shared-secret token, basic safety on LAN | (transparent — not an MCP tool) |

### 🟢 Tier 3 — Specialized (pick when needed)

- **BLE** — scan, central, GATT server (so PhysAgent acts as a BLE peripheral)
- **I2S audio** — mic in (INMP441), DAC out (MAX98357), speech assistant projects
- **ESP32-CAM** — JPEG capture, snapshot to file or HTTP, motion-triggered photos
- **TWAI/CAN bus** — automotive, industrial
- **Touch panels** — XPT2046 on resistive screens
- **Deep sleep** — wake on timer / pin / touch (battery projects)
- **OTA updates** — firmware push from the dashboard or agent

### 🔵 Tier 4 — Force multipliers (after Tier 1-2)

These change the *architecture* so adding peripherals stops requiring core
changes — the "Arduino library" model in firmware.

- **Peripheral driver registry** — same idea as the dashboard sensor registry,
  but in C. Each driver = a struct `{name, init, mcp_tools[], cleanup}` that
  registers itself at boot. Adding a new sensor = one file in `firmware/main/drivers/`,
  no edits to `mcp_tools.cpp`.
- **Dynamic tool discovery** — agents fetch the live tool list from the device,
  including which Tier the device supports. Different boards (ESP32 / S2 / S3 /
  C3 / C6) can expose different tool sets from one codebase.
- **Driver hot-plug via JSON** — small drivers (bit-bang sensors) can be defined
  by JSON config sent at runtime, no reflash. Big win for the "AI generates a
  driver from the datasheet" workflow.

---

## Proposed implementation order

This isn't all-or-nothing. Each chunk is independently shippable.

**Sprint 1 — Foundation refactor + GPIO interrupts (2 days)**
Refactor `mcp_tools.cpp` into a driver registry pattern. Move all 17 existing
tools through the new pattern (no behavior change, just structure). Add
`gpio_watch` as the first new capability to validate the pattern.

**Sprint 2 — RMT family: NeoPixel + IR (2 days)**
Adds the single most visually impressive capability (LED strips) and the most
practical (IR remote). Both use the RMT peripheral, share infrastructure.

**Sprint 3 — Motor & sensor breadth (3 days)**
OneWire/DS18B20 driver. Servo. Stepper. HX711. DHT. HC-SR04. Pulse counter.
Each is a small driver in the new registry. After this sprint, PhysAgent
covers the typical hobbyist project space.

**Sprint 4 — Bus expansion (2 days)**
SPI master (TFT, SD, thermocouple). UART (GPS, fingerprint reader). DAC.
Capacitive touch.

**Sprint 5 — Connectivity (2 days)**
WiFi runtime config. mDNS. NTP. HTTP client. MQTT. WebSocket auth.

**Sprint 6 — Persistence + provisioning (2 days)**
NVS exposed. LittleFS exposed. WiFi provisioning flow via the dashboard.

After Sprint 1-6 (~13 days of focused work) we have a firmware that drives
~95% of common ESP32 projects with a uniform MCP API. That's the actual
"Arduino for MCP" milestone.

---

## What we are NOT going to do (anti-goals)

- **Not build a GUI flow editor.** Node-RED style drag-and-drop is a different
  product. We expose the tools; clients can build flow editors on top.
- **Not bake in specific cloud platforms.** No "Blynk" or "Thingsboard" widgets.
  Generic HTTP + MQTT covers them all.
- **Not require an internet connection.** Local-first: Ollama, local dashboard.
  Cloud agents are optional.
- **Not abstract away the ESP32 chip variants** (S2/S3/C3/C6) into a fake
  uniform layer. Expose what the actual chip can do; agents query the manifest.
- **Not target microcontrollers beyond ESP32 (yet).** RP2040 / STM32 / etc. are
  great targets later; one platform done well first.

---

## Decision point

The vision now is clear and so is the gap. Three honest paths:

**Path A — Commit to the roadmap.** Start Sprint 1 (driver registry refactor +
GPIO interrupts) now. Realistic delivery: Tier 1 complete in 1-2 weeks of
focused work, Tier 2 in 2-3 more weeks.

**Path B — Cherry-pick the highest-value driver first.** Skip the registry
refactor, pick *one* capability (probably NeoPixel — most visually impressive)
and add it inline. Use this to validate the demand before investing in the
refactor.

**Path C — Stop and use what's built.** Phase 0-6 is a complete working system
for the project space it covers. Ship as-is and let the next maker fork it.

My honest take: **Path A.** The vision you stated requires it; cherry-picking
drivers means we'll regret the lack of structure at 50 tools. The registry
refactor is small (~1 day) and unlocks everything that follows.
