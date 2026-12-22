#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <string_view>

namespace assetd {

/// Event time, in UTC seconds. Readings carry their own timestamps and the engine
/// never looks at the wall clock, so every run of the same feed gives the same result.
using TimePoint = std::chrono::sys_seconds;
using Hours = std::chrono::hours;

/// Parses "YYYY-MM-DDTHH:MM" or "YYYY-MM-DDTHH:MM:SS" (a space may replace the 'T').
/// Returns nullopt for anything else, including impossible dates such as Feb 30.
[[nodiscard]] std::optional<TimePoint> parse_time(std::string_view text);

/// Formats as "YYYY-MM-DD HH:MM", which parse_time() accepts back.
[[nodiscard]] std::string format_time(TimePoint tp);

}  // namespace assetd
