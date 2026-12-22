#include "assetd/scheduler.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace assetd {

namespace {
constexpr std::size_t kCompactThreshold = 64;
}

Hours ResponsePolicy::for_severity(Severity s) const noexcept {
    switch (s) {
        case Severity::Critical: return critical;
        case Severity::High: return high;
        case Severity::Medium: return medium;
        case Severity::Low: return low;
    }
    return low;
}

MaintenanceScheduler::MaintenanceScheduler(WorkOrderSink& sink, ResponsePolicy policy,
                                           std::uint64_t first_id)
    : sink_(sink), policy_(policy), next_id_(first_id) {}

void MaintenanceScheduler::add_pm_plan(PmPlan plan) {
    if (plan.interval <= Hours::zero()) {
        throw std::invalid_argument("PM interval for " + plan.asset_id + " must be positive");
    }
    pm_calendar_.push(std::move(plan));
}

MaintenanceScheduler::Result MaintenanceScheduler::raise_corrective(const Alert& alert) {
    const std::string key = issue_key(alert.asset_id, alert.metric);
    const TimePoint response_due = alert.timestamp + policy_.for_severity(alert.severity);

    if (const auto found = open_by_issue_.find(key); found != open_by_issue_.end()) {
        OpenOrder& existing = open_.at(found->second);
        if (alert.severity <= existing.order.priority) {
            return {Outcome::Duplicate, existing.order};
        }

        WorkOrder updated = existing.order;
        updated.priority = alert.severity;
        updated.due = std::min(existing.order.due, response_due);
        updated.description = alert.message;
        const std::uint32_t version = existing.version + 1;

        sink_.record(WorkOrderEvent::Escalated, updated);  // may throw: nothing changed yet
        backlog_.push({updated.due, updated.priority, updated.id, version});
        existing.order = std::move(updated);
        existing.version = version;
        ++stale_entries_;  // the entry with the previous version is now dead weight
        compact_if_needed();
        return {Outcome::Escalated, existing.order};
    }

    WorkOrder order{next_id_,       alert.asset_id, WorkOrderType::Corrective, alert.severity,
                    alert.timestamp, response_due,  alert.metric,              alert.message};
    sink_.record(WorkOrderEvent::Created, order);  // may throw: the id is not consumed
    ++next_id_;
    insert_open(order);
    return {Outcome::Created, std::move(order)};
}

std::vector<WorkOrder> MaintenanceScheduler::generate_due_pms(TimePoint now, Hours lead_time) {
    std::vector<WorkOrder> generated;
    while (!pm_calendar_.empty() && pm_calendar_.top().next_due - lead_time <= now) {
        PmPlan plan = pm_calendar_.top();  // copy: a heap's top is read-only

        WorkOrder order{next_id_, plan.asset_id, WorkOrderType::Preventive, Severity::Low,
                        now,      plan.next_due, "pm",                      plan.task};
        sink_.record(WorkOrderEvent::Created, order);  // may throw: calendar untouched
        ++next_id_;

        // Fixed-interval schedule. Skip occurrences that are already in the past so an asset
        // that is months behind gets one work order instead of a pile of catch-up orders.
        do {
            plan.next_due += plan.interval;
        } while (plan.next_due - lead_time <= now);

        pm_calendar_.pop();
        pm_calendar_.push(std::move(plan));
        insert_open(order);
        generated.push_back(std::move(order));
    }
    return generated;
}

bool MaintenanceScheduler::complete(std::uint64_t id) {
    const auto it = open_.find(id);
    if (it == open_.end()) {
        return false;
    }
    sink_.record(WorkOrderEvent::Completed, it->second.order);

    const WorkOrder& order = it->second.order;
    if (order.type == WorkOrderType::Corrective) {
        open_by_issue_.erase(issue_key(order.asset_id, order.trigger));
    }
    open_.erase(it);
    ++stale_entries_;  // its heap entry is skipped from now on
    compact_if_needed();
    return true;
}

std::vector<WorkOrder> MaintenanceScheduler::backlog() const {
    auto heap = backlog_;  // pop from a copy: O(n log n), fine for a report
    std::vector<WorkOrder> out;
    out.reserve(open_.size());
    while (!heap.empty()) {
        if (is_current(heap.top())) {
            out.push_back(open_.at(heap.top().id).order);
        }
        heap.pop();
    }
    return out;
}

std::vector<PmPlan> MaintenanceScheduler::upcoming_pms() const {
    auto heap = pm_calendar_;
    std::vector<PmPlan> out;
    out.reserve(heap.size());
    while (!heap.empty()) {
        out.push_back(heap.top());
        heap.pop();
    }
    return out;
}

const WorkOrder* MaintenanceScheduler::find_open(std::uint64_t id) const {
    const auto it = open_.find(id);
    return it == open_.end() ? nullptr : &it->second.order;
}

std::string MaintenanceScheduler::issue_key(const std::string& asset_id, const std::string& trigger) {
    return asset_id + '/' + trigger;
}

bool MaintenanceScheduler::is_current(const BacklogEntry& entry) const {
    const auto it = open_.find(entry.id);
    return it != open_.end() && it->second.version == entry.version;
}

void MaintenanceScheduler::insert_open(const WorkOrder& order) {
    backlog_.push({order.due, order.priority, order.id, 0});
    open_.emplace(order.id, OpenOrder{order, 0});
    if (order.type == WorkOrderType::Corrective) {
        open_by_issue_.emplace(issue_key(order.asset_id, order.trigger), order.id);
    }
}

void MaintenanceScheduler::compact_if_needed() {
    if (stale_entries_ < kCompactThreshold || stale_entries_ * 2 < backlog_.size()) {
        return;
    }
    std::vector<BacklogEntry> live;
    live.reserve(open_.size());
    for (const auto& [id, open] : open_) {
        live.push_back({open.order.due, open.order.priority, id, open.version});
    }
    // Constructing from a vector heapifies in O(n).
    backlog_ = decltype(backlog_)(DispatchOrder{}, std::move(live));
    stale_entries_ = 0;
}

}  // namespace assetd
