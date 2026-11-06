#!/bin/sh
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
mkdir -p "$PROJECT_DIR/.build/routes-tests"
xcrun clang -std=c11 -O2 -Wall -Wextra -Werror -I "$PROJECT_DIR/Sources/AudioCore" -I "$PROJECT_DIR/Sources/App" -I "$PROJECT_DIR/Sources/Driver" -I "$PROJECT_DIR/Sources/ControlProtocol" \
  "$PROJECT_DIR/Tests/SoundockRoutesTests.c" "$PROJECT_DIR/Sources/AudioCore/SoundockRingBuffer.c" -o "$PROJECT_DIR/.build/routes-tests/routes"
"$PROJECT_DIR/.build/routes-tests/routes"
xcrun clang -std=c11 -fblocks -fobjc-arc -O2 -Wall -Wextra -Werror -I "$PROJECT_DIR/Sources/AudioCore" -I "$PROJECT_DIR/Sources/App" -I "$PROJECT_DIR/Sources/Driver" -I "$PROJECT_DIR/Sources/ControlProtocol" \
  "$PROJECT_DIR/Tests/SoundockCaptureRoutesTests.m" "$PROJECT_DIR/Sources/AudioCore/SoundockRingBuffer.c" \
  "$PROJECT_DIR/Sources/AudioCore/SoundockTapRing.c" "$PROJECT_DIR/Sources/AudioCore/SoundockMixer.c" \
  "$PROJECT_DIR/Sources/AudioCore/SoundockRealtimeDiagnostics.c" \
  -framework Foundation -framework CoreAudio -o "$PROJECT_DIR/.build/routes-tests/capture"
"$PROJECT_DIR/.build/routes-tests/capture"
