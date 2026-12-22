#pragma once

#include "assetd/ring_buffer.hpp"
#include "assetd/types.hpp"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

namespace assetd {

/// Static facts about an asset, as they appear in the inventory file.
struct AssetInfo {
    std::string id;
    std::string name;
    std::string location;
    Hours pm_interval{720};
    TimePoint last_service{};
};

/// What a rule found when it looked at one metric's window.
struct Finding {
    Severity severity = Severity::Low;
    double value = 0.0;  // the number the rule judged
    std::string message;
};

enum class IngestStatus : std::uint8_t { Accepted, UnknownMetric };

struct IngestResult {
    IngestStatus status = IngestStatus::Accepted;
    std::optional<Alert> alert;  // set only when a condition is new or has escalated
};

/// Abstract base for every monitored asset.
///
/// The base class owns what all assets share: a rolling window per metric and the
/// alert de-duplication state. Subclasses supply only their failure rules through the
/// pure virtual evaluate(). This is the template-method pattern: ingest() is a fixed,
/// non-virtual algorithm that calls the virtual hook in the middle.
class Asset {
public:
    Asset(AssetInfo info, std::size_t window_size);

    /// Virtual because assets are deleted through std::unique_ptr<Asset>. Without it,
    /// destroying a Pump through a base pointer would be undefined behaviour.
    virtual ~Asset() = default;

    // An asset is an identity object owned by the registry. Copying would slice a derived
    // object and duplicate its sensor history, so copy and move are both disabled.
    Asset(const Asset&) = delete;
    Asset& operator=(const Asset&) = delete;
    Asset(Asset&&) = delete;
    Asset& operator=(Asset&&) = delete;

    /// Short type tag as used in the inventory file ("pump", "hvac", "elevator").
    [[nodiscard]] virtual std::string_view type_name() const noexcept = 0;

    /// Sensor channels this asset type understands. Readings for anything else are rejected.
    [[nodiscard]] virtual std::span<const std::string_view> metrics() const noexcept = 0;

    /// Task description for this asset type's preventive-maintenance work orders.
    [[nodiscard]] virtual std::string_view pm_checklist() const noexcept = 0;

    /// Adds the reading to its metric's window and runs the subclass rules. An alert comes
    /// back only when the condition is new or more severe than the one already raised; a
    /// healthy reading clears the condition so that a later relapse alerts again.
    IngestResult ingest(const SensorReading& reading);

    [[nodiscard]] const AssetInfo& info() const noexcept { return info_; }
    [[nodiscard]] const std::string& id() const noexcept { return info_.id; }
    [[nodiscard]] std::size_t window_size() const noexcept { return window_size_; }

    /// The rolling window for a metric, or nullptr if no reading has arrived for it yet.
    [[nodiscard]] const RingBuffer<double>* window(const std::string& metric) const;

    /// Severity of the condition currently raised for a metric, if any.
    [[nodiscard]] std::optional<Severity> active_severity(const std::string& metric) const;

protected:
    /// Subclass rules for one metric. The newest reading is window.back(). Returns the most
    /// severe condition found, or nullopt when the metric looks healthy.
    [[nodiscard]] virtual std::optional<Finding> evaluate(std::string_view metric,
                                                          const RingBuffer<double>& window) const = 0;

    [[nodiscard]] static double mean(const RingBuffer<double>& window);
    [[nodiscard]] static double mean_abs(const RingBuffer<double>& window);

    /// Rolling-mean rules wait for a full window. In a half-empty window one spike carries
    /// too much weight (a 9.5 among three readings of 2 already averages 4.5). Instantaneous
    /// trip limits don't wait, so a genuinely dangerous reading is never delayed.
    [[nodiscard]] static bool trend_ready(const RingBuffer<double>& window) noexcept;

private:
    [[nodiscard]] bool supports(std::string_view metric) const;

    AssetInfo info_;
    std::size_t window_size_;
    // Windows are created on a metric's first reading rather than in the constructor:
    // a base-class constructor cannot call the derived metrics(), because virtual dispatch
    // does not reach the derived class until the derived constructor runs.
    std::unordered_map<std::string, RingBuffer<double>> windows_;
    std::unordered_map<std::string, Severity> active_;
};

}  // namespace assetd
