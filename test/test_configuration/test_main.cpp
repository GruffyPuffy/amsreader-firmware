/**
 * @copyright Utilitech AS 2023-2026
 * License: Fair Source
 */

#include <unity.h>

#include "AmsConfiguration.h"
#include "GoECharger.h"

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
    TEST_ASSERT_EQUAL_UINT8(16, goe.maxCurrent);
    TEST_ASSERT_EQUAL_UINT8(2, goe.safetyMargin);
    TEST_ASSERT_TRUE(goe.pauseBelowMinimum);
    TEST_ASSERT_FALSE(goe.peakLimitEnabled);
    TEST_ASSERT_EQUAL_UINT16(8000, goe.peakLimit);
    strcpy(goe.host, "http://charger.local/path");
    goe.enabled = true;
    goe.port = 0;
    goe.maxCurrent = 99;
    goe.pauseBelowMinimum = false;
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
    TEST_ASSERT_EQUAL_UINT8(16, saved.maxCurrent);
    TEST_ASSERT_FALSE(saved.pauseBelowMinimum);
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
    return UNITY_END();
}
