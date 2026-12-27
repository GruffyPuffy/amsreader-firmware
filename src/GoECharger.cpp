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
#include "LittleFS.h"
#include "AmsStorage.h"
#include "PriceService.h"
#include "LocalDay.h"
#include "TeslaSchedule.h"
#if defined(ESP32)
#include "TeslaVehicle.h"
#endif

#define GOE_ERROR_JSON              -100
#define GOE_ERROR_RESPONSE          -101
#define GOE_ERROR_STALE_METER       -102
#define GOE_ERROR_MISSING_CURRENT    -103
#define GOE_ERROR_MAIN_FUSE          -104

GoECharger::GoECharger(Print* debugger) : debugger(debugger) {
#if defined(ESP32)
    tesla = new TeslaVehicle(debugger);
#endif
    loadHistory();
    loadDaily();
    // A pause we owned before a reboot must still be handed back later.
    if(LittleFS.begin() && LittleFS.exists(FILE_GOE_STATE)) {
        File file = LittleFS.open(FILE_GOE_STATE, "r");
        int previous = file ? file.read() : -1;
        if(file) file.close();
        if(previous >= '0' && previous <= '2') {
            pause.adopt(millis64(), previous - '0');
        }
    }
}

GoECharger::~GoECharger() {
#if defined(ESP32)
    delete tesla;
#endif
}

bool GoECharger::hasTeslaEstimate() const {
#if defined(ESP32)
    return tesla != NULL && tesla->hasEstimate();
#else
    return false;
#endif
}

float GoECharger::getTeslaObservedSoc() const {
#if defined(ESP32)
    return tesla == NULL ? -1 : tesla->getObservedSoc();
#else
    return -1;
#endif
}

float GoECharger::getTeslaEstimatedSoc() const {
#if defined(ESP32)
    return tesla == NULL ? -1 : tesla->getEstimatedSoc(sessionEnergy);
#else
    return -1;
#endif
}

float GoECharger::getTeslaTargetSoc() const {
#if defined(ESP32)
    return tesla == NULL ? -1 : tesla->getTargetSoc();
#else
    return -1;
#endif
}

float GoECharger::getTeslaWhPerPct() const {
#if defined(ESP32)
    return tesla == NULL ? 0 : tesla->getWhPerPct();
#else
    return 0;
#endif
}

float GoECharger::getTeslaLearningWeight() const {
#if defined(ESP32)
    return tesla == NULL ? 0 : tesla->getLearningWeight();
#else
    return 0;
#endif
}

time_t GoECharger::getTeslaLastSocTime() const {
#if defined(ESP32)
    return tesla == NULL ? 0 : tesla->getLastSocTime();
#else
    return 0;
#endif
}

uint8_t GoECharger::getTeslaWakeCount() const {
#if defined(ESP32)
    return tesla == NULL ? 0 : tesla->getWakeCount();
#else
    return 0;
#endif
}

uint8_t GoECharger::getTeslaStatus() const {
#if defined(ESP32)
    return tesla == NULL ? 0 : tesla->getStatus();
#else
    return 0;
#endif
}

int16_t GoECharger::getTeslaError() const {
#if defined(ESP32)
    return tesla == NULL ? 0 : tesla->getLastError();
#else
    return 0;
#endif
}

bool GoECharger::isTeslaOnline() const {
#if defined(ESP32)
    return tesla != NULL && tesla->isOnline();
#else
    return false;
#endif
}

void GoECharger::reloadTeslaCredential() {
#if defined(ESP32)
    delete tesla;
    tesla = new TeslaVehicle(debugger);
#endif
}

void GoECharger::configure(const GoEChargerConfig& newConfig) {
    // Leaving schedule mode hands start/stop back to the charger (Neutral).
    if(config.mode == GOE_MODE_SCHEDULE && newConfig.mode != GOE_MODE_SCHEDULE && scheduleForce >= 0) {
        pendingNeutral = true;
    }
    if(newConfig.mode == GOE_MODE_SCHEDULE && config.mode != GOE_MODE_SCHEDULE) {
        scheduleForce = -1;
        manualOverride = false;
        fuseGate.reset();
    }
    plannedForWh = -1;
    plannedLastKnown = -2;
    planStart = 0;
    config = newConfig;
    lastAttempt = 0;
    lastMeterReading = 0;
    lastCommand = 0;
    lastError = 0;
    currentLimit = 0;
    safeCurrent = 0;
    fuseCurrentLimit = 0;
    peakCurrentLimit = 0;
    bindingConstraint = 0;
    hourImport = 0;
    projectedHourPower = 0;
    belowMinimum = false;
    peakDataAvailable = false;
    limitWriteFailing = false;
    log.add(GOE_EV_START, config.mode);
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

void GoECharger::loop(AmsData& meter, uint16_t mainFuse, EnergyAccounting* accounting, PriceService* prices, Timezone* tz) {
    uint64_t now = millis64();
    if(lastAttempt != 0 && now - lastAttempt < ((uint64_t) config.updateInterval * 1000)) return;
    lastAttempt = now;

    this->mainFuse = mainFuse > 255 ? 255 : mainFuse;
    // The meter cannot tell where the other load is, so it is assumed to be
    // on the charger circuit too. That is conservative and always safe for
    // both the main fuse and the charger circuit fuse.
    uint16_t fuse = mainFuse;
    circuitBinding = false;
    if(config.circuitFuse > 0 && (fuse == 0 || config.circuitFuse < fuse)) {
        fuse = config.circuitFuse;
        circuitBinding = true;
    }
    effectiveFuse = fuse > 255 ? 255 : fuse;
    bool meterOk = meterIsUsable(meter, fuse, now);
    int16_t meterError = meterOk ? 0 : lastError;
    if(!meterOk && !meterBad) log.add(GOE_EV_METER_BAD, meterError);
    meterBad = !meterOk;

    uint64_t meterReading = meter.getLastList2Millis();
    if(meterOk && meterReading == lastMeterReading) return;

    float latestChargerCurrent[3] = { 0, 0, 0 };
    uint8_t activePhases = 0;
    uint8_t newForceState = 0;
    uint8_t previousCar = carState;
    bool firstRead = !seenInitialized;
    if(!readStatus(latestChargerCurrent, activePhases, newForceState)) {
        if(!chargerLost) log.add(GOE_EV_CHARGER_LOST, lastError);
        chargerLost = true;
        // The read may fail on a garbled response while writes still work;
        // keep the charger at the minimum rather than let tcl expire.
        if(config.mode != GOE_MODE_MONITOR && lastUpdate != 0 && now - lastUpdate > 30000
            && (lastCommand == 0 || now - lastCommand >= 300000)) {
            int16_t readError = lastError;
            if(setValues(6, -1)) currentLimit = 6;
            lastError = readError;
        }
        return;
    }
    if(chargerLost) log.add(GOE_EV_CHARGER_OK);
    chargerLost = false;
    trackChanges(newForceState);
    for(uint8_t i = 0; i < 3; i++) chargerCurrent[i] = latestChargerCurrent[i];
    detectCarDone(now);
#if defined(ESP32)
    if(tesla != NULL) {
        bool connected = carState >= 2 && carState <= 5;
        tesla->loop(connected, carState == 2, sessionEnergy);
    }
#endif
    if(carState == 2 && chargerPower > 1000) {
        float maxI = fmaxf(chargerCurrent[0], fmaxf(chargerCurrent[1], chargerCurrent[2]));
        if(maxI >= 4) {
            float sample = chargerPower / maxI;
            wattsPerAmp = wattsPerAmp <= 0 ? sample : wattsPerAmp * 0.9f + sample * 0.1f;
        }
    }
    // The app/Tibber may raise the charger's own setting above our maximum.
    // In Limit/Pause mode our tcl still caps it; in Monitor mode it does not.
    bool over = requestedCurrent > config.maxCurrent || allowedCurrent > config.maxCurrent;
    if(over && !overMax) log.add(GOE_EV_OVER_MAX, requestedCurrent, allowedCurrent);
    overMax = over;
    bool snapshotNow = firstRead || previousCar != carState;
    if(meterOk) lastMeterReading = meterReading;

    uint8_t safe = 0;
    fuseCurrentLimit = 0;
    peakCurrentLimit = config.maxCurrent;
    peakDataAvailable = false;
    hourImport = 0;
    projectedHourPower = 0;
    bindingConstraint = 4; // meter unavailable
    mainSafeCurrent = 0;
    available[0] = available[1] = available[2] = 0;

    if(meterOk) {
        float meterCurrent[3] = {
            meter.getL1Current(), meter.getL2Current(), meter.getL3Current()
        };
        GoELoadCalculation calculation = calculateLimit(
            meterCurrent, latestChargerCurrent, config.phaseMap, activePhases,
            fuse, config.safetyMargin, config.maxCurrent
        );
        fuseCurrentLimit = calculation.limit;
        mainSafeCurrent = calculation.limit;
        if(circuitBinding && mainFuse > fuse) {
            // Also record what the main fuse alone would allow, for diagnosis.
            mainSafeCurrent = calculateLimit(
                meterCurrent, latestChargerCurrent, config.phaseMap, activePhases,
                mainFuse, config.safetyMargin, config.maxCurrent
            ).limit;
        }
        for(uint8_t i = 0; i < 3; i++) available[i] = calculation.available[i] > 0 ? calculation.available[i] : 0;
        bindingConstraint = fuseCurrentLimit < config.maxCurrent ? (circuitBinding ? 5 : 1) : 3;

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
                if(peakCurrentLimit < calculation.limit) {
                    bindingConstraint = 2;
                    calculation.limit = peakCurrentLimit;
                }
            }
        }
        safe = calculation.limit;
    }

    safeCurrent = safe;
    bool below = safe < GoEPauseController::MIN_CURRENT;
    // Log with 1 A hysteresis so readings hovering around 6 A do not flood
    // the log; the control logic itself still uses the exact threshold.
    // Without a car there is nothing to protect, so household load swings
    // are not logged at all.
    if(carState < 2 || carState > 5) {
        loggedBelow = false;
    } else if(below && !loggedBelow) {
        log.add(GOE_EV_BELOW_MIN, safe);
        loggedBelow = true;
    } else if(loggedBelow && safe >= GoEPauseController::MIN_CURRENT + 1) {
        log.add(GOE_EV_RECOVERED, safe);
        loggedBelow = false;
    }
    belowMinimum = below;

    if(pendingNeutral && config.mode != GOE_MODE_SCHEDULE) {
        if(writeForce(GOE_FORCE_NEUTRAL)) {
            pendingNeutral = false;
            scheduleForce = -1;
            log.add(GOE_EV_RELEASE, GOE_FORCE_NEUTRAL);
        }
    }

    if(config.mode == GOE_MODE_SCHEDULE) {
        if(pause.ownsPause()) {
            pause.confirmResume();
            clearPauseState();
        }
        runSchedule(now, safe, prices, tz);
    } else if(config.mode == GOE_MODE_MONITOR) {
        currentLimit = 0;
        if(pause.ownsPause()) release();
    } else {
        GoEPauseDecision d = pause.update(now, config.mode == GOE_MODE_PAUSE, safe, forceState);
        if(d.event == GOE_PAUSE_EVENT_OVERRIDDEN || d.event == GOE_PAUSE_EVENT_SUSPENDED) {
            log.add(GOE_EV_OVERRIDE, forceState);
            clearPauseState();
        }
        if(d.event == GOE_PAUSE_EVENT_SUSPENDED) log.add(GOE_EV_SUSPEND);
        if(d.event == GOE_PAUSE_EVENT_UNSUSPENDED) log.add(GOE_EV_UNSUSPEND);

        if(d.action == GOE_PAUSE_ACTION_PAUSE) {
            uint8_t previous = forceState;
            if(setValues(6, GOE_FORCE_OFF)) {
                pause.confirmPause(now);
                savePauseState(previous);
                noteOwnForce(GOE_FORCE_OFF);
                currentLimit = 6;
                log.add(GOE_EV_PAUSE, safe, previous);
            } else {
                log.add(GOE_EV_WRITE_FAILED, lastError, GOE_FORCE_OFF);
            }
        } else if(d.action == GOE_PAUSE_ACTION_RESUME) {
            if(setValues(6, d.force)) {
                pause.confirmResume();
                clearPauseState();
                noteOwnForce(d.force);
                currentLimit = 6;
                log.add(GOE_EV_RESUME, safe, d.force);
            } else {
                log.add(GOE_EV_WRITE_FAILED, lastError, d.force);
            }
        } else {
            regulate(now, safe);
        }
    }

    recordHistory(prices, tz);
    writeSnapshot(now, meter, snapshotNow);
    if(!meterOk) lastError = meterError;
}

bool GoECharger::writeForce(uint8_t value) {
    if(setValues(-1, value)) {
        noteOwnForce(value);
        return true;
    }
    log.add(GOE_EV_WRITE_FAILED, lastError, value);
    return false;
}

void GoECharger::runSchedule(uint64_t now, uint8_t safe, PriceService* prices, Timezone* tz) {
    bool connected = carState >= 2 && carState <= 5;

    // Anyone else changing start/stop (app, button) takes over until the car
    // is unplugged; we keep capping the current.
    if(connected && !manualOverride && scheduleForce >= 0 && forceState != scheduleForce) {
        manualOverride = true;
        scheduledNow = false;
        log.add(GOE_EV_MANUAL, forceState);
    }
    if(!connected) {
        manualOverride = false;
        sessionDone = false;
        sessionDeadline = 0;
        overdue = false;
        recoveryPlan = false;
    } else {
        sessionDone = carDone.isDone();
    }
#if defined(ESP32)
    if(connected && tesla != NULL && tesla->hasEstimate()) {
        sessionDone = sessionDone || tesla->isComplete();
    }
#endif
    if(manualOverride) {
        regulate(now, safe);
        return;
    }

    bool blocked = fuseGate.update(now, safe);
    uint8_t reason = 0;
    if(!connected) {
        reason = GOE_OFF_NO_CAR;
        planSlots = plannedCount = 0;
        plannedForWh = -1;
        remainingWh = 0;
        scheduledNow = false;
    } else if(sessionDone) {
        reason = GOE_OFF_DONE;
        // Drop a plan made before the session was known to be done (e.g.
        // from the energy target before the Tesla was read), so the UI does
        // not show slots that will never run. planStart = 0 forces a fresh
        // plan if the session stops being done.
        planSlots = plannedCount = 0;
        planStart = 0;
        remainingWh = 0;
        scheduledNow = false;
    } else {
        updatePlan(prices, tz);
        time_t nowUtc = time(nullptr);
        bool teslaEstimate = false;
#if defined(ESP32)
        teslaEstimate = tesla != NULL && tesla->hasEstimate();
        if(tesla != NULL && tesla->needsVerification(nowUtc, sessionDeadline)) {
            tesla->requestVerification();
        }
#endif
        GoEEnergyNeed need = teslaEstimate
            ? GoEEnergyNeed{ remainingWh, false, remainingWh > 0 }
            : goeEnergyNeed(sessionEnergy, config.energyTarget * 1000.0f, 2000.0f);
        bool recoveryRequired = teslaEstimate && teslaRecoveryRequired(nowUtc, sessionDeadline, remainingWh);
        time_t hardDeadline = recoveryRequired ? teslaRecoveryDeadline(sessionDeadline) : sessionDeadline;
        recoveryPlan = teslaEstimate && teslaRecoveryActive(nowUtc, sessionDeadline, remainingWh);
        if(recoveryPlan || !need.mandatory) overdue = false;
        if(!overdue && goeShouldChargeOverdue(need, nowUtc, hardDeadline)) {
            // Missed the ready-by time: finish as soon as the fuse allows.
            overdue = true;
            log.add(GOE_EV_OVERDUE, (int16_t) roundf(remainingWh / 100.0f));
        }
        if(overdue) {
            scheduledNow = true;
            plannedCurrent = config.maxCurrent;
        }
        if(!scheduledNow) reason = GOE_OFF_NOT_PLANNED;
        else if(blocked) reason = GOE_OFF_FUSE;
    }

    uint8_t desired = reason == 0 ? GOE_FORCE_ON : GOE_FORCE_OFF;
    if(desired != forceState || scheduleForce < 0) {
        if(writeForce(desired)) {
            scheduleForce = desired;
            if(desired == GOE_FORCE_ON) {
                float price = scheduledNow && planSlots > 0 && !isnan(planPrices[0]) ? planPrices[0] : 0;
                log.add(GOE_EV_SCHED_ON, (int16_t) roundf(price * 100), safe);
            } else {
                log.add(GOE_EV_SCHED_OFF, reason, safe);
            }
        }
    }
    offReason = reason;
    if(desired == GOE_FORCE_ON) regulate(now, safe < plannedCurrent ? safe : plannedCurrent);
}

void GoECharger::updatePlan(PriceService* prices, Timezone* tz) {
    bool teslaEstimate = false;
#if defined(ESP32)
    teslaEstimate = tesla != NULL && tesla->hasEstimate();
#endif
    GoEEnergyNeed need = teslaEstimate
#if defined(ESP32)
        ? GoEEnergyNeed{ tesla->getRemainingWh(sessionEnergy), false, tesla->getRemainingWh(sessionEnergy) > 0 }
#else
        ? GoEEnergyNeed{ 0, false, false }
#endif
        : goeEnergyNeed(sessionEnergy, config.energyTarget * 1000.0f, 2000.0f);
    remainingWh = need.remainingWh;
    if(need.topUp) plannedCurrent = GoEFuseGate::MIN_CURRENT;

    time_t nowUtc = time(nullptr);
    if(tz == NULL || nowUtc < 1600000000) {
        // No clock: charge right away rather than not at all.
        scheduledNow = true;
        planSlots = plannedCount = 0;
        return;
    }

    bool havePrices = prices != NULL && prices->hasAnyPrice();
    if(!havePrices && prices != NULL && millis64() < 300000) {
        // Just booted: give the price service time to fetch before falling
        // back to charging right away.
        scheduledNow = false;
        planSlots = plannedCount = 0;
        return;
    }
    slotMinutes = havePrices ? prices->getResolutionInMinutes() : 15;
    uint32_t slotSeconds = (uint32_t) slotMinutes * 60;
    time_t midnight = localMidnightUtc(tz, nowUtc);
    uint16_t currentIndex = (nowUtc - midnight) / slotSeconds;
    time_t start = midnight + (time_t) currentIndex * slotSeconds;

    int16_t lastKnown = havePrices ? prices->getLastKnownPricePoint(PRICE_DIRECTION_IMPORT) : -1;
    time_t normalDeadline = tz->toUTC(goeNextDeadlineLocal(tz->toLocal(nowUtc), config.readyWeekday, config.readyWeekend));
    time_t planningDeadline = teslaEstimate && sessionDeadline != 0
        && teslaRecoveryRequired(nowUtc, sessionDeadline, remainingWh)
        ? teslaRecoveryDeadline(sessionDeadline)
        : normalDeadline;
    bool sameNeed = remainingWh <= 0 ? plannedForWh <= 0 : plannedForWh > 0 && fabsf(remainingWh - plannedForWh) < 500;
    if(start == planStart && lastKnown == plannedLastKnown && sameNeed && deadline == planningDeadline) return;
    plannedLastKnown = lastKnown;
    deadline = planningDeadline;
    uint32_t window = deadline > start ? (uint32_t) (deadline - start) : 0;
    uint16_t slots = window / slotSeconds;
    if(slots == 0) slots = 1;
    if(slots > GOE_SCHEDULE_MAX_SLOTS) slots = GOE_SCHEDULE_MAX_SLOTS;

    for(uint16_t i = 0; i < slots; i++) {
        uint16_t index = currentIndex + i;
        float p = NAN;
        if(havePrices && index <= 255) {
            float v = prices->getPricePoint(PRICE_DIRECTION_IMPORT, index);
            if(v != PRICE_NO_VALUE) p = v;
        }
        planPrices[i] = p;
    }

    // Prefer slow charging: the lowest current at which the need fits in
    // the time left. Watts per amp is learned while charging (phases, voltage).
    float wpa = wattsPerAmp > 0 ? wattsPerAmp : (phaseSwitchMode == 1 ? 1 : 3) * 230.0f;
    plannedCurrent = goeChoosePlanCurrent(need, wpa, slotMinutes, slots, GoEFuseGate::MIN_CURRENT, config.maxCurrent, 25);
    uint16_t needed = goeSlotsNeeded(remainingWh, wpa * plannedCurrent, slotMinutes, 25);
    uint16_t previousCount = plannedCount;
    plannedCount = goePlanCheapest(planPrices, slots, needed, plan);
    planSlots = slots;
    bool firstPlan = plannedForWh < 0;
    planStart = start;
    if(firstPlan) sessionDeadline = normalDeadline;
    plannedForWh = remainingWh;
    scheduledNow = plan[0];

    if(firstPlan || previousCount != plannedCount) {
        log.add(GOE_EV_PLAN, plannedCurrent * 256 + plannedCount, (int16_t) roundf(remainingWh / 100.0f));
    }
}

void GoECharger::regulate(uint64_t now, uint8_t safe) {
    // IEC 61851 cannot signal less than 6 A per phase, so 6 A is the floor
    // whenever we are not pausing.
    uint8_t requested = safe < 6 ? 6 : safe;
    if(currentLimit < 6) requested = 6;
    else if(requested > currentLimit + 1) requested = currentLimit + 1;

    // tcl expires after ten minutes. Refresh halfway through that window even
    // when the calculated value is unchanged.
    bool refresh = lastCommand == 0 || now - lastCommand >= 300000;
    if(requested == currentLimit && !refresh) return;
    if(setValues(requested, -1)) {
        currentLimit = requested;
        limitWriteFailing = false;
    } else if(!limitWriteFailing) {
        limitWriteFailing = true;
        log.add(GOE_EV_WRITE_FAILED, lastError, -1);
    }
}

void GoECharger::trackChanges(uint8_t newForceState) {
    if(!seenInitialized) {
        forceState = newForceState;
        forceByUs = pause.ownsPause() && newForceState == GOE_FORCE_OFF;
        seenInitialized = true;
        return;
    }
    if(newForceState != forceState) {
        log.add(GOE_EV_FORCE, forceState, newForceState);
        forceState = newForceState;
        forceByUs = false;
    }
}

void GoECharger::detectCarDone(uint64_t now) {
    // Charger allows charging, a car is connected and has charged this
    // session, yet it draws nothing: the car itself stopped (target SoC,
    // its own schedule). Requires 5 minutes to ride out short car pauses.
    bool drawing = chargerCurrent[0] >= 1.0f || chargerCurrent[1] >= 1.0f || chargerCurrent[2] >= 1.0f;
    if(carDone.update(now, chargeAllowed, carState, sessionEnergy, drawing)) {
        float tenths = sessionEnergy / 100.0f;
        log.add(GOE_EV_CAR_DONE, tenths > 32767 ? 32767 : (int16_t) tenths);
    }
}

void GoECharger::noteOwnForce(uint8_t value) {
    forceState = value;
    forceByUs = true;
}

void GoECharger::writeSnapshot(uint64_t now, AmsData& meter, bool force) {
    bool connected = carState >= 2 && carState <= 5;
    if(!force && !(connected || pause.ownsPause())) return;
    // State changes are logged as their own events; snapshots only add the
    // currents behind them. Denser while charging, when heating and car
    // overlap matters, and sparse while a car just sits connected.
    uint32_t interval = carState == 2 ? 300000 : 1800000;
    if(!force && lastSnapshot != 0 && now - lastSnapshot < interval) return;
    lastSnapshot = now;

    char info[192];
    snprintf_P(info, sizeof(info),
        PSTR("mode=%u sch=%u/%u car=%u ms=%u frc=%u amp=%u tcl=%u safe=%u safe_main=%u fuse=%u hour=%u meter=%.1f/%.1f/%.1f charger=%.1f/%.1f/%.1f p=%.0f"),
        config.mode, scheduledNow ? 1 : 0, offReason, carState, modelStatus, forceState, requestedCurrent, currentLimit, safeCurrent, mainSafeCurrent,
        fuseCurrentLimit, peakCurrentLimit,
        meter.getL1Current(), meter.getL2Current(), meter.getL3Current(),
        chargerCurrent[0], chargerCurrent[1], chargerCurrent[2], chargerPower);
    log.snapshot(info);
}

void GoECharger::recordHistory(PriceService* prices, Timezone* tz) {
    time_t now = time(nullptr);
    if(now < 1600000000) return;
    uint8_t flags = 0;
    if(carState >= 2 && carState <= 5) flags |= GOE_SLOT_CONNECTED;
    if(chargeAllowed) flags |= GOE_SLOT_ALLOWED;
    if(config.mode == GOE_MODE_SCHEDULE && scheduledNow) {
        flags |= GOE_SLOT_PLANNED;
        if(fuseGate.isBlocked()) flags |= GOE_SLOT_FUSE;
    }
    if(pause.ownsPause()) flags |= GOE_SLOT_FUSE;
    float price = NAN;
    if(prices != NULL && prices->hasPrice()) price = prices->getCurrentPrice(PRICE_DIRECTION_IMPORT);
    bool connected = (flags & GOE_SLOT_CONNECTED) != 0;
    bool plugged = connected && !historyConnected;
    historyConnected = connected;
    bool rolled = history.update(now, sessionEnergy, flags, price, plugged);
    if(tz != NULL) {
        tmElements_t tm;
        breakTime(tz->toLocal(now), tm);
        daily.add(tm.Day, history.lastAddedWh());
    }
    if(rolled) {
        saveHistory();
        saveDaily();
    }
}

struct GoEHistoryFileHeader {
    uint8_t magic;
    uint8_t head;
    uint32_t currentStart;
} __attribute__((packed));

bool GoECharger::correctHistory(time_t slotStart, uint16_t wh) {
    if(!history.setCompletedWh(slotStart, wh)) return false;
    saveHistory();
    return true;
}

bool GoECharger::setDailyWh(uint8_t dayOfMonth, uint32_t wh) {
    if(dayOfMonth < 1 || dayOfMonth > 31) return false;
    daily.set(dayOfMonth, wh);
    saveDaily();
    return true;
}

void GoECharger::saveDaily() {
    if(!LittleFS.begin()) return;
    File file = LittleFS.open(FILE_GOE_DAILY, "w");
    if(!file) return;
    uint8_t header[2] = { 0x44, daily.day() };
    file.write(header, 2);
    file.write((uint8_t*) daily.raw(), sizeof(uint32_t) * 32);
    file.close();
}

void GoECharger::loadDaily() {
    if(!LittleFS.begin() || !LittleFS.exists(FILE_GOE_DAILY)) return;
    File file = LittleFS.open(FILE_GOE_DAILY, "r");
    if(!file) return;
    uint8_t header[2];
    if(file.size() == 2 + sizeof(uint32_t) * 32 && file.read(header, 2) == 2 && header[0] == 0x44
        && file.read((uint8_t*) daily.raw(), sizeof(uint32_t) * 32) == sizeof(uint32_t) * 32) {
        daily.restore(header[1]);
    } else {
        daily.clear();
    }
    file.close();
}

void GoECharger::saveHistory() {
    if(!LittleFS.begin()) return;
    File file = LittleFS.open(FILE_GOE_HISTORY, "w");
    if(!file) return;
    GoEHistoryFileHeader header = { 0x48, history.rawHead(), (uint32_t) history.currentSlotStart() };
    file.write((uint8_t*) &header, sizeof(header));
    file.write((uint8_t*) history.raw(), sizeof(GoESlotRecord) * GOE_HISTORY_SLOTS);
    file.close();
}

void GoECharger::loadHistory() {
    if(!LittleFS.begin() || !LittleFS.exists(FILE_GOE_HISTORY)) return;
    File file = LittleFS.open(FILE_GOE_HISTORY, "r");
    if(!file) return;
    GoEHistoryFileHeader header;
    size_t expected = sizeof(GoESlotRecord) * GOE_HISTORY_SLOTS;
    if(file.size() == sizeof(header) + expected && file.read((uint8_t*) &header, sizeof(header)) == sizeof(header) && header.magic == 0x48) {
        if(file.read((uint8_t*) history.raw(), expected) == expected) {
            history.restore(header.head, header.currentStart);
        } else {
            history.clear();
        }
    }
    file.close();
}

void GoECharger::savePauseState(uint8_t previousForce) {
    if(!LittleFS.begin()) return;
    File file = LittleFS.open(FILE_GOE_STATE, "w");
    if(!file) return;
    file.write((uint8_t) ('0' + previousForce));
    file.close();
}

void GoECharger::clearPauseState() {
    if(!LittleFS.begin()) return;
    if(LittleFS.exists(FILE_GOE_STATE)) LittleFS.remove(FILE_GOE_STATE);
}

bool GoECharger::readStatus(float chargerCurrent[3], uint8_t& activePhases, uint8_t& forceState) {
    char url[256];
    snprintf_P(url, sizeof(url), PSTR("http://%s:%u/api/status?filter=car,err,frc,nrg,acu,alw,cbl,cus,wh,pnp,amp,ama,tma,psm,modelStatus"), config.host, config.port);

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
        chargerVoltage[i] = nrg[i].as<float>();
        chargerCurrent[i] = nrg[4 + i].as<float>();
        if(chargerCurrent[i] >= 1.0f) activePhases |= (1 << i);
    }
    forceState = doc["frc"].as<uint8_t>();
    uint8_t newCar = doc["car"].is<uint8_t>() ? doc["car"].as<uint8_t>() : 0;
    uint8_t newError = doc["err"].is<uint8_t>() ? doc["err"].as<uint8_t>() : 0;
    uint8_t newAmp = doc["amp"].is<uint8_t>() ? doc["amp"].as<uint8_t>() : 0;
    uint8_t newModelStatus = doc["modelStatus"].is<uint8_t>() ? doc["modelStatus"].as<uint8_t>() : 0;
    if(seenInitialized) {
        if(newCar != carState) log.add(GOE_EV_CAR, carState, newCar);
#if defined(ESP32)
        // Between waiting (3) and finished (4/5) without charging (2) involved,
        // the change came from the car, not from our start/stop: typically its
        // charge limit was changed, or it was replugged faster than we poll.
        if(tesla != NULL && newCar != carState && carState >= 3 && carState <= 5 && newCar >= 3 && newCar <= 5) {
            tesla->requestRead();
        }
#endif
        if(newAmp != requestedCurrent) log.add(GOE_EV_AMP, requestedCurrent, newAmp);
        if(newError != chargerError && newError != 0) log.add(GOE_EV_CHARGER_ERROR, newError);
        if(newModelStatus != modelStatus) log.add(GOE_EV_REASON, modelStatus, newModelStatus);
    }
    modelStatus = newModelStatus;
    carState = newCar;
    chargerError = newError;
    requestedCurrent = newAmp;
    absoluteMaxCurrent = doc["ama"].is<uint8_t>() ? doc["ama"].as<uint8_t>() : 0;
    allowedCurrent = doc["acu"].is<int>() && doc["acu"].as<int>() > 0 ? doc["acu"].as<uint8_t>() : 0;
    cableLimit = doc["cbl"].is<int>() && doc["cbl"].as<int>() > 0 ? doc["cbl"].as<uint8_t>() : 0;
    cableLockState = doc["cus"].is<uint8_t>() ? doc["cus"].as<uint8_t>() : 0;
    sessionEnergy = doc["wh"].isNull() ? 0 : doc["wh"].as<float>();
    chargerPower = nrg[11].as<float>();
    if(chargerPower < 0) chargerPower = 0;
    reportedPhaseCount = doc["pnp"].is<uint8_t>() ? doc["pnp"].as<uint8_t>() : 0;
    phaseSwitchMode = doc["psm"].is<uint8_t>() ? doc["psm"].as<uint8_t>() : 0;
    temperature = 0;
    for(JsonVariant t : doc["tma"].as<JsonArray>()) {
        if(!t.isNull() && t.as<float>() > temperature) temperature = t.as<float>();
    }
    chargeAllowed = doc["alw"].is<bool>() && doc["alw"].as<bool>();
    lastUpdate = millis64();
    lastError = 0;
    return true;
}

bool GoECharger::setValues(int16_t limit, int8_t newForceState) {
    char url[192];
    int pos = snprintf_P(url, sizeof(url), PSTR("http://%s:%u/api/set?"), config.host, config.port);
    if(limit >= 0) pos += snprintf_P(url + pos, sizeof(url) - pos, PSTR("tcl=%d&"), limit);
    if(newForceState >= 0) pos += snprintf_P(url + pos, sizeof(url) - pos, PSTR("frc=%d&"), newForceState);
    url[pos - 1] = '\0';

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
    if(jsonError || (limit >= 0 && doc["tcl"] != true) || (newForceState >= 0 && doc["frc"] != true)) {
        lastError = jsonError ? GOE_ERROR_JSON : GOE_ERROR_RESPONSE;
        return false;
    }
    lastUpdate = millis64();
    if(limit >= 0) lastCommand = lastUpdate;
    lastError = 0;
    return true;
}

void GoECharger::release() {
    if(scheduleForce >= 0) {
        // Disabled while in schedule mode: let the charger decide again.
        if(writeForce(GOE_FORCE_NEUTRAL)) log.add(GOE_EV_RELEASE, GOE_FORCE_NEUTRAL);
        scheduleForce = -1;
    }
    if(pause.ownsPause()) {
        float current[3];
        uint8_t phases = 0;
        uint8_t frc = 0;
        // Only hand back if frc is still our Off; otherwise someone already
        // took over and must not be overruled.
        // Keep the persisted state when the charger is unreachable so the
        // pause is handed back the next time the integration runs.
        if(!readStatus(current, phases, frc)) return;
        if(frc == GOE_FORCE_OFF) {
            uint8_t previous = pause.previousForce();
            if(setValues(-1, previous)) {
                noteOwnForce(previous);
                log.add(GOE_EV_RELEASE, previous);
            } else {
                log.add(GOE_EV_WRITE_FAILED, lastError, previous);
                return;
            }
        }
        pause.confirmResume();
        clearPauseState();
    }
    currentLimit = 0;
}
