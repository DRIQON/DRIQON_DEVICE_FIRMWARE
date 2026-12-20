#ifndef DRIQON_PREFERENCES_SHIM_H
#define DRIQON_PREFERENCES_SHIM_H

// ============================================================
// preferences_shim.h
// ESP32-style Preferences (NVS) API re-implemented on top of
// LittleFS for ESP8266, which has no NVS/Preferences library.
// Keeps the exact begin/putString/getString/putBool/getBool/
// remove/end call pattern used everywhere else in this project.
// ============================================================

// ============================================================
// PREFERENCES COMPATIBILITY SHIM
// ============================================================
// ESP32's Preferences (NVS) library has no ESP8266 equivalent.
// This shim keeps the EXACT same call pattern used everywhere
// in this sketch (begin -> put/get -> end), backed by a small
// JSON file per namespace on LittleFS, so no other function in
// this file had to change its Preferences calls.
// ============================================================

class Preferences
{
public:
    bool begin(const char* namespaceName, bool readOnly = false)
    {
        if (!fsMounted)
        {
            fsMounted = LittleFS.begin();
        }

        _path = String("/") + namespaceName + ".json";
        _readOnly = readOnly;

        _doc.clear();

        if (LittleFS.exists(_path))
        {
            File f = LittleFS.open(_path, "r");

            if (f)
            {
                DeserializationError err = deserializeJson(_doc, f);
                f.close();

                if (err)
                {
                    _doc.clear();
                }
            }
        }

        return true;
    }

    void end()
    {
        if (!_readOnly)
        {
            File f = LittleFS.open(_path, "w");

            if (f)
            {
                serializeJson(_doc, f);
                f.close();
            }
        }
    }

    void putString(const char* key, const String& value)
    {
        _doc[key] = value;
    }

    String getString(const char* key, const String& defaultValue = "")
    {
        return _doc[key] | defaultValue;
    }

    void putBool(const char* key, bool value)
    {
        _doc[key] = value;
    }

    bool getBool(const char* key, bool defaultValue = false)
    {
        return _doc[key] | defaultValue;
    }

    void remove(const char* key)
    {
        _doc.remove(key);
    }

    void releaseMemory()
    {
        _doc.clear();
        _doc.shrinkToFit();
        _path = "";
    }

private:
    static bool fsMounted;
    String _path;
    bool _readOnly = false;
    JsonDocument _doc;
};

bool Preferences::fsMounted = false;

#endif // DRIQON_PREFERENCES_SHIM_H
