#ifndef DRIQON_OTA_UPDATE_H
#define DRIQON_OTA_UPDATE_H

// ============================================================
// ota_update.h â€” HTTP OTA firmware update, triggered via the
// MQTT {"command":"OTA","url":...} message (see mqtt.h callback()).
// ============================================================

// ============================================================
// HTTP OTA FIRMWARE UPDATE
// ============================================================

void clearPendingOTAReport()
{
    preferences.begin("wifi", false);
    preferences.remove("otaRequestId");
    preferences.remove("otaVersion");
    preferences.remove("otaReportPending");
    preferences.end();
    preferences.releaseMemory();
}

uint8_t otaProgressThreshold = 10;
char otaLastError[128] = "OTA did not complete";
uint32_t otaLastFreeHeap = 0;
uint32_t otaLastMaxFreeBlock = 0;

void setOTAError(const char* error)
{
    strncpy(otaLastError, error ? error : "OTA failed", sizeof(otaLastError) - 1);
    otaLastError[sizeof(otaLastError) - 1] = '\0';
}

bool downloadAndInstallFirmwareOnce(const String& firmwareURL, bool& abortRetries)
{
    const char* hostStart = firmwareURL.c_str();
    if (strncmp(hostStart, "https://", 8) == 0)
        hostStart += 8;

    const char* hostEnd = strpbrk(hostStart, "/:");
    size_t hostLength = hostEnd ? (size_t)(hostEnd - hostStart) : strlen(hostStart);
    char firmwareHost[128];
    if (hostLength == 0 || hostLength >= sizeof(firmwareHost))
    {
        setOTAError("invalid firmware host");
        Serial.println("OTA attempt failed: invalid firmware host");
        abortRetries = true;
        return false;
    }

    memcpy(firmwareHost, hostStart, hostLength);
    firmwareHost[hostLength] = '\0';

    bool mflnSupported = BearSSL::WiFiClientSecure::probeMaxFragmentLength(
        firmwareHost, 443, 512
    );

    BearSSL::X509List apiCaCertList(api_ca_cert);
    uint32_t freeHeap = ESP.getFreeHeap();
    uint32_t maxFreeBlock = ESP.getMaxFreeBlockSize();
    otaLastFreeHeap = freeHeap;
    otaLastMaxFreeBlock = maxFreeBlock;
    Serial.print("OTA pre-connection free heap: ");
    Serial.print(freeHeap);
    Serial.print(" | max free block: ");
    Serial.println(maxFreeBlock);

    bool useFullTLSRecordBuffer = !mflnSupported && maxFreeBlock >= 17500;

    BearSSL::WiFiClientSecure otaClient;
    otaClient.setTrustAnchors(&apiCaCertList);
    otaClient.setX509Time(time(nullptr));
    if (mflnSupported)
    {
        otaClient.setBufferSizes(512, 512);
        Serial.println("TLS MFLN supported; using 512/512-byte buffers");
    }
    else if (useFullTLSRecordBuffer)
    {
        otaClient.setBufferSizes(16384, 512);
        Serial.println("TLS MFLN unavailable; using 16384/512-byte buffers");
    }
    else
    {
        otaClient.setBufferSizes(4096, 512);
        Serial.println("WARNING: TLS heap block below 17500 bytes; using 4096/512-byte buffers. Configure server ssl_buffer_size to 4k.");
    }

    otaClient.setTimeout(65000);

    HTTPClient http;
    http.setTimeout(65000);
    http.setReuse(false);

    Serial.println("Connecting to firmware server...");
    if (!http.begin(otaClient, firmwareURL))
    {
        setOTAError("HTTPS setup failed");
        Serial.println("OTA attempt failed: HTTPS setup failed");
        return false;
    }

    http.addHeader("Accept-Encoding", "identity");
    freeHeap = ESP.getFreeHeap();
    maxFreeBlock = ESP.getMaxFreeBlockSize();
    otaLastFreeHeap = freeHeap;
    otaLastMaxFreeBlock = maxFreeBlock;
    Serial.print("Before firmware TLS connection - free heap: ");
    Serial.print(freeHeap);
    Serial.print(" | max free block: ");
    Serial.println(maxFreeBlock);
    if (!mflnSupported && useFullTLSRecordBuffer && maxFreeBlock < 17500)
    {
        useFullTLSRecordBuffer = false;
        otaClient.setBufferSizes(4096, 512);
        Serial.println("WARNING: heap block shrank below 17500 bytes; using 4096/512-byte buffers. Configure server ssl_buffer_size to 4k.");
    }

    int httpCode = http.GET();
    Serial.print("HTTP response code: ");
    Serial.println(httpCode);
    if (httpCode != HTTP_CODE_OK)
    {
        String httpError = HTTPClient::errorToString(httpCode);
        setOTAError(httpError.c_str());
        Serial.print("HTTP client error: ");
        Serial.println(HTTPClient::errorToString(httpCode));

        char sslErrorBuffer[128] = {0};
        int sslError = otaClient.getLastSSLError(
            sslErrorBuffer, sizeof(sslErrorBuffer)
        );
        if (sslError != 0)
        {
            Serial.print("BearSSL error ");
            Serial.print(sslError);
            Serial.print(": ");
            Serial.println(sslErrorBuffer);
        }

        http.end();
        return false;
    }

    int contentLength = http.getSize();
    Serial.print("Firmware size: ");
    Serial.println(contentLength);
    if (contentLength <= 0)
    {
        setOTAError("invalid firmware size");
        Serial.println("OTA attempt failed: Invalid firmware size");
        http.end();
        return false;
    }

    uint32_t realFlashSize = ESP.getFlashChipRealSize();
    uint32_t configuredFlashSize = ESP.getFlashChipSize();
    uint32_t freeSketchSpace = ESP.getFreeSketchSpace();

    Serial.print("Flash chip real size: ");
    Serial.println(realFlashSize);
    Serial.print("Flash chip configured size: ");
    Serial.println(configuredFlashSize);
    Serial.print("Free sketch space: ");
    Serial.println(freeSketchSpace);

    if (realFlashSize != configuredFlashSize)
    {
        setOTAError("configured flash size does not match physical flash");
        Serial.println("OTA aborted: configured flash size does not match the real chip size");
        abortRetries = true;
        http.end();
        return false;
    }

    if (freeSketchSpace < (uint32_t)contentLength)
    {
        setOTAError("firmware image exceeds free sketch space");
        Serial.println("OTA aborted: free sketch space is smaller than the firmware image");
        abortRetries = true;
        http.end();
        return false;
    }

    if (!Update.begin(contentLength))
    {
        String updateError = Update.getErrorString();
        setOTAError(updateError.c_str());
        Serial.println("OTA attempt failed: Could not start update partition");
        Serial.print("Update error: ");
        Serial.println(Update.getErrorString());
        abortRetries = true;
        http.end();
        return false;
    }

    Serial.println("OTA partition ready");
    WiFiClient* stream = http.getStreamPtr();

    // Update.writeStream() validates the first byte with peek(). Wait
    // for the HTTPS body to arrive so a slow first packet is not
    // mistaken for a bad firmware magic byte.
    unsigned long firstByteWaitStarted = millis();
    while (stream->available() == 0 && stream->connected() &&
           millis() - firstByteWaitStarted < 15000)
    {
        delay(10);
        yield();
    }

    if (stream->available() == 0)
    {
        setOTAError("firmware response body did not start");
        Serial.println("OTA attempt failed: firmware body did not start");
        Update.end(false);
        http.end();
        return false;
    }

    otaProgressThreshold = 10;
    Update.onProgress([](size_t done, size_t total)
    {
        if (total == 0)
        {
            return;
        }

        int percent = (int)((done * 100) / total);
        if (percent >= otaProgressThreshold)
        {
            Serial.print("OTA write progress: ");
            Serial.print(percent);
            Serial.print("% | free heap: ");
            Serial.print(ESP.getFreeHeap());
            Serial.print(" | max free block: ");
            Serial.println(ESP.getMaxFreeBlockSize());
            otaLastFreeHeap = ESP.getFreeHeap();
            otaLastMaxFreeBlock = ESP.getMaxFreeBlockSize();
            otaProgressThreshold = (uint8_t)(percent + 10);
        }
        yield();
    });

    size_t written = Update.writeStream(*stream, 65000);
    Serial.print("Firmware written: ");
    Serial.print(written);
    Serial.print(" of ");
    Serial.println(contentLength);
    Update.onProgress(nullptr);

    if (written != (size_t)contentLength)
    {
        String updateError = Update.getErrorString();
        setOTAError(updateError.c_str());
        Serial.print("OTA attempt incomplete; updater error: ");
        Serial.println(Update.getErrorString());
        Update.end(false);
        http.end();
        return false;
    }

    if (!Update.end())
    {
        String updateError = Update.getErrorString();
        setOTAError(updateError.c_str());
        Serial.print("OTA attempt failed at finalization: ");
        Serial.println(Update.getErrorString());
        http.end();
        return false;
    }

    if (!Update.isFinished())
    {
        setOTAError("updater did not finish");
        Serial.println("OTA attempt failed: Update not finished");
        http.end();
        return false;
    }

    http.end();
    return true;
}

void clearPendingBootOTA()
{
    preferences.begin("wifi", false);
    preferences.remove("otaPending");
    preferences.remove("otaUrl");
    preferences.remove("otaAttemptCount");
    preferences.end();
    preferences.releaseMemory();
}

void saveOTAFailure(const String& requestId, const String& version)
{
    preferences.begin("wifi", false);
    preferences.putBool("otaFailurePending", true);
    preferences.putString("otaFailureRequestId", requestId);
    preferences.putString("otaFailureVersion", version);
    preferences.putString("otaFailureError", otaLastError);
    preferences.putString("otaFailureFreeHeap", String(otaLastFreeHeap));
    preferences.putString("otaFailureMaxBlock", String(otaLastMaxFreeBlock));
    preferences.remove("otaPending");
    preferences.remove("otaUrl");
    preferences.remove("otaAttemptCount");
    preferences.remove("otaReportPending");
    preferences.remove("otaRequestId");
    preferences.remove("otaVersion");
    preferences.end();
    preferences.releaseMemory();
}

bool connectWiFiForPendingOTA()
{
    preferences.begin("wifi", true);
    String ssid = preferences.getString("ssid", "");
    String password = preferences.getString("pass", "");
    preferences.end();
    preferences.releaseMemory();

    if (ssid.length() == 0)
    {
        setOTAError("saved WiFi credentials are missing");
        return false;
    }

    WiFi.mode(WIFI_STA);
    WiFi.begin(ssid.c_str(), password.c_str());
    ssid = String();
    password = String();

    unsigned long started = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - started < 30000)
    {
        delay(100);
        yield();
    }

    if (WiFi.status() != WL_CONNECTED)
    {
        setOTAError("WiFi connection timed out in OTA boot mode");
        return false;
    }

    configTime(0, 0, "pool.ntp.org", "time.nist.gov");
    started = millis();
    while (time(nullptr) < 1600000000 && millis() - started < 30000)
    {
        delay(100);
        yield();
    }

    if (time(nullptr) < 1600000000)
    {
        setOTAError("NTP time sync failed; HTTPS certificate validation unavailable");
        return false;
    }

    timeSynced = true;
    return true;
}

bool runPendingOTAAtBoot()
{
    preferences.begin("wifi", false);
    bool pending = preferences.getBool("otaPending", false);
    if (!pending)
    {
        preferences.end();
        preferences.releaseMemory();
        return false;
    }

    String firmwareURL = preferences.getString("otaUrl", "");
    String requestId = preferences.getString("otaRequestId", "");
    String version = preferences.getString("otaVersion", "");
    int attemptCount = preferences.getString("otaAttemptCount", "0").toInt() + 1;
    preferences.putString("otaAttemptCount", String(attemptCount));
    preferences.end();
    preferences.releaseMemory();

    otaInProgress = true;
    otaLastFreeHeap = ESP.getFreeHeap();
    otaLastMaxFreeBlock = ESP.getMaxFreeBlockSize();
    Serial.println("================================");
    Serial.print("OTA mode boot attempt ");
    Serial.println(attemptCount);
    Serial.print("OTA-mode start free heap: ");
    Serial.print(otaLastFreeHeap);
    Serial.print(" | max free block: ");
    Serial.println(otaLastMaxFreeBlock);
    Serial.println("================================");

    if (attemptCount > 3)
    {
        setOTAError("OTA boot attempt limit exceeded");
        saveOTAFailure(requestId, version);
        otaInProgress = false;
        return false;
    }

    if (firmwareURL.length() == 0 || !firmwareURL.startsWith("https://"))
    {
        setOTAError("OTA URL is missing or is not HTTPS");
        saveOTAFailure(requestId, version);
        otaInProgress = false;
        return false;
    }

    Serial.println("Starting WiFi-only OTA boot");
    if (!connectWiFiForPendingOTA())
    {
        otaLastFreeHeap = ESP.getFreeHeap();
        otaLastMaxFreeBlock = ESP.getMaxFreeBlockSize();
        saveOTAFailure(requestId, version);
        otaInProgress = false;
        return false;
    }

    Serial.print("OTA-mode heap before download: ");
    Serial.print(ESP.getFreeHeap());
    Serial.print(" | max free block: ");
    Serial.println(ESP.getMaxFreeBlockSize());

    bool updateInstalled = false;
    const uint8_t maxDownloadAttempts = 3;
    for (uint8_t attempt = 1; attempt <= maxDownloadAttempts; ++attempt)
    {
        Serial.print("OTA download attempt ");
        Serial.print(attempt);
        Serial.print(" of ");
        Serial.println(maxDownloadAttempts);

        bool abortRetries = false;
        if (downloadAndInstallFirmwareOnce(firmwareURL, abortRetries))
        {
            updateInstalled = true;
            break;
        }

        if (abortRetries)
        {
            break;
        }

        if (attempt < maxDownloadAttempts)
        {
            Serial.println("OTA download failed; retrying in 3 seconds");
            delay(3000);
        }
    }

    if (!updateInstalled)
    {
        otaLastFreeHeap = ESP.getFreeHeap();
        otaLastMaxFreeBlock = ESP.getMaxFreeBlockSize();
        Serial.print("OTA failed: ");
        Serial.println(otaLastError);
        saveOTAFailure(requestId, version);
        otaInProgress = false;
        return false;
    }

    preferences.begin("wifi", false);
    if (requestId.length() > 0 && version.length() > 0)
    {
        preferences.putString("otaRequestId", requestId);
        preferences.putString("otaVersion", version);
        preferences.putBool("otaReportPending", true);
    }
    else
    {
        preferences.remove("otaRequestId");
        preferences.remove("otaVersion");
        preferences.remove("otaReportPending");
    }
    preferences.remove("otaPending");
    preferences.remove("otaUrl");
    preferences.remove("otaAttemptCount");
    preferences.end();
    preferences.releaseMemory();

    otaInProgress = false;
    Serial.println("OTA installed; restarting into updated firmware");
    delay(500);
    ESP.restart();
    return true;
}

bool updateFirmware(const char* firmwareURLText, const char* requestIdText, const char* versionText)
{
    String firmwareURL = firmwareURLText ? firmwareURLText : "";
    String requestId = requestIdText ? requestIdText : "";
    String version = versionText ? versionText : "";

    if (otaInProgress)
    {
        Serial.println("OTA already in progress");
        return false;
    }

    if (firmwareURL.length() == 0 || !firmwareURL.startsWith("https://"))
    {
        Serial.println("OTA command rejected: URL is missing or is not HTTPS");
        return false;
    }

    otaInProgress = true;
    buttonWatchdogTicker.detach();

    preferences.begin("wifi", false);
    preferences.putBool("otaPending", true);
    preferences.putString("otaUrl", firmwareURL);
    preferences.putString("otaRequestId", requestId);
    preferences.putString("otaVersion", version);
    preferences.putString("otaAttemptCount", "0");
    preferences.putBool("otaReportPending", false);
    preferences.end();
    preferences.releaseMemory();

    Serial.println("OTA command persisted; rebooting into WiFi-only OTA mode");
    if (mqttClientObj.connected())
    {
        mqttClientObj.publish(statusTopic.c_str(), "OTA_STARTED", true);
        delay(100);
        mqttClientObj.disconnect();
    }

    delay(250);
    ESP.restart();
    return true;
}

#endif // DRIQON_OTA_UPDATE_H
