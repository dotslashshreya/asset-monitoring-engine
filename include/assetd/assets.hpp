#pragma once

#include "assetd/asset.hpp"

#include <memory>

namespace assetd {

// Limits live at namespace scope rather than nested in each class: a nested struct with
// default member initializers cannot be used as a default argument inside its own class.

/// Centrifugal pump. Vibration limits follow the ISO 10816-3 zone boundaries for a
/// medium-sized machine on a rigid foundation.
struct PumpLimits {
    double vibration_alert_mm_s = 4.5;   // zone B/C: no longer fit for unrestricted running
    double vibration_danger_mm_s = 7.1;  // zone C/D: damage likely
    double vibration_trip_mm_s = 11.0;   // single reading: stop the pump
    double pressure_low_bar = 1.5;       // sustained: cavitation, blockage or wear
    double pressure_loss_bar = 0.5;      // single reading: lost prime or running dry
    double bearing_temp_high_c = 80.0;   // sustained
    double bearing_temp_trip_c = 95.0;   // single reading
};

class Pump final : public Asset {
public:
    static constexpr std::string_view kTypeName = "pump";
    static constexpr std::string_view kVibration = "vibration_mm_s";
    static constexpr std::string_view kPressure = "discharge_pressure_bar";
    static constexpr std::string_view kBearingTemp = "bearing_temp_c";

    Pump(AssetInfo info, std::size_t window_size, PumpLimits limits = {});

    [[nodiscard]] std::string_view type_name() const noexcept override { return kTypeName; }
    [[nodiscard]] std::span<const std::string_view> metrics() const noexcept override;
    [[nodiscard]] std::string_view pm_checklist() const noexcept override;

protected:
    [[nodiscard]] std::optional<Finding> evaluate(std::string_view metric,
                                                  const RingBuffer<double>& window) const override;

private:
    PumpLimits limits_;
};

/// Air-handling unit with a cooling coil and compressor.
struct HvacLimits {
    double supply_setpoint_c = 13.0;
    double supply_drift_warn_c = 3.0;    // sustained distance from setpoint
    double supply_drift_high_c = 6.0;
    double filter_dp_replace_pa = 250.0; // sustained: filter loaded, replace at next visit
    double filter_dp_clogged_pa = 400.0; // sustained: airflow is suffering
    double compressor_rated_a = 30.0;
    double overcurrent_ratio = 1.10;     // sustained
    double locked_rotor_ratio = 1.25;    // single reading
};

class HVACUnit final : public Asset {
public:
    static constexpr std::string_view kTypeName = "hvac";
    static constexpr std::string_view kSupplyAirTemp = "supply_air_temp_c";
    static constexpr std::string_view kFilterDp = "filter_dp_pa";
    static constexpr std::string_view kCompressorCurrent = "compressor_current_a";

    HVACUnit(AssetInfo info, std::size_t window_size, HvacLimits limits = {});

    [[nodiscard]] std::string_view type_name() const noexcept override { return kTypeName; }
    [[nodiscard]] std::span<const std::string_view> metrics() const noexcept override;
    [[nodiscard]] std::string_view pm_checklist() const noexcept override;

protected:
    [[nodiscard]] std::optional<Finding> evaluate(std::string_view metric,
                                                  const RingBuffer<double>& window) const override;

private:
    HvacLimits limits_;
};

/// Traction elevator. The leveling limit is the +/-13 mm (1/2 in) stopping accuracy
/// that accessibility codes require.
struct ElevatorLimits {
    double door_cycle_slow_ms = 4000.0;   // sustained
    double door_cycle_fault_ms = 6000.0;  // sustained
    double leveling_warn_mm = 6.0;        // sustained mean of |error|
    double leveling_trip_mm = 13.0;       // single reading: trip hazard at the landing
    double motor_temp_high_c = 85.0;      // sustained
    double motor_temp_trip_c = 100.0;     // single reading
};

class Elevator final : public Asset {
public:
    static constexpr std::string_view kTypeName = "elevator";
    static constexpr std::string_view kDoorCycle = "door_cycle_ms";
    static constexpr std::string_view kLevelingError = "leveling_error_mm";
    static constexpr std::string_view kMotorTemp = "motor_temp_c";

    Elevator(AssetInfo info, std::size_t window_size, ElevatorLimits limits = {});

    [[nodiscard]] std::string_view type_name() const noexcept override { return kTypeName; }
    [[nodiscard]] std::span<const std::string_view> metrics() const noexcept override;
    [[nodiscard]] std::string_view pm_checklist() const noexcept override;

protected:
    [[nodiscard]] std::optional<Finding> evaluate(std::string_view metric,
                                                  const RingBuffer<double>& window) const override;

private:
    ElevatorLimits limits_;
};

/// Factory: builds the right subclass for an inventory type tag.
/// Throws std::invalid_argument for an unknown tag.
[[nodiscard]] std::unique_ptr<Asset> make_asset(std::string_view type, AssetInfo info,
                                                std::size_t window_size);

}  // namespace assetd
