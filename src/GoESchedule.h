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
#include <limits.h>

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

// Lowest current (A per phase) at which `energyWh` fits in `slots` slots,
// preferring slow charging. Returns maxCurrent when even that does not fit.
static inline uint8_t goeChooseCurrent(float energyWh, float wattsPerAmp, uint8_t slotMinutes, uint16_t slots, uint8_t minCurrent, uint8_t maxCurrent, uint8_t bufferPct) {
    if(maxCurrent < minCurrent) maxCurrent = minCurrent;
    for(uint8_t a = minCurrent; a <= maxCurrent; a++) {
        if(goeSlotsNeeded(energyWh, wattsPerAmp * a, slotMinutes, bufferPct) <= slots) return a;
    }
    return maxCurrent;
}

struct GoEEnergyNeed {
    float remainingWh;
    bool topUp;
    bool mandatory;
};

static inline GoEEnergyNeed goeEnergyNeed(float sessionWh, float targetWh, float topUpWh) {
    if(sessionWh < targetWh) return { targetWh - sessionWh, false, true };
    float remaining = targetWh + topUpWh - sessionWh;
    return { remaining > 0 ? remaining : 0, true, false };
}

static inline uint8_t goeChoosePlanCurrent(const GoEEnergyNeed& need, float wattsPerAmp, uint8_t slotMinutes, uint16_t slots, uint8_t minCurrent, uint8_t maxCurrent, uint8_t bufferPct) {
    return need.topUp ? minCurrent : goeChooseCurrent(need.remainingWh, wattsPerAmp, slotMinutes, slots, minCurrent, maxCurrent, bufferPct);
}

static inline bool goeShouldChargeOverdue(const GoEEnergyNeed& need, time_t now, time_t deadline) {
    return need.mandatory && deadline != 0 && now >= deadline;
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
    // 1 A above the minimum: with 7 A of room a 6 A plan can run, and the
    // margin already sits inside the budget.
    static const uint8_t RESUME_CURRENT = 7;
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

// Detects that the car stopped drawing on its own (target SoC, its own timer)
// and latches that until the car is unplugged or draws again. It must stay set
// while charging is withheld: the schedule switches a finished car off, and
// clearing the flag then would switch it straight back on a minute later.
class GoECarDoneDetector {
public:
    static const uint32_t IDLE_MS = 300000;

    // Returns true on the update that latches.
    bool update(uint64_t now, bool chargeAllowed, uint8_t carState, float sessionWh, bool drawing) {
        bool idleCar = (carState == 3 || carState == 4) && sessionWh > 100 && !drawing;
        if(!idleCar) {
            done = false;
            idleSince = 0;
            return false;
        }
        if(!chargeAllowed) {
            idleSince = 0;
            return false;
        }
        if(idleSince == 0) idleSince = now;
        if(!done && now - idleSince >= IDLE_MS) {
            done = true;
            return true;
        }
        return false;
    }

    bool isDone() const { return done; }

private:
    bool done = false;
    uint64_t idleSince = 0;
};

#define GOE_HISTORY_SLOTS 96      // 24 h of 15-minute slots
#define GOE_HISTORY_SLOT_SECONDS 900

#define GOE_SLOT_CONNECTED 0x01   // car connected at some point in the slot
#define GOE_SLOT_ALLOWED   0x02   // start/stop was On at some point
#define GOE_SLOT_PLANNED   0x04   // the schedule had the slot planned
#define GOE_SLOT_FUSE      0x08   // charging was held off by the fuse budget

struct GoESlotRecord {
    int16_t price;   // price per kWh in 1/1000, INT16_MIN if unknown
    uint16_t wh;     // energy delivered in the slot
    uint8_t flags;   // GOE_SLOT_*
} __attribute__((packed));

// Rolling 24 h history of what the charger did per 15-minute slot, so the
// UI can show plan against outcome.
class GoEHistory {
public:
    GoEHistory() { clear(); }

    void clear() {
        for(uint8_t i = 0; i < GOE_HISTORY_SLOTS; i++) records[i] = empty();
        head = 0;
        currentStart = 0;
        current = empty();
        lastSessionWh = -1;
        whFraction = 0;
    }

    // Call regularly. `sessionWh` is the charger's energy since plug-in.
    // `newSession` is true when the car was plugged in since the last call;
    // only then may the counter restart. Any other decrease (the counter can
    // dip when charging resumes) adds nothing.
    // Returns true when a slot was completed (worth persisting).
    bool update(time_t now, float sessionWh, uint8_t flags, float price, bool newSession = false) {
        time_t slotStart = now - (now % GOE_HISTORY_SLOT_SECONDS);
        bool rolled = false;
        uint32_t added = 0;
        if(currentStart == 0) {
            currentStart = slotStart;
        } else if(slotStart > currentStart) {
            push(current);
            // Gaps (device off) are filled with empty slots, at most a day.
            time_t gap = (slotStart - currentStart) / GOE_HISTORY_SLOT_SECONDS - 1;
            for(time_t i = 0; i < gap && i < GOE_HISTORY_SLOTS; i++) push(empty());
            currentStart = slotStart;
            current = empty();
            rolled = true;
        }

        // After plug-in the counter may still show the previous session for
        // a moment; rebase on decreases until it starts counting up.
        if(newSession) {
            lastSessionWh = -1;
            sessionFresh = true;
        }
        if(sessionWh >= 0) {
            if(sessionFresh && lastSessionWh >= 0 && sessionWh < lastSessionWh) lastSessionWh = sessionWh;
            if(lastSessionWh >= 0 && sessionWh > lastSessionWh) {
                sessionFresh = false;
                whFraction += sessionWh - lastSessionWh;
                uint32_t whole = (uint32_t) whFraction;
                whFraction -= whole;
                uint32_t sum = current.wh + whole;
                current.wh = sum > 65535 ? 65535 : sum;
                added += whole;
            }
            if(lastSessionWh < 0 || sessionWh > lastSessionWh) lastSessionWh = sessionWh;
        }
        current.flags |= flags;
        lastAdded = added;
        if(!isnan(price)) {
            float milli = price * 1000.0f;
            current.price = milli > 32767 ? 32767 : milli < -32767 ? -32767 : (int16_t) lroundf(milli);
        }
        return rolled;
    }

    // Completed slots, oldest first; index GOE_HISTORY_SLOTS - 1 ends where
    // the current slot begins.
    const GoESlotRecord& completed(uint8_t i) const { return records[(head + i) % GOE_HISTORY_SLOTS]; }
    const GoESlotRecord& inProgress() const { return current; }
    uint32_t lastAddedWh() const { return lastAdded; }
    time_t currentSlotStart() const { return currentStart; }
    time_t firstSlotStart() const { return currentStart == 0 ? 0 : currentStart - (time_t) GOE_HISTORY_SLOTS * GOE_HISTORY_SLOT_SECONDS; }

    // Corrects a completed slot. Returns false if `start` is not in the ring.
    bool setCompletedWh(time_t start, uint16_t wh) {
        time_t first = firstSlotStart();
        if(currentStart == 0 || start < first || start >= currentStart || (start - first) % GOE_HISTORY_SLOT_SECONDS) return false;
        records[(head + (start - first) / GOE_HISTORY_SLOT_SECONDS) % GOE_HISTORY_SLOTS].wh = wh;
        return true;
    }

    // Raw ring access for persistence.
    GoESlotRecord* raw() { return records; }
    uint8_t rawHead() const { return head; }
    void restore(uint8_t newHead, time_t start) {
        head = newHead % GOE_HISTORY_SLOTS;
        currentStart = start;
        current = empty();
        lastSessionWh = -1;
        whFraction = 0;
    }

private:
    static GoESlotRecord empty() { GoESlotRecord r = { INT16_MIN, 0, 0 }; return r; }
    void push(const GoESlotRecord& r) {
        records[head] = r;
        head = (head + 1) % GOE_HISTORY_SLOTS;
    }

    GoESlotRecord records[GOE_HISTORY_SLOTS];
    uint8_t head;
    time_t currentStart;
    GoESlotRecord current;
    float lastSessionWh;
    float whFraction;
    bool sessionFresh = false;
    uint32_t lastAdded = 0;
};

// Car energy per day of the month (index 1-31), matching the month plot.
// A day's value is reset the first time that day is seen again.
class GoEDaily {
public:
    GoEDaily() { clear(); }
    void clear() {
        for(uint8_t i = 0; i < 32; i++) wh[i] = 0;
        currentDay = 0;
    }
    // Returns true when the day changed (worth persisting).
    bool add(uint8_t dayOfMonth, uint32_t energyWh) {
        if(dayOfMonth < 1 || dayOfMonth > 31) return false;
        bool changed = dayOfMonth != currentDay;
        if(changed) {
            wh[dayOfMonth] = 0;
            currentDay = dayOfMonth;
        }
        uint32_t sum = wh[dayOfMonth] + energyWh;
        wh[dayOfMonth] = sum > 0xFFFFFFFFu ? 0xFFFFFFFFu : sum;
        return changed;
    }
    void set(uint8_t dayOfMonth, uint32_t energyWh) { if(dayOfMonth >= 1 && dayOfMonth <= 31) wh[dayOfMonth] = energyWh; }
    uint32_t get(uint8_t dayOfMonth) const { return dayOfMonth <= 31 ? wh[dayOfMonth] : 0; }
    uint8_t day() const { return currentDay; }
    uint32_t* raw() { return wh; }
    void restore(uint8_t day) { currentDay = day; }
private:
    uint32_t wh[32];
    uint8_t currentDay;
};
