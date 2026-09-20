#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
BINARY="$PROJECT_DIR/.build/common-mix-fixture/consumer"
RESULT_DIR="$PROJECT_DIR/.build/common-mix-results/$(date +%Y%m%d-%H%M%S)"

echo "Keep Soundock Dev running, select no physical microphone, and use headphones."
echo "Both low-volume tones will play for 15 seconds."
/bin/sh "$SCRIPT_DIR/build-common-mix-fixture.sh"
mkdir -p "$RESULT_DIR"

"$BINARY" 440 1 "$RESULT_DIR/a" &
PID_A=$!
"$BINARY" 660 1 "$RESULT_DIR/b" &
PID_B=$!
wait "$PID_A"
wait "$PID_B"

status=0
/usr/bin/python3 "$SCRIPT_DIR/analyze-common-mix-fixture.py" \
  "$RESULT_DIR/a-0.f32" 440 660 || status=1
/usr/bin/python3 "$SCRIPT_DIR/analyze-common-mix-fixture.py" \
  "$RESULT_DIR/b-0.f32" 440 660 || status=1

echo "Results: $RESULT_DIR"
if [ "$status" -ne 0 ]; then
  echo "FAIL: the common mix was not delivered to both clients" >&2
  exit 1
fi
echo "PASS: both clients received the common active-consumer mix"
