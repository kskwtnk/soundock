#!/usr/bin/env python3
"""Verify that every expected tone is present in a stereo Float32 recording."""
from __future__ import annotations

import array
import math
import pathlib
import sys

RATE = 48_000


def tone_amplitude(samples: list[float] | array.array, frequency: float) -> float:
    real = sum(
        value * math.cos(2 * math.pi * frequency * index / RATE)
        for index, value in enumerate(samples)
    )
    imaginary = sum(
        value * math.sin(2 * math.pi * frequency * index / RATE)
        for index, value in enumerate(samples)
    )
    return 2 * math.hypot(real, imaginary) / len(samples)


def validate_recording(path: pathlib.Path, frequencies: list[float]) -> tuple[bool, str]:
    samples = array.array("f")
    with path.open("rb") as source:
        samples.frombytes(source.read())
    if len(samples) % 2:
        raise ValueError(f"{path}: incomplete stereo frame")
    frame_count = len(samples) // 2
    if frame_count < 5 * RATE:
        raise ValueError(f"{path}: fewer than five seconds recorded")
    # Discard startup and shutdown while active-consumer routing settles.
    start = 2 * RATE
    end = frame_count - 2 * RATE
    mono = samples[2 * start : 2 * end : 2]
    if not mono or not all(math.isfinite(value) for value in mono):
        raise ValueError(f"{path}: recording contains no finite PCM")
    amplitudes = [(frequency, tone_amplitude(mono, frequency)) for frequency in frequencies]
    passed = bool(amplitudes) and all(amplitude > 0.005 for _, amplitude in amplitudes)
    details = [
        f"{frequency:g} Hz: {amplitude:.6f} "
        f"({20 * math.log10(max(amplitude, 1e-12)):.1f} dBFS)"
        for frequency, amplitude in amplitudes
    ]
    details.append("PASS" if passed else "FAIL: one or more active-consumer tones are missing")
    return passed, "\n".join(details)


def main(arguments: list[str]) -> int:
    if len(arguments) < 4:
        print(
            f"usage: {arguments[0]} recording.f32 expected-Hz expected-Hz [...]",
            file=sys.stderr,
        )
        return 2
    try:
        passed, details = validate_recording(
            pathlib.Path(arguments[1]), [float(value) for value in arguments[2:]]
        )
    except (OSError, ValueError) as error:
        print(f"FAIL: {error}")
        return 1
    print(details)
    return 0 if passed else 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
