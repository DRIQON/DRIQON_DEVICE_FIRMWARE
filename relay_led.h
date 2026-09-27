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
    digitalWrite(relay, relayState ? HIGH : LOW);
}


void saveRelayState()
{
    preferences.begin("wifi", false);
    preferences.putBool("relay_state", relayState);
    preferences.end();
}


void publishRelayState()
{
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
}


// Used by normal application code only.
// The physical button never calls this from its ISR.
void toggleRelay()
{
    relayState = !relayState;

    applyRelayState();
    saveRelayState();
    publishRelayState();

    Serial.print("Relay toggled to ");
    Serial.println(relayState ? "ON" : "OFF");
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
        // Solid, tied to relay state
        digitalWrite(Blue_led, relayState ? HIGH : LOW);
    }
}

#endif // DRIQON_RELAY_LED_H
