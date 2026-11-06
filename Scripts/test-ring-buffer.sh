#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
TEST_BUILD_DIR="$PROJECT_DIR/.build/tests"
TEST_BINARY="$TEST_BUILD_DIR/SoundockRingBufferTests"

mkdir -p "$TEST_BUILD_DIR"

xcrun clang -std=c11 -O2 -Wall -Wextra -Werror -pedantic -pthread \
  -I"$PROJECT_DIR/Sources/AudioCore" -I "$PROJECT_DIR/Sources/App" -I "$PROJECT_DIR/Sources/Driver" -I "$PROJECT_DIR/Sources/ControlProtocol" \
  "$PROJECT_DIR/Sources/AudioCore/SoundockRingBuffer.c" \
  "$PROJECT_DIR/Sources/AudioCore/SoundockTapRing.c" \
  "$PROJECT_DIR/Tests/SoundockRingBufferTests.c" \
  -o "$TEST_BINARY"

"$TEST_BINARY"
