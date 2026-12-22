#include "assetd/asset.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>
#include <utility>

namespace assetd {

Asset::Asset(AssetInfo info, std::size_t window_size)
    : info_(std::move(info)), window_size_(window_size) {
    if (info_.id.empty()) {
        throw std::invalid_argument("asset id must not be empty");
    }
    if (window_size_ == 0) {
        throw std::invalid_argument("asset " + info_.id + ": rolling window size must be at least 1");
    }
    if (info_.pm_interval <= Hours::zero()) {
        throw std::invalid_argument("asset " + info_.id + ": PM interval must be positive");
    }
}

IngestResult Asset::ingest(const SensorReading& reading) {
    if (!supports(reading.metric)) {
        return {IngestStatus::UnknownMetric, std::nullopt};
    }

    auto [it, inserted] = windows_.try_emplace(reading.metric, window_size_);
    RingBuffer<double>& window = it->second;
    window.push(reading.value);

    std::optional<Finding> finding = evaluate(reading.metric, window);
    if (!finding) {
        active_.erase(reading.metric);  // healthy again: a relapse will alert afresh
        return {};
    }

    const auto active = active_.find(reading.metric);
    if (active != active_.end() && finding->severity <= active->second) {
        return {};  // already raised at this level or higher; don't flood with repeats
    }
    active_.insert_or_assign(reading.metric, finding->severity);

    return {IngestStatus::Accepted,
            Alert{reading.timestamp, info_.id, reading.metric, finding->value, finding->severity,
                  std::move(finding->message)}};
}

const RingBuffer<double>* Asset::window(const std::string& metric) const {
    const auto it = windows_.find(metric);
    return it == windows_.end() ? nullptr : &it->second;
}

std::optional<Severity> Asset::active_severity(const std::string& metric) const {
    const auto it = active_.find(metric);
    if (it == active_.end()) {
        return std::nullopt;
    }
    return it->second;
}

double Asset::mean(const RingBuffer<double>& window) {
    if (window.empty()) {
        return 0.0;
    }
    return std::accumulate(window.begin(), window.end(), 0.0) / static_cast<double>(window.size());
}

double Asset::mean_abs(const RingBuffer<double>& window) {
    if (window.empty()) {
        return 0.0;
    }
    double sum = 0.0;
    for (const double v : window) {
        sum += std::fabs(v);
    }
    return sum / static_cast<double>(window.size());
}

bool Asset::trend_ready(const RingBuffer<double>& window) noexcept { return window.full(); }

bool Asset::supports(std::string_view metric) const {
    const auto known = metrics();
    return std::find(known.begin(), known.end(), metric) != known.end();
}

}  // namespace assetd
