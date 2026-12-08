#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")

case "${1:-}" in
  --dev)
    BUILD_DIR="$PROJECT_DIR/.build/control-service-dev"
    SERVICE_NAME=com.kskwtnk.soundock.driver-control.dev
    APP_REQUIREMENT='identifier "com.kskwtnk.soundock.dev"'
    ;;
  --release)
    BUILD_DIR="$PROJECT_DIR/.build/control-service-release"
    SERVICE_NAME=com.kskwtnk.soundock.driver-control
    # Derive the team from the final signed app, not from a caller-supplied
    # certificate name. Reject ad-hoc, development and non-Soundock builds.
    APP=${2:?Release build requires the signed Soundock.app path}
    TEAM=$(/usr/bin/codesign -dv --verbose=4 "$APP" 2>&1 | /usr/bin/sed -n 's/^TeamIdentifier=//p')
    case "$TEAM" in ''|*[!A-Z0-9]*) echo "Invalid app signing team" >&2; exit 65 ;; esac
    APP_REQUIREMENT="anchor apple generic and identifier \"com.kskwtnk.soundock\" and certificate leaf[field.1.2.840.113635.100.6.1.13] exists and certificate leaf[subject.OU] = \"$TEAM\""
    /usr/bin/codesign --verify --strict -R="$APP_REQUIREMENT" "$APP"
    ;;
  *)
    echo "Usage: $0 --dev | --release /path/to/signed/Soundock.app" >&2
    exit 64
    ;;
esac

SIGN_IDENTITY=${SOUNDOCK_SIGN_IDENTITY:--}
OUTPUT="$BUILD_DIR/$SERVICE_NAME"
SERVICE_DEFINE="-DSOUNDOCK_CONTROL_SERVICE_NAME=\"$SERVICE_NAME\""
APP_REQUIREMENT_DEFINE=$(printf '%s' "$APP_REQUIREMENT" | /usr/bin/sed 's/"/\\"/g')

/bin/mkdir -p "$BUILD_DIR"

xcrun clang -std=c11 -fblocks -Wall -Wextra -Werror \
  -mmacosx-version-min=12.0 \
  "$SERVICE_DEFINE" \
  "-DSOUNDOCK_APP_REQUIREMENT=\"$APP_REQUIREMENT_DEFINE\"" \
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
