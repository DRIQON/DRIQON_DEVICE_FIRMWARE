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
BearSSL::WiFiClientSecure wifiClient;
BearSSL::X509List mqttCaCertList(mqtt_ca_cert);
PubSubClient client(wifiClient);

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

#endif // DRIQON_GLOBALS_H
