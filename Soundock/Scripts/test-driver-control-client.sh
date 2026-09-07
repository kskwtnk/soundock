#!/bin/sh
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
BUILD_DIR="$PROJECT_DIR/.build/driver-control-tests"
mkdir -p "$BUILD_DIR"
xcrun clang -std=c11 -fblocks -O2 -Wall -Wextra -Werror \
  -I "$PROJECT_DIR/Shared" \
  "$PROJECT_DIR/Tests/SoundockDriverControlClientTests.c" \
  "$PROJECT_DIR/Shared/SoundockDriverRingEndpoint.c" \
  "$PROJECT_DIR/Shared/SoundockRingBuffer.c" \
  -o "$BUILD_DIR/SoundockDriverControlClientTests"
"$BUILD_DIR/SoundockDriverControlClientTests"

xcrun clang -std=c11 -fblocks -O2 -Wall -Wextra -Werror \
  -I "$PROJECT_DIR/Shared" \
  "$PROJECT_DIR/Tests/SoundockControlStatusTests.c" \
  "$PROJECT_DIR/Shared/SoundockRingBuffer.c" \
  -framework CoreFoundation -framework Security \
  -o "$BUILD_DIR/SoundockControlStatusTests"
"$BUILD_DIR/SoundockControlStatusTests"

xcrun clang -std=c11 -fblocks -O2 -Wall -Wextra -Werror \
  -I "$PROJECT_DIR/Shared" \
  "$PROJECT_DIR/Tests/SoundockAppControlClientTests.c" \
  "$PROJECT_DIR/Shared/SoundockRingBuffer.c" \
  -o "$BUILD_DIR/SoundockAppControlClientTests"
"$BUILD_DIR/SoundockAppControlClientTests"
