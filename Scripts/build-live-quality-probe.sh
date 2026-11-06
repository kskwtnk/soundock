#!/bin/sh
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
BUILD_DIR="$PROJECT_DIR/.build/live-quality-probe"
mkdir -p "$BUILD_DIR"
xcrun clang -std=c11 -O2 -Wall -Wextra -Werror -I "$PROJECT_DIR/Sources/AudioCore" -I "$PROJECT_DIR/Sources/App" -I "$PROJECT_DIR/Sources/Driver" -I "$PROJECT_DIR/Sources/ControlProtocol" \
  "$PROJECT_DIR/Tests/SoundockLiveQualityProbe.c" \
  "$PROJECT_DIR/Sources/AudioCore/SoundockRealtimeDiagnostics.c" \
  -framework AudioToolbox -framework CoreAudio -framework CoreFoundation \
  -o "$BUILD_DIR/live-quality-probe"
echo "$BUILD_DIR/live-quality-probe"
