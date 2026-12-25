/*
 * Pellet Stove Control - MQTT bridge for Micronova stove controllers (tested on the N100).
 * Firmware 4.6.4
 *
 * Original project (GPL-3.0):
 *   https://github.com/fabrizioromanelli/Pellet-Stove-Control
 *   Copyright (C) Fabrizio Romanelli - stove protocol, base MQTT bridge, WiFiManager portal,
 *   ArduinoOTA and the original Home Assistant discovery design.
 *
 * ESP32-C3 port and derivative work:
 *   This build started as the ESP32-C3 port of the original firmware (hardware UART1, pin map
 *   in board_config.h, receiver-enable timing, LittleFS config, web OTA) and has since been
 *   substantially extended with new functionality developed for this Micronova N100 board:
 *     - decoded EEPROM menu map PR01-PR55 (address = PR - 1) with per-parameter scaling and
 *       inverse encoding, editable via <base>/param/set with range checks; PR10, PR14, PR15
 *       and PR41 are refused and kept read-only as safety limits
 *     - room setpoint mapped to EEPROM 0x7D (0.5 degC steps, T<temp>) plus a separate
 *       whole-degree "Target temp auto?" setpoint on 0x8B (A<temp> / tempsetauto);
 *       5-40 degC thermostat and slider controls
 *     - corrected remote power-on frame (RAM 0x21 = 0x01) for this controller, plus OFF
 *       (0x00) and error reset; fan commands disabled because Fx has no effect here
 *     - read-only full 256+256 RAM/EEPROM register scan (/scan, /scan.json,
 *       POST /scan/start, <base>/scan) with merged map and decoded PR table, plus
 *       <base>/reg raw read access (raw writes stay compiled out via ALLOW_RAW_WRITES 0)
 *     - near real-time 5 s / 2 s polling, live and requested exhaust fan speed sensors
 *       (RAM 0x42 / 0x37), English stove state translations, 47 Home Assistant discovery
 *       entities and automatic cleanup of obsolete discovery configs
 *   See the parent folder's README.md, DOCUMENTATION.md, docs/ and scans/ for full
 *   documentation and the evidence behind the register map. Distributed under the same
 *   GPL-3.0 license.
 *
 * Stove bus: single-wire serial, 1200 baud 8N2, behind the optocoupler interface shown in
 * docs/Schematics.png. RX_PIN only hears the bus while ENABLE_RX is LOW, so the receiver is
 * enabled just while waiting for a reply and never sees our own transmissions.
 *
 * On the C3 the bus is driven by hardware UART1 (GPIO matrix), not by a bit-banged software
 * serial: UART1 is otherwise unused, and its TX/RX can be mapped to any safe GPIO. Because the
 * hardware UART buffers bytes, sendByte() waits for each byte to leave the wire (flush) before
 * the next one is queued: this keeps the original inter-byte gap and, above all, makes sure the
 * receiver is enabled only after our own request has been fully transmitted.
 *
 * Protocol (unchanged from the original; see docs/micronova_stove_commands_mapping.xlsx):
 *   read   ESP -> [opcode, address]                  stove -> [checksum, value]
 *   write  ESP -> [opcode, address, value, checksum]
 *   checksum = opcode + address + value (mod 256)
 *
 * MQTT topics, below the base topic set in the config portal (see README.md):
 *   cmd (subscribed): ON, OFF, P0-P5, F0-F5 (ignored), T<temp>, A<temp>, E
 *   param/set (subscribed): prNN=<menu value>
 *   state, onoff, ambtemp, tempset, tempsetauto, fumetemp, exhaustrpm, exhaustset,
 *   power, fan, param/prNN (retained), connection (not retained)
 *   status (retained): online / offline (last will), availability of the board
 *
 * Home Assistant: MQTT discovery configs are published (retained) below the discovery prefix
 * at every connection, and again whenever Home Assistant comes back online. The entities they
 * describe use the topics above, so the topics stay usable by any other integration.
 */

#include <stdarg.h>
#include <math.h>
#include <ArduinoOTA.h>
#include <WiFiManager.h>
#include <PubSubClient.h>
#include <LittleFS.h>
#include <WebServer.h>
#include <Update.h>

#include "board_config.h"

// ---------------------------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------------------------

#define FW_VERSION   "4.6.4"
#define AP_NAME      "PelletStove-Setup" // Access point of the config portal
#define CONFIG_FILE  "/mqtt_config.txt"  // MQTT settings on LittleFS, one per line
#define OTA_USER     "admin"             // Login for ArduinoOTA and the web OTA page
#define OTA_PASSWORD "micronova"
#define ALLOW_RAW_WRITES 0               // 0 = <base>/reg accepts reads only (raw writes stay blocked)
#define ALLOW_STOVE_COMMANDS 1           // 1 = ON/OFF, P/F/T and editable PR parameters are enabled
// Power-on frame. 0 (default) = write 0x01 to RAM 0x21, the Micronova/ESPHome default and the
// only one that starts this stove. 1 = emulate the display power button with 0x5A in RAM 0x58,
// which works on some reference N100 boards but does nothing here.
#define ON_VIA_KEYPAD 0

#define HA_DEFAULT_PREFIX "homeassistant" // Discovery prefix used when the portal field is empty
#define HA_DEVICE_NAME    "Pellet Stove"  // Device name in Home Assistant (renamable there)

const unsigned long UPDATE_PERIOD      = 5000; // 5 s between two polls (near real-time)...
const unsigned long FAST_UPDATE_PERIOD = 2000; // ...2 s after a command,
const uint8_t       FAST_LOOP_CYCLES   = 30;   // for this many polls

const unsigned long PORTAL_TIMEOUT_S = 180; // Restart when the config portal is left idle

// Target temperature range for the T / A commands (°C): values outside are clamped.
// The room setpoint (EEPROM 0x7D) is stored in 0.5 °C steps, raw = °C × 2.
// The secondary "auto" setpoint (EEPROM 0x8B) is stored as whole °C.
// Macros, since they also go in the Home Assistant discovery config.
#define TEMP_SET_MIN 5
#define TEMP_SET_MAX 40

#if !defined(CONFIG_IDF_TARGET_ESP32C3)
#error "This firmware is the ESP32-C3 port. Set the board to an ESP32-C3 target."
#endif

// Pins are set in board_config.h (safe defaults: TX=GPIO3, RX=GPIO4, ENABLE_RX=GPIO5).
const uint8_t RX_PIN    = STOVE_RX_PIN;
const uint8_t TX_PIN    = STOVE_TX_PIN;
const uint8_t ENABLE_RX = STOVE_ENABLE_RX_PIN; // LOW = receiver enabled

// ---------------------------------------------------------------------------------------------
// Stove protocol
// ---------------------------------------------------------------------------------------------

// Opcodes: memory area to read from, or to write to
const uint8_t RAM_READ     = 0x00;
const uint8_t RAM_WRITE    = 0x80;
const uint8_t EEPROM_READ  = 0x20;
const uint8_t EEPROM_WRITE = 0xA0;

// RAM addresses
const uint8_t stoveStateAddr  = 0x21; // Stove state, see STOVE_STATES
const uint8_t ambTempAddr     = 0x01; // Ambient temperature, 0.5 °C steps
const uint8_t fumesTempAddr   = 0x5A; // Flue gas temperature, °C (0x3E on this stove is not it)
const uint8_t exhaustRpmAddr  = 0x42; // Live extractor speed, raw × 10 rpm (candidate; see scan_summary)
const uint8_t exhaustSetAddr  = 0x37; // Requested extractor speed, raw × 10 rpm (candidate)
const uint8_t stovePOnOffAddr = 0x58; // Virtual power button on some N100 boards (see ON_VIA_KEYPAD)

// EEPROM addresses
// Found by the read-only scan of this stove (see scan_summary.md). They differ from the N100
// map: 0x89 / 0x8A read 255 here. Read and write use the same registers.
const uint8_t powerReadAddr = 0x7F; // Flame power setting, 0-5
const uint8_t fanReadAddr   = 0x81; // Fan speed setting, 0-5 (0 = auto)
const uint8_t powerSetAddr  = 0x7F; // Flame power write, 0-5
const uint8_t fanSetAddr    = 0x81; // Fan speed write, 0-5 (0 = auto)
const uint8_t tempSetAddr   = 0x7D; // Room target temperature, 0.5 °C steps (raw = °C × 2)
const uint8_t tempAutoSetAddr = 0x8B; // Secondary "auto" target temperature, whole °C (candidate)

// Bus timings (ms)
const unsigned long BYTE_GAP_MS      = 1;   // Between the bytes we send
const unsigned long REPLY_DELAY_MS   = 80;  // Listening before collecting a reply...
const unsigned long REPLY_TIMEOUT_MS = 200; // ...then waiting at most this for its 2 bytes
const unsigned long WRITE_SETTLE_MS  = 50;  // After a write frame
const unsigned long READ_GAP_MS      = 100; // After each register read

// ---------------------------------------------------------------------------------------------
// MQTT
// ---------------------------------------------------------------------------------------------

// Sub-topics, appended to the base topic as "<base>/<sub-topic>"
#define TOPIC_CMD        "cmd"
#define TOPIC_CONNECTION "connection"
#define TOPIC_STATE      "state"
#define TOPIC_ONOFF      "onoff"
#define TOPIC_AMBTEMP    "ambtemp"
#define TOPIC_TEMPSET    "tempset"      // room setpoint, EEPROM 0x7D, 0.5 °C steps
#define TOPIC_TEMPSET_AUTO "tempsetauto" // secondary "auto" setpoint, EEPROM 0x8B, whole °C
#define TOPIC_FUMETEMP   "fumetemp"
#define TOPIC_POWER      "power"
#define TOPIC_FAN        "fan"
#define TOPIC_EXHAUST_RPM "exhaustrpm" // live extractor speed, rpm = raw × 10
#define TOPIC_EXHAUST_SET "exhaustset" // requested extractor speed, rpm = raw × 10
#define TOPIC_PARAM_SET  "param/set"   // "<prNN>=<value>" from the editable HA parameter entities
#define TOPIC_STATUS     "status"     // "online", or "offline" as last will (both retained)
#define TOPIC_SCAN       "scan"       // Read-only diagnostic: publish "1" to dump every register
#define TOPIC_REG        "reg"        // Raw register access: "R <ram|eeprom> <addr>" / "W ... <value>"

#define STATUS_ONLINE  "online"
#define STATUS_OFFLINE "offline"

// Stove states: text published on "state" and the matching "onoff" value (nullptr = none)
struct StoveState { const char *text; const char *onoff; };
const StoveState STOVE_STATES[] = {
  {"Off",              "OFF"},   // 0  Off
  {"Start-up",         "ON"},    // 1  Start-up
  {"Pellet loading",   "ON"},    // 2  Pellet loading
  {"Ignition",         "ON"},    // 3  Ignition
  {"Running",          "ON"},    // 4  Running
  {"Brazier cleaning", nullptr}, // 5  Brazier cleaning
  {"Final cleaning",   "OFF"},   // 6  Final cleaning
  {"Standby",          "OFF"},   // 7  Standby
  {"Out of pellets",   nullptr}, // 8  Out of pellets
  {"Ignition failure", "OFF"},   // 9  Ignition failure
  {"Alarm",            nullptr}, // 10 Alarm
};
const unsigned long ONOFF_DELAY_MS = 1000; // Between publishing "state" and "onoff"

// Registers read by every poll, in this order
enum ValueFormat : uint8_t { STATE_TEXT, HALF_DEGREES, INTEGER, RPM_X10 };
struct PolledRegister { uint8_t opcode, address; const char *topic; ValueFormat format; };
const PolledRegister POLLED_REGISTERS[] = {
  {RAM_READ,    stoveStateAddr, TOPIC_STATE,    STATE_TEXT},
  {RAM_READ,    ambTempAddr,    TOPIC_AMBTEMP,  HALF_DEGREES},
  {EEPROM_READ, tempSetAddr,    TOPIC_TEMPSET,  HALF_DEGREES},
  {EEPROM_READ, tempAutoSetAddr, TOPIC_TEMPSET_AUTO, INTEGER},
  {RAM_READ,    fumesTempAddr,  TOPIC_FUMETEMP, INTEGER},
  {RAM_READ,    exhaustRpmAddr, TOPIC_EXHAUST_RPM, RPM_X10},
  {RAM_READ,    exhaustSetAddr, TOPIC_EXHAUST_SET, RPM_X10},
  {EEPROM_READ, powerReadAddr,  TOPIC_POWER,    INTEGER},
  {EEPROM_READ, fanReadAddr,    TOPIC_FAN,      INTEGER},
};

// Official N100 configuration parameters (menus M8-1 ... M8-4). EEPROM address = PR number - 1.
// These are published read-only as "<base>/param/prNN"; HA discovery exposes them as diagnostic
// sensors. The raw byte is scaled per group, see docs/n100_eeprom_parameters.md.
enum ParameterFormat : uint8_t {
  PARAM_RAW,  // times, counts, switches: raw
  PARAM_X10,  // pellet feed and some delays: raw / 10
  PARAM_TEMP, // temperatures: raw + 30 °C
  PARAM_RPM,  // exhaust RPM: (raw + 25) × 10
  PARAM_FAN,  // room fan: (raw + 12) × 5
  PARAM_HALF, // temperature differential: raw / 2
  PARAM_CORR  // PR54/PR55 correction: raw - 9
};
struct StoveParameter {
  uint8_t pr, address;
  ParameterFormat format;
  const char *name;
  const char *unit;        // "" = unitless
  const char *deviceClass; // "" = none
};
const StoveParameter PARAMETERS[] = {
  { 1, 0x00, PARAM_RAW,  "Ignition timeout",        "s",   "duration"},
  { 2, 0x01, PARAM_RAW,  "Start-up time",           "s",   "duration"},
  { 3, 0x02, PARAM_RAW,  "Cleaning interval",       "min", "duration"},
  { 4, 0x03, PARAM_X10,  "Ignition pellet feed",    "",    ""},
  { 5, 0x04, PARAM_X10,  "Start-up pellet feed",    "",    ""},
  { 6, 0x05, PARAM_X10,  "Pellet feed P1",          "",    ""},
  { 7, 0x06, PARAM_X10,  "Pellet feed P5",          "",    ""},
  { 8, 0x07, PARAM_RPM,  "Exhaust RPM cleaning",    "rpm", ""},
  { 9, 0x08, PARAM_X10,  "Pellet feed cleaning",    "",    ""},
  {10, 0x09, PARAM_TEMP, "Shutdown temperature",    "°C",  "temperature"},
  {11, 0x0A, PARAM_X10,  "Alarm delay",             "min", "duration"},
  {12, 0x0B, PARAM_RAW,  "Cleaning duration",       "s",   "duration"},
  {13, 0x0C, PARAM_TEMP, "Minimum temperature",     "°C",  "temperature"},
  {14, 0x0D, PARAM_TEMP, "Maximum temperature",     "°C",  "temperature"},
  {15, 0x0E, PARAM_TEMP, "Fan temperature",         "°C",  "temperature"},
  {16, 0x0F, PARAM_RPM,  "Exhaust RPM ignition",    "rpm", ""},
  {17, 0x10, PARAM_RPM,  "Exhaust RPM start-up",    "rpm", ""},
  {18, 0x11, PARAM_RPM,  "Exhaust RPM P1",          "rpm", ""},
  {19, 0x12, PARAM_RPM,  "Exhaust RPM P5",          "rpm", ""},
  {20, 0x13, PARAM_FAN,  "Room fan P1",             "U",   ""},
  {21, 0x14, PARAM_FAN,  "Room fan P5",             "U",   ""},
  {38, 0x25, PARAM_RAW,  "Re-ignition delay",       "s",   "duration"},
  {39, 0x26, PARAM_RAW,  "Exhaust fan shutdown",    "",    ""},
  {40, 0x27, PARAM_RAW,  "Pre-loading time",        "s",   "duration"},
  {41, 0x28, PARAM_RAW,  "Flame detection timeout", "s",   "duration"},
  {42, 0x29, PARAM_RPM,  "Exhaust RPM pre-loading", "rpm", ""},
  {43, 0x2A, PARAM_HALF, "Temperature differential", "°C", "temperature"},
  {44, 0x2B, PARAM_X10,  "Automatic mode delay",    "min", "duration"},
  {45, 0x2C, PARAM_RAW,  "Power change time",       "s",   "duration"},
  {46, 0x2D, PARAM_RAW,  "Remote control",          "",    ""},
  {47, 0x2E, PARAM_RAW,  "Keyboard lock",           "",    ""},
  {48, 0x2F, PARAM_RAW,  "Power failure recovery",  "s",   "duration"},
  {54, 0x35, PARAM_CORR, "Pellet correction",       "",    ""},
  {55, 0x36, PARAM_CORR, "Exhaust fan correction",  "",    ""},
};

// ---------------------------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------------------------

// MQTT settings, from the config portal or CONFIG_FILE
char mqtt_server[41] = "";
char mqtt_port[7]    = "1883";
char mqtt_topic[41]  = ""; // Base topic
char mqtt_user[65]   = "";
char mqtt_pass[65]   = "";
char ha_prefix[33]   = HA_DEFAULT_PREFIX; // Home Assistant discovery prefix, empty = default

// Topics subscribed to, compared in callback()
char cmdTopic[sizeof(mqtt_topic) + sizeof("/" TOPIC_CMD)];
char scanTopic[sizeof(mqtt_topic) + sizeof("/" TOPIC_SCAN)];
char regTopic[sizeof(mqtt_topic) + sizeof("/" TOPIC_REG)];
char paramSetTopic[sizeof(mqtt_topic) + sizeof("/" TOPIC_PARAM_SET)];
// Home Assistant birth/will. Its topic is a setting of its own in Home Assistant: the default
// one is listened to as well, in case only the discovery prefix was changed.
#define HA_DEFAULT_STATUS_TOPIC HA_DEFAULT_PREFIX "/status"
char haStatusTopic[sizeof(ha_prefix) + sizeof("/status")]; // "<prefix>/status"

char deviceId[13] = ""; // MAC address in hex: unique and stable id of this board

// UART1: UART0 stays free for the serial console / USB bridge. Both pins are remapped
// through the ESP32-C3 GPIO matrix by begin(), so they are not tied to the default UART pins.
HardwareSerial StoveSerial(1);
WiFiClient espClient;
PubSubClient client(espClient);
WebServer webServer(80); // Firmware update page, see setupWebOta()

// Commands from MQTT wait here until loop() sends them: callback() may run in the middle of
// a stove exchange (see nonBlockingDelay()), when the bus is busy
struct StoveCommand { uint8_t opcode, address, value; const char *onoff; };
const uint8_t CMD_QUEUE_SIZE = 8;
StoveCommand cmdQueue[CMD_QUEUE_SIZE];
uint8_t cmdHead = 0, cmdCount = 0;

unsigned long lastPollMillis = 0;
uint8_t nextParameter = 0;     // Round-robin index: one configuration parameter read per poll
uint8_t fastPollsLeft = 0;     // Polls still due at the fast rate
int lastStateValue = -1;       // Last state published, so "onoff" is only sent on a change
bool pollPending = false;      // Poll at once (set on every MQTT connection)
bool discoveryPending = false; // Publish the discovery configs (connection, Home Assistant restart)
bool scanPending = false;      // Run the read-only register dump (payload "1" on <base>/scan)
bool scanRunning = false;      // True while the dump is in progress
bool shouldSaveConfig = false; // Set whenever the config portal form is submitted

// Last full read-only dump (-1 = no reply at that address). Kept in RAM for the web page.
int16_t ramMap[256];
int16_t eepMap[256];
unsigned int scanRamCount = 0;   // Addresses known so far (union of all scans since boot)
unsigned int scanEepCount = 0;
unsigned int scanPassRam = 0;    // Addresses that answered in the last pass
unsigned int scanPassEep = 0;
unsigned long lastScanMillis = 0; // millis() at the end of the last dump (0 = never)

// One raw register request at a time, set by callback() and executed from loop()
bool rawPending = false;
bool rawWrite = false;
uint8_t rawOpcode = 0;
uint8_t rawAddress = 0;
uint8_t rawValue = 0;

// ---------------------------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------------------------

// Waits while keeping MQTT and OTA alive. Incoming commands are queued, see callback().
void nonBlockingDelay(unsigned long ms) {
  const unsigned long start = millis();
  while (millis() - start < ms) {
    client.loop();
    ArduinoOTA.handle();
    webServer.handleClient();
    yield();
  }
}

// Copies src into dst (size bytes) without leading/trailing whitespace
void copyTrimmed(char *dst, const char *src, size_t size) {
  while (isspace((unsigned char)*src)) src++;
  size_t len = strlen(src);
  while (len > 0 && isspace((unsigned char)src[len - 1])) len--;
  if (len >= size) len = size - 1;
  memcpy(dst, src, len);
  dst[len] = '\0';
}

// Publishes on "<base>/<subTopic>"
void publish(const char *subTopic, const char *payload, bool retained = true) {
  char topic[sizeof(mqtt_topic) + sizeof("/" TOPIC_TEMPSET_AUTO)];
  snprintf(topic, sizeof(topic), "%s/%s", mqtt_topic, subTopic);
  client.publish(topic, payload, retained);
}

// ---------------------------------------------------------------------------------------------
// Stove I/O
// ---------------------------------------------------------------------------------------------

// Sends one byte and waits until it is on the wire. A hardware UART only buffers the byte,
// so without flush() the next write (and ENABLE_RX) would race the transmission. The flush
// also keeps the original 1 ms inter-byte gap of the bit-banged ESP8266/ESP32 version.
void sendByte(uint8_t b) {
  StoveSerial.write(b);
  StoveSerial.flush();
  delay(BYTE_GAP_MS); // Plain delay: nothing else runs in the middle of a frame
}

void writeRegister(uint8_t opcode, uint8_t address, uint8_t value) {
  const uint8_t frame[] = {opcode, address, value, (uint8_t)(opcode + address + value)};
  for (uint8_t b : frame) sendByte(b);
  nonBlockingDelay(WRITE_SETTLE_MS);
}

// Returns the register value, or -1 if no valid reply arrived
int readRegister(uint8_t opcode, uint8_t address) {
  while (StoveSerial.available()) StoveSerial.read(); // Drop stale bytes (late replies, noise)

  sendByte(opcode);
  sendByte(address); // returns only once the request is fully out
  // While the receiver was disabled the RX pin floated, so the hardware UART may have queued
  // noise: drop it just before listening, the stove cannot have replied yet.
  while (StoveSerial.available()) StoveSerial.read();
  digitalWrite(ENABLE_RX, LOW);
  nonBlockingDelay(REPLY_DELAY_MS);

  uint8_t reply[2]; // [checksum, value]
  uint8_t count = 0;
  const unsigned long start = millis();
  while (count < 2 && millis() - start < REPLY_TIMEOUT_MS) {
    if (StoveSerial.available()) reply[count++] = StoveSerial.read();
    else yield();
  }
  digitalWrite(ENABLE_RX, HIGH);

  // The checksum must match this very register, otherwise the reply is not ours
  if (count < 2 || (uint8_t)(reply[0] - reply[1]) != (uint8_t)(opcode + address)) return -1;
  return reply[1];
}

// Reads until two consecutive replies agree (at most 5 tries). The 1-byte checksum can let a
// noisy byte pair through, so a single read is not trustworthy enough for raw register access.
// Five tries also absorb the occasional completely missed reply on a busy bus.
int readRegisterChecked(uint8_t opcode, uint8_t address) {
  int values[5];
  uint8_t count = 0;
  for (uint8_t i = 0; i < 5; i++) {
    const int value = readRegister(opcode, address);
    if (value >= 0) {
      values[count++] = value;
      if (count >= 2 && values[count - 1] == values[count - 2]) return value;
    }
    nonBlockingDelay(READ_GAP_MS);
  }
  return count ? values[count - 1] : -1;
}

void publishValue(const PolledRegister &reg, uint8_t value) {
  char text[8];
  switch (reg.format) {
    case STATE_TEXT:
      if (value >= sizeof(STOVE_STATES) / sizeof(STOVE_STATES[0])) return; // Unknown state
      publish(reg.topic, STOVE_STATES[value].text);
      if (STOVE_STATES[value].onoff && value != lastStateValue) {
        nonBlockingDelay(ONOFF_DELAY_MS);
        publish(TOPIC_ONOFF, STOVE_STATES[value].onoff);
      }
      lastStateValue = value;
      return;
    case HALF_DEGREES: // e.g. 41 -> "20.50"
      snprintf(text, sizeof(text), "%d.%s", value / 2, (value & 1) ? "50" : "00");
      break;
    case RPM_X10: // extractor speed: raw × 10 rpm
      snprintf(text, sizeof(text), "%u", (unsigned)value * 10);
      break;
    default:
      snprintf(text, sizeof(text), "%d", value);
      break;
  }
  publish(reg.topic, text);
}

// Applies the menu scaling rules and writes the display text (e.g. 131 -> "1560").
void formatParameter(const StoveParameter &param, uint8_t raw, char *text, size_t size) {
  switch (param.format) {
    case PARAM_X10:
      snprintf(text, size, "%u.%u", (unsigned)(raw / 10), (unsigned)(raw % 10));
      break;
    case PARAM_TEMP:
      snprintf(text, size, "%u", (unsigned)(raw + 30));
      break;
    case PARAM_RPM:
      snprintf(text, size, "%lu", (unsigned long)(raw + 25) * 10);
      break;
    case PARAM_FAN:
      snprintf(text, size, "%lu", (unsigned long)(raw + 12) * 5);
      break;
    case PARAM_HALF:
      snprintf(text, size, "%u.%u", (unsigned)(raw / 2), (unsigned)((raw & 1) ? 5 : 0));
      break;
    case PARAM_CORR:
      snprintf(text, size, "%d", (int)raw - 9);
      break;
    default:
      snprintf(text, size, "%u", (unsigned)raw);
      break;
  }
}

// Publishes one decoded parameter, retained, on "<base>/param/prNN".
void publishParameter(const StoveParameter &param, uint8_t raw) {
  char topic[12];
  char text[10];
  snprintf(topic, sizeof(topic), "param/pr%02u", param.pr);
  formatParameter(param, raw, text, sizeof(text));
  publish(topic, text);
}

// Publishes every parameter known from the last full scan. Used at the end of a scan so the HA
// entities fill immediately instead of waiting for the round-robin poll.
void publishParameterMap() {
  for (const StoveParameter &param : PARAMETERS) {
    if (eepMap[param.address] >= 0)
      publishParameter(param, (uint8_t)eepMap[param.address]);
  }
}

// ---------------------------------------------------------------------------------------------
// Editable parameters (all except the four safety limits, which remain read-only sensors)
// ---------------------------------------------------------------------------------------------

bool parameterIsSafety(const StoveParameter &param) {
  return param.pr == 10 || param.pr == 14 || param.pr == 15 || param.pr == 41;
}

const StoveParameter *findParameterByPr(uint8_t pr) {
  for (const StoveParameter &param : PARAMETERS)
    if (param.pr == pr) return &param;
  return nullptr;
}

const StoveParameter *findParameterByAddress(uint8_t address) {
  for (const StoveParameter &param : PARAMETERS)
    if (param.address == address) return &param;
  return nullptr;
}

// Menu-unit limits for the HA number entities and for validating incoming writes.
float parameterMin(const StoveParameter &param) {
  if (param.pr == 46 || param.pr == 47) return 0;
  if (param.format == PARAM_CORR) return -9;
  if (param.format == PARAM_TEMP) return 30;
  if (param.format == PARAM_RPM) return 250;
  if (param.format == PARAM_FAN) return 60;
  return 0;
}

float parameterMax(const StoveParameter &param) {
  if (param.pr == 46 || param.pr == 47) return 1;
  if (param.format == PARAM_CORR) return 9;
  if (param.format == PARAM_TEMP) return 285;
  if (param.format == PARAM_RPM) return 2800;
  if (param.format == PARAM_FAN) return 1335;
  if (param.format == PARAM_X10) return 25.5;
  if (param.format == PARAM_HALF) return 127.5;
  return 255;
}

float parameterStep(const StoveParameter &param) {
  switch (param.format) {
    case PARAM_X10:  return 0.1;
    case PARAM_RPM:  return 10;
    case PARAM_FAN:  return 5;
    case PARAM_HALF: return 0.5;
    default:         return 1;
  }
}

// Converts a menu value back to the stored EEPROM byte.
bool encodeParameter(const StoveParameter &param, float value, uint8_t &raw) {
  long encoded;
  switch (param.format) {
    case PARAM_X10:  encoded = lroundf(value * 10.0f); break;
    case PARAM_TEMP: encoded = lroundf(value - 30.0f); break;
    case PARAM_RPM:  encoded = lroundf(value / 10.0f) - 25; break;
    case PARAM_FAN:  encoded = lroundf(value / 5.0f) - 12; break;
    case PARAM_HALF: encoded = lroundf(value * 2.0f); break;
    case PARAM_CORR: encoded = lroundf(value) + 9; break;
    default:         encoded = lroundf(value); break;
  }
  if (encoded < 0 || encoded > 255) return false;
  raw = (uint8_t)encoded;
  return true;
}

void pollStove() {
  for (const PolledRegister &reg : POLLED_REGISTERS) {
    const int value = readRegister(reg.opcode, reg.address);
    if (value >= 0) publishValue(reg, value);
    nonBlockingDelay(READ_GAP_MS);
  }
  // One configuration parameter per poll (33 parameters = ~3 minutes per full refresh). The
  // values are stored settings, so a slow cadence is enough; one retry absorbs a lost reply.
  if (sizeof(PARAMETERS) / sizeof(PARAMETERS[0]) > 0) {
    const StoveParameter &param = PARAMETERS[nextParameter];
    nextParameter = (nextParameter + 1) % (sizeof(PARAMETERS) / sizeof(PARAMETERS[0]));
    int value = readRegister(EEPROM_READ, param.address);
    if (value < 0) value = readRegister(EEPROM_READ, param.address);
    if (value >= 0) publishParameter(param, (uint8_t)value);
  }
  publish(TOPIC_CONNECTION, "Connected", false);
}

// ---------------------------------------------------------------------------------------------
// Raw register access
// ---------------------------------------------------------------------------------------------

// Executes the request set by callback(): writes it (if any), then reads the same address back.
// The reply is published retained as "<base>/reg/<ram|eeprom>/<addr>" and non-retained as
// "<base>/reg/result". One request at a time; a newer request replaces a waiting one.
void processRawRegister() {
  if (!rawPending) return;
  rawPending = false;

  if (rawWrite) {
    writeRegister(rawOpcode, rawAddress, rawValue);
    nonBlockingDelay(200); // EEPROM needs longer than the frame settle time to commit
  }

  // RAM_WRITE (0x80) -> RAM_READ (0x00); EEPROM_WRITE (0xA0) -> EEPROM_READ (0x20)
  const uint8_t readOpcode = rawWrite ? (uint8_t)(rawOpcode - 0x80) : rawOpcode;
  const int value = readRegisterChecked(readOpcode, rawAddress);
  const char *area = (readOpcode == EEPROM_READ) ? "eeprom" : "ram";

  if (value < 0) {
    publish(TOPIC_REG "/result", "no reply", false);
    return;
  }

  char topic[sizeof(mqtt_topic) + sizeof("/reg/eeprom/0xFF")];
  char text[48];
  snprintf(topic, sizeof(topic), "%s/" TOPIC_REG "/%s/%02X", mqtt_topic, area, rawAddress);
  snprintf(text, sizeof(text), "%d", value);
  client.publish(topic, text, true);

  snprintf(text, sizeof(text), "%s %s 0x%02X -> %d",
           rawWrite ? "W" : "R", area, rawAddress, value);
  publish(TOPIC_REG "/result", text, false);

  fastPollsLeft = FAST_LOOP_CYCLES; // Refresh the normal topics after a write
  pollPending = true;
}

// ---------------------------------------------------------------------------------------------
// Read-only register dump
// ---------------------------------------------------------------------------------------------

// Reads every RAM and EEPROM address (0x00-0xFF) once and publishes each reply below
// "<base>/scan/<ram|eeprom>/<addr>", plus "<base>/scan/<ram|eeprom>/count" and
// "<base>/scan/status". It only sends the read opcodes used by pollStove(), never a write,
// so no stove value is changed. A full scan takes a few minutes; normal polling pauses.
// Values are merged into the map kept for the web page: addresses that time out keep their
// previous value, so repeated scans progressively fill the whole register space.
void scanAllRegisters() {
  char topic[sizeof(mqtt_topic) + sizeof("/scan/eeprom/0xFF")];
  char value[8];
  unsigned int found[2] = {0, 0};
  scanRunning = true;
  publish(TOPIC_SCAN "/status", "running", false);
  Serial.println(F("Scan: reading RAM and EEPROM addresses (read-only)"));

  for (uint8_t bus = 0; bus < 2; bus++) {
    const uint8_t opcode = bus ? EEPROM_READ : RAM_READ;
    const char *name = bus ? "eeprom" : "ram";
    for (unsigned int addr = 0; addr < 256; addr++) {
      // Reads are noisy: retry a miss twice before declaring the address silent.
      int v = readRegister(opcode, (uint8_t)addr);
      for (uint8_t attempt = 0; v < 0 && attempt < 2; attempt++)
        v = readRegister(opcode, (uint8_t)addr);
      if (v < 0) continue; // No reply at this address: keep the value from an earlier pass
      if (bus) eepMap[addr] = (int16_t)v;
      else ramMap[addr] = (int16_t)v;
      found[bus]++;
      snprintf(topic, sizeof(topic), "%s/scan/%s/%02X", mqtt_topic, name, addr);
      snprintf(value, sizeof(value), "%d", v);
      client.publish(topic, value, false);
      Serial.print(F("  "));
      Serial.print(name);
      Serial.print(' ');
      Serial.print(addr, HEX);
      Serial.print(F(" = "));
      Serial.println(v);
      nonBlockingDelay(READ_GAP_MS);
    }
  }

  scanPassRam = found[0];
  scanPassEep = found[1];
  scanRamCount = scanEepCount = 0;
  for (unsigned int addr = 0; addr < 256; addr++) {
    if (ramMap[addr] >= 0) scanRamCount++;
    if (eepMap[addr] >= 0) scanEepCount++;
  }
  lastScanMillis = millis();
  for (uint8_t bus = 0; bus < 2; bus++) {
    const char *name = bus ? "eeprom" : "ram";
    snprintf(topic, sizeof(topic), "%s/scan/%s/count", mqtt_topic, name);
    snprintf(value, sizeof(value), "%u", found[bus]);
    client.publish(topic, value, false);
  }
  publish(TOPIC_SCAN "/status", "done", false);
  scanRunning = false;
  publishParameterMap(); // Fill the HA parameter sensors from this dump
  Serial.print(F("Scan done: RAM replies "));
  Serial.print(found[0]);
  Serial.print(F(", EEPROM replies "));
  Serial.println(found[1]);
}

// ---------------------------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------------------------

// onoff ("ON"/"OFF") is published on the onoff topic once the command has been sent
void queueCommand(uint8_t opcode, uint8_t address, uint8_t value, const char *onoff = nullptr) {
  if (cmdCount == CMD_QUEUE_SIZE) {
    Serial.println(F("Command queue full, command dropped"));
    return;
  }
  cmdQueue[(cmdHead + cmdCount) % CMD_QUEUE_SIZE] = {opcode, address, value, onoff};
  cmdCount++;
  fastPollsLeft = FAST_LOOP_CYCLES; // Follow the stove closely for a while
}

void sendQueuedCommands() {
  while (cmdCount > 0) {
    const StoveCommand cmd = cmdQueue[cmdHead];
    cmdHead = (cmdHead + 1) % CMD_QUEUE_SIZE;
    cmdCount--;
    writeRegister(cmd.opcode, cmd.address, cmd.value); // May queue further commands meanwhile
    if (cmd.onoff) publish(TOPIC_ONOFF, cmd.onoff);
    if (cmd.opcode == EEPROM_WRITE) {
      // If this was an editable PR parameter, read it back and publish the stored value.
      const StoveParameter *param = findParameterByAddress(cmd.address);
      if (param) {
        // The stove controller commits EEPROM asynchronously: a read 200 ms after the write
        // can still return the old byte. Retry briefly until the stored value shows up.
        int value = -1;
        for (uint8_t attempt = 0; attempt < 4; attempt++) {
          nonBlockingDelay(attempt == 0 ? 300 : 400);
          value = readRegisterChecked(EEPROM_READ, param->address);
          if (value == cmd.value) break;
        }
        if (value >= 0) publishParameter(*param, (uint8_t)value);
      }
    }
  }
}

// Handles "<base>/param/set" with payload "<prNN>=<value>", e.g. "pr05=0.9".
// Safety limits (PR10, PR14, PR15, PR41) are refused; they stay read-only in HA.
void handleParameterSet(const byte *payload, unsigned int length) {
#if !ALLOW_STOVE_COMMANDS
  (void)payload;
  (void)length;
  Serial.println(F("Parameter write ignored (commands disabled)"));
#else
  char buf[24];
  if (length == 0 || length >= sizeof(buf)) return;
  memcpy(buf, payload, length);
  buf[length] = '\0';

  char *eq = strchr(buf, '=');
  if (!eq) return;
  *eq = '\0';
  const char *key = buf;
  if ((key[0] != 'p' && key[0] != 'P') || (key[1] != 'r' && key[1] != 'R')) return;

  char *keyEnd = nullptr;
  const long pr = strtol(key + 2, &keyEnd, 10);
  if (keyEnd == key + 2 || *keyEnd != '\0' || pr < 0 || pr > 99) return;
  const StoveParameter *param = findParameterByPr((uint8_t)pr);
  if (!param) return;
  if (parameterIsSafety(*param)) {
    Serial.print(F("Parameter write refused (safety limit): PR"));
    Serial.println(pr);
    return;
  }

  char *valueEnd = nullptr;
  const float value = strtof(eq + 1, &valueEnd);
  if (valueEnd == eq + 1 || *valueEnd != '\0') return;
  if (value < parameterMin(*param) || value > parameterMax(*param)) {
    Serial.print(F("Parameter write out of range: "));
    Serial.println(buf);
    return;
  }

  uint8_t raw;
  if (!encodeParameter(*param, value, raw)) return;
  queueCommand(EEPROM_WRITE, param->address, raw);
  Serial.print(F("Parameter write queued: PR"));
  Serial.print(pr);
  Serial.print('=');
  Serial.println(value);
#endif
}

// Parses the numeric part of "T<temp>" / "A<temp>". Returns false for junk or absurd values.
bool parseTemperatureCommand(const byte *payload, unsigned int length, float &value) {
  if (length < 2 || length > 7) return false;
  char text[8];
  const unsigned int count = length - 1;
  memcpy(text, payload + 1, count);
  text[count] = '\0';
  char *end = nullptr;
  value = strtof(text, &end);
  if (end == text || *end != '\0') return false;
  return value >= -100.0f && value <= 100.0f; // also rejects NaN
}

// Handles "<base>/cmd" (invalid commands are ignored) and the Home Assistant status topic
void callback(char *topic, byte *payload, unsigned int length) {
  if (strcmp(topic, haStatusTopic) == 0 || strcmp(topic, HA_DEFAULT_STATUS_TOPIC) == 0) {
    // Home Assistant (re)started: send the configs again, in case the broker lost them.
    // Published from loop(): the client buffer still holds this message.
    if (length == 6 && memcmp(payload, STATUS_ONLINE, 6) == 0) discoveryPending = true;
    return;
  }
  if (strcmp(topic, scanTopic) == 0) {
    // Read-only diagnostic dump. Only the exact payload "1" starts it; any other value is ignored.
    if (length == 1 && payload[0] == '1') scanPending = true;
    return;
  }
  if (strcmp(topic, regTopic) == 0) {
    // Raw register access. Addresses are hexadecimal; values are decimal unless prefixed 0x:
    //   R ram 21           read RAM 0x21
    //   R eeprom 8B        read EEPROM 0x8B
    //   W ram 58 90        write RAM 0x58 = 90 decimal (0x5A)
    //   W eeprom 7F 0x03   write EEPROM 0x7F = 0x03
    char buf[32];
    if (length == 0 || length >= sizeof(buf)) return;
    memcpy(buf, payload, length);
    buf[length] = '\0';

    char op = 0, area[8] = "", valueText[8] = "";
    unsigned int address = 0;
    const int fields = sscanf(buf, " %c %7s %x %7s", &op, area, &address, valueText);
    if (fields < 3 || address > 0xFF) return;

    uint8_t readOpcode;
    if (strcmp(area, "ram") == 0 || strcmp(area, "RAM") == 0) readOpcode = RAM_READ;
    else if (strcmp(area, "eeprom") == 0 || strcmp(area, "EEPROM") == 0) readOpcode = EEPROM_READ;
    else return;

    if (op == 'R' || op == 'r') {
      rawOpcode = readOpcode;
      rawAddress = (uint8_t)address;
      rawValue = 0;
      rawWrite = false;
      rawPending = true;
    } else if ((op == 'W' || op == 'w') && ALLOW_RAW_WRITES) {
      if (fields < 4) return;
      const bool isHex = valueText[0] == '0' && (valueText[1] == 'x' || valueText[1] == 'X');
      char *end = nullptr;
      const unsigned long value = strtoul(valueText, &end, isHex ? 16 : 10);
      if (end == valueText || *end != '\0' || value > 0xFF) return;
      rawOpcode = (uint8_t)(readOpcode + 0x80);
      rawAddress = (uint8_t)address;
      rawValue = (uint8_t)value;
      rawWrite = true;
      rawPending = true;
    }
    return;
  }
  if (strcmp(topic, paramSetTopic) == 0) {
    handleParameterSet(payload, length);
    return;
  }
  if (strcmp(topic, cmdTopic) != 0 || length == 0) return;
#if !ALLOW_STOVE_COMMANDS
  // Read-only build: ignore every stove command. Nothing is queued, so no setting can change.
  Serial.print(F("Command ignored (read-only build): "));
  Serial.println((const char *)payload);
  return;
#else
  const uint8_t arg = length > 1 ? payload[1] : 0;

  switch (payload[0]) {
    case 'O': // ON / OFF (only the first two characters matter)
      if (arg == 'N') {
#if ON_VIA_KEYPAD
        queueCommand(RAM_WRITE, stovePOnOffAddr, 0x5A, "ON");
#else
        queueCommand(RAM_WRITE, stoveStateAddr, 0x01, "ON");
#endif
      } else if (arg == 'F') {
        queueCommand(RAM_WRITE, stoveStateAddr, 0x00, "OFF");
      }
      break;
    case 'P': // P0-P5: flame power
      if (length == 2 && arg >= '0' && arg <= '5')
        queueCommand(EEPROM_WRITE, powerSetAddr, arg - '0');
      break;
    case 'F': // Fx is ignored: the room fan setting has no effect on this stove
      Serial.println(F("Fan command ignored (not supported on this stove)"));
      break;
    case 'T': { // T<temp>: room target temperature, stored in 0.5 °C steps (raw = °C × 2)
      float requested;
      if (!parseTemperatureCommand(payload, length, requested)) break;
      const int raw = constrain((int)lroundf(requested * 2.0f), TEMP_SET_MIN * 2, TEMP_SET_MAX * 2);
      queueCommand(EEPROM_WRITE, tempSetAddr, (uint8_t)raw);
      break;
    }
    case 'A': { // A<temp>: secondary "auto" target temperature, stored as whole °C
      float requested;
      if (!parseTemperatureCommand(payload, length, requested)) break;
      const int temp = constrain((int)lroundf(requested), TEMP_SET_MIN, TEMP_SET_MAX);
      queueCommand(EEPROM_WRITE, tempAutoSetAddr, (uint8_t)temp);
      break;
    }
    case 'E': // Error reset: same frame as OFF
      queueCommand(RAM_WRITE, stoveStateAddr, 0x00, "OFF");
      break;
  }
#endif // ALLOW_STOVE_COMMANDS
}

// ---------------------------------------------------------------------------------------------
// Home Assistant MQTT discovery
// ---------------------------------------------------------------------------------------------

#define STR_(x) #x
#define STR(x)  STR_(x)

// One retained discovery config per entity, on "<prefix>/<component>/pellet_stove_<id>/<object>/config".
// members holds the entity specific JSON members: "~" is replaced by the base topic, so every
// entity works on the topics listed at the top. publishDiscovery() adds the common members.
struct DiscoveryEntity {
  const char *component, *object, *members;
  bool stateOptions;    // Append the STOVE_STATES texts as "options" (enum sensor)
  bool alwaysAvailable; // No availability topic: the entity also works while offline
  // Constructor with defaults instead of default member initializers: the ESP32-C3 RISC-V
  // toolchain builds as C++11 here, where those would make the struct a non-aggregate.
  DiscoveryEntity(const char *component, const char *object, const char *members,
                  bool stateOptions = false, bool alwaysAvailable = false)
      : component(component), object(object), members(members),
        stateOptions(stateOptions), alwaysAvailable(alwaysAvailable) {}
};
const DiscoveryEntity DISCOVERY_ENTITIES[] = {
#if ALLOW_STOVE_COMMANDS
  // Thermostat card: on/off, target and ambient temperature, what the stove is doing.
  // Room fan control is intentionally not published: the stove ignores the F command on this map.
  {"climate", "thermostat",
   R"J("name":null,"icon":"mdi:fireplace","modes":["off","heat"],)J"
   R"J("mode_command_topic":"~/cmd","mode_command_template":"{{ 'ON' if value == 'heat' else 'OFF' }}",)J"
   R"J("mode_state_topic":"~/onoff","mode_state_template":"{{ 'heat' if value == 'ON' else 'off' }}",)J"
   R"J("temperature_command_topic":"~/cmd","temperature_command_template":"T{{ value }}",)J"
   R"J("temperature_state_topic":"~/tempset","current_temperature_topic":"~/ambtemp",)J"
   R"J("min_temp":)J" STR(TEMP_SET_MIN) R"J(,"max_temp":)J" STR(TEMP_SET_MAX)
   R"J(,"temp_step":0.5,"precision":0.5,"temperature_unit":"C",)J"
   R"J("action_topic":"~/state","action_template":"{{ {'Off': 'off', 'Start-up': 'preheating', )J"
   R"J('Pellet loading': 'preheating', 'Ignition': 'preheating', 'Running': 'heating'})J"
   R"J(.get(value, 'idle') }}")J"},
  // Room target temperature on its own, e.g. for entities cards and automations.
  // EEPROM 0x7D stores it in 0.5 °C steps, so the slider really resolves 0.5 °C.
  {"number", "target_temperature",
   R"J("name":"Target temperature","icon":"mdi:thermometer","device_class":"temperature",)J"
   R"J("unit_of_measurement":"°C","min":)J" STR(TEMP_SET_MIN) R"J(,"max":)J" STR(TEMP_SET_MAX)
   R"J(,"step":0.5,"mode":"slider","state_topic":"~/tempset","command_topic":"~/cmd",)J"
   R"J("command_template":"T{{ value }}")J"},
  // The old "target temperature" register (EEPROM 0x8B). It is a separate, whole-degree
  // setpoint; its exact meaning on the stove is not proven, hence the name.
  {"number", "target_temperature_auto",
   R"J("name":"Target temp auto?","icon":"mdi:thermometer","device_class":"temperature",)J"
   R"J("unit_of_measurement":"°C","min":)J" STR(TEMP_SET_MIN) R"J(,"max":)J" STR(TEMP_SET_MAX)
   R"J(,"step":1,"mode":"slider","state_topic":"~/tempsetauto","command_topic":"~/cmd",)J"
   R"J("command_template":"A{{ value }}")J"},
  // On/off, e.g. for schedulers and automations
  {"switch", "power",
   R"J("name":"Power","icon":"mdi:power","state_topic":"~/onoff","command_topic":"~/cmd",)J"
   R"J("payload_on":"ON","payload_off":"OFF")J"},
  // Flame power: level 0 is automatic
  {"select", "power_level",
   R"J("name":"Power level","icon":"mdi:fire","options":["Auto","1","2","3","4","5"],)J"
   R"J("state_topic":"~/power","value_template":"{{ 'Auto' if value == '0' else value }}",)J"
   R"J("command_topic":"~/cmd","command_template":"P{{ 0 if value == 'Auto' else value }}")J"},
  // Fan setting is shown read-only: writing Fx has no effect on this stove.
  {"sensor", "fan_setting",
   R"J("name":"Fan level","icon":"mdi:fan","state_topic":"~/fan",)J"
   R"J("state_class":"measurement","entity_category":"diagnostic")J"},
#else
  // Read-only build: no climate/switch/select/button entities, only sensors. The values that
  // used to be controls stay visible, but nothing can be sent to the stove.
  {"sensor", "target_temperature_setting",
   R"J("name":"Target temperature","icon":"mdi:thermometer","state_topic":"~/tempset",)J"
   R"J("device_class":"temperature","state_class":"measurement","unit_of_measurement":"°C",)J"
   R"J("suggested_display_precision":1)J"},
  {"sensor", "target_temperature_auto",
   R"J("name":"Target temp auto?","icon":"mdi:thermometer","state_topic":"~/tempsetauto",)J"
   R"J("device_class":"temperature","state_class":"measurement","unit_of_measurement":"°C",)J"
   R"J("suggested_display_precision":0)J"},
  {"sensor", "power_setting",
   R"J("name":"Power level","icon":"mdi:fire","state_topic":"~/power",)J"
   R"J("state_class":"measurement")J"},
  {"sensor", "fan_setting",
   R"J("name":"Fan level","icon":"mdi:fan","state_topic":"~/fan",)J"
   R"J("state_class":"measurement")J"},
#endif
  {"sensor", "state",
   R"J("name":"State","icon":"mdi:fire-alert","state_topic":"~/state","device_class":"enum")J",
   true},
  {"sensor", "ambient_temperature",
   R"J("name":"Ambient temperature","state_topic":"~/ambtemp","device_class":"temperature",)J"
   R"J("state_class":"measurement","unit_of_measurement":"°C","suggested_display_precision":1)J"},
  {"sensor", "fumes_temperature",
   R"J("name":"Fumes temperature","icon":"mdi:thermometer-high","state_topic":"~/fumetemp",)J"
   R"J("device_class":"temperature","state_class":"measurement","unit_of_measurement":"°C",)J"
   R"J("suggested_display_precision":0)J"},
  // Live extractor speed from RAM 0x42 / requested speed from RAM 0x37 (candidate registers,
  // values match the menu readings; raw × 10 rpm).
  {"sensor", "exhaust_rpm",
   R"J("name":"Exhaust fan speed","icon":"mdi:fan","state_topic":"~/exhaustrpm",)J"
   R"J("unit_of_measurement":"rpm","state_class":"measurement","suggested_display_precision":0)J"},
  {"sensor", "exhaust_rpm_setpoint",
   R"J("name":"Exhaust fan setpoint","icon":"mdi:fan-chevron-up","state_topic":"~/exhaustset",)J"
   R"J("unit_of_measurement":"rpm","state_class":"measurement",)J"
   R"J("entity_category":"diagnostic","suggested_display_precision":0)J"},
  // Error reset: same frame as OFF
#if ALLOW_STOVE_COMMANDS
  {"button", "error_reset",
   R"J("name":"Error reset","icon":"mdi:restart","command_topic":"~/cmd","payload_press":"E",)J"
   R"J("entity_category":"config")J"},
#endif
  // Board connected to the broker or not: the status topic itself, so never unavailable
  {"binary_sensor", "connection",
   R"J("name":"Connection","device_class":"connectivity","entity_category":"diagnostic",)J"
   R"J("state_topic":"~/status","payload_on":"online","payload_off":"offline")J",
   false, true},
};

// Payloads are streamed to the broker (beginPublish), so they don't need to fit the PubSubClient
// buffer (256 bytes). The longest one, the thermostat, takes about 1.3 kB.
char discoveryBuf[1536];
size_t discoveryLen; // >= sizeof(discoveryBuf) once the payload doesn't fit

// Appends to discoveryBuf, printf style
void appendDiscovery(const char *format, ...) {
  if (discoveryLen >= sizeof(discoveryBuf)) return;
  const size_t room = sizeof(discoveryBuf) - discoveryLen;
  va_list args;
  va_start(args, format);
  const int n = vsnprintf(discoveryBuf + discoveryLen, room, format, args);
  va_end(args);
  discoveryLen = (n < 0 || (size_t)n >= room) ? sizeof(discoveryBuf) : discoveryLen + n;
}

// Removes a retained discovery config (empty payload) published by an earlier firmware version
void clearDiscovery(const char *component, const char *object) {
  const char *prefix = ha_prefix[0] ? ha_prefix : HA_DEFAULT_PREFIX;
  char topic[sizeof(ha_prefix) + 80];
  snprintf(topic, sizeof(topic), "%s/%s/pellet_stove_%s/%s/config",
           prefix, component, deviceId, object);
  client.publish(topic, "", true);
}

// Publishes one entity per confirmed EEPROM parameter. Safety limits stay diagnostic sensors;
// every other parameter is an editable number entity. The values are the decoded menu values,
// not raw bytes, so HA shows 100 °C instead of 70 and 2800 rpm instead of 255.
void publishParameterDiscovery(const char *prefix) {
  char object[8];
  for (const StoveParameter &param : PARAMETERS) {
    snprintf(object, sizeof(object), "pr%02u", param.pr);
    const bool editable = !parameterIsSafety(param);
    const char *component = editable ? "number" : "sensor";

    // The first build published every parameter as a sensor. Remove that retained config when
    // the parameter becomes a number entity, otherwise HA keeps both entities.
    if (editable) clearDiscovery("sensor", object);

    discoveryLen = 0;
    appendDiscovery("{\"~\":\"%s\",\"unique_id\":\"pellet_stove_%s_%s\","
                    "\"availability_topic\":\"~/" TOPIC_STATUS "\","
                    "\"name\":\"PR%02u %s\","
                    "\"entity_category\":\"%s\","
                    "\"state_topic\":\"~/param/%s\"",
                    mqtt_topic, deviceId, object, param.pr, param.name,
                    editable ? "config" : "diagnostic", object);
    if (editable) {
      appendDiscovery(",\"command_topic\":\"~/" TOPIC_PARAM_SET "\","
                      "\"command_template\":\"pr%02u={{ value }}\","
                      "\"mode\":\"box\",\"min\":%.1f,\"max\":%.1f,\"step\":%.1f",
                      param.pr, parameterMin(param), parameterMax(param), parameterStep(param));
    }
    if (param.unit[0]) appendDiscovery(",\"unit_of_measurement\":\"%s\"", param.unit);
    if (param.deviceClass[0]) appendDiscovery(",\"device_class\":\"%s\"", param.deviceClass);
    if (param.unit[0] && !editable) appendDiscovery(",\"state_class\":\"measurement\"");
    appendDiscovery(",\"device\":{\"identifiers\":[\"pellet_stove_%s\"],\"name\":\"" HA_DEVICE_NAME "\","
                    "\"model\":\"Pellet Stove Control\",\"sw_version\":\"" FW_VERSION "\"},"
                    "\"origin\":{\"name\":\"Pellet-Stove-Control\",\"sw_version\":\"" FW_VERSION "\","
                    "\"support_url\":\"https://github.com/fabrizioromanelli/Pellet-Stove-Control\"}}",
                    deviceId);
    if (discoveryLen >= sizeof(discoveryBuf)) {
      Serial.print(F("Discovery config too long, skipped: "));
      Serial.println(object);
      continue;
    }

    char topic[sizeof(ha_prefix) + 80];
    snprintf(topic, sizeof(topic), "%s/%s/pellet_stove_%s/%s/config",
             prefix, component, deviceId, object);
    if (!client.beginPublish(topic, discoveryLen, true)) return; // Connection lost
    client.write((const uint8_t *)discoveryBuf, discoveryLen);
    client.endPublish();
  }
}

void publishDiscovery() {
  const char *prefix = ha_prefix[0] ? ha_prefix : HA_DEFAULT_PREFIX;
#if !ALLOW_STOVE_COMMANDS
  // Earlier firmware published these control entities as retained configs. Remove them,
  // otherwise Home Assistant keeps showing buttons that this read-only build ignores.
  clearDiscovery("climate", "thermostat");
  clearDiscovery("number", "target_temperature");
  clearDiscovery("number", "target_temperature_auto");
  clearDiscovery("switch", "power");
  clearDiscovery("select", "power_level");
  clearDiscovery("select", "fan_speed");
  clearDiscovery("button", "error_reset");
#else
  // The read-only build published plain sensors for the values that are controls again.
  clearDiscovery("sensor", "target_temperature_setting");
  clearDiscovery("sensor", "target_temperature_auto");
  clearDiscovery("sensor", "power_setting");
  // Fan speed used to be a select control; it does not work on this stove, so it is now a sensor.
  clearDiscovery("select", "fan_speed");
#endif
  for (const DiscoveryEntity &entity : DISCOVERY_ENTITIES) {
    discoveryLen = 0;
    appendDiscovery("{\"~\":\"%s\",\"unique_id\":\"pellet_stove_%s_%s\",%s%s",
                    mqtt_topic, deviceId, entity.object,
                    entity.alwaysAvailable ? "" : "\"availability_topic\":\"~/" TOPIC_STATUS "\",",
                    entity.members);
    if (entity.stateOptions) {
      appendDiscovery(",\"options\":[");
      for (size_t i = 0; i < sizeof(STOVE_STATES) / sizeof(STOVE_STATES[0]); i++)
        appendDiscovery("%s\"%s\"", i ? "," : "", STOVE_STATES[i].text);
      appendDiscovery("]");
    }
    appendDiscovery(",\"device\":{\"identifiers\":[\"pellet_stove_%s\"],\"name\":\"" HA_DEVICE_NAME "\","
                    "\"model\":\"Pellet Stove Control\",\"sw_version\":\"" FW_VERSION "\"},"
                    "\"origin\":{\"name\":\"Pellet-Stove-Control\",\"sw_version\":\"" FW_VERSION "\","
                    "\"support_url\":\"https://github.com/fabrizioromanelli/Pellet-Stove-Control\"}}",
                    deviceId);
    if (discoveryLen >= sizeof(discoveryBuf)) {
      Serial.print(F("Discovery config too long, skipped: "));
      Serial.println(entity.object);
      continue;
    }

    char topic[sizeof(ha_prefix) + 80];
    snprintf(topic, sizeof(topic), "%s/%s/pellet_stove_%s/%s/config",
             prefix, entity.component, deviceId, entity.object);
    if (!client.beginPublish(topic, discoveryLen, true)) return; // Connection lost
    client.write((const uint8_t *)discoveryBuf, discoveryLen);
    client.endPublish();
  }
  publishParameterDiscovery(prefix);
}

// ---------------------------------------------------------------------------------------------
// Connectivity
// ---------------------------------------------------------------------------------------------

// The MQTT settings, in CONFIG_FILE line order. New settings go at the end: the files saved by
// older firmware versions lack their lines, which are then read as empty.
struct ConfigField { char *value; size_t size; };
const ConfigField CONFIG_FIELDS[] = {
  {mqtt_server, sizeof(mqtt_server)},
  {mqtt_port,   sizeof(mqtt_port)},
  {mqtt_topic,  sizeof(mqtt_topic)},
  {mqtt_user,   sizeof(mqtt_user)},
  {mqtt_pass,   sizeof(mqtt_pass)},
  {ha_prefix,   sizeof(ha_prefix)},
};
const size_t CONFIG_FIELD_COUNT = sizeof(CONFIG_FIELDS) / sizeof(CONFIG_FIELDS[0]);

void loadConfig() {
  if (!LittleFS.exists(CONFIG_FILE)) return;
  File f = LittleFS.open(CONFIG_FILE, "r");
  if (!f) return;
  for (const ConfigField &field : CONFIG_FIELDS)
    copyTrimmed(field.value, f.readStringUntil('\n').c_str(), field.size);
  f.close();
}

void saveConfig() {
  File f = LittleFS.open(CONFIG_FILE, "w");
  if (!f) return;
  for (const ConfigField &field : CONFIG_FIELDS) f.println(field.value);
  f.close();
}

// Connects to WiFi. The config portal, which also asks for the MQTT settings (pre-filled with
// the saved ones), opens when no saved network is reachable or the MQTT settings are missing.
void setupWifi() {
  // Same order as CONFIG_FIELDS. The portal is an open access point, so the saved password is
  // never shown: an empty password field keeps it.
  WiFiManagerParameter fields[] = {
    {"server", "MQTT server",     mqtt_server, sizeof(mqtt_server) - 1},
    {"port",   "MQTT port",       mqtt_port,   sizeof(mqtt_port) - 1},
    {"topic",  "MQTT base topic", mqtt_topic,  sizeof(mqtt_topic) - 1},
    {"user",   "MQTT user",       mqtt_user,   sizeof(mqtt_user) - 1},
    {"pass",   "MQTT password (empty = keep the saved one)", "", sizeof(mqtt_pass) - 1,
     "type=\"password\""},
    {"haprefix", "Home Assistant discovery prefix (empty = " HA_DEFAULT_PREFIX ")",
     ha_prefix, sizeof(ha_prefix) - 1},
  };
  static_assert(sizeof(fields) / sizeof(fields[0]) == CONFIG_FIELD_COUNT, "one field per setting");

  // Firmware version: in the title of the portal pages and above the settings form
  WiFiManagerParameter versionInfo("<p>Pellet Stove Control, firmware v" FW_VERSION "</p>");

  WiFiManager wm; // Only needed here: released on return
  wm.setTitle(F("Pellet Stove Control v" FW_VERSION));
  wm.addParameter(&versionInfo); // Display only: no id, so nothing is read back from it
  for (WiFiManagerParameter &field : fields) wm.addParameter(&field);
  wm.setSaveParamsCallback([] { shouldSaveConfig = true; }); // On every form submit
  wm.setConnectTimeout(30);
  // Without a timeout the portal would wait forever, e.g. when the router is still booting
  // after a power cut: restart instead and try the saved network again
  wm.setConfigPortalTimeout(PORTAL_TIMEOUT_S);

  WiFi.mode(WIFI_STA);
  // Server and base topic are mandatory: ask for them even if the WiFi network is known
  // (e.g. boards updated from the firmware versions with hardcoded MQTT settings)
  const bool connected = mqtt_server[0] && mqtt_topic[0] ? wm.autoConnect(AP_NAME)
                                                         : wm.startConfigPortal(AP_NAME);

  for (size_t i = 0; i < CONFIG_FIELD_COUNT; i++) {
    const char *value = fields[i].getValue();
    if (CONFIG_FIELDS[i].value == mqtt_pass && !value[0]) continue; // Keep the saved password
    copyTrimmed(CONFIG_FIELDS[i].value, value, CONFIG_FIELDS[i].size);
  }
  if (shouldSaveConfig) saveConfig();

  if (!connected) {
    Serial.println(F("No WiFi, restarting"));
    ESP.restart();
  }
}

// Tries to connect to the broker for up to 30 s, every 5 s. Returns true once connected.
bool reconnect() {
  const unsigned long start = millis();
  do {
    Serial.print(F("Attempting MQTT connection..."));
    // A stable client id is essential: with a random one, a reconnect leaves the previous
    // session behind, and its delayed last will ("offline") can arrive after the new session
    // published "online", leaving the retained status wrong. With a fixed id the broker
    // disconnects the old session (publishing its will) before accepting the new one.
    char clientId[16];
    snprintf(clientId, sizeof(clientId), "PS-%s", deviceId);
    // Credentials are sent only when a user is configured. The broker publishes the last will
    // ("offline" on the status topic) when the board drops off.
    const char *user = mqtt_user[0] ? mqtt_user : nullptr;
    char statusTopic[sizeof(mqtt_topic) + sizeof("/" TOPIC_STATUS)];
    snprintf(statusTopic, sizeof(statusTopic), "%s/" TOPIC_STATUS, mqtt_topic);
    if (client.connect(clientId, user, user ? mqtt_pass : nullptr,
                       statusTopic, 0, true, STATUS_OFFLINE)) {
      Serial.println(F("connected"));
      client.subscribe(cmdTopic);
      client.subscribe(scanTopic);
      client.subscribe(regTopic);
      client.subscribe(paramSetTopic);
      client.subscribe(haStatusTopic);
      if (strcmp(haStatusTopic, HA_DEFAULT_STATUS_TOPIC) != 0) client.subscribe(HA_DEFAULT_STATUS_TOPIC);
      publish(TOPIC_STATUS, STATUS_ONLINE);
      return true;
    }
    Serial.print(F("failed, rc="));
    Serial.println(client.state());
    nonBlockingDelay(5000);
  } while (millis() - start < 30000);
  return false;
}

// ---------------------------------------------------------------------------------------------
// Web OTA: update the firmware from a browser, no USB cable needed
// ---------------------------------------------------------------------------------------------

// Upload page, served from flash. It posts the .bin to /update with a progress bar.
const char WEB_OTA_PAGE[] PROGMEM = R"HTML(<!DOCTYPE html>
<html><head><meta charset="utf-8"><title>Pellet Stove OTA</title>
<meta name="viewport" content="width=device-width,initial-scale=1">
<style>
 body{font-family:system-ui,sans-serif;max-width:34rem;margin:2rem auto;padding:0 1rem;color:#222}
 h1{font-size:1.3rem} .card{border:1px solid #ddd;border-radius:10px;padding:1.2rem}
 input[type=file]{margin:.8rem 0;width:100%}
 button{padding:.6rem 1.1rem;font-size:1rem;border:0;border-radius:8px;background:#0a7;color:#fff;cursor:pointer}
 button:disabled{opacity:.5;cursor:default}
 #bar{height:.5rem;background:#eee;border-radius:4px;overflow:hidden;margin-top:1rem;display:none}
 #fill{height:100%;width:0;background:#0a7;transition:width .15s}
 #msg{font-size:.9rem;color:#555;margin-top:.6rem;min-height:1.2em}
 code{background:#f2f2f2;padding:.1rem .3rem;border-radius:4px}
</style></head>
<body>
<h1>Pellet Stove &mdash; firmware update</h1>
<p><a href="/scan">Read all stove registers (read-only)</a></p>
<div class="card">
 <p>Select the compiled <code>firmware.bin</code>, usually
 <code>.pio/build/esp32-c3-usb/firmware.bin</code>. The board reboots when the upload ends.</p>
 <input id="f" type="file" accept=".bin,application/octet-stream">
 <button id="go" onclick="up()">Upload &amp; reboot</button>
 <div id="bar"><div id="fill"></div></div>
 <div id="msg"></div>
</div>
<script>
const up=()=>{
 var f=document.getElementById('f').files[0];
 if(!f){document.getElementById('msg').textContent='Choose a file first.';return;}
 var x=new XMLHttpRequest(), fd=new FormData();
 fd.append('update',f,f.name);
 x.upload.onprogress=(e)=>{
  if(e.lengthComputable){
   document.getElementById('bar').style.display='block';
   document.getElementById('fill').style.width=(e.loaded/e.total*100)+'%';
  }
 };
 x.onload=()=>{
  document.getElementById('msg').textContent=
   x.status===200?'Upload complete. The device is rebooting\u2026':'Upload failed ('+x.status+').';
 };
 x.onerror=()=>{document.getElementById('msg').textContent='Upload failed.';};
 document.getElementById('go').disabled=true;
 document.getElementById('msg').textContent='Uploading\u2026';
 x.open('POST','/update'); x.send(fd);
}
</script>
</body></html>)HTML";

// Set at UPLOAD_FILE_START: whether the current upload request carries valid credentials.
// Checking here (not only in the final handler) matters because the body is streamed before
// the final handler runs; without this an unauthenticated client could write to flash first.
bool webOtaAuthorized = false;

bool webOtaCheckAuth() {
  if (webServer.authenticate(OTA_USER, OTA_PASSWORD)) return true;
  webServer.requestAuthentication();
  return false;
}

void handleWebOtaRoot() {
  if (!webOtaCheckAuth()) return;
  webServer.sendHeader(F("Connection"), F("close"));
  webServer.send_P(200, PSTR("text/html"), WEB_OTA_PAGE);
}

// Read-only register map: the last full scan, shown in the browser. No write opcode is used.
const char WEB_SCAN_PAGE[] PROGMEM = R"HTML(<!DOCTYPE html>
<html><head><meta charset="utf-8"><title>Pellet Stove - register map</title>
<meta name="viewport" content="width=device-width,initial-scale=1">
<style>
 body{font-family:system-ui,sans-serif;margin:1.2rem;color:#222}
 h1{font-size:1.25rem;margin:.2rem 0 .6rem}
 .nav{font-size:.9rem;margin-bottom:.8rem}
 button{padding:.55rem 1rem;font-size:.95rem;border:0;border-radius:8px;background:#0a7;color:#fff;cursor:pointer}
 button:disabled{opacity:.5;cursor:default}
 #msg{font-size:.9rem;color:#555;margin:.6rem 0;min-height:1.2em}
 .wrap{display:flex;gap:2rem;flex-wrap:wrap}
 table{border-collapse:collapse;font:12px/1.25 ui-monospace,monospace}
 caption{font-weight:600;text-align:left;padding:.3rem 0}
 th,td{border:1px solid #ddd;padding:.18rem .28rem;text-align:right;min-width:2.1em}
 th{background:#f4f4f4;font-weight:600}
 td.miss{color:#bbb}
 td.zero{color:#999}
 td.set{background:#e8f7f0;font-weight:600}
 code{background:#f2f2f2;padding:.1rem .3rem;border-radius:4px}
 .params{margin-top:1.4rem}
 .params td.name{text-align:left;min-width:11em}
 .params td.val{text-align:left;min-width:7em}
 .params .note{color:#999;font-size:.85rem;font-weight:400}
</style></head>
<body>
<h1>Pellet Stove &mdash; read-only register map</h1>
<div class="nav"><a href="/">Firmware update</a></div>
<p>Reads all 256 RAM and 256 EEPROM addresses once, using only the two read opcodes.
Nothing is written to the stove. A pass takes about 2&ndash;3 minutes and pauses normal polling.
Values are merged into the last map: an address that times out keeps the value from an
earlier pass, so repeated scans fill any remaining gaps. A miss is retried twice before the
address is skipped, so one pass takes about 2&ndash;3 minutes.
Cells show the decimal value; <code>&middot;</code> means not seen yet, green marks 1&ndash;254,
grey marks 0 and 255. The decoded table at the bottom applies the known
<code>PR01</code>&ndash;<code>PR55</code> addresses and scaling rules.</p>
<p><button id="go" onclick="start()">Start read-only scan</button>
<button id="clear" onclick="clearMap()">Clear map</button>
<a href="/scan.json">Download JSON</a>
<span id="msg">Loading&hellip;</span></p>
<div class="wrap"><div id="ram"></div><div id="eeprom"></div></div>
<div id="params"></div>
<script>
const H=[...Array(16)].map((_,i)=>i.toString(16).toUpperCase());
// PR number, name, EEPROM address, decode kind, unit suffix, note
const P=[
[1,'Ignition timeout',0x00,'raw',' s',''],
[2,'Start-up time',0x01,'raw',' s',''],
[3,'Cleaning interval',0x02,'raw',' min',''],
[4,'Ignition pellet feed',0x03,'x10','',''],
[5,'Start-up pellet feed',0x04,'x10','',''],
[6,'Pellet feed P1',0x05,'x10','',''],
[7,'Pellet feed P5',0x06,'x10','','list says 0.5'],
[8,'Exhaust RPM cleaning',0x07,'rpm',' rpm',''],
[9,'Pellet feed cleaning',0x08,'x10','',''],
[10,'Shutdown temperature',0x09,'temp',' \u00B0C',''],
[11,'Alarm delay',0x0A,'x10',' min',''],
[12,'Cleaning duration',0x0B,'raw',' s',''],
[13,'Minimum temperature',0x0C,'temp',' \u00B0C',''],
[14,'Maximum temperature',0x0D,'temp',' \u00B0C',''],
[15,'Fan temperature',0x0E,'temp',' \u00B0C',''],
[16,'Exhaust RPM ignition',0x0F,'rpm',' rpm',''],
[17,'Exhaust RPM start-up',0x10,'rpm',' rpm',''],
[18,'Exhaust RPM P1',0x11,'rpm',' rpm',''],
[19,'Exhaust RPM P5',0x12,'rpm',' rpm',''],
[20,'Room fan P1',0x13,'fan',' U',''],
[21,'Room fan P5',0x14,'fan',' U',''],
[38,'Re-ignition delay',0x25,'raw',' s',''],
[39,'Exhaust fan shutdown',0x26,'raw','',''],
[40,'Pre-loading time',0x27,'raw',' s',''],
[41,'Flame detection timeout',0x28,'raw',' s',''],
[42,'Exhaust RPM pre-loading',0x29,'rpm',' rpm',''],
[43,'Temperature differential',0x2A,'half',' \u00B0C',''],
[44,'Automatic mode delay',0x2B,'x10',' min',''],
[45,'Power change time',0x2C,'raw',' s',''],
[46,'Remote control',0x2D,'raw','',''],
[47,'Keyboard lock',0x2E,'raw','',''],
[48,'Power failure recovery',0x2F,'raw',' s',''],
[54,'Pellet correction',0x35,'corr','','raw = menu + 9'],
[55,'Exhaust fan correction',0x36,'corr','','raw = menu + 9']
];
const dec=(v,k)=>{
 if(k==='temp') return v+30;
 if(k==='rpm') return (v+25)*10;
 if(k==='fan') return (v+12)*5;
 if(k==='x10') return (v/10).toFixed(1);
 if(k==='half') return (v/2).toFixed(1);
 if(k==='corr') return v-9;
 return v;
};
const params=(values)=>{
 var h='<table class="params"><caption>Decoded EEPROM configuration (read-only)</caption>'+
 '<tr><th>PR</th><th>Parameter</th><th>Addr</th><th>Raw</th><th>Value</th></tr>';
 for(var i=0;i<P.length;i++){
  var p=P[i],v=values?values[p[2]]:-1;
  var name=p[1]+(p[5]?' <span class="note">('+p[5]+')</span>':'');
  var val=(v<0)?'&middot;':dec(v,p[3])+p[4];
  h+='<tr><td>'+p[0]+'</td><td class="name">'+name+'</td><td>0x'+
     p[2].toString(16).toUpperCase().padStart(2,'0')+'</td><td>'+
     (v<0?'&middot;':v)+'</td><td class="val">'+val+'</td></tr>';
 }
 h+='</table><p class="note">Temperature = raw + 30 &deg;C &middot; exhaust RPM = (raw + 25) &times; 10 &middot; '+
    'room fan = (raw + 12) &times; 5 &middot; feed/delay = raw / 10 &middot; correction = raw &minus; 9. '+
    'Run a scan to fill these values.</p>';
 return h;
};
const table=(title,values)=>{
 var h='<table><caption>'+title+'</caption><tr><th></th>'+H.map(x=>'<th>'+x+'</th>').join('')+'</tr>';
 for(var r=0;r<16;r++){
  h+='<tr><th>'+(r*16).toString(16).toUpperCase().padStart(2,'0')+'</th>';
  for(var c=0;c<16;c++){
   var i=r*16+c, v=values?v[i]:-1;
   var cls=v<0?'miss':(v===0||v===255?'zero':'set');
   h+='<td class="'+cls+'">'+(v<0?'&middot;':v)+'</td>';
  }
  h+='</tr>';
 }
 return h+'</table>';
};
const refresh=async()=>{
 try{
  var r=await fetch('/scan.json',{cache:'no-store'});
  var d=await r.json();
  document.getElementById('ram').innerHTML=table('RAM ('+d.ramCount+'/256 known, '+d.ramPass+' this pass)',d.ram);
  document.getElementById('eeprom').innerHTML=table('EEPROM ('+d.eepCount+'/256 known, '+d.eepPass+' this pass)',d.eeprom);
  document.getElementById('params').innerHTML=params(d.eeprom);
  var m=document.getElementById('msg');
  if(d.running) m.textContent='Scanning\u2026';
  else if(d.age<0) m.textContent='No scan yet.';
  else m.textContent='Last scan finished '+d.age+' s ago.';
  document.getElementById('go').disabled=d.running;
  return d.running;
 }catch(e){
  document.getElementById('msg').textContent='Cannot reach the board.';
  return false;
 }
};
const start=async()=>{
 document.getElementById('go').disabled=true;
 document.getElementById('msg').textContent='Starting\u2026';
 try{await fetch('/scan/start',{method:'POST'});}catch(e){}
};
const clearMap=async()=>{
 document.getElementById('msg').textContent='Clearing\u2026';
 try{await fetch('/scan/clear',{method:'POST'});}catch(e){}
 refresh();
};
const loop=async()=>{
 var running=await refresh();
 setTimeout(loop,running?2000:5000);
};
loop();
</script>
</body></html>)HTML";

void handleWebScanPage() {
  if (!webOtaCheckAuth()) return;
  webServer.sendHeader(F("Connection"), F("close"));
  webServer.send_P(200, PSTR("text/html"), WEB_SCAN_PAGE);
}

void handleWebScanStart() {
  if (!webOtaCheckAuth()) return;
  if (scanRunning || scanPending) {
    webServer.send(409, PSTR("text/plain"), PSTR("busy"));
    return;
  }
  scanPending = true; // loop() starts the dump
  webServer.send(200, PSTR("text/plain"), PSTR("started"));
}

void handleWebScanClear() {
  if (!webOtaCheckAuth()) return;
  if (scanRunning || scanPending) {
    webServer.send(409, PSTR("text/plain"), PSTR("busy"));
    return;
  }
  for (unsigned int i = 0; i < 256; i++) ramMap[i] = eepMap[i] = -1;
  scanRamCount = scanEepCount = scanPassRam = scanPassEep = 0;
  lastScanMillis = 0;
  webServer.send(200, PSTR("text/plain"), PSTR("cleared"));
}

void handleWebScanJson() {
  if (!webOtaCheckAuth()) return;
  static char json[4096];
  char *p = json;
  size_t left = sizeof(json);
  const long age = lastScanMillis ? (long)((millis() - lastScanMillis) / 1000) : -1;

  int n = snprintf(p, left, "{\"running\":%s,\"age\":%ld,\"ramCount\":%u,\"eepCount\":%u,"
                   "\"ramPass\":%u,\"eepPass\":%u,\"ram\":[",
                   scanRunning ? "true" : "false", age, scanRamCount, scanEepCount,
                   scanPassRam, scanPassEep);
  if (n < 0 || (size_t)n >= left) goto fail;
  p += n; left -= n;
  for (int i = 0; i < 256; i++) {
    n = snprintf(p, left, "%s%d", i ? "," : "", ramMap[i]);
    if (n < 0 || (size_t)n >= left) goto fail;
    p += n; left -= n;
  }
  n = snprintf(p, left, "],\"eeprom\":[");
  if (n < 0 || (size_t)n >= left) goto fail;
  p += n; left -= n;
  for (int i = 0; i < 256; i++) {
    n = snprintf(p, left, "%s%d", i ? "," : "", eepMap[i]);
    if (n < 0 || (size_t)n >= left) goto fail;
    p += n; left -= n;
  }
  n = snprintf(p, left, "]}");
  if (n < 0 || (size_t)n >= left) goto fail;

  webServer.sendHeader(F("Connection"), F("close"));
  webServer.sendHeader(F("Cache-Control"), F("no-store"));
  webServer.send(200, PSTR("application/json"), json);
  return;

fail:
  webServer.send(500, PSTR("text/plain"), PSTR("JSON too long"));
}

void handleWebOtaUpload() {
  HTTPUpload &upload = webServer.upload();
  if (upload.status == UPLOAD_FILE_START) {
    webOtaAuthorized = webServer.authenticate(OTA_USER, OTA_PASSWORD);
    if (!webOtaAuthorized) {
      Serial.println(F("Web OTA: unauthorized upload rejected"));
      return;
    }
    Serial.print(F("Web OTA: "));
    Serial.println(upload.filename);
    if (!Update.begin(UPDATE_SIZE_UNKNOWN)) Update.printError(Serial);
  } else if (!webOtaAuthorized) {
    return; // Discard chunks of a rejected upload
  } else if (upload.status == UPLOAD_FILE_WRITE) {
    if (Update.write(upload.buf, upload.currentSize) != upload.currentSize) Update.printError(Serial);
  } else if (upload.status == UPLOAD_FILE_END) {
    if (Update.end(true)) {
      Serial.print(F("Web OTA complete: "));
      Serial.print(upload.totalSize);
      Serial.println(F(" bytes"));
    } else {
      Update.printError(Serial);
    }
  }
}

void handleWebOtaDone() {
  if (!webOtaAuthorized) {
    webServer.requestAuthentication();
    return;
  }
  const bool ok = !Update.hasError();
  webServer.sendHeader(F("Connection"), F("close"));
  webServer.send(200, PSTR("text/plain"), ok ? PSTR("OK, rebooting") : PSTR("FAIL"));
  if (ok) {
    delay(500);
    ESP.restart();
  }
}

void setupWebOta() {
  webServer.on("/", HTTP_GET, handleWebOtaRoot);
  webServer.on("/scan", HTTP_GET, handleWebScanPage);
  webServer.on("/scan.json", HTTP_GET, handleWebScanJson);
  webServer.on("/scan/start", HTTP_POST, handleWebScanStart);
  webServer.on("/scan/clear", HTTP_POST, handleWebScanClear);
  webServer.on("/update", HTTP_POST, handleWebOtaDone, handleWebOtaUpload);
  webServer.onNotFound([]() {
    if (!webOtaCheckAuth()) return;
    webServer.send(404, PSTR("text/plain"), PSTR("Not found"));
  });
  webServer.begin();
  Serial.print(F("Web OTA ready at http://"));
  Serial.print(WiFi.localIP());
  Serial.println('/');
}

// ---------------------------------------------------------------------------------------------

void setup() {
  pinMode(ENABLE_RX, OUTPUT);
  digitalWrite(ENABLE_RX, HIGH); // Receiver disabled until a reply is expected
  Serial.begin(115200);
  Serial.println(F("\nPellet Stove Control v" FW_VERSION));
  // Hardware UART1, 1200 baud 8N2, non-inverted: same framing as the original software serial.
  StoveSerial.begin(1200, SERIAL_8N2, RX_PIN, TX_PIN);
  // Keep the RX pad high while the receiver is disabled (the optocoupler output floats),
  // so it does not pick up noise. Harmless if the interface board already has a pull-up.
  pinMode(RX_PIN, INPUT_PULLUP);

  const bool fsMounted = LittleFS.begin(true); // Formats the partition on first use
  if (fsMounted) loadConfig();
  else Serial.println(F("LittleFS not available: MQTT settings won't be saved"));

  setupWifi();

  // OTA host name: the base topic, without the '/' host names can't contain
  char hostname[sizeof(mqtt_topic)];
  strlcpy(hostname, mqtt_topic[0] ? mqtt_topic : AP_NAME, sizeof(hostname));
  for (char *p = hostname; *p; p++) if (*p == '/') *p = '_';
  ArduinoOTA.setHostname(hostname);
  ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.begin();
  for (unsigned int i = 0; i < 256; i++) ramMap[i] = eepMap[i] = -1; // "no scan yet"
  setupWebOta();

  uint8_t mac[6];
  WiFi.macAddress(mac);
  snprintf(deviceId, sizeof(deviceId), "%02x%02x%02x%02x%02x%02x",
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  snprintf(cmdTopic, sizeof(cmdTopic), "%s/" TOPIC_CMD, mqtt_topic);
  snprintf(scanTopic, sizeof(scanTopic), "%s/" TOPIC_SCAN, mqtt_topic);
  snprintf(regTopic, sizeof(regTopic), "%s/" TOPIC_REG, mqtt_topic);
  snprintf(paramSetTopic, sizeof(paramSetTopic), "%s/" TOPIC_PARAM_SET, mqtt_topic);
  snprintf(haStatusTopic, sizeof(haStatusTopic), "%s/status",
           ha_prefix[0] ? ha_prefix : HA_DEFAULT_PREFIX);

  client.setServer(mqtt_server, atoi(mqtt_port));
  client.setCallback(callback);
}

void loop() {
  if (!client.connected() && reconnect()) {
    discoveryPending = true; // Refresh the discovery configs...
    pollPending = true;      // ...and every topic
  }
  client.loop(); // Delivers MQTT messages to callback()
  ArduinoOTA.handle();
  webServer.handleClient(); // Serves the firmware update page

  if (discoveryPending && client.connected()) {
    discoveryPending = false;
    publishDiscovery();
  }

  if (scanPending) {
    scanPending = false;
    scanAllRegisters(); // Read-only: sends no writes, so stove settings stay untouched
  }

  sendQueuedCommands();
  processRawRegister();

  const unsigned long period = fastPollsLeft ? FAST_UPDATE_PERIOD : UPDATE_PERIOD;
  if (client.connected() && (pollPending || millis() - lastPollMillis > period)) {
    pollPending = false;
    lastPollMillis = millis();
    if (fastPollsLeft) fastPollsLeft--;
    pollStove();
  }
}
