#pragma once

#include "assetd/asset.hpp"
#include "assetd/time.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

namespace assetd::test {

inline TimePoint at(std::string_view text) {
    const auto tp = parse_time(text);
    if (!tp) {
        throw std::invalid_argument("bad test timestamp: " + std::string(text));
    }
    return *tp;
}

inline AssetInfo info(std::string id, Hours pm_interval = Hours{720},
                      std::string_view last_service = "2026-11-01T08:00") {
    return AssetInfo{std::move(id), "test asset", "lab", pm_interval, at(last_service)};
}

/// A file in the test temp directory, named after the running test, removed on destruction.
class TempFile {
public:
    explicit TempFile(std::string_view suffix) {
        const auto* test = ::testing::UnitTest::GetInstance()->current_test_info();
        path_ = std::filesystem::temp_directory_path() /
                (std::string("assetd_") + test->test_suite_name() + "_" + test->name() +
                 std::string(suffix));
    }
    TempFile(const TempFile&) = delete;
    TempFile& operator=(const TempFile&) = delete;
    ~TempFile() {
        std::error_code ignored;
        std::filesystem::remove(path_, ignored);
    }

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

    void write(std::string_view content) const {
        std::ofstream out(path_, std::ios::binary);
        out << content;
    }

    [[nodiscard]] std::string read() const {
        std::ifstream in(path_, std::ios::binary);
        return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    }

private:
    std::filesystem::path path_;
};

}  // namespace assetd::test
