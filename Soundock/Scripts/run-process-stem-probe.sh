#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
APP_BUNDLE="$PROJECT_DIR/.build/process-stem-probe/Soundock Process Stem Probe.app"
RESULTS_DIR="$PROJECT_DIR/.build/process-stem-probe/results/$(date +%Y%m%d-%H%M%S)"

/bin/sh "$SCRIPT_DIR/build-process-stem-probe.sh"
mkdir -p "$RESULTS_DIR"

echo "Two low-volume tones will play for about 12 seconds."
echo "Approve System Audio Recording if macOS asks, then rerun if the first capture is silent."
/usr/bin/open -W -n "$APP_BUNDLE" --args "$RESULTS_DIR"

if [ -f "$RESULTS_DIR/probe-result.txt" ]; then
  /bin/cat "$RESULTS_DIR/probe-result.txt"
fi
python3 "$SCRIPT_DIR/analyze-process-stem-probe.py" \
  "$RESULTS_DIR/stem-440.f32" 440 660
python3 "$SCRIPT_DIR/analyze-process-stem-probe.py" \
  "$RESULTS_DIR/stem-660.f32" 660 440
echo "Results: $RESULTS_DIR"
