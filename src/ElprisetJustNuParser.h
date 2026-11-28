/**
 * @copyright Utilitech AS 2023-2026
 * License: Fair Source
 *
 * Parses day-ahead prices from elprisetjustnu.se (Swedish areas SE1-SE4).
 * Free, open API without a key, used when the build has no key for the
 * amsleser price hub. Arduino-free so it can be unit tested natively.
 *
 * Response: a JSON array in time order from local midnight, e.g.
 *   [{"SEK_per_kWh":2.2161,"EUR_per_kWh":0.1978,"EXR":11.2,
 *     "time_start":"2026-11-28T00:00:00+01:00", ...}, ...]
 * with 96 quarter-hour points (92/100 on DST change days), or 24 hourly
 * points for older days.
 */
#pragma once

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "PricesContainer.h"

#define ELPRISET_MAX_POINTS 100

// Maps an ENTSO-E bidding zone code to the area name used in the URL.
static inline const char* elprisetAreaName(const char* entsoeArea) {
    if(strcmp(entsoeArea, "10Y1001A1001A44P") == 0) return "SE1";
    if(strcmp(entsoeArea, "10Y1001A1001A45N") == 0) return "SE2";
    if(strcmp(entsoeArea, "10Y1001A1001A46L") == 0) return "SE3";
    if(strcmp(entsoeArea, "10Y1001A1001A47J") == 0) return "SE4";
    return NULL;
}

// Incremental parser: feed the response in chunks of any size, so the
// ~15 KB body never has to sit in one contiguous buffer on the device.
class ElprisetJustNuParser {
public:
    explicit ElprisetJustNuParser(const char* currency) {
        if(strcmp(currency, "SEK") == 0) key = "\"SEK_per_kWh\":";
        else if(strcmp(currency, "EUR") == 0) key = "\"EUR_per_kWh\":";
        else key = NULL;
        strncpy(this->currency, currency, sizeof(this->currency) - 1);
        this->currency[sizeof(this->currency) - 1] = '\0';
        keyLen = key == NULL ? 0 : strlen(key);
    }

    void feed(const char* data, size_t len) {
        if(key == NULL || failed) return;
        for(size_t i = 0; i < len; i++) {
            char c = data[i];
            if(numLen >= 0) {
                if((c >= '0' && c <= '9') || c == '.' || c == '-' || c == '+' || c == 'e' || c == 'E') {
                    if(numLen < (int) sizeof(num) - 1) num[numLen++] = c;
                    continue;
                }
                endNumber();
            }
            if(c == key[matched]) {
                if(++matched == keyLen) {
                    matched = 0;
                    numLen = 0;
                }
            } else {
                matched = c == key[0] ? 1 : 0;
            }
        }
    }

    // Fills `out` (not yet set up) at the requested resolution (15 or 60).
    // Returns the number of points written, or 0 if the response was unusable.
    uint8_t finish(uint8_t resolutionInMinutes, PricesContainer* out) {
        if(numLen >= 0) endNumber();
        if(key == NULL || failed) return 0;

        uint8_t sourceResolution;
        if(count >= 92 && count <= 100 && count % 4 == 0) sourceResolution = 15;
        else if(count >= 23 && count <= 25) sourceResolution = 60;
        else return 0;

        uint8_t points = count;
        uint8_t resolution = sourceResolution;
        if(sourceResolution == 15 && resolutionInMinutes == 60) {
            points = count / 4;
            resolution = 60;
        }

        out->setup(resolution, points, false);
        out->setCurrency(currency);
        for(uint8_t i = 0; i < points; i++) {
            float v = resolution == sourceResolution ? values[i]
                : (values[i * 4] + values[i * 4 + 1] + values[i * 4 + 2] + values[i * 4 + 3]) / 4.0f;
            out->setPrice(i, v, PRICE_DIRECTION_IMPORT);
        }
        return points;
    }

private:
    void endNumber() {
        num[numLen] = '\0';
        char* end;
        float v = strtof(num, &end);
        if(end == num || count == ELPRISET_MAX_POINTS) failed = true;
        else values[count++] = v;
        numLen = -1;
    }

    const char* key;
    size_t keyLen;
    char currency[4];
    size_t matched = 0;
    char num[16];
    int numLen = -1;
    float values[ELPRISET_MAX_POINTS];
    uint8_t count = 0;
    bool failed = false;
};

static inline uint8_t parseElprisetJustNu(const char* json, const char* currency, uint8_t resolutionInMinutes, PricesContainer* out) {
    ElprisetJustNuParser parser(currency);
    parser.feed(json, strlen(json));
    return parser.finish(resolutionInMinutes, out);
}
