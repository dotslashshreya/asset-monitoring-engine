#pragma once

#include "assetd/types.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <istream>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace assetd {

class AssetRegistry;

/// Where sensor readings come from. The engine calls next() from its reader thread only,
/// so an implementation needs no locking as long as it doesn't share state with anything
/// else that runs at the same time.
class ReadingSource {
public:
    virtual ~ReadingSource() = default;

    /// The next reading, or nullopt at the end of the feed.
    virtual std::optional<SensorReading> next() = 0;

protected:
    ReadingSource() = default;
    ReadingSource(const ReadingSource&) = default;
    ReadingSource& operator=(const ReadingSource&) = default;
};

/// Parses one "timestamp,asset_id,metric,value" line. On failure returns nullopt and, if
/// `error` is given, puts the reason there.
[[nodiscard]] std::optional<SensorReading> parse_reading(std::string_view line,
                                                         std::string* error = nullptr);

/// A problem found in the feed, kept for the end-of-run report.
struct FeedProblem {
    std::size_t line;
    std::string message;
};

/// Replays readings from a CSV file. Malformed lines are skipped and counted, not fatal:
/// one bad sample from a field device should not stop monitoring for the whole site.
class CsvReadingSource final : public ReadingSource {
public:
    static constexpr std::size_t kMaxProblemsKept = 20;

    /// Throws std::runtime_error if the file cannot be opened.
    explicit CsvReadingSource(const std::filesystem::path& path);

    /// Reads from any stream; used by tests.
    explicit CsvReadingSource(std::unique_ptr<std::istream> in);

    std::optional<SensorReading> next() override;

    [[nodiscard]] std::size_t lines_read() const noexcept { return line_no_; }
    [[nodiscard]] std::size_t malformed() const noexcept { return malformed_; }
    [[nodiscard]] const std::vector<FeedProblem>& problems() const noexcept { return problems_; }

private:
    std::unique_ptr<std::istream> in_;
    std::size_t line_no_ = 0;
    std::size_t malformed_ = 0;
    bool header_checked_ = false;
    std::vector<FeedProblem> problems_;
};

struct SimulationOptions {
    std::size_t rounds = 96;  // each round, every metric of every asset reports once
    std::chrono::minutes interval{15};
    TimePoint start{};
    std::uint32_t seed = 42;
    double fault_probability = 0.4;  // chance that a given asset develops a fault in the run
};

/// Generates a plausible feed: each channel is noise around a healthy baseline, and some
/// assets develop a fault that drifts one metric toward failure. The same seed gives the
/// same feed on a given standard library.
class SimulatedReadingSource final : public ReadingSource {
public:
    /// Copies everything it needs from the registry here, before any thread starts, so the
    /// reader thread never touches the registry the evaluator thread is updating.
    SimulatedReadingSource(const AssetRegistry& registry, SimulationOptions options);

    std::optional<SensorReading> next() override;

    [[nodiscard]] std::size_t total() const noexcept { return options_.rounds * channels_.size(); }

private:
    struct Channel {
        std::string asset_id;
        std::string metric;
        double baseline = 0.0;
        double noise = 1.0;
        double fault_target = 0.0;
        bool faulty = false;
        std::size_t fault_onset = 0;  // round at which the drift starts
        std::size_t fault_ramp = 1;   // rounds taken to reach fault_target
    };

    SimulationOptions options_;
    std::vector<Channel> channels_;
    std::mt19937 rng_;
    std::normal_distribution<double> unit_noise_{0.0, 1.0};
    std::size_t round_ = 0;
    std::size_t channel_ = 0;
};

}  // namespace assetd
