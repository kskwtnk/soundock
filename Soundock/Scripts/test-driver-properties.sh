#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
BUILD_DIR="$PROJECT_DIR/.build/driver-property-tests"

/bin/mkdir -p "$BUILD_DIR"
xcrun clang -std=c11 -fblocks -Wall -Wextra -Werror \
  -I "$PROJECT_DIR" \
  "$PROJECT_DIR/Tests/SoundockDriverPropertyTests.c" \
  "$PROJECT_DIR/SoundockDriver.c" \
  "$PROJECT_DIR/Shared/SoundockDriverControlClient.c" \
  "$PROJECT_DIR/Shared/SoundockRingBuffer.c" \
  -framework CoreAudio -framework CoreFoundation \
  -o "$BUILD_DIR/SoundockDriverPropertyTests"

"$BUILD_DIR/SoundockDriverPropertyTests"
