/**
 * @copyright Utilitech AS 2023-2026
 * License: Fair Source
 * 
 */
#include "AmsJsonGenerator.h"
#include "hexutils.h"
#include "AmsStorage.h"
#include "LittleFS.h"
#include "FirmwareVersion.h"
#include "AmsData.h"
#include "PriceService.h"
#include "NtpStatus.h"
#include "Uptime.h"
#include "mqtt/AmsMqttHandler.h"
#if defined(AMS_CLOUD)
#include "cloud/CloudConnector.h"
#endif
#if defined(ZMART_CHARGE)
#include "cloud/ZmartChargeCloudConnector.h"
#endif
#if defined(GOE_CHARGER)
#include "GoECharger.h"
#if defined(ESP32)
#include "TeslaSchedule.h"
#include "TeslaVehicle.h"
#endif
#endif

// SNTP resyncs roughly hourly; flag the NTP service as degraded if no sync has
// landed in this long, allowing a couple of missed cycles before warning.
#define NTP_STALE_AFTER_SECONDS 10800

uint8_t AmsJsonGenerator::hanState(AmsData* meterState) {
    if(meterState == NULL) return 2;
    uint64_t millis = millis64();
    if(meterState->getLastError() != 0) return 3;
    // State 0 means disabled, which the HAN port never is. Waiting for the first
    // frame after boot is the connecting state.
    if(meterState->getLastUpdateMillis() == 0 && millis < 30000) return 2;
    if(millis - meterState->getLastUpdateMillis() < 15000) return 1;
    if(millis - meterState->getLastUpdateMillis() < 30000) return 2;
    return 3;
}

uint8_t AmsJsonGenerator::mqttHandlerState(AmsMqttHandler* h) {
    if(h == NULL) return 2;
    if(h->connected()) return 1;
    return h->lastError() == 0 ? 2 : 3;
}

// Formats one entry of the services array. Kept in one place so the web payload
// and the MQTT payload (#1128) cannot drift apart.
static void appendServiceEntry(String& out, const char* key, uint8_t state, int16_t err, const char* detail, const char* name) {
    char entry[320];
    snprintf_P(entry, sizeof(entry), PSTR("{\"k\":\"%s\",\"s\":%d,\"e\":%d%s%s%s,\"d\":\"%s\"}"),
        key, state, err,
        name != NULL ? ",\"n\":\"" : "", name != NULL ? name : "", name != NULL ? "\"" : "",
        detail == NULL ? "" : detail);
    if(!out.isEmpty()) out += ",";
    out += entry;
}

String AmsJsonGenerator::generateServicesJson(const ServiceStatusContext& ctx) {
    String out = "";
    if(ctx.config == NULL) return out;

    {
        String meterModel = ctx.meterState == NULL ? String("") : String(ctx.meterState->getMeterModel());
        if(!meterModel.isEmpty())
            meterModel.replace(F("\\"), F("\\\\"));
        appendServiceEntry(out, "han", hanState(ctx.meterState),
            ctx.meterState == NULL ? 0 : ctx.meterState->getLastError(), meterModel.c_str(), NULL);
    }

    MqttConfig mqttConfig;
    bool haveMqttConfig = ctx.config->getMqttConfig(mqttConfig);
    if(haveMqttConfig && strlen(mqttConfig.host) > 0) {
        uint8_t s;
        int16_t err = 0;
        if(!ctx.mqttEnabled) {
            s = 0;
        } else {
            s = mqttHandlerState(ctx.mqttHandler);
            if(ctx.mqttHandler != NULL) err = (int16_t) ctx.mqttHandler->lastError();
        }
        appendServiceEntry(out, "mqtt", s, err, mqttConfig.host, NULL);
    }

    #if defined(CUSTOM_MQTT_HOST)
    {
        uint8_t s = mqttHandlerState(ctx.customMqttHandler);
        int16_t err = ctx.customMqttHandler == NULL ? 0 : (int16_t) ctx.customMqttHandler->lastError();
        #if defined(CUSTOM_MQTT_NAME)
        appendServiceEntry(out, "mqtt_c", s, err, CUSTOM_MQTT_HOST, CUSTOM_MQTT_NAME);
        #else
        appendServiceEntry(out, "mqtt_c", s, err, CUSTOM_MQTT_HOST, NULL);
        #endif
    }
    #endif

    #if defined(ESP32) && defined(ENERGY_SPEEDOMETER_PASS)
    {
        SystemConfig sys;
        ctx.config->getSystemConfig(sys);
        if(sys.energyspeedometer == 7) {
            uint8_t s = mqttHandlerState(ctx.energySpeedometer);
            int16_t err = ctx.energySpeedometer == NULL ? 0 : (int16_t) ctx.energySpeedometer->lastError();
            appendServiceEntry(out, "mqtt_es", s, err, "", NULL);
        }
    }
    #endif

    PriceServiceConfig priceCfg;
    if(ctx.config->getPriceServiceConfig(priceCfg) && priceCfg.enabled && strlen(priceCfg.area) > 0) {
        uint8_t s;
        int16_t err = ctx.ps == NULL ? 0 : ctx.ps->getLastError();
        if(ctx.ps == NULL) {
            s = 2;
        } else if(err != 0) {
            s = 3;
        } else if(ctx.ps->hasPrice()) {
            s = 1;
        } else {
            s = 2;
        }
        appendServiceEntry(out, "price", s, err, priceCfg.area, NULL);
    }

    {
        NtpConfig ntp;
        if(ctx.config->getNtpConfig(ntp) && ntp.enable) {
            const char* server = strlen(ntp.server) > 0 ? ntp.server : "pool.ntp.org";
            // A set-but-stale clock (NTP stopped resyncing) silently corrupts
            // day-boundary accounting, so flag staleness rather than only
            // reporting whether the clock was ever set.
            uint64_t lastSync = ntpLastSyncMillis();
            uint8_t s;
            if(lastSync == 0) {
                s = 2; // No SNTP sync since boot yet
            } else {
                uint32_t ageSec = (uint32_t) ((millis64() - lastSync) / 1000);
                s = ageSec > NTP_STALE_AFTER_SECONDS ? 2 : 1;
            }
            appendServiceEntry(out, "ntp", s, 0, server, NULL);
        }
    }

    #if defined(AMS_CLOUD)
    {
        CloudConfig cc;
        if(ctx.config->getCloudConfig(cc) && cc.enabled) {
            uint8_t s;
            int16_t err = ctx.cloud == NULL ? 0 : ctx.cloud->getLastError();
            if(ctx.cloud == NULL || !ctx.cloud->isInitialized()) {
                s = 2;
            } else {
                unsigned long since = millis() - ctx.cloud->getLastUpdate();
                uint32_t maxAge = ((uint32_t) cc.interval) * 3000;
                s = (ctx.cloud->getLastUpdate() > 0 && since > maxAge) ? 3 : 1;
            }
            appendServiceEntry(out, "cloud", s, err, cc.hostname, NULL);
        }
    }
    #endif

    #if defined(ZMART_CHARGE)
    {
        ZmartChargeConfig zc;
        if(ctx.config->getZmartChargeConfig(zc) && zc.enabled) {
            uint8_t s;
            int16_t err = ctx.zcloud == NULL ? 0 : ctx.zcloud->getLastError();
            if(ctx.zcloud == NULL || ctx.zcloud->getLastUpdate() == 0) {
                s = 2;
            } else {
                s = ctx.zcloud->isLastFailed() ? 3 : 1;
            }
            appendServiceEntry(out, "zc", s, err, zc.baseUrl, NULL);
        }
    }
    #endif

    #if defined(GOE_CHARGER)
    {
        GoEChargerConfig goe;
        if(ctx.config->getGoEChargerConfig(goe) && goe.enabled) {
            uint8_t s = ctx.goeCharger == NULL ? 2 : ctx.goeCharger->getState();
            int16_t err = ctx.goeCharger == NULL ? 0 : ctx.goeCharger->getLastError();
            appendServiceEntry(out, "goe", s, err, goe.host, "go-eCharger");
        }
    }
    #endif

    return out;
}

#if defined(GOE_CHARGER)
size_t AmsJsonGenerator::generateGoEChargerJson(GoECharger* charger, char* buf, size_t size) {
    if(charger == NULL) return snprintf_P(buf, size, PSTR("null"));
    int pos = snprintf_P(buf, size, PSTR("{\"mode\":%u,\"l\":%u,\"safe\":%u,\"av\":[%.1f,%.1f,%.1f],\"mf\":%u,\"hm\":%u,\"cf\":%u,\"a\":%u,\"amp\":%u,\"ama\":%u,\"c\":[%.1f,%.1f,%.1f],\"u\":[%.0f,%.0f,%.0f],\"pw\":%.0f,\"frc\":%u,\"fu\":%s,\"op\":%s,\"su\":%s,\"b\":%s,\"car\":%u,\"ms\":%u,\"done\":%s,\"mx\":%u,\"om\":%s,\"ce\":%u,\"alw\":%s,\"cl\":%u,\"cus\":%u,\"wh\":%.1f,\"pnp\":%u,\"psm\":%u,\"tmp\":%.1f,\"pe\":%s,\"pa\":%s,\"pt\":%u,\"pl\":%u,\"fl\":%u,\"hl\":%.3f,\"pp\":%u,\"bc\":%u,\"err\":%d,"),
        charger->getMode(),
        charger->getCurrentLimit(),
        charger->getSafeCurrent(),
        charger->getAvailable(0), charger->getAvailable(1), charger->getAvailable(2),
        charger->getEffectiveFuse(),
        charger->getMainFuse(),
        charger->getCircuitFuse(),
        charger->getAllowedCurrent(),
        charger->getRequestedCurrent(),
        charger->getAbsoluteMaxCurrent(),
        charger->getChargerCurrent(0), charger->getChargerCurrent(1), charger->getChargerCurrent(2),
        charger->getChargerVoltage(0), charger->getChargerVoltage(1), charger->getChargerVoltage(2),
        charger->getChargerPower(),
        charger->getForceState(),
        charger->isForceSetByUs() ? "true" : "false",
        charger->ownsPause() ? "true" : "false",
        charger->isPauseSuspended() ? "true" : "false",
        charger->isBelowMinimum() ? "true" : "false",
        charger->getCarState(),
        charger->getModelStatus(),
        charger->isCarDone() ? "true" : "false",
        charger->getMaxCurrent(),
        charger->isOverMax() ? "true" : "false",
        charger->getChargerError(),
        charger->isChargeAllowed() ? "true" : "false",
        charger->getCableLimit(),
        charger->getCableLockState(),
        charger->getSessionEnergy(),
        charger->getPhaseCount(),
        charger->getPhaseSwitchMode(),
        charger->getTemperature(),
        charger->isPeakLimitEnabled() ? "true" : "false",
        charger->isPeakDataAvailable() ? "true" : "false",
        charger->getConfiguredPeakLimit(),
        charger->getPeakCurrentLimit(),
        charger->getFuseCurrentLimit(),
        charger->getHourImport(),
        charger->getProjectedHourPower(),
        charger->getBindingConstraint(),
        charger->getLastError());
    if(charger->getMode() == GOE_MODE_SCHEDULE && pos > 0 && (size_t) pos < size) {
        pos += snprintf_P(buf + pos, size - pos, PSTR("\"sch\":{\"now\":%s,\"blk\":%s,\"ov\":%s,\"done\":%s,\"dl\":%lu,\"rb\":%lu,\"rec\":%s,\"need\":%.0f,\"cnt\":%u,\"cur\":%u,\"od\":%s,\"wpa\":%.0f,\"res\":%u,\"st\":%lu,\"runs\":["),
            charger->isScheduledNow() ? "true" : "false",
            charger->isFuseBlocked() ? "true" : "false",
            charger->isManualOverride() ? "true" : "false",
            charger->isCarDone() ? "true" : "false",
            (unsigned long) charger->getDeadline(),
            (unsigned long) charger->getSessionDeadline(),
            charger->isRecoveryPlan() ? "true" : "false",
            charger->getRemainingWh(),
            charger->getPlannedCount(),
            charger->getPlannedCurrent(),
            charger->isOverdue() ? "true" : "false",
            charger->getWattsPerAmp(),
            charger->getSlotMinutes(),
            (unsigned long) charger->getPlanStart());
        uint8_t runs = 0;
        uint16_t slots = charger->getPlanSlots();
        for(uint16_t i = 0; i < slots && runs < 24 && (size_t) pos < size; i++) {
            if(!charger->isPlanned(i) || (i > 0 && charger->isPlanned(i - 1))) continue;
            uint16_t len = 1;
            while(i + len < slots && charger->isPlanned(i + len)) len++;
            pos += snprintf_P(buf + pos, size - pos, PSTR("%s[%u,%u]"), runs == 0 ? "" : ",", i, len);
            runs++;
        }
        if((size_t) pos < size) pos += snprintf_P(buf + pos, size - pos, PSTR("]},"));
    }
    if(pos > 0 && (size_t) pos < size) {
        pos += snprintf_P(buf + pos, size - pos, PSTR("\"ts\":{\"cfg\":%s,\"st\":%u,\"err\":%d,\"on\":%s,\"soc\":%.1f,\"est\":%.1f,\"lim\":%.1f,\"at\":%lu,\"wpp\":%.1f,\"cf\":%.1f,\"wk\":%u},"),
            #if defined(ESP32)
            TeslaVehicle::hasCredential() ? "true" : "false",
            #else
            "false",
            #endif
            charger->getTeslaStatus(),
            charger->getTeslaError(),
            charger->isTeslaOnline() ? "true" : "false",
            charger->getTeslaObservedSoc(),
            charger->getTeslaEstimatedSoc(),
            charger->getTeslaTargetSoc(),
            (unsigned long) charger->getTeslaLastSocTime(),
            charger->getTeslaWhPerPct(),
            charger->getTeslaLearningWeight(),
            charger->getTeslaWakeCount());
    }
    if(pos > 0 && (size_t) pos < size) pos += snprintf_P(buf + pos, size - pos, PSTR("\"ev\":["));
    const GoELog& log = charger->getLog();
    for(uint8_t i = 0; i < log.count() && pos > 0 && (size_t) pos < size; i++) {
        const GoEEvent& e = log.get(i);
        pos += snprintf_P(buf + pos, size - pos, PSTR("%s[%lu,%lu,%u,%d,%d]"), i == 0 ? "" : ",",
            (unsigned long) e.time, (unsigned long) e.uptime, e.code, e.a, e.b);
    }
    if(pos > 0 && (size_t) pos < size) pos += snprintf_P(buf + pos, size - pos, PSTR("]}"));
    return pos > 0 && (size_t) pos < size ? pos : strlen(buf);
}
#endif

void AmsJsonGenerator::generateDayPlotJson(AmsDataStorage* ds, char* buf, size_t bufSize) {
		uint16_t pos = snprintf_P(buf, bufSize, PSTR("{\"unit\":\"kwh\""));
		for(uint8_t i = 0; i < 24; i++) {
			pos += snprintf_P(buf+pos, bufSize-pos, PSTR(",\"i%02d\":%.3f,\"e%02d\":%.3f"), i, ds->getHourImport(i) / 1000.0, i, ds->getHourExport(i) / 1000.0);
		}
		snprintf_P(buf+pos, bufSize-pos, PSTR("}"));
}

void AmsJsonGenerator::generateMonthPlotJson(AmsDataStorage* ds, char* buf, size_t bufSize) {
		uint16_t pos = snprintf_P(buf, bufSize, PSTR("{\"unit\":\"kwh\""));
		for(uint8_t i = 1; i < 32; i++) {
			pos += snprintf_P(buf+pos, bufSize-pos, PSTR(",\"i%02d\":%.3f,\"e%02d\":%.3f"), i, ds->getDayImport(i) / 1000.0, i, ds->getDayExport(i) / 1000.0);
		}
		snprintf_P(buf+pos, bufSize-pos, PSTR("}"));
}

void AmsJsonGenerator::generateConfigurationJson(AmsConfiguration* config, JsonSink& sink) {
	// Scratch for one section at a time; sized for the largest (MQTT host + credentials).
	// Lives on the stack so it costs no heap, and is flushed to the sink per section so
	// the total document size is bounded by the sink, not by this buffer.
	char chunk[768];
	#define EMIT(...) do { \
			int _n = snprintf_P(chunk, sizeof(chunk), __VA_ARGS__); \
			if(_n < 0) _n = 0; \
			else if((size_t)_n >= sizeof(chunk)) _n = sizeof(chunk) - 1; \
			sink.write(chunk, (size_t)_n); \
		} while(0)

	EMIT(PSTR("{\"version\":\"%s\""), FirmwareVersion::VersionString);

	SystemConfig sysConfig;
	config->getSystemConfig(sysConfig);

	WebConfig webConfig;
	config->getWebConfig(webConfig);

	MeterConfig meterConfig;
	config->getMeterConfig(meterConfig);

	NetworkConfig networkConfig;
	config->getNetworkConfig(networkConfig);

	NtpConfig ntpConfig;
	config->getNtpConfig(ntpConfig);

	EnergyAccountingConfig eac;
	config->getEnergyAccountingConfig(eac);

	MqttConfig mqttConfig;
	config->getMqttConfig(mqttConfig);

	PriceServiceConfig price;
	config->getPriceServiceConfig(price);

	DebugConfig debugConfig;
	config->getDebugConfig(debugConfig);

	GpioConfig gpioConfig;
	config->getGpioConfig(gpioConfig);

	UiConfig ui;
	config->getUiConfig(ui);

	DomoticzConfig domo;
	config->getDomoticzConfig(domo);

	HomeAssistantConfig haconf;
	config->getHomeAssistantConfig(haconf);

	CloudConfig cloud;
	config->getCloudConfig(cloud);

	ZmartChargeConfig zcc;
	config->getZmartChargeConfig(zcc);

	GoEChargerConfig goe;
	config->getGoEChargerConfig(goe);
	#if defined(ESP32)
	float teslaWhPerPct = TESLA_DEFAULT_WH_PER_PCT;
	float teslaWeight = 0;
	TeslaVehicle::getStoredModel(teslaWhPerPct, teslaWeight);
	#endif

	// General
	EMIT(PSTR(",\"g\":{\"t\":\"%s\",\"h\":\"%s\",\"s\":%d,\"u\":\"%s\",\"p\":\"%s\",\"c\":\"%s\"}"),
		ntpConfig.timezone,
		networkConfig.hostname,
		webConfig.security,
		webConfig.username,
		strlen(webConfig.password) > 0 ? "***" : "",
		webConfig.context
	);

	// Meter
	EMIT(PSTR(",\"m\":{\"o\":%d,\"a\":%d,\"b\":%d,\"p\":%d,\"i\":%s,\"s\":%d,\"d\":%d,\"f\":%d,\"r\":%d"),
		meterConfig.source,
		meterConfig.parser,
		meterConfig.baud,
		meterConfig.parity,
		meterConfig.invert ? "true" : "false",
		meterConfig.bufferSize * 64,
		meterConfig.distributionSystem,
		meterConfig.mainFuse,
		meterConfig.productionCapacity
	);

	bool encen = false;
	for(uint8_t i = 0; i < 16; i++) {
		if(meterConfig.encryptionKey[i] > 0) {
			encen = true;
		}
	}
	EMIT(PSTR(",\"e\":{\"e\":%s,\"k\":\"%s\",\"a\":\"%s\"}"),
		encen ? "true" : "false",
		toHex(meterConfig.encryptionKey, 16).c_str(),
		toHex(meterConfig.authenticationKey, 16).c_str()
	);

	bool multEnable = false;
	if(meterConfig.wattageMultiplier != 1.0 && meterConfig.wattageMultiplier != 0.0)
		multEnable = true;
	if(meterConfig.voltageMultiplier != 1.0 && meterConfig.voltageMultiplier != 0.0)
		multEnable = true;
	if(meterConfig.amperageMultiplier != 1.0 && meterConfig.amperageMultiplier != 0.0)
		multEnable = true;
	if(meterConfig.accumulatedMultiplier != 1.0 && meterConfig.accumulatedMultiplier != 0.0)
		multEnable = true;
	EMIT(PSTR(",\"m\":{\"e\":%s,\"w\":%.3f,\"v\":%.3f,\"a\":%.3f,\"c\":%.3f}"),
		multEnable ? "true" : "false",
		meterConfig.wattageMultiplier == 0.0 ? 1.0 : meterConfig.wattageMultiplier / 1000.0,
		meterConfig.voltageMultiplier == 0.0 ? 1.0 : meterConfig.voltageMultiplier / 1000.0,
		meterConfig.amperageMultiplier == 0.0 ? 1.0 : meterConfig.amperageMultiplier / 1000.0,
		meterConfig.accumulatedMultiplier == 0.0 ? 1.0 : meterConfig.accumulatedMultiplier / 1000.0
	);

	EMIT(PSTR("}")); // End of meter

	// Thresholds
	EMIT(PSTR(",\"t\":{\"t\":[%d,%d,%d,%d,%d,%d,%d,%d,%d,%d],\"h\":%d}"),
		eac.thresholds[0],
		eac.thresholds[1],
		eac.thresholds[2],
		eac.thresholds[3],
		eac.thresholds[4],
		eac.thresholds[5],
		eac.thresholds[6],
		eac.thresholds[7],
		eac.thresholds[8],
		eac.thresholds[9],
		eac.hours
	);

	// WiFi
	EMIT(PSTR(",\"w\":{\"s\":\"%s\",\"p\":\"%s\",\"w\":%.1f,\"z\":%d,\"b\":%s}"),
		networkConfig.ssid,
		strlen(networkConfig.psk) > 0 ? "***" : "",
		networkConfig.power / 10.0,
		networkConfig.sleep,
		networkConfig.use11b ? "true" : "false"
	);

	// Network
	EMIT(PSTR(",\"n\":{\"c\":%d,\"m\":\"%s\",\"i\":\"%s\",\"s\":\"%s\",\"g\":\"%s\",\"d1\":\"%s\",\"d2\":\"%s\",\"d\":%s,\"n1\":\"%s\",\"h\":%s,\"x\":%s}"),
		networkConfig.mode,
		strlen(networkConfig.ip) > 0 ? "static" : "dhcp",
		networkConfig.ip,
		networkConfig.subnet,
		networkConfig.gateway,
		networkConfig.dns1,
		networkConfig.dns2,
		networkConfig.mdns ? "true" : "false",
		ntpConfig.server,
		ntpConfig.dhcp ? "true" : "false",
		networkConfig.ipv6 ? "true" : "false"
	);

	// MQTT
	bool qsc = false;
	bool qsr = false;
	bool qsk = false;
	if(LittleFS.begin()) {
		qsc = LittleFS.exists(FILE_MQTT_CA);
		qsr = LittleFS.exists(FILE_MQTT_CERT);
		qsk = LittleFS.exists(FILE_MQTT_KEY);
	}
	EMIT(PSTR(",\"q\":{\"h\":\"%s\",\"p\":%d,\"u\":\"%s\",\"a\":\"%s\",\"c\":\"%s\",\"b\":\"%s\",\"r\":\"%s\",\"m\":%d,\"s\":{\"e\":%s,\"c\":%s,\"r\":%s,\"k\":%s},\"t\":%d,\"d\":%d,\"i\":%d,\"k\":%d,\"e\":%s,\"dc\":%s}"),
		mqttConfig.host,
		mqttConfig.port,
		mqttConfig.username,
		strlen(mqttConfig.password) > 0 ? "***" : "",
		mqttConfig.clientId,
		mqttConfig.publishTopic,
		mqttConfig.subscribeTopic,
		mqttConfig.payloadFormat,
		mqttConfig.ssl ? "true" : "false",
		qsc ? "true" : "false",
		qsr ? "true" : "false",
		qsk ? "true" : "false",
		mqttConfig.stateUpdate,
		mqttConfig.stateUpdateInterval,
		mqttConfig.timeout,
		mqttConfig.keepalive,
		mqttConfig.rebootMinutes == 0 ? "null" : String(mqttConfig.rebootMinutes, 10).c_str(),
		mqttConfig.allowDestructiveCommands ? "true" : "false"
	);

	// Price
	EMIT(PSTR(",\"p\":{\"e\":%s,\"t\":\"%s\",\"r\":\"%s\",\"c\":\"%s\",\"m\":%d}"),
		price.enabled ? "true" : "false",
		price.entsoeToken,
		price.area,
		price.currency,
		price.resolutionInMinutes
	);

	// Debug
	EMIT(PSTR(",\"d\":{\"s\":%s,\"t\":%s,\"l\":%d}"),
		debugConfig.serial ? "true" : "false",
		debugConfig.telnet ? "true" : "false",
		debugConfig.level
	);

	// GPIO
	EMIT(PSTR(",\"i\":{\"h\":{\"p\":%s,\"u\":%s,\"t\":%s},\"a\":%s,\"l\":{\"p\":%s,\"i\":%s},\"r\":{\"r\":%s,\"g\":%s,\"b\":%s,\"i\":%s},\"d\":{\"d\":%s,\"b\":%d},\"t\":{\"d\":%s,\"a\":%s},\"v\":{\"p\":%s,\"o\":%.2f,\"m\":%.3f,\"d\":{\"v\":%d,\"g\":%d},\"b\":%.1f},\"p\":%d}"),
		meterConfig.rxPin == 0xff ? "null" : String(meterConfig.rxPin, 10).c_str(),
		meterConfig.rxPinPullup ? "true" : "false",
		meterConfig.txPin == 0xff ? "null" : String(meterConfig.txPin, 10).c_str(),
		gpioConfig.apPin == 0xff ? "null" : String(gpioConfig.apPin, 10).c_str(),
		gpioConfig.ledPin == 0xff ? "null" : String(gpioConfig.ledPin, 10).c_str(),
		gpioConfig.ledInverted ? "true" : "false",
		gpioConfig.ledPinRed == 0xff ? "null" : String(gpioConfig.ledPinRed, 10).c_str(),
		gpioConfig.ledPinGreen == 0xff ? "null" : String(gpioConfig.ledPinGreen, 10).c_str(),
		gpioConfig.ledPinBlue == 0xff ? "null" : String(gpioConfig.ledPinBlue, 10).c_str(),
		gpioConfig.ledRgbInverted ? "true" : "false",
		gpioConfig.ledDisablePin == 0xff ? "null" : String(gpioConfig.ledDisablePin, 10).c_str(),
		gpioConfig.ledBehaviour,
		gpioConfig.tempSensorPin == 0xff ? "null" : String(gpioConfig.tempSensorPin, 10).c_str(),
		gpioConfig.tempAnalogSensorPin == 0xff ? "null" : String(gpioConfig.tempAnalogSensorPin, 10).c_str(),
		gpioConfig.vccPin == 0xff ? "null" : String(gpioConfig.vccPin, 10).c_str(),
		gpioConfig.vccOffset / 100.0,
		gpioConfig.vccMultiplier / 1000.0,
		gpioConfig.vccResistorVcc,
		gpioConfig.vccResistorGnd,
		gpioConfig.vccBootLimit / 10.0,
		gpioConfig.powersaving
	);

	// UI
	EMIT(PSTR(",\"u\":{\"i\":%d,\"e\":%d,\"v\":%d,\"a\":%d,\"r\":%d,\"c\":%d,\"t\":%d,\"p\":%d,\"d\":%d,\"m\":%d,\"s\":%d,\"l\":%d,\"h\":%d,\"f\":%d,\"k\":%d,\"lang\":\"%s\"}"),
		ui.showImport,
		ui.showExport,
		ui.showVoltage,
		ui.showAmperage,
		ui.showReactive,
		ui.showRealtime,
		ui.showPeaks,
		ui.showPricePlot,
		ui.showDayPlot,
		ui.showMonthPlot,
		ui.showTemperaturePlot,
		ui.showRealtimePlot,
		ui.showPerPhasePower,
		ui.showPowerFactor,
		ui.darkMode,
		ui.language
	);

	// Domoticz
	EMIT(PSTR(",\"o\":{\"e\":%d,\"c\":%d,\"u1\":%d,\"u2\":%d,\"u3\":%d}"),
		domo.elidx,
		domo.cl1idx,
		domo.vl1idx,
		domo.vl2idx,
		domo.vl3idx
	);

	// Home-Assistant
	EMIT(PSTR(",\"h\":{\"t\":\"%s\",\"h\":\"%s\",\"n\":\"%s\"}"),
		haconf.discoveryPrefix,
		haconf.discoveryHostname,
		haconf.discoveryNameTag
	);

	// Cloud
	EMIT(PSTR(",\"c\":{\"e\":%s,\"p\":%d,\"es\":%s,\"ze\":%s,\"zt\":\"%s\"}"),
		cloud.enabled ? "true" : "false",
		cloud.proto,
		#if defined(ESP32) && defined(ENERGY_SPEEDOMETER_PASS)
		sysConfig.energyspeedometer == 7 ? "true" : "false",
		#else
		"null",
		#endif
		zcc.enabled ? "true" : "false",
		zcc.token
	);

	// Local go-eCharger load balancing
	#if defined(ESP32)
	EMIT(PSTR(",\"ge\":{\"e\":%s,\"h\":\"%s\",\"p\":%u,\"m\":%u,\"r\":%u,\"i\":%u,\"t\":%u,\"mo\":%u,\"pe\":%s,\"pl\":%.1f,\"cf\":%u,\"rw\":%u,\"re\":%u,\"et\":%u,\"tc\":%s,\"tw\":%.1f,\"tl\":%.1f,\"x\":[%u,%u,%u]}"),
		goe.enabled ? "true" : "false",
		goe.host,
		goe.port,
		goe.maxCurrent,
		goe.safetyMargin,
		goe.updateInterval,
		goe.meterTimeout,
		goe.mode,
		goe.peakLimitEnabled ? "true" : "false",
		goe.peakLimit / 1000.0f,
		goe.circuitFuse,
		goe.readyWeekday,
		goe.readyWeekend,
		goe.energyTarget,
		TeslaVehicle::hasCredential() ? "true" : "false",
		teslaWhPerPct,
		teslaWeight,
		goe.phaseMap[0], goe.phaseMap[1], goe.phaseMap[2]
	);
	#else
	EMIT(PSTR(",\"ge\":{\"e\":%s,\"h\":\"%s\",\"p\":%u,\"m\":%u,\"r\":%u,\"i\":%u,\"t\":%u,\"mo\":%u,\"pe\":%s,\"pl\":%.1f,\"cf\":%u,\"rw\":%u,\"re\":%u,\"et\":%u,\"x\":[%u,%u,%u]}"),
		goe.enabled ? "true" : "false",
		goe.host,
		goe.port,
		goe.maxCurrent,
		goe.safetyMargin,
		goe.updateInterval,
		goe.meterTimeout,
		goe.mode,
		goe.peakLimitEnabled ? "true" : "false",
		goe.peakLimit / 1000.0f,
		goe.circuitFuse,
		goe.readyWeekday,
		goe.readyWeekend,
		goe.energyTarget,
		goe.phaseMap[0], goe.phaseMap[1], goe.phaseMap[2]
	);
	#endif

	EMIT(PSTR("}")); // End of config
	#undef EMIT
}

void AmsJsonGenerator::generateConfigurationJson(AmsConfiguration* config, char* buf, size_t bufSize) {
	BufferJsonSink sink(buf, bufSize);
	generateConfigurationJson(config, sink);
}
