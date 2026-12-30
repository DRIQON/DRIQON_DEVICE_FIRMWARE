#ifndef DRIQON_MQTT_H
#define DRIQON_MQTT_H

#include "environment.h"

bool initializeMqttClient()
{
    if (mqttClientInitialized)
    {
        return true;
    }

    new (&wifiClient) BearSSL::WiFiClientSecure();
    new (&mqttClientObj) PubSubClient(wifiClient);
    mqttClientInitialized = true;
    return true;
}

bool configureMqttTLS()
{
    if (!initializeMqttClient())
    {
        return false;
    }

    if (mqttCaCertList == nullptr)
    {
        mqttCaCertList = new (std::nothrow) BearSSL::X509List(mqtt_ca_cert);
        if (mqttCaCertList == nullptr)
        {
            Serial.println("MQTT TLS setup failed: could not allocate CA certificate");
            return false;
        }
    }

    wifiClient.setTrustAnchors(mqttCaCertList);
    wifiClient.setBufferSizes(4096, 512);
    return true;
}

// ============================================================
// mqtt.h — MQTT credential bootstrap, NTP time sync (needed for
// BearSSL cert validation), non-blocking MQTT reconnect, and
// the incoming-message callback (ON/OFF/STATUS/OTA).
// ============================================================

bool bootstrapMQTTCredential()
{
    Serial.println("========== BOOTSTRAP START ==========");

    if (WiFi.status() != WL_CONNECTED)
    {
        Serial.println("MQTT bootstrap skipped: WiFi NOT CONNECTED");
        return false;
    }

    if (strlen(DRIQON_DEVICE_SECRET_EMBEDDED) < 32)
    {
        Serial.println("MQTT bootstrap skipped: device secret is missing or invalid");
        return false;
    }

    Serial.println("WiFi connected");
    Serial.println("REQUESTING MQTT CREDENTIAL");

    String macAddress = WiFi.macAddress();

    Serial.print("Device ID: ");
    Serial.println(deviceID);

    Serial.print("MAC Address: ");
    Serial.println(macAddress);

    if (!timeSynced)
    {
        timeSynced = syncTime();
        if (!timeSynced)
        {
            Serial.println("MQTT credential bootstrap deferred: NTP time is not ready");
            return false;
        }
    }

    BearSSL::WiFiClientSecure secureClient;
    BearSSL::X509List apiCaCertList(api_ca_cert);
    secureClient.setTrustAnchors(&apiCaCertList);
    secureClient.setX509Time(time(nullptr));

    // FIX (2026-09-23): 1024 bytes is too small to buffer a real-world
    // TLS Certificate handshake record from api.driqon.in (leaf + any
    // intermediate CA commonly runs 2-4 KB). Raised RX to 4096 so the
    // handshake can actually complete; TX stays small since this is a
    // short JSON POST.
    secureClient.setBufferSizes(4096, 512);

    HTTPClient http;

    if (!http.begin(secureClient, DRIQON_API_BASE_URL "/esp/bootstrap-mqtt"))
    {
        Serial.println("http.begin() FAILED");
        return false;
    }

    http.addHeader("Content-Type", "application/json");

    JsonDocument requestDoc;

    requestDoc["device_id"] = macAddress;
    requestDoc["mac_address"] = macAddress;
    requestDoc["secret"] = DRIQON_DEVICE_SECRET_EMBEDDED;

    String requestBody;
    serializeJson(requestDoc, requestBody);

    Serial.println("Sending secure MQTT bootstrap request...");
    Serial.print("Device ID: ");
    Serial.println(deviceID);
    Serial.print("MAC Address: ");
    Serial.println(macAddress);
    Serial.println("Per-device secret: PRESENT");

    int httpCode = http.POST(requestBody);

    Serial.print("HTTP STATUS: ");
    Serial.println(httpCode);

    String responseBody = http.getString();

    if (httpCode != HTTP_CODE_OK)
    {
        Serial.println("MQTT credential bootstrap failed");

        // 422 normally means the request contract is wrong or the device
        // has not been registered with the backend yet.
        if (httpCode == 422)
        {
            Serial.println("Bootstrap request rejected (HTTP 422).");
            Serial.println("Check device registration, device ID, MAC address, and device secret.");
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
    String normalizedReturnedDeviceID = normalizeMacAddress(returnedDeviceID);
    String normalizedReturnedMac = normalizeMacAddress(returnedMac);
    String normalizedLocalMac = normalizeMacAddress(macAddress);
    String returnedOwnerUID = responseDoc["owner_uid"] | "";
    String returnedHost = responseDoc["mqtt_host"] | DRIQON_MQTT_HOST;
    uint16_t returnedPort = responseDoc["mqtt_port"] | DRIQON_MQTT_PORT;
    bool returnedTLS = responseDoc["mqtt_tls"] | false;
    String returnedUsername = responseDoc["mqtt_username"] | "";
    String returnedPassword = responseDoc["mqtt_password"] | "";

    JsonObject topics = responseDoc["mqtt_topics"].as<JsonObject>();

    String returnedCmdTopic = topics["cmd"] | "";
    String returnedStateTopic = topics["state"] | "";
    String returnedStatusTopic = topics["status"] | "";

    if (normalizedReturnedDeviceID != normalizedLocalMac)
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

    // Persist the complete validated response before changing active
    // in-memory settings. A failed commit leaves prior credentials usable.
    if (!preferences.begin("wifi", false))
    {
        Serial.println("MQTT credentials not replaced: preferences storage unavailable");
        http.end();
        return false;
    }

    preferences.putString("mqttUsername", returnedUsername);
    preferences.putString("mqttPassword", returnedPassword);
    preferences.putString("mqttHost", returnedHost);
    preferences.putString("mqttPort", String(returnedPort));
    if (returnedOwnerUID.length() > 0)
        preferences.putString("ownerUid", returnedOwnerUID);
    preferences.putString("cmdTopic", returnedCmdTopic);
    preferences.putString("stateTopic", returnedStateTopic);
    preferences.putString("statusTopic", returnedStatusTopic);

    preferences.remove("provisioningClaim");

    if (!preferences.end())
    {
        Serial.println("MQTT credentials not replaced: preferences commit failed");
        http.end();
        return false;
    }

    // Use the canonical values returned by the backend. Do not
    // reconstruct topics locally from ownerUid/deviceID.
    mqttHost = returnedHost;
    mqttPort = returnedPort;
    mqttUsername = returnedUsername;
    mqttPassword = returnedPassword;
    cmdTopic = returnedCmdTopic;
    stateTopic = returnedStateTopic;
    statusTopic = returnedStatusTopic;

    provisioningClaim = "";

    mqttCredentialWarningCount = 0;
    mqttConnectFailures = 0;

    mqttClientObj.setServer(mqttHost.c_str(), mqttPort);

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

void serviceMQTTCredentialRecovery()
{
    if (!mqttCredentialRecoveryPending || otaInProgress ||
        WiFi.status() != WL_CONNECTED)
    {
        return;
    }

    unsigned long now = millis();
    if (mqttCredentialRecoveryAttempts > 0 &&
        now - lastMQTTCredentialRecoveryAttempt <
            MQTT_CREDENTIAL_RECOVERY_COOLDOWN)
    {
        return;
    }

    if (mqttCredentialRecoveryAttempts >= MQTT_CREDENTIAL_RECOVERY_MAX_ATTEMPTS)
    {
        mqttCredentialRecoveryPending = false;
        Serial.println("MQTT credential recovery stopped after bounded retries");
        return;
    }

    lastMQTTCredentialRecoveryAttempt = now;
    mqttCredentialRecoveryAttempts++;
    Serial.print("Requesting MQTT credentials after explicit broker auth rejection (attempt ");
    Serial.print(mqttCredentialRecoveryAttempts);
    Serial.println(")");

    if (bootstrapMQTTCredential())
    {
        mqttCredentialRecoveryPending = false;
        Serial.println("MQTT credential recovery response persisted; reconnect will verify it");
    }
    else if (mqttCredentialRecoveryAttempts >= MQTT_CREDENTIAL_RECOVERY_MAX_ATTEMPTS)
    {
        mqttCredentialRecoveryPending = false;
        Serial.println("MQTT credential recovery exhausted; stored credentials retained");
    }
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
// WiFi is up, before the first mqttClientObj.connect() attempt. It also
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

    if (mqttClientInitialized)
    {
        wifiClient.setX509Time(now);
    }
    return true;
}

// Report a completed OTA only from the firmware running after reboot.
// The persisted record remains intact until the API acknowledges it.
void reportPendingOTASuccess()
{
    static unsigned long lastAttemptMillis = 0;
    static bool attemptedThisBoot = false;
    static bool versionMismatchLogged = false;
    const unsigned long retryInterval = 30000;

    if (attemptedThisBoot && millis() - lastAttemptMillis < retryInterval)
    {
        return;
    }

    if (WiFi.status() != WL_CONNECTED)
    {
        return;
    }

    preferences.begin("wifi", true);
    bool reportPending = preferences.getBool("otaReportPending", false);
    String requestId = preferences.getString("otaRequestId", "");
    String version = preferences.getString("otaVersion", "");
    preferences.end();

    if (!reportPending)
    {
        return;
    }

    if (requestId.length() == 0)
    {
        Serial.println("OTA success reporting skipped: request_id missing");
        return;
    }

    if (version.length() == 0)
    {
        Serial.println("OTA success reporting skipped: version missing");
        return;
    }

    if (version != FIRMWARE_VERSION)
    {
        if (!versionMismatchLogged)
        {
            Serial.print("OTA success report deferred: running firmware ");
            Serial.print(FIRMWARE_VERSION);
            Serial.print(" does not match target ");
            Serial.println(version);
            versionMismatchLogged = true;
        }
        return;
    }

    if (strlen(DRIQON_DEVICE_SECRET_EMBEDDED) < 32)
    {
        Serial.println("OTA success report deferred: registered device secret is unavailable");
        return;
    }

    if (!timeSynced)
    {
        timeSynced = syncTime();
        if (!timeSynced)
        {
            return;
        }
    }

    // Give the HTTPS TLS handshake the available ESP8266 heap.
    // The normal MQTT reconnect loop will reconnect on the next pass.
    if (mqttClientObj.connected())
    {
        mqttClientObj.disconnect();
    }

    lastAttemptMillis = millis();
    attemptedThisBoot = true;

    BearSSL::WiFiClientSecure secureClient;
    BearSSL::X509List apiCaCertList(api_ca_cert);
    secureClient.setTrustAnchors(&apiCaCertList);
    secureClient.setX509Time(time(nullptr));
    secureClient.setBufferSizes(4096, 512);

    HTTPClient http;
    String endpoint = String("https://api.driqon.in/devices/") +
                      deviceID + "/ota/success";
    Serial.print("OTA success report endpoint: ");
    Serial.println(endpoint);
    http.setTimeout(12000);

    if (!http.begin(secureClient, endpoint))
    {
        Serial.println("OTA success report: HTTPS setup failed; will retry");
        return;
    }

    http.setAuthorization(deviceID.c_str(), DRIQON_DEVICE_SECRET_EMBEDDED);
    http.addHeader("Content-Type", "application/json");

    JsonDocument requestDoc;
    requestDoc["request_id"] = requestId;
    requestDoc["version"] = version;
    String requestBody;
    serializeJson(requestDoc, requestBody);

    int httpCode = http.POST(requestBody);
    String responseBody = http.getString();
    http.end();

    if (httpCode < 200 || httpCode >= 300)
    {
        Serial.print("OTA success report response: ");
        Serial.println(responseBody.substring(0, 180));
    }

    JsonDocument responseDoc;
    DeserializationError parseError = deserializeJson(responseDoc, responseBody);
    String responseStatus = parseError ? "" : String(responseDoc["status"] | "");

    if (httpCode >= 200 && httpCode < 300 && responseStatus == "succeeded")
    {
        preferences.begin("wifi", false);
        preferences.remove("otaRequestId");
        preferences.remove("otaVersion");
        preferences.remove("otaReportPending");
        preferences.end();
        Serial.println("OTA success report acknowledged by backend");
        return;
    }

    Serial.print("OTA success report failed (HTTP ");
    Serial.print(httpCode);
    Serial.println("); will retry");
}

void publishPendingOTAFailure()
{
    if (!mqttClientObj.connected() || statusTopic.length() == 0)
    {
        return;
    }

    preferences.begin("wifi", true);
    bool pending = preferences.getBool("otaFailurePending", false);
    String requestId = preferences.getString("otaFailureRequestId", "");
    String version = preferences.getString("otaFailureVersion", "");
    String error = preferences.getString("otaFailureError", "OTA failed");
    uint32_t freeHeap = preferences.getString("otaFailureFreeHeap", "0").toInt();
    uint32_t maxFreeBlock = preferences.getString("otaFailureMaxBlock", "0").toInt();
    preferences.end();
    preferences.releaseMemory();

    if (!pending)
    {
        return;
    }

    JsonDocument report;
    report["command"] = "OTA_RESULT";
    report["status"] = "failed";
    report["request_id"] = requestId;
    report["version"] = version;
    report["error"] = error;
    report["free_heap"] = freeHeap;
    report["max_free_block"] = maxFreeBlock;

    char payload[384];
    size_t payloadLength = serializeJson(report, payload, sizeof(payload));
    if (payloadLength == 0 ||
        !mqttClientObj.publish(statusTopic.c_str(), (const uint8_t*)payload,
                               payloadLength, false))
    {
        Serial.println("OTA failure report publish failed; will retry");
        return;
    }

    preferences.begin("wifi", false);
    preferences.remove("otaFailurePending");
    preferences.remove("otaFailureRequestId");
    preferences.remove("otaFailureVersion");
    preferences.remove("otaFailureError");
    preferences.remove("otaFailureFreeHeap");
    preferences.remove("otaFailureMaxBlock");
    preferences.end();
    preferences.releaseMemory();
    Serial.println("OTA failure report published");
}

// ============================================================
// MQTT RECONNECT
// ============================================================

bool configureMqttPacketBuffer()
{
    if (!initializeMqttClient())
    {
        Serial.println("MQTT packet buffer setup failed: client allocation failed");
        return false;
    }

    const uint16_t requiredSize = 512;
    bool resized = mqttClientObj.setBufferSize(requiredSize);
    uint16_t configuredSize = mqttClientObj.getBufferSize();

    Serial.print("MQTT packet buffer setBufferSize(512): ");
    Serial.println(resized ? "SUCCESS" : "FAILED");
    Serial.print("MQTT packet buffer configured size: ");
    Serial.println(configuredSize);

    return resized && configuredSize >= requiredSize;
}

// ============================================================
// MQTT RECONNECT
// ============================================================

void reconnectMQTT()
{
    /*
      IMPORTANT:

      This function NEVER uses:

          while (!mqttClientObj.connected())

      MQTT reconnect remains completely non-blocking.
    */

    if (otaInProgress || WiFi.status() != WL_CONNECTED ||
        mqttCredentialRecoveryPending)
    {
        return;
    }

    if (!initializeMqttClient())
    {
        return;
    }

    // Ensure inbound MQTT packets (including OTA JSON commands) fit
    // before attempting a broker connection or subscribing.
    if (mqttClientObj.getBufferSize() < 512 && !configureMqttPacketBuffer())
    {
        Serial.println("MQTT connect deferred: packet buffer is below 512 bytes");
        return;
    }

    // --------------------------------------------------------
    // Check MQTT configuration
    // --------------------------------------------------------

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

    // Already connected
    if (mqttClientObj.connected())
    {
        return;
    }

    // --------------------------------------------------------
    // Synchronize time before TLS
    // --------------------------------------------------------

    if (!timeSynced)
    {
        timeSynced = syncTime();

        if (!timeSynced)
        {
            return;
        }
    }

    if (!configureMqttTLS())
    {
        return;
    }

    // --------------------------------------------------------
    // Non-blocking reconnect interval
    // --------------------------------------------------------

    unsigned long currentMillis = millis();

    if (currentMillis - lastMQTTReconnectAttempt <
        MQTT_RECONNECT_INTERVAL)
    {
        return;
    }

    lastMQTTReconnectAttempt = currentMillis;

    Serial.println();
    Serial.println("================================");
    Serial.println("ATTEMPTING MQTT CONNECTION");
    Serial.println("================================");

    Serial.print("Free heap: ");
    Serial.println(ESP.getFreeHeap());

    Serial.print("MQTT Host: ");
    Serial.println(mqttHost);

    Serial.print("MQTT Port: ");
    Serial.println(mqttPort);

    Serial.print("MQTT Username: ");
    Serial.println(mqttUsername);

    // --------------------------------------------------------
    // DNS resolution
    // --------------------------------------------------------

    IPAddress mqttResolvedIP;

    if (WiFi.hostByName(mqttHost.c_str(), mqttResolvedIP))
    {
        Serial.print("MQTT host resolved: ");
        Serial.print(mqttHost);
        Serial.print(" -> ");
        Serial.println(mqttResolvedIP);
    }
    else
    {
        Serial.print("MQTT DNS RESOLUTION FAILED: ");
        Serial.println(mqttHost);

        return;
    }

    // --------------------------------------------------------
    // RAW TCP TEST
    // --------------------------------------------------------
    // This tells us whether ESP can physically reach
    // mqttHost:mqttPort before TLS/MQTT is attempted.
    // --------------------------------------------------------

    Serial.println("Testing raw TCP connection...");

    WiFiClient tcpTest;

    if (tcpTest.connect(mqttResolvedIP, mqttPort))
    {
        Serial.println("RAW TCP: CONNECTED");
        tcpTest.stop();
    }
    else
    {
        Serial.println("RAW TCP: FAILED");

        Serial.println(
            "ESP cannot establish TCP connection to MQTT broker."
        );

        return;
    }

    // --------------------------------------------------------
    // MQTT CONNECT
    // --------------------------------------------------------

    Serial.println("Starting TLS + MQTT connection...");

    bool connected = mqttClientObj.connect(
        deviceID.c_str(),
        mqttUsername.c_str(),
        mqttPassword.c_str(),
        statusTopic.c_str(),
        1,
        true,
        "OFFLINE"
    );

    // --------------------------------------------------------
    // CONNECTION SUCCESS
    // --------------------------------------------------------

    if (connected)
    {
        mqttConnectFailures = 0;
        mqttCredentialRecoveryAttempts = 0;
        mqttCredentialRecoveryPending = false;

        Serial.println();
        Serial.println("==============================");
        Serial.println("MQTT CONNECTED");
        Serial.println("==============================");

        // ----------------------------------------------------
        // Subscribe to command topic
        // ----------------------------------------------------

        Serial.print("Subscribing to: ");
        Serial.println(cmdTopic);

        if (mqttClientObj.subscribe(cmdTopic.c_str()))
        {
            Serial.println("MQTT SUBSCRIBE: SUCCESS");
        }
        else
        {
            Serial.println("MQTT SUBSCRIBE: FAILED");
        }

        // ----------------------------------------------------
        // Publish ONLINE status
        // ----------------------------------------------------

        Serial.println("Publishing ONLINE status...");

        bool statusPublished = mqttClientObj.publish(
            statusTopic.c_str(),
            "ONLINE",
            true
        );

        Serial.print("ONLINE publish: ");
        Serial.println(
            statusPublished ? "SUCCESS" : "FAILED"
        );

#if DRIQON_IS_PIXELS_LIGHT
        publishPixelsState();
#elif DRIQON_IS_MOTION_SENSOR
        publishMotionState();
#else
        // ----------------------------------------------------
        // Publish current relay state
        // ----------------------------------------------------

        Serial.println("Publishing current relay state...");

#if DRIQON_IS_4_NODE
        publishRelayState();
        bool statePublished = true;
#else
        bool statePublished = mqttClientObj.publish(
            stateTopic.c_str(),
            relayState ? "ON" : "OFF",
            true
        );
#endif

        Serial.print("State publish: ");
        Serial.println(
            statePublished ? "SUCCESS" : "FAILED"
        );
#endif

        Serial.print("State topic: ");
        Serial.println(stateTopic);

        // ----------------------------------------------------
        // IMPORTANT DEBUG MARKER
        // ----------------------------------------------------

        Serial.println(
            "MQTT reconnect function finished"
        );
    }

    // --------------------------------------------------------
    // CONNECTION FAILED
    // --------------------------------------------------------

    else
    {
        mqttConnectFailures++;
        int mqttState = mqttClientObj.state();

        // PubSubClient 2.8 maps CONNACK return codes directly to state:
        // 4 = bad username/password, 5 = not authorized. Only these
        // confirmed broker responses may initiate credential recovery.
        if ((mqttState == MQTT_CONNECT_BAD_CREDENTIALS ||
             mqttState == MQTT_CONNECT_UNAUTHORIZED) &&
            mqttCredentialRecoveryAttempts < MQTT_CREDENTIAL_RECOVERY_MAX_ATTEMPTS)
        {
            mqttCredentialRecoveryPending = true;
            Serial.println("Broker explicitly rejected MQTT authentication; recovery queued");
        }

        Serial.println();
        Serial.println("==============================");
        Serial.println("MQTT CONNECTION FAILED");
        Serial.println("==============================");

        Serial.print("PubSubClient state: ");
        Serial.println(mqttState);

        // ----------------------------------------------------
        // BearSSL error
        // ----------------------------------------------------

        int sslErr = wifiClient.getLastSSLError();

        if (sslErr != 0)
        {
            char sslErrMsg[128];

            wifiClient.getLastSSLError(
                sslErrMsg,
                sizeof(sslErrMsg)
            );

            Serial.print("BearSSL error: ");
            Serial.println(sslErrMsg);
        }
        else
        {
            Serial.println(
                "No BearSSL error recorded."
            );
        }

        Serial.print("MQTT failure count: ");
        Serial.println(mqttConnectFailures);

        // ----------------------------------------------------
        // NEVER DELETE MQTT CREDENTIALS HERE
        // ----------------------------------------------------

        if (mqttConnectFailures >= 3)
        {
            Serial.println(
                "MQTT failed 3 times."
            );

            Serial.println(
                "Credentials retained. Retrying..."
            );

            mqttConnectFailures = 0;
        }
    }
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
    Serial.print("MQTT payload length: ");
    Serial.println(length);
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
            Serial.println("MQTT JSON parse: SUCCESS");
            String command = doc["command"] | "";
            command.toUpperCase();

#if DRIQON_IS_4_NODE
            if (handleFourNodeCommand(doc)) return;
#endif

            if (command == "OTA")
            {
                String firmwareURL = doc["url"] | "";
                String requestId = doc["request_id"] | "";
                String version = doc["version"] | "";

                Serial.println("OTA command received");
                Serial.print("OTA URL: ");
                Serial.println(firmwareURL);
                if (requestId.length() > 0)
                {
                    Serial.print("OTA request ID: ");
                    Serial.println(requestId);
                }
                Serial.print("OTA version: ");
                Serial.println(version.length() > 0 ? version : "(missing)");

                if (firmwareURL.length() > 0)
                {
                    if (otaCommandPending)
                    {
                        Serial.println("OTA command rejected: another OTA command is pending");
                    }
                    else if (firmwareURL.length() >= sizeof(pendingOTAURL) ||
                             requestId.length() >= sizeof(pendingOTARequestId) ||
                             version.length() >= sizeof(pendingOTAVersion))
                    {
                        Serial.println("OTA command rejected: one or more fields exceed the fixed buffer");
                    }
                    else
                    {
                        firmwareURL.toCharArray(pendingOTAURL, sizeof(pendingOTAURL));
                        requestId.toCharArray(pendingOTARequestId, sizeof(pendingOTARequestId));
                        version.toCharArray(pendingOTAVersion, sizeof(pendingOTAVersion));
                        otaCommandPending = true;
                        Serial.println("OTA command queued; MQTT callback will release its JSON memory first");
                    }
                }
                else
                {
                    Serial.println("OTA command rejected: URL missing");
                }

                return;
            }
#if DRIQON_IS_PIXELS_LIGHT
            handlePixelsCommand(doc);
            return;
#endif
        }
        else
        {
            Serial.print("MQTT JSON parse: FAILED: ");
            Serial.println(error.c_str());
        }
    }
    else
    {
        Serial.println("MQTT JSON parse: SKIPPED (payload is not a JSON object)");
    }

#if DRIQON_IS_PIXELS_LIGHT
    if (msg == "STATUS")
    {
        publishPixelsState();
        if (mqttClientObj.connected())
            mqttClientObj.publish(statusTopic.c_str(), "ONLINE", true);
        return;
    }
#elif DRIQON_IS_MOTION_SENSOR
    // Motion devices expose read-only state. ON/OFF commands never
    // operate a relay; STATUS returns the current PIR state.
    if (msg == "STATUS")
    {
        publishMotionState();
        if (mqttClientObj.connected())
            mqttClientObj.publish(statusTopic.c_str(), "ONLINE", true);
        return;
    }

    if (msg == "ON" || msg == "OFF")
    {
        Serial.println("Ignoring relay command on motion_sensor device");
        return;
    }
#else
    // ==========================================================
    // ON
    // ==========================================================

    if (msg == "ON")
    {
#if DRIQON_IS_4_NODE
        for (uint8_t i = 0; i < 4; i++) relayStates[i] = true;
        relayState = true;
#else
        relayState = true;
#endif

        applyRelayState();
        saveRelayState();

        Serial.println("MQTT: Relay ON");

        if (mqttClientObj.connected())
        {
            Serial.println("ON PUBLISHED ON TOPIC");
#if DRIQON_IS_4_NODE
            publishRelayState();
#else
            mqttClientObj.publish(stateTopic.c_str(), "ON", true);
#endif
            mqttClientObj.publish(statusTopic.c_str(), "ONLINE", true);
        }

        return;
    }

    // ==========================================================
    // OFF
    // ==========================================================

    if (msg == "OFF")
    {
#if DRIQON_IS_4_NODE
        for (uint8_t i = 0; i < 4; i++) relayStates[i] = false;
        relayState = false;
#else
        relayState = false;
#endif

        applyRelayState();
        saveRelayState();

        Serial.println("MQTT: Relay OFF");

        if (mqttClientObj.connected())
        {
#if DRIQON_IS_4_NODE
            publishRelayState();
#else
            mqttClientObj.publish(stateTopic.c_str(), "OFF", true);
#endif
            mqttClientObj.publish(statusTopic.c_str(), "ONLINE", true);
        }

        return;
    }

    // ==========================================================
    // STATUS
    // ==========================================================

    if (msg == "STATUS")
    {
        if (mqttClientObj.connected())
        {
#if DRIQON_IS_4_NODE
            publishRelayState();
#else
            mqttClientObj.publish(stateTopic.c_str(), relayState ? "ON" : "OFF", true);
#endif
            mqttClientObj.publish(statusTopic.c_str(), "ONLINE", true);

            Serial.println("Status sent");
        }

        return;
    }
#endif
}

#endif // DRIQON_MQTT_H
