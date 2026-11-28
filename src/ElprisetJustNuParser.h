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

// Fills `out` (not yet set up) with import prices in SEK or EUR per kWh at
// the requested resolution (15 or 60). Returns the number of points written,
// or 0 if the response could not be used.
static inline uint8_t parseElprisetJustNu(const char* json, const char* currency, uint8_t resolutionInMinutes, PricesContainer* out) {
    const char* key;
    if(strcmp(currency, "SEK") == 0) key = "\"SEK_per_kWh\":";
    else if(strcmp(currency, "EUR") == 0) key = "\"EUR_per_kWh\":";
    else return 0;

    float values[ELPRISET_MAX_POINTS];
    uint8_t count = 0;
    size_t keyLen = strlen(key);
    for(const char* p = strstr(json, key); p != NULL; p = strstr(p, key)) {
        if(count == ELPRISET_MAX_POINTS) return 0;
        p += keyLen;
        char* end;
        float v = strtof(p, &end);
        if(end == p) return 0;
        values[count++] = v;
        p = end;
    }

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
    out->setCurrency((char*) currency);
    for(uint8_t i = 0; i < points; i++) {
        float v;
        if(resolution == sourceResolution) {
            v = values[i];
        } else {
            v = (values[i * 4] + values[i * 4 + 1] + values[i * 4 + 2] + values[i * 4 + 3]) / 4.0f;
        }
        out->setPrice(i, v, PRICE_DIRECTION_IMPORT);
    }
    return points;
}
