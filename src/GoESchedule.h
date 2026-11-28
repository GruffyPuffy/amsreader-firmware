/**
 * @copyright Utilitech AS 2023-2026
 * License: Fair Source 5
 *
 * Price-based charging plan for the go-e "Schedule" mode. Arduino-free so it
 * can be unit tested natively.
 */
#pragma once

#include <stdint.h>
#include <math.h>
#include <time.h>

#define GOE_SCHEDULE_MAX_SLOTS 192

// Next "ready by" deadline, in local time (seconds since epoch as if UTC).
// The deadline's own day decides whether the weekday or weekend time applies.
static inline time_t goeNextDeadlineLocal(time_t localNow, uint16_t weekdayMinutes, uint16_t weekendMinutes) {
    time_t dayStart = localNow - (localNow % 86400);
    for(uint8_t d = 0; d < 3; d++) {
        time_t day = dayStart + (time_t) d * 86400;
        uint8_t wday = (uint8_t) (((day / 86400) + 4) % 7); // 0 = Sunday, 1970-01-01 was a Thursday
        bool weekend = wday == 0 || wday == 6;
        time_t deadline = day + (time_t) (weekend ? weekendMinutes : weekdayMinutes) * 60;
        if(deadline > localNow) return deadline;
    }
    return dayStart + 86400 + (time_t) weekdayMinutes * 60;
}

// Slots needed to deliver `energyWh` at `powerW`, with `bufferPct` extra to
// absorb fuse pauses and charging below the expected power.
static inline uint16_t goeSlotsNeeded(float energyWh, float powerW, uint8_t slotMinutes, uint8_t bufferPct) {
    if(energyWh <= 0) return 0;
    if(powerW < 100 || slotMinutes == 0) return 0;
    float slotWh = powerW * slotMinutes / 60.0f;
    return (uint16_t) ceilf(energyWh * (100 + bufferPct) / 100.0f / slotWh);
}

// Chooses the `needed` cheapest slots among `slots` (index 0 = now). Unknown
// prices (NAN) count as the average known price, so known cheap slots are
// preferred and the plan improves once tomorrow's prices are published. With
// no prices at all, the earliest slots are chosen. Ties go to the earlier
// slot. Returns the number of slots chosen.
static inline uint16_t goePlanCheapest(const float* prices, uint16_t slots, uint16_t needed, bool* chosen) {
    if(slots > GOE_SCHEDULE_MAX_SLOTS) slots = GOE_SCHEDULE_MAX_SLOTS;
    for(uint16_t i = 0; i < slots; i++) chosen[i] = false;
    if(needed > slots) needed = slots;

    float sum = 0;
    uint16_t known = 0;
    for(uint16_t i = 0; i < slots; i++) {
        if(!isnan(prices[i])) {
            sum += prices[i];
            known++;
        }
    }
    float fallback = known > 0 ? sum / known : 0;

    for(uint16_t n = 0; n < needed; n++) {
        int16_t best = -1;
        float bestPrice = 0;
        for(uint16_t i = 0; i < slots; i++) {
            if(chosen[i]) continue;
            float p = isnan(prices[i]) ? fallback : prices[i];
            if(best < 0 || p < bestPrice) {
                best = i;
                bestPrice = p;
            }
        }
        chosen[best] = true;
    }
    return needed;
}

// Keeps charging off after a fuse-budget shortfall until the budget has
// recovered with headroom for a while, so thermostat-driven loads (boiler,
// heat pump) do not toggle the car on and off.
class GoEFuseGate {
public:
    static const uint8_t MIN_CURRENT = 6;
    static const uint8_t RESUME_CURRENT = 8;
    static const uint32_t RESUME_DELAY_MS = 120000;
    static const uint32_t MIN_BLOCK_MS = 300000;

    // Returns true while charging must stay off.
    bool update(uint64_t now, uint8_t safeCurrent) {
        if(!blocked) {
            if(safeCurrent < MIN_CURRENT) {
                blocked = true;
                blockedAt = now;
                okSince = 0;
            }
            return blocked;
        }
        if(safeCurrent >= RESUME_CURRENT) {
            if(okSince == 0) okSince = now;
            if(now - okSince >= RESUME_DELAY_MS && now - blockedAt >= MIN_BLOCK_MS) {
                blocked = false;
            }
        } else {
            okSince = 0;
        }
        return blocked;
    }

    bool isBlocked() const { return blocked; }
    void reset() { blocked = false; okSince = 0; }

private:
    bool blocked = false;
    uint64_t blockedAt = 0;
    uint64_t okSince = 0;
};
