#include "assetd/asset_registry.hpp"
#include "assetd/assets.hpp"
#include "assetd/reading_source.hpp"

#include "test_support.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

using namespace assetd;
using assetd::test::at;
using assetd::test::info;

TEST(Time, ParsesBothSeparatorsAndOptionalSeconds) {
    const auto a = parse_time("2026-12-01T08:00");
    const auto b = parse_time("2026-12-01 08:00:30");
    ASSERT_TRUE(a && b);
    EXPECT_EQ(*b - *a, std::chrono::seconds{30});
    EXPECT_EQ(format_time(*a), "2026-12-01 08:00");
    EXPECT_EQ(parse_time(format_time(*a)), a) << "format_time output parses back";
}

TEST(Time, RejectsMalformedAndImpossibleTimes) {
    for (const char* bad : {"", "yesterday", "2026-02-30T00:00", "2026-13-01T00:00", "2026-12-01T24:00",
                            "2026-12-01T08:60", "2026-12-01T08:00Z", "2026-12-1T08:00", "2026/12/01T08:00",
                            "+026-12-01T08:00", "2026-12-01T08:00:60"}) {
        EXPECT_EQ(parse_time(bad), std::nullopt) << bad;
    }
    EXPECT_TRUE(parse_time("2028-02-29T00:00").has_value()) << "leap day";
}

TEST(ParseReading, AcceptsAValidLine) {
    const auto r = parse_reading("2026-12-01T08:15, P-101 ,vibration_mm_s, 4.25");
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r->timestamp, at("2026-12-01T08:15"));
    EXPECT_EQ(r->asset_id, "P-101");
    EXPECT_EQ(r->metric, "vibration_mm_s");
    EXPECT_DOUBLE_EQ(r->value, 4.25);
}

TEST(ParseReading, ExplainsWhyALineIsRejected) {
    std::string error;
    EXPECT_FALSE(parse_reading("2026-12-01T08:15,P-101,vibration_mm_s", &error));
    EXPECT_NE(error.find("4 fields"), std::string::npos);
    EXPECT_FALSE(parse_reading("soon,P-101,vibration_mm_s,1", &error));
    EXPECT_NE(error.find("timestamp"), std::string::npos);
    EXPECT_FALSE(parse_reading("2026-12-01T08:15,P-101,vibration_mm_s,high", &error));
    EXPECT_NE(error.find("value"), std::string::npos);
    EXPECT_FALSE(parse_reading("2026-12-01T08:15,,vibration_mm_s,1", &error));
}

TEST(CsvReadingSource, SkipsHeaderCommentsAndBlanksAndCountsBadLines) {
    auto in = std::make_unique<std::istringstream>(
        "timestamp,asset_id,metric,value\r\n"
        "# a comment\r\n"
        "2026-12-01T08:00,P-1,vibration_mm_s,2.0\r\n"
        "\r\n"
        "2026-12-01T08:15,P-1,vibration_mm_s,oops\r\n"
        "2026-12-01T08:30,P-1,vibration_mm_s,2.2\r\n"
        "nonsense\r\n");
    CsvReadingSource source(std::move(in));

    std::vector<SensorReading> readings;
    while (auto r = source.next()) {
        readings.push_back(*r);
    }
    ASSERT_EQ(readings.size(), 2u);
    EXPECT_DOUBLE_EQ(readings[1].value, 2.2);
    EXPECT_EQ(source.malformed(), 2u);
    EXPECT_EQ(source.lines_read(), 7u);
    ASSERT_EQ(source.problems().size(), 2u);
    EXPECT_EQ(source.problems()[0].line, 5u);
    EXPECT_EQ(source.problems()[1].line, 7u);
}

TEST(CsvReadingSource, WorksWithoutAHeader) {
    CsvReadingSource source(std::make_unique<std::istringstream>("2026-12-01T08:00,P-1,vibration_mm_s,2.0\n"));
    EXPECT_TRUE(source.next().has_value());
    EXPECT_FALSE(source.next().has_value());
    EXPECT_EQ(source.malformed(), 0u);
}

TEST(CsvReadingSource, MissingFileThrows) {
    EXPECT_THROW(CsvReadingSource("definitely/not/here.csv"), std::runtime_error);
}

namespace {

AssetRegistry small_fleet() {
    AssetRegistry registry;
    registry.add(std::make_unique<Pump>(info("P-1"), 8));
    registry.add(std::make_unique<HVACUnit>(info("AHU-1"), 8));
    registry.add(std::make_unique<Elevator>(info("ELV-1"), 8));
    return registry;
}

std::vector<SensorReading> drain(ReadingSource& source) {
    std::vector<SensorReading> out;
    while (auto r = source.next()) {
        out.push_back(std::move(*r));
    }
    return out;
}

}  // namespace

TEST(SimulatedReadingSource, EmitsEveryChannelEveryRound) {
    const AssetRegistry registry = small_fleet();
    SimulationOptions options;
    options.rounds = 5;
    options.start = at("2026-12-01T08:00");
    SimulatedReadingSource source(registry, options);
    EXPECT_EQ(source.total(), 5u * 9u);

    const auto readings = drain(source);
    ASSERT_EQ(readings.size(), 45u);
    EXPECT_EQ(readings.front().timestamp, at("2026-12-01T08:00"));
    EXPECT_EQ(readings.back().timestamp, at("2026-12-01T09:00"));

    for (const SensorReading& r : readings) {
        const Asset* asset = registry.find(r.asset_id);
        ASSERT_NE(asset, nullptr);
        const auto metrics = asset->metrics();
        EXPECT_NE(std::find(metrics.begin(), metrics.end(), r.metric), metrics.end()) << r.metric;
    }
}

TEST(SimulatedReadingSource, IsDeterministicForASeed) {
    const AssetRegistry registry = small_fleet();
    SimulationOptions options;
    options.rounds = 20;
    options.seed = 7;
    SimulatedReadingSource first(registry, options);
    SimulatedReadingSource second(registry, options);
    options.seed = 8;
    SimulatedReadingSource other(registry, options);

    const auto a = drain(first);
    const auto b = drain(second);
    const auto c = drain(other);
    ASSERT_EQ(a.size(), b.size());
    bool any_difference = false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        EXPECT_EQ(a[i].value, b[i].value);
        any_difference = any_difference || a[i].value != c[i].value;
    }
    EXPECT_TRUE(any_difference) << "a different seed should give a different feed";
}

TEST(SimulatedReadingSource, FaultsDriftTowardFailure) {
    const AssetRegistry registry = small_fleet();
    SimulationOptions options;
    options.rounds = 200;
    options.fault_probability = 1.0;  // every asset develops a fault
    SimulatedReadingSource source(registry, options);
    const auto readings = drain(source);

    // The last round of each faulty channel sits near its fault target, far from baseline.
    std::set<std::string> drifted;
    for (std::size_t i = readings.size() - 9; i < readings.size(); ++i) {
        const SensorReading& r = readings[i];
        if ((r.metric == "vibration_mm_s" && r.value > 6.0) || (r.metric == "discharge_pressure_bar" && r.value < 1.6) ||
            (r.metric == "bearing_temp_c" && r.value > 80.0) || (r.metric == "supply_air_temp_c" && r.value > 18.0) ||
            (r.metric == "filter_dp_pa" && r.value > 350.0) || (r.metric == "compressor_current_a" && r.value > 32.0) ||
            (r.metric == "door_cycle_ms" && r.value > 5500.0) || (r.metric == "leveling_error_mm" && r.value > 5.0) ||
            (r.metric == "motor_temp_c" && r.value > 85.0)) {
            drifted.insert(r.asset_id);
        }
    }
    EXPECT_EQ(drifted.size(), 3u);
}
