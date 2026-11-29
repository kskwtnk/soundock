#!/usr/bin/env python3
"""Judge the audio path scenario from probe metrics without saving or loading PCM.

Client A uses input 1 and plays 440 Hz for the whole run. Client B uses input 2,
joins silently, plays 660 Hz and then quits. The test microphone is 1000 Hz.
Each probe stamps scenario events with its own recording frame position, so
stages are cut from each client's own timeline.
"""
import math
import statistics
import sys

RATE = 48000
TONES = (440, 660, 1000)
A_MARKS = ("a-start", "b-launch", "b-start", "b-tone-on", "b-quit", "a-again", "a-stop")
B_MARKS = ("b-start", "b-tone-on", "b-quit")
# The runner leaves about 1 s after each settle limit; marks between window
# boundaries can cost one complete 50 ms window, so require slightly less.
MIN_STEADY = 0.9
FLOOR = 0.0002

# name, settle limit (s), {client: (start event, end event, wanted, excluded)}
# A's stage 2 starts when B is launched: B opens its input before it reports
# ready, so the client change can begin before B's own measurement starts.
STAGES = (
    ("1 A only", 2.0,
     {"A": ("a-start", "b-launch", (1000,), (440, 660))}),
    ("2 B started", 3.0,
     {"A": ("b-launch", "b-tone-on", (1000,), (440, 660)),
      "B": ("b-start", "b-tone-on", (440, 1000), (660,))}),
    ("3 A+B playing", 0.5,
     {"A": ("b-tone-on", "b-quit", (660, 1000), (440,)),
      "B": ("b-tone-on", "b-quit", (440, 1000), (660,))}),
    ("4 B stopped", 2.0,
     {"A": ("b-quit", "a-again", (1000,), (440, 660))}),
    ("5 A only again", 0.0,
     {"A": ("a-again", "a-stop", (1000,), (440, 660))}),
)


def read(path):
    with open(path, encoding="utf-8") as stream:
        return {key: float(value) for key, value in
                (line.strip().split("=", 1) for line in stream if "=" in line)}


def readiness(name, result):
    """Return the problems that invalidate a client's whole recording."""
    marks = A_MARKS if name == "A" else B_MARKS
    problems = []
    if any(not math.isfinite(value) for value in result.values()):
        problems.append("non-finite metric")
    if result.get("status") != 0:
        problems.append(f"status {result.get('status')}")
    if result.get("nonfinite", 1) != 0:
        problems.append("non-finite samples")
    if result.get("window_frames") != RATE / 20:
        problems.append("missing window size")
    positions = [result.get(f"mark_{mark}") for mark in marks]
    if any(position is None for position in positions):
        missing = [mark for mark, position in zip(marks, positions) if position is None]
        problems.append("missing marks " + ",".join(missing))
    elif positions != sorted(positions) or positions[-1] > result.get("frames", 0):
        problems.append("marks out of order")
    windows = int(result.get("windows", 0))
    if positions and positions[-1] is not None and windows < positions[-1] // (RATE / 20):
        problems.append("missing windows")
    elif any(f"w{window}_{tone}" not in result for window in range(windows) for tone in TONES):
        problems.append("missing window metrics")
    for key in ("input_timestamp_gaps", "input_timestamps_missing",
                "output_timestamp_gaps", "output_timestamps_missing"):
        if result.get(key) != 0:
            problems.append(f"{key}={result.get(key)}")
    if not result.get("rendered_frames", 0) > 0:
        problems.append("no rendered output")
    return problems


def gap_stages(client, result, prefix):
    """Map recorded discontinuity positions to stage names for diagnosis."""
    positions = [value for key, value in result.items() if key.startswith(prefix)]
    names = []
    for position in positions:
        for name, _, expected in STAGES:
            if client not in expected:
                continue
            start, end = expected[client][:2]
            first, last = result.get(f"mark_{start}"), result.get(f"mark_{end}")
            if first is not None and last is not None and first <= position < last:
                names.append(name)
                break
        else:
            names.append("outside stages")
    return names


def window_range(result, start, end):
    size = result["window_frames"]
    return (math.ceil(result[f"mark_{start}"] / size), math.floor(result[f"mark_{end}"] / size))


def amplitude(result, window, tone):
    value = result.get(f"w{window}_{tone}")
    return value if value is not None and math.isfinite(value) and value >= 0 else None


def baselines(name, result):
    """Median level of each tone over the settled windows where it is wanted."""
    values = {}
    for _, settle, expected in STAGES:
        if name not in expected:
            continue
        start, end, wanted, _ = expected[name]
        first, last = window_range(result, start, end)
        first += math.ceil(settle * 20)
        for tone in wanted:
            for window in range(first, last):
                value = amplitude(result, window, tone)
                values.setdefault(tone, []).append(value if value is not None else 0.0)
    return {tone: statistics.median(levels) if levels else 0.0 for tone, levels in values.items()}


def window_problem(result, window, wanted, excluded, levels):
    present = [amplitude(result, window, tone) for tone in wanted]
    unwanted = [amplitude(result, window, tone) for tone in excluded]
    if any(value is None for value in present + unwanted):
        return "missing metric"
    for tone, value in zip(wanted, present):
        if levels.get(tone, 0) <= FLOOR or value <= max(FLOOR, levels[tone] * 0.5):
            return f"{tone} Hz missing ({value:.5f})"
    for tone, value in zip(excluded, unwanted):
        if value >= min(present) * 0.05:
            return f"{tone} Hz present ({value:.5f})"
    return None


def evaluate_stage(result, start, end, settle, wanted, excluded, levels):
    """Return (ok, recovery seconds, detail) for one client in one stage."""
    first, last = window_range(result, start, end)
    if last - first < math.ceil((settle + MIN_STEADY) * 20):
        return False, None, "stage too short"
    problems = [window_problem(result, w, wanted, excluded, levels) for w in range(first, last)]
    # The stage recovers at the first window after which every window passes.
    recovered = last
    while recovered > first and problems[recovered - 1 - first] is None:
        recovered -= 1
    # Count from the first complete window in the stage, so the fraction between
    # a mark and the next window boundary never counts as recovery time.
    recovery = (recovered - first) / 20
    steady = (last - recovered) / 20
    if recovered < last and recovery <= settle + 1e-9 and steady >= MIN_STEADY:
        return True, recovery, ""
    if recovered == first:
        return False, recovery, f"steady for only {steady:.2f} s"
    failing = recovered - 1
    return False, recovery if recovered < last else None, \
        f"w{failing} ({(failing - first) / 20:.2f} s): {problems[failing - first]}"


def evaluate(results):
    """results: {"A": metrics, "B": metrics}. Returns (ok, rows, problems)."""
    problems = {name: readiness(name, results.get(name, {})) for name in ("A", "B")}
    rows = []
    ok = not any(problems.values())
    for stage, settle, expected in STAGES:
        for name, (start, end, wanted, excluded) in expected.items():
            result = results.get(name, {})
            if problems[name] and any(p.startswith(("missing", "marks", "non-finite metric"))
                                       for p in problems[name]):
                rows.append((stage, name, False, None, "recording invalid"))
                ok = False
                continue
            passed, recovery, detail = evaluate_stage(
                result, start, end, settle, wanted, excluded, baselines(name, result))
            rows.append((stage, name, passed, recovery, detail))
            ok = ok and passed
    return ok, rows, problems


def report(results, ok, rows, problems):
    lines = [f"{'stage':<16} {'client':<6} {'result':<6} {'recovery':>9}  detail"]
    for stage, name, passed, recovery, detail in rows:
        shown = "-" if recovery is None else f"{recovery:.2f} s"
        lines.append(f"{stage:<16} {name:<6} {'PASS' if passed else 'FAIL':<6} {shown:>9}  {detail}")
    for name in ("A", "B"):
        result = results.get(name, {})
        for prefix, label in (("input_gap_at_", "input"), ("output_gap_at_", "output")):
            stages = gap_stages(name, result, prefix)
            if stages:
                lines.append(f"{name} {label} timestamp discontinuities: " + ", ".join(stages))
        if problems[name]:
            lines.append(f"{name} recording: " + "; ".join(problems[name]))
    lines.append(f"{'PASS' if ok else 'FAIL'}: audio path scenario")
    return "\n".join(lines)


def main(arguments):
    if len(arguments) != 3:
        print("Usage: analyzer A B", file=sys.stderr)
        return 2
    try:
        results = {"A": read(arguments[1]), "B": read(arguments[2])}
    except (OSError, ValueError) as error:
        print(f"FAIL: invalid probe results: {error}", file=sys.stderr)
        return 1
    ok, rows, problems = evaluate(results)
    print(report(results, ok, rows, problems))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
