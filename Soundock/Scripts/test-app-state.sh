#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")

BUILD_DIR="$PROJECT_DIR/.build/app-state-tests"
mkdir -p "$BUILD_DIR"
xcrun swiftc -module-cache-path "$BUILD_DIR/ModuleCache" \
  "$PROJECT_DIR/SoundockApp/SoundockControlObservation.swift" \
  "$PROJECT_DIR/Tests/SoundockAppStateTests.swift" \
  -o "$BUILD_DIR/SoundockAppStateTests"
"$BUILD_DIR/SoundockAppStateTests"
