#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
BUILD_DIR="$PROJECT_DIR/.build/control-service"

/bin/mkdir -p "$BUILD_DIR"

xcrun clang -std=c11 -fblocks -Wall -Wextra -Werror \
  -mmacosx-version-min=12.0 \
  -I "$PROJECT_DIR/Shared" \
  "$PROJECT_DIR/SoundockControlService/main.c" \
  "$PROJECT_DIR/Shared/SoundockRingBuffer.c" \
  -framework CoreFoundation \
  -framework Security \
  -o "$BUILD_DIR/com.kskwtnk.soundock.driver-control"

/usr/bin/codesign --force --sign - --timestamp=none \
  "$BUILD_DIR/com.kskwtnk.soundock.driver-control"
/usr/bin/codesign --verify --strict --verbose=2 \
  "$BUILD_DIR/com.kskwtnk.soundock.driver-control"

echo "Control service: $BUILD_DIR/com.kskwtnk.soundock.driver-control"
