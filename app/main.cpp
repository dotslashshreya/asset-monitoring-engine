// assetd: replays (or simulates) a sensor feed through the monitoring engine and prints
// alerts as they happen, then the maintenance schedule.
//
//   assetd --feed data/readings.csv
//   assetd --simulate 192 --seed 7

#include "assetd/asset_registry.hpp"
#include "assetd/csv.hpp"
#include "assetd/engine.hpp"
#include "assetd/reading_source.hpp"
#include "assetd/scheduler.hpp"
#include "assetd/work_order.hpp"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <iomanip>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace assetd;

constexpr std::string_view kUsage = R"(usage: assetd [--feed <file> | --simulate <rounds>] [options]

Input (pick one):
  --feed <file>          replay readings from a CSV file (timestamp,asset_id,metric,value)
  --simulate <rounds>    generate readings instead; every metric of every asset reports
                         once per round

Options:
  --assets <file>        asset inventory CSV               (default: data/assets.csv)
  --work-orders <file>   work-order event log to write      (default: work_orders.csv)
  --window <n>           rolling window size per metric     (default: 8)
  --pm-lead-hours <n>    open PM work orders this early     (default: 0)
  --queue <n>            reader-to-evaluator queue capacity (default: 1024)
  --seed <n>             simulator seed                     (default: 42)
  --start <time>         simulator start time               (default: 2026-12-01T08:00)
  --interval-min <n>     simulator sampling interval        (default: 15)
  --quiet                print only the summary and the schedule
  -h, --help             show this help
)";

struct Options {
    std::string feed;
    std::optional<std::size_t> simulate_rounds;
    std::string assets = "data/assets.csv";
    std::string work_orders = "work_orders.csv";
    std::size_t window = 8;
    std::uint64_t pm_lead_hours = 0;
    std::size_t queue = 1024;
    std::uint32_t seed = 42;
    std::string start = "2026-12-01T08:00";
    std::uint64_t interval_min = 15;
    bool quiet = false;
};

struct UsageError {
    std::string message;
};

std::uint64_t positive_number(std::string_view flag, std::string_view text, bool allow_zero = false) {
    const auto value = parse_uint(text);
    if (!value || (!allow_zero && *value == 0)) {
        throw UsageError{std::string(flag) + " needs a " + (allow_zero ? "whole" : "positive") +
                         " number, got '" + std::string(text) + "'"};
    }
    return *value;
}

std::optional<Options> parse_args(int argc, char** argv) {
    Options opt;
    const std::vector<std::string_view> args(argv + 1, argv + argc);
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view flag = args[i];
        const auto value = [&]() -> std::string_view {
            if (i + 1 >= args.size()) {
                throw UsageError{std::string(flag) + " needs a value"};
            }
            return args[++i];
        };

        if (flag == "-h" || flag == "--help") {
            return std::nullopt;
        } else if (flag == "--feed") {
            opt.feed = value();
        } else if (flag == "--simulate") {
            opt.simulate_rounds = positive_number(flag, value());
        } else if (flag == "--assets") {
            opt.assets = value();
        } else if (flag == "--work-orders") {
            opt.work_orders = value();
        } else if (flag == "--window") {
            opt.window = positive_number(flag, value());
        } else if (flag == "--pm-lead-hours") {
            opt.pm_lead_hours = positive_number(flag, value(), true);
        } else if (flag == "--queue") {
            opt.queue = positive_number(flag, value());
        } else if (flag == "--seed") {
            opt.seed = static_cast<std::uint32_t>(positive_number(flag, value(), true));
        } else if (flag == "--start") {
            opt.start = value();
        } else if (flag == "--interval-min") {
            opt.interval_min = positive_number(flag, value());
        } else if (flag == "--quiet") {
            opt.quiet = true;
        } else {
            throw UsageError{"unknown option '" + std::string(flag) + "'"};
        }
    }
    if (opt.feed.empty() == !opt.simulate_rounds.has_value()) {
        throw UsageError{"give exactly one of --feed <file> or --simulate <rounds>"};
    }
    return opt;
}

std::string clip(std::string_view text, std::size_t width) {
    if (text.size() <= width) {
        return std::string(text);
    }
    return std::string(text.substr(0, width - 3)) + "...";
}

/// Prints events as the evaluator thread produces them. Only that thread writes to stdout
/// while the pipeline runs, so lines never interleave.
class ConsoleReporter final : public EngineObserver {
public:
    void on_alert(const Alert& a) override {
        std::cout << format_time(a.timestamp) << "  " << std::left << std::setw(9)
                  << to_string(a.severity) << std::setw(7) << a.asset_id << a.message << '\n';
    }

    void on_work_order(WorkOrderEvent event, const WorkOrder& wo) override {
        if (wo.type == WorkOrderType::Preventive) {
            std::cout << format_time(wo.created) << "  " << std::left << std::setw(9) << "PM"
                      << std::setw(7) << wo.asset_id << format_work_order_id(wo.id)
                      << " opened, due " << format_time(wo.due) << ": " << wo.description << '\n';
            return;
        }
        std::cout << std::string(34, ' ') << "-> " << format_work_order_id(wo.id)
                  << (event == WorkOrderEvent::Escalated ? " escalated to " : " opened as ")
                  << to_string(wo.priority) << ", due " << format_time(wo.due) << '\n';
    }
};

void print_summary(const EngineStats& stats, const CsvReadingSource* csv, const CsvWorkOrderLog& log) {
    std::cout << "\nSummary\n";
    std::cout << "  readings      " << stats.accepted() << " accepted";
    if (csv != nullptr) {
        std::cout << ", " << csv->malformed() << " malformed";
    }
    std::cout << ", " << stats.unknown_asset << " unknown asset, " << stats.unknown_metric
              << " unknown metric\n";
    std::cout << "  alerts        " << stats.alerts << '\n';
    std::cout << "  work orders   " << stats.work_orders_created << " corrective opened, "
              << stats.work_orders_escalated << " escalated, " << stats.duplicates_suppressed
              << " duplicate alerts folded in, " << stats.pm_generated << " preventive\n";
    std::cout << "  event log     " << log.path().string() << " (" << log.rows_written() << " rows)\n";

    if (csv != nullptr && !csv->problems().empty()) {
        std::cout << "\nSkipped feed lines\n";
        for (const FeedProblem& p : csv->problems()) {
            std::cout << "  line " << std::setw(5) << std::left << p.line << ' ' << p.message << '\n';
        }
    }
}

void print_schedule(const MaintenanceScheduler& scheduler, std::optional<TimePoint> now) {
    const std::vector<WorkOrder> backlog = scheduler.backlog();
    std::cout << "\nMaintenance schedule: " << backlog.size()
              << " open work orders in dispatch order (earliest due, then most severe)\n";
    std::cout << "  " << std::left << std::setw(9) << "WO" << std::setw(18) << "DUE" << std::setw(9)
              << "STATUS" << std::setw(10) << "PRIORITY" << std::setw(7) << "ASSET" << std::setw(12)
              << "TYPE" << "DESCRIPTION\n";
    for (const WorkOrder& wo : backlog) {
        const bool overdue = now && wo.due < *now;
        std::cout << "  " << std::setw(9) << format_work_order_id(wo.id) << std::setw(18)
                  << format_time(wo.due) << std::setw(9) << (overdue ? "OVERDUE" : "open")
                  << std::setw(10) << to_string(wo.priority) << std::setw(7) << wo.asset_id
                  << std::setw(12) << to_string(wo.type) << clip(wo.description, 70) << '\n';
    }

    std::cout << "\nUpcoming preventive maintenance\n";
    std::cout << "  " << std::setw(7) << "ASSET" << std::setw(18) << "NEXT DUE" << "EVERY\n";
    for (const PmPlan& plan : scheduler.upcoming_pms()) {
        std::cout << "  " << std::setw(7) << plan.asset_id << std::setw(18) << format_time(plan.next_due)
                  << plan.interval.count() << " h\n";
    }
}

int run(const Options& opt) {
    AssetRegistry registry = load_inventory(opt.assets, opt.window);

    // Open the input before creating the log, so a mistyped --feed path fails without
    // truncating the previous run's work-order file.
    std::unique_ptr<ReadingSource> source;
    const CsvReadingSource* csv = nullptr;
    if (opt.simulate_rounds) {
        const auto start = parse_time(opt.start);
        if (!start) {
            throw UsageError{"--start must look like 2026-12-01T08:00"};
        }
        SimulationOptions sim;
        sim.rounds = *opt.simulate_rounds;
        sim.seed = opt.seed;
        sim.start = *start;
        sim.interval = std::chrono::minutes{static_cast<std::chrono::minutes::rep>(opt.interval_min)};
        source = std::make_unique<SimulatedReadingSource>(registry, sim);
    } else {
        auto file_source = std::make_unique<CsvReadingSource>(opt.feed);
        csv = file_source.get();
        source = std::move(file_source);
    }

    CsvWorkOrderLog log(opt.work_orders);
    MaintenanceScheduler scheduler(log);
    schedule_preventive_maintenance(registry, scheduler);

    std::cout << "assetd: " << registry.size() << " assets from " << opt.assets << ", "
              << (csv != nullptr ? "feed " + opt.feed
                                 : "simulating " + std::to_string(*opt.simulate_rounds) +
                                       " rounds (seed " + std::to_string(opt.seed) + ")")
              << ", window " << opt.window << "\n\n";

    ConsoleReporter reporter;
    EngineOptions engine_options;
    engine_options.queue_capacity = opt.queue;
    engine_options.pm_lead_time = Hours{static_cast<Hours::rep>(opt.pm_lead_hours)};
    Engine engine(registry, scheduler, engine_options, opt.quiet ? nullptr : &reporter);

    const EngineStats stats = engine.run(*source);

    print_summary(stats, csv, log);
    print_schedule(scheduler, engine.clock());
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        const std::optional<Options> options = parse_args(argc, argv);
        if (!options) {
            std::cout << kUsage;
            return 0;
        }
        return run(*options);
    } catch (const UsageError& e) {
        std::cerr << "assetd: " << e.message << "\n\n" << kUsage;
        return 2;
    } catch (const std::exception& e) {
        std::cerr << "assetd: error: " << e.what() << '\n';
        return 1;
    }
}
