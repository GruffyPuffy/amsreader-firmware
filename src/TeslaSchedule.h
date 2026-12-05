/**
 * @copyright Utilitech AS 2023-2026
 * License: Fair Source 5
 *
 * Arduino-free Tesla SoC estimation helpers.
 */
#pragma once

#include <math.h>
#include <stdint.h>
#include <time.h>

static constexpr float TESLA_DEFAULT_WH_PER_PCT = 775.0f;

struct TeslaWhPerPctLearning {
    float whPerPct;
    float weight;
    bool accepted;
};

static inline float teslaEstimateSoc(float observedSoc, float observedSessionWh, float currentSessionWh, float whPerPct) {
    if(observedSoc < 0 || whPerPct <= 0) return -1;
    float delivered = currentSessionWh - observedSessionWh;
    if(delivered < 0) delivered = 0;
    float estimated = observedSoc + delivered / whPerPct;
    return estimated > 100 ? 100 : estimated;
}

static inline float teslaRemainingWh(float observedSoc, float targetSoc, float observedSessionWh, float currentSessionWh, float whPerPct) {
    float estimated = teslaEstimateSoc(observedSoc, observedSessionWh, currentSessionWh, whPerPct);
    if(estimated < 0 || targetSoc <= estimated) return 0;
    return (targetSoc - estimated) * whPerPct;
}

static inline TeslaWhPerPctLearning teslaLearnWhPerPct(
    float previousSoc,
    float currentSoc,
    float previousSessionWh,
    float currentSessionWh,
    float currentWhPerPct,
    float currentWeight
) {
    float deltaSoc = currentSoc - previousSoc;
    float deltaWh = currentSessionWh - previousSessionWh;
    if(deltaSoc < 3 || deltaWh <= 0) return { currentWhPerPct, currentWeight, false };

    float sample = deltaWh / deltaSoc;
    if(sample < 300 || sample > 2000) return { currentWhPerPct, currentWeight, false };

    float sampleWeight = deltaSoc > 20 ? 20 : deltaSoc;
    float retainedWeight = currentWeight > 100 ? 100 : currentWeight;
    float totalWeight = retainedWeight + sampleWeight;
    float learned = retainedWeight > 0
        ? (currentWhPerPct * retainedWeight + sample * sampleWeight) / totalWeight
        : sample;
    return { learned, totalWeight > 100 ? 100 : totalWeight, true };
}

static inline bool teslaRecoveryRequired(time_t now, time_t readyBy, float remainingWh) {
    return readyBy != 0 && now >= readyBy && remainingWh > 0;
}

static inline time_t teslaRecoveryDeadline(time_t readyBy) {
    return readyBy == 0 ? 0 : readyBy + 2 * 3600;
}

static inline bool teslaRecoveryActive(time_t now, time_t readyBy, float remainingWh) {
    return teslaRecoveryRequired(now, readyBy, remainingWh) && now < teslaRecoveryDeadline(readyBy);
}
