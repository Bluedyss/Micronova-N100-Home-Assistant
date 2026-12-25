# Micronova N100 — ESP32‑C3 bridge (firmware 4.6.4)

> **Start here:** [`DOCUMENTATION.md`](DOCUMENTATION.md) is the complete guide to how this
> package works, how to control the stove, the decoded registers/parameters, and the Home
> Assistant integration. This README is the detailed reference manual.
>
> Standard PlatformIO project in its own folder: `PlatformIO/` (`platformio.ini`, `src/`,
> `include/`, `data/`). Prebuilt binary: `PlatformIO/binaries/firmware-4.6.4-esp32-c3-usb.bin`.
> Decoded maps and scan evidence: `docs/` and `scans/`.

---

# Pellet Stove Control — ESP32‑C3 port

Smart control of a Micronova‑powered pellet stove over MQTT (Home Assistant,
openHAB, Node‑RED, …), ported to the **ESP32‑C3**.

This is a derivative of [fabrizioromanelli/Pellet-Stove-Control](https://github.com/fabrizioromanelli/Pellet-Stove-Control)
(GPL‑3.0). It keeps the upstream stove protocol and base MQTT topics, adapts the serial layer
and pin map to the C3, and adds substantial new functionality for this N100 board: the decoded
`PR01`–`PR55` menu controls, the corrected power‑on frame, the real room setpoint register,
the read‑only full register scan and the expanded Home Assistant discovery. See
[License and credits](#license-and-credits).

> **Status:** the firmware runs on a real ESP32‑C3 against a real Micronova
> N100 controller and is verified over web OTA. It builds with both PlatformIO environments
> (≈1.0 MB flash, ≈16 % RAM; Arduino core 2.0.17). **Controls are enabled** (`ALLOW_STOVE_COMMANDS
> 1`): target temperature, power level, remote ON/OFF and the editable menu parameters can be
> changed from Home Assistant. The fan setting is shown read-only because the stove ignores fan
> commands on this register map. The four safety limits (PR10, PR14, PR15, PR41) stay
> read-only, and raw register writes remain compiled out (`ALLOW_RAW_WRITES 0`). See
> [Writable controls](#writable-controls) and [Safety](#safety) below.

---

## Configuration variables (change for your board and network)

No board MAC, IP address, WiFi network, password or broker address is hardcoded in this package.
Every site‑specific value in this manual and in [`DOCUMENTATION.md`](DOCUMENTATION.md) is written
as a placeholder in `<...>`; fill in the values for your ESP32‑C3 board:

| Variable | Meaning | Where it is set |
|---|---|---|
| `<WIFI_SSID>` / `<WIFI_PASSWORD>` | WiFi network and password | `PelletStove-Setup` portal (stored in NVS) |
| `<MQTT_HOST>` / `<MQTT_PORT>` | MQTT broker IP or hostname and port (default `1883`) | portal / LittleFS `/mqtt_config.txt` lines 1–2 |
| `<MQTT_BASE_TOPIC>` (also `<base>` in topics) | topic prefix for this stove, no trailing `/` (e.g. `pelletstove`) | portal / line 3 |
| `<MQTT_USER>` / `<MQTT_PASSWORD>` | broker credentials, optional | portal / lines 4–5 |
| `<HA_PREFIX>` | Home Assistant discovery prefix, default `homeassistant` | portal / line 6 |
| `<BOARD_IP>` | IP assigned to the ESP32‑C3 by DHCP | router / DHCP reservation (web UI and OTA) |
| `<MAC_HEX>` / `<HA_DEVICE_ID>` | 12 hex digits of the board MAC; HA device id `pellet_stove_<MAC_HEX>` | computed by the firmware at boot |
| `<CLIENT_ID>` | stable MQTT client id `PS-<MAC_HEX>` | `reconnect()` in `PlatformIO/src/main.ino` |
| `<OTA_USER>` / `<OTA_PASSWORD>` | web OTA and ArduinoOTA login | `OTA_USER` / `OTA_PASSWORD` in `PlatformIO/src/main.ino` (defaults `admin` / `micronova` — change before exposing the board) |
| `<STOVE_TX_PIN>` / `<STOVE_RX_PIN>` / `<STOVE_ENABLE_RX_PIN>` | stove bus GPIOs | [`PlatformIO/include/board_config.h`](PlatformIO/include/board_config.h), defaults GPIO3 / GPIO4 / GPIO5 |
| `<FW_BIN>` | compiled firmware file | `PlatformIO/.pio/build/esp32-c3-usb/firmware.bin` or `PlatformIO/binaries/firmware-4.6.4-esp32-c3-usb.bin` |

---

## What it does

The board sits between a Micronova N100 (or compatible) controller and your WiFi/MQTT
broker. It polls the stove over its single‑wire serial port and exposes:

- stove state, ambient temperature, fumes temperature
- live exhaust fan speed and its requested setpoint (RAM `0x42` / `0x37`, raw × 10 rpm)
- target temperature and flame power as sensors and Home Assistant controls; fan setting as a
  read-only diagnostic sensor (fan commands do nothing on this stove)
- a remote ON/OFF switch (RAM `0x21` = `0x01` / `0x00`) and an error-reset button
- the confirmed `PR01`–`PR55` menu parameters, editable from Home Assistant except the four
  safety limits (`PR10`, `PR14`, `PR15`, `PR41`), which stay read-only
- a browser **register viewer** at `http://<ip>/scan` (`/scan.json`, `POST /scan/start`) that
  reads all 256 RAM and 256 EEPROM addresses with the two read opcodes only

The stove can be switched on/off and its settings changed from Home Assistant. Raw register
writes (`<base>/reg` with `W …`) are still compiled out; use the normal controls or
`<base>/param/set` instead.

Configuration (WiFi + MQTT) is done through the `PelletStove-Setup` captive portal at first
boot; no credentials are compiled into the sketch.

---

## What changed from the upstream firmware

| Area | Upstream (ESP8266 / ESP32) | This port (ESP32‑C3) |
|---|---|---|
| MCU | ESP8266 D1 mini, ESP32 DevKit | ESP32‑C3 (RISC‑V, 4 MB flash) |
| Stove serial | `SoftwareSerial` / `EspSoftwareSerial` | hardware **UART1** with GPIO‑matrix pin remap |
| Pins | D2/D3/D4 or GPIO25/32/33 | GPIO5 / GPIO4 / GPIO3 (see below) |
| TX/RX timing | bit‑banged `write()` blocks until the byte is out | `sendByte()` calls `flush()` after each byte, so the 1 ms inter‑byte gap is preserved and `ENABLE_RX` is asserted only after our request is fully transmitted |
| RX hygiene | receiver disabled between reads | same, plus the UART RX buffer is cleared just before listening and the RX pad has a pull‑up |
| C++ compatibility | relies on C++17 aggregate rules | `DiscoveryEntity` gets a small constructor so it also builds with the C++11 default of the older C3 toolchain |
| LittleFS | conditional ESP32/ESP8266 init | `LittleFS.begin(true)` (formats on first use) |
| MQTT client ID | random `ESPClient-XXXX` per connection | stable `PS-<MAC>` (see note below) |
| OTA | ArduinoOTA only (if enabled) | ArduinoOTA **plus** an authenticated browser page on port 80 (`http://<ip>/`) |
| Build | Arduino IDE only | Standard PlatformIO project in `PlatformIO/` (`platformio.ini`, `src/`, `include/`, `data/`, `partitions.csv`) |
| Register map / controls | upstream N100 addresses and keypad `ON` | decoded map for this board: room setpoint `0x7D` (0.5 °C), `A<temp>` on `0x8B`, RAM `0x21` = `0x01` power‑on, editable `PR01`–`PR55` via `param/set` |
| Diagnostics | live polling only | full read‑only 256+256 RAM/EEPROM scan (`/scan`, `<base>/scan`) and `<base>/reg` raw reads |

The stable MQTT client ID avoids a retained-status race: with a random ID, a reboot leaves the
old session behind and its delayed last will (`offline`) can arrive *after* the new session
published `online`, so Home Assistant shows the stove as unavailable. With a fixed ID the broker
takes over the old session (publishing its will) before accepting the new connection, and
`online` is always the final retained value.

The base protocol framing and the retained‑topic design follow upstream; the application logic
was substantially extended here with the N100 register map, editable parameter commands, the
corrected power‑on frame, the read‑only full register scan and the expanded Home Assistant
discovery described below. See [License and credits](#license-and-credits).

---

## Writable controls

Two compile-time switches at the top of
[`PlatformIO/src/main.ino`](PlatformIO/src/main.ino)
control what the board is allowed to send:

| Switch | Value here | Effect |
|---|---|---|
| `ALLOW_RAW_WRITES` | `0` | `<base>/reg` accepts only `R …`; every `W …` is dropped before it reaches the bus |
| `ALLOW_STOVE_COMMANDS` | `1` | `<base>/cmd` and `<base>/param/set` are accepted; the Home Assistant controls are published |

With `ALLOW_RAW_WRITES 0` the bus never sees a raw `W …` request. The only write opcodes the
firmware sends are the normal stove controls on `<base>/cmd` and the editable parameter writes on
`<base>/param/set`. The four safety limits (`PR10`, `PR14`, `PR15`, `PR41`) are refused in
firmware even if a publish to `<base>/param/set` targets them.

To make the build read-only again, set `ALLOW_STOVE_COMMANDS` to `0`, rebuild and flash. The
firmware then removes the control entities from Home Assistant and ignores every command.

---

## Hardware

The interface circuit is the same as upstream: three PC817 optocouplers, three 510 Ω
resistors, and an RJ11 / DB9 / 3‑pin terminal to the stove. The stove side stays isolated;
the ESP side is powered from the C3 board.

The full schematic is in [`docs/Schematics.png`](docs/Schematics.png), and the stove connector
pinout/wiring checks are in [`docs/other_micronova_boards.md`](docs/other_micronova_boards.md)
and the upstream README.

### ESP32‑C3 pin map

| ESP32‑C3 pin | Interface signal | Original D1 mini pad | Direction / notes |
|---|---|---|---|
| **GPIO3** | TX → stove | `D4` | output, drives the TX optocoupler |
| **GPIO4** | RX ← stove | `D3` | input, from the RX optocoupler |
| **GPIO5** | Enable RX | `D2` | output, **LOW = listen**, HIGH = receiver disabled |
| **3V3** | 3V3 | `3V3` | 3.3 V only — never feed 5 V here |
| **GND** | GND | `GND` | common ground on the ESP side |

The defaults are defined in
[`PlatformIO/include/board_config.h`](PlatformIO/include/board_config.h)
and can be overridden with `-DSTOVE_TX_PIN=…`, `-DSTOVE_RX_PIN=…`,
`-DSTOVE_ENABLE_RX_PIN=…`.

Why these pins:

- GPIO3/4/5 are available on every common C3 board (DevKitM‑1, SuperMini, XIAO, C3 Mini).
- None of them is a strapping pin (GPIO2/8/9), a flash pin (GPIO11–17), USB (GPIO18/19) or the
  UART0 console (GPIO20/21).

### Wiring to the original interface PCB

The PCB was designed for a Wemos D1 mini. **Do not plug a C3 board into the D1 mini socket** —
the footprints and pin functions are different. Use jumper wires and connect by signal name:

```
Interface PCB            ESP32-C3 board
-------------            --------------
3V3   ────────────────►  3V3
GND   ────────────────►  GND
D2    ────────────────►  GPIO5   (Enable RX)
D3    ────────────────►  GPIO4   (RX)
D4    ────────────────►  GPIO3   (TX)
```

The labels `D2`/`D3`/`D4` on the PCB are ESP8266 GPIO names; on the C3 they are ordinary
GPIOs chosen by this firmware.

### Pull‑up on Enable RX (recommended)

During reset the C3 pins are inputs. A **10 kΩ resistor from GPIO5 to 3V3** keeps the
receiver disabled (HIGH) until `setup()` takes over, so the stove bus is not loaded during
boot. This is recommended, not mandatory: if your interface board already pulls the Enable RX
line, check that the two do not fight. The firmware also enables the C3 internal pull‑up on
the RX pad, which keeps a disabled/floating receiver quiet.

TX and RX do not need external pull‑ups: with TX floating the optocoupler LED is off and the
stove line stays idle; the RX pad pull‑up is handled in software.

### Powering the board

Power the C3 over USB (recommended for bench work). If you power it from the stove side,
respect the upstream warnings:

- The interface is isolated; keep the ESP side and the stove side separate.
- **Never connect a voltage above 5 V to the 5 V terminal** of the interface board. Some
  Micronova boards (e.g. L023) put ~17 V on a DB9 pin: use a 5 V buck converter instead.
- Do not back‑feed the C3 3V3 pin from an external supply while USB is connected.

---

## Build and flash

### PlatformIO (recommended)

```bash
# from the PlatformIO/ directory
pio run -e esp32-c3                 # build for ESP32-C3-DevKitM-1
pio run -e esp32-c3 -t upload       # flash
pio device monitor -b 115200        # serial console
```

For a board with native USB (ESP32‑C3 SuperMini, XIAO ESP32C3, …):

```bash
pio run -e esp32-c3-usb -t upload
```

`esp32-c3-usb` is the same firmware with `ARDUINO_USB_CDC_ON_BOOT=1`, so `Serial` goes to the
C3 USB‑Serial/JTAG instead of UART0. The stove bus stays on UART1, so the USB console and the
stove do not conflict.

The PlatformIO build uses [`PlatformIO/partitions.csv`](PlatformIO/partitions.csv): 4 MB flash, two 1.9 MB OTA app
slots, a 128 KB LittleFS partition labelled `spiffs` and a 64 KB coredump partition. The
firmware is ≈950 KB, so both slots have plenty of headroom for OTA updates. The 192 KB data
area is the same as the Arduino IDE *Minimal SPIFFS (1.9 MB APP with OTA / 190 KB SPIFFS)*
scheme, split into LittleFS + coredump.

If you change the partition layout after the board has already been used, erase the flash once
before uploading:

```bash
pio run -e esp32-c3-usb -t erase   # full chip erase
pio run -e esp32-c3-usb -t upload
```

Otherwise the old LittleFS superblock can point at more blocks than the new partition owns and
the firmware aborts with `assert failed: lfs_fs_grow_ lfs.c:5165 (block_count >= lfs->block_count)`.
A full erase lets `LittleFS.begin(true)` create the filesystem at the new size.

### Arduino IDE

1. Install the **ESP32 Arduino core** (2.0.17 or 3.x) from the Boards Manager. 2.0.17 is what
   the PlatformIO environments were compiled against; the code is written to work with both.
2. Install these libraries from the Library Manager:
   - **WiFiManager** by tzapu (tested 2.0.17)
   - **PubSubClient** by Nick O'Leary (2.8)
3. Open
   [`PlatformIO/src/main.ino`](PlatformIO/src/main.ino).
4. Select your C3 board (e.g. *ESP32C3 Dev Module*) and a 4 MB flash size.
5. Pick a partition scheme with a LittleFS/SPIFFS partition and OTA:
   - **Minimal SPIFFS (1.9 MB APP with OTA / 190 KB SPIFFS)** is a good fit: the app is
     ≈950 KB, OTA is available, and 190 KB is plenty for the ~300‑byte config file.
   - *Default 4 MB with spiffs* also works but has no OTA.
6. For a native‑USB board, enable **USB CDC On Boot** in the board menu.
7. Upload at 921600 baud (or lower if the board is unstable).

Arduino IDE does not read `partitions.csv`; the selected built‑in scheme is used instead. That
is fine as long as it contains a partition labelled `spiffs` (LittleFS uses that label).

---

## First boot and configuration portal

1. Power the board. It starts the open access point **`PelletStove-Setup`**.
2. Connect from a phone/PC and open `192.168.4.1` (the captive portal usually opens by itself).
3. Set:
   - WiFi network and password
   - **MQTT server** (IP or hostname)
   - **MQTT port** (default `1883`)
   - **MQTT base topic** (e.g. `stove`, no trailing `/`)
   - MQTT user/password (optional)
   - Home Assistant discovery prefix (empty = `homeassistant`)
4. Submit. The board saves the MQTT settings in `/mqtt_config.txt` on LittleFS and the WiFi
   credentials in the ESP32 NVS.

The portal restarts the board after 3 minutes of inactivity and retries the saved network, so
after a power cut it reconnects on its own.

To reopen the portal later, erase the WiFi credentials (Arduino IDE: *Tools → Erase Flash →
Sketch + WiFi Settings*; PlatformIO: `pio run -t erase`) and reboot. Erasing all flash also
removes the saved MQTT settings.

---

## OTA updates

There are two ways to update without a USB cable.

### Browser (recommended)

Open `http://<BOARD_IP>/`, log in with **`<OTA_USER>`** / **`<OTA_PASSWORD>`** (defaults
`admin` / `micronova` in `PlatformIO/src/main.ino` — change them before exposing the board),
choose `<FW_BIN>`, and click **Upload & reboot**. The board writes the inactive OTA slot and
restarts into the new image. The page is served by the built-in `WebServer`; uploads are
authenticated before any data is written to flash.

The same page links to `http://<BOARD_IP>/scan`, a read-only register viewer (see
[Read-only register dump](#read-only-register-dump-diagnostics)). It is served from the same
web server and uses the same login.

### ArduinoOTA

Once connected, ArduinoOTA is available on port **3232** (ESP32 default). The OTA host name is
`<MQTT_BASE_TOPIC>` with `/` replaced by `_`; the password is `<OTA_PASSWORD>` (change
`OTA_PASSWORD` in `PlatformIO/src/main.ino`). In the Arduino IDE the board appears as a network
port after a few seconds.

> The first install of the web-OTA firmware still needs USB (or ArduinoOTA from an earlier
> build). After that, either method works. Flashing a new sketch with the USB cable never
> touches LittleFS, so the MQTT settings and WiFi credentials stay intact.

---

## MQTT

All topics are below `<MQTT_BASE_TOPIC>` (written `<base>` in the table; replace it with your
own base topic, e.g. `pelletstove`).

| Topic | Direction | Retained | Content |
|---|---|---|---|
| `<base>/cmd` | to stove | – | stove commands: `ON`, `OFF`, `P0`–`P5`, `F0`–`F5`, `T<temp>`, `A<temp>`, `E` |
| `<base>/param/set` | to stove | – | editable parameter write, `prNN=<menu value>` (for example `pr45=20`) |
| `<base>/state` | from stove | yes | stove state text |
| `<base>/onoff` | from stove | yes | `ON` / `OFF` |
| `<base>/ambtemp` | from stove | yes | ambient temperature, 0.5 °C steps |
| `<base>/tempset` | from stove | yes | room target temperature, 0.5 °C steps (°C) |
| `<base>/tempsetauto` | from stove | yes | secondary "auto" target temperature, whole °C (candidate meaning) |
| `<base>/fumetemp` | from stove | yes | fumes temperature (°C) |
| `<base>/exhaustrpm` | from stove | yes | live exhaust fan speed, rpm (RAM `0x42` × 10) |
| `<base>/exhaustset` | from stove | yes | requested exhaust fan speed, rpm (RAM `0x37` × 10) |
| `<base>/power` | from stove | yes | flame power 0–5 |
| `<base>/fan` | from stove | yes | fan speed 0–5 (0 = auto) |
| `<base>/param/prNN` | from stove | yes | decoded menu parameter, e.g. `pr10` = `100` |
| `<base>/connection` | from board | no | `Connected` after every successful poll |
| `<base>/status` | from board | yes | `online` / `offline` (last will) |
| `<base>/reg` | to stove | – | raw register read; writes require `ALLOW_RAW_WRITES 1` |
| `<base>/reg/result` | from board | no | result of the last raw request |
| `<base>/reg/<ram\|eeprom>/<addr>` | from board | yes | value read by a raw request |
| `<base>/scan` | to board | – | publish `1` to start a read-only full RAM/EEPROM dump |
| `<base>/scan/...` | from board | no | per-address dump results and `status` (`running` / `done`) |

Command mapping:

| Command | Effect | Written to |
|---|---|---|
| `ON` | power on | RAM `0x21` = `0x01` |
| `OFF` | power off | RAM `0x21` = `0x00` |
| `Px` | flame power `x` = 0–5 | EEPROM `0x7F` |
| `Fx` | **ignored** (fan control has no effect on this stove) | – |
| `T<temp>` | room target temperature 5–40 °C, stored in 0.5 °C steps (`T27.5` is valid) | EEPROM `0x7D` (raw = °C × 2) |
| `A<temp>` | secondary "auto" target temperature 5–40 °C, whole degrees | EEPROM `0x8B` |
| `E` | reset error (same frame as `OFF`) | RAM `0x21` |

`Px`, `T<temp>` and `A<temp>` are **EEPROM writes** on the stove (≈10 000 cycles). Do not
drive them from frequent automations.

`T` (the room thermostat setpoint) is the one used by the thermostat card and the **Target
temperature** entity. `A` is a separate, whole-degree setpoint; its exact meaning on this
stove is not proven, so it is labelled **Target temp auto?**.

### Actually used MQTT setup and how-to

The firmware (`PlatformIO/src/main.ino`) connects with:

- client id **`<CLIENT_ID>` = `PS-<MAC_HEX>`** (fixed, so a reconnect never leaves a stale
  `offline` last will behind);
- credentials `<MQTT_USER>` / `<MQTT_PASSWORD>` only when a user is set in the portal;
- last will **`<base>/status` = `offline`** (retained), publishing `online` after connecting;
- subscriptions `<base>/cmd`, `<base>/param/set`, `<base>/reg`, `<base>/scan`,
  `<HA_PREFIX>/status` and `homeassistant/status`;
- retained discovery under `<HA_PREFIX>/<component>/<HA_DEVICE_ID>/<object>/config` with
  availability topic `<base>/status` and `sw_version` `4.6.4`;
- 5 s polling (2 s for 30 polls after a command).

Settings are stored in LittleFS `/mqtt_config.txt` in six lines: `<MQTT_HOST>`, `<MQTT_PORT>`,
`<MQTT_BASE_TOPIC>`, `<MQTT_USER>`, `<MQTT_PASSWORD>`, `<HA_PREFIX>` (template in
[`PlatformIO/data/mqtt_config.example.txt`](PlatformIO/data/mqtt_config.example.txt)).

Quick command-line how-to (replace the variables; omit `-u`/`-P` for an anonymous broker):

```sh
# Watch all values of the stove
mosquitto_sub -h <MQTT_HOST> -p <MQTT_PORT> -u <MQTT_USER> -P '<MQTT_PASSWORD>' \
  -t '<base>/#' -v

# Start, set 27.5 °C, then stop
mosquitto_pub -h <MQTT_HOST> -p <MQTT_PORT> -u <MQTT_USER> -P '<MQTT_PASSWORD>' \
  -t <base>/cmd -m 'ON'
mosquitto_pub -h <MQTT_HOST> -p <MQTT_PORT> -u <MQTT_USER> -P '<MQTT_PASSWORD>' \
  -t <base>/cmd -m 'T27.5'
mosquitto_pub -h <MQTT_HOST> -p <MQTT_PORT> -u <MQTT_USER> -P '<MQTT_PASSWORD>' \
  -t <base>/cmd -m 'OFF'

# Read a register or trigger the read-only full scan
mosquitto_pub -h <MQTT_HOST> -p <MQTT_PORT> -u <MQTT_USER> -P '<MQTT_PASSWORD>' \
  -t <base>/reg -m 'R eeprom 7D'
mosquitto_pub -h <MQTT_HOST> -p <MQTT_PORT> -u <MQTT_USER> -P '<MQTT_PASSWORD>' \
  -t <base>/scan -m '1'
```

In Home Assistant you can also call `mqtt.publish` with `topic: <base>/cmd` and
`payload: "T27.5"`, but the discovered entities in the next section are usually easier.
See [`DOCUMENTATION.md`](DOCUMENTATION.md) §2.5 for connection details and more examples.

### Editable parameters

Every confirmed menu parameter can be written on `<base>/param/set` with
`prNN=<value in menu units>`, for example:

```sh
mosquitto_pub -h <MQTT_HOST> -p <MQTT_PORT> -u <MQTT_USER> -P '<MQTT_PASSWORD>' \
  -t <base>/param/set -m 'pr45=20'
```

The firmware converts the value back to the stored byte (inverse of the scaling documented in
[`docs/n100_eeprom_parameters.md`](docs/n100_eeprom_parameters.md)), checks it against the
parameter's range, queues an `EEPROM_WRITE`, then reads the byte back and republishes
`<base>/param/prNN`. `prNN` values are final menu values, not raw bytes: `pr10=100` is 100 °C,
`pr08=2800` is 2800 rpm.

`PR10` (shutdown temperature), `PR14` (maximum temperature), `PR15` (fan temperature) and `PR41`
(flame detection timeout) are **refused**: they remain read-only diagnostic sensors. This mirrors
the Home Assistant entities, where those four are sensors and all other `PRnn` values are number
controls.

Stove states (`state` topic): `Off`, `Start-up`, `Pellet loading`, `Ignition`,
`Running`, `Brazier cleaning`, `Final cleaning`, `Standby`, `Out of pellets`,
`Ignition failure`, `Alarm`.

### Read-only register dump (diagnostics)

There are two ways to trigger the dump:

- **Browser:** open `http://<BOARD_IP>/scan`, log in, click **Start read-only scan**. The page
  auto-refreshes, shows both maps with per-pass and merged counts, and ends with a decoded
  `PR01`–`PR55` parameter table (address and scaling from
  [`docs/n100_eeprom_parameters.md`](docs/n100_eeprom_parameters.md)). **Download JSON** (`/scan.json`)
  returns the same data as `{"running":…,"age":…,"ramCount":…,"eepCount":…,"ramPass":…,`
  `"eepPass":…,"ram":[256],"eeprom":[256]}` where `-1` means "not seen yet".
  `POST /scan/start` starts a pass and `POST /scan/clear` resets the map.
- **MQTT:** publish `1` to `<base>/scan`.

The firmware reads every RAM (`0x00`) and EEPROM (`0x20`) address from `0x00` to `0xFF`. It only
sends read opcodes, so **no stove value is changed**. A miss is retried twice before the address
is skipped; a full pass takes about 2–3 minutes and pauses normal polling while the MQTT
connection stays alive. Values are merged into the map kept since boot (a timeout keeps the
earlier value), so two passes normally fill all 256 + 256 addresses.

MQTT results: each reply under `<base>/scan/ram/<hex>` / `<base>/scan/eeprom/<hex>`, then
`<base>/scan/<ram|eeprom>/count` and `<base>/scan/status` (`running` / `done`).

The results of nine dumps on this stove, including the confirmed register map and the remaining
unlabelled candidates, are in [`scans/scan_summary.md`](scans/scan_summary.md). The decoded EEPROM
parameter map (`PR01`–`PR55`, address `PR − 1`) is in
[`docs/n100_eeprom_parameters.md`](docs/n100_eeprom_parameters.md); machine-readable values are
in [`scans/scan_union_annotated.csv`](scans/scan_union_annotated.csv).

The full protocol and register map are in
[`docs/micronova_stove_commands_mapping.xlsx`](docs/micronova_stove_commands_mapping.xlsx)
and [`docs/other_micronova_boards.md`](docs/other_micronova_boards.md).

### Raw register access (read-only in this build)

Publish to `<base>/reg`. **Addresses are hexadecimal; values are decimal unless prefixed `0x`.**
One request is executed at a time; normal polling pauses for it and refreshes afterwards.
With `ALLOW_RAW_WRITES 0` every `W …` request is silently dropped and the bus only ever sees a
read.

| Payload | Effect in this build |
|---|---|
| `R ram 21` | read RAM `0x21` |
| `R eeprom 8B` | read EEPROM `0x8B` |
| `W ram 21 0` | **ignored** (needs `ALLOW_RAW_WRITES 1`) |
| `W ram 58 90` | **ignored** (needs `ALLOW_RAW_WRITES 1`) |
| `W eeprom 7F 3` | **ignored** (needs `ALLOW_RAW_WRITES 1`) |
| `W eeprom 8B 23` | **ignored** (needs `ALLOW_RAW_WRITES 1`) |
| `W eeprom 81 0x02` | **ignored** (needs `ALLOW_RAW_WRITES 1`) |

Every read is repeated until two replies agree, then published retained as
`<base>/reg/<ram|eeprom>/<addr>` and non-retained as `<base>/reg/result`. With writes enabled a
request is also read back and published the same way (for example `W eeprom 0x8B -> 23`).

Examples with `mosquitto_pub`:

```sh
mosquitto_pub -h <MQTT_HOST> -p <MQTT_PORT> -u <MQTT_USER> -P '<MQTT_PASSWORD>' \
  -t <base>/reg -m 'R ram 21'
mosquitto_pub -h <MQTT_HOST> -p <MQTT_PORT> -u <MQTT_USER> -P '<MQTT_PASSWORD>' \
  -t <base>/reg -m 'R eeprom 8B'
```

> **Safety:** raw writes can change calibration, safety limits or combustion parameters, and a
> wrong address can make the stove behave unpredictably. Only write registers you have mapped;
> prefer the normal `cmd` / Home Assistant controls. EEPROM writes have a limited lifetime
> (≈10 000 cycles), so never put raw `W eeprom …` in a loop or a frequent automation.
> This build ships with `ALLOW_RAW_WRITES 0`, so every raw `W …` request is a no-op; the normal
> `<base>/cmd` and `<base>/param/set` controls are enabled instead.

### Home Assistant

The firmware publishes MQTT discovery configs at every broker connection and whenever Home
Assistant comes back online. The stove appears automatically as a **Pellet Stove** device. The
entities are:

| Entity | Type | Topic |
|---|---|---|
| Thermostat | climate | `~/state`, `~/onoff`, `~/tempset`, `~/ambtemp`, `~/power`, `~/cmd` |
| Target temperature | number (slider, 5–40 °C, 0.5 °C step) | `~/tempset` ← `~/cmd` (`T<temp>`) |
| Target temp auto? | number (slider, 5–40 °C, 1 °C step) | `~/tempsetauto` ← `~/cmd` (`A<temp>`) |
| Power (remote ON/OFF) | switch | `~/onoff` ← `~/cmd` (`ON` / `OFF`) |
| Power level | select | `~/power` ← `~/cmd` (`Px`) |
| Fan level | sensor (diagnostic) | `~/fan` (read-only; `Fx` is ignored) |
| Error reset | button | `~/cmd` (`E`) |
| State | sensor (enum) | `~/state` |
| Ambient temperature | sensor | `~/ambtemp` |
| Fumes temperature | sensor | `~/fumetemp` |
| Exhaust fan speed | sensor | `~/exhaustrpm` |
| Exhaust fan setpoint | sensor (diagnostic) | `~/exhaustset` |
| Connection | binary_sensor (diagnostic) | `~/status` |
| `PR01` … `PR55` configuration | 30 number controls + 4 diagnostic sensors | `~/param/prNN` ← `~/param/set` |

The `PRnn` entities are the confirmed EEPROM menu parameters (`M8-1` … `M8-4`), already decoded
to their menu units: temperatures in °C, exhaust RPM, room fan units, pellet feed and delays.
They are published retained on `<base>/param/prNN` (for example `pelletstove/param/pr10` = `100`).
The four safety limits stay `entity_category: diagnostic` sensors; the other parameters are
number controls with the correct min/max/step for their unit. The firmware reads one parameter
per poll in round-robin order, so a full refresh takes about three minutes; running a scan
(`/scan` or `<base>/scan`) refreshes all of them at once. Address and scaling details:
[`docs/n100_eeprom_parameters.md`](docs/n100_eeprom_parameters.md).

The former read-only sensor fallbacks (`target_temperature_setting`, `power_setting`) are deleted
on every connection when commands are enabled, and the old `fan_speed` select is replaced by the
read-only diagnostic sensor, so Home Assistant does not keep duplicate entities. Keep the
discovery prefix in the portal and in Home Assistant
(*Settings → Devices & services → MQTT → Configure*) identical.

---

## Protocol for Micronova controller interface

The serial line runs at **1200 baud, 8 data bits, no parity, 2 stop bits** (8N2):

- **read**: board sends `[opcode, address]`, stove replies `[checksum, value]`
- **write**: board sends `[opcode, address, value, checksum]`
- **opcodes**: `0x00` RAM read, `0x80` RAM write, `0x20` EEPROM read, `0xA0` EEPROM write
- **checksum** = `opcode + address + value` (mod 256)

Replies whose checksum does not match the requested register are discarded.

Registers polled by this firmware (map verified on this stove by a read-only scan; the N100
addresses are shown for comparison). Polling runs every **5 s** (every 2 s right after a command)
so the values are near real-time; each poll only reads, it never writes.

| Value | Area | Read address | Write address | Format |
|---|---|---|---|---|
| Stove state | RAM | `0x21` | `0x21` | index into the state table |
| Ambient temperature | RAM | `0x01` | – | °C × 2 |
| Fumes temperature | RAM | `0x5A` (N100: `0x3E`) | – | °C |
| Exhaust fan speed (live) | RAM | `0x42` | – | rpm × 10 (candidate, matches menu) |
| Exhaust fan setpoint | RAM | `0x37` | – | rpm × 10 (candidate, matches menu) |
| Target temperature (room) | EEPROM | `0x7D` | `0x7D` | °C × 2 (0.5 °C steps) |
| "Auto" target temperature | EEPROM | `0x8B` | `0x8B` | °C (whole degrees; meaning unproven) |
| Flame power | EEPROM | `0x7F` (N100: `0x89`) | `0x7F` | 0–5 |
| Fan speed | EEPROM | `0x81` (N100: `0x8A`) | – (not written) | 0–5 (0 = auto), display only |

Other boards, different maps, wiring checks and how to map new registers:
[`docs/other_micronova_boards.md`](docs/other_micronova_boards.md) and
[`docs/micronova_stove_commands_mapping.xlsx`](docs/micronova_stove_commands_mapping.xlsx).

---

## Serial implementation notes (the actual port)

The upstream ESP8266/ESP32 build bit‑bangs the 1200 baud 8N2 bus with a software serial. On
the C3 this port uses **hardware UART1**:

```cpp
HardwareSerial StoveSerial(1);
StoveSerial.begin(1200, SERIAL_8N2, RX_PIN, TX_PIN);
```

Hardware UART changes two timing assumptions, both handled in the code:

1. **`write()` only buffers the byte.** With a bit‑banged port, `write()` returns after the
   byte is on the wire, so the upstream code could assert `ENABLE_RX` immediately after
   sending the address. A hardware UART would still be transmitting. `sendByte()` now does
   `write(); flush(); delay(BYTE_GAP_MS);` so every byte is fully out before the next one and
   before the receiver is enabled. This also reproduces the original 1 ms inter‑byte gap.
2. **The receiver is always clocking the RX pad.** While `ENABLE_RX` is HIGH the optocoupler
   output floats, so the UART can queue noise. The buffer is cleared immediately before
   `ENABLE_RX` goes LOW, and the RX pad has a pull‑up. The 80 ms reply delay and the 200 ms
   timeout are unchanged.

Checksum validation, the command queue, the retained topics and HA discovery are the upstream
logic. The poll schedule is shortened to 5 s (2 s for 30 polls after a command) for near
real-time readings, and the read addresses for this stove's different map are used.

---

## Troubleshooting

| Symptom | Likely cause |
|---|---|
| No reply from the stove | TX/RX/Enable RX not wired by signal name; missing 10 kΩ pull‑up on GPIO5; interface not powered; wrong stove connector pinout |
| `tempset`/`power`/`fan` read `255` | the controller uses a different register map; this build already remaps them to EEPROM `0x7D` / `0x7F` / `0x81` |
| `OFF` works, `ON` does nothing | this build sends `0x01` to RAM `0x21` (since 4.6.4). If your board instead needs the virtual power button, set `ON_VIA_KEYPAD 1` (RAM `0x58` = `0x5A`) |
| Config portal does not appear | saved WiFi is reachable; erase WiFi settings to force the portal |
| `LittleFS not available` | partition scheme without a `spiffs` partition; select one in Arduino IDE or use `partitions.csv` in PlatformIO |
| OTA port not visible | different network/VLAN, mDNS blocked, or OTA password changed |
| Board resets when the stove is connected | power/isolation problem — check the stove‑side supply and grounding |
| Board boot‑loops right after flashing | flash‑mode mismatch on some C3 modules: use `board_build.flash_mode = dio` (PlatformIO) or select *Flash Mode: DIO* (Arduino IDE) |
| `assert failed: lfs_fs_grow_ ... (block_count >= lfs->block_count)` | the flashed LittleFS is larger than the new partition; run `pio run -t erase` once, then re‑upload |

The upstream docs have a longer troubleshooting section and register‑mapping guide:
[`docs/other_micronova_boards.md`](docs/other_micronova_boards.md).

### ESPHome alternative

The upstream project also documents an ESPHome configuration for the same interface board.
It can target a C3 with the same pins:

```yaml
uart:
  id: micronova_uart
  tx_pin: GPIO3
  rx_pin: GPIO4
  baud_rate: 1200
  data_bits: 8
  stop_bits: 2
  parity: NONE

micronova:
  uart_id: micronova_uart
  enable_rx_pin: GPIO5
```

A ready-to-use ESPHome configuration for **this** ESP32-C3 / N100 project — with the same
register map (`0x7D` 0.5 °C room setpoint, RAM `0x21` power-on, `0x7F` flame power, `0x42`
exhaust rpm) and the C3 pins — is in [`esphome/micronova_n100_c3.yaml`](esphome/micronova_n100_c3.yaml),
with the matching dashboard card in
[`esphome/micronova_n100_c3_card.yaml`](esphome/micronova_n100_c3_card.yaml).
The older [`esphome/micronova_i023.yaml`](esphome/micronova_i023.yaml) example for the hydro
I023_6 board on a D1 mini is kept for reference; it uses different pins and registers.

---

## Safety

- A pellet stove is a mains‑powered appliance. Do not open it or touch the controller while
  it is plugged in.
- Keep the optocoupler isolation. Never connect the stove side directly to the C3.
- Verify the stove serial connector with a multimeter before wiring (see upstream README).
- **Writes are enabled for the normal controls.** `ALLOW_STOVE_COMMANDS 1` lets Home Assistant
  switch the stove on/off, change target temperature and power, and edit all menu parameters
  except `PR10`, `PR14`, `PR15` and `PR41`, which the firmware refuses. Fan commands (`Fx`) are
  ignored because the stove does not act on them; the fan value stays a read-only sensor. Raw
  `W …` requests on `<base>/reg` remain disabled (`ALLOW_RAW_WRITES 0`).
- Test commands on the bench or while attending the stove first, and keep the stove's own
  safety devices and sensors in place. Do not rely on this bridge as a safety interlock.
- Do not drive power/fan/temperature/parameters from frequent automations: those are EEPROM
  writes with a limited lifetime (≈10 000 cycles).
- This port is provided as‑is, without warranty. You are responsible for your stove.

---

## License and credits

GPL‑3.0, same as the upstream project. See [`LICENSE`](LICENSE).

Original project and protocol reverse engineering:
[fabrizioromanelli/Pellet-Stove-Control](https://github.com/fabrizioromanelli/Pellet-Stove-Control),
Copyright (C) Fabrizio Romanelli — base MQTT bridge, stove serial protocol, WiFiManager portal,
ArduinoOTA and the original Home Assistant discovery design. Thanks to the upstream author and
contributors.

This build is a **derivative work**: it began as the ESP32‑C3 port and then added substantial
new functionality developed for this Micronova N100 board — the decoded `PR01`–`PR55` menu
map with editable `<base>/param/set` validation and four read‑only safety limits, the room
setpoint on EEPROM `0x7D` (0.5 °C) plus the separate `A<temp>` / `tempsetauto` on `0x8B`,
the corrected RAM `0x21` power‑on frame, the read‑only full RAM/EEPROM scan (`/scan`,
`<base>/scan`) and raw register reads, near real‑time 5 s/2 s polling, exhaust fan speed
sensors, English state names, and the expanded Home Assistant discovery with obsolete‑config
cleanup. The register analyses, evidence and documentation in `docs/` and `scans/` were
produced for this build.
