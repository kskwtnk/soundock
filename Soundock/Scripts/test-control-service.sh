#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
BUILD_DIR="$PROJECT_DIR/.build/control-integration"
TEST_BINARY="$BUILD_DIR/SoundockControlIntegrationTests"
TEST_PLIST="$BUILD_DIR/com.kskwtnk.soundock.driver-control.plist"
SERVICE_TEMPLATE="$PROJECT_DIR/SoundockControlService/com.kskwtnk.soundock.driver-control.plist"
SERVICE_BINARY="$PROJECT_DIR/.build/control-service/com.kskwtnk.soundock.driver-control"
USER_ID=$(id -u)
LAUNCH_DOMAIN="gui/$USER_ID"

"$SCRIPT_DIR/build-control-service.sh"
/bin/mkdir -p "$BUILD_DIR"

xcrun clang -std=c11 -fblocks -Wall -Wextra -Werror \
  -I "$PROJECT_DIR/Shared" \
  "$PROJECT_DIR/Tests/SoundockControlIntegrationTests.c" \
  "$PROJECT_DIR/Shared/SoundockRingBuffer.c" \
  -o "$TEST_BINARY"
/usr/bin/codesign --force --sign - --timestamp=none \
  --identifier com.kskwtnk.soundock "$TEST_BINARY"

/bin/cp "$SERVICE_TEMPLATE" "$TEST_PLIST"
/usr/bin/plutil -replace ProgramArguments -json "[\"$SERVICE_BINARY\"]" "$TEST_PLIST"

cleanup() {
  /bin/launchctl bootout "$LAUNCH_DOMAIN/com.kskwtnk.soundock.driver-control" >/dev/null 2>&1 || true
}
trap cleanup EXIT INT TERM
cleanup
/bin/launchctl bootstrap "$LAUNCH_DOMAIN" "$TEST_PLIST"
"$TEST_BINARY"
