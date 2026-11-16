#!/usr/bin/env python3
"""Check probe metrics without saving or loading PCM."""
import math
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
        and all(math.isfinite(value) for value in result.values())
        for result in inputs
    )
    if mode.startswith("scope-"):
        ready = (ready and results[2].get("status") == 0 and
                 results[2].get("rendered_frames", 0) >= minimum_frames)
    if mode == "mic":
        return ready and all(result.get("rms", 0) > 0.00001 for result in results), []

    def amplitude(result, window, tone):
        # A coherent 250 ms DFT can cancel a present tone when its phase
        # changes within the interval. RMS of five 50 ms DFT magnitudes is
        # phase-independent across those subwindows. All probe frequencies
        # complete an integer number of cycles in 50 ms.
        return result.get(f"w{window}_{tone}_short", 0.0)

    def contains(result, window, wanted, excluded):
        present = [amplitude(result, window, tone) for tone in wanted]
        return (all(value > 0.0002 for value in present) and
                all(amplitude(result, window, tone) < min(present) * 0.05
                    for tone in excluded))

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
    windows = [
        all(contains(result, i, wanted, excluded)
            for result, (wanted, excluded) in zip(inputs, expected))
        for i in range(24)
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
        print("250 ms windows:", windows)
    label = "microphone signal at both inputs" if mode == "mic" else f"{mode} routing"
    print(f"{'PASS' if ok else 'FAIL'}: {label}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
