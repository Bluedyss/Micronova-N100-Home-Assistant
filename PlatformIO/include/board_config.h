#pragma once

/*
 * ESP32-C3 pin map.
 *
 * The bus is on hardware UART1, so RX/TX can be moved to almost any GPIO. The defaults
 * below are safe on every common ESP32-C3 board (DevKitM-1, SuperMini, XIAO, C3 Mini):
 *
 *   GPIO3  TX          -> interface board TX  (D4 on the original D1 mini footprint)
 *   GPIO4  RX          -> interface board RX  (D3)
 *   GPIO5  ENABLE_RX   -> interface board D2  (LOW = listen, HIGH = receiver disabled)
 *
 * Avoid on the C3:
 *   GPIO2, GPIO8, GPIO9   strapping pins (GPIO9 = BOOT, GPIO8/9 select the boot mode)
 *   GPIO11 .. GPIO17      SPI flash on the modules
 *   GPIO18, GPIO19        native USB D-/D+ on boards with USB-CDC
 *   GPIO20, GPIO21        UART0 console (UART0 TX/RX)
 *
 * If you use the built-in JTAG (GPIO4..GPIO7), move RX/TX/ENABLE_RX elsewhere, e.g.
 * TX=GPIO3, RX=GPIO6, ENABLE_RX=GPIO7, or override the three macros below from the
 * build flags (-DSTOVE_TX_PIN=3 ...).
 *
 * Hardware note (recommended): fit a 10 kOhm pull-up from ENABLE_RX (GPIO5) to 3V3, so the
 * receiver stays disabled while the C3 is resetting and its pins are still inputs. Check that
 * this does not conflict with a pull resistor already present on the interface board. TX and
 * RX need no pull-ups: with TX floating the optocoupler LED is off and the stove line stays idle.
 */

#ifndef STOVE_TX_PIN
#define STOVE_TX_PIN 3
#endif

#ifndef STOVE_RX_PIN
#define STOVE_RX_PIN 4
#endif

#ifndef STOVE_ENABLE_RX_PIN
#define STOVE_ENABLE_RX_PIN 5
#endif
