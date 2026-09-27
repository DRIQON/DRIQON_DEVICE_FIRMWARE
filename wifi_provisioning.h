#ifndef DRIQON_WIFI_PROVISIONING_H
#define DRIQON_WIFI_PROVISIONING_H

// ============================================================
// wifi_provisioning.h — WiFi (re)connect, the provisioning AP,
// and every HTTP route the mobile app talks to (/configure,
// /update-wifi, /scan, /device-info).
// ============================================================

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
    Serial.println("Button held 10s — resetting WiFi credentials");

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

    // FIX (2026-09-23): give the TCP response time to actually leave
    // the radio before we tear the AP interface down, otherwise the
    // phone can lose the connection before it finishes reading the
    // HTTP response body.
    server.client().flush();
    delay(200);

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
    // DROP THE PROVISIONING AP
    // ==========================================================
    // FIX (2026-09-23): the AP used to be torn down right here with
    // no delay, which can cut off the TCP response before the phone
    // has actually read it (the response was written to the socket,
    // but WiFi.softAPdisconnect() drops the radio link out from
    // under it before the phone's TCP stack finishes the read).
    // Flush + a short delay lets the "success" response actually
    // reach the phone before we switch the ESP off the AP and onto
    // the target WiFi network, so the phone's own WiFi manager can
    // then reliably reconnect to the home network.

    server.client().flush();
    delay(200);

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

        // ------------------------------------------------------
        // FIX (2026-09-23): do NOT call bootstrapMQTTCredential()
        // synchronously here. The mobile app still needs to
        // register this device with the backend (using the same
        // provisioning_claim) before that endpoint will have
        // anything to return — calling it immediately can race
        // the app and fail.
        //
        // Instead, arm a grace period. loop()'s existing bootstrap
        // block (interval-driven, already non-blocking) will wait
        // out MQTT_BOOTSTRAP_GRACE_PERIOD before making its first
        // attempt, then retry on the normal interval exactly as
        // before if it doesn't succeed right away.
        // ------------------------------------------------------

        bootstrapGraceStartMillis = millis();
        bootstrapGraceActive = true;
        lastMQTTBootstrapAttempt = millis();

        Serial.print("MQTT credential bootstrap will begin in ");
        Serial.print(MQTT_BOOTSTRAP_GRACE_PERIOD / 1000);
        Serial.println("s, giving the app time to register the device.");

        return;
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

#endif // DRIQON_WIFI_PROVISIONING_H
