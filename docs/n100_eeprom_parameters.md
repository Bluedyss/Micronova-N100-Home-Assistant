# N100 EEPROM parameter map (confirmed)

This is the map of the stove configuration parameters (`M8-1` … `M8-4`) to EEPROM addresses,
derived by comparing the official parameter list with the read-only dumps in this repository.
It is the answer to "which register is which" for this particular N100 board.

All values below were obtained with `EEPROM_READ` (`0x20`) only. **No write was sent.** The
firmware is built with `ALLOW_RAW_WRITES 0` and `ALLOW_STOVE_COMMANDS 0`, so this map is safe to
browse but cannot change the stove.

Source of the parameter names and menu values: the official Micronova configuration software
list (`M8-1 FACTORY SETTINGS`, `M8-2 VARIOUS ADJUSTMENTS`, `M8-3 PELLET TYPE`, `M8-4 CHIMNEY
TYPE`) supplied on 2026-12-04.

## Address rule

For these menu blocks the EEPROM address is simply:

```
address = PR number − 1
```

Examples: `PR01 → 0x00`, `PR21 → 0x14`, `PR38 → 0x25`, `PR48 → 0x2F`, `PR54 → 0x35`.

The raw byte is **not always the displayed value**. The menu applies the scaling rules in the
table below.

## Confirmed parameters

| PR | Parameter | EEPROM | Raw | Decoded | Formula |
|---|---|---|---|---|---|
| PR01 | Ignition timeout | `0x00` | 15 | 15 s | raw |
| PR02 | Start-up time | `0x01` | 5 | 5 s | raw |
| PR03 | Cleaning interval | `0x02` | 45 | 45 min | raw |
| PR04 | Ignition pellet feed | `0x03` | 20 | 2.0 | raw / 10 |
| PR05 | Start-up pellet feed | `0x04` | 15 | 1.5 | raw / 10 |
| PR06 | Pellet feed P1 | `0x05` | 9 | 0.9 | raw / 10 |
| PR07 | Pellet feed P5 | `0x06` | 15 | 1.5 | raw / 10 (see note) |
| PR08 | Exhaust RPM cleaning | `0x07` | 255 | 2800 rpm | (raw + 25) × 10 |
| PR09 | Pellet feed cleaning | `0x08` | 8 | 0.8 | raw / 10 |
| PR10 | Shutdown temperature | `0x09` | 70 | 100 °C | raw + 30 |
| PR11 | Alarm delay | `0x0A` | 60 | 6.0 min | raw / 10 |
| PR12 | Cleaning duration | `0x0B` | 30 | 30 s | raw |
| PR13 | Minimum temperature | `0x0C` | 20 | 50 °C | raw + 30 |
| PR14 | Maximum temperature | `0x0D` | 200 | 230 °C | raw + 30 |
| PR15 | Fan temperature | `0x0E` | 40 | 70 °C | raw + 30 |
| PR16 | Exhaust RPM ignition | `0x0F` | 131 | 1560 rpm | (raw + 25) × 10 |
| PR17 | Exhaust RPM start-up | `0x10` | 170 | 1950 rpm | (raw + 25) × 10 |
| PR18 | Exhaust RPM P1 | `0x11` | 85 | 1100 rpm | (raw + 25) × 10 |
| PR19 | Exhaust RPM P5 | `0x12` | 135 | 1600 rpm | (raw + 25) × 10 |
| PR20 | Room fan P1 | `0x13` | 24 | 180 U | (raw + 12) × 5 |
| PR21 | Room fan P5 | `0x14` | 33 | 225 U | (raw + 12) × 5 |
| PR38 | Re-ignition delay | `0x25` | 5 | 5 s | raw |
| PR39 | Exhaust fan shutdown | `0x26` | 16 | 16 | raw |
| PR40 | Pre-loading time | `0x27` | 49 | 49 s | raw |
| PR41 | Flame detection timeout | `0x28` | 140 | 140 s | raw |
| PR42 | Exhaust RPM pre-loading | `0x29` | 160 | 1850 rpm | (raw + 25) × 10 |
| PR43 | Temperature differential | `0x2A` | 2 | 1.0 °C | raw / 2 |
| PR44 | Automatic mode delay | `0x2B` | 9 | 0.9 min | raw / 10 |
| PR45 | Power change time | `0x2C` | 20 | 20 s | raw |
| PR46 | Remote control | `0x2D` | 0 | 0 (off) | raw |
| PR47 | Keyboard lock | `0x2E` | 0 | 0 (off) | raw |
| PR48 | Power failure recovery | `0x2F` | 20 | 20 s | raw |
| PR54 | Pellet correction | `0x35` | 13 | 4 | raw − 9 (see note) |
| PR55 | Exhaust fan correction | `0x36` | 10 | 1 | raw − 9 (see note) |

Every entry except PR07, PR54 and PR55 matches the published menu value exactly after applying
the formula, across all nine dumps. That is strong confirmation of the address rule and the
scales; no stove setting was changed to prove them.

## Scaling rules in one place

| Group | EEPROM values | Decode |
|---|---|---|
| Times, counts, percentages | PR01, PR02, PR03, PR12, PR39, PR40, PR41, PR45, PR46, PR47, PR48 | `raw` |
| Pellet feed and delays (×0.1) | PR04, PR05, PR06, PR09, PR11, PR44 | `raw / 10` |
| Temperatures (+30 °C offset) | PR10, PR13, PR14, PR15 | `raw + 30` |
| Exhaust RPM | PR08, PR16, PR17, PR18, PR19, PR42 | `(raw + 25) × 10` |
| Room fan units | PR20, PR21 | `(raw + 12) × 5` |
| Temperature differential | PR43 | `raw / 2` |
| Corrections (bias 9) | PR54, PR55 | `raw − 9` |

## Runtime setpoints outside the menu map

- **Room target temperature — EEPROM `0x7D`:** raw = °C × 2 (0.5 °C steps). `56` is `28.0 °C`.
  This is the setpoint used by the thermostat card and the **Target temperature** entity since
  firmware 4.6.3. A write test confirmed `27.5 °C → 55` and `28.0 °C → 56`, with `tempset`
  following the stored value.
- **Secondary "auto" setpoint — EEPROM `0x8B`:** whole degrees. It is independent of `0x7D`
  (for example `0x7D = 60` while `0x8B = 23` in the same dump). Its exact meaning on this stove
  is not proven; it is exposed as **Target temp auto?** (`tempsetauto`).

## Notes and open points

- **PR07:** the supplied menu list says `0.5`, but EEPROM `0x06` reads `15`, which decodes to
  `1.5` with the same ×0.1 rule as PR04–PR06. The value also changed from `7` (0.7) in the first
  three dumps to `15` (1.5) in the later five, so it may be an adaptive value or the menu list
  may have been taken at a different time. Check the panel: if the display says `1.5`, the
  address and the scale are confirmed and only the list's sample value is stale.
- **PR54 / PR55:** `13 − 9 = 4` and `10 − 9 = 1` match the supplied values exactly, so the
  +9 bias is consistent. It is probably a signed correction range (`−9 … +9` stored as `0 … 18`),
  but that range is not proven. The address is confirmed by the exact arithmetic; the meaning
  "correction percentage" is the software's label.
- **Parameters not in the supplied list:** EEPROM `0x15`–`0x24` (likely PR22–PR37),
  `0x30`–`0x34` (likely PR49–PR53) and `0x37` onward also contain stable data. `0x38`–`0x41`
  look like two five-point fan curves (`15, 18, 21, 25, 33` twice); `0x43`/`0x45`/`0x46`/`0x5A`
  are constant `144`. They are not part of the four menus above, so they are left unlabelled.
- **Not all stable bytes are settings.** Some are derived runtime state or calibration copies.
  The confirmed map above is the subset that matches the official menu values by both address
  and scaling.

## How to read these values wirelessly

- **Home Assistant:** the firmware publishes all 34 parameters under the **Pellet Stove** device.
  Values arrive retained on `<base>/param/prNN` (for example `pelletstove/param/pr10 = 100`).
  They refresh in round-robin order (one per poll, about three minutes for all 34) and all at
  once after a scan. Since firmware 4.6.0 every parameter except the four safety limits (`PR10`,
  `PR14`, `PR15`, `PR41`) is an editable number entity; those four stay diagnostic sensors.
- Write a parameter with `<base>/param/set` and `prNN=<menu value>` (for example `pr45=20`). The
  firmware applies the inverse scaling, range-checks the value, writes EEPROM, then reads it back
  and republishes `<base>/param/prNN`.
- Open `http://<BOARD_IP>/scan`, run **Start read-only scan**, and read the decoded table at the
  bottom of the page.
- `http://<BOARD_IP>/scan.json` returns the raw `ram`/`eeprom` arrays; the address of `PRnn` is
  `nn − 1`.
- MQTT raw read: publish `R eeprom 06` to `<base>/reg`; the result appears retained on
  `<base>/reg/eeprom/06`. This only reads; raw `W …` requests are still compiled out.
- The merged multi-dump values are in [`scan_union_values.txt`](../scans/scan_union_values.txt) and
  [`scan_union_table.csv`](../scans/scan_union_table.csv).

> The values here were confirmed with read-only dumps. Writes now exist for the normal menu
> parameters, but a wrong value can still alter combustion or calibration; the four safety limits
> are refused by the firmware on purpose. EEPROM has a limited write lifetime (≈10 000 cycles),
> so do not drive parameter writes from frequent automations.
