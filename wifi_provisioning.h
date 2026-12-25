#ifndef DRIQON_WIFI_PROVISIONING_H
#define DRIQON_WIFI_PROVISIONING_H

// ============================================================
// wifi_provisioning.h — WiFi (re)connect, the provisioning AP,
// and every HTTP route the mobile app talks to (/configure,
// /update-wifi, /scan, /device-info).
// ============================================================

void enableWiFiStabilitySettings()
{
    // Let the ESP8266 SDK restore the station link after brief AP
    // dropouts. Credentials are stored by the application, so avoid
    // writing SDK WiFi settings to flash on each reconnect attempt.
    WiFi.setAutoReconnect(true);
    WiFi.persistent(false);

    // Keep the radio responsive instead of entering modem sleep. This
    // is appropriate for a powered device and can help in busy WiFi
    // environments.
    WiFi.setSleepMode(WIFI_NONE_SLEEP);
}

void reconnectWiFi()
{
    if (otaInProgress)
    {
        return;
    }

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
    if (otaInProgress)
    {
        return;
    }

    Serial.println("Starting provisioning AP...");

    String apName = "DRIQON_" + deviceID;

    WiFi.mode(WIFI_AP_STA);
    enableWiFiStabilitySettings();
    WiFi.softAP(apName.c_str());

    provisioningAPStarted = true;

    Serial.print("AP started: ");
    Serial.println(apName);

    Serial.print("AP IP address: ");
    Serial.println(WiFi.softAPIP());
}

void reset_wifi_credential()
{
    if (otaInProgress)
    {
        return;
    }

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

#if !DRIQON_IS_4_NODE
    digitalWrite(buzzer, HIGH);
    delay(300);
    digitalWrite(buzzer, LOW);
#endif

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
    enableWiFiStabilitySettings();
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
// mDNS ADVERTISEMENT
// ============================================================
// NEW FEATURE: once the ESP is on the home WiFi network, it
// advertises itself as <prefix><deviceID>.local (mDNS/Bonjour) so
// the mobile app — now also on the home network, no longer on the
// ESP's AP — can find the device by hostname instead of needing an
// IP address, in order to POST the provisioning key to /provision.
//
// Started centrally from loop() the moment WiFi.status() becomes
// WL_CONNECTED (see mdnsStarted in the main .ino), so this covers
// every path that brings WiFi up: initial provisioning below,
// updateWiFiCredentials(), and a normal boot with saved credentials.
// ============================================================

void startDeviceMDNS()
{
    String hostname = String(MDNS_HOSTNAME_PREFIX) + deviceID;
    hostname.toLowerCase();

    if (MDNS.begin(hostname))
    {
        MDNS.addService("http", "tcp", 80);

        Serial.print("mDNS responder started: ");
        Serial.print(hostname);
        Serial.println(".local");
    }
    else
    {
        Serial.println("mDNS responder FAILED to start");
    }
}


// ============================================================
// STEP 1 OF PROVISIONING: RECEIVE WIFI CREDENTIALS
// ============================================================
// NEW PROVISIONING FLOW:
//   1. App sends {ssid, password} here (this function). ESP saves
//      them, drops the provisioning AP, and connects to the home
//      WiFi. (No ownerUid / provisioning_claim in this step.)
//   2. ESP starts mDNS (see startDeviceMDNS(), fired from loop()
//      once connected) so it is reachable at
//      driqon-<deviceID>.local on the home network.
//   3. App discovers the device via that mDNS name and POSTs the
//      provisioning key to /provision — see handleProvisionKey()
//      below.
//   4. Receiving the provisioning key there arms the existing,
//      unchanged MQTT-bootstrap grace period; loop()'s existing
//      bootstrap block then calls the existing bootstrap URL
//      exactly as before. Nothing about that part changed.
// ============================================================

void configureWiFi()
{
    Serial.println();
    Serial.println("=========== NEW REQUEST ===========");

    String body = server.arg("plain");

    Serial.println("Provisioning request received (WiFi credentials)");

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

    Serial.println();
    Serial.println("JSON Parsed Successfully");
    Serial.print("SSID: ");
    Serial.println(ssid);

    if (ssid.length() == 0)
    {
        server.send(
            400,
            "application/json",
            "{\"success\":false,\"message\":\"ssid is required\"}"
        );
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
    response += "\"hardware_version\":\"" + String(HARDWARE_VERSION) + "\",";
    response += "\"mdns_hostname\":\"" + (String(MDNS_HOSTNAME_PREFIX) + deviceID) + ".local\"";
    response += "}";

    server.send(200, "application/json", response);

    delay(2000);

    Serial.println("Sending device information JSON to application...");
    Serial.println(response);
    Serial.println("Provisioning response sent successfully");
    Serial.println("Continuing provisioning without artificial delay...");

    // ==========================================================
    // SAVE WIFI CREDENTIALS
    // ==========================================================
    // Owner UID and the provisioning claim are NOT part of this
    // request anymore — they arrive later via /provision, once the
    // app has found this device on the home network via mDNS.

    preferences.begin("wifi", false);
    preferences.putString("ssid", ssid);
    preferences.putString("pass", password);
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
    //
    // As requested: the AP comes down here, as soon as the WiFi
    // credentials are received, not after the provisioning key
    // arrives later.

    server.client().flush();
    delay(200);

    WiFi.softAPdisconnect(true);

    provisioningAPStarted = false;

    WiFi.mode(WIFI_STA);
    enableWiFiStabilitySettings();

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

#if !DRIQON_IS_4_NODE
        digitalWrite(buzzer, HIGH);
#endif
        digitalWrite(Blue_led, HIGH);

        delay(500);

#if !DRIQON_IS_4_NODE
        digitalWrite(buzzer, LOW);
#endif
        digitalWrite(Blue_led, LOW);

        // mDNS is started from loop() the moment it sees
        // WL_CONNECTED (see mdnsStarted), so nothing else to do
        // here. The app is expected to now look for
        // driqon-<deviceID>.local and POST /provision to it.

        Serial.println("Waiting for provisioning key via /provision (mDNS)...");

        return;
    }

    // ==========================================================
    // FAILURE
    // ==========================================================

    Serial.println();
    Serial.println("WiFi Connection Failed");

#if !DRIQON_IS_4_NODE
    digitalWrite(red_led, HIGH);
    delay(500);
    digitalWrite(red_led, LOW);
#endif

    /*
      We do NOT delete the credentials here.

      The ESP can retry later.
    */

    startProvisioningAP();
}


// ============================================================
// STEP 2 OF PROVISIONING: RECEIVE THE PROVISIONING KEY
// ============================================================
// Called once the app has discovered this device at
// driqon-<deviceID>.local on the home network and POSTs the
// owner UID + provisioning claim here. From this point on,
// everything is EXACTLY as it was before this feature: saving the
// claim, arming the grace period, and loop()'s existing bootstrap
// block calling the existing bootstrap URL are all unchanged.
// ============================================================

void handleProvisionKey()
{
    Serial.println();
    Serial.println("=========== PROVISION KEY RECEIVED ===========");

    if (WiFi.status() != WL_CONNECTED)
    {
        server.send(
            400,
            "application/json",
            "{\"success\":false,\"message\":\"Device is not connected to WiFi yet\"}"
        );
        return;
    }

    String body = server.arg("plain");

    JsonDocument doc;

    DeserializationError error = deserializeJson(doc, body);

    if (error)
    {
        Serial.print("JSON Parse Failed: ");
        Serial.println(error.c_str());

        server.send(400, "application/json", "{\"success\":false,\"message\":\"Invalid JSON\"}");

        return;
    }

    Serial.println("About to read ownerUid...");

    String ownerUid = doc["ownerUid"] | "";

    Serial.print("ownerUid = [");
    Serial.print(ownerUid);
    Serial.println("]");

    Serial.println("About to read provisioning_claim...");

    String claim = doc["provisioning_claim"] | "";

    Serial.print("provisioning_claim = [");
    Serial.print(claim);
    Serial.println("]");

    Serial.println("Finished reading JSON fields.");

    // Accept the camelCase form too so the mobile app can use either style.
    if (claim.length() == 0)
    {
        claim = doc["provisioningClaim"] | "";
    }

    Serial.print("Owner UID: ");
    Serial.println(ownerUid);

    if (ownerUid.length() == 0 || claim.length() == 0)
    {
        server.send(
            400,
            "application/json",
            "{\"success\":false,\"message\":\"ownerUid and provisioning_claim are required\"}"
        );
        return;
    }

    provisioningClaim = claim;

    preferences.begin("wifi", false);
    preferences.putString("ownerUid", ownerUid);
    preferences.putString("provisioningClaim", provisioningClaim);
    preferences.end();

    Serial.println("Provisioning claim saved");

    // ------------------------------------------------------
    // Same grace-period arming as before (see FIX 2026-09-23 at
    // the top of the original file): give the backend a moment
    // in case the app's own device-registration call is still
    // in flight, then let loop()'s existing, unchanged bootstrap
    // block call the existing bootstrap URL on its normal
    // interval.
    // ------------------------------------------------------

    String response = "{";
    response += "\"success\":true,";
    response += "\"device_id\":\"" + deviceID + "\",";
    response += "\"mac_address\":\"" + WiFi.macAddress() + "\",";
    response += "\"device_type\":\"" + String(DEVICE_TYPE) + "\",";
    response += "\"firmware_version\":\"" + String(FIRMWARE_VERSION) + "\",";
    response += "\"hardware_version\":\"" + String(HARDWARE_VERSION) + "\"";
    response += "}";

    server.send(200, "application/json", response);

    delay(200);

    Serial.print("MQTT credential bootstrap will begin in ");
    Serial.print(MQTT_BOOTSTRAP_GRACE_PERIOD / 1000);
    Serial.println("s, giving the app time to register the device.");
}

#endif // DRIQON_WIFI_PROVISIONING_H
