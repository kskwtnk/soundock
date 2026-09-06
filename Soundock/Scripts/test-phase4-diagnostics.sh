#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")

PYTHONDONTWRITEBYTECODE=1 python3 -m unittest "$PROJECT_DIR/Tests/test_phase4_diagnostics.py"

BUILD_DIR="$PROJECT_DIR/.build/app-state-tests"
mkdir -p "$BUILD_DIR"
xcrun swiftc \
  "$PROJECT_DIR/SoundockApp/SoundockControlObservation.swift" \
  "$PROJECT_DIR/SoundockApp/SoundockDiagnosticsRecorder.swift" \
  "$PROJECT_DIR/Tests/SoundockAppStateTests.swift" \
  -o "$BUILD_DIR/SoundockAppStateTests"
"$BUILD_DIR/SoundockAppStateTests" "$BUILD_DIR"
