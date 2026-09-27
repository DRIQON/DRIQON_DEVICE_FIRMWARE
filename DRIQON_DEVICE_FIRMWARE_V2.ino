/*
  ============================================================
  DRIQON SMART PLUG — ESP8266 PORT
  ============================================================

  Converted from the ESP32 version. All feature logic is
  unchanged:

  1. WiFi provisioning from mobile application
  2. WiFi credentials stored permanently
  3. 5-second button press resets WiFi credentials
  4. Short button press toggles relay
  5. Physical button works even when WiFi/MQTT/backend are down
  6. Blue LED blinks continuously when WiFi or MQTT is down
  7. Blue LED solid ON/OFF tied to relay state when connected
  8. MQTT reconnect is NON-BLOCKING
  9. WiFi reconnect is NON-BLOCKING
 10. Relay state survives reboot
 11. HTTP OTA firmware update
 12. Firmware version reporting
 13. OTA update triggered through MQTT

  ------------------------------------------------------------
  ESP8266 CONVERSION NOTES (read before flashing):
  ------------------------------------------------------------

  A) LIBRARIES
     - WiFi.h            -> ESP8266WiFi.h
     - WebServer.h       -> ESP8266WebServer.h
     - HTTPClient.h      -> ESP8266HTTPClient.h
     - WiFiClientSecure  -> BearSSL::WiFiClientSecure
                            (from WiFiClientSecureBearSSL.h)
     - Update.h          -> Updater.h (same global `Update`
                            object / API, different header name)
     - Preferences.h     -> ESP8266 has no NVS/Preferences
                            library. Replaced with a small
                            LittleFS-backed shim class below
                            named `Preferences` that exposes the
                            SAME begin/putString/getString/
                            putBool/getBool/remove/end API, so
                            none of the calling code had to
                            change.

  B) CA CERTIFICATE LOADING
     ESP32's `wifiClient.setCACert(pem)` doesn't exist on
     ESP8266. BearSSL uses a `BearSSL::X509List` object plus
     `setTrustAnchors()`. certificate.h can keep the exact same
     PEM string (`mqtt_ca_cert`) — only the loading call changed.

  C) PIN REMAP (IMPORTANT — you must rewire the hardware)
     ESP8266 does NOT have GPIO6/GPIO7 (used internally for
     flash) and has far fewer usable GPIOs than ESP32, so the
     original pins (4, 5, 7, 3, 6) cannot be reused as-is.
     New mapping (NodeMCU / Wemos D1 mini silkscreen labels):

         button    : D3  (GPIO0)   -- was 4
         buzzer    : D5  (GPIO14)  -- was 5
         Blue_led  : D6  (GPIO12)  -- was 7
         red_led   : D7  (GPIO13)  -- was 3
         relay     : D1  (GPIO5)   -- was 6

     Avoided on purpose: GPIO6-11 (flash, unusable), GPIO15/D8
     (must be LOW at boot), GPIO2/D4 (onboard LED / must be HIGH
     at boot). If your board layout needs different pins, only
     the `#define` block below needs to change.

  D) WiFi.encryptionType() RETURN VALUES DIFFER
     ESP32 uses WIFI_AUTH_OPEN. ESP8266 uses ENC_TYPE_NONE.
     scannedWiFi() was updated accordingly — this is a REQUIRED
     fix, not just a style change, or the sketch won't compile.

  E) EVERYTHING ELSE
     Button debounce, LED blink, relay toggle, MQTT reconnect
     (non-blocking, never uses `while(!client.connected())`),
     WiFi reconnect (non-blocking), OTA flow, MQTT topics,
     provisioning HTTP server routes, and JSON handling are
     UNCHANGED in logic — only the includes/types needed to
     compile on ESP8266 were touched.

  FIX (2026-09-16): BearSSL::WiFiClientSecure::setTrustAnchors()
  performs real X.509 validation, which checks the cert's
  notBefore/notAfter dates against the device's current clock —
  same issue as the ESP32 build. On cold boot the ESP8266's
  clock starts at the Unix epoch (Jan 1 1970), long before any
  real certificate's validity window, so the TLS handshake fails
  validation and PubSubClient reports a connect failure (state
  -2, MQTT_CONNECT_FAILED) even though WiFi and the broker are
  both fine. Added syncTime() (NTP via configTime, BearSSL's
  usual pairing) and setX509Time() on the client, called once
  right before the first MQTT connect attempt.
  ------------------------------------------------------------
*/


// ============================================================
// LIBRARIES
// ============================================================

#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ArduinoJson.h>
#include <LittleFS.h>

#include <WiFiClientSecureBearSSL.h>
#include <WiFiClient.h>
#include <ESP8266HTTPClient.h>

#include <Updater.h>

#include <PubSubClient.h>

#include <time.h>
#include <Ticker.h>

//#include "production_certificate.h"

#include "certificate.h"

// ============================================================
// MQTT BROKER CA CERTIFICATE
// ============================================================
// The CA certificate is stored in certificate.h.
// certificate.h must define: const char* mqtt_ca_cert
// (same PEM string works on both ESP32 and ESP8266 — only the
// loading API differs, handled in setup() below)
// ============================================================

// ============================================================
// PREFERENCES COMPATIBILITY SHIM
// ============================================================
// ESP32's Preferences (NVS) library has no ESP8266 equivalent.
// This shim keeps the EXACT same call pattern used everywhere
// in this sketch (begin -> put/get -> end), backed by a small
// JSON file per namespace on LittleFS, so no other function in
// this file had to change its Preferences calls.
// ============================================================

class Preferences
{
public:
    bool begin(const char* namespaceName, bool readOnly = false)
    {
        if (!fsMounted)
        {
            fsMounted = LittleFS.begin();
        }

        _path = String("/") + namespaceName + ".json";
        _readOnly = readOnly;

        _doc.clear();

        if (LittleFS.exists(_path))
        {
            File f = LittleFS.open(_path, "r");

            if (f)
            {
                DeserializationError err = deserializeJson(_doc, f);
                f.close();

                if (err)
                {
                    _doc.clear();
                }
            }
        }

        return true;
    }

    void end()
    {
        if (!_readOnly)
        {
            File f = LittleFS.open(_path, "w");

            if (f)
            {
                serializeJson(_doc, f);
                f.close();
            }
        }
    }

    void putString(const char* key, const String& value)
    {
        _doc[key] = value;
    }

    String getString(const char* key, const String& defaultValue = "")
    {
        return _doc[key] | defaultValue;
    }

    void putBool(const char* key, bool value)
    {
        _doc[key] = value;
    }

    bool getBool(const char* key, bool defaultValue = false)
    {
        return _doc[key] | defaultValue;
    }

    void remove(const char* key)
    {
        _doc.remove(key);
    }

private:
    static bool fsMounted;
    String _path;
    bool _readOnly = false;
    JsonDocument _doc;
};

bool Preferences::fsMounted = false;


// ============================================================
// PIN DEFINITIONS (ESP8266 remap — see note C above)
// ============================================================

// Using raw GPIO numbers instead of D1/D3/D5/D6/D7 labels so this
// compiles regardless of which ESP8266 board variant is selected
// in Tools -> Board (the D-labels only exist for NodeMCU/Wemos
// variants; "Generic ESP8266 Module" doesn't define them).
#define button      0    // GPIO0  = D3 on NodeMCU/Wemos (was 4)
#define buzzer      14   // GPIO14 = D5 on NodeMCU/Wemos (was 5)
#define Blue_led    12   // GPIO12 = D6 on NodeMCU/Wemos (was 7)
#define red_led     13   // GPIO13 = D7 on NodeMCU/Wemos (was 3)
#define relay       5    // GPIO5  = D1 on NodeMCU/Wemos (was 6)


// ============================================================
// BUTTON SETTINGS
// ============================================================

const unsigned long BUTTON_RESET_TIME = 5000;
const unsigned long BUTTON_DEBOUNCE_TIME = 50;

// The physical button is interrupt-driven so it does not depend on
// loop() being available during HTTP/MQTT/OTA operations.
volatile bool buttonPressedISR = false;
volatile bool buttonRelayEvent = false;
volatile bool buttonLongPressDetected = false;
volatile uint32_t buttonPressStartISR = 0;
volatile uint32_t lastButtonInterruptMicros = 0;

Ticker buttonWatchdogTicker;

// RTC marker used to remember an emergency factory reset before
// ESP.restart(). Offset 32 is outside the first 32 RTC blocks used
// by the ESP8266 OTA bootloader.
const uint32_t EMERGENCY_RESET_MAGIC = 0x44525152UL;
const uint32_t EMERGENCY_RESET_RTC_OFFSET = 32;
uint32_t emergencyResetRTCValue = 0;


// ============================================================
// LED SETTINGS
// ============================================================

const unsigned long LED_BLINK_INTERVAL = 500;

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

// Prevent repeated credential warnings from filling Serial Monitor.
unsigned int mqttCredentialWarningCount = 0;
const unsigned int MQTT_CREDENTIAL_WARNING_LIMIT = 2;


// ============================================================
// WEB SERVER
// ============================================================

ESP8266WebServer server(80);


// ============================================================
// PREFERENCES
// ============================================================

Preferences preferences;


// ============================================================
// MQTT
// ============================================================

// MQTT broker host/port are returned by the backend during
// secure provisioning. They are not hard-coded in firmware.
// Unique MQTT credential provisioned by the DRIQON backend.
// Never hard-code a shared MQTT password in firmware.
String mqttUsername;
String mqttPassword;

// MQTT connection details returned by the backend during secure provisioning.
String mqttHost;
uint16_t mqttPort = 8883;

// One-time provisioning claim received from the mobile app.
// It is only used to obtain the device MQTT credentials.
String provisioningClaim;

// TLS-capable client — required now that Mosquitto only accepts
// encrypted connections on port 8883. setTrustAnchors() is called
// on this in setup() so the ESP8266 can verify the broker's
// certificate (BearSSL equivalent of ESP32's setCACert()).
BearSSL::WiFiClientSecure wifiClient;
BearSSL::X509List mqttCaCertList(mqtt_ca_cert);
PubSubClient client(wifiClient);


// ============================================================
// DEVICE INFORMATION
// ============================================================

const char* DEVICE_TYPE = "single_node";

const char* FIRMWARE_VERSION = "1.0.0";

const char* HARDWARE_VERSION = "1.0";

String deviceID;


// ============================================================
// MQTT TOPICS
// ============================================================

String cmdTopic;
String stateTopic;
String statusTopic;


// ============================================================
// RELAY STATE
// ============================================================

volatile bool relayState = false;


// ============================================================
// OTA STATE
// ============================================================

bool otaInProgress = false;


// ============================================================
// FORWARD DECLARATIONS
// ============================================================

void callback(char* topic, byte* payload, unsigned int length);
void handleButton();
void serviceButtonActions();
void buttonISR();
void buttonWatchdog();
void handleEmergencyResetAfterBoot();
void updateBlueLED();
void reconnectWiFi();
void reconnectMQTT();
void startProvisioningAP();
void reset_wifi_credential();
void scannedWiFi();
void updateWiFiCredentials();
void saveRelayState();
void applyRelayState();
void publishRelayState();
void toggleRelay();
void configureWiFi();
bool syncTime();
bool updateFirmware(String firmwareURL);
void handleDeviceInfo();


String normalizeMacAddress(String mac)
{
    String normalized;

    for (size_t i = 0; i < mac.length(); i++)
    {
        char c = mac.charAt(i);

        if (isxdigit(c))
        {
            normalized += (char)toupper(c);
        }
    }

    return normalized;
}


bool bootstrapMQTTCredential()
{
    Serial.println("========== BOOTSTRAP START ==========");

    if (WiFi.status() != WL_CONNECTED)
    {
        Serial.println("MQTT bootstrap skipped: WiFi NOT CONNECTED");
        return false;
    }

    if (provisioningClaim.length() == 0)
    {
        Serial.println("MQTT bootstrap skipped: provisioning claim missing");
        return false;
    }

    Serial.println("WiFi connected");
    Serial.println("REQUESTING MQTT CREDENTIAL");

    String macAddress = WiFi.macAddress();

    Serial.print("Device ID: ");
    Serial.println(deviceID);

    Serial.print("MAC Address: ");
    Serial.println(macAddress);

    BearSSL::WiFiClientSecure secureClient;

    // NOTE:
    // The HTTPS API must be protected by certificate validation in production.
    // If your API uses the same trusted CA as the certificate in certificate.h,
    // use setTrustAnchors() here. Otherwise add the API CA separately.
    //
    // The existing firmware used setInsecure() here. This is kept temporarily
    // so the MQTT provisioning change does not depend on a second CA file.
    // The MQTT connection itself remains certificate-validated.
    secureClient.setInsecure();
    secureClient.setBufferSizes(1024, 1024);

    HTTPClient http;

    if (!http.begin(secureClient, "https://dev.driqon.in/devices/bootstrap-mqtt"))
    {
        Serial.println("http.begin() FAILED");
        return false;
    }

    http.addHeader("Content-Type", "application/json");

    JsonDocument requestDoc;

    requestDoc["device_id"] = deviceID;
    requestDoc["mac_address"] = macAddress;
    requestDoc["provisioning_claim"] = provisioningClaim;

    String requestBody;
    serializeJson(requestDoc, requestBody);

    Serial.println("Sending secure MQTT bootstrap request...");
    Serial.print("Device ID: ");
    Serial.println(deviceID);
    Serial.print("MAC Address: ");
    Serial.println(macAddress);
    Serial.println("Provisioning claim: PRESENT");

    int httpCode = http.POST(requestBody);

    Serial.print("HTTP STATUS: ");
    Serial.println(httpCode);

    String responseBody = http.getString();

    if (httpCode != HTTP_CODE_OK)
    {
        Serial.println("MQTT credential bootstrap failed");

        // 422 normally means the request contract is wrong.
        // Do not throw away the claim because the same claim may still be valid.
        if (httpCode == 422)
        {
            Serial.println("Bootstrap request rejected (HTTP 422).");
            Serial.println("Check device_id, MAC address and provisioning_claim.");
        }

        http.end();
        return false;
    }

    JsonDocument responseDoc;

    DeserializationError error = deserializeJson(responseDoc, responseBody);

    if (error)
    {
        Serial.print("MQTT response JSON parse failed: ");
        Serial.println(error.c_str());
        http.end();
        return false;
    }

    String returnedDeviceID = responseDoc["device_id"] | "";
    String returnedMac = responseDoc["mac_address"] | "";
    String normalizedReturnedMac = normalizeMacAddress(returnedMac);
    String normalizedLocalMac = normalizeMacAddress(macAddress);
    String returnedOwnerUID = responseDoc["owner_uid"] | "";
    String returnedHost = responseDoc["mqtt_host"] | "";
    uint16_t returnedPort = responseDoc["mqtt_port"] | 8883;
    bool returnedTLS = responseDoc["mqtt_tls"] | false;
    String returnedUsername = responseDoc["mqtt_username"] | "";
    String returnedPassword = responseDoc["mqtt_password"] | "";

    JsonObject topics = responseDoc["mqtt_topics"].as<JsonObject>();

    String returnedCmdTopic = topics["cmd"] | "";
    String returnedStateTopic = topics["state"] | "";
    String returnedStatusTopic = topics["status"] | "";

    if (returnedDeviceID != deviceID)
    {
        Serial.println("MQTT bootstrap rejected: Device ID mismatch");
        http.end();
        return false;
    }

    if (normalizedReturnedMac != normalizedLocalMac)
    {
        Serial.println("MQTT bootstrap rejected: MAC address mismatch");
        http.end();
        return false;
    }

    if (returnedOwnerUID.length() == 0)
    {
        Serial.println("MQTT bootstrap rejected: owner UID missing");
        http.end();
        return false;
    }

    if (returnedHost.length() == 0 || returnedPort == 0)
    {
        Serial.println("MQTT bootstrap rejected: broker information missing");
        http.end();
        return false;
    }

    if (!returnedTLS)
    {
        Serial.println("MQTT bootstrap rejected: TLS is required");
        http.end();
        return false;
    }

    if (returnedUsername.length() == 0 || returnedPassword.length() == 0)
    {
        Serial.println("MQTT bootstrap rejected: credentials missing");
        http.end();
        return false;
    }

    if (returnedCmdTopic.length() == 0 ||
        returnedStateTopic.length() == 0 ||
        returnedStatusTopic.length() == 0)
    {
        Serial.println("MQTT bootstrap rejected: MQTT topics missing");
        http.end();
        return false;
    }

    // Use the canonical values returned by the backend.
    // Do not reconstruct topics locally from ownerUid/deviceID.
    mqttHost = returnedHost;
    mqttPort = returnedPort;

    mqttUsername = returnedUsername;
    mqttPassword = returnedPassword;

    cmdTopic = returnedCmdTopic;
    stateTopic = returnedStateTopic;
    statusTopic = returnedStatusTopic;

    preferences.begin("wifi", false);

    preferences.putString("mqttUsername", mqttUsername);
    preferences.putString("mqttPassword", mqttPassword);
    preferences.putString("mqttHost", mqttHost);
    preferences.putString("mqttPort", String(mqttPort));
    preferences.putString("ownerUid", returnedOwnerUID);
    preferences.putString("cmdTopic", cmdTopic);
    preferences.putString("stateTopic", stateTopic);
    preferences.putString("statusTopic", statusTopic);

    // The backend marks the claim as used when credentials are returned.
    // It must never be reused.
    preferences.remove("provisioningClaim");

    preferences.end();

    provisioningClaim = "";

    mqttCredentialWarningCount = 0;
    mqttConnectFailures = 0;

    client.setServer(mqttHost.c_str(), mqttPort);

    Serial.println("MQTT credentials received and saved");
    Serial.print("MQTT Host: ");
    Serial.println(mqttHost);
    Serial.print("MQTT Port: ");
    Serial.println(mqttPort);
    Serial.print("MQTT Username: ");
    Serial.println(mqttUsername);
    Serial.println("MQTT Password: received");
    Serial.print("CMD Topic: ");
    Serial.println(cmdTopic);
    Serial.print("State Topic: ");
    Serial.println(stateTopic);
    Serial.print("Status Topic: ");
    Serial.println(statusTopic);

    http.end();

    return true;
}


// ============================================================
// NTP TIME SYNC
// ============================================================
// BearSSL's setTrustAnchors() performs real X.509 validation,
// which includes checking the cert's notBefore/notAfter dates
// against the device's current clock. The ESP8266's clock starts
// at the Unix epoch (Jan 1 1970) on cold boot, which is before
// any real certificate's validity window — so without this,
// every TLS handshake to the broker fails validation and
// PubSubClient reports state -2 (MQTT_CONNECT_FAILED), even
// though WiFi and the broker itself are both working fine.
//
// This is called once, the first time reconnectMQTT() runs after
// WiFi is up, before the first client.connect() attempt. It also
// pushes the synced time into the BearSSL client via
// setX509Time(), which is how BearSSL is told what "now" is for
// cert validation on this platform (it has no RTC of its own to
// read from, unlike ESP32's mbedTLS stack).
// ============================================================

bool syncTime()
{
    // Non-blocking NTP synchronization.
    // The previous implementation waited in a while() loop for up to
    // 10 seconds, preventing loop() from servicing the button.
    static bool ntpStarted = false;

    if (!ntpStarted)
    {
        Serial.println("Starting NTP time sync...");
        configTime(0, 0, "pool.ntp.org", "time.nist.gov");
        ntpStarted = true;
    }

    time_t now = time(nullptr);

    if (now < 1600000000)
    {
        return false;
    }

    Serial.print("Time synced: ");
    Serial.println(now);

    wifiClient.setX509Time(now);
    return true;
}


// ============================================================
// BUTTON / RELAY / LED / WIFI-PROVISIONING IMPLEMENTATIONS
// ============================================================

void applyRelayState()
{
    digitalWrite(relay, relayState ? HIGH : LOW);
}


void saveRelayState()
{
    preferences.begin("wifi", false);
    preferences.putBool("relay_state", relayState);
    preferences.end();
}


void publishRelayState()
{
    if (client.connected())
    {
        client.publish(stateTopic.c_str(), relayState ? "ON" : "OFF", true);
    }
}


// Used by normal application code only.
// The physical button never calls this from its ISR.
void toggleRelay()
{
    relayState = !relayState;

    applyRelayState();
    saveRelayState();
    publishRelayState();

    Serial.print("Relay toggled to ");
    Serial.println(relayState ? "ON" : "OFF");
}


// ============================================================
// EMERGENCY PHYSICAL BUTTON PATH
// ============================================================
//
// The old button implementation lived entirely in loop(). A
// blocking HTTP/MQTT/OTA operation could therefore make the button
// appear dead.
//
// New behavior:
//   - GPIO ISR detects press/release immediately.
//   - Short press toggles the physical relay immediately.
//   - A 100 ms asynchronous timer watches for the 5-second hold.
//   - The timer stores an RTC marker and restarts the ESP.
//   - On the next boot, setup() clears the credentials safely.
//
// No filesystem, MQTT, String, Serial, delay or blocking operation
// is performed by buttonISR().
// ============================================================

void IRAM_ATTR buttonISR()
{
    uint32_t nowMicros = micros();

    // Simple hardware debounce.
    if ((uint32_t)(nowMicros - lastButtonInterruptMicros) <
        (BUTTON_DEBOUNCE_TIME * 1000UL))
    {
        return;
    }

    lastButtonInterruptMicros = nowMicros;

    bool pressed = (digitalRead(button) == LOW);

    if (pressed)
    {
        buttonPressedISR = true;
        buttonLongPressDetected = false;
        buttonPressStartISR = millis();
        return;
    }

    // Release.
    if (!buttonPressedISR)
    {
        return;
    }

    buttonPressedISR = false;

    uint32_t pressDuration = millis() - buttonPressStartISR;

    if (pressDuration < BUTTON_RESET_TIME &&
        !buttonLongPressDetected)
    {
        // SHORT PRESS:
        // Change the actual relay immediately, even if loop() is
        // blocked inside HTTP/MQTT/OTA.
        relayState = !relayState;
        digitalWrite(relay, relayState ? HIGH : LOW);

        // Persist/publish later from loop().
        buttonRelayEvent = true;
    }
}


void buttonWatchdog()
{
    // Runs independently of loop().
    if (!buttonPressedISR || buttonLongPressDetected)
    {
        return;
    }

    uint32_t heldFor = millis() - buttonPressStartISR;

    if (heldFor >= BUTTON_RESET_TIME)
    {
        buttonLongPressDetected = true;

        // Remember the reset request before rebooting. RTC user
        // memory survives ESP.restart().
        emergencyResetRTCValue = EMERGENCY_RESET_MAGIC;

        ESP.rtcUserMemoryWrite(
            EMERGENCY_RESET_RTC_OFFSET,
            &emergencyResetRTCValue,
            sizeof(emergencyResetRTCValue));

        // Do not wait for loop(). This is what makes a 5-second
        // reset work during a blocked network/OTA operation.
        ESP.restart();
    }
}


void serviceButtonActions()
{
    bool relayEvent = false;

    noInterrupts();

    if (buttonRelayEvent)
    {
        buttonRelayEvent = false;
        relayEvent = true;
    }

    interrupts();

    if (!relayEvent)
    {
        return;
    }

    // Relay was already changed in the ISR. These operations are
    // safe here because we are back in normal application context.
    saveRelayState();
    publishRelayState();

    Serial.print("Button: Relay toggled to ");
    Serial.println(relayState ? "ON" : "OFF");
}


void handleButton()
{
    // Compatibility wrapper. Physical button detection is now
    // handled by the interrupt above.
    serviceButtonActions();
}


// ============================================================
// EMERGENCY RESET RECOVERY
// ============================================================

void handleEmergencyResetAfterBoot()
{
    uint32_t marker = 0;

    if (!ESP.rtcUserMemoryRead(
            EMERGENCY_RESET_RTC_OFFSET,
            &marker,
            sizeof(marker)))
    {
        return;
    }

    if (marker != EMERGENCY_RESET_MAGIC)
    {
        return;
    }

    Serial.println();
    Serial.println("================================");
    Serial.println("EMERGENCY BUTTON RESET DETECTED");
    Serial.println("Clearing WiFi/MQTT credentials...");
    Serial.println("================================");

    // Clear marker first so a subsequent reboot does not repeat the
    // factory-reset cleanup.
    uint32_t clearMarker = 0;

    ESP.rtcUserMemoryWrite(
        EMERGENCY_RESET_RTC_OFFSET,
        &clearMarker,
        sizeof(clearMarker));

    preferences.begin("wifi", false);

    preferences.remove("ssid");
    preferences.remove("pass");
    preferences.remove("ownerUid");
    preferences.remove("mqttUsername");
    preferences.remove("mqttPassword");
    preferences.remove("mqttHost");
    preferences.remove("mqttPort");
    preferences.remove("cmdTopic");
    preferences.remove("stateTopic");
    preferences.remove("statusTopic");
    preferences.remove("provisioningClaim");

    preferences.end();

    mqttUsername = "";
    mqttPassword = "";
    mqttHost = "";
    mqttPort = 8883;
    cmdTopic = "";
    stateTopic = "";
    statusTopic = "";
    provisioningClaim = "";

    relayState = false;
    applyRelayState();

    digitalWrite(buzzer, HIGH);
    delay(150);
    digitalWrite(buzzer, LOW);

    Serial.println("Emergency reset complete.");
    Serial.println("Device will enter provisioning mode.");
}



void updateBlueLED()
{
    bool offline = (WiFi.status() != WL_CONNECTED) || !client.connected();

    if (offline)
    {
        unsigned long currentMillis = millis();

        if (currentMillis - previousLedMillis >= LED_BLINK_INTERVAL)
        {
            previousLedMillis = currentMillis;
            ledState = !ledState;
            digitalWrite(Blue_led, ledState);
        }
    }
    else
    {
        // Solid, tied to relay state
        digitalWrite(Blue_led, relayState ? HIGH : LOW);
    }
}


void reconnectWiFi()
{
    // Don't fight the AP/provisioning flow
    if (provisioningAPStarted)
    {
        return;
    }

    unsigned long currentMillis = millis();

    if (currentMillis - lastWiFiReconnectAttempt < WIFI_RECONNECT_INTERVAL)
    {
        return;
    }

    lastWiFiReconnectAttempt = currentMillis;

    preferences.begin("wifi", true);
    String savedSSID = preferences.getString("ssid", "");
    String savedPassword = preferences.getString("pass", "");
    preferences.end();

    if (savedSSID.length() == 0)
    {
        return;
    }

    Serial.println("Attempting WiFi reconnect...");

    WiFi.begin(savedSSID.c_str(), savedPassword.c_str());
}


void startProvisioningAP()
{
    Serial.println("Starting provisioning AP...");

    String apName = "DRIQON_" + deviceID;

    WiFi.mode(WIFI_AP_STA);
    WiFi.softAP(apName.c_str());

    provisioningAPStarted = true;

    Serial.print("AP started: ");
    Serial.println(apName);

    Serial.print("AP IP address: ");
    Serial.println(WiFi.softAPIP());
}


void reset_wifi_credential()
{
    Serial.println("Button held 5s — resetting WiFi credentials");

    preferences.begin("wifi", false);
    preferences.remove("ssid");
    preferences.remove("pass");
    preferences.remove("ownerUid");
    preferences.remove("mqttUsername");
    preferences.remove("mqttPassword");
    preferences.remove("mqttHost");
    preferences.remove("mqttPort");
    preferences.remove("cmdTopic");
    preferences.remove("stateTopic");
    preferences.remove("statusTopic");
    preferences.remove("provisioningClaim");
    preferences.end();

    digitalWrite(buzzer, HIGH);
    delay(300);
    digitalWrite(buzzer, LOW);

    Serial.println("Credentials cleared, restarting...");

    delay(500);

    ESP.restart();
}


void updateWiFiCredentials()
{
    Serial.println();
    Serial.println("=========== WIFI UPDATE REQUEST ===========");

    String body = server.arg("plain");
    JsonDocument doc;
    DeserializationError error = deserializeJson(doc, body);

    if (error)
    {
        Serial.print("WiFi update JSON parse failed: ");
        Serial.println(error.c_str());
        server.send(400, "application/json", "{\"success\":false,\"message\":\"Invalid JSON\"}");
        return;
    }

    String ssid = doc["ssid"] | "";
    String password = doc["password"] | "";

    Serial.println("WiFi update JSON parsed successfully");
    Serial.print("New SSID: ");
    Serial.println(ssid);
    Serial.println("New WiFi password: PRESENT");

    if (ssid.length() == 0)
    {
        server.send(400, "application/json", "{\"success\":false,\"message\":\"ssid is required\"}");
        return;
    }

    preferences.begin("wifi", false);
    preferences.putString("ssid", ssid);
    preferences.putString("pass", password);
    preferences.end();

    Serial.println("New WiFi credentials saved");
    Serial.println("Existing MQTT credentials were NOT changed");

    String response = "{\"success\":true,\"message\":\"WiFi credentials updated\",\"device_id\":\"" + deviceID + "\"}";
    server.send(200, "application/json", response);

    WiFi.softAPdisconnect(true);
    provisioningAPStarted = false;
    WiFi.mode(WIFI_STA);
    WiFi.disconnect();
    delay(100);
    WiFi.begin(ssid.c_str(), password.c_str());

    Serial.println("Attempting connection using new WiFi credentials...");

    unsigned long start = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - start < 20000)
    {
        handleButton();
        updateBlueLED();
        delay(10);
    }

    if (WiFi.status() == WL_CONNECTED)
    {
        wifiRecoveryStart = millis();
        timeSynced = false;
        mqttConnectFailures = 0;
        mqttCredentialWarningCount = 0;
        Serial.println("NEW WIFI CONNECTED");
        Serial.println("Existing MQTT credentials retained");
        return;
    }

    Serial.println("New WiFi connection failed");
    Serial.println("Restarting into WiFi recovery AP...");
    WiFi.disconnect();
    startProvisioningAP();
}


void scannedWiFi()
{
    Serial.println("Scanning WiFi networks...");

    int n = WiFi.scanNetworks();

    JsonDocument doc;
    JsonArray networks = doc["networks"].to<JsonArray>();

    for (int i = 0; i < n; i++)
    {
        JsonObject net = networks.add<JsonObject>();

        net["ssid"] = WiFi.SSID(i);
        net["rssi"] = WiFi.RSSI(i);

        // ESP8266 CONVERSION: encryptionType() returns ENC_TYPE_*
        // values on this platform, not WIFI_AUTH_* like ESP32.
        net["secure"] = (WiFi.encryptionType(i) != ENC_TYPE_NONE);
    }

    String response;
    serializeJson(doc, response);

    server.send(200, "application/json", response);

    WiFi.scanDelete();

    Serial.println("Scan results sent");
}


// ============================================================
// MQTT RECONNECT
// ============================================================

void reconnectMQTT()
{
    /*
      IMPORTANT:

      This function NEVER uses:

          while (!client.connected())

      Therefore the physical button continues
      working while MQTT is offline.
    */

    if (WiFi.status() != WL_CONNECTED)
    {
        return;
    }

    if (mqttHost.length() == 0 ||
        mqttUsername.length() == 0 ||
        mqttPassword.length() == 0 ||
        cmdTopic.length() == 0 ||
        stateTopic.length() == 0 ||
        statusTopic.length() == 0)
    {
        if (mqttCredentialWarningCount < MQTT_CREDENTIAL_WARNING_LIMIT)
        {
            Serial.println("MQTT unavailable: device credentials missing");
            mqttCredentialWarningCount++;
        }

        return;
    }

    if (client.connected())
    {
        return;
    }

    // The clock must be sane before setTrustAnchors()'s TLS
    // validation will succeed. Do this once, right before the
    // first connect attempt is actually made.
    if (!timeSynced)
    {
        timeSynced = syncTime();

        if (!timeSynced)
        {
            return;
        }
    }

    unsigned long currentMillis = millis();

    if (currentMillis - lastMQTTReconnectAttempt < MQTT_RECONNECT_INTERVAL)
    {
        return;
    }

    lastMQTTReconnectAttempt = currentMillis;

    Serial.println();
    Serial.println("Attempting MQTT connection...");

    Serial.print("Free heap before MQTT connect: ");
    Serial.println(ESP.getFreeHeap());

    bool connected = client.connect(
        deviceID.c_str(),
        mqttUsername.c_str(),
        mqttPassword.c_str(),
        statusTopic.c_str(),
        1,
        true,
        "OFFLINE"
    );

    if (connected)
    {
        mqttConnectFailures = 0;
        Serial.println("MQTT Connected");

        // --------------------------------------------------------
        // Subscribe
        // --------------------------------------------------------

        if (client.subscribe(cmdTopic.c_str()))
        {
            Serial.print("Subscribed to: ");
            Serial.println(cmdTopic);
        }
        else
        {
            Serial.println("MQTT subscribe failed");
        }

        // --------------------------------------------------------
        // Tell backend device is online
        // --------------------------------------------------------

        client.publish(statusTopic.c_str(), "ONLINE", true);

        // --------------------------------------------------------
        // Publish current relay state
        // --------------------------------------------------------

        client.publish(stateTopic.c_str(), relayState ? "ON" : "OFF", true);

        Serial.print("Current relay state published: ");
        Serial.println(relayState ? "ON" : "OFF");
    }
    else
    {
        mqttConnectFailures++;

        Serial.print("MQTT connection failed. State: ");
        Serial.println(client.state());

        // BearSSL exposes a more specific TLS error than PubSubClient's
        // generic state code — surface it too, it's invaluable for
        // diagnosing handshake/cert failures.
        int sslErr = wifiClient.getLastSSLError();

        if (sslErr != 0)
        {
            char sslErrMsg[128];
            wifiClient.getLastSSLError(sslErrMsg, sizeof(sslErrMsg));

            Serial.print("BearSSL error: ");
            Serial.println(sslErrMsg);
        }

        // A credential rotation intentionally invalidates the old password.
        // After a few failed connections, discard only the MQTT credential so
        // the normal bootstrap flow can obtain the replacement.
        if (mqttConnectFailures >= 3)
        {
            preferences.begin("wifi", false);
            preferences.remove("mqttUsername");
            preferences.remove("mqttPassword");
            preferences.end();

            mqttUsername = "";
            mqttPassword = "";
            mqttConnectFailures = 0;

            Serial.println("MQTT credential cleared; re-bootstrap required");
        }
    }
}


// ============================================================
// HTTP OTA FIRMWARE UPDATE
// ============================================================

bool updateFirmware(String firmwareURL)
{
    /*
      OTA FLOW:

      1. Check WiFi
      2. Download firmware using HTTP
      3. Verify HTTP response
      4. Read Content-Length
      5. Start OTA partition
      6. Write firmware
      7. Finish OTA
      8. Restart ESP
    */

    if (otaInProgress)
    {
        Serial.println("OTA already in progress");
        return false;
    }

    if (WiFi.status() != WL_CONNECTED)
    {
        Serial.println("OTA failed: WiFi not connected");
        return false;
    }

    if (firmwareURL.length() == 0)
    {
        Serial.println("OTA failed: Empty firmware URL");
        return false;
    }

    otaInProgress = true;

    Serial.println();
    Serial.println("================================");
    Serial.println("STARTING HTTP OTA UPDATE");
    Serial.println("================================");

    Serial.print("Firmware URL: ");
    Serial.println(firmwareURL);

    // ----------------------------------------------------------
    // Tell backend OTA started
    // ----------------------------------------------------------

    if (client.connected())
    {
        client.publish(statusTopic.c_str(), "OTA_STARTED", true);
    }

    // ----------------------------------------------------------
    // Stop normal MQTT activity
    // ----------------------------------------------------------

    client.disconnect();

    // ----------------------------------------------------------
    // LED ON during OTA
    // ----------------------------------------------------------

    digitalWrite(Blue_led, HIGH);

    HTTPClient http;

    // ESP8266 CONVERSION: http.begin(url) alone is obsolete on this
    // core — an explicit client must be passed. Firmware is fetched
    // over plain HTTP, so a plain WiFiClient is used here (use
    // BearSSL::WiFiClientSecure instead if firmwareURL is https).
    WiFiClient otaClient;

    // ----------------------------------------------------------
    // Start HTTP request
    // ----------------------------------------------------------

    Serial.println("Connecting to firmware server...");

    http.begin(otaClient, firmwareURL);

    // HTTP timeout
    http.setTimeout(30000);

    // ----------------------------------------------------------
    // GET firmware
    // ----------------------------------------------------------

    int httpCode = http.GET();

    Serial.print("HTTP response code: ");
    Serial.println(httpCode);

    if (httpCode != HTTP_CODE_OK)
    {
        Serial.println("OTA failed: HTTP download failed");

        http.end();
        otaInProgress = false;
        digitalWrite(Blue_led, LOW);

        return false;
    }

    // ----------------------------------------------------------
    // Get firmware size
    // ----------------------------------------------------------

    int contentLength = http.getSize();

    Serial.print("Firmware size: ");
    Serial.println(contentLength);

    if (contentLength <= 0)
    {
        Serial.println("OTA failed: Invalid firmware size");

        http.end();
        otaInProgress = false;
        digitalWrite(Blue_led, LOW);

        return false;
    }

    // ----------------------------------------------------------
    // Start OTA
    // ----------------------------------------------------------

    if (!Update.begin(contentLength))
    {
        Serial.println("OTA failed: Not enough space");
        Serial.print("Update error: ");
        Serial.println(Update.getError());

        http.end();
        otaInProgress = false;
        digitalWrite(Blue_led, LOW);

        return false;
    }

    Serial.println("OTA partition ready");

    // ----------------------------------------------------------
    // Download and write firmware
    // ----------------------------------------------------------

    WiFiClient* stream = http.getStreamPtr();

    size_t written = Update.writeStream(*stream);

    Serial.print("Firmware written: ");
    Serial.println(written);

    // ----------------------------------------------------------
    // Verify downloaded size
    // ----------------------------------------------------------

    if (written != (size_t)contentLength)
    {
        Serial.println("OTA failed: Firmware size mismatch");

        Update.end(false);
        http.end();
        otaInProgress = false;
        digitalWrite(Blue_led, LOW);

        return false;
    }

    // ----------------------------------------------------------
    // Finish OTA
    // ----------------------------------------------------------

    if (!Update.end())
    {
        Serial.println("OTA failed: Update.end() failed");
        Serial.print("Update error: ");
        Serial.println(Update.getError());

        http.end();
        otaInProgress = false;
        digitalWrite(Blue_led, LOW);

        return false;
    }

    // ----------------------------------------------------------
    // Verify OTA completed
    // ----------------------------------------------------------

    if (!Update.isFinished())
    {
        Serial.println("OTA failed: Update not finished");

        http.end();
        otaInProgress = false;
        digitalWrite(Blue_led, LOW);

        return false;
    }

    Serial.println();
    Serial.println("================================");
    Serial.println("OTA UPDATE SUCCESSFUL");
    Serial.println("================================");

    http.end();

    // ----------------------------------------------------------
    // Restart
    // ----------------------------------------------------------

    if (client.connected())
    {
        client.publish(statusTopic.c_str(), "OTA_SUCCESS", true);
    }

    delay(1000);

    Serial.println("Restarting ESP...");

    delay(1000);

    ESP.restart();

    return true;
}


// ============================================================
// MQTT CALLBACK
// ============================================================

void callback(char* topic, byte* payload, unsigned int length)
{
    String msg;

    for (unsigned int i = 0; i < length; i++)
    {
        msg += (char)payload[i];
    }

    msg.trim();

    Serial.println();
    Serial.println("==============================");
    Serial.print("MQTT Topic: ");
    Serial.println(topic);
    Serial.print("MQTT Message: ");
    Serial.println(msg);
    Serial.println("==============================");

    // ==========================================================
    // OTA UPDATE
    // ==========================================================

    /*
      Expected MQTT message:

      {
        "command": "OTA",
        "url": "http://server/firmware.bin"
      }
    */

    if (msg.startsWith("{"))
    {
        JsonDocument doc;

        DeserializationError error = deserializeJson(doc, msg);

        if (!error)
        {
            String command = doc["command"] | "";
            command.toUpperCase();

            if (command == "OTA")
            {
                String firmwareURL = doc["url"] | "";

                Serial.println("OTA command received");
                Serial.print("OTA URL: ");
                Serial.println(firmwareURL);

                if (firmwareURL.length() > 0)
                {
                    updateFirmware(firmwareURL);
                }
                else
                {
                    Serial.println("OTA command rejected: URL missing");
                }

                return;
            }
        }
        else
        {
            Serial.print("JSON parse failed: ");
            Serial.println(error.c_str());
        }
    }

    // ==========================================================
    // ON
    // ==========================================================

    if (msg == "ON")
    {
        relayState = true;

        applyRelayState();
        saveRelayState();

        Serial.println("MQTT: Relay ON");

        if (client.connected())
        {
            Serial.println("ON PUBLISHED ON TOPIC");
            client.publish(stateTopic.c_str(), "ON", true);
            client.publish(statusTopic.c_str(), "ONLINE", true);
        }

        return;
    }

    // ==========================================================
    // OFF
    // ==========================================================

    if (msg == "OFF")
    {
        relayState = false;

        applyRelayState();
        saveRelayState();

        Serial.println("MQTT: Relay OFF");

        if (client.connected())
        {
            client.publish(stateTopic.c_str(), "OFF", true);
            client.publish(statusTopic.c_str(), "ONLINE", true);
        }

        return;
    }

    // ==========================================================
    // STATUS
    // ==========================================================

    if (msg == "STATUS")
    {
        if (client.connected())
        {
            client.publish(stateTopic.c_str(), relayState ? "ON" : "OFF", true);
            client.publish(statusTopic.c_str(), "ONLINE", true);

            Serial.println("Status sent");
        }

        return;
    }
}


// ============================================================
// DEVICE INFO
// ============================================================

void handleDeviceInfo()
{
    JsonDocument doc;
    String macAddress = WiFi.macAddress();
    String currentDeviceID = deviceID;

    // This endpoint must work while the ESP is in provisioning AP mode.
    // It does not require Wi-Fi credentials or a provisioning claim.
    if (currentDeviceID.length() == 0)
    {
        currentDeviceID = normalizeMacAddress(macAddress);
    }

    doc["success"] = true;
    doc["device_id"] = currentDeviceID;
    doc["mac_address"] = macAddress;
    doc["device_type"] = DEVICE_TYPE;
    doc["firmware_version"] = FIRMWARE_VERSION;
    doc["hardware_version"] = HARDWARE_VERSION;

    String response;
    serializeJson(doc, response);

    Serial.println("GET /device-info");
    server.send(200, "application/json", response);
}


// ============================================================
// CONFIGURE WIFI
// ============================================================

void configureWiFi()
{
    Serial.println();
    Serial.println("=========== NEW REQUEST ===========");

    String body = server.arg("plain");

    Serial.println("Provisioning request received");

    JsonDocument doc;

    DeserializationError error = deserializeJson(doc, body);

    if (error)
    {
        Serial.print("JSON Parse Failed: ");
        Serial.println(error.c_str());

        server.send(400, "application/json", "{\"success\":false,\"message\":\"Invalid JSON\"}");

        return;
    }

    String ssid = doc["ssid"] | "";
    String password = doc["password"] | "";
    String ownerUid = doc["ownerUid"] | "";
    provisioningClaim = doc["provisioning_claim"] | "";

    // Accept the camelCase form too so the mobile app can use either style.
    if (provisioningClaim.length() == 0)
    {
        provisioningClaim = doc["provisioningClaim"] | "";
    }

    Serial.println();
    Serial.println("JSON Parsed Successfully");
    Serial.print("SSID: ");
    Serial.println(ssid);
    Serial.print("Owner UID: ");
    Serial.println(ownerUid);

    if (ssid.length() == 0 || ownerUid.length() == 0 || provisioningClaim.length() == 0)
    {
        server.send(
            400,
            "application/json",
            "{\"success\":false,\"message\":\"ssid, ownerUid and provisioning_claim are required\"}"
        );
        provisioningClaim = "";
        return;
    }

    // ==========================================================
    // SEND RESPONSE TO APP IMMEDIATELY
    // ==========================================================

    String response = "{";
    response += "\"success\":true,";
    response += "\"device_id\":\"" + deviceID + "\",";
    response += "\"mac_address\":\"" + WiFi.macAddress() + "\",";
    response += "\"device_type\":\"" + String(DEVICE_TYPE) + "\",";
    response += "\"firmware_version\":\"" + String(FIRMWARE_VERSION) + "\",";
    response += "\"hardware_version\":\"" + String(HARDWARE_VERSION) + "\"";
    response += "}";

    server.send(200, "application/json", response);

    Serial.println("Sending device information JSON to application...");
    Serial.println(response);
    Serial.println("Provisioning response sent successfully");
    Serial.println("Continuing provisioning without artificial delay...");

    // ==========================================================
    // SAVE WIFI / OWNER CREDENTIALS
    // ==========================================================

    preferences.begin("wifi", false);
    preferences.putString("ssid", ssid);
    preferences.putString("pass", password);
    preferences.putString("ownerUid", ownerUid);
    preferences.putString("provisioningClaim", provisioningClaim);
    preferences.end();

    Serial.println("WiFi credentials saved");

    // ==========================================================
    // TRY WIFI
    // ==========================================================

    WiFi.softAPdisconnect(true);

    provisioningAPStarted = false;

    WiFi.mode(WIFI_STA);

    WiFi.begin(ssid.c_str(), password.c_str());

    unsigned long start = millis();

    while (WiFi.status() != WL_CONNECTED && millis() - start < 20000)
    {
        /*
          Keep button alive even during
          provisioning WiFi connection.
        */

        handleButton();
        updateBlueLED();

        delay(10);
    }

    // ==========================================================
    // SUCCESS
    // ==========================================================

    if (WiFi.status() == WL_CONNECTED)
    {
        wifiRecoveryStart = millis();

        Serial.println();
        Serial.println("WiFi Connected");
        Serial.print("IP Address: ");
        Serial.println(WiFi.localIP());

        digitalWrite(buzzer, HIGH);
        digitalWrite(Blue_led, HIGH);

        delay(500);

        digitalWrite(buzzer, LOW);
        digitalWrite(Blue_led, LOW);

        Serial.println("Attempting MQTT credential bootstrap...");

        bool bootstrapSuccess = bootstrapMQTTCredential();

        if (bootstrapSuccess)
        {
            Serial.println("MQTT credential bootstrap successful");
        }
        else
        {
            Serial.println("MQTT credential bootstrap not available yet");
            Serial.println("Device will retry after restart");
        }

        Serial.println("Restarting ESP...");

        delay(500);

        ESP.restart();
    }

    // ==========================================================
    // FAILURE
    // ==========================================================

    Serial.println();
    Serial.println("WiFi Connection Failed");

    digitalWrite(red_led, HIGH);
    delay(500);
    digitalWrite(red_led, LOW);

    /*
      We do NOT delete the credentials here.

      The ESP can retry later.
    */

    startProvisioningAP();
}


// ============================================================
// SETUP
// ============================================================

void setup()
{
    Serial.begin(115200);

    // ==========================================================
    // GPIO
    // ==========================================================

    pinMode(button, INPUT_PULLUP);
    pinMode(buzzer, OUTPUT);
    pinMode(Blue_led, OUTPUT);
    pinMode(red_led, OUTPUT);
    pinMode(relay, OUTPUT);

    digitalWrite(buzzer, LOW);
    digitalWrite(Blue_led, LOW);
    digitalWrite(red_led, LOW);

    // Physical button is independent of loop().
    attachInterrupt(digitalPinToInterrupt(button), buttonISR, CHANGE);

    // 5-second reset detection continues even if loop() is blocked.
    buttonWatchdogTicker.attach_ms(100, buttonWatchdog);

    // ==========================================================
    // DEVICE ID
    // ==========================================================

    WiFi.mode(WIFI_AP_STA);

    deviceID = WiFi.macAddress();
    deviceID.replace(":", "");

    Serial.println();
    Serial.println("==============================");
    Serial.print("Device ID: ");
    Serial.println(deviceID);
    Serial.print("Device Type: ");
    Serial.println(DEVICE_TYPE);
    Serial.print("Firmware: ");
    Serial.println(FIRMWARE_VERSION);
    Serial.print("Hardware: ");
    Serial.println(HARDWARE_VERSION);
    Serial.println("==============================");

    // ==========================================================
    // HANDLE EMERGENCY BUTTON RESET
    // ==========================================================

    // Preferences::begin() mounts LittleFS on ESP8266, so process
    // the emergency reset before reading the normal credentials.
    handleEmergencyResetAfterBoot();

    // ==========================================================
    // LOAD PREFERENCES
    // ==========================================================

    preferences.begin("wifi", true);

    String savedSSID = preferences.getString("ssid", "");
    String savedPassword = preferences.getString("pass", "");
    String ownerUid = preferences.getString("ownerUid", "");

    mqttUsername = preferences.getString("mqttUsername", "");
    mqttPassword = preferences.getString("mqttPassword", "");
    mqttHost = preferences.getString("mqttHost", "");
    mqttPort = (uint16_t)preferences.getString("mqttPort", "8883").toInt();

    provisioningClaim = preferences.getString("provisioningClaim", "");

    cmdTopic = preferences.getString("cmdTopic", "");
    stateTopic = preferences.getString("stateTopic", "");
    statusTopic = preferences.getString("statusTopic", "");

    relayState = preferences.getBool("relay_state", false);

    preferences.end();

    // ==========================================================
    // RESTORE RELAY
    // ==========================================================

    applyRelayState();

    Serial.print("Restored relay state: ");
    Serial.println(relayState ? "ON" : "OFF");

    // ==========================================================
    // MQTT CONFIGURATION
    // ==========================================================

    // Load the broker's CA certificate so the TLS handshake to
    // Mosquitto on port 8883 can be verified. Must be called
    // before client.connect() is ever used. BearSSL equivalent
    // of ESP32's wifiClient.setCACert(mqtt_ca_cert). Note: this
    // cert validation checks dates against the device clock,
    // which is why syncTime() is called (in reconnectMQTT()) and
    // pushes the time into BearSSL via setX509Time() before the
    // first connect attempt — see FIX note at top of file.
    wifiClient.setTrustAnchors(&mqttCaCertList);

    // FIX (2026-09-16): same buffer-size reduction as the
    // bootstrap client above — this is the long-lived MQTT TLS
    // connection, so keeping it small matters even more here.
    wifiClient.setBufferSizes(1024, 1024);

    if (mqttHost.length() > 0)
    {
        client.setServer(mqttHost.c_str(), mqttPort);
    }
    client.setCallback(callback);

    // ==========================================================
    // HTTP SERVER ROUTES
    // ==========================================================

    /*
      IMPORTANT:

      These routes are used by your Flutter provisioning app.
    */

    server.on("/scan", HTTP_GET, scannedWiFi);
    server.on("/device-info", HTTP_GET, handleDeviceInfo);
    server.on("/configure", HTTP_POST, configureWiFi);
    server.on("/update-wifi", HTTP_POST, updateWiFiCredentials);

    // Do not let an unknown local API path hide the real provisioning issue.
    server.onNotFound([]()
    {
        if (server.method() == HTTP_OPTIONS)
        {
            server.sendHeader("Access-Control-Allow-Origin", "*");
            server.sendHeader("Access-Control-Allow-Methods", "GET,POST,OPTIONS");
            server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
            server.send(204);
            return;
        }

        server.send(404, "application/json",
                    "{\"success\":false,\"message\":\"Not found\"}");
    });

    server.on("/", HTTP_GET, []()
    {
        server.send(200, "text/plain", "DRIQON SMART PLUG");
    });

    server.begin();

    Serial.println("HTTP server started");

    // ==========================================================
    // NO WIFI CREDENTIALS
    // ==========================================================

    if (savedSSID == "")
    {
        Serial.println();
        Serial.println("No saved WiFi credentials");

        startProvisioningAP();
    }

    // ==========================================================
    // WIFI CREDENTIALS EXIST
    // ==========================================================

    else
    {
        wifiRecoveryStart = millis();

        Serial.println();
        Serial.println("Saved WiFi found");
        Serial.print("SSID: ");
        Serial.println(savedSSID);
        Serial.print("Owner UID: ");
        Serial.println(ownerUid);

        // --------------------------------------------------------
        // MQTT CONFIGURATION
        // --------------------------------------------------------

        if (mqttHost.length() > 0)
        {
            Serial.print("MQTT Host: ");
            Serial.println(mqttHost);
            Serial.print("MQTT Port: ");
            Serial.println(mqttPort);

            Serial.print("CMD Topic: ");
            Serial.println(cmdTopic);
            Serial.print("State Topic: ");
            Serial.println(stateTopic);
            Serial.print("Status Topic: ");
            Serial.println(statusTopic);
        }
        else
        {
            Serial.println("No stored MQTT broker configuration.");
            Serial.println("A fresh secure provisioning claim is required.");
        }

        // --------------------------------------------------------
        // START WIFI
        // --------------------------------------------------------

        WiFi.mode(WIFI_STA);
        WiFi.begin(savedSSID.c_str(), savedPassword.c_str());

        /*
          IMPORTANT:

          We DO NOT wait 20 seconds here.

          setup() finishes immediately.

          loop() handles WiFi connection.

          This means the physical button
          is available immediately.
        */
    }

    Serial.print("Free heap after setup: ");
    Serial.println(ESP.getFreeHeap());

    Serial.println();
    Serial.println("Setup complete");
}


// ============================================================
// MAIN LOOP
// ============================================================

void loop()
{
    /*
      IMPORTANT ORDER:

      1. Button
      2. Web server
      3. WiFi reconnect
      4. MQTT credential bootstrap
      5. MQTT reconnect
      6. MQTT processing
      7. LED

      Nothing here should block.
    */

    // ==========================================================
    // PHYSICAL BUTTON
    // ==========================================================

    handleButton();

    // ==========================================================
    // WEB SERVER
    // ==========================================================

    server.handleClient();

    // ==========================================================
    // WIFI RECONNECT / WIFI RECOVERY AP
    // ==========================================================

    if (WiFi.status() == WL_CONNECTED)
    {
        wifiRecoveryStart = millis();
    }
    else if (!provisioningAPStarted)
    {
        if (wifiRecoveryStart == 0)
            wifiRecoveryStart = millis();

        bool mqttCredentialsExist =
            mqttUsername.length() > 0 &&
            mqttPassword.length() > 0;

        if (mqttCredentialsExist &&
            millis() - wifiRecoveryStart >= WIFI_RECOVERY_AP_TIMEOUT)
        {
            Serial.println();
            Serial.println("================================");
            Serial.println("WIFI RECOVERY AP STARTING");
            Serial.println("Saved WiFi unavailable.");
            Serial.println("MQTT credentials exist.");
            Serial.println("Waiting for app to update WiFi.");
            Serial.println("================================");
            startProvisioningAP();
        }
        else
        {
            reconnectWiFi();
        }
    }

    // ==========================================================
    // MQTT CREDENTIAL BOOTSTRAP
    // ==========================================================

    if (WiFi.status() == WL_CONNECTED &&
        provisioningClaim.length() > 0 &&
        (mqttUsername.length() == 0 || mqttPassword.length() == 0))
    {
        unsigned long currentMillis = millis();

        if (currentMillis - lastMQTTBootstrapAttempt >= MQTT_BOOTSTRAP_INTERVAL)
        {
            lastMQTTBootstrapAttempt = currentMillis;

            if (bootstrapMQTTCredential())
            {
                Serial.println("MQTT credential bootstrap successful");
            }
        }
    }

    // ==========================================================
    // MQTT RECONNECT
    // ==========================================================

    if (WiFi.status() == WL_CONNECTED)
    {
        reconnectMQTT();
    }

    // ==========================================================
    // MQTT LOOP
    // ==========================================================

    if (client.connected())
    {
        client.loop();
    }

    // ==========================================================
    // BLUE LED
    // ==========================================================

    updateBlueLED();

    // ==========================================================
    // VERY SMALL DELAY
    // ==========================================================

    delay(1);
}
