#ifndef DRIQON_RELAY_LED_H
#define DRIQON_RELAY_LED_H

// ============================================================
// relay_led.h — relay control + status LED
// ============================================================

// ============================================================
// BUTTON / RELAY / LED / WIFI-PROVISIONING IMPLEMENTATIONS
// ============================================================

void applyRelayState()
{
#if !DRIQON_IS_MOTION_SENSOR
    digitalWrite(relay, relayState ? HIGH : LOW);
#endif
}


void saveRelayState()
{
#if !DRIQON_IS_MOTION_SENSOR
    preferences.begin("wifi", false);
    preferences.putBool("relay_state", relayState);
    preferences.end();
#endif
}


void publishRelayState()
{
#if !DRIQON_IS_MOTION_SENSOR
    Serial.println("=== publishRelayState() START ===");

    Serial.print("MQTT connected: ");
    Serial.println(client.connected() ? "YES" : "NO");

    Serial.print("State topic: ");
    Serial.println(stateTopic);

    Serial.print("State value: ");
    Serial.println(relayState ? "ON" : "OFF");

    if (client.connected())
    {
        Serial.println("Calling client.publish()...");

        bool published = client.publish(
            stateTopic.c_str(),
            relayState ? "ON" : "OFF",
            true
        );

        Serial.print("State publish: ");
        Serial.println(published ? "SUCCESS" : "FAILED");

        Serial.println("client.publish() returned");
    }
    else
    {
        Serial.println("State publish skipped: MQTT NOT CONNECTED");
    }

    Serial.println("=== publishRelayState() END ===");
#endif
}


// Used by normal application code only.
// The physical button never calls this from its ISR.
void toggleRelay()
{
#if !DRIQON_IS_MOTION_SENSOR
    relayState = !relayState;

    applyRelayState();
    saveRelayState();
    publishRelayState();

    Serial.print("Relay toggled to ");
    Serial.println(relayState ? "ON" : "OFF");
#endif
}



void updateBlueLED()
{
    // FIX (2026-09-26 v2): while the reset button is held down, the
    // watchdog owns this LED directly for instant feedback — don't
    // let the normal WiFi/MQTT/relay blink logic override it.
    if (resetLedOverrideActive)
    {
        return;
    }

    bool offline = (WiFi.status() != WL_CONNECTED) || !client.connected();

    if (offline)
    {
        unsigned long currentMillis = millis();

        if (currentMillis - previousLedMillis >= LED_BLINK_INTERVAL)
        {
            previousLedMillis = currentMillis;
            ledState = !ledState;
            digitalWrite(Blue_led, ledState);
        }
    }
    else
    {
#if DRIQON_IS_MOTION_SENSOR
        digitalWrite(Blue_led, motionDetected ? HIGH : LOW);
#else
        // Solid, tied to relay state
        digitalWrite(Blue_led, relayState ? HIGH : LOW);
#endif
    }
}

void publishMotionState()
{
#if DRIQON_IS_MOTION_SENSOR
    if (!client.connected() || stateTopic.length() == 0)
        return;

    const char* state = motionDetected ? "detected" : "clear";
    bool published = client.publish(stateTopic.c_str(), state, true);
    Serial.print("Motion state publish (");
    Serial.print(state);
    Serial.print("): ");
    Serial.println(published ? "SUCCESS" : "FAILED");
#endif
}

void updateMotionSensor()
{
#if DRIQON_IS_MOTION_SENSOR
    // Sample periodically so brief electrical noise does not create
    // an MQTT state transition on every loop iteration.
    if (millis() - lastMotionSampleMillis < 50)
        return;

    lastMotionSampleMillis = millis();
    bool currentMotion = digitalRead(motion_sensor_pin) == HIGH;

    if (currentMotion)
    {
        motionClearPending = false;

        if (!motionDetected)
        {
            motionDetected = true;
            Serial.println("PIR motion: detected");
            publishMotionState();
        }
        return;
    }

    if (!motionDetected)
    {
        motionClearPending = false;
        return;
    }

    if (!motionClearPending)
    {
        motionClearPending = true;
        motionClearStartMillis = millis();
        return;
    }

    if (millis() - motionClearStartMillis >= MOTION_CLEAR_DELAY)
    {
        motionDetected = false;
        motionClearPending = false;
        Serial.println("PIR motion: clear (LOW stable for 30 seconds)");
        publishMotionState();
    }
#endif
}

#endif // DRIQON_RELAY_LED_H
