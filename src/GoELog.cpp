/**
 * @copyright Utilitech AS 2023-2026
 * License: Fair Source 5
 */
#include "GoELog.h"
#include "LittleFS.h"
#include "AmsStorage.h"
#include "Uptime.h"
#include <time.h>

static const char* const EVENT_NAMES[] = {
    "unknown", "start", "force", "amp", "car", "pause", "resume", "override",
    "suspend", "unsuspend", "below_min", "recovered", "charger_lost",
    "charger_ok", "meter_bad", "charger_error", "release", "write_failed", "car_done", "reason", "over_max", "sched_on", "sched_off", "manual", "plan", "overdue"
};

const char* GoELog::name(uint8_t code) {
    if(code >= sizeof(EVENT_NAMES) / sizeof(EVENT_NAMES[0])) return EVENT_NAMES[0];
    return EVENT_NAMES[code];
}

static uint32_t clockNow() {
    time_t now = time(nullptr);
    return now > 1600000000 ? (uint32_t) now : 0;
}

static size_t fsFreeBytes() {
#if defined(ESP32)
    size_t total = LittleFS.totalBytes();
    size_t used = LittleFS.usedBytes();
#else
    FSInfo info;
    if(!LittleFS.info(info)) return 0;
    size_t total = info.totalBytes;
    size_t used = info.usedBytes;
#endif
    return used < total ? total - used : 0;
}

void GoELog::add(uint8_t code, int16_t a, int16_t b) {
    GoEEvent& e = events[head];
    e.time = clockNow();
    e.uptime = (uint32_t) (millis64() / 1000);
    e.code = code;
    e.a = a;
    e.b = b;
    head = (head + 1) % RAM_EVENTS;
    if(size < RAM_EVENTS) size++;

    char info[40];
    switch(code) {
        case GOE_EV_FORCE:
        case GOE_EV_AMP:
        case GOE_EV_CAR:
        case GOE_EV_REASON:
            snprintf_P(info, sizeof(info), PSTR("%d->%d"), a, b);
            break;
        case GOE_EV_PAUSE:
            snprintf_P(info, sizeof(info), PSTR("safe=%dA prev_frc=%d"), a, b);
            break;
        case GOE_EV_RESUME:
            snprintf_P(info, sizeof(info), PSTR("safe=%dA frc=%d"), a, b);
            break;
        case GOE_EV_BELOW_MIN:
        case GOE_EV_RECOVERED:
            snprintf_P(info, sizeof(info), PSTR("safe=%dA"), a);
            break;
        case GOE_EV_OVERRIDE:
        case GOE_EV_RELEASE:
            snprintf_P(info, sizeof(info), PSTR("frc=%d"), a);
            break;
        case GOE_EV_SCHED_ON:
            snprintf_P(info, sizeof(info), PSTR("price=%.2f safe=%dA"), a / 100.0f, b);
            break;
        case GOE_EV_SCHED_OFF:
            snprintf_P(info, sizeof(info), PSTR("reason=%s safe=%dA"),
                a == GOE_OFF_NOT_PLANNED ? "not_planned" : a == GOE_OFF_FUSE ? "fuse" : a == GOE_OFF_DONE ? "done" : "no_car", b);
            break;
        case GOE_EV_MANUAL:
            snprintf_P(info, sizeof(info), PSTR("frc=%d"), a);
            break;
        case GOE_EV_PLAN:
            snprintf_P(info, sizeof(info), PSTR("slots=%d at=%dA need=%.1fkWh"), a & 0xFF, a >> 8, b / 10.0f);
            break;
        case GOE_EV_OVERDUE:
            snprintf_P(info, sizeof(info), PSTR("left=%.1fkWh"), a / 10.0f);
            break;
        case GOE_EV_OVER_MAX:
            snprintf_P(info, sizeof(info), PSTR("amp=%dA effective=%dA"), a, b);
            break;
        case GOE_EV_CAR_DONE:
            snprintf_P(info, sizeof(info), PSTR("session=%.1fkWh"), a / 10.0f);
            break;
        case GOE_EV_START:
            snprintf_P(info, sizeof(info), PSTR("mode=%d"), a);
            break;
        case GOE_EV_WRITE_FAILED:
            snprintf_P(info, sizeof(info), PSTR("err=%d frc=%d"), a, b);
            break;
        case GOE_EV_CHARGER_LOST:
        case GOE_EV_METER_BAD:
        case GOE_EV_CHARGER_ERROR:
            snprintf_P(info, sizeof(info), PSTR("err=%d"), a);
            break;
        default:
            info[0] = '\0';
    }
    append(e.time, e.uptime, name(code), info);
}

void GoELog::snapshot(const char* info) {
    append(clockNow(), (uint32_t) (millis64() / 1000), "snapshot", info);
}

void GoELog::append(uint32_t time, uint32_t uptime, const char* kind, const char* info) {
    if(!LittleFS.begin()) return;

    if(LittleFS.exists(FILE_GOE_LOG)) {
        File current = LittleFS.open(FILE_GOE_LOG, "r");
        size_t fileSize = current ? current.size() : 0;
        if(current) current.close();
        if(fileSize > MAX_FILE_SIZE) {
            if(LittleFS.exists(FILE_GOE_LOG_OLD)) LittleFS.remove(FILE_GOE_LOG_OLD);
            // A failed rename would otherwise let the file grow without bound.
            if(!LittleFS.rename(FILE_GOE_LOG, FILE_GOE_LOG_OLD)) LittleFS.remove(FILE_GOE_LOG);
        }
    }

    // The log is the only file that grows, so it must never take the space
    // the plot, accounting and price files need when they are rewritten.
    // Give up the older half first, then stop logging.
    if(fsFreeBytes() < MIN_FREE_BYTES) {
        if(LittleFS.exists(FILE_GOE_LOG_OLD)) LittleFS.remove(FILE_GOE_LOG_OLD);
        if(fsFreeBytes() < MIN_FREE_BYTES) return;
    }

    char stamp[24] = "";
    if(time != 0) {
        time_t t = time;
        struct tm tm;
        gmtime_r(&t, &tm);
        strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%SZ", &tm);
    }

    bool isNew = !LittleFS.exists(FILE_GOE_LOG);
    File file = LittleFS.open(FILE_GOE_LOG, "a");
    if(!file) return;
    if(isNew) file.print(F("time_utc,uptime_s,event,details\n"));
    file.printf("%s,%lu,%s,%s\n", stamp, (unsigned long) uptime, kind, info);
    file.close();
}

void GoELog::clearFiles() {
    if(!LittleFS.begin()) return;
    if(LittleFS.exists(FILE_GOE_LOG)) LittleFS.remove(FILE_GOE_LOG);
    if(LittleFS.exists(FILE_GOE_LOG_OLD)) LittleFS.remove(FILE_GOE_LOG_OLD);
}
