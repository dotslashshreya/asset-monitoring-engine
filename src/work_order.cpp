#include "assetd/work_order.hpp"

#include "assetd/csv.hpp"

namespace assetd {

std::string format_work_order_id(std::uint64_t id) { return "WO-" + std::to_string(id); }

CsvWorkOrderLog::CsvWorkOrderLog(const std::filesystem::path& path)
    : path_(path), file_(path, "w") {
    // If either call throws, the constructor fails. file_ is already fully constructed, so
    // its destructor still runs during unwinding and the file is closed: no leak.
    file_.write(kHeader);
    file_.flush();
}

void CsvWorkOrderLog::record(WorkOrderEvent event, const WorkOrder& o) {
    // Build the whole row before touching the file: if building it throws (bad_alloc),
    // nothing has been written and no half row is left behind.
    std::string row;
    row.reserve(128 + o.description.size());
    row += to_string(event);
    row += ',';
    row += format_work_order_id(o.id);
    row += ',';
    row += csv_escape(o.asset_id);
    row += ',';
    row += to_string(o.type);
    row += ',';
    row += to_string(o.priority);
    row += ',';
    row += format_time(o.created);
    row += ',';
    row += format_time(o.due);
    row += ',';
    row += csv_escape(o.trigger);
    row += ',';
    row += csv_escape(o.description);
    row += '\n';

    file_.write(row);
    file_.flush();
    ++rows_;
}

}  // namespace assetd
