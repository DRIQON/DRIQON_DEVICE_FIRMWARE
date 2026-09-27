#ifndef DRIQON_OTA_UPDATE_H
#define DRIQON_OTA_UPDATE_H

// ============================================================
// ota_update.h — HTTP OTA firmware update, triggered via the
// MQTT {"command":"OTA","url":...} message (see mqtt.h callback()).
// ============================================================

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
    http.setTimeout(5000);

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

#endif // DRIQON_OTA_UPDATE_H
