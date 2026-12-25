#ifndef DRIQON_GLOBALS_H
#define DRIQON_GLOBALS_H

#include "environment.h"

// ============================================================
// globals.h — shared mutable state and shared objects
// Every other module (.h) in this sketch reads/writes these.
// Must be included AFTER config.h, certificate.h and
// preferences_shim.h (it needs mqtt_ca_cert and the
// Preferences class).
// ============================================================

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
uint16_t mqttPort = DRIQON_MQTT_PORT;

// One-time provisioning claim received from the mobile app.
// It is only used to obtain the device MQTT credentials.
String provisioningClaim;

// TLS-capable client — required now that Mosquitto only accepts
// encrypted connections on port 8883. setTrustAnchors() is called
// on this in setup() so the ESP8266 can verify the broker's
// certificate (BearSSL equivalent of ESP32's setCACert()).
union MQTTTLSClientStorage
{
    MQTTTLSClientStorage() {}
    ~MQTTTLSClientStorage() {}
    BearSSL::WiFiClientSecure value;
};

union MQTTClientStorage
{
    MQTTClientStorage() {}
    ~MQTTClientStorage() {}
    PubSubClient value;
};

// These clients allocate heap in their constructors, so construct them only
// after setup() has ruled out a pending boot-time OTA.
MQTTTLSClientStorage mqttTLSClientStorage;
MQTTClientStorage mqttClientStorage;
bool mqttClientInitialized = false;
#define wifiClient (mqttTLSClientStorage.value)
#define mqttClientObj (mqttClientStorage.value)

BearSSL::X509List* mqttCaCertList = nullptr;

// Keep OTA command data in fixed storage until callback() returns. This
// lets its JSON document and payload String be released before HTTPS starts.
char pendingOTAURL[448] = {0};
char pendingOTARequestId[80] = {0};
char pendingOTAVersion[40] = {0};
volatile bool otaCommandPending = false;

String deviceID;

// ============================================================
// MQTT TOPICS
// ============================================================

String cmdTopic;
String stateTopic;
String statusTopic;

// PIR sensor state (used only by motion_sensor builds).
bool motionDetected = false;
unsigned long lastMotionSampleMillis = 0;
bool motionClearPending = false;
unsigned long motionClearStartMillis = 0;

// ============================================================
// RELAY STATE
// ============================================================

volatile bool relayState = false;
#if DRIQON_IS_4_NODE
volatile bool relayStates[4] = {false, false, false, false};
#endif

#endif // DRIQON_GLOBALS_H
