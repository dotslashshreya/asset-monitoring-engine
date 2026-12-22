#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace assetd {

/// Removes leading and trailing spaces and tabs.
[[nodiscard]] std::string_view trim(std::string_view s) noexcept;

/// Splits one CSV line into fields. Double-quoted fields may contain commas, and a
/// doubled quote ("") inside them stands for one quote character.
[[nodiscard]] std::vector<std::string> split_csv_line(std::string_view line);

/// Quotes a field if it contains a comma, quote or newline; otherwise returns it as is.
[[nodiscard]] std::string csv_escape(std::string_view field);

/// Whole-string number parsing: trailing junk, empty input or overflow give nullopt.
[[nodiscard]] std::optional<double> parse_double(std::string_view s) noexcept;
[[nodiscard]] std::optional<std::uint64_t> parse_uint(std::string_view s) noexcept;

}  // namespace assetd
