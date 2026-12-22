#include "assetd/scheduler.hpp"

#include "test_support.hpp"

#include <gtest/gtest.h>

#include <stdexcept>
#include <string>
#include <vector>

using namespace assetd;
using assetd::test::at;

namespace {

Alert alert(std::string asset, std::string metric, Severity severity, std::string_view when) {
    return Alert{at(when), std::move(asset), std::move(metric), 1.0, severity, "test alert"};
}

std::vector<std::uint64_t> ids(const std::vector<WorkOrder>& orders) {
    std::vector<std::uint64_t> out;
    for (const WorkOrder& wo : orders) {
        out.push_back(wo.id);
    }
    return out;
}

/// Sink that can be told to fail, to check the scheduler's exception guarantee.
class FlakySink final : public WorkOrderSink {
public:
    bool fail = false;
    std::vector<WorkOrderEvent> events;

    void record(WorkOrderEvent event, const WorkOrder&) override {
        if (fail) {
            throw std::runtime_error("disk full");
        }
        events.push_back(event);
    }
};

}  // namespace

TEST(Scheduler, CorrectiveDueDateFollowsTheResponsePolicy) {
    InMemoryWorkOrderLog log;
    MaintenanceScheduler scheduler(log);

    const auto critical = scheduler.raise_corrective(alert("P-1", "vibration_mm_s", Severity::Critical, "2026-12-01T08:00"));
    const auto medium = scheduler.raise_corrective(alert("P-2", "vibration_mm_s", Severity::Medium, "2026-12-01T08:00"));

    EXPECT_EQ(critical.outcome, MaintenanceScheduler::Outcome::Created);
    EXPECT_EQ(critical.order.id, 1001u);
    EXPECT_EQ(critical.order.due, at("2026-12-01T09:00"));
    EXPECT_EQ(critical.order.type, WorkOrderType::Corrective);
    EXPECT_EQ(medium.order.id, 1002u);
    EXPECT_EQ(medium.order.due, at("2026-12-04T08:00"));
    ASSERT_EQ(log.entries().size(), 2u);
    EXPECT_EQ(log.entries()[0].event, WorkOrderEvent::Created);
}

TEST(Scheduler, BacklogIsEarliestDeadlineFirstWithSeverityBreakingTies) {
    InMemoryWorkOrderLog log;
    MaintenanceScheduler scheduler(log);

    // due 12-08 08:00
    scheduler.raise_corrective(alert("A", "m", Severity::Low, "2026-12-01T08:00"));         // 1001
    // due 12-02 08:00
    scheduler.raise_corrective(alert("B", "m", Severity::High, "2026-12-01T08:00"));        // 1002
    // due 12-02 08:00 as well, but more severe
    scheduler.raise_corrective(alert("C", "m", Severity::Critical, "2026-12-02T07:00"));    // 1003
    // due 12-02 08:00, same severity as 1002 but newer
    scheduler.raise_corrective(alert("D", "m", Severity::High, "2026-12-01T08:00"));        // 1004
    // due 12-01 09:00
    scheduler.raise_corrective(alert("E", "m", Severity::Critical, "2026-12-01T08:00"));    // 1005

    EXPECT_EQ(ids(scheduler.backlog()), (std::vector<std::uint64_t>{1005, 1003, 1002, 1004, 1001}));
}

TEST(Scheduler, EscalationUpdatesTheOpenOrderInsteadOfOpeningAnother) {
    InMemoryWorkOrderLog log;
    MaintenanceScheduler scheduler(log);
    scheduler.raise_corrective(alert("P-1", "vibration_mm_s", Severity::Low, "2026-12-01T08:00"));
    scheduler.raise_corrective(alert("P-9", "vibration_mm_s", Severity::Medium, "2026-12-01T08:00"));

    const auto result = scheduler.raise_corrective(alert("P-1", "vibration_mm_s", Severity::High, "2026-12-01T10:00"));
    EXPECT_EQ(result.outcome, MaintenanceScheduler::Outcome::Escalated);
    EXPECT_EQ(result.order.id, 1001u);
    EXPECT_EQ(result.order.priority, Severity::High);
    EXPECT_EQ(result.order.due, at("2026-12-02T10:00"));
    EXPECT_EQ(result.order.created, at("2026-12-01T08:00")) << "creation time is kept";

    // The stale heap entry for the old priority must not show up as a second order.
    const auto backlog = scheduler.backlog();
    EXPECT_EQ(ids(backlog), (std::vector<std::uint64_t>{1001, 1002}));
    EXPECT_EQ(backlog[0].priority, Severity::High);
    ASSERT_EQ(log.entries().size(), 3u);
    EXPECT_EQ(log.entries()[2].event, WorkOrderEvent::Escalated);
}

TEST(Scheduler, EscalationNeverPushesTheDueDateLater) {
    InMemoryWorkOrderLog log;
    MaintenanceScheduler scheduler(log, ResponsePolicy{Hours{1}, Hours{48}, Hours{4}, Hours{168}});
    scheduler.raise_corrective(alert("P-1", "m", Severity::Medium, "2026-12-01T08:00"));  // due 12:00
    const auto result = scheduler.raise_corrective(alert("P-1", "m", Severity::High, "2026-12-01T09:00"));
    EXPECT_EQ(result.order.due, at("2026-12-01T12:00"));
}

TEST(Scheduler, SameOrMilderAlertIsADuplicate) {
    InMemoryWorkOrderLog log;
    MaintenanceScheduler scheduler(log);
    scheduler.raise_corrective(alert("P-1", "m", Severity::High, "2026-12-01T08:00"));
    EXPECT_EQ(scheduler.raise_corrective(alert("P-1", "m", Severity::High, "2026-12-01T09:00")).outcome,
              MaintenanceScheduler::Outcome::Duplicate);
    EXPECT_EQ(scheduler.raise_corrective(alert("P-1", "m", Severity::Low, "2026-12-01T09:00")).outcome,
              MaintenanceScheduler::Outcome::Duplicate);
    EXPECT_EQ(scheduler.open_count(), 1u);
    EXPECT_EQ(log.entries().size(), 1u);
}

TEST(Scheduler, DifferentMetricsOnOneAssetAreSeparateOrders) {
    InMemoryWorkOrderLog log;
    MaintenanceScheduler scheduler(log);
    scheduler.raise_corrective(alert("P-1", "vibration_mm_s", Severity::Medium, "2026-12-01T08:00"));
    scheduler.raise_corrective(alert("P-1", "bearing_temp_c", Severity::Medium, "2026-12-01T08:00"));
    EXPECT_EQ(scheduler.open_count(), 2u);
}

TEST(Scheduler, CompletingAnOrderRemovesItAndAllowsANewOne) {
    InMemoryWorkOrderLog log;
    MaintenanceScheduler scheduler(log);
    scheduler.raise_corrective(alert("P-1", "m", Severity::Medium, "2026-12-01T08:00"));
    EXPECT_TRUE(scheduler.complete(1001));
    EXPECT_FALSE(scheduler.complete(1001));
    EXPECT_FALSE(scheduler.complete(4242));
    EXPECT_TRUE(scheduler.backlog().empty());
    EXPECT_EQ(scheduler.find_open(1001), nullptr);

    const auto again = scheduler.raise_corrective(alert("P-1", "m", Severity::Medium, "2026-12-02T08:00"));
    EXPECT_EQ(again.outcome, MaintenanceScheduler::Outcome::Created);
    EXPECT_EQ(again.order.id, 1002u);
}

TEST(Scheduler, ManyEscalationsAndCompletionsKeepTheBacklogConsistent) {
    InMemoryWorkOrderLog log;
    MaintenanceScheduler scheduler(log);
    constexpr int kIssues = 200;
    for (int i = 0; i < kIssues; ++i) {
        scheduler.raise_corrective(alert("A-" + std::to_string(i), "m", Severity::Low, "2026-12-01T08:00"));
    }
    for (const Severity s : {Severity::Medium, Severity::High, Severity::Critical}) {
        for (int i = 0; i < kIssues; ++i) {
            scheduler.raise_corrective(alert("A-" + std::to_string(i), "m", s, "2026-12-01T09:00"));
        }
    }
    for (std::uint64_t id = 1001; id < 1001 + kIssues; id += 2) {
        ASSERT_TRUE(scheduler.complete(id));
    }

    const auto backlog = scheduler.backlog();
    ASSERT_EQ(backlog.size(), static_cast<std::size_t>(kIssues / 2));
    for (std::size_t i = 0; i < backlog.size(); ++i) {
        EXPECT_EQ(backlog[i].priority, Severity::Critical);
        EXPECT_EQ(backlog[i].id % 2, 0u) << "only the even ids remain open";
        if (i > 0) {
            EXPECT_LT(backlog[i - 1].id, backlog[i].id) << "equal due and severity: oldest first";
        }
    }
}

TEST(Scheduler, PmWorkOrderIsCreatedWhenDueAndThePlanRollsForward) {
    InMemoryWorkOrderLog log;
    MaintenanceScheduler scheduler(log);
    scheduler.add_pm_plan({"P-1", "grease bearings", Hours{720}, at("2026-12-01T10:00")});

    EXPECT_TRUE(scheduler.generate_due_pms(at("2026-12-01T09:59")).empty());

    const auto generated = scheduler.generate_due_pms(at("2026-12-01T10:00"));
    ASSERT_EQ(generated.size(), 1u);
    EXPECT_EQ(generated[0].type, WorkOrderType::Preventive);
    EXPECT_EQ(generated[0].due, at("2026-12-01T10:00"));
    EXPECT_EQ(generated[0].description, "grease bearings");
    EXPECT_EQ(generated[0].priority, Severity::Low);

    const auto upcoming = scheduler.upcoming_pms();
    ASSERT_EQ(upcoming.size(), 1u);
    EXPECT_EQ(upcoming[0].next_due, at("2026-12-31T10:00"));
    EXPECT_TRUE(scheduler.generate_due_pms(at("2026-12-01T11:00")).empty()) << "not generated twice";
}

TEST(Scheduler, LeadTimeOpensPmWorkOrdersEarly) {
    InMemoryWorkOrderLog log;
    MaintenanceScheduler scheduler(log);
    scheduler.add_pm_plan({"P-1", "pm", Hours{720}, at("2026-12-03T08:00")});
    EXPECT_TRUE(scheduler.generate_due_pms(at("2026-12-01T07:59"), Hours{48}).empty());
    const auto generated = scheduler.generate_due_pms(at("2026-12-01T08:00"), Hours{48});
    ASSERT_EQ(generated.size(), 1u);
    EXPECT_EQ(generated[0].due, at("2026-12-03T08:00"));
}

TEST(Scheduler, AnAssetFarBehindGetsOnePmNotAPile) {
    InMemoryWorkOrderLog log;
    MaintenanceScheduler scheduler(log);
    scheduler.add_pm_plan({"P-1", "pm", Hours{24}, at("2026-11-01T08:00")});  // 30 days behind
    scheduler.add_pm_plan({"P-2", "pm", Hours{720}, at("2027-01-01T08:00")});  // not due

    const auto generated = scheduler.generate_due_pms(at("2026-12-01T12:00"));
    ASSERT_EQ(generated.size(), 1u);
    EXPECT_EQ(generated[0].asset_id, "P-1");
    EXPECT_EQ(scheduler.upcoming_pms()[0].next_due, at("2026-12-02T08:00"));
}

TEST(Scheduler, RejectsNonPositivePmIntervals) {
    InMemoryWorkOrderLog log;
    MaintenanceScheduler scheduler(log);
    EXPECT_THROW(scheduler.add_pm_plan({"P-1", "pm", Hours{0}, at("2026-12-01T08:00")}), std::invalid_argument);
}

TEST(Scheduler, ASinkFailureLeavesTheScheduleUnchanged) {
    FlakySink sink;
    MaintenanceScheduler scheduler(sink);
    scheduler.add_pm_plan({"P-1", "pm", Hours{720}, at("2026-12-01T08:00")});

    sink.fail = true;
    EXPECT_THROW(scheduler.raise_corrective(alert("P-1", "m", Severity::Medium, "2026-12-01T08:00")), std::runtime_error);
    EXPECT_THROW(scheduler.generate_due_pms(at("2026-12-01T09:00")), std::runtime_error);
    EXPECT_EQ(scheduler.open_count(), 0u);
    EXPECT_EQ(scheduler.upcoming_pms()[0].next_due, at("2026-12-01T08:00")) << "PM plan not advanced";

    sink.fail = false;
    const auto created = scheduler.raise_corrective(alert("P-1", "m", Severity::Medium, "2026-12-01T08:00"));
    EXPECT_EQ(created.order.id, 1001u) << "the failed attempt did not use up an id";

    sink.fail = true;
    EXPECT_THROW(scheduler.raise_corrective(alert("P-1", "m", Severity::Critical, "2026-12-01T09:00")), std::runtime_error);
    EXPECT_EQ(scheduler.find_open(1001)->priority, Severity::Medium) << "escalation rolled back";
    EXPECT_EQ(scheduler.backlog().size(), 1u);
}
