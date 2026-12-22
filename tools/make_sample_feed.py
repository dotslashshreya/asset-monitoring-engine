#!/usr/bin/env python3
"""Writes data/readings.csv: a scripted 12-hour feed for the assets in data/assets.csv.

Unlike `assetd --simulate`, which injects random faults, this feed tells a fixed story so
the demo output is predictable:

  P-101  bearing wear: vibration ramps from 2 to 8 mm/s   -> MEDIUM, then escalates to HIGH
  P-102  healthy, with one 9.5 mm/s spike                 -> no alert (rolling mean filters it)
  P-103  loses prime at 14:00 for an hour                 -> CRITICAL
  AHU-1  filter slowly loading                            -> LOW
  AHU-2  supply air drifts away from its 13 C setpoint    -> MEDIUM, then escalates to HIGH
  ELV-1  door operator slowing down                       -> MEDIUM
  ELV-2  one bad stop, 15 mm off the landing              -> CRITICAL

It also slips in a few bad lines (malformed value, impossible date, unknown asset, unknown
metric) to show that the feed parser skips and counts them instead of stopping.

Usage: python3 tools/make_sample_feed.py [output_path]
"""

import random
import sys
from datetime import datetime, timedelta

START = datetime(2026, 12, 1, 8, 0)
STEP = timedelta(minutes=15)
ROUNDS = 49  # 08:00 to 20:00 inclusive


def ramp(t, t0, t1, v0, v1):
    """Linear from v0 at hour t0 to v1 at hour t1, flat outside that range."""
    if t <= t0:
        return v0
    if t >= t1:
        return v1
    return v0 + (v1 - v0) * (t - t0) / (t1 - t0)


def main():
    out_path = sys.argv[1] if len(sys.argv) > 1 else "data/readings.csv"
    rng = random.Random(2026)

    def noisy(value, sd):
        return value + rng.gauss(0.0, sd)

    rows = []
    for i in range(ROUNDS):
        ts = START + STEP * i
        h = 8 + i * 0.25  # hour of day as a float

        def add(asset, metric, value, digits=2):
            rows.append((ts, asset, metric, round(value, digits)))

        # Pumps
        add("P-101", "vibration_mm_s", noisy(ramp(h, 10, 16, 2.1, 8.0), 0.2))
        add("P-101", "discharge_pressure_bar", noisy(3.2, 0.05))
        add("P-101", "bearing_temp_c", noisy(ramp(h, 10, 18, 54, 71), 0.8), 1)

        p102_vibration = 9.5 if i == 14 else noisy(2.0, 0.2)  # single spike at 11:30
        add("P-102", "vibration_mm_s", p102_vibration)
        add("P-102", "discharge_pressure_bar", noisy(3.1, 0.05))
        add("P-102", "bearing_temp_c", noisy(52, 0.8), 1)

        add("P-103", "vibration_mm_s", noisy(2.4, 0.2))
        dry = 14 <= h < 15
        add("P-103", "discharge_pressure_bar", noisy(0.3, 0.05) if dry else noisy(2.8, 0.05))
        add("P-103", "bearing_temp_c", noisy(58, 0.8), 1)

        # Air handlers
        add("AHU-1", "supply_air_temp_c", noisy(13.1, 0.3), 1)
        add("AHU-1", "filter_dp_pa", noisy(ramp(h, 8, 20, 190, 300), 4), 0)
        add("AHU-1", "compressor_current_a", noisy(24, 0.6), 1)

        add("AHU-2", "supply_air_temp_c", noisy(ramp(h, 12, 17, 13.0, 20.5), 0.3), 1)
        add("AHU-2", "filter_dp_pa", noisy(160, 4), 0)
        add("AHU-2", "compressor_current_a", noisy(ramp(h, 12, 17, 24, 29), 0.6), 1)

        # Elevators
        add("ELV-1", "door_cycle_ms", noisy(ramp(h, 9, 15, 3100, 4700), 80), 0)
        add("ELV-1", "leveling_error_mm", noisy(0, 1.0), 1)
        add("ELV-1", "motor_temp_c", noisy(62, 1.0), 1)

        add("ELV-2", "door_cycle_ms", noisy(3000, 80), 0)
        add("ELV-2", "leveling_error_mm", 15.2 if i == 39 else noisy(0, 1.0), 1)  # 17:45
        add("ELV-2", "motor_temp_c", noisy(60, 1.0), 1)

    with open(out_path, "w", newline="\n") as f:
        f.write("timestamp,asset_id,metric,value\n")
        for n, (ts, asset, metric, value) in enumerate(rows):
            f.write(f"{ts:%Y-%m-%dT%H:%M},{asset},{metric},{value}\n")
            # A few bad lines, placed early so they show up in the report.
            if n == 40:
                f.write("2026-12-01T08:30,P-101,vibration_mm_s,abc\n")
            if n == 85:
                f.write("2026-13-01T09:00,P-102,vibration_mm_s,2.0\n")
            if n == 130:
                f.write("2026-12-01T09:30,P-999,vibration_mm_s,2.2\n")
            if n == 175:
                f.write("2026-12-01T10:00,ELV-1,oil_level_pct,81\n")
            if n == 220:
                f.write("this line is not a reading\n")

    print(f"wrote {len(rows)} readings (+5 bad lines) to {out_path}")


if __name__ == "__main__":
    main()
