/**
 * @copyright Utilitech AS 2023-2026
 * License: Fair Source 5
 *
 * Local go-eCharger HTTP API v2 client and single-charger load balancer.
 */
#pragma once

#include <Arduino.h>
#include <math.h>
#include "AmsConfiguration.h"
#include "AmsData.h"
#include "GoEPauseController.h"
#include "GoELog.h"
#include "GoESchedule.h"

class EnergyAccounting;
class PriceService;
class Timezone;
#if defined(ESP32)
class TeslaVehicle;
#endif

struct GoELoadCalculation {
    uint8_t limit;
    float available[3];
};

class GoECharger {
public:
    explicit GoECharger(Print* debugger);
    ~GoECharger();

    void configure(const GoEChargerConfig& config);
    void loop(AmsData& meter, uint16_t mainFuse, EnergyAccounting* accounting, PriceService* prices, Timezone* tz);
    // Hands a pause we own back to the previous force state before the
    // integration is disabled. The temporary limit expires on its own.
    void release();

    uint8_t getState() const;
    uint8_t getMode() const { return config.mode; }
    int16_t getLastError() const { return lastError; }
    uint64_t getLastUpdate() const { return lastUpdate; }
    uint8_t getCurrentLimit() const { return currentLimit; }
    uint8_t getSafeCurrent() const { return safeCurrent; }
    float getAvailable(uint8_t phase) const { return phase < 3 ? available[phase] : 0; }
    float getChargerCurrent(uint8_t phase) const { return phase < 3 ? chargerCurrent[phase] : 0; }
    float getChargerVoltage(uint8_t phase) const { return phase < 3 ? chargerVoltage[phase] : 0; }
    float getChargerPower() const { return chargerPower; }
    uint8_t getForceState() const { return forceState; }
    bool isForceSetByUs() const { return forceByUs; }
    bool ownsPause() const { return pause.ownsPause(); }
    bool isPauseSuspended() const { return pause.isSuspended(); }
    uint8_t getCarState() const { return carState; }
    uint8_t getModelStatus() const { return modelStatus; }
    bool isCarDone() const { return carDone || sessionDone; }
    bool isOverMax() const { return overMax; }
    uint8_t getMaxCurrent() const { return config.maxCurrent; }
    uint8_t getMainFuse() const { return mainFuse; }
    uint8_t getEffectiveFuse() const { return effectiveFuse; }
    uint8_t getCircuitFuse() const { return config.circuitFuse; }
    uint8_t getSafetyMargin() const { return config.safetyMargin; }
    uint8_t getChargerError() const { return chargerError; }
    uint8_t getAllowedCurrent() const { return allowedCurrent; }
    uint8_t getRequestedCurrent() const { return requestedCurrent; }
    uint8_t getAbsoluteMaxCurrent() const { return absoluteMaxCurrent; }
    uint8_t getCableLimit() const { return cableLimit; }
    uint8_t getCableLockState() const { return cableLockState; }
    uint8_t getPhaseCount() const { return reportedPhaseCount; }
    uint8_t getPhaseSwitchMode() const { return phaseSwitchMode; }
    float getTemperature() const { return temperature; }
    float getSessionEnergy() const { return sessionEnergy; }
    bool isChargeAllowed() const { return chargeAllowed; }
    bool isBelowMinimum() const { return belowMinimum; }
    bool isPeakLimitEnabled() const { return config.peakLimitEnabled; }
    bool isPeakDataAvailable() const { return peakDataAvailable; }
    uint16_t getConfiguredPeakLimit() const { return config.peakLimit; }
    uint8_t getFuseCurrentLimit() const { return fuseCurrentLimit; }
    uint8_t getPeakCurrentLimit() const { return peakCurrentLimit; }
    float getHourImport() const { return hourImport; }
    uint16_t getProjectedHourPower() const { return projectedHourPower; }
    uint8_t getBindingConstraint() const { return bindingConstraint; }
    const GoELog& getLog() const { return log; }

    // Schedule mode
    bool isScheduledNow() const { return scheduledNow; }
    bool isFuseBlocked() const { return fuseGate.isBlocked(); }
    bool isManualOverride() const { return manualOverride; }
    time_t getDeadline() const { return deadline; }
    time_t getPlanStart() const { return planStart; }
    uint8_t getSlotMinutes() const { return slotMinutes; }
    uint16_t getPlanSlots() const { return planSlots; }
    uint16_t getPlannedCount() const { return plannedCount; }
    bool isPlanned(uint16_t slot) const { return slot < planSlots && plan[slot]; }
    float getRemainingWh() const { return remainingWh; }
    uint8_t getPlannedCurrent() const { return plannedCurrent; }
    bool isOverdue() const { return overdue; }
    float getWattsPerAmp() const { return wattsPerAmp; }
    float getPlanPrice(uint16_t slot) const { return slot < planSlots ? planPrices[slot] : NAN; }
    const GoEHistory& getHistory() const { return history; }
    bool correctHistory(time_t slotStart, uint16_t wh);
    bool setDailyWh(uint8_t dayOfMonth, uint32_t wh);
    const GoEDaily& getDaily() const { return daily; }
    bool hasTeslaEstimate() const;
    float getTeslaObservedSoc() const;
    float getTeslaEstimatedSoc() const;
    float getTeslaTargetSoc() const;
    float getTeslaWhPerPct() const;
    float getTeslaLearningWeight() const;
    time_t getTeslaLastSocTime() const;
    uint8_t getTeslaWakeCount() const;
    uint8_t getTeslaStatus() const;
    int16_t getTeslaError() const;
    bool isTeslaOnline() const;
    void reloadTeslaCredential();
    bool isRecoveryPlan() const { return recoveryPlan; }
    time_t getSessionDeadline() const { return sessionDeadline; }

    // Pure calculation kept public so its safety behaviour can be unit tested.
    static GoELoadCalculation calculateLimit(
        const float meterCurrent[3],
        const float chargerCurrent[3],
        const uint8_t phaseMap[3],
        uint8_t activePhases,
        uint16_t mainFuse,
        uint8_t safetyMargin,
        uint8_t maximum
    ) {
        GoELoadCalculation result = { maximum, { 0, 0, 0 } };
        if(activePhases == 0) activePhases = 0x07; // Conservative before charging starts.

        for(uint8_t chargerPhase = 0; chargerPhase < 3; chargerPhase++) {
            uint8_t meterPhase = phaseMap[chargerPhase];
            float otherLoad = meterCurrent[meterPhase] - chargerCurrent[chargerPhase];
            if(otherLoad < 0) otherLoad = 0;
            float available = ((float) mainFuse) - safetyMargin - otherLoad;
            // Reported for every phase so the UI can show headroom even on
            // phases the car is not using; only active phases bind the limit.
            result.available[chargerPhase] = available;
            if((activePhases & (1 << chargerPhase)) == 0) continue;
            int candidate = (int) floorf(available + 0.001f);
            if(candidate < 0) candidate = 0;
            if(candidate < result.limit) result.limit = candidate;
        }
        if(result.limit > maximum) result.limit = maximum;
        return result;
    }

    static uint8_t calculatePeakLimit(
        uint16_t peakLimitWatts,
        float importedKwh,
        uint16_t elapsedSeconds,
        uint32_t meterImportPower,
        float chargerPower,
        float wattsPerAmp,
        uint8_t maximum
    ) {
        if(elapsedSeconds > 3599) elapsedSeconds = 3599;
        uint16_t remainingSeconds = 3600 - elapsedSeconds;
        float remainingEnergyWh = peakLimitWatts - (importedKwh * 1000.0f);
        if(remainingEnergyWh <= 0 || wattsPerAmp < 1) return 0;
        float allowedGridPower = remainingEnergyWh * 3600.0f / remainingSeconds;
        float allowedChargerPower = chargerPower + allowedGridPower - meterImportPower;
        if(allowedChargerPower <= 0) return 0;
        int limit = (int) floorf((allowedChargerPower / wattsPerAmp) + 0.001f);
        if(limit < 0) limit = 0;
        if(limit > maximum) limit = maximum;
        return (uint8_t) limit;
    }

private:
    bool readStatus(float chargerCurrent[3], uint8_t& activePhases, uint8_t& forceState);
    bool setValues(int16_t limit, int8_t forceState);
    bool meterIsUsable(AmsData& meter, uint16_t mainFuse, uint64_t now);
    void regulate(uint64_t now, uint8_t safe);
    void trackChanges(uint8_t newForceState);
    void detectCarDone(uint64_t now);
    void noteOwnForce(uint8_t value);
    void writeSnapshot(uint64_t now, AmsData& meter, bool force);
    void recordHistory(PriceService* prices, Timezone* tz);
    void saveDaily();
    void loadDaily();
    void saveHistory();
    void loadHistory();
    void savePauseState(uint8_t previousForce);
    void clearPauseState();
    void runSchedule(uint64_t now, uint8_t safe, PriceService* prices, Timezone* tz);
    void updatePlan(PriceService* prices, Timezone* tz);
    bool writeForce(uint8_t value);

    Print* debugger;
#if defined(ESP32)
    TeslaVehicle* tesla = NULL;
#endif
    GoEChargerConfig config = {};
    GoEPauseController pause;
    GoELog log;
    uint64_t lastAttempt = 0;
    uint64_t lastUpdate = 0;
    uint64_t lastMeterReading = 0;
    uint64_t lastCommand = 0;
    uint64_t lastSnapshot = 0;
    int16_t lastError = 0;
    uint8_t currentLimit = 0;
    uint8_t safeCurrent = 0;
    uint8_t mainSafeCurrent = 0;
    uint8_t mainFuse = 0;
    uint8_t effectiveFuse = 0;
    bool circuitBinding = false;
    uint8_t fuseCurrentLimit = 0;
    uint8_t peakCurrentLimit = 0;
    uint8_t bindingConstraint = 0;
    float chargerCurrent[3] = { 0, 0, 0 };
    float available[3] = { 0, 0, 0 };
    float chargerVoltage[3] = { 0, 0, 0 };
    uint8_t forceState = 0;
    bool forceByUs = false;
    uint8_t carState = 0;
    uint8_t modelStatus = 0;
    bool carDone = false;
    bool overMax = false;
    uint64_t idleSince = 0;
    uint8_t chargerError = 0;
    uint8_t allowedCurrent = 0;
    uint8_t requestedCurrent = 0;
    uint8_t absoluteMaxCurrent = 0;
    uint8_t cableLimit = 0;
    uint8_t cableLockState = 0;
    uint8_t phaseSwitchMode = 0;
    float temperature = 0;
    float sessionEnergy = 0;
    float chargerPower = 0;
    float hourImport = 0;
    uint16_t projectedHourPower = 0;
    uint8_t reportedPhaseCount = 0;
    bool chargeAllowed = false;
    bool belowMinimum = false;
    bool loggedBelow = false;
    bool peakDataAvailable = false;
    bool seenInitialized = false;
    bool meterBad = false;
    bool chargerLost = false;
    bool limitWriteFailing = false;

    GoEFuseGate fuseGate;
    GoEHistory history;
    GoEDaily daily;
    bool historyConnected = true; // assume connected at boot so a reboot is not a new session
    bool plan[GOE_SCHEDULE_MAX_SLOTS] = {};
    float planPrices[GOE_SCHEDULE_MAX_SLOTS] = {};
    uint16_t planSlots = 0;
    uint16_t plannedCount = 0;
    uint8_t slotMinutes = 15;
    time_t planStart = 0;
    time_t deadline = 0;
    float remainingWh = 0;
    float plannedForWh = -1;
    int16_t plannedLastKnown = -2; // last known price point when planned; re-plan when prices arrive
    bool scheduledNow = false;
    bool manualOverride = false;
    bool sessionDone = false;
    float wattsPerAmp = 0;     // learned from charging, 0 = unknown
    uint8_t plannedCurrent = 6;
    time_t sessionDeadline = 0;
    bool overdue = false; // latched until unplugged; car-done detection needs charging allowed
    bool recoveryPlan = false;
    int8_t scheduleForce = -1; // frc we last wrote in schedule mode, -1 = none
    bool pendingNeutral = false;
    uint8_t offReason = 0;
};
