#!/bin/sh
# Checks the permissions of several HAL probe apps at the same time, before a
# test starts, so any permission dialogs appear together and never mid-test.
# Usage: check-hal-probe-permissions.sh NAME=NEEDS ...  (e.g. A=mic,tap C=tap)
# mic: microphone; tap: this probe's own muted process tap (System Audio Recording).
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
PROBE_DIR="$PROJECT_DIR/.build/multi-hal-probe"
CHECK_DIR="$PROBE_DIR/permissions/$(date +%Y%m%d-%H%M%S)-$$"
[ "$#" -gt 0 ] || { echo "Usage: $0 NAME=mic,tap ..." >&2; exit 64; }
for spec in "$@"; do
  case "$spec" in A=*|B=*|C=*) ;; *) echo "Unknown probe: $spec" >&2; exit 64 ;; esac
  case "${spec#?=}" in mic|tap|mic,tap) ;; *) echo "Unknown permissions: $spec" >&2; exit 64 ;; esac
done
mkdir -p "$CHECK_DIR"

cleanup() {
  for spec in "$@"; do
    name=${spec%%=*}
    pid=$(cat "$CHECK_DIR/$name.txt.pid" 2>/dev/null || true)
    case "$pid" in
      ''|*[!0-9]*) ;;
      *)
        command=$(ps -ww -p "$pid" -o command= 2>/dev/null || true)
        case "$command" in "$PROBE_DIR/Soundock HAL Probe $name.app/Contents/MacOS/HALProbe "*) kill -TERM "$pid" 2>/dev/null || true ;; esac
        ;;
    esac
  done
}
trap 'cleanup "$@"' EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM

printf 'Checking permissions of the test apps; allow any dialogs that appear. No sound is played.\n'
for spec in "$@"; do
  name=${spec%%=*}
  /usr/bin/open -n -a "$PROBE_DIR/Soundock HAL Probe $name.app" --args \
    permissions "$CHECK_DIR/$name.txt" "${spec#?=}"
done
# Each probe waits up to 60 seconds for a microphone answer.
attempt=0
while [ "$attempt" -lt 750 ]; do
  missing=false
  for spec in "$@"; do
    [ -f "$CHECK_DIR/${spec%%=*}.txt" ] || missing=true
  done
  [ "$missing" = true ] || break
  sleep 0.1
  attempt=$((attempt + 1))
done

failed=false
for spec in "$@"; do
  name=${spec%%=*}
  app="Soundock HAL Probe $name"
  bundle="com.kskwtnk.soundock.hal-probe-$name"
  result="$CHECK_DIR/$name.txt"
  if [ ! -f "$result" ]; then
    printf '  %s: no answer\n' "$app" >&2
    failed=true
    continue
  fi
  mic=$(sed -n 's/^mic=//p' "$result")
  tap=$(sed -n 's/^tap=//p' "$result")
  case "${spec#?=}" in
    *mic*)
      if [ "$mic" = authorized ]; then
        printf '  %s: microphone authorized\n' "$app"
      else
        printf '  %s: microphone %s\n' "$app" "${mic:-unknown}" >&2
        printf '    tccutil reset Microphone %s\n' "$bundle" >&2
        failed=true
      fi
      ;;
  esac
  case "${spec#?=}" in
    *tap*)
      if [ "$tap" = created ]; then
        printf '  %s: muted process tap created\n' "$app"
      else
        printf '  %s: muted process tap failed (status %s)\n' "$app" "${tap:-unknown}" >&2
        printf '    tccutil reset AudioCapture %s\n' "$bundle" >&2
        failed=true
      fi
      ;;
  esac
done
printf 'Tap creation does not prove System Audio Recording; silent capture still fails the test.\n'
if [ "$failed" = true ]; then
  cat >&2 <<'EOF'
Permissions are missing; the test was not started.
An app can look enabled in System Settings > Privacy & Security while the entry
belongs to an older signature that no longer matches the rebuilt app. Remove
that entry with the minus button, or run the tccutil command above, then run
the test again and allow the dialogs.
EOF
  exit 1
fi
