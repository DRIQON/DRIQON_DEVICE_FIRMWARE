#ifndef DRIQON_CONFIG_H
#define DRIQON_CONFIG_H

// ============================================================
// config.h — pin map, timing constants, device identity
// Pulled out of the monolithic .ino so all tunable numbers
// (pins, intervals, timeouts) live in one place.
// ============================================================

// ============================================================
// PIN DEFINITIONS (ESP8266 remap — see note C above)
// ============================================================

// Using raw GPIO numbers instead of D1/D3/D5/D6/D7 labels so this
// compiles regardless of which ESP8266 board variant is selected
// in Tools -> Board (the D-labels only exist for NodeMCU/Wemos
// variants; "Generic ESP8266 Module" doesn't define them).
#define button      0    // GPIO0  = D3 on NodeMCU/Wemos (was 4)
#if !defined(DRIQON_DEVICE_4_NODE)
#define buzzer      14   // GPIO14 = D5 on NodeMCU/Wemos (was 5)
#endif
#if defined(DRIQON_DEVICE_MOTION_SENSOR)
#define Blue_led    12   // GPIO12 = D6; GPIO4 is reserved for the motion sensor
#elif defined(DRIQON_DEVICE_4_NODE)
#define Blue_led    4    // GPIO4 = D2; blue status LED
#else
#define Blue_led    4    // GPIO4 = D2 on NodeMCU/Wemos
#endif
#define red_led     13  // GPIO13 = D7 on NodeMCU/Wemos (was 3)
#define relay       5    // GPIO5  = D1 on NodeMCU/Wemos (was 6)
#if defined(DRIQON_DEVICE_4_NODE)
#define relay2      12   // GPIO12 = D6
#define relay3      13   // GPIO13 = D7
#define relay4      14   // GPIO14 = D5
#endif
#define motion_sensor_pin 4 // GPIO4 = D2 on NodeMCU/Wemos; PIR OUT (motion_sensor only)

// WS2811 addressable strip defaults for pixels_light builds. Override
// with -DDRIQON_PIXELS_DATA_PIN=<GPIO> and -DDRIQON_PIXELS_COUNT=<count>
// in the corresponding PlatformIO environment when wiring differs.
#ifndef DRIQON_PIXELS_DATA_PIN
#define DRIQON_PIXELS_DATA_PIN 5 // GPIO5 = D1; relay pin is unused in pixels_light builds
#endif
#ifndef DRIQON_PIXELS_COUNT
#define DRIQON_PIXELS_COUNT 30
#endif

// ============================================================
// BUTTON SETTINGS
// ============================================================

// FIX (2026-09-26): raised from 5000 to 10000ms per request, and
// this value is now used by a raw-pin-polling watchdog instead of
// an interrupt-dependent one — see buttonWatchdog() below.
const unsigned long BUTTON_RESET_TIME = 10000;
const unsigned long BUTTON_DEBOUNCE_TIME = 50;
// Ignore brief HIGH glitches while a long press is in progress. GPIO0
// and physical switch contacts can momentarily bounce during a hold.
const unsigned long BUTTON_RELEASE_DEBOUNCE_TIME = 200;

// The physical button is interrupt-driven so it does not depend on
// loop() being available during HTTP/MQTT/OTA operations. These
// flags/timers are used ONLY for the short-press relay toggle now;
// the long-press emergency reset no longer depends on any of them
// (see buttonWatchdog()).
volatile bool buttonPressedISR = false;
volatile bool buttonRelayEvent = false;
volatile bool buttonLongPressDetected = false;
volatile uint32_t buttonPressStartISR = 0;
volatile uint32_t lastButtonInterruptMicros = 0;
volatile bool buttonInputArmed = false;

// Ignore GPIO0 boot transients. GPIO0 is also the ESP8266 boot strap pin,
// so it can briefly appear LOW during reset even when the user never
// pressed the physical button. The button becomes active shortly after boot.
const uint32_t BUTTON_BOOT_GUARD_TIME = 3000;

Ticker buttonWatchdogTicker;

// RTC marker used to remember an emergency factory reset before
// ESP.restart(). Offset 32 is outside the first 32 RTC blocks used
// by the ESP8266 OTA bootloader.
const uint32_t EMERGENCY_RESET_MAGIC = 0x44525152UL;
const uint32_t EMERGENCY_RESET_RTC_OFFSET = 32;
uint32_t emergencyResetRTCValue = 0;

// FIX (2026-09-26): state for the new raw-pin-polling emergency
// reset watchdog. Entirely independent of the ISR/debounce state
// above — see buttonWatchdog().
unsigned long resetHoldStartMillis = 0;
bool resetHoldActive = false;
unsigned long resetReleaseStartMillis = 0;
volatile bool resetTriggered = false;

// FIX (2026-09-29): the Ticker callback (buttonWatchdog) only sets
// this flag when the hold threshold is reached. All the actual
// work — clearing credentials, waiting for release, restarting —
// happens in loop() when it sees this flag, not inside the Ticker
// callback itself. See the notes on buttonWatchdog() and
// performEmergencyReset() for why.
volatile bool emergencyResetRequested = false;

// FIX (2026-09-26 v2): true while the reset watchdog is driving the
// blue LED directly (button is currently held down). While this is
// true, updateBlueLED()'s normal WiFi/MQTT/relay-based LED logic is
// skipped so the two don't fight over the same pin.
volatile bool resetLedOverrideActive = false;

// ============================================================
// LED SETTINGS
// ============================================================

const unsigned long LED_BLINK_INTERVAL = 500;
const unsigned long LED_FAST_BLINK_INTERVAL = 150;
const unsigned long LED_SLOW_BLINK_INTERVAL = 1000;

unsigned long previousLedMillis = 0;
bool ledState = LOW;

// ============================================================
// WIFI SETTINGS
// ============================================================

const unsigned long WIFI_RECONNECT_INTERVAL = 10000;
const unsigned long WIFI_RECOVERY_AP_TIMEOUT = 120000;

unsigned long lastWiFiReconnectAttempt = 0;
unsigned long wifiRecoveryStart = 0;

bool provisioningAPStarted = false;

// ============================================================
// mDNS SETTINGS
// ============================================================
// After the ESP joins the home WiFi network, it advertises itself
// as <MDNS_HOSTNAME_PREFIX><deviceID>.local (e.g. driqon-a1b2c3d4e5f6.local)
// so the mobile app — now also on the home network — can find it
// without needing its IP address, to send the provisioning key via
// POST /provision. See startDeviceMDNS() in wifi_provisioning.h.
const char* MDNS_HOSTNAME_PREFIX = "driqon-";
bool mdnsStarted = false;

// ============================================================
// TIME / NTP SETTINGS
// ============================================================

// BearSSL certificate validation (setTrustAnchors) checks the
// cert's validity window against the device clock, so the clock
// must be synced via NTP before the first MQTT/TLS connect
// attempt — see FIX note at top of file.
bool timeSynced = false;

// ============================================================
// MQTT SETTINGS
// ============================================================

const unsigned long MQTT_RECONNECT_INTERVAL = 5000;

unsigned long lastMQTTReconnectAttempt = 0;

const unsigned long MQTT_BOOTSTRAP_INTERVAL = 10000;
unsigned long lastMQTTBootstrapAttempt = 0;
unsigned int mqttConnectFailures = 0;

// Authentication recovery is limited to three backend requests per
// sequence, with a cooldown between requests. A successful MQTT login
// resets the sequence.
const unsigned long MQTT_CREDENTIAL_RECOVERY_COOLDOWN = 60000;
const unsigned int MQTT_CREDENTIAL_RECOVERY_MAX_ATTEMPTS = 3;
unsigned long lastMQTTCredentialRecoveryAttempt = 0;
unsigned int mqttCredentialRecoveryAttempts = 0;
bool mqttCredentialRecoveryPending = false;

// FIX (2026-09-23): grace period after WiFi connects during
// provisioning, before the device starts calling the MQTT
// credential bootstrap endpoint. Gives the mobile app time to
// finish registering the device with the backend first, instead
// of racing it with an immediate bootstrap request.
const unsigned long MQTT_BOOTSTRAP_GRACE_PERIOD = 15000;
unsigned long bootstrapGraceStartMillis = 0;
bool bootstrapGraceActive = false;

// Prevent repeated credential warnings from filling Serial Monitor.
unsigned int mqttCredentialWarningCount = 0;
const unsigned int MQTT_CREDENTIAL_WARNING_LIMIT = 2;

// Motion sensor: wait for a continuous LOW period before publishing clear.
const unsigned long MOTION_CLEAR_DELAY = 30000;

// ============================================================
// DEVICE INFORMATION
// ============================================================

#if defined(DRIQON_DEVICE_4_NODE)
#define DRIQON_IS_MOTION_SENSOR 0
#define DRIQON_IS_PIXELS_LIGHT 0
#define DRIQON_IS_4_NODE 1
const char* DEVICE_TYPE = "4_node";
#elif defined(DRIQON_DEVICE_MOTION_SENSOR)
#define DRIQON_IS_MOTION_SENSOR 1
const char* DEVICE_TYPE = "motion_sensor";
#define DRIQON_IS_PIXELS_LIGHT 0
#define DRIQON_IS_4_NODE 0
#elif defined(DRIQON_DEVICE_PIXELS_LIGHT)
#define DRIQON_IS_MOTION_SENSOR 0
#define DRIQON_IS_PIXELS_LIGHT 1
const char* DEVICE_TYPE = "pixels_light";
#define DRIQON_IS_4_NODE 0
#else
#define DRIQON_IS_MOTION_SENSOR 0
#define DRIQON_IS_PIXELS_LIGHT 0
const char* DEVICE_TYPE = "single_node";
#define DRIQON_IS_4_NODE 0
#endif

const char* FIRMWARE_VERSION = "1.0.18";

const char* HARDWARE_VERSION = "1.0";

// ============================================================
// OTA STATE
// ============================================================

volatile bool otaInProgress = false;

#endif // DRIQON_CONFIG_H
