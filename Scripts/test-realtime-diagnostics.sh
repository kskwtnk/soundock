#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
TEST_BUILD_DIR="$PROJECT_DIR/.build/tests"
TEST_BINARY="$TEST_BUILD_DIR/SoundockRealtimeDiagnosticsTests"

mkdir -p "$TEST_BUILD_DIR"
xcrun clang -std=c11 -O2 -Wall -Wextra -Werror -pedantic -pthread \
  -I"$PROJECT_DIR/Sources/AudioCore" -I "$PROJECT_DIR/Sources/App" -I "$PROJECT_DIR/Sources/Driver" -I "$PROJECT_DIR/Sources/ControlProtocol" \
  "$PROJECT_DIR/Sources/AudioCore/SoundockRealtimeDiagnostics.c" \
  "$PROJECT_DIR/Tests/SoundockRealtimeDiagnosticsTests.c" \
  -o "$TEST_BINARY"

"$TEST_BINARY"
