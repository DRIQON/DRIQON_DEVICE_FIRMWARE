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
        _doc.clear();
        if (!fsMounted)
        {
            fsMounted = LittleFS.begin();
        }

        _active = false;
        _operationSucceeded = fsMounted;
        if (!fsMounted)
        {
            return false;
        }

        _path = String("/") + namespaceName + ".json";
        _readOnly = readOnly;
        _active = true;

        String backupPath = _path + ".bak";
        JsonFileStatus primaryStatus = readJsonFile(_path, _doc);
        if (primaryStatus == JSON_FILE_VALID)
        {
            // A valid primary is authoritative. Keep any backup and
            // temporary file until a later successful write rotates them.
            return true;
        }

        if (primaryStatus == JSON_FILE_ERROR)
        {
            Serial.println("Preferences error: primary file could not be safely validated; files preserved");
            _active = false;
            _operationSucceeded = false;
            return false;
        }

        JsonFileStatus backupStatus = readJsonFile(backupPath, _doc);
        if (backupStatus == JSON_FILE_VALID)
        {
            // The backup has been parsed successfully before touching an
            // invalid primary. A missing primary needs no removal.
            if (primaryStatus == JSON_FILE_INVALID && !LittleFS.remove(_path))
            {
                Serial.println("Preferences error: invalid primary could not be removed; valid backup preserved");
                _doc.clear();
                _active = false;
                _operationSucceeded = false;
                return false;
            }

            if (!LittleFS.rename(backupPath, _path))
            {
                Serial.println("Preferences error: valid backup restore rename failed; backup preserved");
                _doc.clear();
                _active = false;
                _operationSucceeded = false;
                return false;
            }

            Serial.println("Preferences recovered from validated backup");
            return true;
        }

        _doc.clear();
        if (backupStatus == JSON_FILE_ERROR)
        {
            Serial.println("Preferences error: backup file could not be safely validated; files preserved");
        }
        else if (primaryStatus == JSON_FILE_INVALID && backupStatus == JSON_FILE_INVALID)
        {
            Serial.println("Preferences error: primary and backup contain invalid JSON; files preserved");
        }
        else if (primaryStatus == JSON_FILE_INVALID)
        {
            Serial.println("Preferences error: invalid primary has no valid backup; files preserved");
        }
        else if (backupStatus == JSON_FILE_INVALID)
        {
            Serial.println("Preferences error: primary is missing and backup contains invalid JSON; files preserved");
        }
        else if (backupStatus == JSON_FILE_ERROR)
        {
            Serial.println("Preferences error: primary is missing and backup could not be read; files preserved");
        }
        else
        {
            // Neither committed file exists. A .tmp file alone is not
            // promoted because it was never committed as a namespace.
            _active = true;
            _operationSucceeded = true;
            return true;
        }

        _active = false;
        _operationSucceeded = false;
        return false;
    }

    bool end()
    {
        if (!_active)
        {
            return false;
        }

        if (_readOnly)
        {
            _active = false;
            return _operationSucceeded;
        }

        String tempPath = _path + ".tmp";
        String backupPath = _path + ".bak";
        if (LittleFS.exists(tempPath) && !LittleFS.remove(tempPath))
        {
            Serial.println("Preferences error: stale temporary file could not be removed");
            _active = false;
            _operationSucceeded = false;
            return false;
        }

        String expectedJson;
        size_t expectedJsonBytes = serializeJson(_doc, expectedJson);
        if (expectedJsonBytes == 0 || expectedJsonBytes != expectedJson.length())
        {
            Serial.println("Preferences error: could not serialize expected document");
            _active = false;
            _operationSucceeded = false;
            return false;
        }

        File f = LittleFS.open(tempPath, "w");
        if (!f)
        {
            Serial.println("Preferences error: temporary file could not be opened");
            _active = false;
            _operationSucceeded = false;
            return false;
        }

        size_t expectedBytes = serializeJson(_doc, f);
        bool writeSucceeded = expectedBytes > 0 &&
                              expectedBytes == expectedJsonBytes &&
                              f.getWriteError() == 0;
        f.flush();
        writeSucceeded = writeSucceeded && f.getWriteError() == 0;
        f.close();

        File verifyFile = LittleFS.open(tempPath, "r");
        JsonDocument verifyDoc;
        bool verified = writeSucceeded && verifyFile &&
                        verifyFile.size() == expectedBytes &&
                        !deserializeJson(verifyDoc, verifyFile);
        if (verifyFile)
        {
            verifyFile.close();
        }

        String verifiedJson;
        if (verified)
        {
            size_t verifiedJsonBytes = serializeJson(verifyDoc, verifiedJson);
            verified = verifiedJsonBytes == expectedJsonBytes &&
                       verifiedJson == expectedJson;
        }

        if (!verified)
        {
            LittleFS.remove(tempPath);
            Serial.println("Preferences error: staged file does not match expected preferences");
            _active = false;
            _operationSucceeded = false;
            return false;
        }

        bool hadPreviousFile = LittleFS.exists(_path);
        if (hadPreviousFile)
        {
            // Never rotate a backup until the current primary has itself
            // been read back and validated as JSON.
            JsonDocument currentPrimaryDoc;
            if (readJsonFile(_path, currentPrimaryDoc) != JSON_FILE_VALID)
            {
                Serial.println("Preferences error: current primary is not valid; existing files preserved");
                _active = false;
                _operationSucceeded = false;
                return false;
            }

            if (LittleFS.exists(backupPath) && !LittleFS.remove(backupPath))
            {
                Serial.println("Preferences error: old backup could not be rotated; primary preserved");
                _active = false;
                _operationSucceeded = false;
                return false;
            }

            if (!LittleFS.rename(_path, backupPath))
            {
                Serial.println("Preferences error: primary-to-backup rename failed; primary preserved");
                _active = false;
                _operationSucceeded = false;
                return false;
            }
        }

        if (!LittleFS.rename(tempPath, _path))
        {
            bool rollbackSucceeded = true;
            if (hadPreviousFile)
            {
                rollbackSucceeded = LittleFS.rename(backupPath, _path);
            }
            LittleFS.remove(tempPath);
            if (!rollbackSucceeded)
            {
                Serial.println("Preferences CRITICAL: promotion and rollback failed; valid backup remains for startup recovery");
            }
            else
            {
                Serial.println("Preferences error: temporary promotion failed; previous primary restored");
            }
            _active = false;
            _operationSucceeded = false;
            return false;
        }

        // Keep the previous primary as .bak after successful promotion.
        // It is rotated only during a later write after primary validation.
        _active = false;
        _operationSucceeded = true;
        return true;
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
    enum JsonFileStatus
    {
        JSON_FILE_MISSING,
        JSON_FILE_VALID,
        JSON_FILE_INVALID,
        JSON_FILE_ERROR
    };

    static JsonFileStatus readJsonFile(const String& filePath, JsonDocument& document)
    {
        if (!LittleFS.exists(filePath))
        {
            return JSON_FILE_MISSING;
        }

        File file = LittleFS.open(filePath, "r");
        if (!file)
        {
            return JSON_FILE_ERROR;
        }

        DeserializationError error = deserializeJson(document, file);
        file.close();
        if (!error)
        {
            return JSON_FILE_VALID;
        }

        return error == DeserializationError::NoMemory
                   ? JSON_FILE_ERROR
                   : JSON_FILE_INVALID;
    }

    static bool fsMounted;
    String _path;
    bool _readOnly = false;
    bool _active = false;
    bool _operationSucceeded = false;
    JsonDocument _doc;
};

bool Preferences::fsMounted = false;

#endif // DRIQON_PREFERENCES_SHIM_H
