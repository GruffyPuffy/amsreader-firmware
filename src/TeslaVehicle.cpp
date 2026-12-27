/**
 * @copyright Utilitech AS 2023-2026
 * License: Fair Source 5
 */
#include "TeslaVehicle.h"

#if defined(ESP32)

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <LittleFS.h>
#include <WiFiClientSecure.h>
#include "AmsStorage.h"
#include "TeslaSchedule.h"
#include "Uptime.h"

static const char TESLA_ROOT_CA[] PROGMEM = R"EOF(
-----BEGIN CERTIFICATE-----
MIIDjjCCAnagAwIBAgIQAzrx5qcRqaC7KGSxHQn65TANBgkqhkiG9w0BAQsFADBh
MQswCQYDVQQGEwJVUzEVMBMGA1UEChMMRGlnaUNlcnQgSW5jMRkwFwYDVQQLExB3
d3cuZGlnaWNlcnQuY29tMSAwHgYDVQQDExdEaWdpQ2VydCBHbG9iYWwgUm9vdCBH
MjAeFw0xMzA4MDExMjAwMDBaFw0zODAxMTUxMjAwMDBaMGExCzAJBgNVBAYTAlVT
MRUwEwYDVQQKEwxEaWdpQ2VydCBJbmMxGTAXBgNVBAsTEHd3dy5kaWdpY2VydC5j
b20xIDAeBgNVBAMTF0RpZ2lDZXJ0IEdsb2JhbCBSb290IEcyMIIBIjANBgkqhkiG
9w0BAQEFAAOCAQ8AMIIBCgKCAQEAuzfNNNx7a8myaJCtSnX/RrohCgiN9RlUyfuI
2/Ou8jqJkTx65qsGGmvPrC3oXgkkRLpimn7Wo6h+4FR1IAWsULecYxpsMNzaHxmx
1x7e/dfgy5SDN67sH0NO3Xss0r0upS/kqbitOtSZpLYl6ZtrAGCSYP9PIUkY92eQ
q2EGnI/yuum06ZIya7XzV+hdG82MHauVBJVJ8zUtluNJbd134/tJS7SsVQepj5Wz
tCO7TG1F8PapspUwtP1MVYwnSlcUfIKdzXOS0xZKBgyMUNGPHgm+F6HmIcr9g+UQ
vIOlCsRnKPZzFBQ9RnbDhxSJITRNrw9FDKZJobq7nMWxM4MphQIDAQABo0IwQDAP
BgNVHRMBAf8EBTADAQH/MA4GA1UdDwEB/wQEAwIBhjAdBgNVHQ4EFgQUTiJUIBiV
5uNu5g/6+rkS7QYXjzkwDQYJKoZIhvcNAQELBQADggEBAGBnKJRvDkhj6zHd6mcY
1Yl9PMWLSn/pvtsrF9+wX3N3KjITOYFnQoQj8kVnNeyIv/iPsGEMNKSuIEyExtv4
NeF22d+mQrvHRAiGfzZ0JFrabA0UWTW98kndth/Jsw1HKj2ZL7tcu7XUIOGZX1NG
Fdtom/DzMNU+MeKNhJ7jitralj41E6Vf8PlwUHBHQRFXGU7Aj64GxJUTFy8bJZ91
8rGOmaFvE7FBcf6IKshPECBV1/MUReXgRPTqh5Uykw7+U0b6LJ3/iyK5S9kJRaTe
pLiaWN0bfVKfjllDiIGknibVb63dDcY3fe0Dkhvld1927jyNxF1WW6LZZm6zNTfl
MrY=
-----END CERTIFICATE-----
)EOF";

static const char* TESLA_AUTH_URL = "https://auth.tesla.com/oauth2/v3/token";
static const char* TESLA_API_URL = "https://owner-api.teslamotors.com/";
static const uint64_t TESLA_POLL_INTERVAL_MS = 15ULL * 60ULL * 1000ULL;
static const uint64_t TESLA_WAKE_POLL_MS = 5ULL * 1000ULL;
static const uint64_t TESLA_WAKE_TIMEOUT_MS = 60ULL * 1000ULL;
static const uint64_t TESLA_BACKOFF_MS = 5ULL * 60ULL * 1000ULL;
static const uint64_t TESLA_SLEEP_CHECK_MS = 10ULL * 60ULL * 1000ULL;
static TeslaVehicle* activeTeslaVehicle = NULL;

static bool replaceTeslaAuthFile() {
    LittleFS.remove(FILE_TESLA_AUTH_BAK);
    bool hadExisting = LittleFS.exists(FILE_TESLA_AUTH);
    if(hadExisting && !LittleFS.rename(FILE_TESLA_AUTH, FILE_TESLA_AUTH_BAK)) return false;
    if(!LittleFS.rename(FILE_TESLA_AUTH_TMP, FILE_TESLA_AUTH)) {
        if(hadExisting) LittleFS.rename(FILE_TESLA_AUTH_BAK, FILE_TESLA_AUTH);
        return false;
    }
    LittleFS.remove(FILE_TESLA_AUTH_BAK);
    return true;
}

static bool readTeslaState(JsonDocument& doc) {
    if(!LittleFS.begin() || !LittleFS.exists(FILE_TESLA_AUTH)) return false;
    File file = LittleFS.open(FILE_TESLA_AUTH, "r");
    if(!file) return false;
    bool ok = deserializeJson(doc, file) == DeserializationError::Ok;
    file.close();
    return ok;
}

static bool writeTeslaState(JsonDocument& doc) {
    if(!LittleFS.begin()) return false;
    File output = LittleFS.open(FILE_TESLA_AUTH_TMP, "w");
    if(!output) return false;
    bool ok = serializeJson(doc, output) > 0;
    output.close();
    if(!ok) {
        LittleFS.remove(FILE_TESLA_AUTH_TMP);
        return false;
    }
    return replaceTeslaAuthFile();
}

TeslaVehicle::TeslaVehicle(Print* debugger) : debugger(debugger) {
    activeTeslaVehicle = this;
    state = load() ? IDLE : UNCONFIGURED;
}

TeslaVehicle::~TeslaVehicle() {
    if(activeTeslaVehicle == this) activeTeslaVehicle = NULL;
}

bool TeslaVehicle::hasCredential() {
    if(!LittleFS.begin() || !LittleFS.exists(FILE_TESLA_AUTH)) return false;
    File file = LittleFS.open(FILE_TESLA_AUTH, "r");
    if(!file) return false;
    JsonDocument doc;
    bool ok = deserializeJson(doc, file) == DeserializationError::Ok
        && doc["refresh"].is<const char*>()
        && strlen(doc["refresh"].as<const char*>()) >= 128;
    file.close();
    return ok;
}

bool TeslaVehicle::storeRefreshToken(const char* token) {
    if(token == NULL) return false;
    size_t length = strlen(token);
    if(length < 128 || length > 4096 || !LittleFS.begin()) return false;

    JsonDocument existing;
    readTeslaState(existing);
    existing["refresh"] = token;
    if(!existing["whPerPct"].is<float>()) existing["whPerPct"] = TESLA_DEFAULT_WH_PER_PCT;
    if(!existing["weight"].is<float>()) existing["weight"] = 0;
    return writeTeslaState(existing) && hasCredential();
}

bool TeslaVehicle::clearCredential() {
    JsonDocument doc;
    if(!readTeslaState(doc)) return !LittleFS.exists(FILE_TESLA_AUTH);
    doc.remove("refresh");
    doc.remove("sessionActive");
    doc.remove("wakeCount");
    return writeTeslaState(doc) && !hasCredential();
}

bool TeslaVehicle::getStoredModel(float& storedWhPerPct, float& storedWeight) {
    JsonDocument doc;
    readTeslaState(doc);
    storedWhPerPct = doc["whPerPct"] | TESLA_DEFAULT_WH_PER_PCT;
    storedWeight = doc["weight"] | 0.0f;
    if(storedWhPerPct < 300 || storedWhPerPct > 2000) storedWhPerPct = TESLA_DEFAULT_WH_PER_PCT;
    if(storedWeight < 0 || storedWeight > 100) storedWeight = 0;
    return true;
}

bool TeslaVehicle::storeModel(float storedWhPerPct, float storedWeight) {
    if(storedWhPerPct < 300 || storedWhPerPct > 2000 || storedWeight < 0 || storedWeight > 100) return false;
    JsonDocument doc;
    readTeslaState(doc);
    doc["whPerPct"] = storedWhPerPct;
    doc["weight"] = storedWeight;
    if(!writeTeslaState(doc)) return false;
    if(activeTeslaVehicle != NULL) {
        activeTeslaVehicle->whPerPct = storedWhPerPct;
        activeTeslaVehicle->learningWeight = storedWeight;
    }
    return true;
}

bool TeslaVehicle::load() {
    if(LittleFS.begin() && !LittleFS.exists(FILE_TESLA_AUTH) && LittleFS.exists(FILE_TESLA_AUTH_BAK)) {
        LittleFS.rename(FILE_TESLA_AUTH_BAK, FILE_TESLA_AUTH);
    }
    if(!LittleFS.begin() || !LittleFS.exists(FILE_TESLA_AUTH)) return false;
    JsonDocument doc;
    if(!readTeslaState(doc)) return false;
    getStoredModel(whPerPct, learningWeight);
    if(!doc["refresh"].is<const char*>()) return false;
    refreshToken = doc["refresh"].as<const char*>();
    sessionActive = doc["sessionActive"] | false;
    wakeCount = doc["wakeCount"] | 0;
    if(wakeCount > 2) wakeCount = 2;
    if(refreshToken.length() < 128 || whPerPct < 300 || whPerPct > 2000) return false;
    return true;
}

bool TeslaVehicle::save() {
    if(refreshToken.length() < 128 || !LittleFS.begin()) return false;
    JsonDocument doc;
    doc["refresh"] = refreshToken;
    doc["whPerPct"] = whPerPct;
    doc["weight"] = learningWeight;
    doc["sessionActive"] = sessionActive;
    doc["wakeCount"] = wakeCount;
    return writeTeslaState(doc) && hasCredential();
}

String TeslaVehicle::formEncode(const String& value) {
    static const char hex[] = "0123456789ABCDEF";
    String encoded;
    encoded.reserve(value.length() * 3);
    for(size_t i = 0; i < value.length(); i++) {
        uint8_t c = value[i];
        if((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            encoded += (char) c;
        } else {
            encoded += '%';
            encoded += hex[c >> 4];
            encoded += hex[c & 0x0F];
        }
    }
    return encoded;
}

int TeslaVehicle::request(const char* method, const String& url, const String& body, const char* contentType, String& response) {
    WiFiClientSecure client;
    client.setCACert(TESLA_ROOT_CA);
    HTTPClient http;
    http.setReuse(false);
    http.setConnectTimeout(5000);
    http.setTimeout(8000);
    if(!http.begin(client, url)) return -1;
    http.addHeader(F("Accept"), F("application/json"));
    http.addHeader(F("X-Tesla-User-Agent"), F("TeslaApp/4.10.0"));
    http.addHeader(F("User-Agent"), F("amsreader/tesla"));
    if(contentType != NULL) http.addHeader(F("Content-Type"), contentType);
    if(accessToken.length() > 0 && !url.startsWith(F("https://auth.tesla.com/"))) {
        http.addHeader(F("Authorization"), String(F("Bearer ")) + accessToken);
    }

    int status = strcmp(method, "POST") == 0 ? http.POST(body) : http.GET();
    if(status > 0) response = http.getString();
    http.end();
    return status;
}

bool TeslaVehicle::refreshAccessToken() {
    String body = F("grant_type=refresh_token&client_id=ownerapi&scope=openid%20email%20offline_access&refresh_token=");
    body += formEncode(refreshToken);
    String response;
    int status = request("POST", TESLA_AUTH_URL, body, "application/x-www-form-urlencoded", response);
    if(status != HTTP_CODE_OK) {
        lastError = status;
        return false;
    }

    JsonDocument doc;
    if(deserializeJson(doc, response) || !doc["access_token"].is<const char*>()) {
        lastError = -100;
        return false;
    }
    accessToken = doc["access_token"].as<const char*>();
    if(doc["refresh_token"].is<const char*>()) refreshToken = doc["refresh_token"].as<const char*>();
    accessExpiresAt = time(nullptr) + (doc["expires_in"] | 28800);
    if(!save()) {
        accessToken = "";
        lastError = -101;
        return false;
    }
    lastError = 0;
    return true;
}

bool TeslaVehicle::listProducts() {
    String response;
    int status = request("GET", String(TESLA_API_URL) + F("api/1/products"), "", NULL, response);
    if(status == HTTP_CODE_UNAUTHORIZED) {
        state = REFRESH_TOKEN;
        lastError = status;
        return false;
    }
    if(status != HTTP_CODE_OK) {
        lastError = status;
        return false;
    }

    JsonDocument doc;
    if(deserializeJson(doc, response) || !doc["response"].is<JsonArray>()) {
        lastError = -100;
        return false;
    }
    for(JsonObject product : doc["response"].as<JsonArray>()) {
        if(!product["vehicle_id"].isNull()) {
            vehicleId = product["id_s"].as<String>();
            if(vehicleId.length() == 0 && !product["id"].isNull()) vehicleId = product["id"].as<String>();
            online = product["state"].as<String>() == F("online");
            lastError = vehicleId.length() > 0 ? 0 : -102;
            return vehicleId.length() > 0;
        }
    }
    lastError = -103;
    return false;
}

bool TeslaVehicle::wakeVehicle() {
    String response;
    int status = request("POST", String(TESLA_API_URL) + F("api/1/vehicles/") + vehicleId + F("/wake_up"), "{}", "application/json", response);
    lastError = status == HTTP_CODE_OK ? 0 : status;
    return status == HTTP_CODE_OK;
}

bool TeslaVehicle::readVehicleSummary() {
    String response;
    int status = request("GET", String(TESLA_API_URL) + F("api/1/vehicles/") + vehicleId, "", NULL, response);
    if(status != HTTP_CODE_OK) {
        lastError = status;
        return false;
    }
    JsonDocument doc;
    if(deserializeJson(doc, response)) {
        lastError = -100;
        return false;
    }
    online = doc["response"]["state"].as<String>() == F("online");
    lastError = 0;
    return true;
}

void TeslaVehicle::observe(float soc, float limit, float sessionWh, const char* chargingState) {
    if(previousSoc >= 0) {
        TeslaWhPerPctLearning learned = teslaLearnWhPerPct(
            previousSoc, soc, previousSessionWh, sessionWh, whPerPct, learningWeight
        );
        if(learned.accepted) {
            whPerPct = learned.whPerPct;
            learningWeight = learned.weight;
            save();
            previousSoc = soc;
            previousSessionWh = sessionWh;
        } else if(soc < previousSoc || sessionWh < previousSessionWh || soc - previousSoc >= 3) {
            // Restart after a counter reset, SoC correction, or rejected
            // outlier; otherwise retain the baseline until 3% accumulates.
            previousSoc = soc;
            previousSessionWh = sessionWh;
        }
    } else {
        previousSoc = soc;
        previousSessionWh = sessionWh;
    }
    observedSoc = soc;
    observedSessionWh = sessionWh;
    targetSoc = limit;
    lastSocTime = time(nullptr);
    complete = strcmp(chargingState, "Complete") == 0 || soc >= limit;
}

bool TeslaVehicle::readChargeState(float sessionWh) {
    String response;
    int status = request("GET", String(TESLA_API_URL) + F("api/1/vehicles/") + vehicleId + F("/vehicle_data?endpoints=charge_state"), "", NULL, response);
    if(status != HTTP_CODE_OK) {
        online = false;
        lastError = status;
        return false;
    }

    JsonDocument filter;
    filter["response"]["charge_state"]["battery_level"] = true;
    filter["response"]["charge_state"]["charge_limit_soc"] = true;
    filter["response"]["charge_state"]["charging_state"] = true;
    JsonDocument doc;
    if(deserializeJson(doc, response, DeserializationOption::Filter(filter))) {
        lastError = -100;
        return false;
    }
    JsonObject charge = doc["response"]["charge_state"];
    if(charge["battery_level"].isNull() || charge["charge_limit_soc"].isNull()) {
        lastError = -104;
        return false;
    }
    String chargingState = charge["charging_state"] | "";
    observe(charge["battery_level"], charge["charge_limit_soc"], sessionWh, chargingState.c_str());
    online = true;
    lastError = 0;
    return true;
}

void TeslaVehicle::beginSession(float sessionWh) {
    connected = true;
    charging = false;
    online = false;
    vehicleId = "";
    observedSoc = targetSoc = previousSoc = -1;
    observedSessionWh = previousSessionWh = sessionWh;
    lastSessionWh = sessionWh;
    lastSocTime = 0;
    complete = false;
    if(!sessionActive) wakeCount = 0;
    sessionActive = true;
    save();
    verificationRequested = false;
    allowWake = true;
    nextAction = 0;
    state = refreshToken.length() >= 128 ? REFRESH_TOKEN : UNCONFIGURED;
}

void TeslaVehicle::finishRequest(bool success, State next) {
    if(success) {
        state = next;
        nextAction = 0;
    } else {
        state = BACKOFF;
        nextAction = millis64() + TESLA_BACKOFF_MS;
    }
}

void TeslaVehicle::loop(bool isConnected, bool isCharging, float sessionWh) {
    uint64_t now = millis64();
    if(isConnected && !connected) beginSession(sessionWh);
    if(!isConnected) {
        if(connected && sessionActive) {
            sessionActive = false;
            wakeCount = 0;
            save();
        }
        connected = false;
        charging = false;
        state = refreshToken.length() >= 128 ? IDLE : UNCONFIGURED;
        return;
    }
    charging = isCharging;
    if(time(nullptr) < 1600000000) return;

    if(sessionWh + 100 < lastSessionWh) {
        observedSessionWh = previousSessionWh = sessionWh;
    }
    lastSessionWh = sessionWh;
    if(now < nextAction) return;

    switch(state) {
        case REFRESH_TOKEN:
            finishRequest(refreshAccessToken(), LIST_PRODUCTS);
            break;
        case LIST_PRODUCTS:
            if(listProducts()) {
                if(online) state = READ_CHARGE_STATE;
                else if(allowWake && wakeCount < 2) state = WAKE_VEHICLE;
                else {
                    state = READY;
                    verificationRequested = false;
                    allowWake = false;
                    nextOnlinePoll = now + TESLA_POLL_INTERVAL_MS;
                }
            } else if(state != REFRESH_TOKEN) {
                state = BACKOFF;
                nextAction = now + TESLA_BACKOFF_MS;
            }
            break;
        case WAKE_VEHICLE:
            wakeCount++;
            save();
            if(wakeVehicle()) {
                wakeStarted = now;
                nextAction = now + TESLA_WAKE_POLL_MS;
                state = WAIT_FOR_WAKE;
            } else {
                state = BACKOFF;
                nextAction = now + TESLA_BACKOFF_MS;
            }
            break;
        case WAIT_FOR_WAKE:
            if(readVehicleSummary() && online) {
                state = READ_CHARGE_STATE;
                nextAction = 0;
            } else if(now - wakeStarted >= TESLA_WAKE_TIMEOUT_MS) {
                state = READY;
                verificationRequested = false;
                allowWake = false;
                nextOnlinePoll = now + TESLA_POLL_INTERVAL_MS;
            } else {
                nextAction = now + TESLA_WAKE_POLL_MS;
            }
            break;
        case READ_CHARGE_STATE:
            readChargeState(sessionWh);
            state = READY;
            verificationRequested = false;
            allowWake = false;
            nextOnlinePoll = now + TESLA_POLL_INTERVAL_MS;
            break;
        case READY:
            if(verificationRequested) {
                allowWake = true;
                state = LIST_PRODUCTS;
            } else if((charging || online) && now >= nextOnlinePoll) {
                allowWake = false;
                state = READ_CHARGE_STATE;
            } else if(accessExpiresAt != 0 && time(nullptr) >= accessExpiresAt - 300) {
                allowWake = false;
                state = REFRESH_TOKEN;
            } else if(!online && vehicleId.length() > 0 && now >= nextSleepCheck) {
                // The summary does not wake the car. It is awake briefly after
                // the owner changes the charge limit in the app, so this is how
                // a new limit is seen while the schedule holds charging off.
                nextSleepCheck = now + TESLA_SLEEP_CHECK_MS;
                if(readVehicleSummary() && online) {
                    allowWake = false;
                    state = READ_CHARGE_STATE;
                }
            }
            break;
        case BACKOFF:
            // A request that failed before the vehicle was listed (e.g. the
            // first one after boot) must list it again; READY alone only
            // polls a car it has already seen online.
            if(accessToken.length() == 0) state = REFRESH_TOKEN;
            else if(vehicleId.length() == 0) state = LIST_PRODUCTS;
            else state = READY;
            break;
        default:
            break;
    }
}

void TeslaVehicle::requestVerification() {
    if(connected && wakeCount < 2) verificationRequested = true;
}

// Wakes the car only while the session's wake budget lasts (LIST_PRODUCTS).
void TeslaVehicle::requestRead() {
    if(connected) verificationRequested = true;
}

bool TeslaVehicle::needsVerification(time_t now, time_t readyBy) const {
    if(!hasEstimate() || complete || wakeCount >= 2 || verificationRequested || readyBy == 0) return false;
    if(now < readyBy - 90 * 60) return false;
    if(lastSocTime != 0 && now - lastSocTime < 30 * 60) return false;
    return true;
}

float TeslaVehicle::getEstimatedSoc(float sessionWh) const {
    return teslaEstimateSoc(observedSoc, observedSessionWh, sessionWh, whPerPct);
}

float TeslaVehicle::getRemainingWh(float sessionWh) const {
    return teslaRemainingWh(observedSoc, targetSoc, observedSessionWh, sessionWh, whPerPct);
}

#endif
