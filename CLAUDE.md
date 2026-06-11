# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project Overview

This is an **Arduino sketch for an ESP32 microcontroller** that acts as a puzzle game controller for an escape room system ("chata_tajemnic" = "house of mysteries" in Polish). Each ESP32 device controls one puzzle and communicates with a central game server via MQTT over WiFi.

## Build & Upload

This project is an Arduino sketch (`.c` file using Arduino framework). To build and upload:

- **Arduino IDE**: Open `config_all.c`, select your ESP32 board, set the correct COM port, click Upload.
- **PlatformIO**: Create a `platformio.ini` targeting the `esp32dev` board with `arduino` framework, then `pio run --target upload`.

Required libraries (install via Arduino Library Manager or PlatformIO):
- `PubSubClient` — MQTT client
- `ArduinoJson` — JSON serialization/deserialization

There is no build system config (CMakeLists.txt, Makefile, platformio.ini) in this repository — one must be added for your toolchain.

## Architecture

### Per-Puzzle Template Pattern

`config_all.c` is a **template** for a single puzzle instance. To deploy a new puzzle:
1. Change `WIFI_SSID`, `WIFI_PASS`, `MQTT_HOST` in the CONFIG section.
2. Change `PUZZLE_ID` — this drives all MQTT topic names automatically.
3. Replace the dummy puzzle logic in `loop()` (the 10-second auto-solve) with real sensor/actuator code.

### MQTT Communication Protocol

All topics follow the pattern `chata_tajemnic/{PUZZLE_ID}/{channel}`:

| Topic | Direction | Purpose |
|---|---|---|
| `.../cmd` | Server → Device | Commands: `START`, `RESET`, `FORCE_SOLVE` |
| `.../status` | Device → Server | State change notifications |
| `.../telemetry` | Device → Server | Heartbeat every 5 seconds |
| `.../logs` | Device → Server | Debug log messages |

Payloads are JSON. Incoming commands: `{"cmd": "START"}`. Outgoing status: `{"puzzle": "...", "status": "..."}`.

### State Machine

```
IDLE --[START]--> RUNNING --[puzzle solved / FORCE_SOLVE]--> SOLVED
  ^                                                              |
  +-----------------------------[RESET]--------------------------+
```

`puzzleStartTime` is set when entering RUNNING; the actual solve condition belongs in `loop()`.

### Key Implementation Details

- `logMessage()` is a no-op when MQTT is disconnected — log calls before connection are silently dropped.
- WiFi and MQTT reconnection happen on every `loop()` iteration; both functions are idempotent (check connection state before acting).
- `StaticJsonDocument` sizes: 256 bytes for incoming commands, 192 for logs, 128 for status/telemetry. Increase these if adding fields.
- The MQTT client ID used for broker connection is `PUZZLE_ID` — must be unique per device on the broker.
