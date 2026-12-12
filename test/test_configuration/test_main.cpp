/**
 * @copyright Utilitech AS 2023-2026
 * License: Fair Source
 */

#include <unity.h>

#include "AmsConfiguration.h"
#include "GoECharger.h"
#include "GoEPauseController.h"
#include "ElprisetJustNuParser.h"
#include "GoESchedule.h"
#include "TeslaSchedule.h"
#include <string>

void setUp(void) {
    EEPROM.reset();
}

void tearDown(void) {}

static AmsConfiguration loadConfigurationWith(NetworkConfig& network) {
    uint8_t version = EEPROM_EXPECTED_VERSION;
    EEPROM.put(EEPROM_CONFIG_ADDRESS, version);
    EEPROM.put(CONFIG_NETWORK_START, network);

    AmsConfiguration configuration;
    configuration.load();
    configuration.ackNetworkConfigChange();
    return configuration;
}

static NetworkConfig makeNetworkConfig(bool mdns) {
    NetworkConfig network = {};
    network.mdns = mdns;
    network.mode = 1;
    network.sleep = 1;
    return network;
}

void test_unchanged_network_config_does_not_mark_network_changed(void) {
    NetworkConfig network = makeNetworkConfig(false);
    AmsConfiguration configuration = loadConfigurationWith(network);

    TEST_ASSERT_TRUE(configuration.hasConfig());
    TEST_ASSERT_FALSE(configuration.setNetworkConfig(network));
    TEST_ASSERT_FALSE(configuration.isNetworkConfigChanged());
}

void test_mdns_change_marks_network_changed(void) {
    NetworkConfig network = makeNetworkConfig(false);
    AmsConfiguration configuration = loadConfigurationWith(network);
    network.mdns = true;

    TEST_ASSERT_TRUE(configuration.hasConfig());
    TEST_ASSERT_TRUE(configuration.setNetworkConfig(network));
    TEST_ASSERT_TRUE(configuration.isNetworkConfigChanged());
}

void test_goe_config_defaults_and_normalizes(void) {
    NetworkConfig network = makeNetworkConfig(false);
    AmsConfiguration configuration = loadConfigurationWith(network);

    GoEChargerConfig goe;
    TEST_ASSERT_TRUE(configuration.getGoEChargerConfig(goe));
    TEST_ASSERT_FALSE(goe.enabled);
    TEST_ASSERT_EQUAL_UINT16(80, goe.port);
    TEST_ASSERT_EQUAL_UINT8(12, goe.maxCurrent);
    TEST_ASSERT_EQUAL_UINT8(1, goe.safetyMargin);
    TEST_ASSERT_EQUAL_UINT8(GOE_MODE_LIMIT, goe.mode);
    TEST_ASSERT_FALSE(goe.peakLimitEnabled);
    TEST_ASSERT_EQUAL_UINT16(8000, goe.peakLimit);
    strcpy(goe.host, "http://charger.local/path");
    goe.enabled = true;
    goe.port = 0;
    goe.maxCurrent = 99;
    goe.mode = GOE_MODE_PAUSE;
    goe.peakLimitEnabled = true;
    goe.peakLimit = 7500;
    goe.phaseMap[0] = 0;
    goe.phaseMap[1] = 0;
    goe.phaseMap[2] = 0;
    configuration.setGoEChargerConfig(goe);

    GoEChargerConfig saved;
    configuration.getGoEChargerConfig(saved);
    TEST_ASSERT_TRUE(saved.enabled);
    TEST_ASSERT_EQUAL_STRING("charger.local", saved.host);
    TEST_ASSERT_EQUAL_UINT16(80, saved.port);
    TEST_ASSERT_EQUAL_UINT8(12, saved.maxCurrent);
    TEST_ASSERT_EQUAL_UINT8(GOE_MODE_PAUSE, saved.mode);
    TEST_ASSERT_TRUE(saved.peakLimitEnabled);
    TEST_ASSERT_EQUAL_UINT16(7500, saved.peakLimit);
    TEST_ASSERT_EQUAL_UINT8(0, saved.phaseMap[0]);
    TEST_ASSERT_EQUAL_UINT8(1, saved.phaseMap[1]);
    TEST_ASSERT_EQUAL_UINT8(2, saved.phaseMap[2]);
}

void test_goe_balancer_subtracts_charger_load_and_uses_busiest_phase(void) {
    const float meter[3] = { 18.0f, 22.0f, 16.0f };
    const float charger[3] = { 10.0f, 10.0f, 10.0f };
    const uint8_t mapping[3] = { 0, 1, 2 };
    GoELoadCalculation result = GoECharger::calculateLimit(meter, charger, mapping, 0x07, 25, 2, 16);
    TEST_ASSERT_EQUAL_UINT8(11, result.limit);
}

void test_goe_balancer_honors_phase_mapping_and_maximum(void) {
    const float meter[3] = { 20.0f, 7.0f, 7.0f };
    const float charger[3] = { 5.0f, 0.0f, 0.0f };
    const uint8_t mapping[3] = { 1, 2, 0 };
    GoELoadCalculation result = GoECharger::calculateLimit(meter, charger, mapping, 0x01, 25, 2, 16);
    TEST_ASSERT_EQUAL_UINT8(16, result.limit);
}

void test_goe_balancer_returns_below_minimum_when_pause_is_required(void) {
    const float meter[3] = { 24.0f, 10.0f, 10.0f };
    const float charger[3] = { 0.0f, 0.0f, 0.0f };
    const uint8_t mapping[3] = { 0, 1, 2 };
    GoELoadCalculation result = GoECharger::calculateLimit(meter, charger, mapping, 0, 25, 2, 16);
    TEST_ASSERT_EQUAL_UINT8(0, result.limit);
}

void test_goe_peak_limit_uses_remaining_hour_energy_budget(void) {
    uint8_t result = GoECharger::calculatePeakLimit(
        8000, 2.0f, 1800, 10000, 6900.0f, 690.0f, 16
    );
    TEST_ASSERT_EQUAL_UINT8(12, result);
}

void test_goe_peak_limit_stops_when_hour_energy_budget_is_exhausted(void) {
    uint8_t result = GoECharger::calculatePeakLimit(
        8000, 8.0f, 1800, 6000, 4140.0f, 690.0f, 16
    );
    TEST_ASSERT_EQUAL_UINT8(0, result);
}

void test_goe_invalid_mode_falls_back_to_limit(void) {
    NetworkConfig network = makeNetworkConfig(false);
    AmsConfiguration configuration = loadConfigurationWith(network);
    GoEChargerConfig goe;
    configuration.getGoEChargerConfig(goe);
    strcpy(goe.host, "charger.local");
    goe.mode = 7;
    configuration.setGoEChargerConfig(goe);
    configuration.getGoEChargerConfig(goe);
    TEST_ASSERT_EQUAL_UINT8(GOE_MODE_LIMIT, goe.mode);
}

static const uint64_t S = 1000;
static const uint64_t M = 60 * S;

void test_goe_pause_only_in_pause_mode_and_when_not_already_off(void) {
    GoEPauseController c;
    TEST_ASSERT_EQUAL(GOE_PAUSE_ACTION_NONE, c.update(1 * S, false, 3, GOE_FORCE_NEUTRAL).action);
    TEST_ASSERT_EQUAL(GOE_PAUSE_ACTION_NONE, c.update(2 * S, true, 3, GOE_FORCE_OFF).action);
    TEST_ASSERT_EQUAL(GOE_PAUSE_ACTION_NONE, c.update(3 * S, true, 6, GOE_FORCE_ON).action);
    GoEPauseDecision d = c.update(4 * S, true, 5, GOE_FORCE_ON);
    TEST_ASSERT_EQUAL(GOE_PAUSE_ACTION_PAUSE, d.action);
    TEST_ASSERT_EQUAL_UINT8(GOE_FORCE_OFF, d.force);
    TEST_ASSERT_FALSE(c.ownsPause());
}

void test_goe_pause_resumes_previous_force_after_headroom_and_minimum_time(void) {
    GoEPauseController c;
    c.update(0, true, 2, GOE_FORCE_ON);
    c.confirmPause(0);
    TEST_ASSERT_TRUE(c.ownsPause());
    // Headroom of 7 A is not enough (needs 8 A).
    TEST_ASSERT_EQUAL(GOE_PAUSE_ACTION_NONE, c.update(1 * M, true, 7, GOE_FORCE_OFF).action);
    // 8 A from minute 2; minimum pause of 5 minutes still applies at minute 4.
    TEST_ASSERT_EQUAL(GOE_PAUSE_ACTION_NONE, c.update(2 * M, true, 8, GOE_FORCE_OFF).action);
    TEST_ASSERT_EQUAL(GOE_PAUSE_ACTION_NONE, c.update(4 * M, true, 9, GOE_FORCE_OFF).action);
    GoEPauseDecision d = c.update(5 * M, true, 9, GOE_FORCE_OFF);
    TEST_ASSERT_EQUAL(GOE_PAUSE_ACTION_RESUME, d.action);
    TEST_ASSERT_EQUAL_UINT8(GOE_FORCE_ON, d.force);
    c.confirmResume();
    TEST_ASSERT_FALSE(c.ownsPause());
}

void test_goe_pause_headroom_must_be_continuous(void) {
    GoEPauseController c;
    c.update(0, true, 2, GOE_FORCE_NEUTRAL);
    c.confirmPause(0);
    c.update(5 * M, true, 10, GOE_FORCE_OFF);
    c.update(6 * M, true, 4, GOE_FORCE_OFF);   // heating kicks in again
    TEST_ASSERT_EQUAL(GOE_PAUSE_ACTION_NONE, c.update(7 * M, true, 10, GOE_FORCE_OFF).action);
    GoEPauseDecision d = c.update(9 * M, true, 10, GOE_FORCE_OFF);
    TEST_ASSERT_EQUAL(GOE_PAUSE_ACTION_RESUME, d.action);
    TEST_ASSERT_EQUAL_UINT8(GOE_FORCE_NEUTRAL, d.force);
}

void test_goe_pause_releases_immediately_when_mode_changes(void) {
    GoEPauseController c;
    c.update(0, true, 2, GOE_FORCE_ON);
    c.confirmPause(0);
    GoEPauseDecision d = c.update(10 * S, false, 2, GOE_FORCE_OFF);
    TEST_ASSERT_EQUAL(GOE_PAUSE_ACTION_RESUME, d.action);
    TEST_ASSERT_EQUAL_UINT8(GOE_FORCE_ON, d.force);
}

void test_goe_pause_gives_up_ownership_when_overridden(void) {
    GoEPauseController c;
    c.update(0, true, 2, GOE_FORCE_ON);
    c.confirmPause(0);
    GoEPauseDecision d = c.update(30 * S, true, 9, GOE_FORCE_ON);
    TEST_ASSERT_EQUAL(GOE_PAUSE_EVENT_OVERRIDDEN, d.event);
    TEST_ASSERT_EQUAL(GOE_PAUSE_ACTION_NONE, d.action);
    TEST_ASSERT_FALSE(c.ownsPause());
}

void test_goe_pause_suspends_after_repeated_fights(void) {
    GoEPauseController c;
    uint64_t t = 0;
    for(uint8_t i = 0; i < 2; i++) {
        TEST_ASSERT_EQUAL(GOE_PAUSE_ACTION_PAUSE, c.update(t, true, 2, GOE_FORCE_ON).action);
        c.confirmPause(t);
        t += 1 * M;
        TEST_ASSERT_EQUAL(GOE_PAUSE_EVENT_OVERRIDDEN, c.update(t, true, 9, GOE_FORCE_ON).event);
        t += 1 * M;
    }
    TEST_ASSERT_EQUAL(GOE_PAUSE_ACTION_PAUSE, c.update(t, true, 2, GOE_FORCE_ON).action);
    c.confirmPause(t);
    t += 1 * M;
    GoEPauseDecision d = c.update(t, true, 2, GOE_FORCE_ON);
    TEST_ASSERT_EQUAL(GOE_PAUSE_EVENT_SUSPENDED, d.event);
    TEST_ASSERT_EQUAL(GOE_PAUSE_ACTION_NONE, d.action);   // no fourth stop
    TEST_ASSERT_TRUE(c.isSuspended());
    t += 61 * M;
    d = c.update(t, true, 2, GOE_FORCE_ON);
    TEST_ASSERT_EQUAL(GOE_PAUSE_EVENT_UNSUSPENDED, d.event);
    TEST_ASSERT_EQUAL(GOE_PAUSE_ACTION_PAUSE, d.action);
}

void test_goe_pause_overrides_spread_over_more_than_an_hour_do_not_suspend(void) {
    GoEPauseController c;
    uint64_t t = 0;
    for(uint8_t i = 0; i < 4; i++) {
        c.update(t, true, 2, GOE_FORCE_ON);
        c.confirmPause(t);
        t += 1 * M;
        TEST_ASSERT_EQUAL(GOE_PAUSE_EVENT_OVERRIDDEN, c.update(t, true, 2, GOE_FORCE_ON).event);
        t += 40 * M;
    }
    TEST_ASSERT_FALSE(c.isSuspended());
}

void test_goe_balancer_reports_headroom_for_inactive_phases(void) {
    const float meter[3] = { 20.0f, 7.0f, 12.0f };
    const float charger[3] = { 6.0f, 0.0f, 0.0f };
    const uint8_t mapping[3] = { 0, 1, 2 };
    GoELoadCalculation result = GoECharger::calculateLimit(meter, charger, mapping, 0x01, 20, 2, 12);
    TEST_ASSERT_EQUAL_UINT8(4, result.limit);                 // only L1 binds: 20-2-14
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 4.0f, result.available[0]);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 11.0f, result.available[1]);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 6.0f, result.available[2]);
}

void test_goe_circuit_fuse_defaults_migrates_and_validates(void) {
    NetworkConfig network = makeNetworkConfig(false);
    AmsConfiguration configuration = loadConfigurationWith(network);
    GoEChargerConfig goe;
    configuration.getGoEChargerConfig(goe);
    TEST_ASSERT_EQUAL_UINT8(16, goe.circuitFuse);
    TEST_ASSERT_EQUAL_UINT16(360, goe.readyWeekday);
    TEST_ASSERT_EQUAL_UINT16(480, goe.readyWeekend);
    TEST_ASSERT_EQUAL_UINT8(15, goe.energyTarget);

    // A config saved before the field existed has no marker byte.
    strcpy(goe.host, "charger.local");
    goe.circuitFuse = 0;
    goe.circuitMagic = 0;
    goe.readyWeekday = 0xFFFF;
    goe.scheduleMagic = 0;
    EEPROM.put(CONFIG_GOE_START, goe);
    configuration.getGoEChargerConfig(goe);
    TEST_ASSERT_EQUAL_UINT8(16, goe.circuitFuse);
    TEST_ASSERT_EQUAL_UINT16(360, goe.readyWeekday);

    goe.circuitFuse = 0;   // explicitly not used
    configuration.setGoEChargerConfig(goe);
    configuration.getGoEChargerConfig(goe);
    TEST_ASSERT_EQUAL_UINT8(0, goe.circuitFuse);

    goe.circuitFuse = 3;   // below what a car can use
    configuration.setGoEChargerConfig(goe);
    configuration.getGoEChargerConfig(goe);
    TEST_ASSERT_EQUAL_UINT8(16, goe.circuitFuse);
}

static std::string elprisetJson(int points, float base) {
    std::string json = "[";
    char item[160];
    for(int i = 0; i < points; i++) {
        snprintf(item, sizeof(item), "%s{\"SEK_per_kWh\":%.4f,\"EUR_per_kWh\":%.5f,\"EXR\":11.2,\"time_start\":\"x\",\"time_end\":\"y\"}",
            i == 0 ? "" : ",", base + i * 0.01f, (base + i * 0.01f) / 10.0f);
        json += item;
    }
    return json + "]";
}

void test_elpriset_quarter_hours_kept_at_15_minutes(void) {
    std::string json = elprisetJson(96, 1.0f);
    PricesContainer c((char*) "EPJ");
    TEST_ASSERT_EQUAL_UINT8(96, parseElprisetJustNu(json.c_str(), "SEK", 15, &c));
    TEST_ASSERT_EQUAL_UINT8(15, c.getResolutionInMinutes());
    TEST_ASSERT_FLOAT_WITHIN(0.0002f, 1.00f, c.getPrice(0, PRICE_DIRECTION_IMPORT));
    TEST_ASSERT_FLOAT_WITHIN(0.0002f, 1.95f, c.getPrice(95, PRICE_DIRECTION_IMPORT));
    TEST_ASSERT_EQUAL_STRING("SEK", c.getCurrency());
}

void test_elpriset_averaged_to_hours_and_dst_day(void) {
    std::string json = elprisetJson(100, 2.0f);   // 25-hour day
    PricesContainer c((char*) "EPJ");
    TEST_ASSERT_EQUAL_UINT8(25, parseElprisetJustNu(json.c_str(), "SEK", 60, &c));
    TEST_ASSERT_EQUAL_UINT8(60, c.getResolutionInMinutes());
    // Average of 2.00, 2.01, 2.02, 2.03
    TEST_ASSERT_FLOAT_WITHIN(0.0002f, 2.015f, c.getPrice(0, PRICE_DIRECTION_IMPORT));
    TEST_ASSERT_FLOAT_WITHIN(0.0002f, 2.975f, c.getPrice(24, PRICE_DIRECTION_IMPORT));
}

void test_elpriset_eur_negative_and_rejects_bad_input(void) {
    PricesContainer c((char*) "EPJ");
    std::string json = elprisetJson(96, -0.5f);
    TEST_ASSERT_EQUAL_UINT8(96, parseElprisetJustNu(json.c_str(), "EUR", 15, &c));
    TEST_ASSERT_FLOAT_WITHIN(0.0002f, -0.05f, c.getPrice(0, PRICE_DIRECTION_IMPORT));

    PricesContainer d((char*) "EPJ");
    TEST_ASSERT_EQUAL_UINT8(0, parseElprisetJustNu(json.c_str(), "NOK", 15, &d));
    TEST_ASSERT_EQUAL_UINT8(0, parseElprisetJustNu("<html>404</html>", "SEK", 15, &d));
    std::string partial = elprisetJson(50, 1.0f);
    TEST_ASSERT_EQUAL_UINT8(0, parseElprisetJustNu(partial.c_str(), "SEK", 15, &d));
    TEST_ASSERT_EQUAL_STRING("SE3", elprisetAreaName("10Y1001A1001A46L"));
    TEST_ASSERT_NULL(elprisetAreaName("10YNO-1--------2"));
}

void test_elpriset_parser_handles_arbitrary_chunk_boundaries(void) {
    std::string json = elprisetJson(96, 1.5f);
    for(size_t chunk : { (size_t) 1, (size_t) 7, (size_t) 64 }) {
        ElprisetJustNuParser parser("SEK");
        for(size_t i = 0; i < json.size(); i += chunk) {
            parser.feed(json.c_str() + i, json.size() - i < chunk ? json.size() - i : chunk);
        }
        PricesContainer c((char*) "EPJ");
        TEST_ASSERT_EQUAL_UINT8(96, parser.finish(15, &c));
        TEST_ASSERT_FLOAT_WITHIN(0.0002f, 1.50f, c.getPrice(0, PRICE_DIRECTION_IMPORT));
        TEST_ASSERT_FLOAT_WITHIN(0.0002f, 2.45f, c.getPrice(95, PRICE_DIRECTION_IMPORT));
    }
}

// 2026-11-27 is a Friday; times are local seconds since epoch.
static const time_t FRI = 1795737600; // 2026-11-27 00:00
void test_goe_deadline_uses_weekday_and_weekend_times(void) {
    TEST_ASSERT_EQUAL(FRI + 6 * 3600, goeNextDeadlineLocal(FRI + 1 * 3600, 360, 480));          // Fri 01:00 -> Fri 06:00
    TEST_ASSERT_EQUAL(FRI + 86400 + 8 * 3600, goeNextDeadlineLocal(FRI + 22 * 3600, 360, 480)); // Fri 22:00 -> Sat 08:00
    TEST_ASSERT_EQUAL(FRI + 2 * 86400 + 8 * 3600, goeNextDeadlineLocal(FRI + 86400 + 9 * 3600, 360, 480)); // Sat 09:00 -> Sun 08:00
    TEST_ASSERT_EQUAL(FRI + 3 * 86400 + 6 * 3600, goeNextDeadlineLocal(FRI + 2 * 86400 + 20 * 3600, 360, 480)); // Sun 20:00 -> Mon 06:00
}

void test_goe_slots_needed_includes_buffer(void) {
    // 16 kWh at 4.1 kW in 15-min slots: 15.6 slots, +25% -> 20 slots
    TEST_ASSERT_EQUAL_UINT16(20, goeSlotsNeeded(16000, 4140, 15, 25));
    TEST_ASSERT_EQUAL_UINT16(0, goeSlotsNeeded(0, 4140, 15, 25));
}

void test_goe_plan_picks_cheapest_and_prefers_known_prices(void) {
    float prices[8] = { 3.0f, 1.0f, 2.0f, 1.0f, NAN, NAN, 0.5f, 4.0f };
    bool chosen[8];
    TEST_ASSERT_EQUAL_UINT16(3, goePlanCheapest(prices, 8, 3, chosen));
    TEST_ASSERT_TRUE(chosen[6]);
    TEST_ASSERT_TRUE(chosen[1]);
    TEST_ASSERT_TRUE(chosen[3]);
    TEST_ASSERT_FALSE(chosen[4]);   // unknown counts as the average (~1.9)

    float none[4] = { NAN, NAN, NAN, NAN };
    goePlanCheapest(none, 4, 2, chosen);
    TEST_ASSERT_TRUE(chosen[0]);
    TEST_ASSERT_TRUE(chosen[1]);
    TEST_ASSERT_FALSE(chosen[2]);

    TEST_ASSERT_EQUAL_UINT16(4, goePlanCheapest(prices, 4, 9, chosen)); // capped at the window
}

void test_goe_fuse_gate_waits_for_lasting_headroom(void) {
    GoEFuseGate gate;
    TEST_ASSERT_FALSE(gate.update(1 * S, 7));
    TEST_ASSERT_TRUE(gate.update(2 * S, 5));         // boiler starts
    TEST_ASSERT_TRUE(gate.update(3 * M, 9));         // headroom, but not for 2 min yet
    TEST_ASSERT_TRUE(gate.update(4 * M, 6));         // dips below 7 A again
    TEST_ASSERT_TRUE(gate.update(5 * M, 9));
    TEST_ASSERT_TRUE(gate.update(6 * M, 9));
    TEST_ASSERT_FALSE(gate.update(7 * M, 9));        // 2 min at >= 7 A and >= 5 min blocked
}

void test_goe_fuse_gate_resumes_with_room_for_six_amps(void) {
    // 2 Dec 2026: budget dipped to 5 A, then stayed at 7 A for 47 minutes
    // while the gate waited for 8 A and two planned slots were lost.
    GoEFuseGate gate;
    TEST_ASSERT_TRUE(gate.update(0, 5));
    TEST_ASSERT_TRUE(gate.update(10 * S, 7));
    TEST_ASSERT_TRUE(gate.update(3 * M, 7));
    TEST_ASSERT_FALSE(gate.update(5 * M, 7));
}

void test_goe_car_done_stays_latched_while_charging_is_withheld(void) {
    // 11 Dec 2026 04:29: car done, schedule switched it off, and 40 s later
    // the cleared flag let the schedule switch it back on.
    GoECarDoneDetector d;
    TEST_ASSERT_FALSE(d.update(1 * S, true, 4, 11900, false));
    TEST_ASSERT_FALSE(d.update(4 * M, true, 4, 11900, false));
    TEST_ASSERT_TRUE(d.update(6 * M, true, 4, 11900, false));   // 5 min idle while allowed
    TEST_ASSERT_FALSE(d.update(7 * M, false, 4, 11900, false));  // schedule turned it off
    TEST_ASSERT_TRUE(d.isDone());
    TEST_ASSERT_FALSE(d.update(60 * M, false, 4, 11900, false));
    TEST_ASSERT_TRUE(d.isDone());
    d.update(61 * M, false, 1, 11900, false);                    // unplugged
    TEST_ASSERT_FALSE(d.isDone());
}

void test_goe_car_done_clears_when_car_draws_again(void) {
    GoECarDoneDetector d;
    d.update(1 * S, true, 4, 5000, false);
    d.update(6 * M, true, 4, 5000, false);
    TEST_ASSERT_TRUE(d.isDone());
    d.update(7 * M, true, 4, 5000, true);
    TEST_ASSERT_FALSE(d.isDone());
    // Idle time only counts while charging is allowed.
    d.update(8 * M, true, 4, 5000, false);
    d.update(10 * M, false, 4, 5000, false);
    TEST_ASSERT_FALSE(d.update(14 * M, true, 4, 5000, false));
    TEST_ASSERT_FALSE(d.isDone());
}

void test_goe_history_accumulates_energy_per_slot(void) {
    GoEHistory h;
    time_t t0 = FRI + 22 * 3600;              // 22:00, slot boundary
    h.update(t0, 0, GOE_SLOT_CONNECTED, 1.5f);
    h.update(t0 + 300, 1000, GOE_SLOT_CONNECTED | GOE_SLOT_ALLOWED | GOE_SLOT_PLANNED, 1.5f);
    TEST_ASSERT_TRUE(h.update(t0 + 900, 1050, GOE_SLOT_CONNECTED, 1.2f));   // rolls into 22:15
    const GoESlotRecord& done = h.completed(GOE_HISTORY_SLOTS - 1);
    TEST_ASSERT_EQUAL_UINT16(1000, done.wh);
    TEST_ASSERT_EQUAL_INT16(1500, done.price);
    TEST_ASSERT_EQUAL_UINT8(GOE_SLOT_CONNECTED | GOE_SLOT_ALLOWED | GOE_SLOT_PLANNED, done.flags);
    TEST_ASSERT_EQUAL_UINT16(50, h.inProgress().wh);
    TEST_ASSERT_EQUAL(t0 + 900, h.currentSlotStart());
    TEST_ASSERT_EQUAL(t0 + 900 - GOE_HISTORY_SLOTS * 900, h.firstSlotStart());
}

void test_goe_history_handles_new_session_and_gaps(void) {
    GoEHistory h;
    time_t t0 = FRI + 22 * 3600;
    h.update(t0, 5000, 0, NAN);
    h.update(t0 + 30, 0, 0, NAN);             // unplugged
    h.update(t0 + 50, 5000, 0, NAN, true);    // plugged in: still shows the old total
    h.update(t0 + 55, 0, 0, NAN);             // counter restarts
    h.update(t0 + 60, 200, 0, NAN);
    TEST_ASSERT_EQUAL_UINT16(200, h.inProgress().wh);
    h.update(t0 + 3 * 900 + 10, 300, 0, NAN); // two empty slots skipped (device off)
    TEST_ASSERT_EQUAL_UINT16(200, h.completed(GOE_HISTORY_SLOTS - 3).wh);
    TEST_ASSERT_EQUAL_UINT16(0, h.completed(GOE_HISTORY_SLOTS - 1).wh);
    TEST_ASSERT_EQUAL_INT16(INT16_MIN, h.completed(GOE_HISTORY_SLOTS - 1).price);
    TEST_ASSERT_EQUAL_UINT16(100, h.inProgress().wh);
}

void test_goe_choose_current_prefers_slow_charging(void) {
    // 15 kWh + 25%, 3 x 230 V: 6 A (4.1 kW) needs 19 slots -> fits in 32
    TEST_ASSERT_EQUAL_UINT8(6, goeChooseCurrent(15000, 690, 15, 32, 6, 12, 25));
    // Only 16 slots (4 h): 6 A needs 19, 7 A needs 16 -> 7 A
    TEST_ASSERT_EQUAL_UINT8(7, goeChooseCurrent(15000, 690, 15, 16, 6, 12, 25));
    // 2 h is not enough even at 12 A -> max
    TEST_ASSERT_EQUAL_UINT8(12, goeChooseCurrent(15000, 690, 15, 8, 6, 12, 25));
    // 1-phase car: 230 W/A, 8 kWh in 10 h fits at 6 A (1.4 kW -> 29 of 40 slots)
    TEST_ASSERT_EQUAL_UINT8(6, goeChooseCurrent(8000, 230, 15, 40, 6, 12, 25));
}

void test_goe_top_up_is_finite_slow_and_never_overdue(void) {
    GoEEnergyNeed target = goeEnergyNeed(14000, 15000, 2000);
    TEST_ASSERT_FLOAT_WITHIN(0.1f, 1000, target.remainingWh);
    TEST_ASSERT_FALSE(target.topUp);
    TEST_ASSERT_TRUE(target.mandatory);
    TEST_ASSERT_TRUE(goeShouldChargeOverdue(target, FRI + 8 * 3600, FRI + 7 * 3600));

    GoEEnergyNeed topUp = goeEnergyNeed(15500, 15000, 2000);
    TEST_ASSERT_FLOAT_WITHIN(0.1f, 1500, topUp.remainingWh);
    TEST_ASSERT_TRUE(topUp.topUp);
    TEST_ASSERT_FALSE(topUp.mandatory);
    TEST_ASSERT_EQUAL_UINT8(6, goeChoosePlanCurrent(topUp, 690, 15, 1, 6, 12, 25));
    TEST_ASSERT_FALSE(goeShouldChargeOverdue(topUp, FRI + 8 * 3600, FRI + 7 * 3600));

    GoEEnergyNeed complete = goeEnergyNeed(17000, 15000, 2000);
    TEST_ASSERT_FLOAT_WITHIN(0.1f, 0, complete.remainingWh);
    TEST_ASSERT_FALSE(goeShouldChargeOverdue(complete, FRI + 8 * 3600, FRI + 7 * 3600));
}

void test_tesla_estimator_tracks_delivered_energy(void) {
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 44.0f, teslaEstimateSoc(40, 1000, 4600, 900));
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 32400.0f, teslaRemainingWh(40, 80, 1000, 4600, 900));
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 0.0f, teslaRemainingWh(80, 80, 0, 0, 900));
    TEST_ASSERT_FLOAT_WITHIN(0.1f, 79.45f, teslaEstimateSoc(65, 0, 11200, TESLA_DEFAULT_WH_PER_PCT));
}

void test_tesla_estimator_learns_only_from_trusted_samples(void) {
    TeslaWhPerPctLearning small = teslaLearnWhPerPct(40, 42, 0, 1800, 900, 10);
    TEST_ASSERT_FALSE(small.accepted);

    TeslaWhPerPctLearning learned = teslaLearnWhPerPct(40, 50, 0, 8000, 900, 10);
    TEST_ASSERT_TRUE(learned.accepted);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 850.0f, learned.whPerPct);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 20.0f, learned.weight);

    TeslaWhPerPctLearning outlier = teslaLearnWhPerPct(50, 60, 8000, 50000, learned.whPerPct, learned.weight);
    TEST_ASSERT_FALSE(outlier.accepted);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, learned.whPerPct, outlier.whPerPct);
}

void test_tesla_recovery_has_two_hour_deadline(void) {
    time_t ready = FRI + 8 * 3600;
    TEST_ASSERT_FALSE(teslaRecoveryRequired(ready - 1, ready, 1000));
    TEST_ASSERT_FALSE(teslaRecoveryRequired(ready, ready, 0));
    TEST_ASSERT_TRUE(teslaRecoveryRequired(ready, ready, 1000));
    TEST_ASSERT_EQUAL(ready + 2 * 3600, teslaRecoveryDeadline(ready));
    TEST_ASSERT_TRUE(teslaRecoveryActive(ready, ready, 1000));
    TEST_ASSERT_TRUE(teslaRecoveryActive(ready + 2 * 3600 - 1, ready, 1000));
    TEST_ASSERT_FALSE(teslaRecoveryActive(ready + 2 * 3600, ready, 1000));
}

void test_goe_history_ignores_counter_dip_on_resume(void) {
    GoEHistory h;
    time_t t0 = FRI + 2 * 3600;
    h.update(t0, 3000, 0, NAN);
    h.update(t0 + 60, 2995, 0, NAN);   // dip when charging resumes
    h.update(t0 + 120, 3100, 0, NAN);
    TEST_ASSERT_EQUAL_UINT16(100, h.inProgress().wh);
    h.update(t0 + 180, 0, 0, NAN);      // dips all the way to 0 without unplugging
    h.update(t0 + 240, 3150, 0, NAN);
    TEST_ASSERT_EQUAL_UINT16(150, h.inProgress().wh);
}

void test_goe_history_slot_can_be_corrected(void) {
    GoEHistory h;
    time_t t0 = FRI + 2 * 3600;
    h.update(t0, 0, 0, NAN);
    h.update(t0 + 300, 3000, 0, NAN);
    h.update(t0 + 900, 3000, 0, NAN);
    TEST_ASSERT_TRUE(h.setCompletedWh(t0, 500));
    TEST_ASSERT_EQUAL_UINT16(500, h.completed(GOE_HISTORY_SLOTS - 1).wh);
    TEST_ASSERT_FALSE(h.setCompletedWh(t0 + 900, 1));   // in progress
    TEST_ASSERT_FALSE(h.setCompletedWh(t0 + 60, 1));    // not a slot start
}

void test_goe_daily_resets_day_on_reuse(void) {
    GoEDaily d;
    TEST_ASSERT_TRUE(d.add(30, 1000));
    TEST_ASSERT_FALSE(d.add(30, 500));
    TEST_ASSERT_TRUE(d.add(1, 200));
    TEST_ASSERT_EQUAL_UINT32(1500, d.get(30));
    d.set(31, 7000);
    TEST_ASSERT_TRUE(d.add(31, 100));       // a month later: old value replaced
    TEST_ASSERT_EQUAL_UINT32(100, d.get(31));
    TEST_ASSERT_FALSE(d.add(0, 5));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_unchanged_network_config_does_not_mark_network_changed);
    RUN_TEST(test_mdns_change_marks_network_changed);
    RUN_TEST(test_goe_config_defaults_and_normalizes);
    RUN_TEST(test_goe_balancer_subtracts_charger_load_and_uses_busiest_phase);
    RUN_TEST(test_goe_balancer_honors_phase_mapping_and_maximum);
    RUN_TEST(test_goe_balancer_returns_below_minimum_when_pause_is_required);
    RUN_TEST(test_goe_peak_limit_uses_remaining_hour_energy_budget);
    RUN_TEST(test_goe_peak_limit_stops_when_hour_energy_budget_is_exhausted);
    RUN_TEST(test_goe_invalid_mode_falls_back_to_limit);
    RUN_TEST(test_goe_pause_only_in_pause_mode_and_when_not_already_off);
    RUN_TEST(test_goe_pause_resumes_previous_force_after_headroom_and_minimum_time);
    RUN_TEST(test_goe_pause_headroom_must_be_continuous);
    RUN_TEST(test_goe_pause_releases_immediately_when_mode_changes);
    RUN_TEST(test_goe_pause_gives_up_ownership_when_overridden);
    RUN_TEST(test_goe_pause_suspends_after_repeated_fights);
    RUN_TEST(test_goe_pause_overrides_spread_over_more_than_an_hour_do_not_suspend);
    RUN_TEST(test_goe_balancer_reports_headroom_for_inactive_phases);
    RUN_TEST(test_goe_circuit_fuse_defaults_migrates_and_validates);
    RUN_TEST(test_elpriset_quarter_hours_kept_at_15_minutes);
    RUN_TEST(test_elpriset_averaged_to_hours_and_dst_day);
    RUN_TEST(test_elpriset_eur_negative_and_rejects_bad_input);
    RUN_TEST(test_elpriset_parser_handles_arbitrary_chunk_boundaries);
    RUN_TEST(test_goe_deadline_uses_weekday_and_weekend_times);
    RUN_TEST(test_goe_slots_needed_includes_buffer);
    RUN_TEST(test_goe_plan_picks_cheapest_and_prefers_known_prices);
    RUN_TEST(test_goe_fuse_gate_waits_for_lasting_headroom);
    RUN_TEST(test_goe_history_accumulates_energy_per_slot);
    RUN_TEST(test_goe_history_handles_new_session_and_gaps);
    RUN_TEST(test_goe_choose_current_prefers_slow_charging);
    RUN_TEST(test_goe_top_up_is_finite_slow_and_never_overdue);
    RUN_TEST(test_tesla_estimator_tracks_delivered_energy);
    RUN_TEST(test_tesla_estimator_learns_only_from_trusted_samples);
    RUN_TEST(test_tesla_recovery_has_two_hour_deadline);
    RUN_TEST(test_goe_history_ignores_counter_dip_on_resume);
    RUN_TEST(test_goe_history_slot_can_be_corrected);
    RUN_TEST(test_goe_daily_resets_day_on_reuse);
    RUN_TEST(test_goe_fuse_gate_resumes_with_room_for_six_amps);
    RUN_TEST(test_goe_car_done_stays_latched_while_charging_is_withheld);
    RUN_TEST(test_goe_car_done_clears_when_car_draws_again);
    return UNITY_END();
}
