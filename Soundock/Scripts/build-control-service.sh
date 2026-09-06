#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
BUILD_DIR="$PROJECT_DIR/.build/control-service"
SIGN_IDENTITY=${SOUNDOCK_SIGN_IDENTITY:--}

/bin/mkdir -p "$BUILD_DIR"

xcrun clang -std=c11 -fblocks -Wall -Wextra -Werror \
  -mmacosx-version-min=12.0 \
  -I "$PROJECT_DIR/Shared" \
  "$PROJECT_DIR/SoundockControlService/main.c" \
  "$PROJECT_DIR/Shared/SoundockRingBuffer.c" \
  -framework CoreFoundation \
  -framework Security \
  -o "$BUILD_DIR/com.kskwtnk.soundock.driver-control"

if [ "$SIGN_IDENTITY" = "-" ]; then
  /usr/bin/codesign --force --sign - --timestamp=none \
    "$BUILD_DIR/com.kskwtnk.soundock.driver-control"
else
  /usr/bin/codesign --force --sign "$SIGN_IDENTITY" --options runtime --timestamp \
    "$BUILD_DIR/com.kskwtnk.soundock.driver-control"
fi
/usr/bin/codesign --verify --strict --verbose=2 \
  "$BUILD_DIR/com.kskwtnk.soundock.driver-control"

echo "Control service: $BUILD_DIR/com.kskwtnk.soundock.driver-control"
