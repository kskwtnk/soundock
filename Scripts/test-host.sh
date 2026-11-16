#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")

# No device capture or launchd changes. Both build channels use this same list.
for suite in routes driver-control-client driver-properties ring-buffer process-routing mixer realtime-diagnostics app-state input-router; do
  /bin/sh "$SCRIPT_DIR/test-$suite.sh"
done
# Compile the HAL probe without launching it or touching audio devices.
xcrun clang -std=c11 -fobjc-arc -fblocks -O2 -Wall -Wextra -Werror -fsyntax-only \
  "$PROJECT_DIR/Tests/SoundockMultiHALProbe.m"
mkdir -p "$PROJECT_DIR/.build/probe-tests"
xcrun clang -std=c11 -O2 -Wall -Wextra -Werror \
  "$PROJECT_DIR/Tests/SoundockProbeAnalysisTests.c" -lm \
  -o "$PROJECT_DIR/.build/probe-tests/analysis"
"$PROJECT_DIR/.build/probe-tests/analysis"
/usr/bin/python3 -m unittest \
  "$PROJECT_DIR/Tests/test_common_mix_analyzer.py" \
  "$PROJECT_DIR/Tests/test_live_quality_analyzer.py" \
  "$PROJECT_DIR/Tests/test_multi_hal_analyzer.py"
