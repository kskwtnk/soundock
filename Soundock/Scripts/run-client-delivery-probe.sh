#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
BINARY="$PROJECT_DIR/.build/client-delivery-probe/client-delivery-probe"
RESULT_DIR="$PROJECT_DIR/.build/client-delivery-probe/results/$(date +%Y%m%d-%H%M%S)"

/bin/sh "$SCRIPT_DIR/build-client-delivery-probe.sh" >/dev/null
mkdir -p "$RESULT_DIR"

cleanup() {
  "$BINARY" mode off >/dev/null 2>&1 || true
}
trap cleanup EXIT HUP INT TERM

echo "Close Soundock Dev and every app using Soundock Dev Virtual Device before this probe."
echo "No audible tone is played; the Debug driver writes client signatures directly to input."

successful_paths=""
for api in legacy auhal; do
  for mode in read-input process-input-in-place process-input-out-of-place; do
    path="$api/$mode"
    "$BINARY" mode "$mode"
    "$BINARY" record "$api" "$RESULT_DIR/$api-$mode-a.f32" 5 &
    first_pid=$!
    "$BINARY" record "$api" "$RESULT_DIR/$api-$mode-b.f32" 5 &
    second_pid=$!
    wait "$first_pid"
    wait "$second_pid"
    if /usr/bin/python3 "$SCRIPT_DIR/analyze-client-delivery-probe.py" \
      "$RESULT_DIR/$api-$mode-a.f32" "$RESULT_DIR/$api-$mode-b.f32"; then
      successful_paths="$successful_paths $path"
    fi
    "$BINARY" mode off || {
      /bin/sleep 1
      "$BINARY" mode off
    }
    /bin/sleep 1
  done
done

echo "Results: $RESULT_DIR"
if [ -z "$successful_paths" ]; then
  echo "FAIL: no client-specific HAL delivery mode passed"
  exit 1
fi
echo "Passing paths:$successful_paths"
