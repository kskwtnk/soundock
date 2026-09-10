#!/usr/bin/env python3
"""Check self/cross tone amplitudes in a fixture's stereo Float32 recording."""
import array
import math
import sys

if len(sys.argv) < 4:
    raise SystemExit("usage: analyze-mix-minus-fixture.py recording.f32 self-Hz other-Hz [other-Hz ...]")
samples = array.array("f")
with open(sys.argv[1], "rb") as source:
    samples.frombytes(source.read())
mono = samples[4 * 48000 : -4 * 48000 : 2]  # omit two seconds at each end
if len(mono) < 48000:
    raise SystemExit("FAIL: fewer than five seconds recorded")
if not all(math.isfinite(x) for x in mono):
    raise SystemExit("FAIL: non-finite PCM")

amplitudes = []
for hz in map(float, sys.argv[2:]):
    real = sum(value * math.cos(2 * math.pi * hz * i / 48000) for i, value in enumerate(mono))
    imag = sum(value * math.sin(2 * math.pi * hz * i / 48000) for i, value in enumerate(mono))
    amplitude = 2 * math.hypot(real, imag) / len(mono)
    amplitudes.append(amplitude)
    print(f"{hz:g} Hz: {amplitude:.6f} ({20 * math.log10(max(amplitude, 1e-12)):.1f} dBFS)")
# These thresholds apply to the quiet, headphone, mic=None fixture procedure.
passed = all(x > 0.005 for x in amplitudes[1:]) and amplitudes[0] < 0.001
print("PASS" if passed else "FAIL: expected cross tone missing or self tone present")
raise SystemExit(0 if passed else 1)
