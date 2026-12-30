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
         Blue_led  : D2  (GPIO4) for regular/pixels builds; D6 (GPIO12) for motion_sensor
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
     (non-blocking, never uses `while(!mqttClientObj.connected())`),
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

  FIX (2026-09-23): TLS RX buffer was only 1024 bytes. BearSSL
  must buffer an entire incoming TLS record, and Mosquitto's
  Certificate handshake message (leaf + any intermediate CA) is
  commonly 2-4 KB. With a 1024-byte RX buffer the handshake
  cannot complete at all, so PubSubClient reports a generic
  connect failure (state -2) before it ever reaches the MQTT
  protocol layer. Raised the RX buffer to 4096 bytes on both
  BearSSL clients (the long-lived MQTT client and the HTTPS
  bootstrap client). TX buffer stays small since this device
  only ever sends short MQTT/HTTP request frames.

  FIX (2026-09-23): Provisioning flow robustness.
    1. The AP was torn down immediately after server.send(),
       with no time for the TCP response to actually flush to
       the phone before the radio dropped out of AP mode. Added
       a short delay + explicit client flush/stop before
       WiFi.softAPdisconnect() so the phone reliably receives
       the "success" response before losing the AP link.
    2. After WiFi connected during provisioning, the device used
       to call the MQTT-credential bootstrap endpoint
       immediately. If the mobile app hadn't yet registered the
       device with the backend, that first bootstrap call could
       race the app and fail/be rejected. The device now waits
       out a grace period (MQTT_BOOTSTRAP_GRACE_PERIOD) after
       WiFi connects before it starts asking the backend for MQTT
       credentials, giving the app time to finish registering the
       device first. It then retries on the normal interval as
       before.

  FIX (2026-09-26): Emergency reset (button-held) was unreliable
  — "sometimes works, sometimes doesn't". Root cause: the old
  buttonWatchdog() only counted a hold while the volatile flag
  buttonPressedISR was true, and that flag is set ONLY inside the
  GPIO interrupt handler (buttonISR). On ESP8266, attachInterrupt()
  callbacks can be delayed or entirely skipped for tens of
  milliseconds during SPI flash reads (fetching code from flash
  briefly disables interrupts) and during WiFi radio activity. If
  the press edge happened to land inside one of those windows, the
  interrupt never fired, buttonPressedISR was never set to true,
  and the watchdog had nothing to count from — a full 10-second
  hold could be completely invisible to it.

  Fixed by making the emergency-reset watchdog poll the RAW PIN
  STATE directly every 100ms, with NO dependency on the interrupt
  ever having fired. As long as the pin reads LOW on every 100ms
  sample for BUTTON_RESET_TIME milliseconds, the reset fires —
  immediately, the moment the threshold is crossed, not on
  release, and even if loop() is stuck inside a blocking
  HTTP/MQTT/OTA call (the watchdog runs from a Ticker, same as
  before). Reset hold time raised to 10 seconds as requested. A
  short buzzer beep now fires immediately when the hold is
  detected, before the restart, so you get instant feedback that
  it registered instead of a silent reboot a moment later.

  See buttonWatchdog() below for the new implementation.
  ------------------------------------------------------------
*/


// ============================================================
// This sketch has been split into modules for easier diagnosis.
// Files in this folder (all required, keep them together):
//
//   DRIQON_DEVICE_FIRMWARE_V2.ino   setup() + loop() only
//   certificate.h                   MQTT broker CA cert (your existing file — not touched)
//   config.h                        pins, timing constants, device info
//   preferences_shim.h              ESP32-Preferences-style API on LittleFS
//   globals.h                       shared objects + shared mutable state
//   declarations.h                  forward declarations (lets modules call each other)
//   utils.h                         normalizeMacAddress()
//   relay_led.h                     relay control + status LED
//   button_watchdog.h               physical button (short press + 10s emergency reset)
//   wifi_provisioning.h             WiFi connect/AP + HTTP routes for the mobile app
//                                    (NEW: two-step provisioning + mDNS, see below)
//   mqtt.h                          MQTT bootstrap, reconnect, incoming-message callback
//   ota_update.h                    HTTP OTA firmware update
// ============================================================


// ============================================================
// NEW (this revision): TWO-STEP PROVISIONING VIA mDNS
// ============================================================
//   1. App -> POST /configure {ssid, password}            (AP)
//   2. ESP saves them, drops the AP immediately, connects
//      to the home WiFi.
//   3. ESP advertises itself at driqon-<deviceID>.local
//      (mDNS), started from loop() the instant WiFi connects.
//   4. App finds it via mDNS on the home network and sends
//      POST /provision {ownerUid, provisioning_claim}.
//   5. That arms the SAME grace period as before; loop()'s
//      unchanged bootstrap block calls the SAME bootstrap URL
//      on the same interval. Nothing about MQTT bootstrap,
//      relay, LED, button, or OTA logic changed.
//
// See startDeviceMDNS(), configureWiFi() and
// handleProvisionKey() in wifi_provisioning.h.
// ============================================================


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
#include <new>
#include <ESP8266mDNS.h>       // NEW: driqon-<deviceID>.local advertisement

#include "environment.h"
#if __has_include("device_secret.generated.h")
#include "device_secret.generated.h"
#else
#define DRIQON_DEVICE_SECRET ""
#endif
// Keep the provisioned secret in the firmware image for device-side use.
static const char DRIQON_DEVICE_SECRET_EMBEDDED[] __attribute__((used)) = DRIQON_DEVICE_SECRET;

#if defined(DRIQON_ENV_PRODUCTION)
#include "production_certificate.h"
#else
#include "certificate.h"
#endif
#include "api_certificate.h"

// ============================================================
// MQTT BROKER CA CERTIFICATE
// ============================================================
// The CA certificate is stored in certificate.h.
// certificate.h must define: const char* mqtt_ca_cert
// (same PEM string works on both ESP32 and ESP8266 — only the
// loading API differs, handled in setup() below)
// ============================================================

#include "config.h"
#include "preferences_shim.h"
#include "globals.h"
#include "declarations.h"
#include "utils.h"
#include "relay_led.h"
#include "button_watchdog.h"
#include "wifi_provisioning.h"
#include "mqtt.h"
#include "pixels_light.h"
#include "ota_update.h"


// ============================================================
// SETUP
// ============================================================

void setup()
{
    Serial.begin(115200);
    Serial.print("Reset reason: ");
    Serial.println(ESP.getResetReason());
    Serial.print("Reset info: ");
    Serial.println(ESP.getResetInfo());
    Serial.print("Environment: ");
    Serial.println(DRIQON_ENV_NAME);

    // Run a persisted OTA before constructing MQTT/BearSSL clients,
    // starting the web server, or allocating application state.
    if (runPendingOTAAtBoot())
    {
        return;
    }

    // ==========================================================
    // GPIO
    // ==========================================================

    pinMode(button, INPUT_PULLUP);
#if !DRIQON_IS_4_NODE
    pinMode(buzzer, OUTPUT);
#endif
    pinMode(Blue_led, OUTPUT);
#if !DRIQON_IS_4_NODE
    pinMode(red_led, OUTPUT);
#endif
#if !DRIQON_IS_MOTION_SENSOR && !DRIQON_IS_PIXELS_LIGHT
    pinMode(relay, OUTPUT);
#if DRIQON_IS_4_NODE
    pinMode(relay2, OUTPUT);
    pinMode(relay3, OUTPUT);
    pinMode(relay4, OUTPUT);
    digitalWrite(relay, LOW);
    digitalWrite(relay2, LOW);
    digitalWrite(relay3, LOW);
    digitalWrite(relay4, LOW);
#endif
#elif DRIQON_IS_MOTION_SENSOR
    pinMode(motion_sensor_pin, INPUT);
    motionDetected = digitalRead(motion_sensor_pin) == HIGH;
    Serial.print("Initial PIR state: ");
    Serial.println(motionDetected ? "detected" : "clear");
#endif

#if DRIQON_IS_PIXELS_LIGHT
    beginPixelsLight();
#endif

#if !DRIQON_IS_4_NODE
    digitalWrite(buzzer, LOW);
#endif
    digitalWrite(Blue_led, LOW);
#if !DRIQON_IS_4_NODE
    digitalWrite(red_led, LOW);
#endif

    // Physical button is independent of loop().
#if !DRIQON_IS_MOTION_SENSOR
    attachInterrupt(digitalPinToInterrupt(button), buttonISR, CHANGE);
#endif

    // FIX (2026-09-26): this ticker now drives the raw-pin-polling
    // emergency-reset watchdog, which no longer depends on the
    // interrupt above having fired. 100ms cadence is unchanged.
    buttonWatchdogTicker.attach_ms(100, buttonWatchdog);

    // ==========================================================
    // DEVICE ID
    // ==========================================================

    WiFi.mode(WIFI_AP_STA);

    deviceID = WiFi.macAddress();
    deviceID.replace(":", "");
    deviceID.toUpperCase();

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
    //mqttPassword = "1234";
    mqttHost = preferences.getString("mqttHost", "");
    mqttPort = (uint16_t)preferences.getString("mqttPort", String(DRIQON_MQTT_PORT)).toInt();

    provisioningClaim = preferences.getString("provisioningClaim", "");

    cmdTopic = preferences.getString("cmdTopic", "");
    stateTopic = preferences.getString("stateTopic", "");
    statusTopic = preferences.getString("statusTopic", "");

#if DRIQON_IS_4_NODE
    relayStates[0] = preferences.getBool("relay1_state", false);
    relayStates[1] = preferences.getBool("relay2_state", false);
    relayStates[2] = preferences.getBool("relay3_state", false);
    relayStates[3] = preferences.getBool("relay4_state", false);
    updateRelayAggregateState();
#else
    relayState = preferences.getBool("relay_state", false);
#endif

    preferences.end();

    // ==========================================================
    // RESTORE RELAY
    // ==========================================================

#if !DRIQON_IS_MOTION_SENSOR && !DRIQON_IS_PIXELS_LIGHT
    applyRelayState();
    Serial.print("Restored relay state: ");
    Serial.println(relayState ? "ON" : "OFF");
#endif

    // ==========================================================
    // MQTT CONFIGURATION
    // ==========================================================

    if (!initializeMqttClient())
    {
        Serial.println("MQTT client allocation failed; restarting");
        ESP.restart();
        return;
    }
    configureMqttPacketBuffer();

    // Load the broker's CA certificate so the TLS handshake to
    // Mosquitto on port 8883 can be verified. Must be called
    // before mqttClientObj.connect() is ever used. BearSSL equivalent
    // of ESP32's wifiClient.setCACert(mqtt_ca_cert). Note: this
    // cert validation checks dates against the device clock,
    // which is why syncTime() is called (in reconnectMQTT()) and
    // pushes the time into BearSSL via setX509Time() before the
    // first connect attempt — see FIX note at top of file.
    if (!configureMqttTLS())
    {
        Serial.println("MQTT connection setup deferred: TLS configuration failed");
    }

    // FIX (2026-09-23): raised RX buffer from 1024 to 4096 bytes.
    // 1024 is too small to buffer the broker's Certificate
    // handshake message (leaf + any intermediate CA), which caused
    // every TLS handshake to fail before it could complete —
    // PubSubClient then reported a generic connect failure
    // (state -2) with no useful detail. TX stays small since MQTT
    // frames from this device are short.
    if (mqttHost.length() > 0)
    {
        mqttClientObj.setServer(mqttHost.c_str(), mqttPort);
    }
    mqttClientObj.setCallback(callback);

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
    server.on("/provision", HTTP_POST, handleProvisionKey);   // NEW: step 2 of provisioning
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

            // A saved provisioning claim (from a prior provisioning
            // attempt that got interrupted before bootstrap finished)
            // still deserves the same grace period on this boot, so
            // we don't hammer the backend the instant WiFi comes up.
            if (provisioningClaim.length() > 0)
            {
                bootstrapGraceStartMillis = millis();
                bootstrapGraceActive = true;
                lastMQTTBootstrapAttempt = millis();
            }
        }

        // --------------------------------------------------------
        // START WIFI
        // --------------------------------------------------------

        WiFi.mode(WIFI_STA);
        enableWiFiStabilitySettings();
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

    // Arm the physical button only after the GPIO0 boot-strapping window.
    // This prevents a normal ESP8266 reboot from being mistaken for a
    // 10-second emergency-button hold.
    buttonInputArmed = false;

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
    // FIX (2026-09-29): handle a pending emergency reset FIRST,
    // before anything else in loop(). buttonWatchdog() (the Ticker
    // callback) only sets this flag when the 10s hold is detected —
    // the actual credential wipe, release-wait and restart happen
    // here, in normal task context, where flash I/O and blocking
    // waits are safe (see performEmergencyReset()). This also
    // satisfies "stop all other processes": nothing below this
    // check runs once a reset is pending, since
    // performEmergencyReset() ends in ESP.restart() and does not
    // return.
    if (emergencyResetRequested)
    {
        performEmergencyReset();
        return;
    }

    // OTA owns WiFi, flash, and MQTT until the attempt finishes.
    // Do not run reconnect, provisioning, button, or animation work.
    if (otaInProgress)
    {
        yield();
        return;
    }

    // GPIO0 is the ESP8266 boot strap pin. Wait a few seconds before
    // accepting physical-button events so boot/restart transitions cannot
    // become a false emergency reset.
    if (!buttonInputArmed && millis() >= BUTTON_BOOT_GUARD_TIME)
    {
        noInterrupts();
        buttonPressedISR = false;
        buttonLongPressDetected = false;
        buttonRelayEvent = false;
        buttonPressStartISR = 0;
        lastButtonInterruptMicros = micros();
        buttonInputArmed = true;
        interrupts();

        // Also clear the poll-based reset watchdog's state so a
        // boot/reset transition on GPIO0 can't be mistaken for the
        // start of a hold, and make sure the LED override isn't
        // left stuck on from before the reboot.
        resetHoldActive = false;
        resetHoldStartMillis = 0;
        resetReleaseStartMillis = 0;
        resetLedOverrideActive = false;
        digitalWrite(Blue_led, LOW);

        Serial.println("Physical button armed");
    }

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
    // mDNS (NEW)
    // ==========================================================

    if (mdnsStarted)
    {
        MDNS.update();
    }

    // ==========================================================
    // WIFI RECONNECT / WIFI RECOVERY AP
    // ==========================================================

    if (WiFi.status() == WL_CONNECTED)
    {
        wifiRecoveryStart = millis();

        // NEW: start mDNS once, the moment WiFi is up — covers a
        // normal boot with saved credentials, the initial
        // provisioning connect in configureWiFi(), and a
        // reconnect via updateWiFiCredentials(), all from one
        // place, so the app can always find this device at
        // driqon-<deviceID>.local to POST /provision.
        if (!mdnsStarted)
        {
            startDeviceMDNS();
            mdnsStarted = true;
        }
    }
    else
    {
        // WiFi dropped — mDNS state doesn't survive that reliably
        // on ESP8266, so re-arm it to be restarted cleanly next
        // time WiFi.status() == WL_CONNECTED above.
        mdnsStarted = false;
    }

    if (WiFi.status() != WL_CONNECTED && !provisioningAPStarted)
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
    (mqttUsername.length() == 0 || mqttPassword.length() == 0))
{
    // The per-device firmware secret authenticates the bootstrap request.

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
        serviceMQTTCredentialRecovery();
        reconnectMQTT();
    }

    publishPendingOTAFailure();

    // OTA report delivery uses HTTPS and does not depend on MQTT
    // being connected. It retries until the API acknowledges it.
    reportPendingOTASuccess();

    // ==========================================================
    // MQTT LOOP
    // ==========================================================

    if (mqttClientObj.connected())
    {
        mqttClientObj.loop();
    }

    if (otaCommandPending)
    {
        otaCommandPending = false;
        Serial.println("OTA handling starting after MQTT callback cleanup");
        updateFirmware(pendingOTAURL, pendingOTARequestId, pendingOTAVersion);
        pendingOTAURL[0] = '\0';
        pendingOTARequestId[0] = '\0';
        pendingOTAVersion[0] = '\0';
        return;
    }

#if DRIQON_IS_MOTION_SENSOR
    updateMotionSensor();
#endif
#if DRIQON_IS_PIXELS_LIGHT
    updatePixelsLight();
#endif

    // ==========================================================
    // BLUE LED
    // ==========================================================

    updateBlueLED();

    // ==========================================================
    // VERY SMALL DELAY
    // ==========================================================

    delay(1);
}
