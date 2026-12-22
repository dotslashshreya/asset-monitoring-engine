#pragma once

#include "assetd/types.hpp"
#include "assetd/work_order.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <queue>
#include <string>
#include <unordered_map>
#include <vector>

namespace assetd {

/// How soon a corrective work order is due after its alert, by severity. Folding severity
/// into the due date lets one deadline ordering handle both urgency and age.
struct ResponsePolicy {
    Hours critical{1};
    Hours high{24};
    Hours medium{72};
    Hours low{168};

    [[nodiscard]] Hours for_severity(Severity s) const noexcept;
};

/// A recurring preventive-maintenance plan for one asset.
struct PmPlan {
    std::string asset_id;
    std::string task;
    Hours interval{720};
    TimePoint next_due{};
};

/// Keeps the open work-order backlog in dispatch order and generates preventive work.
///
/// Two std::priority_queues, each with its own comparator:
///   * backlog_: open work orders, earliest due first, then most severe, then oldest.
///   * pm_calendar_: PM plans, earliest next-due first, so checking whether any PM is due
///     costs O(1) instead of a scan over the whole fleet.
///
/// std::priority_queue cannot change an element's priority in place (no decrease-key).
/// When an order escalates, a new heap entry with a higher version is pushed and the old
/// one becomes stale. Stale entries are skipped on the way out and purged when they
/// outnumber live ones ("lazy deletion", the same trick Dijkstra implementations use).
class MaintenanceScheduler {
public:
    enum class Outcome : std::uint8_t { Created, Escalated, Duplicate };

    struct Result {
        Outcome outcome;
        WorkOrder order;  // the created or escalated order, or the existing one for a duplicate
    };

    explicit MaintenanceScheduler(WorkOrderSink& sink, ResponsePolicy policy = {},
                                  std::uint64_t first_id = 1001);

    /// Throws std::invalid_argument if the interval is not positive.
    void add_pm_plan(PmPlan plan);

    /// Opens a corrective work order for an alert. If one is already open for the same asset
    /// and metric, a more severe alert escalates it (higher priority, earlier due date) and
    /// an equal or milder one is reported as a duplicate. If the sink throws, nothing changes.
    Result raise_corrective(const Alert& alert);

    /// Creates work orders for every PM plan whose due time minus `lead_time` has been
    /// reached by `now`, and reschedules each plan one interval later. An asset several
    /// intervals behind gets a single work order, not one per missed interval.
    std::vector<WorkOrder> generate_due_pms(TimePoint now, Hours lead_time = Hours{0});

    /// Closes an open work order. Returns false if no open order has that id.
    bool complete(std::uint64_t id);

    /// Every open work order, in dispatch order.
    [[nodiscard]] std::vector<WorkOrder> backlog() const;

    /// PM plans, soonest first.
    [[nodiscard]] std::vector<PmPlan> upcoming_pms() const;

    [[nodiscard]] std::size_t open_count() const noexcept { return open_.size(); }
    [[nodiscard]] const WorkOrder* find_open(std::uint64_t id) const;

private:
    struct BacklogEntry {
        TimePoint due;
        Severity priority;
        std::uint64_t id;
        std::uint32_t version;
    };

    /// std::priority_queue keeps its "largest" element on top, so the comparator answers
    /// "should a be dispatched *after* b?".
    struct DispatchOrder {
        bool operator()(const BacklogEntry& a, const BacklogEntry& b) const noexcept {
            if (a.due != b.due) {
                return a.due > b.due;  // earlier deadline first
            }
            if (a.priority != b.priority) {
                return a.priority < b.priority;  // then more severe first
            }
            return a.id > b.id;  // then first come, first served
        }
    };

    struct EarliestDueFirst {
        bool operator()(const PmPlan& a, const PmPlan& b) const noexcept {
            if (a.next_due != b.next_due) {
                return a.next_due > b.next_due;
            }
            return a.asset_id > b.asset_id;
        }
    };

    struct OpenOrder {
        WorkOrder order;
        std::uint32_t version = 0;
    };

    static std::string issue_key(const std::string& asset_id, const std::string& trigger);
    [[nodiscard]] bool is_current(const BacklogEntry& entry) const;
    void insert_open(const WorkOrder& order);
    void compact_if_needed();

    WorkOrderSink& sink_;
    ResponsePolicy policy_;
    std::uint64_t next_id_;
    std::priority_queue<BacklogEntry, std::vector<BacklogEntry>, DispatchOrder> backlog_;
    std::priority_queue<PmPlan, std::vector<PmPlan>, EarliestDueFirst> pm_calendar_;
    std::unordered_map<std::uint64_t, OpenOrder> open_;
    std::unordered_map<std::string, std::uint64_t> open_by_issue_;  // "asset/metric" -> id
    std::size_t stale_entries_ = 0;
};

}  // namespace assetd
