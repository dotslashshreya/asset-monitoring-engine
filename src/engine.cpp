#include "assetd/engine.hpp"

#include "assetd/blocking_queue.hpp"

#include <exception>
#include <thread>
#include <utility>

namespace assetd {

Engine::Engine(AssetRegistry& registry, MaintenanceScheduler& scheduler, EngineOptions options,
               EngineObserver* observer)
    : registry_(registry), scheduler_(scheduler), options_(options), observer_(observer) {}

EngineStats Engine::run(ReadingSource& source) {
    BlockingQueue<SensorReading> queue(options_.queue_capacity);
    // Each thread parks its exception here; the main thread rethrows after joining.
    // The join is what makes these writes visible to the main thread.
    std::exception_ptr reader_error;
    std::exception_ptr evaluator_error;

    // std::jthread joins in its destructor. A plain std::thread that is still joinable when
    // destroyed calls std::terminate, which is easy to hit on an exception path.
    std::jthread evaluator([&] {
        try {
            while (std::optional<SensorReading> reading = queue.pop()) {
                process(*reading);
            }
        } catch (...) {
            evaluator_error = std::current_exception();
            queue.close();  // a reader blocked on a full queue would otherwise wait forever
        }
    });

    try {
        std::jthread reader([&] {
            try {
                while (std::optional<SensorReading> reading = source.next()) {
                    if (!queue.push(std::move(*reading))) {
                        break;  // queue closed: the evaluator has failed
                    }
                }
            } catch (...) {
                reader_error = std::current_exception();
            }
            queue.close();  // end of feed: the evaluator drains what's queued, then stops
        });
    } catch (...) {
        // Starting the reader failed (std::system_error). Close the queue so the evaluator
        // exits and its join, during unwinding, cannot hang.
        queue.close();
        throw;
    }
    // The reader has been joined by now (end of the try block).
    evaluator.join();

    if (reader_error) {
        std::rethrow_exception(reader_error);
    }
    if (evaluator_error) {
        std::rethrow_exception(evaluator_error);
    }
    return stats_;
}

void Engine::process(const SensorReading& reading) {
    ++stats_.readings;

    Asset* asset = registry_.find(reading.asset_id);
    if (asset == nullptr) {
        ++stats_.unknown_asset;
        return;
    }
    advance_clock(reading.timestamp);

    IngestResult result = asset->ingest(reading);
    if (result.status == IngestStatus::UnknownMetric) {
        ++stats_.unknown_metric;
        return;
    }
    if (!result.alert) {
        return;
    }

    ++stats_.alerts;
    if (observer_ != nullptr) {
        observer_->on_alert(*result.alert);
    }

    const MaintenanceScheduler::Result outcome = scheduler_.raise_corrective(*result.alert);
    switch (outcome.outcome) {
        case MaintenanceScheduler::Outcome::Created:
            ++stats_.work_orders_created;
            notify(WorkOrderEvent::Created, outcome.order);
            break;
        case MaintenanceScheduler::Outcome::Escalated:
            ++stats_.work_orders_escalated;
            notify(WorkOrderEvent::Escalated, outcome.order);
            break;
        case MaintenanceScheduler::Outcome::Duplicate:
            ++stats_.duplicates_suppressed;
            break;
    }
}

void Engine::advance_clock(TimePoint t) {
    if (clock_ && t <= *clock_) {
        return;  // a late reading must not move time backwards
    }
    clock_ = t;
    for (const WorkOrder& order : scheduler_.generate_due_pms(t, options_.pm_lead_time)) {
        ++stats_.pm_generated;
        notify(WorkOrderEvent::Created, order);
    }
}

void Engine::notify(WorkOrderEvent event, const WorkOrder& order) {
    if (observer_ != nullptr) {
        observer_->on_work_order(event, order);
    }
}

void schedule_preventive_maintenance(const AssetRegistry& registry, MaintenanceScheduler& scheduler) {
    for (const Asset* asset : registry.sorted()) {
        const AssetInfo& info = asset->info();
        scheduler.add_pm_plan(PmPlan{info.id, std::string(asset->pm_checklist()), info.pm_interval,
                                     info.last_service + info.pm_interval});
    }
}

}  // namespace assetd
