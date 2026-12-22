#pragma once

#include "assetd/asset.hpp"

#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace assetd {

/// Owns every asset in the fleet.
///
/// Assets are held as std::unique_ptr<Asset>:
///   * the registry is the single owner, and the type says so;
///   * the pointer gives polymorphism (a Pump stored as an Asset, without slicing);
///   * assets stay at a fixed address when the map rehashes, so the Asset& that add()
///     returns, and the pointers find() hands out, remain valid as the fleet grows.
///
/// Because unique_ptr cannot be copied, neither can the registry; it can only be moved.
class AssetRegistry {
public:
    AssetRegistry() = default;
    AssetRegistry(const AssetRegistry&) = delete;
    AssetRegistry& operator=(const AssetRegistry&) = delete;
    AssetRegistry(AssetRegistry&&) = default;
    AssetRegistry& operator=(AssetRegistry&&) = default;
    ~AssetRegistry() = default;

    /// Takes ownership. Throws std::invalid_argument for a null pointer or a duplicate id;
    /// in that case the asset is destroyed by the unique_ptr, so nothing leaks.
    Asset& add(std::unique_ptr<Asset> asset);

    [[nodiscard]] Asset* find(const std::string& id) noexcept;
    [[nodiscard]] const Asset* find(const std::string& id) const noexcept;
    [[nodiscard]] bool contains(const std::string& id) const noexcept;
    [[nodiscard]] std::size_t size() const noexcept { return assets_.size(); }

    /// Non-owning view of every asset, ordered by id for stable output.
    [[nodiscard]] std::vector<const Asset*> sorted() const;

private:
    std::unordered_map<std::string, std::unique_ptr<Asset>> assets_;
};

/// Reads an inventory CSV with the header
///   id,type,name,location,pm_interval_hours,last_service
/// Configuration errors are fatal: a bad row throws std::runtime_error naming the file and
/// line. (Bad sensor readings, by contrast, are counted and skipped.)
[[nodiscard]] AssetRegistry load_inventory(const std::filesystem::path& path, std::size_t window_size);

}  // namespace assetd
