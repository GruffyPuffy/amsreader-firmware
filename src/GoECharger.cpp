/**
 * @copyright Utilitech AS 2023-2026
 * License: Fair Source 5
 */
#include "GoECharger.h"

#if defined(ESP8266)
#include <ESP8266HTTPClient.h>
#elif defined(ESP32)
#include <HTTPClient.h>
#endif

#include <ArduinoJson.h>
#include "Uptime.h"
#include "EnergyAccounting.h"

#define GOE_ERROR_JSON              -100
#define GOE_ERROR_RESPONSE          -101
#define GOE_ERROR_STALE_METER       -102
#define GOE_ERROR_MISSING_CURRENT    -103
#define GOE_ERROR_MAIN_FUSE          -104

GoECharger::GoECharger(Print* debugger) : debugger(debugger) {}

void GoECharger::configure(const GoEChargerConfig& newConfig) {
    config = newConfig;
    lastAttempt = 0;
    lastUpdate = 0;
    lastMeterReading = 0;
    lastCommand = 0;
    lastError = 0;
    currentLimit = 0;
    fuseCurrentLimit = 0;
    peakCurrentLimit = 0;
    bindingConstraint = 0;
    chargerCurrent[0] = chargerCurrent[1] = chargerCurrent[2] = 0;
    lastForceState = 0;
    carState = 0;
    chargerError = 0;
    allowedCurrent = 0;
    cableLimit = 0;
    cableLockState = 0;
    sessionEnergy = 0;
    chargerPower = 0;
    hourImport = 0;
    projectedHourPower = 0;
    reportedPhaseCount = 0;
    chargeAllowed = false;
    belowMinimum = false;
    peakDataAvailable = false;
    failSafeSent = false;
}

uint8_t GoECharger::getState() const {
    if(lastUpdate == 0) return lastError == 0 ? 2 : 3;
    return lastError == 0 && chargerError == 0 ? 1 : 3;
}

bool GoECharger::meterIsUsable(AmsData& meter, uint16_t mainFuse, uint64_t now) {
    if(mainFuse == 0 || mainFuse <= config.safetyMargin) {
        lastError = GOE_ERROR_MAIN_FUSE;
        return false;
    }
    uint64_t lastCurrent = meter.getLastList2Millis();
    if(lastCurrent == 0 || now - lastCurrent > ((uint64_t) config.meterTimeout * 1000)) {
        lastError = GOE_ERROR_STALE_METER;
        return false;
    }
    if(meter.isL2currentMissing()) {
        lastError = GOE_ERROR_MISSING_CURRENT;
        return false;
    }
    return true;
}

void GoECharger::loop(AmsData& meter, uint16_t mainFuse, EnergyAccounting* accounting) {
    uint64_t now = millis64();
    if(lastAttempt != 0 && now - lastAttempt < ((uint64_t) config.updateInterval * 1000)) return;
    lastAttempt = now;

    if(!meterIsUsable(meter, mainFuse, now)) {
        belowMinimum = true;
        applyFailSafe();
        return;
    }
    failSafeSent = false;

    uint64_t meterReading = meter.getLastList2Millis();
    if(meterReading == lastMeterReading) return;

    float latestChargerCurrent[3] = { 0, 0, 0 };
    uint8_t activePhases = 0;
    uint8_t forceState = 0;
    if(!readStatus(latestChargerCurrent, activePhases, forceState)) {
        if(lastUpdate != 0 && now - lastUpdate > 30000) {
            belowMinimum = true;
            applyFailSafe();
        }
        return;
    }
    for(uint8_t i = 0; i < 3; i++) chargerCurrent[i] = latestChargerCurrent[i];
    lastForceState = forceState;
    lastMeterReading = meterReading;

    float meterCurrent[3] = {
        meter.getL1Current(), meter.getL2Current(), meter.getL3Current()
    };
    GoELoadCalculation calculation = calculateLimit(
        meterCurrent, latestChargerCurrent, config.phaseMap, activePhases,
        mainFuse, config.safetyMargin, config.maxCurrent
    );

    fuseCurrentLimit = calculation.limit;
    peakCurrentLimit = config.maxCurrent;
    peakDataAvailable = false;
    hourImport = 0;
    projectedHourPower = 0;
    bindingConstraint = fuseCurrentLimit < config.maxCurrent ? 1 : 3;

    if(config.peakLimitEnabled && accounting != NULL) {
        uint16_t elapsedSeconds = 0;
        if(accounting->getCurrentHourUsage(hourImport, elapsedSeconds)) {
            uint16_t remainingSeconds = 3600 - elapsedSeconds;
            float projectedWh = (hourImport * 1000.0f) +
                (((float) meter.getActiveImportPower()) * remainingSeconds / 3600.0f);
            projectedHourPower = projectedWh > 65535.0f ? 65535 : (uint16_t) roundf(projectedWh);

            float wattsPerAmp = 0;
            if(activePhases != 0) {
                for(uint8_t i = 0; i < 3; i++) {
                    if(activePhases & (1 << i)) {
                        uint8_t meterPhase = config.phaseMap[i];
                        float voltage = meterPhase == 0 ? meter.getL1Voltage() :
                            (meterPhase == 1 ? meter.getL2Voltage() : meter.getL3Voltage());
                        wattsPerAmp += voltage > 100 ? voltage : 230.0f;
                    }
                }
            } else {
                uint8_t phases = reportedPhaseCount == 1 ? 1 : 3;
                wattsPerAmp = phases * 230.0f;
            }

            peakCurrentLimit = calculatePeakLimit(
                config.peakLimit, hourImport, elapsedSeconds,
                meter.getActiveImportPower(), chargerPower, wattsPerAmp,
                config.maxCurrent
            );
            peakDataAvailable = true;
            if(peakCurrentLimit < calculation.limit) bindingConstraint = 2;
            if(peakCurrentLimit < calculation.limit) calculation.limit = peakCurrentLimit;
        }
    }

    if(calculation.limit < 6) {
        belowMinimum = true;
        bool stopRequired = config.pauseBelowMinimum && forceState != 1;
        bool refreshRequired = lastCommand == 0 || now - lastCommand >= 300000;
        if(stopRequired || currentLimit != 6 || refreshRequired) {
            // IEC 61851 cannot request less than 6 A. Force Off is used only
            // as a fuse-protection stop and is deliberately never cleared by
            // this integration; the app/scheduler owns the next start.
            if(setLimit(6, stopRequired ? 1 : -1)) {
                currentLimit = 6;
            }
        }
        return;
    }
    belowMinimum = false;

    uint8_t requested = calculation.limit;
    if(currentLimit < 6) requested = 6;
    else if(requested > currentLimit + 1) requested = currentLimit + 1;

    bool limitChanged = currentLimit == 0 || requested != currentLimit;
    // tcl expires after ten minutes. Refresh halfway through that window even
    // when the calculated value is unchanged.
    if(limitChanged || lastCommand == 0 || now - lastCommand >= 300000) {
        // Never change frc here. In particular, preserve Tibber/app Force Off
        // and Force On states while updating only the temporary amp ceiling.
        if(setLimit(requested, -1)) {
            currentLimit = requested;
        }
    } else {
        lastError = 0;
    }
}

bool GoECharger::readStatus(float chargerCurrent[3], uint8_t& activePhases, uint8_t& forceState) {
    char url[256];
    snprintf_P(url, sizeof(url), PSTR("http://%s:%u/api/status?filter=car,err,frc,nrg,acu,alw,cbl,cus,wh,pnp"), config.host, config.port);

    HTTPClient http;
    http.setReuse(false);
    http.setTimeout(1200);
    #if defined(ESP8266)
    WiFiClient client;
    bool begun = http.begin(client, url);
    #else
    bool begun = http.begin(url);
    #endif
    if(!begun) {
        lastError = -1;
        return false;
    }
    int status = http.GET();
    if(status != HTTP_CODE_OK) {
        lastError = status;
        http.end();
        return false;
    }

    // go-e responds with HTTP/1.1 chunked transfer encoding. HTTPClient decodes
    // that framing in getString(); its raw stream would expose the chunk-size
    // lines to ArduinoJson and fail with GOE_ERROR_JSON.
    String payload = http.getString();
    http.end();
    JsonDocument doc;
    DeserializationError jsonError = deserializeJson(doc, payload);
    if(jsonError) {
        lastError = GOE_ERROR_JSON;
        return false;
    }

    JsonArray nrg = doc["nrg"].as<JsonArray>();
    if(nrg.size() < 12 || !doc["frc"].is<uint8_t>()) {
        lastError = GOE_ERROR_RESPONSE;
        return false;
    }

    activePhases = 0;
    for(uint8_t i = 0; i < 3; i++) {
        chargerCurrent[i] = nrg[4 + i].as<float>();
        if(chargerCurrent[i] >= 1.0f) activePhases |= (1 << i);
    }
    forceState = doc["frc"].as<uint8_t>();
    carState = doc["car"].is<uint8_t>() ? doc["car"].as<uint8_t>() : 0;
    chargerError = doc["err"].is<uint8_t>() ? doc["err"].as<uint8_t>() : 0;
    allowedCurrent = doc["acu"].is<int>() && doc["acu"].as<int>() > 0 ? doc["acu"].as<uint8_t>() : 0;
    cableLimit = doc["cbl"].is<int>() && doc["cbl"].as<int>() > 0 ? doc["cbl"].as<uint8_t>() : 0;
    cableLockState = doc["cus"].is<uint8_t>() ? doc["cus"].as<uint8_t>() : 0;
    sessionEnergy = doc["wh"].isNull() ? 0 : doc["wh"].as<float>();
    chargerPower = nrg[11].as<float>();
    if(chargerPower < 0) chargerPower = 0;
    reportedPhaseCount = doc["pnp"].is<uint8_t>() ? doc["pnp"].as<uint8_t>() : 0;
    chargeAllowed = doc["alw"].is<bool>() && doc["alw"].as<bool>();
    lastUpdate = millis64();
    lastError = 0;
    if(forceState >= 0) lastForceState = forceState;
    return true;
}

bool GoECharger::setLimit(uint8_t limit, int8_t forceState) {
    char url[192];
    if(forceState >= 0) {
        snprintf_P(url, sizeof(url), PSTR("http://%s:%u/api/set?tcl=%u&frc=%d"), config.host, config.port, limit, forceState);
    } else {
        snprintf_P(url, sizeof(url), PSTR("http://%s:%u/api/set?tcl=%u"), config.host, config.port, limit);
    }

    HTTPClient http;
    http.setReuse(false);
    http.setTimeout(1200);
    #if defined(ESP8266)
    WiFiClient client;
    bool begun = http.begin(client, url);
    #else
    bool begun = http.begin(url);
    #endif
    if(!begun) {
        lastError = -1;
        return false;
    }
    int status = http.GET();
    if(status != HTTP_CODE_OK) {
        lastError = status;
        http.end();
        return false;
    }

    // Decode HTTP chunk framing before handing the response to ArduinoJson.
    String payload = http.getString();
    http.end();
    JsonDocument doc;
    DeserializationError jsonError = deserializeJson(doc, payload);
    if(jsonError || doc["tcl"] != true || (forceState >= 0 && doc["frc"] != true)) {
        lastError = jsonError ? GOE_ERROR_JSON : GOE_ERROR_RESPONSE;
        return false;
    }
    lastUpdate = millis64();
    lastCommand = lastUpdate;
    if(forceState >= 0) lastForceState = forceState;
    lastError = 0;
    return true;
}

void GoECharger::applyFailSafe() {
    uint64_t now = millis64();
    // Keep tcl alive while telemetry remains unavailable; the charger expires
    // temporary limits after ten minutes.
    if(failSafeSent && lastCommand != 0 && now - lastCommand < 300000) return;
    int16_t meterError = lastError;
    if(setLimit(6, config.pauseBelowMinimum ? 1 : -1)) {
        currentLimit = 6;
        failSafeSent = true;
        lastError = meterError; // Keep the reason visible even though the HTTP command succeeded.
    }
}

void GoECharger::release() {
    // tcl expires automatically after ten minutes. Never alter frc while
    // disabling the integration, because start/stop belongs to the app or
    // external scheduler.
    currentLimit = 0;
}
