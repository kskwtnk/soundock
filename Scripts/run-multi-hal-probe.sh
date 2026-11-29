#!/bin/sh
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
BUILD_DIR="$PROJECT_DIR/.build/multi-hal-probe"
RESULT_DIR="$BUILD_DIR/results/$(date +%Y%m%d-%H%M%S)-$$"
MODE="${1:-cross}"
OUTPUT="${2:-silent}"
case "$MODE" in cross|shared|third|triple|mic|scope-all|scope-limited) ;; *) echo "Usage: $0 [cross|shared|third|triple|mic|scope-all|scope-limited] [silent|device=<output device UID or name>]" >&2; exit 64 ;; esac
case "$OUTPUT" in silent|device=?*) ;; *) echo "Output must be silent or device=<output device UID or name>." >&2; exit 64 ;; esac
[ "$#" -le 2 ] || exit 64
THREE=false
case "$MODE" in shared|triple|scope-all|scope-limited) THREE=true ;; esac
mkdir -p "$RESULT_DIR"

cleanup() {
  for name in A B C; do
    case "$name" in A) result="$RESULT_DIR/a.txt" ;; B) result="$RESULT_DIR/b.txt" ;; C) result="$RESULT_DIR/c.txt" ;; esac
    if [ -f "$result.pid" ]; then
      pid=$(cat "$result.pid")
      case "$pid" in
        ''|*[!0-9]*) ;;
        *)
          command=$(ps -ww -p "$pid" -o command= 2>/dev/null || true)
          case "$command" in "$BUILD_DIR/Soundock HAL Probe $name.app/Contents/MacOS/HALProbe "*) kill -TERM "$pid" 2>/dev/null || true ;; esac
          ;;
      esac
    fi
  done
}
# Explain probe statuses that need the user's action.
permission_hint() {
  [ -f "$1" ] || return 0
  case "$(sed -n 's/^status=//p' "$1")" in
    -13) echo "Allow microphone access for $2 in System Settings > Privacy & Security > Microphone, then run again." >&2 ;;
    -14) echo "$2 has no microphone decision; run again and allow the permission check dialog." >&2 ;;
  esac
}
trap cleanup EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM

/bin/sh "$SCRIPT_DIR/build-hal-probes.sh"
# Ask for every permission together before any probe measures.
NEEDS=mic
[ "$OUTPUT" != silent ] || NEEDS=mic,tap
[ "$MODE" != mic ] || NEEDS=mic
set -- "A=$NEEDS" "B=$NEEDS"
case "$MODE" in
  shared|triple) set -- "$@" "C=$NEEDS" ;;
  scope-all|scope-limited) [ "$OUTPUT" != silent ] || set -- "$@" C=tap ;;
esac
/bin/sh "$SCRIPT_DIR/check-hal-probe-permissions.sh" "$@"
TONE_A=440
TONE_B=660
if [ "$MODE" = mic ]; then
  TONE_A=0
  TONE_B=0
  printf 'Measuring microphone input for 6 seconds; no tones or PCM files.\n'
elif [ "$OUTPUT" != silent ]; then
  printf 'Playing audible synthetic tones for 10 seconds on %s only; no PCM is saved.\n' "${OUTPUT#device=}"
else
  printf 'Playing process-muted synthetic tones for 10 seconds on the default output; no PCM is saved.\n'
fi
/usr/bin/open -n -a "$BUILD_DIR/Soundock HAL Probe A.app" --args \
  com.kskwtnk.soundock.device.dev "$TONE_A" "$RESULT_DIR/a.txt" "$RESULT_DIR/start" "$OUTPUT"
sleep 4
SECOND_UID=com.kskwtnk.soundock.device.dev.2
if [ "$MODE" = shared ]; then SECOND_UID=com.kskwtnk.soundock.device.dev; fi
if [ "$MODE" = third ]; then SECOND_UID=com.kskwtnk.soundock.device.dev.3; fi
/usr/bin/open -n -a "$BUILD_DIR/Soundock HAL Probe B.app" --args \
  "$SECOND_UID" "$TONE_B" "$RESULT_DIR/b.txt" "$RESULT_DIR/start" "$OUTPUT"
if [ "$THREE" = true ]; then
  sleep 4
  THIRD_UID=com.kskwtnk.soundock.device.dev.2
  if [ "$MODE" = triple ]; then THIRD_UID=com.kskwtnk.soundock.device.dev.3; fi
  case "$MODE" in scope-all|scope-limited) THIRD_UID=- ;; esac
  /usr/bin/open -n -a "$BUILD_DIR/Soundock HAL Probe C.app" --args \
    "$THIRD_UID" 880 "$RESULT_DIR/c.txt" "$RESULT_DIR/start" "$OUTPUT"
fi
attempt=0
while { [ ! -f "$RESULT_DIR/a.txt.ready" ] || [ ! -f "$RESULT_DIR/b.txt.ready" ] ||
        { [ "$THREE" = true ] && [ ! -f "$RESULT_DIR/c.txt.ready" ]; }; } &&
      [ ! -f "$RESULT_DIR/a.txt" ] && [ ! -f "$RESULT_DIR/b.txt" ] &&
      { [ "$THREE" = false ] || [ ! -f "$RESULT_DIR/c.txt" ]; } && [ "$attempt" -lt 20 ]; do
  sleep 1
  attempt=$((attempt + 1))
done
if [ ! -f "$RESULT_DIR/a.txt.ready" ] || [ ! -f "$RESULT_DIR/b.txt.ready" ] ||
   { [ "$THREE" = true ] && [ ! -f "$RESULT_DIR/c.txt.ready" ]; }; then
  echo "Probe inputs did not become ready." >&2
  for result in "$RESULT_DIR/a.txt" "$RESULT_DIR/b.txt" "$RESULT_DIR/c.txt"; do
    if [ -f "$result" ]; then cat "$result"; fi
    if [ -f "$result.stage" ]; then printf '%s: ' "$result"; cat "$result.stage"; printf '\n'; fi
  done
  permission_hint "$RESULT_DIR/a.txt" "Soundock HAL Probe A"
  permission_hint "$RESULT_DIR/b.txt" "Soundock HAL Probe B"
  permission_hint "$RESULT_DIR/c.txt" "Soundock HAL Probe C"
  exit 1
fi
sleep 2
touch "$RESULT_DIR/start"
attempt=0
while { [ ! -f "$RESULT_DIR/a.txt" ] || [ ! -f "$RESULT_DIR/b.txt" ] ||
        { [ "$THREE" = true ] && [ ! -f "$RESULT_DIR/c.txt" ]; }; } && [ "$attempt" -lt 20 ]; do
  sleep 1
  attempt=$((attempt + 1))
done
if [ ! -f "$RESULT_DIR/a.txt" ] || [ ! -f "$RESULT_DIR/b.txt" ] ||
   { [ "$THREE" = true ] && [ ! -f "$RESULT_DIR/c.txt" ]; }; then
  echo "Probe did not finish; check application and audio permissions." >&2
  exit 1
fi
cat "$RESULT_DIR/a.txt" "$RESULT_DIR/b.txt"
if [ "$THREE" = true ]; then cat "$RESULT_DIR/c.txt"; fi
/usr/bin/python3 "$SCRIPT_DIR/analyze-multi-hal-probe.py" \
  "$MODE" "$RESULT_DIR/a.txt" "$RESULT_DIR/b.txt" "$RESULT_DIR/c.txt"
