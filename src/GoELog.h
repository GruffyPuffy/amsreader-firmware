/**
 * @copyright Utilitech AS 2023-2026
 * License: Fair Source 5
 *
 * Event log for the go-e integration. Keeps the latest events in RAM for the
 * dashboard and appends every event (plus periodic snapshots) as CSV to
 * LittleFS so a few days of history can be downloaded for debugging.
 */
#pragma once

#include <Arduino.h>

#define GOE_EV_START          1  // a=mode
#define GOE_EV_FORCE          2  // external frc change: a=old, b=new
#define GOE_EV_AMP            3  // external amp change: a=old, b=new
#define GOE_EV_CAR            4  // car state: a=old, b=new
#define GOE_EV_PAUSE          5  // we paused: a=safe current, b=previous frc
#define GOE_EV_RESUME         6  // we resumed: a=safe current, b=restored frc
#define GOE_EV_OVERRIDE       7  // our pause was overridden: a=new frc
#define GOE_EV_SUSPEND        8  // pausing suspended after repeated overrides
#define GOE_EV_UNSUSPEND      9
#define GOE_EV_BELOW_MIN     10  // a=safe current
#define GOE_EV_RECOVERED     11  // a=safe current
#define GOE_EV_CHARGER_LOST  12  // a=error
#define GOE_EV_CHARGER_OK    13
#define GOE_EV_METER_BAD     14  // a=error
#define GOE_EV_CHARGER_ERROR 15  // a=go-e err code
#define GOE_EV_RELEASE       16  // integration disabled, pause handed back: a=restored frc
#define GOE_EV_WRITE_FAILED  17  // a=error, b=frc requested (-1 = limit only)
#define GOE_EV_CAR_DONE      18  // car stopped drawing although allowed (target SoC, car schedule): a=session Wh/100
#define GOE_EV_REASON        19  // go-e modelStatus changed: a=old, b=new
#define GOE_EV_OVER_MAX      20  // charger setting/effective current above our max: a=amp, b=effective
#define GOE_EV_SCHED_ON      21  // schedule started charging: a=price in 1/100, b=safe current
#define GOE_EV_SCHED_OFF     22  // schedule stopped charging: a=GOE_OFF_* reason, b=safe current
#define GOE_EV_MANUAL        23  // start/stop changed by someone else in schedule mode: a=frc
#define GOE_EV_PLAN          24  // new plan: a=current*256+slots, b=energy to deliver in 1/10 kWh
#define GOE_EV_OVERDUE       25  // ready-by passed before done, charging now: a=energy left in 1/10 kWh

#define GOE_OFF_NOT_PLANNED 1
#define GOE_OFF_FUSE        2
#define GOE_OFF_DONE        3
#define GOE_OFF_NO_CAR      4

struct GoEEvent {
    uint32_t time;   // epoch seconds, 0 if clock not set
    uint32_t uptime; // seconds since boot
    uint8_t code;
    int16_t a;
    int16_t b;
};

class GoELog {
public:
    static const uint8_t RAM_EVENTS = 16;
    static const size_t MAX_FILE_SIZE = 40 * 1024;
    static const size_t MIN_FREE_BYTES = 32 * 1024;

    void add(uint8_t code, int16_t a = 0, int16_t b = 0);
    void snapshot(const char* info);

    uint8_t count() const { return size; }
    // 0 = newest
    const GoEEvent& get(uint8_t i) const { return events[(head + RAM_EVENTS - 1 - i) % RAM_EVENTS]; }

    static const char* name(uint8_t code);
    static void clearFiles();

private:
    void append(uint32_t time, uint32_t uptime, const char* kind, const char* info);

    GoEEvent events[RAM_EVENTS] = {};
    uint8_t head = 0;
    uint8_t size = 0;
};
