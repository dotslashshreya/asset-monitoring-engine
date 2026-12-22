#include "assetd/assets.hpp"

#include "test_support.hpp"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

using namespace assetd;
using assetd::test::at;
using assetd::test::info;

static_assert(std::is_abstract_v<Asset>);
static_assert(std::has_virtual_destructor_v<Asset>);
static_assert(!std::is_copy_constructible_v<Asset> && !std::is_move_constructible_v<Asset>,
              "assets are identity objects: no copies, no slicing");

namespace {

/// Feeds values to one metric, one minute apart, and collects the alerts that come back.
class Feeder {
public:
    explicit Feeder(Asset& asset) : asset_(asset) {}

    std::vector<Alert> feed(const std::string& metric, std::initializer_list<double> values) {
        std::vector<Alert> alerts;
        for (const double v : values) {
            const IngestResult r = asset_.ingest({time_, asset_.id(), metric, v});
            EXPECT_EQ(r.status, IngestStatus::Accepted);
            if (r.alert) {
                alerts.push_back(*r.alert);
            }
            time_ += std::chrono::minutes{1};
        }
        return alerts;
    }

private:
    Asset& asset_;
    TimePoint time_ = at("2026-12-01T08:00");
};

}  // namespace

TEST(Pump, IgnoresASingleVibrationSpike) {
    Pump pump(info("P-1"), 4);
    Feeder f(pump);
    // 9.5 is below the 11 mm/s trip limit, and the full-window mean (3.875) stays below 4.5.
    EXPECT_TRUE(f.feed(std::string(Pump::kVibration), {2.0, 2.0, 2.0, 2.0, 9.5, 2.0, 2.0}).empty());
}

TEST(Pump, IgnoresASpikeWhileTheWindowIsStillFillingUp) {
    // Regression: with only three samples, {2, 2, 9.5} averages exactly 4.5. Trend rules
    // therefore wait for a full window.
    Pump pump(info("P-1"), 4);
    Feeder f(pump);
    EXPECT_TRUE(f.feed(std::string(Pump::kVibration), {2.0, 2.0, 9.5, 2.0}).empty());
}

TEST(Pump, SustainedVibrationRaisesMediumOnceTheWindowIsFull) {
    Pump pump(info("P-1"), 4);
    Feeder f(pump);
    EXPECT_TRUE(f.feed(std::string(Pump::kVibration), {5.0, 5.0, 5.0}).empty()) << "window not full yet";
    const auto alerts = f.feed(std::string(Pump::kVibration), {5.0});
    ASSERT_EQ(alerts.size(), 1u);
    EXPECT_EQ(alerts[0].severity, Severity::Medium);
    EXPECT_EQ(alerts[0].asset_id, "P-1");
    EXPECT_DOUBLE_EQ(alerts[0].value, 5.0);
}

TEST(Pump, EscalatesOnceAndDoesNotRepeat) {
    Pump pump(info("P-1"), 4);
    Feeder f(pump);
    const std::string metric(Pump::kVibration);
    ASSERT_EQ(f.feed(metric, {5.0, 5.0, 5.0, 5.0}).size(), 1u);  // MEDIUM

    // Window means: 5.75, 6.5 (still MEDIUM, suppressed), 7.25 (HIGH), 8.0 (HIGH, suppressed).
    const auto alerts = f.feed(metric, {8.0, 8.0, 8.0, 8.0, 8.0});
    ASSERT_EQ(alerts.size(), 1u);
    EXPECT_EQ(alerts[0].severity, Severity::High);
    EXPECT_EQ(pump.active_severity(metric), Severity::High);
}

TEST(Pump, RecoveryClearsTheConditionSoARelapseAlertsAgain) {
    Pump pump(info("P-1"), 4);
    Feeder f(pump);
    const std::string metric(Pump::kVibration);
    ASSERT_EQ(f.feed(metric, {5.0, 5.0, 5.0, 5.0}).size(), 1u);

    EXPECT_TRUE(f.feed(metric, {1.0}).empty());  // mean 4.0: healthy
    EXPECT_EQ(pump.active_severity(metric), std::nullopt);

    const auto alerts = f.feed(metric, {6.0, 6.0});  // means 4.25, then 4.5
    ASSERT_EQ(alerts.size(), 1u);
    EXPECT_EQ(alerts[0].severity, Severity::Medium);
}

TEST(Pump, VibrationTripIsImmediate) {
    Pump pump(info("P-1"), 8);
    Feeder f(pump);
    const auto alerts = f.feed(std::string(Pump::kVibration), {12.0});
    ASSERT_EQ(alerts.size(), 1u);
    EXPECT_EQ(alerts[0].severity, Severity::Critical);
}

TEST(Pump, LossOfPrimeIsCritical) {
    Pump pump(info("P-1"), 8);
    Feeder f(pump);
    EXPECT_TRUE(f.feed(std::string(Pump::kPressure), {3.1, 3.2}).empty());
    const auto alerts = f.feed(std::string(Pump::kPressure), {0.3});
    ASSERT_EQ(alerts.size(), 1u);
    EXPECT_EQ(alerts[0].severity, Severity::Critical);
}

TEST(Pump, RejectsMetricsItDoesNotHave) {
    Pump pump(info("P-1"), 8);
    const IngestResult r = pump.ingest({at("2026-12-01T08:00"), "P-1", "door_cycle_ms", 3000});
    EXPECT_EQ(r.status, IngestStatus::UnknownMetric);
    EXPECT_FALSE(r.alert.has_value());
    EXPECT_EQ(pump.window("door_cycle_ms"), nullptr);
}

TEST(Asset, KeepsARollingWindowPerMetric) {
    Pump pump(info("P-1"), 3);
    Feeder f(pump);
    f.feed(std::string(Pump::kVibration), {1.0, 2.0, 3.0, 4.0});
    f.feed(std::string(Pump::kBearingTemp), {50.0});

    const RingBuffer<double>* vib = pump.window(std::string(Pump::kVibration));
    ASSERT_NE(vib, nullptr);
    EXPECT_EQ(vib->size(), 3u);
    EXPECT_DOUBLE_EQ(vib->front(), 2.0);
    EXPECT_EQ(pump.window(std::string(Pump::kBearingTemp))->size(), 1u);
}

TEST(Asset, ConstructorValidatesItsInputs) {
    EXPECT_THROW(Pump(info(""), 8), std::invalid_argument);
    EXPECT_THROW(Pump(info("P-1"), 0), std::invalid_argument);
    EXPECT_THROW(Pump(info("P-1", Hours{0}), 8), std::invalid_argument);
}

TEST(HVACUnit, SupplyAirDriftEscalatesFromMediumToHigh) {
    HVACUnit ahu(info("AHU-1"), 4);
    Feeder f(ahu);
    const std::string metric(HVACUnit::kSupplyAirTemp);
    auto alerts = f.feed(metric, {17.0, 17.0, 17.0, 17.0});  // 4 C off the 13 C setpoint
    ASSERT_EQ(alerts.size(), 1u);
    EXPECT_EQ(alerts[0].severity, Severity::Medium);

    alerts = f.feed(metric, {20.0, 20.0, 20.0, 20.0});  // the mean passes 6 C off on the third
    ASSERT_EQ(alerts.size(), 1u);
    EXPECT_EQ(alerts[0].severity, Severity::High);
}

TEST(HVACUnit, TooColdIsAlsoDrift) {
    HVACUnit ahu(info("AHU-1"), 4);
    Feeder f(ahu);
    const auto alerts = f.feed(std::string(HVACUnit::kSupplyAirTemp), {9.0, 9.0, 9.0, 9.0});
    ASSERT_EQ(alerts.size(), 1u);
    EXPECT_EQ(alerts[0].severity, Severity::Medium);
}

TEST(HVACUnit, LoadedFilterIsLowPriority) {
    HVACUnit ahu(info("AHU-1"), 4);
    Feeder f(ahu);
    const auto alerts = f.feed(std::string(HVACUnit::kFilterDp), {260, 260, 260, 260});
    ASSERT_EQ(alerts.size(), 1u);
    EXPECT_EQ(alerts[0].severity, Severity::Low);
}

TEST(HVACUnit, CompressorLockedRotorIsCritical) {
    HVACUnit ahu(info("AHU-1"), 4);
    Feeder f(ahu);
    const auto alerts = f.feed(std::string(HVACUnit::kCompressorCurrent), {38.0});  // 127% of 30 A
    ASSERT_EQ(alerts.size(), 1u);
    EXPECT_EQ(alerts[0].severity, Severity::Critical);
}

TEST(HVACUnit, LimitsAreConfigurable) {
    HvacLimits limits;
    limits.supply_setpoint_c = 18.0;
    HVACUnit ahu(info("AHU-1"), 4, limits);
    Feeder f(ahu);
    EXPECT_TRUE(f.feed(std::string(HVACUnit::kSupplyAirTemp), {18.5, 18.5, 18.5, 18.5}).empty());
}

TEST(Elevator, LevelingIsJudgedByMagnitude) {
    Elevator elv(info("ELV-1"), 4);
    Feeder f(elv);
    const std::string metric(Elevator::kLevelingError);

    // The signed mean is 0 mm; the magnitude mean is 7 mm.
    auto alerts = f.feed(metric, {-7.0, 7.0, -7.0, 7.0});
    ASSERT_EQ(alerts.size(), 1u);
    EXPECT_EQ(alerts[0].severity, Severity::Medium);

    alerts = f.feed(metric, {-14.0});  // undershoot past 13 mm
    ASSERT_EQ(alerts.size(), 1u);
    EXPECT_EQ(alerts[0].severity, Severity::Critical);
}

TEST(Elevator, SlowDoorsRaiseMedium) {
    Elevator elv(info("ELV-1"), 4);
    Feeder f(elv);
    const auto alerts = f.feed(std::string(Elevator::kDoorCycle), {4500, 4500, 4500, 4500});
    ASSERT_EQ(alerts.size(), 1u);
    EXPECT_EQ(alerts[0].severity, Severity::Medium);
}

TEST(MakeAsset, BuildsEachTypeAndRejectsUnknownOnes) {
    const auto pump = make_asset("pump", info("P-1"), 8);
    const auto hvac = make_asset("hvac", info("AHU-1"), 8);
    const auto elevator = make_asset("elevator", info("ELV-1"), 8);
    EXPECT_NE(dynamic_cast<Pump*>(pump.get()), nullptr);
    EXPECT_NE(dynamic_cast<HVACUnit*>(hvac.get()), nullptr);
    EXPECT_NE(dynamic_cast<Elevator*>(elevator.get()), nullptr);
    EXPECT_EQ(hvac->type_name(), "hvac");
    EXPECT_EQ(elevator->metrics().size(), 3u);
    EXPECT_FALSE(pump->pm_checklist().empty());

    EXPECT_THROW((void)make_asset("boiler", info("B-1"), 8), std::invalid_argument);
}

namespace {

/// Test-only asset that reports when its destructor runs.
class ProbeAsset final : public Asset {
public:
    ProbeAsset(AssetInfo i, bool& destroyed) : Asset(std::move(i), 2), destroyed_(destroyed) {}
    ~ProbeAsset() override { destroyed_ = true; }

    std::string_view type_name() const noexcept override { return "probe"; }
    std::span<const std::string_view> metrics() const noexcept override { return kMetrics; }
    std::string_view pm_checklist() const noexcept override { return "probe PM"; }

protected:
    std::optional<Finding> evaluate(std::string_view, const RingBuffer<double>& w) const override {
        if (w.back() > 1.0) {
            return Finding{Severity::Low, w.back(), "probe tripped"};
        }
        return std::nullopt;
    }

private:
    static constexpr std::array<std::string_view, 1> kMetrics{"signal"};
    bool& destroyed_;
};

}  // namespace

TEST(Asset, DeletingThroughABasePointerRunsTheDerivedDestructor) {
    bool destroyed = false;
    std::unique_ptr<Asset> asset = std::make_unique<ProbeAsset>(info("X-1"), destroyed);
    asset.reset();
    EXPECT_TRUE(destroyed);
}

TEST(Asset, NewSubclassesOnlyNeedToSupplyTheirRules) {
    bool destroyed = false;
    ProbeAsset probe(info("X-1"), destroyed);
    const IngestResult r = probe.ingest({at("2026-12-01T08:00"), "X-1", "signal", 2.0});
    ASSERT_TRUE(r.alert.has_value());
    EXPECT_EQ(r.alert->message, "probe tripped");
}
