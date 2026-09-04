#!/usr/bin/env python3
"""Summarize Soundock Phase 4 diagnostic CSV without third-party packages."""

import argparse
import csv
import json
import math
import sys
from pathlib import Path

RINGS = ("system", "mixed", "fanout", "tap")
COUNTERS = ("write_index", "read_index", "underrun", "overrun", "discarded")
REQUIRED_COLUMNS = {"schema_version", "session_id", "monotonic_ns"} | {
    f"{ring}_{field}"
    for ring in RINGS
    for field in ("valid", "generation", "capacity", "fill") + COUNTERS
} | {
    "control_state", "output_state", "input_state", "tap_state",
    "system_enabled", "microphone_enabled", "conference_tap_enabled",
    "mixed_consumer_active", "reconnect_count", "last_disconnect_reason",
    "silence_started_monotonic_ns", "last_recovery_monotonic_ns",
}


def number(row, key):
    value = row.get(key, "")
    return float(value) if value not in (None, "") else None


def percentile(values, fraction):
    ordered = sorted(values)
    if not ordered:
        return None
    position = (len(ordered) - 1) * fraction
    lower = math.floor(position)
    upper = math.ceil(position)
    if lower == upper:
        return ordered[lower]
    return ordered[lower] + (ordered[upper] - ordered[lower]) * (position - lower)


def slope_per_second(times, values):
    mean_time = sum(times) / len(times)
    mean_value = sum(values) / len(values)
    denominator = sum((time - mean_time) ** 2 for time in times)
    if denominator == 0:
        return 0.0
    return sum(
        (time - mean_time) * (value - mean_value)
        for time, value in zip(times, values)
    ) / denominator


def is_active(row, ring):
    output_state = row.get("output_state", "")
    input_state = row.get("input_state", "")
    tap_state = row.get("tap_state", "")
    if not output_state and not input_state and not tap_state:
        return True
    if ring == "system":
        return output_state == "running" and row.get("system_enabled") == "1"
    if ring == "mixed":
        return (input_state == "running" and row.get("mixed_consumer_active") == "1"
                and (row.get("system_enabled") == "1" or row.get("microphone_enabled") == "1"))
    if ring == "fanout":
        return (output_state == "running" and input_state == "running"
                and row.get("system_enabled") == "1"
                and row.get("conference_tap_enabled") != "1")
    return (tap_state == "Running" and input_state == "running"
            and row.get("conference_tap_enabled") == "1"
            and row.get("system_enabled") == "1")


def should_split(previous, current, ring):
    if previous is None:
        return False
    if previous.get("session_id") != current.get("session_id"):
        return True
    if previous.get(f"{ring}_generation") != current.get(f"{ring}_generation"):
        return True
    if is_active(previous, ring) != is_active(current, ring):
        return True
    if number(current, f"{ring}_discarded") > number(previous, f"{ring}_discarded"):
        return True
    elapsed = (number(current, "monotonic_ns") - number(previous, "monotonic_ns")) / 1e9
    if elapsed <= 0 or elapsed > 5:
        return True
    return any(
        number(current, f"{ring}_{counter}") < number(previous, f"{ring}_{counter}")
        for counter in COUNTERS
    )


def split_segments(rows, ring):
    segments = []
    current = []
    previous = None
    for row in rows:
        required = [
            "monotonic_ns", f"{ring}_generation", f"{ring}_capacity", f"{ring}_fill"
        ] + [f"{ring}_{counter}" for counter in COUNTERS]
        if row.get(f"{ring}_valid", "1") != "1" or any(
            number(row, key) is None for key in required
        ):
            if current:
                segments.append(current)
                current = []
            previous = None
            continue
        if should_split(previous, row, ring) and current:
            segments.append(current)
            current = []
        current.append(row)
        previous = row
    if current:
        segments.append(current)
    return segments


def summarize_segment(rows, ring, warmup_seconds):
    if not is_active(rows[0], ring):
        return None
    start_ns = number(rows[0], "monotonic_ns")
    usable = [
        row for row in rows
        if (number(row, "monotonic_ns") - start_ns) / 1e9 >= warmup_seconds
    ]
    if len(usable) < 2:
        return None
    times = [(number(row, "monotonic_ns") - number(usable[0], "monotonic_ns")) / 1e9
             for row in usable]
    duration = times[-1]
    if duration <= 0:
        return None
    fills = [number(row, f"{ring}_fill") for row in usable]
    capacity = number(usable[-1], f"{ring}_capacity")
    slope = slope_per_second(times, fills)
    write_delta = number(usable[-1], f"{ring}_write_index") - number(
        usable[0], f"{ring}_write_index")
    read_delta = number(usable[-1], f"{ring}_read_index") - number(
        usable[0], f"{ring}_read_index")
    discarded_delta = number(usable[-1], f"{ring}_discarded") - number(
        usable[0], f"{ring}_discarded")
    consumed_delta = max(0, read_delta - discarded_delta)
    producer_rate = write_delta / duration
    consumer_rate = consumed_delta / duration
    rate_ppm = ((producer_rate - consumer_rate) / producer_rate * 1e6
                if producer_rate > 0 else None)
    predicted_xrun = None
    if slope > 0:
        predicted_xrun = (capacity - fills[-1]) / slope
    elif slope < 0:
        predicted_xrun = fills[-1] / -slope
    counter_deltas = {
        counter: int(number(usable[-1], f"{ring}_{counter}") - number(
            usable[0], f"{ring}_{counter}"))
        for counter in ("underrun", "overrun", "discarded")
    }
    return {
        "session_id": usable[0].get("session_id", ""),
        "generation": int(number(usable[0], f"{ring}_generation")),
        "samples": len(usable),
        "warmup_seconds": warmup_seconds,
        "measured_seconds": round(duration, 6),
        "capacity_frames": int(capacity),
        "fill_frames": {
            "min": int(min(fills)), "max": int(max(fills)),
            "mean": round(sum(fills) / len(fills), 3),
            "p50": round(percentile(fills, 0.50), 3),
            "p95": round(percentile(fills, 0.95), 3),
            "slope_per_minute": round(slope * 60, 6),
        },
        "producer_frames_per_second": round(producer_rate, 6),
        "consumer_frames_per_second": round(consumer_rate, 6),
        "producer_consumer_rate_difference_ppm": (
            round(rate_ppm, 6) if rate_ppm is not None else None),
        "predicted_seconds_to_xrun": (
            round(predicted_xrun, 3) if predicted_xrun is not None and predicted_xrun >= 0 else None),
        "counter_deltas": counter_deltas,
        "discarded_frames_are_not_counted_as_clock_drift": True,
    }


def analyze(rows, warmup_seconds=60):
    result = {"schema_version": 1, "warmup_seconds": warmup_seconds, "rings": {}}
    for ring in RINGS:
        result["rings"][ring] = [
            summary for segment in split_segments(rows, ring)
            if (summary := summarize_segment(segment, ring, warmup_seconds)) is not None
        ]
    return result


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("csv_file", type=Path)
    parser.add_argument("--warmup-seconds", type=int, default=60)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    if args.warmup_seconds < 0:
        parser.error("--warmup-seconds must be non-negative")
    with args.csv_file.open(newline="", encoding="utf-8") as source:
        reader = csv.DictReader(source)
        fieldnames = reader.fieldnames or []
        if len(fieldnames) != len(set(fieldnames)):
            raise SystemExit("diagnostic CSV has duplicate column names")
        missing = sorted(REQUIRED_COLUMNS - set(fieldnames))
        if missing:
            raise SystemExit("diagnostic CSV is missing columns: " + ", ".join(missing))
        rows = list(reader)
    if not rows or any(row.get("schema_version") != "1" for row in rows):
        raise SystemExit("unsupported or empty diagnostic CSV")
    payload = json.dumps(analyze(rows, args.warmup_seconds), indent=2, sort_keys=True)
    if args.output:
        args.output.write_text(payload + "\n", encoding="utf-8")
    else:
        sys.stdout.write(payload + "\n")


if __name__ == "__main__":
    main()
