#include "assetd/assets.hpp"

#include <array>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>

namespace assetd {

namespace {

std::string fixed(double value, int precision = 1) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(precision) << value;
    return out.str();
}

constexpr std::array<std::string_view, 3> kPumpMetrics{Pump::kVibration, Pump::kPressure,
                                                        Pump::kBearingTemp};
constexpr std::array<std::string_view, 3> kHvacMetrics{
    HVACUnit::kSupplyAirTemp, HVACUnit::kFilterDp, HVACUnit::kCompressorCurrent};
constexpr std::array<std::string_view, 3> kElevatorMetrics{
    Elevator::kDoorCycle, Elevator::kLevelingError, Elevator::kMotorTemp};

}  // namespace

// ---------------------------------------------------------------- Pump

Pump::Pump(AssetInfo info, std::size_t window_size, PumpLimits limits)
    : Asset(std::move(info), window_size), limits_(limits) {}

std::span<const std::string_view> Pump::metrics() const noexcept { return kPumpMetrics; }

std::string_view Pump::pm_checklist() const noexcept {
    return "Pump PM: grease bearings, inspect mechanical seal, check coupling alignment";
}

std::optional<Finding> Pump::evaluate(std::string_view metric, const RingBuffer<double>& w) const {
    const double latest = w.back();

    if (metric == kVibration) {
        if (latest >= limits_.vibration_trip_mm_s) {
            return Finding{Severity::Critical, latest,
                           "Vibration spike " + fixed(latest) + " mm/s is past the trip limit of " +
                               fixed(limits_.vibration_trip_mm_s) + " mm/s: stop the pump"};
        }
        if (trend_ready(w)) {
            const double avg = mean(w);
            if (avg >= limits_.vibration_danger_mm_s) {
                return Finding{Severity::High, avg,
                               "Vibration averaging " + fixed(avg) +
                                   " mm/s is in ISO 10816 zone D: bearing damage likely"};
            }
            if (avg >= limits_.vibration_alert_mm_s) {
                return Finding{Severity::Medium, avg,
                               "Vibration averaging " + fixed(avg) +
                                   " mm/s is in ISO 10816 zone C: check bearings and alignment"};
            }
        }
        return std::nullopt;
    }

    if (metric == kPressure) {
        if (latest <= limits_.pressure_loss_bar) {
            return Finding{Severity::Critical, latest,
                           "Discharge pressure " + fixed(latest, 2) +
                               " bar: pump has lost prime or is running dry"};
        }
        if (trend_ready(w)) {
            const double avg = mean(w);
            if (avg <= limits_.pressure_low_bar) {
                return Finding{Severity::Medium, avg,
                               "Discharge pressure averaging " + fixed(avg, 2) +
                                   " bar: check for cavitation, a clogged strainer or impeller wear"};
            }
        }
        return std::nullopt;
    }

    if (metric == kBearingTemp) {
        if (latest >= limits_.bearing_temp_trip_c) {
            return Finding{Severity::Critical, latest,
                           "Bearing temperature " + fixed(latest) + " C: imminent bearing failure"};
        }
        if (trend_ready(w)) {
            const double avg = mean(w);
            if (avg >= limits_.bearing_temp_high_c) {
                return Finding{Severity::High, avg,
                               "Bearing temperature averaging " + fixed(avg) +
                                   " C: lubrication breakdown or bearing wear"};
            }
        }
        return std::nullopt;
    }

    return std::nullopt;
}

// ---------------------------------------------------------------- HVACUnit

HVACUnit::HVACUnit(AssetInfo info, std::size_t window_size, HvacLimits limits)
    : Asset(std::move(info), window_size), limits_(limits) {}

std::span<const std::string_view> HVACUnit::metrics() const noexcept { return kHvacMetrics; }

std::string_view HVACUnit::pm_checklist() const noexcept {
    return "HVAC PM: replace filters, clean coils, check belts and refrigerant charge";
}

std::optional<Finding> HVACUnit::evaluate(std::string_view metric,
                                          const RingBuffer<double>& w) const {
    const double latest = w.back();

    if (metric == kSupplyAirTemp) {
        if (!trend_ready(w)) {
            return std::nullopt;
        }
        const double avg = mean(w);
        const double drift = std::fabs(avg - limits_.supply_setpoint_c);
        const std::string detail = "Supply air averaging " + fixed(avg) + " C, " + fixed(drift) +
                                   " C off its " + fixed(limits_.supply_setpoint_c) + " C setpoint";
        if (drift >= limits_.supply_drift_high_c) {
            return Finding{Severity::High, avg,
                           detail + ": cooling has failed or the valve is stuck"};
        }
        if (drift >= limits_.supply_drift_warn_c) {
            return Finding{Severity::Medium, avg,
                           detail + ": check the chilled-water valve and refrigerant charge"};
        }
        return std::nullopt;
    }

    if (metric == kFilterDp) {
        if (!trend_ready(w)) {
            return std::nullopt;
        }
        const double avg = mean(w);
        if (avg >= limits_.filter_dp_clogged_pa) {
            return Finding{Severity::Medium, avg,
                           "Filter pressure drop averaging " + fixed(avg, 0) +
                               " Pa: filter clogged, airflow reduced"};
        }
        if (avg >= limits_.filter_dp_replace_pa) {
            return Finding{Severity::Low, avg,
                           "Filter pressure drop averaging " + fixed(avg, 0) +
                               " Pa: filter loading, replace at next visit"};
        }
        return std::nullopt;
    }

    if (metric == kCompressorCurrent) {
        const double locked_rotor_a = limits_.compressor_rated_a * limits_.locked_rotor_ratio;
        if (latest >= locked_rotor_a) {
            return Finding{Severity::Critical, latest,
                           "Compressor drawing " + fixed(latest) + " A, " +
                               fixed(latest / limits_.compressor_rated_a * 100.0, 0) +
                               "% of rated: possible locked rotor"};
        }
        if (trend_ready(w)) {
            const double avg = mean(w);
            if (avg >= limits_.compressor_rated_a * limits_.overcurrent_ratio) {
                return Finding{Severity::High, avg,
                               "Compressor current averaging " + fixed(avg) +
                                   " A, above rated: check for low charge or a failing capacitor"};
            }
        }
        return std::nullopt;
    }

    return std::nullopt;
}

// ---------------------------------------------------------------- Elevator

Elevator::Elevator(AssetInfo info, std::size_t window_size, ElevatorLimits limits)
    : Asset(std::move(info), window_size), limits_(limits) {}

std::span<const std::string_view> Elevator::metrics() const noexcept { return kElevatorMetrics; }

std::string_view Elevator::pm_checklist() const noexcept {
    return "Elevator PM: safety inspection of brakes, door operators, ropes and leveling";
}

std::optional<Finding> Elevator::evaluate(std::string_view metric,
                                          const RingBuffer<double>& w) const {
    const double latest = w.back();

    if (metric == kDoorCycle) {
        if (!trend_ready(w)) {
            return std::nullopt;
        }
        const double avg = mean(w);
        if (avg >= limits_.door_cycle_fault_ms) {
            return Finding{Severity::High, avg,
                           "Door cycle averaging " + fixed(avg / 1000.0) +
                               " s: door operator failing, risk of entrapment"};
        }
        if (avg >= limits_.door_cycle_slow_ms) {
            return Finding{Severity::Medium, avg,
                           "Door cycle averaging " + fixed(avg / 1000.0) +
                               " s: clean door track and adjust the operator"};
        }
        return std::nullopt;
    }

    if (metric == kLevelingError) {
        // Overshoot and undershoot are equally bad, so judge the magnitude: a signed
        // mean of -7 and +7 would wrongly average to zero.
        if (std::fabs(latest) >= limits_.leveling_trip_mm) {
            return Finding{Severity::Critical, latest,
                           "Car stopped " + fixed(std::fabs(latest)) +
                               " mm off the landing: trip hazard, take the car out of service"};
        }
        if (trend_ready(w)) {
            const double avg = mean_abs(w);
            if (avg >= limits_.leveling_warn_mm) {
                return Finding{Severity::Medium, avg,
                               "Leveling error averaging " + fixed(avg) +
                                   " mm: recalibrate the leveling sensors"};
            }
        }
        return std::nullopt;
    }

    if (metric == kMotorTemp) {
        if (latest >= limits_.motor_temp_trip_c) {
            return Finding{Severity::Critical, latest,
                           "Hoist motor at " + fixed(latest) + " C: thermal trip imminent"};
        }
        if (trend_ready(w)) {
            const double avg = mean(w);
            if (avg >= limits_.motor_temp_high_c) {
                return Finding{Severity::High, avg,
                               "Hoist motor averaging " + fixed(avg) +
                                   " C: check ventilation and brake drag"};
            }
        }
        return std::nullopt;
    }

    return std::nullopt;
}

// ---------------------------------------------------------------- factory

std::unique_ptr<Asset> make_asset(std::string_view type, AssetInfo info, std::size_t window_size) {
    if (type == Pump::kTypeName) {
        return std::make_unique<Pump>(std::move(info), window_size);
    }
    if (type == HVACUnit::kTypeName) {
        return std::make_unique<HVACUnit>(std::move(info), window_size);
    }
    if (type == Elevator::kTypeName) {
        return std::make_unique<Elevator>(std::move(info), window_size);
    }
    throw std::invalid_argument("unknown asset type '" + std::string(type) +
                                "' (expected pump, hvac or elevator)");
}

}  // namespace assetd
