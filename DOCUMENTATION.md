# Micronova N100 — ESP32-C3 Bridge: Full Documentation

Firmware **4.6.4** · GPL-3.0 (see `LICENSE`).

All board-, network- and account-specific values are written as **variables in `<...>`** below so
this manual works with any ESP32-C3 board, IP range, WiFi/MQTT/OTA password and topic layout.
Fill in the values for your installation using the table in
[Configuration variables](#configuration-variables).

This package contains a standard-layout PlatformIO project for the Micronova N100 pellet
stove in its own `PlatformIO/` folder, together with the decoded register map, the read-only
scan data, and the Home Assistant integration details.

### Origin, credits and license

Licensed under **GPL-3.0** (`LICENSE`), same as the upstream project.

- **Original code:** [fabrizioromanelli/Pellet-Stove-Control](https://github.com/fabrizioromanelli/Pellet-Stove-Control),
  Copyright (C) Fabrizio Romanelli — the stove serial protocol, base MQTT bridge,
  WiFiManager configuration portal, ArduinoOTA and the original Home Assistant discovery design.
- **This build is a derivative work:** it began as the ESP32-C3 port (hardware UART1, pin map,
  receiver-enable timing, LittleFS config, web OTA) and added substantial new functionality
  based on the actual code and on the decoded registers of this N100 board:
  `PR01`–`PR55` menu decoding and `<base>/param/set` editing with validation and four
  read-only safety limits; room setpoint on EEPROM `0x7D` (0.5 °C) plus `A<temp>` /
  `tempsetauto` on `0x8B`; corrected power-on frame RAM `0x21` = `0x01`; full read-only
  RAM/EEPROM scan and `<base>/reg` reads; near real-time 5 s/2 s polling; exhaust fan
  sensors; English state names; 47 Home Assistant discovery entities with obsolete-config
  cleanup. The register analyses and documentation in `docs/` and `scans/` were produced
  for this build.

---

## Package layout

| Path | Contents |
|---|---|
| `PlatformIO/` | **The PlatformIO project in its own folder** — open this folder in PlatformIO / VS Code |
| `PlatformIO/platformio.ini`, `PlatformIO/partitions.csv` | Standard PlatformIO configuration (two ESP32-C3 environments, no custom `src_dir`) |
| `PlatformIO/src/main.ino` | Complete firmware: MQTT, HA discovery, stove protocol, controls, web UI |
| `PlatformIO/include/board_config.h` | Pin defaults for the ESP32-C3 |
| `PlatformIO/data/mqtt_config.example.txt` | Template for LittleFS `/mqtt_config.txt` (no real credentials) |
| `PlatformIO/binaries/firmware-4.6.4-esp32-c3-usb.bin` | Prebuilt binary for native-USB C3 boards (e.g. SuperMini) |
| `DOCUMENTATION.md` | **This file** — how it works, control, decoded data, HA integration |
| `README.md` | Full upstream-style manual (hardware, wiring, build, OTA, protocol, safety) |
| `docs/n100_eeprom_parameters.md` | Confirmed `PR01`–`PR55` menu map, formulas, open points |
| `docs/other_micronova_boards.md` | Other Micronova boards/maps, wiring checks, ESPHome alternatives |
| `docs/micronova_stove_commands_mapping.xlsx` | Command/register mapping spreadsheet |
| `docs/Schematics.png` | Interface PCB schematic |
| `esphome/` | ESPHome configs: `micronova_n100_c3.yaml` + card for this project, and older I023_6 reference configs |
| `scans/scan_summary.md` | Evidence for every confirmed and candidate register |
| `scans/scan_union_annotated.csv`, `scan_union_table.csv`, `scan_union_values.txt` | Merged results of nine full RAM+EEPROM dumps |
| `scans/scan_results*.txt`, `scan_web_*.json` | Individual raw dumps |

### Configuration variables

Nothing in the firmware is tied to one board or one network. Replace these placeholders in the
commands and examples throughout this manual:

| Variable | Meaning | Where it comes from |
|---|---|---|
| `<WIFI_SSID>` / `<WIFI_PASSWORD>` | WiFi network and password | config portal; stored in ESP32 NVS |
| `<MQTT_HOST>` | MQTT broker IP or hostname | config portal / `/mqtt_config.txt`, line 1 |
| `<MQTT_PORT>` | MQTT broker port, default `1883` | config portal / line 2 |
| `<MQTT_BASE_TOPIC>` (also `<base>` in topics) | topic prefix for this stove, no trailing `/`, e.g. `pelletstove` | config portal / line 3 |
| `<MQTT_USER>` / `<MQTT_PASSWORD>` | broker credentials; leave empty for anonymous broker | config portal / lines 4–5 |
| `<HA_PREFIX>` | Home Assistant discovery prefix, default `homeassistant` | config portal / line 6 |
| `<BOARD_IP>` | IP assigned to the ESP32-C3 by your DHCP server | router / DHCP reservation; used for the web UI and OTA |
| `<MAC_HEX>` | 12 lowercase hex digits of the board's WiFi MAC | firmware computes it at boot (`deviceId`) |
| `<CLIENT_ID>` | `PS-<MAC_HEX>` — stable MQTT client id | firmware `reconnect()` |
| `<HA_DEVICE_ID>` | `pellet_stove_<MAC_HEX>` — HA device identifier and discovery topic segment | firmware `publishDiscovery()` |
| `<OTA_USER>` / `<OTA_PASSWORD>` | login for the web OTA page and ArduinoOTA | `OTA_USER` / `OTA_PASSWORD` in `PlatformIO/src/main.ino` (defaults `admin` / `micronova` — change before exposing the board) |
| `<FW_BIN>` | compiled firmware binary | `PlatformIO/.pio/build/esp32-c3-usb/firmware.bin` or `PlatformIO/binaries/firmware-4.6.4-esp32-c3-usb.bin` |

Discovery prefix is also the topic the board listens to for Home Assistant availability:
`<HA_PREFIX>/status` (plus `homeassistant/status` when a custom prefix is used).

### Quick start

1. From `PlatformIO/`: `pio run -e esp32-c3-usb -t upload` (or `-e esp32-c3` for UART0
   console), or upload `<FW_BIN>` via the web OTA page at `http://<BOARD_IP>/`.
2. On first boot connect to WiFi `PelletStove-Setup` (`192.168.4.1`) and set `<WIFI_SSID>`,
   `<WIFI_PASSWORD>`, `<MQTT_HOST>`, `<MQTT_PORT>`, `<MQTT_BASE_TOPIC>`, `<MQTT_USER>`,
   `<MQTT_PASSWORD>` and `<HA_PREFIX>`.
3. Home Assistant automatically discovers one **Pellet Stove** device (`<HA_DEVICE_ID>`) with
   ~47 entities, provided `<HA_PREFIX>` matches HA's MQTT discovery prefix.
4. Use the climate card, the Target temperature slider, the Power switch, the Power level
   select and the `PRnn` number controls. Raw register writes stay disabled.

---

## 1. How it works

### 1.1 Hardware

An ESP32-C3 sits between the stove's Micronova controller and WiFi/MQTT, connected
through the optocoupler-isolated interface PCB. UART0 stays free for USB/serial debug;
the stove single-wire bus is on UART1.

| Signal | Default | Note |
|---|---|---|
| `STOVE_TX_PIN` | GPIO3 | toward the stove bus |
| `STOVE_RX_PIN` | GPIO4 | from the stove bus |
| `STOVE_ENABLE_RX_PIN` | GPIO5 | HIGH while transmitting, LOW to listen; 10 kΩ pull-up recommended |

The receiver side of the interface PCB is powered from the 5 V terminal of the DB-9
interface on this N100. Always keep the optocoupler isolation; never connect the stove
side directly to the C3. See `README.md` → *Hardware* and `docs/Schematics.png` for
wiring checks and the alternate 17 V L023 boards.

### 1.2 Stove serial protocol

Single-wire, **1200 baud, 8 data bits, no parity, 2 stop bits (8N2)**, ~1 ms between bytes.
The board drives `ENABLE_RX` HIGH while sending, then LOW and clears the UART buffer before
listening.

| Operation | Frame sent by board | Stove reply |
|---|---|---|
| Read | `[opcode, address]` | `[checksum, value]` |
| Write | `[opcode, address, value, checksum]` | – (verified by a subsequent read) |

| Opcode | Meaning |
|---|---|
| `0x00` | `RAM_READ` |
| `0x80` | `RAM_WRITE` |
| `0x20` | `EEPROM_READ` |
| `0xA0` | `EEPROM_WRITE` |

Checksum is `(uint8_t)(opcode + address + value)` for writes. For reads the reply is
accepted when `(uint8_t)(reply[0] - reply[1]) == (uint8_t)(opcode + address)`; mismatched
replies are discarded and the read is retried until two replies agree.

### 1.3 Polling, commands and safety switches

- Normal poll every **5 s**; for **30 polls** after any command the interval drops to **2 s**
  so Home Assistant sees the result quickly. Every poll only reads.
- Live values (state, ambient, flue, exhaust, setpoints) are read every cycle.
- Menu parameters are read **one per poll in round-robin order** (~3 min for all 34);
  triggering a scan refreshes all of them at once.
- MQTT commands are queued in `callback()` and sent from `loop()` to avoid bus collisions.
  An `EEPROM_WRITE` is followed by a read-back (with retries, because the controller commits
  EEPROM asynchronously) and the stored value is republished on `<base>/param/prNN`.

Compile-time switches at the top of the `.ino`:

| Define | Value | Effect |
|---|---|---|
| `ALLOW_RAW_WRITES` | `0` | `<base>/reg` accepts `R …` reads only; every `W …` is dropped |
| `ALLOW_STOVE_COMMANDS` | `1` | Normal controls (`ON`/`OFF`, `P`, `T`, `A`, `E`, `param/set`) enabled |
| `ON_VIA_KEYPAD` | `0` | `ON` writes `0x01` to RAM `0x21`; set `1` only for boards that use the keypad frame `0x5A` in RAM `0x58` |
| `TEMP_SET_MIN` / `TEMP_SET_MAX` | `5` / `40` | Range of both temperature sliders and commands (°C) |

The four safety limits **PR10, PR14, PR15, PR41** are refused by `handleParameterSet()`
and remain read-only diagnostic sensors in Home Assistant.

### 1.4 Stove states (`<base>/state`, index = RAM `0x21`)

| Code | Text | `<base>/onoff` |
|---|---|---|
| 0 | Off | `OFF` |
| 1 | Start-up | `ON` |
| 2 | Pellet loading | `ON` |
| 3 | Ignition | `ON` |
| 4 | Running | `ON` |
| 5 | Brazier cleaning | (none) |
| 6 | Final cleaning | `OFF` |
| 7 | Standby | `OFF` |
| 8 | Out of pellets | (none) |
| 9 | Ignition failure | `OFF` |
| 10 | Alarm | (none) |

`onoff` is published retained with a 1 s delay after a state change, and immediately when
an `ON`/`OFF` command is sent.

---

## 2. How to control

### 2.1 MQTT topics

Replace `<base>` with your `<MQTT_BASE_TOPIC>` (e.g. `pelletstove`). `~` in the
Home Assistant discovery configs means `<base>`.

| Topic | Direction | Retained | Content |
|---|---|---|---|
| `<base>/cmd` | to stove | – | `ON`, `OFF`, `P0`–`P5`, `F0`–`F5`, `T<temp>`, `A<temp>`, `E` |
| `<base>/param/set` | to stove | – | editable parameter write, `prNN=<menu value>` (e.g. `pr45=20`) |
| `<base>/state` | from stove | yes | English state text (table above) |
| `<base>/onoff` | from stove | yes | `ON` / `OFF` |
| `<base>/ambtemp` | from stove | yes | ambient temperature, 0.5 °C steps |
| `<base>/tempset` | from stove | yes | **room target temperature**, 0.5 °C steps (°C) |
| `<base>/tempsetauto` | from stove | yes | secondary "auto" target, whole °C (candidate meaning) |
| `<base>/fumetemp` | from stove | yes | flue gas temperature (°C) |
| `<base>/exhaustrpm` | from stove | yes | live exhaust fan speed, rpm (RAM `0x42` × 10) |
| `<base>/exhaustset` | from stove | yes | requested exhaust fan speed, rpm (RAM `0x37` × 10) |
| `<base>/power` | from stove | yes | flame power 0–5 |
| `<base>/fan` | from stove | yes | fan speed 0–5 (0 = auto), display only |
| `<base>/param/prNN` | from stove | yes | decoded menu parameter value in menu units |
| `<base>/connection` | from board | no | `Connected` after each successful poll |
| `<base>/status` | from board | yes | `online` / `offline` (last will) |
| `<base>/reg` | to stove | – | raw register read; writes require `ALLOW_RAW_WRITES 1` |
| `<base>/reg/<ram\|eeprom>/<addr>` | from board | yes | value read by a raw request |
| `<base>/reg/result` | from board | no | result of a raw request |
| `<base>/scan` | to board | – | publish `1` to start a read-only full dump |
| `<base>/scan/...` | from board | – | per-address dump results and `status` (`running` / `done`) |

### 2.2 Command mapping (`<base>/cmd`)

| Command | Effect | Written to |
|---|---|---|
| `ON` | power on | RAM `0x21` = `0x01` (since 4.6.4; the old `0x5A` in RAM `0x58` does nothing on this stove) |
| `OFF` | power off | RAM `0x21` = `0x00` |
| `P0` … `P5` | flame power 0–5 | EEPROM `0x7F` |
| `F0` … `F5` | **ignored** (fan commands do nothing on this stove) | – |
| `T<temp>` | **room target temperature**, 5–40 °C, 0.5 °C steps (`T27.5` valid) | EEPROM `0x7D`, raw = °C × 2 |
| `A<temp>` | secondary "auto" target, 5–40 °C, whole °C | EEPROM `0x8B`, raw = °C |
| `E` | reset error (same frame as `OFF`) | RAM `0x21` = `0x00` |

`P`, `T` and `A` are **EEPROM writes** (≈10 000 write cycles). Do not drive them from
frequent automations. `T` is the setpoint used by the thermostat card and the
**Target temperature** entity; `A` is a separate whole-degree setpoint labelled
**Target temp auto?** because its exact role on this stove is unproven.

Examples (set the four variables for your broker; omit `-u`/`-P` if the broker is anonymous):

```sh
mosquitto_pub -h <MQTT_HOST> -p <MQTT_PORT> -u <MQTT_USER> -P '<MQTT_PASSWORD>' \
  -t <base>/cmd -m 'ON'
mosquitto_pub -h <MQTT_HOST> -p <MQTT_PORT> -u <MQTT_USER> -P '<MQTT_PASSWORD>' \
  -t <base>/cmd -m 'T27.5'
```

Verified on the stove: `T27.5` → EEPROM `0x7D` = `55`, `tempset` = `27.50`;
`T28` → `0x7D` = `56`, `tempset` = `28.00`; `A20` → `0x8B` = `20`,
`tempsetauto` = `20`, with `0x7D` unchanged.

### 2.3 Editable parameters (`<base>/param/set`)

Payload format: `prNN=<final menu value>`, case-insensitive. The firmware looks up the
parameter, refuses the four safety limits, validates the value against the parameter's
min/max, applies the inverse scaling from `docs/n100_eeprom_parameters.md`, queues
`EEPROM_WRITE` to address `PR − 1`, then reads back and publishes `<base>/param/prNN`.

```sh
mosquitto_pub -h <MQTT_HOST> -u <MQTT_USER> -P '<MQTT_PASSWORD>' \
  -t <base>/param/set -m 'pr45=20'   # Power change time = 20 s
mosquitto_pub -h <MQTT_HOST> -u <MQTT_USER> -P '<MQTT_PASSWORD>' \
  -t <base>/param/set -m 'pr06=0.9'  # Pellet feed P1 = 0.9 (raw 9)
mosquitto_pub -h <MQTT_HOST> -u <MQTT_USER> -P '<MQTT_PASSWORD>' \
  -t <base>/param/set -m 'pr10=100'  # REFUSED: safety limit
```

Editable: all confirmed `PR01`–`PR55` parameters **except PR10, PR14, PR15, PR41**.

### 2.4 Raw register access and read-only scan

`<base>/reg` accepts `R <ram|eeprom> <hex-address>` and (only with `ALLOW_RAW_WRITES 1`)
`W <ram|eeprom> <hex-address> <decimal-or-0x-value>`. Example: `R eeprom 8B`.
Every read is repeated until two replies agree, then published retained as
`<base>/reg/<area>/<addr>` and non-retained as `<base>/reg/result`.

The full read-only dump is available at `http://<BOARD_IP>/scan` (JSON at `/scan.json`,
`POST /scan/start`, `POST /scan/clear`) or by publishing `1` to `<base>/scan`. It reads all
256 RAM + 256 EEPROM addresses using read opcodes only, taking ~2–3 minutes.

### 2.5 Actually used MQTT setup and how-to

This is the exact MQTT behaviour implemented in `PlatformIO/src/main.ino`; none of the addresses
below are secret, but the host, port, credentials, base topic and prefix depend on your setup.

**Configuration stored on the board** (`/mqtt_config.txt` on LittleFS, written by the
`PelletStove-Setup` portal — six lines, one value per line, no labels):

```text
<MQTT_HOST>
<MQTT_PORT>
<MQTT_BASE_TOPIC>
<MQTT_USER>
<MQTT_PASSWORD>
<HA_PREFIX>
```

`data/mqtt_config.example.txt` is a credential-free template for preconfiguring a board with
`pio run -t uploadfs`. WiFi credentials are stored separately in ESP32 NVS.

**Connection details (from the code):**

| Item | Value |
|---|---|
| Client id | `<CLIENT_ID>` = `PS-<MAC_HEX>` (fixed, not random — avoids a stale `offline` last will arriving after a reconnect) |
| Last will | `<base>/status` = `offline`, retained, QoS 0; `online` is published after a successful connect |
| Credentials | `<MQTT_USER>` / `<MQTT_PASSWORD>` sent only when a user is configured; otherwise anonymous |
| Reconnect | up to 30 s, retrying every 5 s |
| Subscriptions | `<base>/cmd`, `<base>/param/set`, `<base>/reg`, `<base>/scan`, `<HA_PREFIX>/status` (and `homeassistant/status` when `<HA_PREFIX>` is custom) |
| On connect | publishes `<base>/status = online`, all retained entity values, then retained discovery configs under `<HA_PREFIX>/<component>/<HA_DEVICE_ID>/<object>/config` |
| On HA online | `publishDiscovery()` runs again, so entities reappear after an HA restart |
| Retained topics | all `<base>/state`, `onoff`, `ambtemp`, `tempset`, `tempsetauto`, `fumetemp`, `exhaustrpm`, `exhaustset`, `power`, `fan`, `param/prNN`, `status`, `reg/<area>/<addr>`, and all discovery configs |
| Non-retained | `<base>/connection` (`Connected` after each successful poll), `<base>/reg/result`, `<base>/scan/...` |
| Discovery device | identifiers `["<HA_DEVICE_ID>"]`, name `Pellet Stove`, `sw_version` `4.6.4`, availability topic `<base>/status` |
| Polling | 5 s normally, 2 s for 30 polls after a command; menu parameters round-robin, one per poll |

**Step-by-step how-to (command line):**

```sh
# 1. Watch every topic of this stove (replace the variables)
mosquitto_sub -h <MQTT_HOST> -p <MQTT_PORT> -u <MQTT_USER> -P '<MQTT_PASSWORD>' \
  -t '<base>/#' -v

# 2. In another terminal: start the stove, then set 27.5 °C
mosquitto_pub -h <MQTT_HOST> -p <MQTT_PORT> -u <MQTT_USER> -P '<MQTT_PASSWORD>' \
  -t <base>/cmd -m 'ON'
mosquitto_pub -h <MQTT_HOST> -p <MQTT_PORT> -u <MQTT_USER> -P '<MQTT_PASSWORD>' \
  -t <base>/cmd -m 'T27.5'

# 3. Verify in the first terminal:
#    <base>/state       -> Pellet loading / Ignition / Running
#    <base>/onoff       -> ON
#    <base>/tempset     -> 27.50
#    <base>/param/pr45  -> decoded menu value of PR45

# 4. Stop the stove
mosquitto_pub -h <MQTT_HOST> -p <MQTT_PORT> -u <MQTT_USER> -P '<MQTT_PASSWORD>' \
  -t <base>/cmd -m 'OFF'

# 5. Read a raw register (read-only; raw writes are compiled out)
mosquitto_pub -h <MQTT_HOST> -p <MQTT_PORT> -u <MQTT_USER> -P '<MQTT_PASSWORD>' \
  -t <base>/reg -m 'R eeprom 7D'

# 6. Trigger the full read-only RAM/EEPROM scan
mosquitto_pub -h <MQTT_HOST> -p <MQTT_PORT> -u <MQTT_USER> -P '<MQTT_PASSWORD>' \
  -t <base>/scan -m '1'
```

**Step-by-step how-to (Home Assistant MQTT publish service):**

```yaml
service: mqtt.publish
data:
  topic: <base>/cmd
  payload: "T27.5"
```

For normal use prefer the discovered entities in section 4.2 instead of raw `mqtt.publish`:
they already use the right topics and command templates.

---

## 3. Decoded stuff: registers and parameters

### 3.1 Runtime registers polled by the firmware

| Value | Area | Address | Write | Format | Status |
|---|---|---|---|---|---|
| Stove state | RAM | `0x21` | `0x01` on / `0x00` off | state index | **confirmed** |
| Ambient temperature | RAM | `0x01` | – | °C = raw / 2 | **confirmed**; no ambient offset register is known |
| Flue gas temperature | RAM | `0x5A` | – | °C (raw) | **confirmed** (`0x3E` on reference N100) |
| Exhaust fan speed (live) | RAM | `0x42` | – | rpm = raw × 10 | strongly supported (matches menu) |
| Exhaust fan setpoint | RAM | `0x37` | – | rpm = raw × 10 | strongly supported (tracks `0x42`) |
| Room target temperature | EEPROM | `0x7D` | `0x7D` | °C = raw / 2 (0.5 °C steps) | **confirmed by write test** |
| "Auto" target temperature | EEPROM | `0x8B` | `0x8B` | °C (whole degrees) | separate setting; meaning **unproven** |
| Flame power | EEPROM | `0x7F` | `0x7F` | 0–5 | **confirmed** (`0x89` on reference N100) |
| Fan speed | EEPROM | `0x81` | – (display only) | 0–5 (0 = auto) | **confirmed** (`0x8A` on reference N100) |

Not used on this board: `0x89` = `255` (power setting of other maps), `0x8A` = `5`
(limit/parameter, not the fan setting), `0x3E` (not the flue temperature).

### 3.2 Confirmed EEPROM menu map (`address = PR number − 1`)

Cross-referenced against the official Micronova configuration menus
`M8-1 FACTORY SETTINGS`, `M8-2 VARIOUS ADJUSTMENTS`, `M8-3 PELLET TYPE`, `M8-4 CHIMNEY TYPE`.
No setting was changed to prove this map; the stored bytes matched the official menu values.

| PR | Parameter | EEPROM | Raw | Menu value | Formula |
|---|---|---|---|---|---|
| PR01 | Ignition timeout | `0x00` | 15 | 15 s | `raw` |
| PR02 | Start-up time | `0x01` | 5 | 5 s | `raw` |
| PR03 | Cleaning interval | `0x02` | 45 | 45 min | `raw` |
| PR04 | Ignition pellet feed | `0x03` | 20 | 2.0 | `raw / 10` |
| PR05 | Start-up pellet feed | `0x04` | 15 | 1.5 | `raw / 10` |
| PR06 | Pellet feed P1 | `0x05` | 9 | 0.9 | `raw / 10` |
| PR07 | Pellet feed P5 | `0x06` | 15 | 1.5 | `raw / 10` (see open points) |
| PR08 | Exhaust RPM cleaning | `0x07` | 255 | 2800 rpm | `(raw + 25) × 10` |
| PR09 | Pellet feed cleaning | `0x08` | 8 | 0.8 | `raw / 10` |
| PR10 | **Shutdown temperature (safety)** | `0x09` | 70 | 100 °C | `raw + 30` |
| PR11 | Alarm delay | `0x0A` | 60 | 6.0 min | `raw / 10` |
| PR12 | Cleaning duration | `0x0B` | 30 | 30 s | `raw` |
| PR13 | Minimum temperature | `0x0C` | 20 | 50 °C | `raw + 30` |
| PR14 | **Maximum temperature (safety)** | `0x0D` | 200 | 230 °C | `raw + 30` |
| PR15 | **Fan temperature (safety)** | `0x0E` | 40 | 70 °C | `raw + 30` |
| PR16 | Exhaust RPM ignition | `0x0F` | 131 | 1560 rpm | `(raw + 25) × 10` |
| PR17 | Exhaust RPM start-up | `0x10` | 170 | 1950 rpm | `(raw + 25) × 10` |
| PR18 | Exhaust RPM P1 | `0x11` | 85 | 1100 rpm | `(raw + 25) × 10` |
| PR19 | Exhaust RPM P5 | `0x12` | 135 | 1600 rpm | `(raw + 25) × 10` |
| PR20 | Room fan P1 | `0x13` | 24 | 180 U | `(raw + 12) × 5` |
| PR21 | Room fan P5 | `0x14` | 33 | 225 U | `(raw + 12) × 5` |
| PR38 | Re-ignition delay | `0x25` | 5 | 5 s | `raw` |
| PR39 | Exhaust fan shutdown | `0x26` | 16 | 16 | `raw` |
| PR40 | Pre-loading time | `0x27` | 49 | 49 s | `raw` |
| PR41 | **Flame detection timeout (safety)** | `0x28` | 140 | 140 s | `raw` |
| PR42 | Exhaust RPM pre-loading | `0x29` | 160 | 1850 rpm | `(raw + 25) × 10` |
| PR43 | Temperature differential | `0x2A` | 2 | 1.0 °C | `raw / 2` |
| PR44 | Automatic mode delay | `0x2B` | 9 | 0.9 min | `raw / 10` |
| PR45 | Power change time | `0x2C` | 20 | 20 s | `raw` |
| PR46 | Remote control | `0x2D` | 0 | 0 (off) | `raw` |
| PR47 | Keyboard lock | `0x2E` | 0 | 0 (off) | `raw` |
| PR48 | Power failure recovery | `0x2F` | 20 | 20 s | `raw` |
| PR54 | Pellet correction | `0x35` | 13 | 4 | `raw − 9` (see open points) |
| PR55 | Exhaust fan correction | `0x36` | 10 | 1 | `raw − 9` (see open points) |

Scaling rule summary: times/counts/percentages `raw`; feed and delays `raw / 10`;
temperatures `raw + 30`; exhaust RPM `(raw + 25) × 10`; room fan `(raw + 12) × 5`;
differential `raw / 2`; corrections `raw − 9`.

### 3.3 Confirmed vs. unproven

**Confirmed by controlled writes / exact menu match**
- Room setpoint EEPROM `0x7D` (raw = °C × 2): `27.5 °C → 55`, `28.0 °C → 56`, and
  `tempset` follows the stored value. Earlier history `60 → 56` matched `30.0 → 28.0 °C`.
- Power-on RAM `0x21 = 0x01` (4.6.4): turned the stove from `Off` (ram21 `0`) to
  `Pellet loading` (ram21 `2`). `OFF` uses `0x00` in the same register.
- The full `PR` table above (addresses + scaling match the official menu values).
- Ambient = RAM `0x01` / 2; flue = RAM `0x5A`.

**Still candidates / unproven**
- `0x8B` (whole °C): independent of the room setpoint, exposed as **Target temp auto?**.
  Its exact meaning is unproven.
- Exhaust `0x42` / `0x37` (raw × 10 rpm): strongly supported by matching the menu, but not
  proven by a controlled change.
- `PR07` — menu list says `0.5`, stored `15` decodes to `1.5`.
- `PR54` / `PR55` — `raw − 9` matches the supplied values; the signed correction range
  (`−9 … +9`?) is not proven.
- Unlabelled EEPROM blocks: `0x15`–`0x24` (likely PR22–PR37), `0x30`–`0x34` (likely
  PR49–PR53), `0x38`–`0x41` (two five-point fan curves), `0x43`/`0x45`/`0x46`/`0x5A`
  (`144`), `0x63`/`0x64` (`114`/`126`), `0x7E`/`0x80` (`51`/`60`), `0x8A` (`5`).
- No ambient-temperature correction/offset register has been identified in the confirmed
  menu map or the dumps.

See `scans/scan_summary.md` for the nine-dump evidence table and full candidate list.

---

## 4. Home Assistant integration

### 4.1 Discovery

The firmware publishes retained MQTT discovery configs on every broker connection and when
Home Assistant comes back online (`<HA_PREFIX>/status = online`). The device identifier is
`<HA_DEVICE_ID>` = `pellet_stove_<MAC_HEX>`, name **Pellet Stove**, `sw_version` = firmware
version. Keep `<HA_PREFIX>` in the config portal and in HA (*Settings → Devices & services →
MQTT → Configure*) identical. With the default prefix `<HA_PREFIX>` = `homeassistant`, the
discovery config topics look like
`homeassistant/climate/<HA_DEVICE_ID>/thermostat/config`.

### 4.2 Entities

| Entity | Type | Topics / command | Notes |
|---|---|---|---|
| `climate.pellet_stove` | Thermostat | state `~/state`, mode `~/onoff`, target `~/tempset` ← `T{{ value }}`, current `~/ambtemp` | `off`/`heat`, 5–40 °C, **0.5 °C step** |
| `number.pellet_stove_target_temperature` | number (slider) | `~/tempset` ← `T<temp>` | **Target temperature**, 5–40 °C, 0.5 °C step |
| `number.pellet_stove_target_temp_auto` | number (slider) | `~/tempsetauto` ← `A<temp>` | **Target temp auto?**, 5–40 °C, 1 °C step (whole-degree register) |
| `switch.pellet_stove_power` | switch | `~/onoff` ← `ON`/`OFF` | remote start/stop |
| `select.pellet_stove_power_level` | select | `~/power` ← `P0`–`P5` | flame power |
| `number.pellet_stove_prNN` | 30 number controls | `~/param/prNN` ← `~/param/set` | decoded menu units, min/max/step per parameter |
| `sensor.pellet_stove_pr10`, `pr14`, `pr15`, `pr41` | diagnostic sensors | `~/param/prNN` | safety limits, read-only |
| `sensor.pellet_stove_state` | enum sensor | `~/state` | English state text |
| `sensor.pellet_stove_ambient_temperature` | sensor | `~/ambtemp` | °C |
| `sensor.pellet_stove_fumes_temperature` | sensor | `~/fumetemp` | °C |
| `sensor.pellet_stove_exhaust_fan_speed` | sensor | `~/exhaustrpm` | live rpm |
| `sensor.pellet_stove_exhaust_fan_setpoint` | diagnostic sensor | `~/exhaustset` | requested rpm |
| `sensor.pellet_stove_fan_level` | diagnostic sensor | `~/fan` | display only; `Fx` ignored |
| `button.pellet_stove_error_reset` | button | `~/cmd` (`E`) | same frame as `OFF` |
| `binary_sensor.pellet_stove_connection` | diagnostic | `~/status` | `online` / `offline` |

Stale entities are cleaned up automatically on connect: the old read-only
`target_temperature_setting` and `power_setting` sensor discovery configs, and the old
`fan_speed` select, are deleted. There is no `select.pellet_stove_fan_speed` entity.

### 4.3 Example HA usage

Call services directly or from automations:

```yaml
# Set the room target temperature to 27.5 °C
service: number.set_value
target:
  entity_id: number.pellet_stove_target_temperature
data:
  value: 27.5

# Start or stop the stove
service: switch.turn_on
target:
  entity_id: switch.pellet_stove_power
```

Avoid changing `T`/`A`/`P` or `param/set` in fast loops — those write EEPROM. Reading the
sensors and toggling `ON`/`OFF` (RAM write) is cheap.

If you prefer a manual MQTT publish in HA:

```yaml
service: mqtt.publish
data:
  topic: <base>/cmd
  payload: "T27.5"
```

### 4.4 MQTT tool scripts used for verification (outside this package)

`mosquitto_sub -h <MQTT_HOST> -p <MQTT_PORT> -u <MQTT_USER> -P '<MQTT_PASSWORD>' -t '<base>/#' -v`
shows all live values; add `-t '<HA_PREFIX>/#'` to inspect the retained discovery configs and
their `sw_version`. See [2.5](#25-actually-used-mqtt-setup-and-how-to) for more examples.

---

## 5. Build, flash and OTA

```sh
# From the PlatformIO/ folder
pio run -e esp32-c3              # UART0 console (DevKitM-1)
pio run -e esp32-c3-usb          # native USB CDC (SuperMini / XIAO ESP32C3)
pio run -e esp32-c3-usb -t upload
pio run -t erase                 # if LittleFS partition size changed
```

Web OTA (recommended): open `http://<BOARD_IP>/`, log in with `<OTA_USER>` / `<OTA_PASSWORD>`
(defaults `admin` / `micronova` in `PlatformIO/src/main.ino` — change `OTA_USER` and
`OTA_PASSWORD` before exposing the board), and upload `<FW_BIN>`.
ArduinoOTA is also enabled with the same credentials; its host name is `<MQTT_BASE_TOPIC>` with
`/` replaced by `_`.

Direct curl upload:

```sh
curl -u <OTA_USER>:<OTA_PASSWORD> \
  -F "update=@<FW_BIN>;filename=firmware.bin" \
  http://<BOARD_IP>/update
```

First-boot portal: `PelletStove-Setup` → `192.168.4.1`. Settings are stored in LittleFS
`/mqtt_config.txt` (line order: `<MQTT_HOST>`, `<MQTT_PORT>`, `<MQTT_BASE_TOPIC>`,
`<MQTT_USER>`, `<MQTT_PASSWORD>`, `<HA_PREFIX>` — see
`PlatformIO/data/mqtt_config.example.txt`) and WiFi credentials in NVS. The portal restarts
after 3 minutes of inactivity.

---

## 6. Troubleshooting and safety

| Symptom | Likely cause / fix |
|---|---|
| `OFF` works, `ON` does nothing | Build older than 4.6.4 used `0x5A` in RAM `0x58`; 4.6.4 writes `0x01` to RAM `0x21` |
| `tempset`/`power`/`fan` read `255` | Different register map; this build already uses `0x7D` / `0x7F` / `0x81` |
| No reply from the stove | TX/RX/Enable RX wiring, missing 10 kΩ pull-up on GPIO5, power supply, or DB-9 pinout |
| LittleFS assert on boot after flashing | Flash erase needed: `pio run -t erase`, then re-upload |
| Duplicate/stale HA entities | Check discovery prefix matches, wait for a reconnect; old configs are deleted on connect |
| Parameter write does not stick | Value out of range, or one of the four refused safety limits |

**Safety:** this is a mains-powered appliance. Do not open it while plugged in; keep the
optocoupler isolation; verify wiring with a multimeter; test commands while attending the
stove. Raw register writes can alter calibration, safety limits or combustion parameters and
are compiled out (`ALLOW_RAW_WRITES 0`). Never change PR10/PR14/PR15/PR41.

---

## 7. Reference index

- `README.md` — full manual: hardware, wiring, build, OTA, MQTT, protocol, safety, credits
- `docs/n100_eeprom_parameters.md` — decoded menu map, formulas, PR07/PR54/PR55 open points,
  room (`0x7D`) and "auto" (`0x8B`) setpoint notes
- `docs/other_micronova_boards.md` — alternate register maps, ESPHome configs, wiring checks
- `scans/scan_summary.md` — nine-dump evidence, confirmed values, candidate registers
- `scans/scan_union_annotated.csv` — all 512 addresses with values across the nine dumps
- `docs/micronova_stove_commands_mapping.xlsx` — register/command/state/PR maps plus the
  `Variables` sheet for site-specific settings
- `esphome/micronova_n100_c3.yaml` + `micronova_n100_c3_card.yaml` — ESPHome alternative for
  this ESP32-C3 / N100 project (same pins and registers)
