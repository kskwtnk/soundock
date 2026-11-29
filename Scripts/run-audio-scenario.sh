#!/bin/sh
# Runs the audio path scenario against the installed Soundock Dev driver:
# A only -> B started -> A+B playing -> B stopped -> A only again.
# Soundock Dev runs only for the duration of the test, with the synthetic test
# microphone and the given capture mode, and without changing saved settings.
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
PROBE_DIR="$PROJECT_DIR/.build/multi-hal-probe"
RESULT_DIR="$PROJECT_DIR/.build/audio-scenario/results/$(date +%Y%m%d-%H%M%S)-$$"
APP="${SOUNDOCK_DEV_APP:-$PROJECT_DIR/.build/app/Build/Products/Debug/Soundock Dev.app}"
APP_EXECUTABLE="$APP/Contents/MacOS/Soundock Dev"
CAPTURE_MODE=soundockUsers
OUTPUT=silent

usage() {
  echo "Usage: $0 [--capture-mode soundockUsers|allSystemAudio] [--output silent|device=<output device UID or name>]" >&2
  exit 64
}
while [ "$#" -gt 0 ]; do
  case "$1" in
    --capture-mode) [ "$#" -ge 2 ] || usage; CAPTURE_MODE=$2; shift 2 ;;
    --output) [ "$#" -ge 2 ] || usage; OUTPUT=$2; shift 2 ;;
    *) usage ;;
  esac
done
case "$CAPTURE_MODE" in soundockUsers|allSystemAudio) ;; *) usage ;; esac
case "$OUTPUT" in silent|device=?*) ;; *) usage ;; esac

if [ ! -x "$APP_EXECUTABLE" ]; then
  echo "Soundock Dev is not built: $APP. Run Scripts/build-local.sh first." >&2
  exit 1
fi
# Never take over a running instance: its saved settings and clients must stay as they are.
if pgrep -x "Soundock Dev" >/dev/null || pgrep -x Soundock >/dev/null; then
  echo "Quit Soundock and Soundock Dev before running the scenario." >&2
  exit 1
fi
if pgrep -f "Soundock HAL Probe" >/dev/null; then
  echo "A HAL probe is already running; wait for it to finish." >&2
  exit 1
fi

/bin/sh "$SCRIPT_DIR/build-hal-probes.sh"
# Ask for every permission together before Soundock Dev or the test starts.
NEEDS=mic
[ "$OUTPUT" != silent ] || NEEDS=mic,tap
/bin/sh "$SCRIPT_DIR/check-hal-probe-permissions.sh" "A=$NEEDS" "B=$NEEDS"
mkdir -p "$RESULT_DIR/control"
CONTROL="$RESULT_DIR/control"
SOUNDOCK_PID=

cleanup() {
  for name in A B; do
    case "$name" in A) result="$RESULT_DIR/a.txt" ;; B) result="$RESULT_DIR/b.txt" ;; esac
    if [ -f "$result.pid" ]; then
      pid=$(cat "$result.pid")
      case "$pid" in
        ''|*[!0-9]*) ;;
        *)
          command=$(ps -ww -p "$pid" -o command= 2>/dev/null || true)
          case "$command" in "$PROBE_DIR/Soundock HAL Probe $name.app/Contents/MacOS/HALProbe "*) kill -TERM "$pid" 2>/dev/null || true ;; esac
          ;;
      esac
    fi
  done
  if [ -n "$SOUNDOCK_PID" ]; then
    command=$(ps -ww -p "$SOUNDOCK_PID" -o command= 2>/dev/null || true)
    case "$command" in
      "$APP_EXECUTABLE "*)
        kill -TERM "$SOUNDOCK_PID" 2>/dev/null || true
        attempt=0
        while kill -0 "$SOUNDOCK_PID" 2>/dev/null && [ "$attempt" -lt 50 ]; do
          sleep 0.1
          attempt=$((attempt + 1))
        done
        if kill -0 "$SOUNDOCK_PID" 2>/dev/null; then
          echo "Soundock Dev (pid $SOUNDOCK_PID) did not quit; quit it manually." >&2
        fi
        ;;
    esac
  fi
}
trap cleanup EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM

# Launch through LaunchServices so privacy permissions stay attributed to Soundock Dev.
/usr/bin/open -n "$APP" --args --soundock-test-microphone "--soundock-test-capture-mode=$CAPTURE_MODE"
attempt=0
while [ "$attempt" -lt 100 ]; do
  for pid in $(pgrep -x "Soundock Dev" || true); do
    command=$(ps -ww -p "$pid" -o command= 2>/dev/null || true)
    case "$command" in "$APP_EXECUTABLE --soundock-test-microphone "*) SOUNDOCK_PID=$pid ;; esac
  done
  [ -z "$SOUNDOCK_PID" ] || break
  sleep 0.1
  attempt=$((attempt + 1))
done
if [ -z "$SOUNDOCK_PID" ]; then
  echo "Soundock Dev did not start with the test microphone." >&2
  exit 1
fi
# Allow the helper connection and device manifest to settle before clients open.
sleep 3

if [ "$OUTPUT" = silent ]; then
  printf 'Playing process-muted synthetic tones for about 25 seconds on the default output; no PCM is saved.\n'
else
  printf 'Playing audible synthetic tones for about 25 seconds on %s only; no PCM is saved.\n' "${OUTPUT#device=}"
fi
printf 'Soundock Dev: test microphone 1000 Hz, capture mode %s.\n' "$CAPTURE_MODE"

# Explain probe statuses that need the user's action.
permission_hint() {
  [ -f "$1" ] || return 0
  case "$(sed -n 's/^status=//p' "$1")" in
    -13) echo "Allow microphone access for $2 in System Settings > Privacy & Security > Microphone, then run again." >&2 ;;
    -14) echo "$2 has no microphone decision; run again and allow the permission check dialog." >&2 ;;
  esac
}

wait_for() {
  attempt=0
  while [ ! -f "$1" ] && [ "$attempt" -lt "$2" ]; do
    sleep 0.1
    attempt=$((attempt + 1))
  done
  [ -f "$1" ]
}

# A probe that fails before ready writes its result; stop waiting at once.
wait_ready() {
  marker="$1.${2:-ready}"
  attempt=0
  while [ ! -f "$marker" ] && [ ! -f "$1" ] && [ "$attempt" -lt 250 ]; do
    sleep 0.1
    attempt=$((attempt + 1))
  done
  [ -f "$marker" ] && [ ! -f "$1" ]
}

fail_probe() {
  echo "$1" >&2
  for result in "$RESULT_DIR/a.txt" "$RESULT_DIR/b.txt"; do
    if [ -f "$result" ]; then grep -E '^(status|frames)=' "$result" >&2 || true; fi
    if [ -f "$result.stage" ]; then printf '%s: ' "$result" >&2; cat "$result.stage" >&2; printf '\n' >&2; fi
  done
  permission_hint "$RESULT_DIR/a.txt" "Soundock HAL Probe A"
  permission_hint "$RESULT_DIR/b.txt" "Soundock HAL Probe B"
  echo "Status -2 means the Soundock Dev 1/2 input is missing; -5 the output device." >&2
  exit 1
}

stage() {
  printf '%s\n' "$1"
  touch "$CONTROL/$2"
}

A_MARKS=a-start,b-open,b-start,b-tone-on,b-quit,a-again,a-stop
B_MARKS=b-start,b-tone-on,b-quit
/usr/bin/open -n -a "$PROBE_DIR/Soundock HAL Probe A.app" --args scenario \
  com.kskwtnk.soundock.device.dev 440 "$RESULT_DIR/a.txt" "$CONTROL" "$OUTPUT" \
  a-start a-start a-stop "$A_MARKS" -
wait_ready "$RESULT_DIR/a.txt" || fail_probe "Probe A did not become ready."
# Soundock creates the capture graph on its next refresh after A opens input 1.
sleep 2
stage "1 A only" a-start
sleep 4

# B prepares output and permissions first; A's stage 2 starts when B opens
# input 2, so B's launch time is not counted as A's transition.
/usr/bin/open -n -a "$PROBE_DIR/Soundock HAL Probe B.app" --args scenario \
  com.kskwtnk.soundock.device.dev.2 660 "$RESULT_DIR/b.txt" "$CONTROL" "$OUTPUT" \
  b-start b-tone-on b-quit "$B_MARKS" b-open
wait_ready "$RESULT_DIR/b.txt" prepared || fail_probe "Probe B did not prepare."
stage "2 B started" b-open
wait_ready "$RESULT_DIR/b.txt" || fail_probe "Probe B did not become ready."
touch "$CONTROL/b-start"
sleep 4
stage "3 A+B playing" b-tone-on
sleep 4
stage "4 B stopped" b-quit
wait_for "$RESULT_DIR/b.txt" 100 || fail_probe "Probe B did not finish."
sleep 3
stage "5 A only again" a-again
sleep 4
touch "$CONTROL/a-stop"
wait_for "$RESULT_DIR/a.txt" 100 || fail_probe "Probe A did not finish."

printf 'Results: %s\n' "$RESULT_DIR"
/usr/bin/python3 "$SCRIPT_DIR/analyze-audio-scenario.py" "$RESULT_DIR/a.txt" "$RESULT_DIR/b.txt"
