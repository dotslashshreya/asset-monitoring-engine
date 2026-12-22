#pragma once

#include "assetd/file_handle.hpp"
#include "assetd/types.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace assetd {

enum class WorkOrderType : std::uint8_t { Corrective, Preventive };
enum class WorkOrderEvent : std::uint8_t { Created, Escalated, Completed };

[[nodiscard]] constexpr std::string_view to_string(WorkOrderType t) noexcept {
    return t == WorkOrderType::Corrective ? "corrective" : "preventive";
}

[[nodiscard]] constexpr std::string_view to_string(WorkOrderEvent e) noexcept {
    switch (e) {
        case WorkOrderEvent::Created: return "CREATED";
        case WorkOrderEvent::Escalated: return "ESCALATED";
        case WorkOrderEvent::Completed: return "COMPLETED";
    }
    return "UNKNOWN";
}

struct WorkOrder {
    std::uint64_t id = 0;
    std::string asset_id;
    WorkOrderType type = WorkOrderType::Corrective;
    Severity priority = Severity::Low;
    TimePoint created{};
    TimePoint due{};
    std::string trigger;  // metric that raised it, or "pm" for preventive work
    std::string description;
};

/// "WO-1001"
[[nodiscard]] std::string format_work_order_id(std::uint64_t id);

/// Where the scheduler records work-order events. The scheduler calls record() *before*
/// it changes any in-memory state, so if recording throws, the schedule is left exactly
/// as it was (strong exception guarantee) and the log never misses an order that exists.
class WorkOrderSink {
public:
    virtual ~WorkOrderSink() = default;
    virtual void record(WorkOrderEvent event, const WorkOrder& order) = 0;

protected:
    WorkOrderSink() = default;
    WorkOrderSink(const WorkOrderSink&) = default;
    WorkOrderSink& operator=(const WorkOrderSink&) = default;
};

/// Appends one CSV row per event to a file it owns through FileHandle (RAII).
/// Each row is flushed as it is written, so the log survives the process crashing.
class CsvWorkOrderLog final : public WorkOrderSink {
public:
    static constexpr std::string_view kHeader =
        "event,id,asset_id,type,priority,created,due,trigger,description\n";

    /// Creates (or truncates) the file and writes the header. Throws std::system_error.
    explicit CsvWorkOrderLog(const std::filesystem::path& path);

    void record(WorkOrderEvent event, const WorkOrder& order) override;

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }
    [[nodiscard]] std::size_t rows_written() const noexcept { return rows_; }

private:
    std::filesystem::path path_;
    FileHandle file_;
    std::size_t rows_ = 0;
};

/// Keeps events in memory. Used by tests.
class InMemoryWorkOrderLog final : public WorkOrderSink {
public:
    struct Entry {
        WorkOrderEvent event;
        WorkOrder order;
    };

    void record(WorkOrderEvent event, const WorkOrder& order) override {
        entries_.push_back({event, order});
    }

    [[nodiscard]] const std::vector<Entry>& entries() const noexcept { return entries_; }

private:
    std::vector<Entry> entries_;
};

}  // namespace assetd
