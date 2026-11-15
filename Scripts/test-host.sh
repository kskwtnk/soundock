#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")

# No device capture or launchd changes. Both build channels use this same list.
for suite in routes driver-control-client driver-properties ring-buffer timed-tap-ring process-routing mixer realtime-diagnostics app-state input-router; do
  /bin/sh "$SCRIPT_DIR/test-$suite.sh"
done
/usr/bin/python3 -m unittest \
  "$PROJECT_DIR/Tests/test_common_mix_analyzer.py" \
  "$PROJECT_DIR/Tests/test_live_quality_analyzer.py"
