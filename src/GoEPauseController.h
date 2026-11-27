/**
 * @copyright Utilitech AS 2023-2026
 * License: Fair Source 5
 *
 * Decides when the go-e integration may pause charging (frc=1) and when it
 * must hand control back. Arduino-free so it can be unit tested natively.
 *
 * Rules:
 *  - Pause only when allowed by mode, safe current is below 6 A and nobody
 *    else has already stopped the charger. Remember the force state we
 *    replaced so it can be restored.
 *  - Resume after at least MIN_PAUSE_MS, once safe current has stayed at or
 *    above 6 A + RESUME_HEADROOM for RESUME_DELAY_MS. Resume restores the
 *    remembered force state, but only while frc is still our 1.
 *  - If anyone else changes frc during our pause (Tibber, app, button), we
 *    give up ownership. After MAX_OVERRIDES such overrides within
 *    OVERRIDE_WINDOW_MS we stop pausing for SUSPEND_MS to avoid a stop/start
 *    fight; the current limit still applies.
 */
#pragma once

#include <stdint.h>

#define GOE_FORCE_NEUTRAL 0
#define GOE_FORCE_OFF 1
#define GOE_FORCE_ON 2

enum GoEPauseAction : uint8_t {
    GOE_PAUSE_ACTION_NONE = 0,
    GOE_PAUSE_ACTION_PAUSE,
    GOE_PAUSE_ACTION_RESUME
};

enum GoEPauseEvent : uint8_t {
    GOE_PAUSE_EVENT_NONE = 0,
    GOE_PAUSE_EVENT_OVERRIDDEN,
    GOE_PAUSE_EVENT_SUSPENDED,
    GOE_PAUSE_EVENT_UNSUSPENDED
};

struct GoEPauseDecision {
    GoEPauseAction action;
    uint8_t force; // frc to write for PAUSE (1) or RESUME (restored value)
    GoEPauseEvent event;
};

class GoEPauseController {
public:
    static const uint8_t MIN_CURRENT = 6;
    static const uint8_t RESUME_HEADROOM = 2;
    static const uint32_t RESUME_DELAY_MS = 120000;
    static const uint32_t MIN_PAUSE_MS = 300000;
    static const uint8_t MAX_OVERRIDES = 3;
    static const uint32_t OVERRIDE_WINDOW_MS = 3600000;
    static const uint32_t SUSPEND_MS = 3600000;

    GoEPauseDecision update(uint64_t now, bool pauseAllowed, uint8_t safeCurrent, uint8_t forceState) {
        GoEPauseDecision d = { GOE_PAUSE_ACTION_NONE, 0, GOE_PAUSE_EVENT_NONE };

        if(suspendedUntil != 0 && now >= suspendedUntil) {
            suspendedUntil = 0;
            d.event = GOE_PAUSE_EVENT_UNSUSPENDED;
        }

        if(owned && forceState != GOE_FORCE_OFF) {
            owned = false;
            headroomSince = 0;
            d.event = recordOverride(now) ? GOE_PAUSE_EVENT_SUSPENDED : GOE_PAUSE_EVENT_OVERRIDDEN;
        }

        if(owned) {
            if(!pauseAllowed) {
                d.action = GOE_PAUSE_ACTION_RESUME;
                d.force = previous;
            } else if(safeCurrent >= MIN_CURRENT + RESUME_HEADROOM) {
                if(headroomSince == 0) headroomSince = now;
                if(now - headroomSince >= RESUME_DELAY_MS && now - pausedAt >= MIN_PAUSE_MS) {
                    d.action = GOE_PAUSE_ACTION_RESUME;
                    d.force = previous;
                }
            } else {
                headroomSince = 0;
            }
            return d;
        }

        if(pauseAllowed && suspendedUntil == 0 && safeCurrent < MIN_CURRENT && forceState != GOE_FORCE_OFF) {
            d.action = GOE_PAUSE_ACTION_PAUSE;
            d.force = GOE_FORCE_OFF;
            pending = forceState;
        }
        return d;
    }

    // Call after the charger accepted the PAUSE command.
    void confirmPause(uint64_t now) {
        owned = true;
        previous = pending;
        pausedAt = now;
        headroomSince = 0;
    }

    // Call after the charger accepted the RESUME command.
    void confirmResume() {
        owned = false;
        headroomSince = 0;
    }

    // Re-adopt a pause persisted before a reboot.
    void adopt(uint64_t now, uint8_t previousForce) {
        owned = true;
        previous = previousForce;
        pausedAt = now;
        headroomSince = 0;
    }

    bool ownsPause() const { return owned; }
    uint8_t previousForce() const { return previous; }
    bool isSuspended() const { return suspendedUntil != 0; }

private:
    bool recordOverride(uint64_t now) {
        overrides[overrideIndex] = now == 0 ? 1 : now;
        overrideIndex = (overrideIndex + 1) % MAX_OVERRIDES;
        uint8_t recent = 0;
        for(uint8_t i = 0; i < MAX_OVERRIDES; i++) {
            if(overrides[i] != 0 && now - overrides[i] < OVERRIDE_WINDOW_MS) recent++;
        }
        if(recent >= MAX_OVERRIDES) {
            suspendedUntil = now + SUSPEND_MS;
            for(uint8_t i = 0; i < MAX_OVERRIDES; i++) overrides[i] = 0;
            return true;
        }
        return false;
    }

    bool owned = false;
    uint8_t previous = GOE_FORCE_NEUTRAL;
    uint8_t pending = GOE_FORCE_NEUTRAL;
    uint64_t pausedAt = 0;
    uint64_t headroomSince = 0;
    uint64_t suspendedUntil = 0;
    uint64_t overrides[MAX_OVERRIDES] = { 0 };
    uint8_t overrideIndex = 0;
};
