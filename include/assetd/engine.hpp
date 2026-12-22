#pragma once

#include "assetd/asset_registry.hpp"
#include "assetd/reading_source.hpp"
#include "assetd/scheduler.hpp"

#include <cstddef>
#include <optional>

namespace assetd {

struct EngineOptions {
    std::size_t queue_capacity = 1024;  // readings buffered between reader and evaluator
    Hours pm_lead_time{0};              // create PM work orders this long before they are due
};

struct EngineStats {
    std::size_t readings = 0;  // taken off the queue, valid or not
    std::size_t unknown_asset = 0;
    std::size_t unknown_metric = 0;
    std::size_t alerts = 0;
    std::size_t work_orders_created = 0;  // corrective
    std::size_t work_orders_escalated = 0;
    std::size_t duplicates_suppressed = 0;
    std::size_t pm_generated = 0;

    [[nodiscard]] std::size_t accepted() const noexcept {
        return readings - unknown_asset - unknown_metric;
    }
};

/// Receives engine events as they happen. Called on the evaluator thread.
class EngineObserver {
public:
    virtual ~EngineObserver() = default;
    virtual void on_alert(const Alert& /*alert*/) {}
    virtual void on_work_order(WorkOrderEvent /*event*/, const WorkOrder& /*order*/) {}

protected:
    EngineObserver() = default;
    EngineObserver(const EngineObserver&) = default;
    EngineObserver& operator=(const EngineObserver&) = default;
};

/// The monitoring-to-work-order loop:
///   reading -> asset rules -> alert -> corrective work order
///   clock advances -> due PM plans -> preventive work orders
///
/// run() splits it over two threads joined by a bounded BlockingQueue: a reader thread that
/// pulls from the ReadingSource (file I/O, parsing) and an evaluator thread that owns all
/// mutable state (assets, scheduler, stats). Only the evaluator touches that state, so it
/// needs no locks; the queue is the one point where the threads meet.
class Engine {
public:
    Engine(AssetRegistry& registry, MaintenanceScheduler& scheduler, EngineOptions options = {},
           EngineObserver* observer = nullptr);

    /// Runs the pipeline until the source is exhausted. An exception thrown on either thread
    /// is rethrown here after both threads have been joined.
    EngineStats run(ReadingSource& source);

    /// One evaluator step. Public so tests can drive the engine without threads.
    void process(const SensorReading& reading);

    [[nodiscard]] const EngineStats& stats() const noexcept { return stats_; }

    /// Latest reading time seen so far; event time never moves backwards.
    [[nodiscard]] std::optional<TimePoint> clock() const noexcept { return clock_; }

private:
    void advance_clock(TimePoint t);
    void notify(WorkOrderEvent event, const WorkOrder& order);

    AssetRegistry& registry_;
    MaintenanceScheduler& scheduler_;
    EngineOptions options_;
    EngineObserver* observer_;
    EngineStats stats_;
    std::optional<TimePoint> clock_;
};

/// Seeds one PM plan per asset: first due one interval after its last service.
void schedule_preventive_maintenance(const AssetRegistry& registry, MaintenanceScheduler& scheduler);

}  // namespace assetd
