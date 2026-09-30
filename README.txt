DRIQON ESP8266 firmware — split into modules
=============================================

Your original single-file sketch (2,854 lines) is now split into one
.ino and several .h files that sit in the SAME folder. Arduino IDE /
arduino-cli compiles them as one program either way — this is purely
an organizational split, no logic was changed, added, or removed.
(Verified line-by-line: every non-blank line of your original file
appears in exactly one of these files, unchanged.)

Files (all required — keep them together in one sketch folder named
DRIQON_DEVICE_FIRMWARE_V2):

  DRIQON_DEVICE_FIRMWARE_V2.ino   Library includes + setup() + loop() only.
                                  Start here to see the big picture / boot order.

  certificate.h                  PLACEHOLDER — see note below.

  config.h                       Pin map, all timing constants/intervals,
                                  device-info strings. Change pins or
                                  timeouts here.

  preferences_shim.h             The ESP32-Preferences-style API re-implemented
                                  on LittleFS (since ESP8266 has no NVS lib).

  globals.h                      Shared objects (server, client, wifiClient,
                                  preferences) and shared mutable state
                                  (deviceID, MQTT topics, relayState).

  declarations.h                 Forward declarations for every function below,
                                  so the modules can call each other regardless
                                  of #include order. If you add a new function,
                                  add its prototype here too.

  utils.h                        normalizeMacAddress().

  relay_led.h                    Relay control + the blue status LED.

  button_watchdog.h               Physical button: short-press relay toggle
                                  (interrupt-driven) and the 10-second-hold
                                  emergency factory-reset watchdog
                                  (poll-driven, interrupt-independent).

  wifi_provisioning.h            WiFi (re)connect, the provisioning AP, and
                                  every HTTP route the mobile app calls
                                  (/scan, /device-info, /configure, /update-wifi).

  mqtt.h                         MQTT credential bootstrap, NTP time sync
                                  (needed for BearSSL cert validation),
                                  non-blocking MQTT reconnect, and the
                                  incoming-message callback (ON/OFF/STATUS/OTA).

  ota_update.h                   HTTP OTA firmware update.

IMPORTANT — about certificate.h
--------------------------------
Your uploaded file only had the .ino; it #includes "certificate.h" but
that file itself (which holds your MQTT broker's CA cert PEM as
`const char* mqtt_ca_cert`) wasn't part of the upload, so I couldn't
include your real one here. I've put a placeholder certificate.h in
this folder — DELETE it and drop your real, existing certificate.h
back into this folder before compiling. Do not use the placeholder to
flash a device.

Provisioning flow (updated)
----------------------------
  1. Phone connects to the ESP's AP, POSTs {ssid, password} to
     /configure. Only WiFi credentials — no owner UID or
     provisioning claim in this step anymore.
  2. ESP saves the credentials, drops its AP immediately, and
     connects to the home WiFi (unchanged 20s connect attempt).
  3. Once connected, the ESP starts advertising itself via mDNS as
     driqon-<deviceID>.local (lowercase, deviceID = MAC with no
     colons — same deviceID already used for the device_id field).
  4. The phone (now itself back on the home WiFi) resolves that
     .local hostname and POSTs {ownerUid, provisioning_claim} to
     /provision on the device.
  5. That's the only thing that arms the MQTT-bootstrap grace
     period now — everything after that (bootstrapMQTTCredential(),
     the bootstrap URL, MQTT connect, relay, LED, button, OTA) is
     100% unchanged from before.

New/changed files for this feature:
  - config.h              added MDNS_HOSTNAME_PREFIX, mdnsStarted
  - declarations.h        added startDeviceMDNS(), handleProvisionKey()
  - wifi_provisioning.h   configureWiFi() now only handles ssid/password;
                          added startDeviceMDNS() and handleProvisionKey()
  - DRIQON_DEVICE_FIRMWARE_V2.ino
                          added #include <ESP8266mDNS.h>, the /provision
                          route, and the mDNS start/refresh in loop()

Note for your Flutter app: /configure's request body no longer needs
(or accepts) ownerUid/provisioning_claim — send those to the new
/provision endpoint instead, resolved via driqon-<mac>.local.

Diagnosing an issue
--------------------
Match the symptom to the file:
  - Won't connect to WiFi / stuck in AP mode      -> wifi_provisioning.h
  - MQTT won't connect / TLS handshake fails       -> mqtt.h, config.h (buffer sizes)
  - Relay/LED doing the wrong thing                -> relay_led.h
  - Button reset unreliable / short-press issues   -> button_watchdog.h
  - OTA update fails                               -> ota_update.h
  - Wrong pin / timing value                       -> config.h
  - "not declared in this scope" compile error     -> add the missing prototype
                                                       to declarations.h

PlatformIO upload flavors
-------------------------
Use pio-upload.ps1 from PowerShell to build and upload a flavor/device type:

  .\pio-upload.ps1 -Flavor development -DeviceType single_node
  .\pio-upload.ps1 -Flavor production  -DeviceType single_node
  .\pio-upload.ps1 -Flavor test        -DeviceType single_node

  .\pio-upload.ps1 -Flavor development -DeviceType motion_sensor
  .\pio-upload.ps1 -Flavor production  -DeviceType motion_sensor
  .\pio-upload.ps1 -Flavor test        -DeviceType motion_sensor

The motion_sensor build uses PIR OUT on GPIO4 (D2 on NodeMCU/Wemos),
publishes "detected" / "clear" on its provisioned MQTT state topic, and
does not enable relay control. Change motion_sensor_pin in config.h if the
PIR output is wired to another GPIO. The test flavor requires the actual
test API URL to be supplied as DRIQON_TEST_API_BASE_URL in its build flags.
