#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")

case "${1:-}" in
  --dev)
    BUILD_DIR="$PROJECT_DIR/.build/control-service-dev"
    SERVICE_NAME=com.kskwtnk.soundock.driver-control.dev
    ALLOWED_APP_IDENTIFIER=com.kskwtnk.soundock.dev
    ;;
  --release)
    BUILD_DIR="$PROJECT_DIR/.build/control-service-release"
    SERVICE_NAME=com.kskwtnk.soundock.driver-control
    ALLOWED_APP_IDENTIFIER=com.kskwtnk.soundock
    ;;
  *)
    echo "Usage: $0 --dev|--release" >&2
    exit 64
    ;;
esac

SIGN_IDENTITY=${SOUNDOCK_SIGN_IDENTITY:--}
OUTPUT="$BUILD_DIR/$SERVICE_NAME"
SERVICE_DEFINE="-DSOUNDOCK_CONTROL_SERVICE_NAME=\"$SERVICE_NAME\""
APP_IDENTIFIER_DEFINE="-DSOUNDOCK_CONTROL_ALLOWED_APP_IDENTIFIER=\"$ALLOWED_APP_IDENTIFIER\""

/bin/mkdir -p "$BUILD_DIR"

xcrun clang -std=c11 -fblocks -Wall -Wextra -Werror \
  -mmacosx-version-min=12.0 \
  "$SERVICE_DEFINE" \
  "$APP_IDENTIFIER_DEFINE" \
  -I "$PROJECT_DIR/Sources/AudioCore" -I "$PROJECT_DIR/Sources/App" -I "$PROJECT_DIR/Sources/Driver" -I "$PROJECT_DIR/Sources/ControlProtocol" \
  "$PROJECT_DIR/Sources/ControlService/main.c" \
  "$PROJECT_DIR/Sources/AudioCore/SoundockRingBuffer.c" \
  -framework CoreFoundation \
  -framework Security \
  -o "$OUTPUT"

if [ "$SIGN_IDENTITY" = "-" ]; then
  /usr/bin/codesign --force --sign - --timestamp=none \
    --identifier "$SERVICE_NAME" "$OUTPUT"
else
  /usr/bin/codesign --force --sign "$SIGN_IDENTITY" --options runtime --timestamp \
    --identifier "$SERVICE_NAME" "$OUTPUT"
fi
/usr/bin/codesign --verify --strict --verbose=2 \
  "$OUTPUT"

echo "Control service: $OUTPUT"
