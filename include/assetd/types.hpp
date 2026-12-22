#pragma once

#include "assetd/time.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace assetd {

/// Ordered from least to most urgent, so severities compare with < and >.
enum class Severity : std::uint8_t { Low = 1, Medium, High, Critical };

[[nodiscard]] constexpr std::string_view to_string(Severity s) noexcept {
    switch (s) {
        case Severity::Low: return "LOW";
        case Severity::Medium: return "MEDIUM";
        case Severity::High: return "HIGH";
        case Severity::Critical: return "CRITICAL";
    }
    return "UNKNOWN";
}

/// One sample from one sensor channel of one asset.
struct SensorReading {
    TimePoint timestamp{};
    std::string asset_id;
    std::string metric;
    double value = 0.0;
};

/// Raised when an asset's rules find a new condition, or an existing one gets worse.
struct Alert {
    TimePoint timestamp{};
    std::string asset_id;
    std::string metric;
    double value = 0.0;  // the number the rule judged: the latest reading or the rolling mean
    Severity severity = Severity::Low;
    std::string message;
};

}  // namespace assetd
