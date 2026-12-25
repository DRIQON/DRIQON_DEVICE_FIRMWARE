#ifndef DRIQON_BUTTON_WATCHDOG_H
#define DRIQON_BUTTON_WATCHDOG_H

// ============================================================
// button_watchdog.h — physical button: short-press relay toggle
// (ISR-driven) and the 10s-hold emergency factory-reset watchdog
// (raw-pin-polling, Ticker-driven). Also owns the credential
// wipe + post-boot recovery of an emergency reset.
// ============================================================

// ============================================================
// EMERGENCY PHYSICAL BUTTON PATH
// ============================================================
//
// SHORT PRESS (relay toggle): still interrupt-driven, via
// buttonISR() below. This is fine to keep on interrupts because
// missing an occasional short-press edge just means "try again",
// with no safety/reliability consequence.
//
// LONG PRESS (10s emergency reset): FIX (2026-09-26) — this is
// now handled entirely by buttonWatchdog(), which polls the raw
// pin directly and does NOT depend on buttonISR() having fired
// at all. See the FIX note at the top of the file for why the
// old interrupt-dependent version was unreliable.
//
// No filesystem, MQTT, String, Serial(long), delay(long) or other
// long-blocking operation is performed by buttonISR().
// ============================================================

void IRAM_ATTR buttonISR()
{
    // Never treat the GPIO0 boot-level transition as a user press.
    if (!buttonInputArmed)
    {
        return;
    }

    uint32_t nowMicros = micros();

    // Simple hardware debounce.
    if ((uint32_t)(nowMicros - lastButtonInterruptMicros) <
        (BUTTON_DEBOUNCE_TIME * 1000UL))
    {
        return;
    }

    lastButtonInterruptMicros = nowMicros;

    bool pressed = (digitalRead(button) == LOW);

    if (pressed)
    {
        buttonPressedISR = true;
        buttonLongPressDetected = false;
        buttonPressStartISR = millis();
        return;
    }

    // Release.
    if (!buttonPressedISR)
    {
        return;
    }

    buttonPressedISR = false;

    uint32_t pressDuration = millis() - buttonPressStartISR;

    if (pressDuration < BUTTON_RESET_TIME &&
        !buttonLongPressDetected)
    {
#if !DRIQON_IS_MOTION_SENSOR
        // SHORT PRESS:
        // Change the actual relay immediately, even if loop() is
        // blocked inside HTTP/MQTT/OTA.
        relayState = !relayState;
#if DRIQON_IS_4_NODE
        for (uint8_t i = 0; i < 4; i++) relayStates[i] = relayState;
#endif
        digitalWrite(relay, relayState ? HIGH : LOW);
#if DRIQON_IS_4_NODE
        digitalWrite(relay2, relayState ? HIGH : LOW);
        digitalWrite(relay3, relayState ? HIGH : LOW);
        digitalWrite(relay4, relayState ? HIGH : LOW);
#endif

        // Persist/publish later from loop().
        buttonRelayEvent = true;
#endif
    }
}

// ============================================================
// FIX (2026-09-26): EMERGENCY RESET WATCHDOG — POLL-BASED,
// INTERRUPT-INDEPENDENT.
// ============================================================
// The old version of this function only counted a hold while the
// volatile flag `buttonPressedISR` was true. That flag is set
// ONLY inside buttonISR(), the GPIO interrupt handler. On
// ESP8266, attachInterrupt() callbacks can be delayed or entirely
// skipped for tens of milliseconds during SPI flash reads
// (fetching sketch code from flash briefly disables interrupts)
// and during WiFi radio activity. If your press edge happened to
// land in one of those windows, the interrupt simply never fired,
// buttonPressedISR was never set to true, and the watchdog had
// nothing to count — a full hold could be completely invisible to
// it. That is the exact cause of "sometimes works, sometimes
// doesn't".
//
// This version reads the PHYSICAL PIN STATE directly, every
// 100ms (the Ticker interval set in setup()), with NO dependency
// on any interrupt having fired:
//   - If the pin is LOW (pressed) for the first time this cycle,
//     start a timer.
//   - If the pin is still LOW on a later cycle, check the elapsed
//     time. Once it reaches BUTTON_RESET_TIME (10s), fire the
//     reset IMMEDIATELY — it does not wait for you to release the
//     button.
//   - If the pin reads HIGH (released) at any point, the timer is
//     cleared and the hold has to start over from zero.
//
// Because this never touches the interrupt-driven flags at all,
// a missed or delayed GPIO interrupt can no longer hide a long
// press from the reset logic. The only thing that matters is
// what the pin physically reads, sampled every 100ms.
//
// This runs from a Ticker callback, so — exactly like the old
// version — it keeps running and can still fire the restart even
// if loop() is currently stuck inside a blocking HTTP/MQTT/OTA
// call.
// ============================================================

void buttonWatchdog()
{
    // The updater yields while streaming, so timer callbacks can still run.
    // Ignore physical reset holds until the OTA attempt has finished.
    if (otaInProgress)
    {
        return;
    }

    if (!buttonInputArmed)
    {
        return;
    }

    if (resetTriggered)
    {
        // A reset is already in flight (ESP.restart() was called
        // and is taking effect) — nothing more to do.
        return;
    }

    bool pressedNow = (digitalRead(button) == LOW);

    // FIX (2026-09-26 v2): instant visual feedback. The blue LED goes
    // solid ON the instant the pin reads LOW — as soon as you press
    // the button, not after any hold time — and goes back off the
    // instant you release it (unless the hold goes on to trigger a
    // reset, in which case it is kept on explicitly further down,
    // straight through to the restart).
    if (pressedNow != resetLedOverrideActive)
    {
        resetLedOverrideActive = pressedNow;
        digitalWrite(Blue_led, pressedNow ? HIGH : LOW);
    }

    if (!pressedNow)
    {
        // Require a stable release before clearing the hold. A brief
        // HIGH reading from contact bounce must not restart the full
        // 10-second countdown.
        if (resetReleaseStartMillis == 0)
        {
            resetReleaseStartMillis = millis();
        }

        if ((unsigned long)(millis() - resetReleaseStartMillis) >=
            BUTTON_RELEASE_DEBOUNCE_TIME)
        {
            resetHoldActive = false;
            resetHoldStartMillis = 0;
        }
        return;
    }

    // Any LOW sample means the same press is still being held.
    resetReleaseStartMillis = 0;

    if (!resetHoldActive)
    {
        // First sample where the pin reads LOW — start timing now.
        resetHoldActive = true;
        resetHoldStartMillis = millis();
        return;
    }

    unsigned long heldFor = millis() - resetHoldStartMillis;

    if (heldFor < BUTTON_RESET_TIME)
    {
        return;
    }

    // ------------------------------------------------------
    // THRESHOLD REACHED.
    // ------------------------------------------------------
    // FIX (2026-09-29): this Ticker callback must stay LIGHTWEIGHT.
    // The previous version did the credential wipe (LittleFS/flash
    // I/O) and then blocked here waiting for
    // you to release the button — all from inside this
    // software-timer callback. On ESP8266, flash writes and long
    // blocking waits are not safe from a Ticker/timer context: the
    // SDK's own background housekeeping (WiFi, timers) gets
    // starved, and the hardware watchdog eventually force-resets
    // the chip mid-operation. That is exactly the "wdt reset" crash
    // dump you saw — and because it happened before the wipe
    // finished, the credentials never actually got cleared.
    //
    // Fix: this callback now does the absolute minimum — flip a
    // flag and start the reset blink — and everything that
    // touches flash or blocks is moved to performEmergencyReset(),
    // which runs from loop() in normal task context, where that is
    // safe.
    // ------------------------------------------------------

    resetTriggered = true;
    buttonLongPressDetected = true;
    buttonPressedISR = false;

    // Start the reset signal immediately. updateBlueLED() maintains
    // the fast blink while credentials are cleared and before reboot.
    ledState = HIGH;
    previousLedMillis = millis();
    digitalWrite(Blue_led, HIGH);

    emergencyResetRequested = true;
}

void serviceButtonActions()
{
    bool relayEvent = false;

    noInterrupts();

    if (buttonRelayEvent)
    {
        buttonRelayEvent = false;
        relayEvent = true;
    }

    interrupts();

    if (!relayEvent)
    {
        return;
    }

    // Relay was already changed in the ISR. These operations are
    // safe here because we are back in normal application context.
    saveRelayState();
    publishRelayState();

    Serial.print("Button: Relay toggled to ");
    Serial.println(relayState ? "ON" : "OFF");
}

void handleButton()
{
    // Compatibility wrapper. Physical button detection is now
    // handled by the interrupt above.
    serviceButtonActions();
}

// ============================================================
// EMERGENCY RESET RECOVERY
// ============================================================

// ============================================================
// FIX (2026-09-28): shared credential-wipe helper.
// ============================================================
// Pulled out of handleEmergencyResetAfterBoot() so the exact same
// wipe can also be called DIRECTLY from buttonWatchdog(), at the
// moment the 10s hold is detected — see the FIX note there for why
// waiting until the next boot (via the RTC marker) was not
// reliable enough on its own.
// ============================================================

void clearAllStoredCredentials()
{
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

    mqttUsername = "";
    mqttPassword = "";
    mqttHost = "";
    mqttPort = DRIQON_MQTT_PORT;
    cmdTopic = "";
    stateTopic = "";
    statusTopic = "";
    provisioningClaim = "";
}

// ============================================================
// FIX (2026-09-29): the actual emergency-reset work, run from
// loop() (normal task context) — NOT from the Ticker callback.
// ============================================================
// Flash writes (clearAllStoredCredentials, which does LittleFS
// I/O) and a blocking wait for button release are only safe here,
// in normal loop() context. Running them directly inside
// buttonWatchdog()'s Ticker callback (the previous version of this
// fix) starved the SDK's background tasks and triggered a hardware
// watchdog reset mid-operation — see the note in buttonWatchdog().
// buttonWatchdog() now only sets emergencyResetRequested = true;
// loop() calls this function once it sees that flag.
// ============================================================

void performEmergencyReset()
{
    Serial.println();
    Serial.println("================================");
    Serial.println("10s HOLD DETECTED — EMERGENCY RESET");
    Serial.println("================================");

    // Immediate, unmistakable feedback that the hold registered.
#if !DRIQON_IS_4_NODE
    digitalWrite(buzzer, HIGH);
    delay(150);
    digitalWrite(buzzer, LOW);
#endif

    Serial.println("Clearing WiFi/MQTT credentials now...");
    clearAllStoredCredentials();

    relayState = false;
#if DRIQON_IS_4_NODE
    for (uint8_t i = 0; i < 4; i++) relayStates[i] = false;
#endif
    applyRelayState();

    // Wait for the button to actually be released before
    // restarting, so GPIO0 (this button's pin, also the ESP8266's
    // boot-strap pin) reads HIGH — normal run mode — at the moment
    // the chip resets, instead of LOW, which would boot it into
    // UART flash/download mode where it just sits waiting for a
    // flasher instead of running this sketch. Safe to block here:
    // we're in normal loop() context, not a timer callback, and the
    // credentials are already wiped above regardless of how this
    // wait ends. Credentials have already been erased, and the fast
    // blink continues until GPIO0 is released so the ESP can reboot
    // into the provisioning AP instead of the UART flash loader.
    while (digitalRead(button) == LOW)
    {
        updateBlueLED();
        delay(20);
    }

    // Secondary/backup signal, harmless either way — the wipe above
    // has already happened regardless of whether this is ever read.
    emergencyResetRTCValue = EMERGENCY_RESET_MAGIC;

    ESP.rtcUserMemoryWrite(
        EMERGENCY_RESET_RTC_OFFSET,
        &emergencyResetRTCValue,
        sizeof(emergencyResetRTCValue));

    ESP.restart();
}

void handleEmergencyResetAfterBoot()
{
    uint32_t marker = 0;

    if (!ESP.rtcUserMemoryRead(
            EMERGENCY_RESET_RTC_OFFSET,
            &marker,
            sizeof(marker)))
    {
        return;
    }

    if (marker != EMERGENCY_RESET_MAGIC)
    {
        return;
    }

    Serial.println();
    Serial.println("================================");
    Serial.println("EMERGENCY BUTTON RESET DETECTED");
    Serial.println("Clearing WiFi/MQTT credentials...");
    Serial.println("================================");

    // Clear marker first so a subsequent reboot does not repeat the
    // factory-reset cleanup.
    uint32_t clearMarker = 0;

    ESP.rtcUserMemoryWrite(
        EMERGENCY_RESET_RTC_OFFSET,
        &clearMarker,
        sizeof(clearMarker));

    clearAllStoredCredentials();

    relayState = false;
#if DRIQON_IS_4_NODE
    for (uint8_t i = 0; i < 4; i++) relayStates[i] = false;
#endif
    applyRelayState();

#if !DRIQON_IS_4_NODE
    digitalWrite(buzzer, HIGH);
    delay(150);
    digitalWrite(buzzer, LOW);
#endif

    Serial.println("Emergency reset complete.");
    Serial.println("Device will enter provisioning mode.");
}

#endif // DRIQON_BUTTON_WATCHDOG_H
