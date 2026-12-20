#ifndef DRIQON_PIXELS_LIGHT_H
#define DRIQON_PIXELS_LIGHT_H

#include <Adafruit_NeoPixel.h>

#if DRIQON_IS_PIXELS_LIGHT
Adafruit_NeoPixel pixels(DRIQON_PIXELS_COUNT, DRIQON_PIXELS_DATA_PIN,
                         NEO_GRB + NEO_KHZ800);

enum PixelEffect : uint8_t
{
    PIXEL_EFFECT_COLOR,
    PIXEL_EFFECT_RAINBOW,
    PIXEL_EFFECT_FIRE,
    PIXEL_EFFECT_PULSE,
    PIXEL_EFFECT_THEATER_CHASE,
    PIXEL_EFFECT_TWINKLE
};

PixelEffect pixelEffect = PIXEL_EFFECT_COLOR;
uint8_t pixelRed = 255;
uint8_t pixelGreen = 255;
uint8_t pixelBlue = 255;
uint8_t pixelBrightness = 128;
unsigned long lastPixelFrameMillis = 0;

void beginPixelsLight()
{
    pixels.begin();
    pixels.setBrightness(pixelBrightness);
    pixels.clear();
    pixels.show();
    Serial.print("WS2811 pixels initialized: ");
    Serial.print(DRIQON_PIXELS_COUNT);
    Serial.print(" pixels on GPIO ");
    Serial.println(DRIQON_PIXELS_DATA_PIN);
}

void publishPixelsState()
{
    if (!mqttClientObj.connected() || stateTopic.length() == 0)
        return;

    StaticJsonDocument<192> state;
    state["type"] = "pixels_light";
    state["red"] = pixelRed;
    state["green"] = pixelGreen;
    state["blue"] = pixelBlue;
    state["brightness"] = pixelBrightness;
    switch (pixelEffect)
    {
    case PIXEL_EFFECT_RAINBOW: state["effect"] = "rainbow"; break;
    case PIXEL_EFFECT_FIRE: state["effect"] = "fire"; break;
    case PIXEL_EFFECT_PULSE: state["effect"] = "pulse"; break;
    case PIXEL_EFFECT_THEATER_CHASE: state["effect"] = "theater_chase"; break;
    case PIXEL_EFFECT_TWINKLE: state["effect"] = "twinkle"; break;
    default: state["effect"] = "color"; break;
    }

    char payload[192];
    size_t length = serializeJson(state, payload, sizeof(payload));
    if (length > 0)
        mqttClientObj.publish(stateTopic.c_str(), payload, true);
}

void showSolidPixelColor()
{
    uint32_t color = pixels.Color(pixelRed, pixelGreen, pixelBlue);
    for (uint16_t i = 0; i < DRIQON_PIXELS_COUNT; ++i)
        pixels.setPixelColor(i, color);
    pixels.show();
}

void handlePixelsCommand(JsonDocument& doc)
{
    String command = doc["command"] | "";
    command.toUpperCase();

    if (command == "COLOR")
    {
        if (!doc["red"].is<int>() || !doc["green"].is<int>() || !doc["blue"].is<int>())
        {
            Serial.println("Pixel COLOR command needs integer red, green and blue values");
            return;
        }
        pixelRed = (uint8_t)constrain(doc["red"].as<int>(), 0, 255);
        pixelGreen = (uint8_t)constrain(doc["green"].as<int>(), 0, 255);
        pixelBlue = (uint8_t)constrain(doc["blue"].as<int>(), 0, 255);
        pixelEffect = PIXEL_EFFECT_COLOR;
        showSolidPixelColor();
    }
    else if (command == "BRIGHTNESS")
    {
        if (!doc["value"].is<int>())
        {
            Serial.println("Pixel BRIGHTNESS command needs integer value (0-255)");
            return;
        }
        pixelBrightness = (uint8_t)constrain(doc["value"].as<int>(), 0, 255);
        pixels.setBrightness(pixelBrightness);
        if (pixelEffect == PIXEL_EFFECT_COLOR)
            showSolidPixelColor();
    }
    else if (command == "EFFECT")
    {
        String name = doc["name"] | "";
        name.toLowerCase();
        if (name == "rainbow") pixelEffect = PIXEL_EFFECT_RAINBOW;
        else if (name == "fire") pixelEffect = PIXEL_EFFECT_FIRE;
        else if (name == "pulse") pixelEffect = PIXEL_EFFECT_PULSE;
        else if (name == "theater_chase" || name == "theater chase") pixelEffect = PIXEL_EFFECT_THEATER_CHASE;
        else if (name == "twinkle") pixelEffect = PIXEL_EFFECT_TWINKLE;
        else if (name == "color" || name == "solid") pixelEffect = PIXEL_EFFECT_COLOR;
        else if (name == "off")
        {
            pixelEffect = PIXEL_EFFECT_COLOR;
            pixelRed = pixelGreen = pixelBlue = 0;
        }
        else
        {
            Serial.println("Unknown pixel effect; use color, rainbow, fire, pulse, theater_chase, twinkle or off");
            return;
        }
        if (pixelEffect == PIXEL_EFFECT_COLOR)
            showSolidPixelColor();
    }
    else
    {
        Serial.println("Unknown pixels_light command; use COLOR, BRIGHTNESS or EFFECT");
        return;
    }

    publishPixelsState();
}

void updatePixelsLight()
{
    if (pixelEffect == PIXEL_EFFECT_COLOR || millis() - lastPixelFrameMillis < 35)
        return;
    lastPixelFrameMillis = millis();

    if (pixelEffect == PIXEL_EFFECT_RAINBOW)
    {
        uint16_t phase = (uint16_t)(millis() / 12);
        for (uint16_t i = 0; i < DRIQON_PIXELS_COUNT; ++i)
        {
            uint8_t hue = (uint8_t)((i * 256UL / DRIQON_PIXELS_COUNT + phase) & 0xFF);
            pixels.setPixelColor(i, pixels.ColorHSV((uint16_t)hue * 257));
        }
    }
    else if (pixelEffect == PIXEL_EFFECT_FIRE)
    {
        // Lightweight animated flame palette; per-pixel variation keeps
        // the effect moving without blocking MQTT or WiFi servicing.
        uint16_t phase = (uint16_t)(millis() / 20);
        for (uint16_t i = 0; i < DRIQON_PIXELS_COUNT; ++i)
        {
            uint8_t flicker = (uint8_t)((i * 37 + phase * 13 + (i * phase) % 71) & 0xFF);
            uint8_t heat = (uint8_t)(80 + (flicker % 176));
            uint8_t red = heat;
            uint8_t green = heat > 130 ? (uint8_t)((heat - 130) * 2) : 0;
            uint8_t blue = heat > 220 ? (uint8_t)((heat - 220) * 4) : 0;
            pixels.setPixelColor(i, pixels.Color(red, green, blue));
        }
    }
    else if (pixelEffect == PIXEL_EFFECT_PULSE)
    {
        uint8_t wave = (uint8_t)((millis() / 8) & 0xFF);
        uint8_t level = wave < 128 ? (uint8_t)(wave * 2) : (uint8_t)((255 - wave) * 2);
        uint32_t color = pixels.Color(((uint16_t)pixelRed * level) / 255,
                                      ((uint16_t)pixelGreen * level) / 255,
                                      ((uint16_t)pixelBlue * level) / 255);
        for (uint16_t i = 0; i < DRIQON_PIXELS_COUNT; ++i)
            pixels.setPixelColor(i, color);
    }
    else if (pixelEffect == PIXEL_EFFECT_THEATER_CHASE)
    {
        uint8_t phase = (uint8_t)((millis() / 120) % 3);
        uint32_t color = pixels.Color(pixelRed, pixelGreen, pixelBlue);
        for (uint16_t i = 0; i < DRIQON_PIXELS_COUNT; ++i)
            pixels.setPixelColor(i, (i % 3 == phase) ? color : 0);
    }
    else // twinkle
    {
        uint32_t frame = millis() / 35;
        for (uint16_t i = 0; i < DRIQON_PIXELS_COUNT; ++i)
        {
            uint32_t hash = (i + 1) * 2654435761UL ^ (frame * 2246822519UL);
            uint8_t level = (hash & 0xFF) < 45 ? (uint8_t)(80 + ((hash >> 8) & 0xAF)) : 0;
            pixels.setPixelColor(i,
                pixels.Color(((uint16_t)pixelRed * level) / 255,
                             ((uint16_t)pixelGreen * level) / 255,
                             ((uint16_t)pixelBlue * level) / 255));
        }
    }
    pixels.show();
}
#else
inline void beginPixelsLight() {}
inline void updatePixelsLight() {}
inline void publishPixelsState() {}
#endif

#endif // DRIQON_PIXELS_LIGHT_H
