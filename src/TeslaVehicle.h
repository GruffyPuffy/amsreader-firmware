/**
 * @copyright Utilitech AS 2023-2026
 * License: Fair Source 5
 */
#pragma once

#if defined(ESP32)

#include <Arduino.h>
#include <time.h>
#include "TeslaSchedule.h"

class TeslaVehicle {
public:
    explicit TeslaVehicle(Print* debugger);
    ~TeslaVehicle();

    static bool hasCredential();
    static bool storeRefreshToken(const char* token);
    static bool clearCredential();
    static bool getStoredModel(float& whPerPct, float& weight);
    static bool storeModel(float whPerPct, float weight);

    void loop(bool connected, bool charging, float sessionWh);
    void requestVerification();
    void requestRead();
    bool needsVerification(time_t now, time_t readyBy) const;

    bool hasEstimate() const { return observedSoc >= 0 && targetSoc > 0; }
    float getObservedSoc() const { return observedSoc; }
    float getEstimatedSoc(float sessionWh) const;
    float getTargetSoc() const { return targetSoc; }
    float getRemainingWh(float sessionWh) const;
    float getWhPerPct() const { return whPerPct; }
    float getLearningWeight() const { return learningWeight; }
    time_t getLastSocTime() const { return lastSocTime; }
    uint8_t getWakeCount() const { return wakeCount; }
    uint8_t getStatus() const { return state; }
    int16_t getLastError() const { return lastError; }
    bool isComplete() const { return complete; }
    bool isOnline() const { return online; }

private:
    enum State : uint8_t {
        UNCONFIGURED = 0,
        IDLE = 1,
        REFRESH_TOKEN = 2,
        LIST_PRODUCTS = 3,
        WAKE_VEHICLE = 4,
        WAIT_FOR_WAKE = 5,
        READ_CHARGE_STATE = 6,
        READY = 7,
        BACKOFF = 8
    };

    bool load();
    bool save();
    bool refreshAccessToken();
    bool listProducts();
    bool wakeVehicle();
    bool readVehicleSummary();
    bool readChargeState(float sessionWh);
    int request(const char* method, const String& url, const String& body, const char* contentType, String& response);
    void beginSession(float sessionWh);
    void finishRequest(bool success, State next);
    void observe(float soc, float limit, float sessionWh, const char* chargingState);
    static String formEncode(const String& value);

    Print* debugger;
    State state = UNCONFIGURED;
    String refreshToken;
    String accessToken;
    String vehicleId;
    time_t accessExpiresAt = 0;
    uint64_t nextAction = 0;
    uint64_t wakeStarted = 0;
    uint64_t nextOnlinePoll = 0;
    uint64_t nextSleepCheck = 0;
    bool connected = false;
    bool charging = false;
    bool online = false;
    bool allowWake = false;
    bool verificationRequested = false;
    bool complete = false;
    bool sessionActive = false;
    uint8_t wakeCount = 0;
    int16_t lastError = 0;

    float observedSoc = -1;
    float targetSoc = -1;
    float observedSessionWh = 0;
    time_t lastSocTime = 0;
    float previousSoc = -1;
    float previousSessionWh = 0;
    float lastSessionWh = 0;
    float whPerPct = TESLA_DEFAULT_WH_PER_PCT;
    float learningWeight = 0;
};

#endif
