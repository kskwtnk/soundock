#!/usr/bin/env python3
"""Verify that an inclusive process tap contains self and rejects the other tone."""

import array
import math
import sys
from pathlib import Path

RATE = 48_000
TRIM_SECONDS = 2
MINIMUM_SECONDS = 5
EXPECTED_MINIMUM = 0.005
REJECTED_MAXIMUM = 0.001


def tone_amplitude(samples: list[float], frequency: float) -> float:
    real = sum(
        value * math.cos(2.0 * math.pi * frequency * index / RATE)
        for index, value in enumerate(samples)
    )
    imaginary = sum(
        value * math.sin(2.0 * math.pi * frequency * index / RATE)
        for index, value in enumerate(samples)
    )
    return 2.0 * math.hypot(real, imaginary) / len(samples)


def analyze_recording(path: Path, expected_hz: float, rejected_hz: float) -> tuple[float, float]:
    stereo = array.array("f")
    with path.open("rb") as source:
        stereo.frombytes(source.read())
    trim_samples = TRIM_SECONDS * RATE * 2
    if len(stereo) < MINIMUM_SECONDS * RATE * 2:
        raise ValueError("fewer than five seconds of stereo Float32 audio")
    if len(stereo) > 2 * trim_samples:
        stereo = stereo[trim_samples:-trim_samples]
    mono = list(stereo[::2])
    if not mono or not all(math.isfinite(value) for value in mono):
        raise ValueError("recording contains no finite PCM")
    return (
        tone_amplitude(mono, expected_hz),
        tone_amplitude(mono, rejected_hz),
    )


def main() -> int:
    if len(sys.argv) != 4:
        print(
            "usage: analyze-process-stem-probe.py recording.f32 expected-Hz rejected-Hz",
            file=sys.stderr,
        )
        return 64
    path = Path(sys.argv[1])
    expected_hz = float(sys.argv[2])
    rejected_hz = float(sys.argv[3])
    try:
        expected, rejected = analyze_recording(path, expected_hz, rejected_hz)
    except (OSError, ValueError) as error:
        print(f"FAIL: {error}")
        return 1
    print(f"{expected_hz:g} Hz expected: {expected:.6f}")
    print(f"{rejected_hz:g} Hz rejected: {rejected:.6f}")
    passed = expected > EXPECTED_MINIMUM and rejected < REJECTED_MAXIMUM
    print("PASS" if passed else "FAIL: process stem is missing or contains the other process")
    return 0 if passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
