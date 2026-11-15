#!/bin/sh
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
BUILD_DIR="$PROJECT_DIR/.build/process-routing-tests"
mkdir -p "$BUILD_DIR"
xcrun swiftc \
  "$PROJECT_DIR/Sources/App/SoundockProcessRouting.swift" \
  "$PROJECT_DIR/Tests/SoundockProcessRoutingTests.swift" \
  -o "$BUILD_DIR/SoundockProcessRoutingTests"
"$BUILD_DIR/SoundockProcessRoutingTests"
