#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
BUILD_DIR="$PROJECT_DIR/.build/test-audio"
GENERATOR="$BUILD_DIR/SoundockPhase2Tone"
OUTPUT="$BUILD_DIR/soundock-phase2-test.wav"

/bin/mkdir -p "$BUILD_DIR"
xcrun clang -std=c11 -Wall -Wextra -Werror \
  "$PROJECT_DIR/Tests/SoundockPhase2Tone.c" \
  -o "$GENERATOR"
"$GENERATOR" "$OUTPUT"

echo "Test tone: $OUTPUT"
echo "0-1 s: left 440 Hz; 1-2 s: right 660 Hz; 2-10 s: both channels"
