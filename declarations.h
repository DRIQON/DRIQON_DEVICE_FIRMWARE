#ifndef DRIQON_DECLARATIONS_H
#define DRIQON_DECLARATIONS_H

// ============================================================
// declarations.h — forward declarations for every function
// implemented across the .h modules of this sketch.
//
// Why this file exists: the sketch is now split into several
// headers (relay_led.h, mqtt.h, wifi_provisioning.h, ...) that
// call into each other (e.g. mqtt.h's callback() calls
// applyRelayState(), which lives in relay_led.h). Declaring every
// function here, before any of it is DEFINED, means the module
// headers can be #included in this file in ANY order in the main
// .ino without "was not declared in this scope" errors.
//
// If you add a new function in any module, add its prototype here
// too.
// ============================================================

String normalizeMacAddress(String mac);
bool bootstrapMQTTCredential();
bool syncTime();

void applyRelayState();
void saveRelayState();
void publishRelayState();
#if DRIQON_IS_4_NODE
bool handleFourNodeCommand(JsonDocument& doc);
void updateRelayAggregateState();
#endif
void toggleRelay();
void updateBlueLED();
void publishMotionState();
void updateMotionSensor();
void beginPixelsLight();
void updatePixelsLight();
void handlePixelsCommand(JsonDocument& doc);
void publishPixelsState();

void buttonISR();
void buttonWatchdog();
void serviceButtonActions();
void handleButton();
void clearAllStoredCredentials();
void performEmergencyReset();
void handleEmergencyResetAfterBoot();

void reconnectWiFi();
void startProvisioningAP();
void reset_wifi_credential();
void updateWiFiCredentials();
void scannedWiFi();
void handleDeviceInfo();
void configureWiFi();
void startDeviceMDNS();
void handleProvisionKey();

void reconnectMQTT();
bool initializeMqttClient();
bool configureMqttTLS();
void publishPendingOTAFailure();
void callback(char* topic, byte* payload, unsigned int length);

bool updateFirmware(const char* firmwareURL, const char* requestId, const char* version);
bool runPendingOTAAtBoot();
void reportPendingOTASuccess();

#endif // DRIQON_DECLARATIONS_H
