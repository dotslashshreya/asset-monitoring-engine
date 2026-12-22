#include "assetd/assets.hpp"
#include "assetd/engine.hpp"

#include "test_support.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace assetd;
using assetd::test::at;
using assetd::test::info;

namespace {

/// Replays a fixed list of readings.
class VectorSource final : public ReadingSource {
public:
    explicit VectorSource(std::vector<SensorReading> readings) : readings_(std::move(readings)) {}

    std::optional<SensorReading> next() override {
        if (index_ >= readings_.size()) {
            return std::nullopt;
        }
        return readings_[index_++];
    }

private:
    std::vector<SensorReading> readings_;
    std::size_t index_ = 0;
};

/// Yields `good` healthy readings, then throws, like a feed whose connection drops.
class FailingSource final : public ReadingSource {
public:
    explicit FailingSource(std::size_t good) : good_(good) {}

    std::optional<SensorReading> next() override {
        if (served_ == good_) {
            throw std::runtime_error("feed connection lost");
        }
        ++served_;
        return SensorReading{at("2026-12-01T08:00"), "P-1", "vibration_mm_s", 2.0};
    }

private:
    std::size_t good_;
    std::size_t served_ = 0;
};

/// Endless feed of readings that trip an alert straight away.
class EndlessCriticalSource final : public ReadingSource {
public:
    std::optional<SensorReading> next() override {
        return SensorReading{at("2026-12-01T08:00"), "P-1", "vibration_mm_s", 50.0};
    }
};

class Recorder final : public EngineObserver {
public:
    std::vector<Alert> alerts;
    std::vector<std::pair<WorkOrderEvent, WorkOrder>> orders;

    void on_alert(const Alert& a) override { alerts.push_back(a); }
    void on_work_order(WorkOrderEvent e, const WorkOrder& wo) override { orders.emplace_back(e, wo); }
};

class ThrowingObserver final : public EngineObserver {
public:
    void on_alert(const Alert&) override { throw std::runtime_error("observer failed"); }
};

/// Vibration readings every 15 minutes, ramping from `from` to `to`.
std::vector<SensorReading> vibration_ramp(const std::string& asset, int count, double from, double to) {
    std::vector<SensorReading> out;
    for (int i = 0; i < count; ++i) {
        const double value = from + (to - from) * i / (count - 1);
        out.push_back({at("2026-12-01T08:00") + std::chrono::minutes{15 * i}, asset,
                       std::string(Pump::kVibration), value});
    }
    return out;
}

struct Fixture {
    AssetRegistry registry;
    InMemoryWorkOrderLog log;
    MaintenanceScheduler scheduler{log};

    Fixture() {
        // last service 2026-11-01 08:00 with a 720 h interval: PM due 2026-12-01 08:00
        registry.add(std::make_unique<Pump>(info("P-1", Hours{720}, "2026-11-01T08:00"), 4));
        registry.add(std::make_unique<Elevator>(info("ELV-1", Hours{720}, "2026-11-15T08:00"), 4));
    }
};

}  // namespace

TEST(Engine, SustainedFaultOpensAndThenEscalatesOneWorkOrder) {
    Fixture f;
    Recorder recorder;
    Engine engine(f.registry, f.scheduler, {}, &recorder);
    for (const SensorReading& r : vibration_ramp("P-1", 24, 2.0, 9.0)) {
        engine.process(r);
    }

    const EngineStats& stats = engine.stats();
    EXPECT_EQ(stats.readings, 24u);
    EXPECT_EQ(stats.alerts, 2u);  // MEDIUM, then HIGH
    EXPECT_EQ(stats.work_orders_created, 1u);
    EXPECT_EQ(stats.work_orders_escalated, 1u);

    ASSERT_EQ(recorder.alerts.size(), 2u);
    EXPECT_EQ(recorder.alerts[0].severity, Severity::Medium);
    EXPECT_EQ(recorder.alerts[1].severity, Severity::High);

    const std::vector<WorkOrder> backlog = f.scheduler.backlog();
    ASSERT_EQ(backlog.size(), 1u);
    EXPECT_EQ(backlog[0].type, WorkOrderType::Corrective);
    EXPECT_EQ(backlog[0].priority, Severity::High);
    EXPECT_EQ(backlog[0].trigger, Pump::kVibration);
}

TEST(Engine, CountsReadingsItCannotUse) {
    Fixture f;
    Engine engine(f.registry, f.scheduler);
    engine.process({at("2026-12-01T08:00"), "GHOST", "vibration_mm_s", 1.0});
    engine.process({at("2026-12-01T08:00"), "P-1", "door_cycle_ms", 1.0});
    engine.process({at("2026-12-01T08:00"), "P-1", "vibration_mm_s", 1.0});
    EXPECT_EQ(engine.stats().unknown_asset, 1u);
    EXPECT_EQ(engine.stats().unknown_metric, 1u);
    EXPECT_EQ(engine.stats().accepted(), 1u);
}

TEST(Engine, GeneratesPreventiveWorkOrdersAsEventTimeAdvances) {
    Fixture f;
    schedule_preventive_maintenance(f.registry, f.scheduler);
    Recorder recorder;
    Engine engine(f.registry, f.scheduler, {}, &recorder);

    engine.process({at("2026-12-01T07:59"), "P-1", "vibration_mm_s", 2.0});
    EXPECT_EQ(engine.stats().pm_generated, 0u);
    engine.process({at("2026-12-01T08:00"), "P-1", "vibration_mm_s", 2.0});
    EXPECT_EQ(engine.stats().pm_generated, 1u);  // P-1, due now
    engine.process({at("2026-12-15T08:00"), "P-1", "vibration_mm_s", 2.0});
    EXPECT_EQ(engine.stats().pm_generated, 2u);  // ELV-1, due 12-15

    ASSERT_EQ(recorder.orders.size(), 2u);
    EXPECT_EQ(recorder.orders[0].second.asset_id, "P-1");
    EXPECT_EQ(recorder.orders[1].second.asset_id, "ELV-1");
    EXPECT_EQ(recorder.orders[1].second.type, WorkOrderType::Preventive);
}

TEST(Engine, ALateReadingDoesNotMoveTimeBackwards) {
    Fixture f;
    Engine engine(f.registry, f.scheduler);
    engine.process({at("2026-12-01T10:00"), "P-1", "vibration_mm_s", 2.0});
    engine.process({at("2026-12-01T09:00"), "P-1", "vibration_mm_s", 2.0});
    EXPECT_EQ(engine.clock(), at("2026-12-01T10:00"));
}

TEST(Engine, RunPipelineMatchesSingleThreadedProcessing) {
    const auto readings = vibration_ramp("P-1", 400, 2.0, 12.0);

    Fixture threaded;
    schedule_preventive_maintenance(threaded.registry, threaded.scheduler);
    EngineOptions options;
    options.queue_capacity = 4;  // tiny, so the reader keeps blocking on a full queue
    Engine pipeline(threaded.registry, threaded.scheduler, options);
    VectorSource source(readings);
    const EngineStats a = pipeline.run(source);

    Fixture serial;
    schedule_preventive_maintenance(serial.registry, serial.scheduler);
    Engine reference(serial.registry, serial.scheduler);
    for (const SensorReading& r : readings) {
        reference.process(r);
    }
    const EngineStats& b = reference.stats();

    EXPECT_EQ(a.readings, 400u);
    EXPECT_EQ(a.readings, b.readings);
    EXPECT_EQ(a.alerts, b.alerts);
    EXPECT_EQ(a.work_orders_created, b.work_orders_created);
    EXPECT_EQ(a.work_orders_escalated, b.work_orders_escalated);
    EXPECT_EQ(a.pm_generated, b.pm_generated);
    EXPECT_EQ(threaded.log.entries().size(), serial.log.entries().size());
}

TEST(Engine, ReaderExceptionIsRethrownAfterQueuedReadingsAreProcessed) {
    Fixture f;
    Engine engine(f.registry, f.scheduler);
    FailingSource source(5);
    EXPECT_THROW(engine.run(source), std::runtime_error);
    EXPECT_EQ(engine.stats().readings, 5u) << "readings queued before the failure are still evaluated";
}

TEST(Engine, EvaluatorExceptionStopsAnEndlessFeedWithoutDeadlock) {
    // The evaluator throws on the first alert while the reader is blocked on a full queue.
    // If the evaluator didn't close the queue, run() would hang here forever.
    Fixture f;
    ThrowingObserver observer;
    EngineOptions options;
    options.queue_capacity = 1;
    Engine engine(f.registry, f.scheduler, options, &observer);
    EndlessCriticalSource source;
    EXPECT_THROW(engine.run(source), std::runtime_error);
}

TEST(Engine, RunsALargeSimulatedFeed) {
    Fixture f;
    schedule_preventive_maintenance(f.registry, f.scheduler);
    SimulationOptions sim;
    sim.rounds = 2000;
    sim.start = at("2026-12-01T08:00");
    sim.fault_probability = 1.0;
    SimulatedReadingSource source(f.registry, sim);

    EngineOptions options;
    options.queue_capacity = 32;
    Engine engine(f.registry, f.scheduler, options);
    const EngineStats stats = engine.run(source);

    EXPECT_EQ(stats.readings, source.total());
    EXPECT_EQ(stats.accepted(), source.total());
    EXPECT_GE(stats.work_orders_created, 2u) << "both assets were given a fault";
    // 2000 rounds of 15 minutes is about 21 days: P-1's PM (due 12-01) and ELV-1's (due 12-15).
    EXPECT_EQ(stats.pm_generated, 2u);
}
