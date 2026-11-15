#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
BUILD_DIR="$PROJECT_DIR/.build/control-integration"
USER_ID=$(id -u)
LAUNCH_DOMAIN="gui/$USER_ID"

/bin/mkdir -p "$BUILD_DIR"

cleanup() {
  /bin/launchctl bootout \
    "$LAUNCH_DOMAIN/com.kskwtnk.soundock.driver-control" >/dev/null 2>&1 || true
  /bin/launchctl bootout \
    "$LAUNCH_DOMAIN/com.kskwtnk.soundock.driver-control.dev" >/dev/null 2>&1 || true
}
trap cleanup EXIT INT TERM

run_case() {
  MODE=$1
  SERVICE_NAME=$2
  APP_IDENTIFIER=$3
  SERVICE_TEMPLATE=$4
  SERVICE_BINARY=$5
  CASE_DIR="$BUILD_DIR/$MODE"
  TEST_BINARY="$CASE_DIR/SoundockControlIntegrationTests"
  MULTI_TEST_BINARY="$CASE_DIR/SoundockControlMultiIntegrationTests"
  TEST_PLIST="$CASE_DIR/$SERVICE_NAME.plist"
  SERVICE_DEFINE="-DSOUNDOCK_CONTROL_SERVICE_NAME=\"$SERVICE_NAME\""

  "$SCRIPT_DIR/build-control-service.sh" "--$MODE"
  /bin/mkdir -p "$CASE_DIR"

  xcrun clang -std=c11 -fblocks -Wall -Wextra -Werror \
    "$SERVICE_DEFINE" \
    -I "$PROJECT_DIR/Sources/AudioCore" -I "$PROJECT_DIR/Sources/App" -I "$PROJECT_DIR/Sources/Driver" -I "$PROJECT_DIR/Sources/ControlProtocol" \
    "$PROJECT_DIR/Tests/SoundockControlIntegrationTests.c" \
    "$PROJECT_DIR/Sources/AudioCore/SoundockRingBuffer.c" \
    -o "$TEST_BINARY"
  /usr/bin/codesign --force --sign - --timestamp=none \
    --identifier "$APP_IDENTIFIER" "$TEST_BINARY"
  xcrun clang -std=c11 -fblocks -Wall -Wextra -Werror \
    "$SERVICE_DEFINE" \
    -I "$PROJECT_DIR/Sources/AudioCore" -I "$PROJECT_DIR/Sources/App" -I "$PROJECT_DIR/Sources/Driver" -I "$PROJECT_DIR/Sources/ControlProtocol" \
    "$PROJECT_DIR/Tests/SoundockControlMultiIntegrationTests.c" \
    "$PROJECT_DIR/Sources/AudioCore/SoundockRingBuffer.c" \
    -o "$MULTI_TEST_BINARY"
  /usr/bin/codesign --force --sign - --timestamp=none \
    --identifier "$APP_IDENTIFIER" "$MULTI_TEST_BINARY"

  /bin/cp "$SERVICE_TEMPLATE" "$TEST_PLIST"
  /usr/bin/plutil -replace ProgramArguments \
    -json "[\"$SERVICE_BINARY\"]" "$TEST_PLIST"

  /bin/launchctl bootout "$LAUNCH_DOMAIN/$SERVICE_NAME" >/dev/null 2>&1 || true
  /bin/launchctl bootstrap "$LAUNCH_DOMAIN" "$TEST_PLIST"
  "$TEST_BINARY"
  /bin/launchctl bootout "$LAUNCH_DOMAIN/$SERVICE_NAME"
  /bin/launchctl bootstrap "$LAUNCH_DOMAIN" "$TEST_PLIST"
  "$MULTI_TEST_BINARY"
  /bin/launchctl bootout "$LAUNCH_DOMAIN/$SERVICE_NAME"
}

cleanup
run_case \
  release \
  com.kskwtnk.soundock.driver-control \
  com.kskwtnk.soundock \
  "$PROJECT_DIR/Sources/ControlService/com.kskwtnk.soundock.driver-control.plist" \
  "$PROJECT_DIR/.build/control-service-release/com.kskwtnk.soundock.driver-control"
run_case \
  dev \
  com.kskwtnk.soundock.driver-control.dev \
  com.kskwtnk.soundock.dev \
  "$PROJECT_DIR/Sources/ControlService/com.kskwtnk.soundock.driver-control.dev.plist" \
  "$PROJECT_DIR/.build/control-service-dev/com.kskwtnk.soundock.driver-control.dev"
