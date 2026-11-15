#!/bin/sh
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
BUILD_DIR="$PROJECT_DIR/.build/timed-tap-tests"
mkdir -p "$BUILD_DIR"
xcrun clang -std=c11 -O2 -Wall -Wextra -Werror \
  -I "$PROJECT_DIR/Sources/AudioCore" \
  "$PROJECT_DIR/Tests/SoundockTimedTapRingTests.c" \
  -o "$BUILD_DIR/SoundockTimedTapRingTests"
"$BUILD_DIR/SoundockTimedTapRingTests"
