#!/usr/bin/env python3
"""Check probe metrics without saving or loading PCM."""
import math
import statistics
import sys


def read(path):
    with open(path, encoding="utf-8") as stream:
        return {key: float(value) for key, value in
                (line.strip().split("=", 1) for line in stream)}


def evaluate(mode, results):
    count = 3 if mode in ("shared", "triple", "scope-all", "scope-limited") else 2
    if mode not in ("cross", "shared", "third", "triple", "mic", "scope-all", "scope-limited") or len(results) != count:
        raise ValueError("invalid mode or number of probe results")
    minimum_frames = (5 if mode == "mic" else 9) * 48000
    inputs = results[:2] if mode.startswith("scope-") else results
    ready = all(
        result.get("status") == 0 and result.get("frames", 0) >= minimum_frames
        and result.get("nonfinite") == 0
        and result.get("input_timestamp_gaps") == 0
        and result.get("input_timestamps_missing") == 0
        and all(math.isfinite(value) for value in result.values())
        for result in inputs
    )
    if mode == "mic":
        return ready and all(result.get("rms", 0) > 0.00001 for result in results), []

    ready = ready and all(
        result.get("status") == 0 and result.get("rendered_frames", 0) >= minimum_frames
        and result.get("output_timestamp_gaps") == 0
        and result.get("output_timestamps_missing") == 0
        and all(math.isfinite(value) for value in result.values())
        for result in results
    )

    def amplitude(result, window, subwindow, tone):
        return result.get(f"w{window}_s{subwindow}_{tone}")

    if mode in ("cross", "third"):
        expected = [((660,), (440,)), ((440,), (660,))]
    elif mode == "scope-limited":
        expected = [((660,), (440, 880)), ((440,), (660, 880))]
    elif mode == "scope-all":
        expected = [((660, 880), (440,)), ((440, 880), (660,))]
    elif mode == "triple":
        expected = [((660, 880), (440,)), ((440, 880), (660,)),
                    ((440, 660), (880,))]
    else:
        expected = [((880,), (440, 660)), ((880,), (440, 660)),
                    ((440, 660), (880,))]

    # Each 50 ms interval is checked separately. A per-source median prevents
    # a brief remnant of a much louder tone from passing the absolute floor.
    # A missing metric is a failed measurement, including for excluded tones.
    baselines = []
    for result, (wanted, _) in zip(inputs, expected):
        levels = {}
        for tone in wanted:
            values = [amplitude(result, i, sub, tone)
                      for i in range(24) for sub in range(5)]
            if any(value is None or not math.isfinite(value) for value in values):
                levels[tone] = None
            else:
                levels[tone] = statistics.median(values)
        baselines.append(levels)

    def contains(result, window, subwindow, wanted, excluded, levels):
        present = [amplitude(result, window, subwindow, tone) for tone in wanted]
        unwanted = [amplitude(result, window, subwindow, tone) for tone in excluded]
        if any(value is None or not math.isfinite(value) or value < 0 for value in present + unwanted):
            return False
        if any(levels[tone] is None or levels[tone] <= 0.0002 for tone in wanted):
            return False
        return (all(value > max(0.0002, levels[tone] * 0.5)
                    for tone, value in zip(wanted, present)) and
                all(value < min(present) * 0.05 for value in unwanted))

    windows = [
        all(contains(result, i, sub, wanted, excluded, levels)
            for result, (wanted, excluded), levels in zip(inputs, expected, baselines))
        for i in range(24) for sub in range(5)
    ]
    return ready and all(windows), windows


def main(arguments):
    if len(arguments) != 5:
        print("Usage: analyzer MODE A B C", file=sys.stderr)
        return 2
    mode = arguments[1]
    count = 3 if mode in ("shared", "triple", "scope-all", "scope-limited") else 2
    try:
        results = [read(path) for path in arguments[2:2 + count]]
        ok, windows = evaluate(mode, results)
    except (OSError, ValueError) as error:
        print(f"FAIL: invalid probe results: {error}", file=sys.stderr)
        return 1
    if windows:
        print("50 ms windows:", windows)
    label = "microphone signal at both inputs" if mode == "mic" else f"{mode} routing"
    print(f"{'PASS' if ok else 'FAIL'}: {label}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
