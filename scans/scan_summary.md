# Read-only register dump — 2026-12-04

Board: ESP32‑C3 `<MAC_HEX>`, firmware **4.6.0** at the time of these dumps (controls enabled; the scan itself is read-only)
Stove: Micronova controller with an N100-style protocol, but a **different register map** from
the upstream Palazzetti map (see below).

Method: the firmware `<base>/scan` diagnostic (web page `/scan`, or payload `1` on the MQTT
topic `<base>/scan`) reads RAM (opcode `0x00`) and EEPROM (opcode `0x20`), addresses
`0x00`–`0xFF`. **No write opcode (`0x80` / `0xA0`) and no stove command was ever sent.** A
missed address is retried twice; normal polling pauses for the duration while MQTT stays alive.

## Dumps taken

| Dump | Source | RAM replies | EEPROM replies |
|---|---|---|---|
| `scan_results.txt` | MQTT | 185 / 256 | 197 / 256 |
| `scan_results_off.txt` | MQTT | 185 / 256 | 188 / 256 |
| `scan_results_3.txt` | MQTT | 189 / 256 | 193 / 256 |
| `scan_web_4.json` | web | 193 / 256 | 211 / 256 |
| `scan_web_5.json` | web | 198 / 256 | 200 / 256 |
| `scan_web_6.json` | web | 200 / 256 | 196 / 256 |
| `scan_web_7.json` | web | 253 / 256 | 252 / 256 |
| `scan_web_8.json` | web | 256 / 256 | 256 / 256 |
| `scan_web_9.json` | web | 256 / 256 | 256 / 256 |

The last three dumps were taken with the two-retry scan; dump 8 answered **every address**.
Dump 9 was taken after the 4.4.x firmware update that added the decoded parameter view. Raw
files are in this folder; merged data is in [`scan_union_values.txt`](scan_union_values.txt)
and [`scan_union_table.csv`](scan_union_table.csv).

## Coverage: the whole register space answered

The union of all nine dumps answers **RAM 256/256** and **EEPROM 256/256** at least once. No
address is permanently silent; individual passes are noisy, so the merged file is the reliable
view. `scan_union_values.txt` lists each address with its value in all nine dumps (`-` = timed
out in that pass); `scan_union_table.csv` adds min/max, answer count and a `static` flag.
`scan_union_annotated.csv` adds the decoded `PRnn` parameter names for the known addresses.

## Confirmed and strongly supported values

| Function | Register | Values across the 9 dumps | Evidence |
|---|---|---|---|
| Stove state | RAM `0x21` | `4 / – / 4 / 6 / – / 2 / 3 / 3 / 4` | matches the `state` topic code table: 0 off, 2 pellet loading, 3 ignition, 4 running, 6 brazier cleaning |
| Ambient temperature | RAM `0x01` | `45 / 46 / 47 / 43 / – / 42 / 42 / 43 / 51` | value / 2 = 21–25.5 °C, follows the room and the `ambtemp` topic |
| Flue gas temperature | RAM `0x5A` | `206 / 185 / 154 / 43 / – / 38 / 118 / 150 / 215` | plausible flue range, follows the burn and the `fumetemp` topic |
| Exhaust fan speed (live) | RAM `0x42` | `116 / 139 / 140 / 252 / 163 / – / 175 / 115 / 103` | raw × 10 = 1030–2520 rpm; matches the extractor speed shown by the stove status menu |
| Exhaust fan setpoint | RAM `0x37` | `117 / – / – / – / 163 / 167 / 177 / 151 / 109` | raw × 10; follows `0x42` closely (e.g. 870 rpm live vs 880 rpm requested) |
| Secondary temperature setting | EEPROM `0x8B` | `23 / 23 / 23 / 16 / – / 16 / 16 / 16 / 16` | stable whole-degree value, independent of the room setpoint in `0x7D`; exposed as `tempsetauto` (candidate "auto"), meaning unproven |
| Power level (live) | EEPROM `0x7F` | `5 / – / 5 / 5 / 5 / 5 / 5 / 5 / 1` | 0–5 range, matches `power`; changed during operation, so it is the current level, not a fixed setpoint |
| Fan level (live) | EEPROM `0x81` | `1 / 1 / – / 1 / 1 / 1 / 1 / 1 / 1` | 0–5 range, matches `fan`; the L023 address |

The firmware therefore reads `fumetemp` from RAM `0x5A`, `power` from EEPROM `0x7F`,
`fan` from EEPROM `0x81` and, since 4.6.3, the room `tempset` from EEPROM `0x7D` in 0.5 °C
steps. EEPROM `0x8B` is a separate whole-degree setting exposed as `tempsetauto`. Dump 9 caught
`0x7F` at `1` while the stove was running, which confirms it follows the flame modulation rather
than a stored menu setting.

## Registers the upstream N100 map uses that this board does not

| Function | Upstream register | Values seen | Meaning |
|---|---|---|---|
| Power setting | EEPROM `0x89` | `255` in all 9 dumps | **not used on this board** |
| Fan speed | EEPROM `0x8A` | `255`, then `5` in recent dumps | not the fan setting (fan is `0x81`); a limit/parameter |
| Flue gas temperature | RAM `0x3E` | `9 / 9 / 9 / 0 / 0 / 0 / 0 / 9` | **not the flue temperature** |

`255` on `0x89` is the documented signature of a different EEPROM map (see
[`../docs/other_micronova_boards.md`](../docs/other_micronova_boards.md), section *Micronova N100 with
a different register map*).

## Confirmed EEPROM configuration map

The official Micronova configuration menu (`M8-1` … `M8-4`) was cross-referenced with these
dumps. For these blocks the EEPROM address is exactly `PR number − 1`, and every menu value
matches after applying a simple scale. **No setting was changed to prove this** — the values
already stored in the stove match the menu data.

Full table and formulas: [`../docs/n100_eeprom_parameters.md`](../docs/n100_eeprom_parameters.md).

| Block | EEPROM addresses | Parameters |
|---|---|---|
| `M8-1 Factory settings` | `0x00`–`0x14` | PR01–PR21 |
| `M8-2 Various adjustments` | `0x25`–`0x2F` | PR38–PR48 |
| `M8-3 Pellet type` | `0x35` | PR54 |
| `M8-4 Chimney type` | `0x36` | PR55 |

Selected decoded values from the current dumps:

| PR | Parameter | Address | Raw → menu value |
|---|---|---|---|
| PR01 | Ignition timeout | `0x00` | 15 → 15 s |
| PR02 | Start-up time | `0x01` | 5 → 5 s |
| PR03 | Cleaning interval | `0x02` | 45 → 45 min |
| PR04 | Ignition pellet feed | `0x03` | 20 → 2.0 |
| PR05 | Start-up pellet feed | `0x04` | 15 → 1.5 |
| PR06 | Pellet feed P1 | `0x05` | 9 → 0.9 |
| PR07 | Pellet feed P5 | `0x06` | 15 → 1.5 (list says 0.5) |
| PR08 | Exhaust RPM cleaning | `0x07` | 255 → 2800 rpm |
| PR09 | Pellet feed cleaning | `0x08` | 8 → 0.8 |
| PR10 | Shutdown temperature | `0x09` | 70 → 100 °C |
| PR11 | Alarm delay | `0x0A` | 60 → 6.0 min |
| PR12 | Cleaning duration | `0x0B` | 30 → 30 s |
| PR13 | Minimum temperature | `0x0C` | 20 → 50 °C |
| PR14 | Maximum temperature | `0x0D` | 200 → 230 °C |
| PR15 | Fan temperature | `0x0E` | 40 → 70 °C |
| PR16 | Exhaust RPM ignition | `0x0F` | 131 → 1560 rpm |
| PR17 | Exhaust RPM start-up | `0x10` | 170 → 1950 rpm |
| PR18 | Exhaust RPM P1 | `0x11` | 85 → 1100 rpm |
| PR19 | Exhaust RPM P5 | `0x12` | 135 → 1600 rpm |
| PR20 | Room fan P1 | `0x13` | 24 → 180 U |
| PR21 | Room fan P5 | `0x14` | 33 → 225 U |
| PR38 | Re-ignition delay | `0x25` | 5 → 5 s |
| PR39 | Exhaust fan shutdown | `0x26` | 16 → 16 |
| PR40 | Pre-loading time | `0x27` | 49 → 49 s |
| PR41 | Flame detection timeout | `0x28` | 140 → 140 s |
| PR42 | Exhaust RPM pre-loading | `0x29` | 160 → 1850 rpm |
| PR43 | Temperature differential | `0x2A` | 2 → 1.0 °C |
| PR44 | Automatic mode delay | `0x2B` | 9 → 0.9 min |
| PR45 | Power change time | `0x2C` | 20 → 20 s |
| PR46 | Remote control | `0x2D` | 0 → off |
| PR47 | Keyboard lock | `0x2E` | 0 → off |
| PR48 | Power failure recovery | `0x2F` | 20 → 20 s |
| PR54 | Pellet correction | `0x35` | 13 → 4 |
| PR55 | Exhaust fan correction | `0x36` | 10 → 1 |

Scaling rules:

| Group | Decode |
|---|---|
| Times, counts, switches | `raw` |
| Pellet feed and delays | `raw / 10` |
| Temperatures | `raw + 30 °C` |
| Exhaust RPM | `(raw + 25) × 10` |
| Room fan units | `(raw + 12) × 5` |
| Temperature differential | `raw / 2` |
| Corrections PR54/55 | `raw − 9` |

Two values to verify on the panel:

- **PR07** reads 15, i.e. 1.5 with the ×0.1 rule, while the supplied list says 0.5. The value
  also changed from 7 (0.7) to 15 (1.5) between the early and later dumps, so it may be an
  adaptive value or the list was sampled earlier.
- **PR54/55** use a +9 bias: `13 → 4`, `10 → 1`. The arithmetic is exact, but the range
  (`−9 … +9`?) is not proven.

All 34 decoded parameters are exposed in Home Assistant on the **Pellet Stove** device. On
firmware 4.6.0 the 30 parameters that are not safety limits are editable number entities; `PR10`,
`PR14`, `PR15` and `PR41` remain read-only diagnostic sensors. All values are published retained
on `<base>/param/prNN`, refresh one per poll in round-robin order, and are refreshed all at once
after a scan. Writes go through `<base>/param/set` as `prNN=<menu value>`; the firmware converts
back to the stored byte, validates the range, writes EEPROM and reads the value back. A test write
of PR45 (`20 → 21 → 20`) confirmed the round trip on the real stove. PR46 (`Remote control`,
`0x2D`) is editable too, but its effect on the stove is not yet proven.

## Stable blocks without a menu label

These are candidates, except EEPROM `0x7D`, whose room-setpoint role is confirmed by a write
test (see the next subsection):

| Register(s) | Value(s) | Note |
|---|---|---|
| EEPROM `0x15`–`0x24` | `1, 30, 60, 60, 30, …` | likely PR22–PR37 (not in the supplied menus) |
| EEPROM `0x30`–`0x34` | `200, 0, 0, 0, 0` | likely PR49–PR53 |
| EEPROM `0x38`–`0x41` | `15, 18, 21, 25, 33` twice | looks like two five-point fan curves |
| EEPROM `0x43`, `0x45`, `0x46`, `0x5A` | 144 | likely RPM/timing constants |
| EEPROM `0x63`, `0x64` | 114, 126 | unknown constants |
| EEPROM `0x7D`, `0x7E`, `0x80` | 56, 51, 60 | `0x7D` is the **room thermostat setpoint**: raw 56 = 28.0 °C, 0.5 °C steps (raw = °C × 2). `0x7E`/`0x80` remain unknown. `0x8B` is a separate, whole-degree setpoint (candidate "auto"), not the room setpoint. |

`0x89 = 255` marks an unused slot. A few RAM addresses also hold stable small constants
(`0x5E = 94`, `0x6A = 12`, `0x6F = 16`, `0xA0 = 32`), but RAM is far more likely to hold
derived runtime state than stored settings.

### Room setpoint: EEPROM `0x7D` (confirmed by write)

On firmware 4.6.3 the `T<temp>` command was pointed at EEPROM `0x7D` with the 0.5 °C scale
(raw = °C × 2). A controlled test on the real stove showed:

| Request from Home Assistant | EEPROM `0x7D` | `tempset` topic |
|---|---|---|
| `27.5 °C` | `55` | `27.50` |
| `28.0 °C` | `56` | `28.00` |

The old `0x8B` register stayed independent and kept its own whole-degree value. It is exposed
separately as **Target temp auto?**; its exact meaning on this stove is still unproven.

## Caveats

- **Reads are noisy.** One address can time out on one pass and answer on the next; use the
  merged union file, not a single dump. The scan retries twice and dumps 7–8 filled both maps.
- Many addresses return `0x00` (unused) or `0xFF` (erased / not present); that is normal.
- RAM `0x90`–`0xA6` contains many `0x20` values (ASCII space), so part of RAM looks like a
  display/text buffer, not sensors.
- One read per address is a snapshot: counters, timers and live sensors change between dumps.
- The only reliable way to label an unknown setting is to change **one** setting on the stove
  panel, take another dump and diff. That changes a stove setting, so it was **not** done here.

## How to rerun

Browser (recommended): open `http://<BOARD_IP>/scan`, log in (`<OTA_USER>` / `<OTA_PASSWORD>`),
click **Start read-only scan**. `POST /scan/start` and `POST /scan/clear` do the same from a
script; `/scan.json` returns the current map.

MQTT:

```sh
mosquitto_pub -h <MQTT_HOST> -p <MQTT_PORT> -u <MQTT_USER> -P '<MQTT_PASSWORD>' \
  -t <base>/scan -m 1
```

Results arrive under `<base>/scan/ram/<hex>`, `<base>/scan/eeprom/<hex>`, plus
`<base>/scan/<ram|eeprom>/count` and `<base>/scan/status` (`running` / `done`).
