#include "assetd/asset_registry.hpp"

#include "assetd/assets.hpp"
#include "assetd/csv.hpp"

#include <algorithm>
#include <fstream>
#include <stdexcept>
#include <utility>

namespace assetd {

Asset& AssetRegistry::add(std::unique_ptr<Asset> asset) {
    if (!asset) {
        throw std::invalid_argument("cannot register a null asset");
    }
    const auto [it, inserted] = assets_.try_emplace(asset->id(), std::move(asset));
    if (!inserted) {
        // try_emplace leaves its arguments alone when the key exists, so `asset` still owns
        // the rejected object and frees it as this exception unwinds.
        throw std::invalid_argument("duplicate asset id '" + it->first + "'");
    }
    return *it->second;
}

Asset* AssetRegistry::find(const std::string& id) noexcept {
    const auto it = assets_.find(id);
    return it == assets_.end() ? nullptr : it->second.get();
}

const Asset* AssetRegistry::find(const std::string& id) const noexcept {
    const auto it = assets_.find(id);
    return it == assets_.end() ? nullptr : it->second.get();
}

bool AssetRegistry::contains(const std::string& id) const noexcept { return find(id) != nullptr; }

std::vector<const Asset*> AssetRegistry::sorted() const {
    std::vector<const Asset*> out;
    out.reserve(assets_.size());
    for (const auto& [id, asset] : assets_) {
        out.push_back(asset.get());
    }
    std::sort(out.begin(), out.end(),
              [](const Asset* a, const Asset* b) { return a->id() < b->id(); });
    return out;
}

AssetRegistry load_inventory(const std::filesystem::path& path, std::size_t window_size) {
    std::ifstream in(path);
    if (!in) {
        throw std::runtime_error("cannot open asset inventory '" + path.string() + "'");
    }

    AssetRegistry registry;
    std::string line;
    std::size_t line_no = 0;
    bool first_row = true;

    const auto error = [&](const std::string& message) {
        return std::runtime_error(path.string() + ":" + std::to_string(line_no) + ": " + message);
    };

    while (std::getline(in, line)) {
        ++line_no;
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();  // tolerate files saved with Windows line endings
        }
        const std::string_view row = trim(line);
        if (row.empty() || row.front() == '#') {
            continue;
        }
        if (first_row) {
            first_row = false;
            if (row.starts_with("id,")) {
                continue;  // header
            }
        }

        const std::vector<std::string> fields = split_csv_line(row);
        if (fields.size() != 6) {
            throw error("expected 6 fields (id,type,name,location,pm_interval_hours,last_service), got " +
                        std::to_string(fields.size()));
        }
        const auto interval = parse_uint(trim(fields[4]));
        if (!interval || *interval == 0) {
            throw error("pm_interval_hours must be a positive whole number");
        }
        const auto last_service = parse_time(trim(fields[5]));
        if (!last_service) {
            throw error("last_service must look like 2026-11-20T08:00");
        }

        AssetInfo info{std::string(trim(fields[0])), std::string(trim(fields[2])),
                       std::string(trim(fields[3])), Hours{static_cast<Hours::rep>(*interval)},
                       *last_service};
        try {
            registry.add(make_asset(trim(fields[1]), std::move(info), window_size));
        } catch (const std::invalid_argument& e) {
            throw error(e.what());
        }
    }

    if (registry.size() == 0) {
        throw std::runtime_error("asset inventory '" + path.string() + "' lists no assets");
    }
    return registry;
}

}  // namespace assetd
