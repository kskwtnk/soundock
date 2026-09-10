#!/usr/bin/env python3
"""Verify that two HAL clients received stable, distinct driver signatures."""
from __future__ import annotations

import array
import math
import pathlib
import sys

RATE = 48_000


def signature(path: pathlib.Path) -> tuple[float, float, float, int]:
    samples = array.array("f")
    with path.open("rb") as source:
        samples.frombytes(source.read())
    if len(samples) % 2:
        raise ValueError(f"{path}: incomplete stereo frame")
    frame_count = len(samples) // 2
    if frame_count < 3 * RATE:
        raise ValueError(f"{path}: fewer than three seconds recorded")
    start = RATE
    end = frame_count - RATE
    channels = (
        samples[2 * start : 2 * end : 2],
        samples[2 * start + 1 : 2 * end : 2],
    )
    if not all(math.isfinite(value) for channel in channels for value in channel):
        raise ValueError(f"{path}: non-finite PCM")
    means = tuple(sum(channel) / len(channel) for channel in channels)
    deviations = tuple(
        math.sqrt(sum((value - mean) ** 2 for value in channel) / len(channel))
        for channel, mean in zip(channels, means)
    )
    return means[0], means[1], max(deviations), frame_count


def validate(first: pathlib.Path, second: pathlib.Path) -> tuple[bool, str]:
    a = signature(first)
    b = signature(second)
    separation = math.hypot(a[0] - b[0], a[1] - b[1])
    stable = (
        0.04 <= a[0] <= 0.21
        and 0.04 <= a[1] <= 0.21
        and 0.04 <= b[0] <= 0.21
        and 0.04 <= b[1] <= 0.21
        and a[2] < 0.001
        and b[2] < 0.001
    )
    passed = stable and separation > 0.001
    details = (
        f"A L/R {a[0]:.6f}/{a[1]:.6f}, deviation {a[2]:.6f}, frames {a[3]}\n"
        f"B L/R {b[0]:.6f}/{b[1]:.6f}, deviation {b[2]:.6f}, frames {b[3]}\n"
        f"signature separation: {separation:.6f}\n"
        + ("PASS" if passed else "FAIL: HAL clients did not receive stable distinct signatures")
    )
    return passed, details


def main(arguments: list[str]) -> int:
    if len(arguments) != 3:
        print(f"usage: {arguments[0]} first.f32 second.f32", file=sys.stderr)
        return 2
    try:
        passed, details = validate(pathlib.Path(arguments[1]), pathlib.Path(arguments[2]))
    except (OSError, ValueError) as error:
        print(f"FAIL: {error}")
        return 1
    print(details)
    return 0 if passed else 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
