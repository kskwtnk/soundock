#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
OUTPUT_DIR="$PROJECT_DIR/.build/client-delivery-probe"
mkdir -p "$OUTPUT_DIR"
xcrun clang -std=c11 -O2 -Wall -Wextra -Werror \
  "$PROJECT_DIR/Tests/SoundockClientDeliveryProbe.c" \
  -framework CoreFoundation -framework CoreAudio -framework AudioToolbox \
  -o "$OUTPUT_DIR/client-delivery-probe"
echo "$OUTPUT_DIR/client-delivery-probe"
