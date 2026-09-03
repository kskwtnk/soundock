#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
TEST_BUILD_DIR="$PROJECT_DIR/.build/tests"
TEST_BINARY="$TEST_BUILD_DIR/SoundockRingBufferTests"

mkdir -p "$TEST_BUILD_DIR"

xcrun clang -std=c11 -O2 -Wall -Wextra -Werror -pedantic -pthread \
  -I"$PROJECT_DIR/Shared" \
  "$PROJECT_DIR/Shared/SoundockRingBuffer.c" \
  "$PROJECT_DIR/Shared/SoundockDriverRingEndpoint.c" \
  "$PROJECT_DIR/Shared/SoundockTapRing.c" \
  "$PROJECT_DIR/Tests/SoundockRingBufferTests.c" \
  -o "$TEST_BINARY"

"$TEST_BINARY"
