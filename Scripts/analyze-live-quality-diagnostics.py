#!/usr/bin/env python3
"""Summarize per-phase Soundock metrics without reading or storing audio samples."""
from __future__ import annotations

import json
import math
import pathlib
import sys
from collections import defaultdict
from typing import Any

COUNTERS = (
    "callbacks",
    "frames",
    "analyzed_samples",
    "square_sum",
    "clipped_samples",
    "nonfinite_samples",
    "silent_frames",
    "large_sample_deltas",
    "timestamp_discontinuities",
    "host_time_regressions",
)
RING_COUNTERS = (
    "underrun_frames",
    "overrun_frames",
    "discarded_frames",
    "write_frame_index",
    "read_frame_index",
)


def sum_counter_deltas(records: list[dict[str, Any]], key: str) -> float:
    total = 0.0
    for before, after in zip(records, records[1:]):
        left = float(before.get(key, 0))
        right = float(after.get(key, 0))
        total += right - left if right >= left else right
    return total


def metric_summary(records: list[dict[str, Any]]) -> dict[str, float]:
    result = {key: sum_counter_deltas(records, key) for key in COUNTERS}
    samples = result["analyzed_samples"]
    result["interval_rms"] = math.sqrt(result["square_sum"] / samples) if samples else 0.0
    result["interval_peak"] = max(
        (float(item.get("last_callback_peak", 0)) for item in records), default=0.0
    )
    result["max_silent_run_frames"] = max(
        (float(item.get("max_silent_run_frames", 0)) for item in records), default=0.0
    )
    result["min_callback_frames"] = min(
        (float(item.get("min_callback_frames", 0)) for item in records), default=0.0
    )
    result["max_callback_frames"] = max(
        (float(item.get("max_callback_frames", 0)) for item in records), default=0.0
    )
    result["max_sample_delta"] = max(
        (float(item.get("max_sample_delta", 0)) for item in records), default=0.0
    )
    result["max_timestamp_error_frames"] = max(
        (float(item.get("max_timestamp_error_frames", 0)) for item in records), default=0.0
    )
    elapsed = float(records[-1]["unix_time"]) - float(records[0]["unix_time"])
    result["effective_frame_rate"] = result["frames"] / elapsed if elapsed > 0 else 0.0
    return result


def ring_summary(records: list[dict[str, Any]]) -> dict[str, float]:
    result = {key: sum_counter_deltas(records, key) for key in RING_COUNTERS}
    fills = [float(item.get("fill_frames", 0)) for item in records]
    result["fill_min"] = min(fills, default=0.0)
    result["fill_max"] = max(fills, default=0.0)
    return result


def load_timeline(path: pathlib.Path) -> list[dict[str, Any]]:
    records: list[dict[str, Any]] = []
    for number, line in enumerate(path.read_text().splitlines(), 1):
        try:
            records.append(json.loads(line))
        except json.JSONDecodeError as error:
            raise ValueError(f"{number}行目のJSONが不正です: {error}") from error
    return sorted(records, key=lambda item: float(item.get("unix_time", 0)))


def find_phase_intervals(records: list[dict[str, Any]]) -> list[tuple[str, float, float]]:
    starts: dict[str, float] = {}
    found: list[tuple[str, float, float]] = []
    for item in records:
        if item.get("source") != "marker":
            continue
        phase = str(item.get("phase"))
        when = float(item["unix_time"])
        if item.get("event") == "start":
            starts[phase] = when
        elif item.get("event") == "end" and phase in starts:
            found.append((phase, starts.pop(phase), when))
    return found


def format_metric(value: float) -> str:
    return f"{value:.6g}"


def main(arguments: list[str]) -> int:
    if len(arguments) != 2:
        print(f"使用方法: {arguments[0]} timeline.jsonl", file=sys.stderr)
        return 2
    try:
        records = load_timeline(pathlib.Path(arguments[1]))
    except (OSError, ValueError) as error:
        print(f"失敗: timelineを読み込めません: {error}", file=sys.stderr)
        return 1
    phases = find_phase_intervals(records)
    if not phases:
        print("失敗: 開始と終了が揃った測定phaseがありません", file=sys.stderr)
        return 1

    print(
        "phase\tstage\trate\tcallback-frames\tpeak\trms\tclip\tnonfinite\tsilent"
        "\tcumulative-max-silent-run\tlarge-delta\tcumulative-max-delta"
        "\tts-gap\tcumulative-max-ts-error"
    )
    for phase, start, end in phases:
        phase_records = [item for item in records if start <= float(item.get("unix_time", 0)) <= end]
        stage_records: dict[str, list[dict[str, Any]]] = defaultdict(list)
        ring_records: dict[str, list[dict[str, Any]]] = defaultdict(list)
        for item in phase_records:
            if item.get("source") == "virtual-input-probe":
                stage_records["virtual-input"].append(item)
            elif item.get("source") == "soundock-app":
                for stage in ("process_tap", "physical_microphone", "common_mix"):
                    if isinstance(item.get(stage), dict):
                        nested = dict(item[stage])
                        nested["unix_time"] = item["unix_time"]
                        stage_records[stage].append(nested)
                for stage in ("tap_to_microphone_ring", "app_to_driver_rings"):
                    if isinstance(item.get(stage), dict):
                        nested = dict(item[stage])
                        nested["unix_time"] = item["unix_time"]
                        ring_records[stage].append(nested)
                for client in item.get("app_to_driver_client_rings", []):
                    if not isinstance(client, dict) or not isinstance(client.get("ring"), dict):
                        continue
                    label = (
                        f"app_to_driver_client:{client.get('client_id', 0)}"
                        f":pid={client.get('pid', 0)}"
                        f":incarnation={client.get('incarnation', 0)}"
                    )
                    nested = dict(client["ring"])
                    nested["unix_time"] = item["unix_time"]
                    ring_records[label].append(nested)
                for input_record in item.get("inputs", []):
                    if not isinstance(input_record, dict) or "device_key" not in input_record:
                        continue
                    prefix = f"input:{input_record['device_key']}:"
                    for stage in ("process_tap", "common_mix"):
                        if isinstance(input_record.get(stage), dict):
                            nested = dict(input_record[stage])
                            nested["unix_time"] = item["unix_time"]
                            stage_records[prefix + stage].append(nested)
                    for stage in ("tap_to_microphone_ring", "app_to_driver_rings"):
                        if isinstance(input_record.get(stage), dict):
                            nested = dict(input_record[stage])
                            nested["unix_time"] = item["unix_time"]
                            ring_records[prefix + stage].append(nested)
        for stage, values in stage_records.items():
            if len(values) < 2:
                continue
            summary = metric_summary(values)
            print(
                "\t".join(
                    (
                        phase,
                        stage,
                        format_metric(summary["effective_frame_rate"]),
                        f"{format_metric(summary['min_callback_frames'])}..{format_metric(summary['max_callback_frames'])}",
                        format_metric(summary["interval_peak"]),
                        format_metric(summary["interval_rms"]),
                        format_metric(summary["clipped_samples"]),
                        format_metric(summary["nonfinite_samples"]),
                        format_metric(summary["silent_frames"]),
                        format_metric(summary["max_silent_run_frames"]),
                        format_metric(summary["large_sample_deltas"]),
                        format_metric(summary["max_sample_delta"]),
                        format_metric(summary["timestamp_discontinuities"]),
                        format_metric(summary["max_timestamp_error_frames"]),
                    )
                )
            )
        for stage, values in ring_records.items():
            if len(values) < 2:
                continue
            summary = ring_summary(values)
            print(
                f"{phase}\t{stage}\tfill={format_metric(summary['fill_min'])}..{format_metric(summary['fill_max'])}"
                f"\tunderrun={format_metric(summary['underrun_frames'])}"
                f"\toverrun={format_metric(summary['overrun_frames'])}"
                f"\tdiscard={format_metric(summary['discarded_frames'])}"
                f"\twrite={format_metric(summary['write_frame_index'])}"
                f"\tread={format_metric(summary['read_frame_index'])}"
            )
        app_records = [item for item in phase_records if item.get("source") == "soundock-app"]
        if app_records:
            last = app_records[-1]
            pids = [int(value) for value in last.get("process_pids", [])]
            duplicate = len(pids) != len(set(pids))
            print(
                f"{phase}\troute\tgeneration={last.get('generation', 0)}"
                f"\tclients={len(last.get('clients', []))}\tprocesses={len(pids)}"
                f"\tduplicate-process={str(duplicate).lower()}\tpids={pids}"
            )
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
