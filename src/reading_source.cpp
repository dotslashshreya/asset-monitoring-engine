#include "assetd/reading_source.hpp"

#include "assetd/asset_registry.hpp"
#include "assetd/csv.hpp"

#include <algorithm>
#include <fstream>
#include <stdexcept>
#include <utility>

namespace assetd {

std::optional<SensorReading> parse_reading(std::string_view line, std::string* error) {
    const auto fail = [error](std::string message) -> std::optional<SensorReading> {
        if (error != nullptr) {
            *error = std::move(message);
        }
        return std::nullopt;
    };

    const std::vector<std::string> fields = split_csv_line(line);
    if (fields.size() != 4) {
        return fail("expected 4 fields (timestamp,asset_id,metric,value), got " +
                    std::to_string(fields.size()));
    }

    const auto timestamp = parse_time(trim(fields[0]));
    if (!timestamp) {
        return fail("bad timestamp '" + fields[0] + "'");
    }
    const std::string_view asset_id = trim(fields[1]);
    const std::string_view metric = trim(fields[2]);
    if (asset_id.empty() || metric.empty()) {
        return fail("asset_id and metric must not be empty");
    }
    const auto value = parse_double(trim(fields[3]));
    if (!value) {
        return fail("bad value '" + fields[3] + "'");
    }
    return SensorReading{*timestamp, std::string(asset_id), std::string(metric), *value};
}

// ---------------------------------------------------------------- CsvReadingSource

CsvReadingSource::CsvReadingSource(const std::filesystem::path& path) {
    auto file = std::make_unique<std::ifstream>(path);
    if (!*file) {
        throw std::runtime_error("cannot open sensor feed '" + path.string() + "'");
    }
    in_ = std::move(file);
}

CsvReadingSource::CsvReadingSource(std::unique_ptr<std::istream> in) : in_(std::move(in)) {
    if (!in_) {
        throw std::invalid_argument("CsvReadingSource needs a stream");
    }
}

std::optional<SensorReading> CsvReadingSource::next() {
    std::string line;
    while (std::getline(*in_, line)) {
        ++line_no_;
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const std::string_view row = trim(line);
        if (row.empty() || row.front() == '#') {
            continue;
        }
        if (!header_checked_) {
            header_checked_ = true;
            if (row.starts_with("timestamp")) {
                continue;
            }
        }

        std::string error;
        if (auto reading = parse_reading(row, &error)) {
            return reading;
        }
        ++malformed_;
        if (problems_.size() < kMaxProblemsKept) {
            problems_.push_back({line_no_, std::move(error)});
        }
    }
    return std::nullopt;
}

// ---------------------------------------------------------------- SimulatedReadingSource

namespace {

struct MetricProfile {
    std::string_view metric;
    double baseline;
    double noise;
    double fault_target;
};

// Healthy baseline, noise (standard deviation) and where a fault drifts each metric.
constexpr MetricProfile kProfiles[] = {
    {"vibration_mm_s", 2.0, 0.25, 9.0},
    {"discharge_pressure_bar", 3.2, 0.10, 1.0},
    {"bearing_temp_c", 55.0, 1.5, 88.0},
    {"supply_air_temp_c", 13.0, 0.4, 20.5},
    {"filter_dp_pa", 140.0, 8.0, 420.0},
    {"compressor_current_a", 24.0, 0.8, 34.5},
    {"door_cycle_ms", 3000.0, 120.0, 6500.0},
    {"leveling_error_mm", 0.0, 1.2, 9.0},
    {"motor_temp_c", 60.0, 1.5, 92.0},
};

MetricProfile profile_for(std::string_view metric) {
    for (const MetricProfile& p : kProfiles) {
        if (p.metric == metric) {
            return p;
        }
    }
    return {metric, 0.0, 1.0, 10.0};
}

}  // namespace

SimulatedReadingSource::SimulatedReadingSource(const AssetRegistry& registry,
                                               SimulationOptions options)
    : options_(options), rng_(options.seed) {
    if (options_.interval <= std::chrono::minutes::zero()) {
        throw std::invalid_argument("simulation interval must be positive");
    }

    std::bernoulli_distribution develops_fault(std::clamp(options_.fault_probability, 0.0, 1.0));
    const std::size_t rounds = std::max<std::size_t>(options_.rounds, 1);
    std::uniform_int_distribution<std::size_t> onset(0, rounds * 3 / 5);
    const std::size_t ramp = std::max<std::size_t>(4, rounds / 4);

    for (const Asset* asset : registry.sorted()) {  // sorted: same order on every run
        const auto metrics = asset->metrics();
        const std::size_t first = channels_.size();
        for (const std::string_view metric : metrics) {
            const MetricProfile p = profile_for(metric);
            channels_.push_back({asset->id(), std::string(metric), p.baseline, p.noise,
                                 p.fault_target, false, 0, 1});
        }
        if (!metrics.empty() && develops_fault(rng_)) {
            std::uniform_int_distribution<std::size_t> pick(0, metrics.size() - 1);
            Channel& c = channels_[first + pick(rng_)];
            c.faulty = true;
            c.fault_onset = onset(rng_);
            c.fault_ramp = ramp;
        }
    }
}

std::optional<SensorReading> SimulatedReadingSource::next() {
    if (channels_.empty() || round_ >= options_.rounds) {
        return std::nullopt;
    }
    const Channel& c = channels_[channel_];

    double value = c.baseline;
    if (c.faulty && round_ >= c.fault_onset) {
        const double progress = std::min(
            1.0, static_cast<double>(round_ - c.fault_onset) / static_cast<double>(c.fault_ramp));
        value += (c.fault_target - c.baseline) * progress;
    }
    value += c.noise * unit_noise_(rng_);

    const auto elapsed = options_.interval * static_cast<long long>(round_);
    SensorReading reading{options_.start + std::chrono::duration_cast<std::chrono::seconds>(elapsed),
                          c.asset_id, c.metric, value};

    if (++channel_ == channels_.size()) {
        channel_ = 0;
        ++round_;
    }
    return reading;
}

}  // namespace assetd
