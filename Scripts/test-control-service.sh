#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
BUILD_DIR="$PROJECT_DIR/.build/control-integration"
USER_ID=$(id -u)
LAUNCH_DOMAIN="gui/$USER_ID"

if [ "$#" -gt 1 ] || { [ "$#" -eq 1 ] && [ ! -x "$1" ]; }; then
  echo "Usage: $0 [/absolute/path/to/release-helper]" >&2
  exit 64
fi
/bin/mkdir -p "$BUILD_DIR"

cleanup() {
  if [ -n "${TEST_JOB:-}" ]; then
    /bin/launchctl bootout "$TEST_JOB" >/dev/null 2>&1 || true
  fi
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
  TEST_PLIST="$CASE_DIR/$SERVICE_NAME.plist"
  SERVICE_DEFINE="-DSOUNDOCK_CONTROL_SERVICE_NAME=\"$SERVICE_NAME\""

  /bin/mkdir -p "$CASE_DIR"

  xcrun clang -std=c11 -fblocks -Wall -Wextra -Werror \
    "$SERVICE_DEFINE" \
    -I "$PROJECT_DIR/Sources/AudioCore" -I "$PROJECT_DIR/Sources/App" -I "$PROJECT_DIR/Sources/Driver" -I "$PROJECT_DIR/Sources/ControlProtocol" \
    "$PROJECT_DIR/Tests/SoundockControlIntegrationTests.c" \
    "$PROJECT_DIR/Sources/AudioCore/SoundockRingBuffer.c" \
    -o "$TEST_BINARY"
  /usr/bin/codesign --force --sign - --timestamp=none \
    --identifier "$APP_IDENTIFIER" "$TEST_BINARY"
  /bin/cp "$SERVICE_TEMPLATE" "$TEST_PLIST"
  /usr/bin/plutil -replace ProgramArguments \
    -json "[\"$SERVICE_BINARY\"]" "$TEST_PLIST"

  /bin/launchctl bootstrap "$LAUNCH_DOMAIN" "$TEST_PLIST"
  TEST_JOB="$LAUNCH_DOMAIN/$SERVICE_NAME"
  if [ "$MODE" = release ]; then
    "$TEST_BINARY" --expect-rejection
  else
    "$TEST_BINARY"
  fi
  /bin/launchctl bootout "$TEST_JOB"
  TEST_JOB=
}

if [ "$#" -eq 1 ]; then
  run_case release com.kskwtnk.soundock.driver-control com.kskwtnk.soundock \
    "$PROJECT_DIR/Sources/ControlService/com.kskwtnk.soundock.driver-control.plist" "$1"
fi
"$SCRIPT_DIR/build-control-service.sh" --dev
run_case \
  dev \
  com.kskwtnk.soundock.driver-control.dev \
  com.kskwtnk.soundock.dev \
  "$PROJECT_DIR/Sources/ControlService/com.kskwtnk.soundock.driver-control.dev.plist" \
  "$PROJECT_DIR/.build/control-service-dev/com.kskwtnk.soundock.driver-control.dev"
