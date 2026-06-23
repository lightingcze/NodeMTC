# NodeMTCBridge (ESP8266)

RTP-MIDI (AppleMIDI) **MTC Quarter Frame** receiver for **NodeMCU ESP8266** that forwards **only MTC QF** to **DIN MIDI OUT**.

Includes:
- Auto Wi‑Fi captive portal (first boot / when no known Wi‑Fi is available)
- Configurable `Device name` (stored in LittleFS) for web UI + mDNS hostname
- Web status UI (`/`) + JSON API (`/api/status`)
- Optional SPI TFT peripheral support for ST7735S displays with on-device timecode rendering
- Live display layout editor in the web UI, with presets, drag-and-drop preview, saved layout settings, and customizable typography

## Documentation

- `docs/PROJECT.md`
- `docs/SETUP.md`
- `docs/HARDWARE.md`
- `docs/WEB_UI.md`
- `docs/TROUBLESHOOTING.md`

## Hardware

### Recommended MIDI OUT wiring (reliable)

- Use **UART1 TX-only** on ESP8266: `D4 / GPIO2` (`Serial1`) @ `31250 baud`
- Use a **74HCT125** powered from **5V** to get a proper 5V MIDI OUT signal

**Connections**
- `NodeMCU D4/GPIO2 (Serial1 TX)` → `74HCT125 1A`
- `74HCT125 1OE` → `GND` (enable output)
- `74HCT125 VCC` → `+5V` (USB 5V/VIN)
- `74HCT125 GND` → `GND`
- `74HCT125 1Y` → `220Ω` → `DIN pin 5`
- `+5V` → `220Ω` → `DIN pin 4`
- `GND` → `DIN pin 2`

Wiring diagram: `assets/wiring.png`.

## Arduino IDE setup

1. Boards Manager: install **ESP8266 by ESP8266 Community**
2. Library Manager: install
   - **WiFiManager** (tzapu)
   - **AppleMIDI** (lathoub)
   - **MIDI Library** (FortySevenEffects)
3. Open `NodeMTCBridge/NodeMTCBridge.ino`
4. Select board: e.g. `NodeMCU 1.0 (ESP-12E Module)`
5. Upload

## First boot / Wi‑Fi configuration

- If the device cannot connect to saved Wi‑Fi credentials, it starts an AP:
  - `NodeMTC-Setup-<chipid>`
- Connect to that AP and set:
  - Wi‑Fi SSID + password
  - Device name
- After saving, it reboots and starts the normal mode.

## Web UI

- Open `http://<device-ip>/`
- Optional: `http://<device-name>.local/` (mDNS, depends on your network)
- JSON: `http://<device-ip>/api/status`
- Peripheral settings: `http://<device-ip>/` -> `Periferie`
- Display preview and layout presets: `http://<device-ip>/` -> `Display Preview` / `Layout`

## Display support

The firmware can drive an **ST7735S TFT over SPI** and show the current MTC timecode directly on the device.

Important:
- **ST7735S is SPI, not I2C**
- Use the on-page peripheral settings to enable the display and adjust rotation/tab variant
- The display is configured in LittleFS, so settings survive reboot
- The module pin labels on the breakout are typically `BLK`, `CS`, `DC`, `RST`, `SDA`, `SCL`, `VCC`, `GND`
- Display autostart is delayed until Wi‑Fi and the web server are ready; you can also trigger `Test display` from the UI
- The UI also includes a display diagnostic tool that cycles colors and reports config/pin warnings
- The UI is split into tabs for `Setup periferie`, `Display Layout setup`, and `Log and Diag`
- The UI also includes a live 160x128 display preview, layout presets, drag-to-position controls for the header, Wi-Fi line, divider, timecode, and info rows, plus three user layout profiles
- The layout editor can change position, font, color, and alignment for the timecode and each info row
- Timecode scaling is driven by two faders for X and Y, each going up to `5x`
- Available info sources include FPS, age, IP, SSID, RSSI, channel, uptime, QF count, QF rate, forwarded count, reset reason, mDNS, health, MTC state, session count, gateway, DNS, MAC, heap free, flash size, and chip ID
- Important limitation: without a readback line, the firmware cannot electrically prove cable continuity; it relies on visual self-test and config sanity checks
- Recommended software-controlled `BLK` pin is `D6 / GPIO12`
- `D3 / GPIO0` can be used for `BLK`, but that pin is a boot strap pin and must not be held low during reset

## RTP-MIDI / MTC

- RTP‑MIDI session name is **fixed at compile time** to `NodeMTC`
- The bridge forwards **only** MTC Quarter Frame (`0xF1`) to DIN MIDI OUT

## Files

- Sketch: `NodeMTCBridge/NodeMTCBridge.ino`
- Diagram: `NodeMTCBridge/assets/wiring.png`
