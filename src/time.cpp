#include "assetd/time.hpp"

#include <charconv>
#include <cstdio>

namespace assetd {

namespace {

// Parses exactly `len` decimal digits starting at `pos`.
bool parse_digits(std::string_view s, std::size_t pos, std::size_t len, unsigned& out) {
    if (pos + len > s.size()) {
        return false;
    }
    const char* first = s.data() + pos;
    const char* last = first + len;
    const auto [ptr, ec] = std::from_chars(first, last, out);
    return ec == std::errc{} && ptr == last;
}

}  // namespace

std::optional<TimePoint> parse_time(std::string_view s) {
    if (s.size() != 16 && s.size() != 19) {
        return std::nullopt;
    }
    unsigned y = 0, mo = 0, d = 0, h = 0, mi = 0, sec = 0;
    const bool ok = parse_digits(s, 0, 4, y) && s[4] == '-' && parse_digits(s, 5, 2, mo) &&
                    s[7] == '-' && parse_digits(s, 8, 2, d) && (s[10] == 'T' || s[10] == ' ') &&
                    parse_digits(s, 11, 2, h) && s[13] == ':' && parse_digits(s, 14, 2, mi) &&
                    (s.size() == 16 || (s[16] == ':' && parse_digits(s, 17, 2, sec)));
    if (!ok || h > 23 || mi > 59 || sec > 59) {
        return std::nullopt;
    }

    using namespace std::chrono;
    const year_month_day ymd{year{static_cast<int>(y)}, month{mo}, day{d}};
    if (!ymd.ok()) {
        return std::nullopt;
    }
    TimePoint tp = sys_days{ymd};
    tp += hours{h} + minutes{mi} + seconds{sec};
    return tp;
}

std::string format_time(TimePoint tp) {
    using namespace std::chrono;
    const auto midnight = floor<days>(tp);
    const year_month_day ymd{midnight};
    const hh_mm_ss hms{tp - midnight};

    char buf[64];
    std::snprintf(buf, sizeof buf, "%04d-%02u-%02u %02d:%02d", static_cast<int>(ymd.year()),
                  static_cast<unsigned>(ymd.month()), static_cast<unsigned>(ymd.day()),
                  static_cast<int>(hms.hours().count()), static_cast<int>(hms.minutes().count()));
    return buf;
}

}  // namespace assetd
