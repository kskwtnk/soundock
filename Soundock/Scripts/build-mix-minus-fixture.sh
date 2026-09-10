#!/bin/sh
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
mkdir -p "$PROJECT_DIR/.build/mix-minus-fixture"
xcrun clang -std=c11 -O2 -Wall -Wextra -Werror \
  "$PROJECT_DIR/Tests/SoundockMixMinusFixture.c" -framework CoreFoundation -framework CoreAudio -framework AudioToolbox \
  -o "$PROJECT_DIR/.build/mix-minus-fixture/consumer"
