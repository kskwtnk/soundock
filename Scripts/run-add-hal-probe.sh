#!/bin/sh
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
BUILD_DIR="$PROJECT_DIR/.build/add-hal-probe"
if [ "${1:-}" != "--apply" ] || [ "$#" -ne 1 ]; then
  echo "Adds development input 3 if absent; stop Soundock Dev and rerun with --apply." >&2
  exit 64
fi
if pgrep -x 'Soundock Dev' >/dev/null; then
  echo "Stop Soundock Dev before running this test." >&2
  exit 1
fi
mkdir -p "$BUILD_DIR"
xcrun clang -std=c11 -fblocks -O2 -Wall -Wextra -Werror \
  -DSOUNDOCK_CONTROL_SERVICE_NAME='"com.kskwtnk.soundock.driver-control.dev"' \
  -I "$PROJECT_DIR/Sources/AudioCore" -I "$PROJECT_DIR/Sources/App" \
  -I "$PROJECT_DIR/Sources/ControlProtocol" \
  "$PROJECT_DIR/Tests/SoundockAddHALProbe.c" \
  "$PROJECT_DIR/Sources/App/SoundockAppRingClient.c" \
  "$PROJECT_DIR/Sources/AudioCore/SoundockRingBuffer.c" \
  -framework CoreAudio -framework CoreFoundation -o "$BUILD_DIR/add"
/usr/bin/codesign --force --sign - --timestamp=none \
  --identifier com.kskwtnk.soundock.dev "$BUILD_DIR/add"
"$BUILD_DIR/add"
