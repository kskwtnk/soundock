#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
APP="$PROJECT_DIR/.build/app/Build/Products/Debug/Soundock Dev.app"
APP_EXEC="$APP/Contents/MacOS/Soundock Dev"
PROBE=$(/bin/sh "$SCRIPT_DIR/build-live-quality-probe.sh")
RESULT_DIR="$PROJECT_DIR/.build/live-quality-results/$(date +%Y%m%d-%H%M%S)"
TIMELINE="$RESULT_DIR/timeline.jsonl"
mkdir -p "$RESULT_DIR"
: > "$TIMELINE"

if [ ! -x "$APP_EXEC" ]; then
  echo "Debug app is missing. Run ./Soundock/Scripts/build-local.sh first." >&2
  exit 1
fi

marker() {
  /usr/bin/python3 -c \
    'import json,sys,time; print(json.dumps({"source":"marker","unix_time":time.time(),"event":sys.argv[1],"phase":sys.argv[2]}))' \
    "$1" "$2" >> "$TIMELINE"
}

app_pid=""
probe_pid=""
cleanup() {
  if [ -n "$probe_pid" ]; then
    kill -TERM "$probe_pid" 2>/dev/null || true
    wait "$probe_pid" 2>/dev/null || true
  fi
  if [ -n "$app_pid" ]; then
    kill -TERM "$app_pid" 2>/dev/null || true
    wait "$app_pid" 2>/dev/null || true
  fi
}
trap cleanup EXIT HUP INT TERM

echo "Close Soundock/Soundock Dev before continuing. This fixture saves metrics only, not PCM."
echo "It adds one silent diagnostic input client while it measures the final virtual-input PCM."
printf "Press Return to launch the Debug app and probe: "
read -r _

SOUNDOCK_DEBUG_DIAGNOSTICS_PATH="$TIMELINE" "$APP_EXEC" \
  > "$RESULT_DIR/app-console.log" 2>&1 &
app_pid=$!
app_metrics_ready=0
for _attempt in 1 2 3 4 5 6 7 8 9 10; do
  if /usr/bin/grep -q 'soundock-app' "$TIMELINE"; then
    app_metrics_ready=1
    break
  fi
  if ! kill -0 "$app_pid" 2>/dev/null; then
    echo "Soundock Dev exited before diagnostics started. See $RESULT_DIR/app-console.log" >&2
    exit 1
  fi
  sleep 1
done
if [ "$app_metrics_ready" -ne 1 ]; then
  echo "Soundock Dev did not publish app-stage metrics. Rebuild the Debug app." >&2
  exit 1
fi
"$PROBE" 1800 >> "$TIMELINE" 2> "$RESULT_DIR/probe.log" &
probe_pid=$!

capture_phase() {
  phase=$1
  instruction=$2
  echo
  echo "$instruction"
  printf "When ready, press Return; metrics will be collected for 10 seconds: "
  read -r _
  marker start "$phase"
  sleep 10
  marker end "$phase"
}

echo
echo "Select no physical mic in Soundock Dev and keep Meet/ChatGPT closed."
printf "When ready, press Return; the probe will play and measure a 440 Hz system-only tone for 10 seconds: "
read -r _
kill -USR1 "$probe_pid"
marker start system-only
sleep 10
marker end system-only
kill -USR2 "$probe_pid"
capture_phase microphone-only \
  "Select the physical mic, stop all deliberate system playback, and speak steadily."
capture_phase system-plus-microphone \
  "Keep the physical mic selected, play clean system audio, and speak steadily."
capture_phase meet-only \
  "Open Meet only, select Soundock Dev Virtual Device as its input, and exercise mic plus browser playback."
capture_phase chatgpt-open \
  "Open ChatGPT but do not start GPT-Live. Keep the same Meet activity."
capture_phase gpt-live-idle \
  "Start GPT-Live but keep GPT silent. Keep the same Meet activity."
capture_phase gpt-live-speaking \
  "Make GPT-Live produce audio while Meet remains active."
capture_phase gpt-live-output-ended \
  "Let GPT-Live finish speaking but leave the Live session running."
capture_phase post-chatgpt-stop \
  "Stop GPT-Live or quit ChatGPT, then exercise the same Meet audio again."

cleanup
app_pid=""
probe_pid=""
trap - EXIT HUP INT TERM
/usr/bin/python3 "$SCRIPT_DIR/analyze-live-quality-diagnostics.py" "$TIMELINE" \
  | tee "$RESULT_DIR/summary.txt"
echo "Results: $RESULT_DIR"
