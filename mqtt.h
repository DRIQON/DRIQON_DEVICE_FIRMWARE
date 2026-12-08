#ifndef DRIQON_MQTT_H
#define DRIQON_MQTT_H

#include "environment.h"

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

    // Use the canonical values returned by the backend.
    // Do not reconstruct topics locally from ownerUid/deviceID.
    mqttHost = returnedHost;
    mqttPort = returnedPort;

    mqttUsername = returnedUsername;
    mqttPassword = returnedPassword;
    // mqttPassword = "1234";

    cmdTopic = returnedCmdTopic;
    stateTopic = returnedStateTopic;
    statusTopic = returnedStatusTopic;

    preferences.begin("wifi", false);

    preferences.putString("mqttUsername", mqttUsername);
    preferences.putString("mqttPassword", mqttPassword);
    preferences.putString("mqttHost", mqttHost);
    preferences.putString("mqttPort", String(mqttPort));
    if (returnedOwnerUID.length() > 0)
        preferences.putString("ownerUid", returnedOwnerUID);
    preferences.putString("cmdTopic", cmdTopic);
    preferences.putString("stateTopic", stateTopic);
    preferences.putString("statusTopic", statusTopic);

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
// MQTT RECONNECT
// ============================================================

// ============================================================
// MQTT RECONNECT
// ============================================================

void reconnectMQTT()
{
    /*
      IMPORTANT:

      This function NEVER uses:

          while (!client.connected())

      MQTT reconnect remains completely non-blocking.
    */

    if (WiFi.status() != WL_CONNECTED)
    {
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
    if (client.connected())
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

    bool connected = client.connect(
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

        Serial.println();
        Serial.println("==============================");
        Serial.println("MQTT CONNECTED");
        Serial.println("==============================");

        // ----------------------------------------------------
        // Subscribe to command topic
        // ----------------------------------------------------

        Serial.print("Subscribing to: ");
        Serial.println(cmdTopic);

        if (client.subscribe(cmdTopic.c_str()))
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

        bool statusPublished = client.publish(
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

        bool statePublished = client.publish(
            stateTopic.c_str(),
            relayState ? "ON" : "OFF",
            true
        );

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

        Serial.println();
        Serial.println("==============================");
        Serial.println("MQTT CONNECTION FAILED");
        Serial.println("==============================");

        Serial.print("PubSubClient state: ");
        Serial.println(client.state());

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
#if DRIQON_IS_PIXELS_LIGHT
            handlePixelsCommand(doc);
            return;
#endif
        }
        else
        {
            Serial.print("JSON parse failed: ");
            Serial.println(error.c_str());
        }
    }

#if DRIQON_IS_PIXELS_LIGHT
    if (msg == "STATUS")
    {
        publishPixelsState();
        if (client.connected())
            client.publish(statusTopic.c_str(), "ONLINE", true);
        return;
    }
#elif DRIQON_IS_MOTION_SENSOR
    // Motion devices expose read-only state. ON/OFF commands never
    // operate a relay; STATUS returns the current PIR state.
    if (msg == "STATUS")
    {
        publishMotionState();
        if (client.connected())
            client.publish(statusTopic.c_str(), "ONLINE", true);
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
#endif
}

#endif // DRIQON_MQTT_H
