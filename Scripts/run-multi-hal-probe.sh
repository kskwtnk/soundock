#!/bin/sh
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
BUILD_DIR="$PROJECT_DIR/.build/multi-hal-probe"
RESULT_DIR="$BUILD_DIR/results/$(date +%Y%m%d-%H%M%S)-$$"
MODE="${1:-cross}"
OUTPUT="${2:-silent}"
case "$MODE" in cross|shared|third|triple|mic|scope-all|scope-limited) ;; *) echo "Usage: $0 [cross|shared|third|triple|mic|scope-all|scope-limited] [audible|silent]" >&2; exit 64 ;; esac
case "$OUTPUT" in audible|silent) ;; *) echo "Output must be audible or silent." >&2; exit 64 ;; esac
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
trap cleanup EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM

for name in A B C; do
  APP="$BUILD_DIR/Soundock HAL Probe $name.app"
  EXECUTABLE="$APP/Contents/MacOS/HALProbe"
  if [ -f "$EXECUTABLE" ] && [ "$EXECUTABLE" -nt "$PROJECT_DIR/Tests/SoundockMultiHALProbe.m" ] &&
     [ "$EXECUTABLE" -nt "$PROJECT_DIR/Tests/SoundockProbeAnalysis.h" ] &&
     [ "$EXECUTABLE" -nt "$SCRIPT_DIR/run-multi-hal-probe.sh" ] &&
     /usr/bin/codesign --verify --strict "$APP" 2>/dev/null; then
    continue
  fi
  mkdir -p "$APP/Contents/MacOS"
  xcrun clang -std=c11 -fobjc-arc -fblocks -O2 -Wall -Wextra -Werror \
    "$PROJECT_DIR/Tests/SoundockMultiHALProbe.m" -framework AppKit \
    -framework AudioToolbox -framework CoreAudio -o "$EXECUTABLE"
  cat > "$APP/Contents/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleExecutable</key><string>HALProbe</string>
<key>CFBundleIdentifier</key><string>com.kskwtnk.soundock.hal-probe-$name</string>
<key>CFBundleName</key><string>Soundock HAL Probe $name</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>LSUIElement</key><true/>
<key>NSMicrophoneUsageDescription</key><string>Measure the Soundock development input using synthetic tones.</string>
<key>NSAudioCaptureUsageDescription</key><string>Mute this test app's synthetic tones while measuring Soundock.</string>
</dict></plist>
EOF
  /usr/bin/codesign --force --sign - --timestamp=none "$APP"
done
TONE_A=440
TONE_B=660
if [ "$MODE" = mic ]; then
  TONE_A=0
  TONE_B=0
  printf 'Measuring microphone input for 6 seconds; no tones or PCM files.\n'
elif [ "$OUTPUT" = audible ]; then
  printf 'Playing synthetic tones for 10 seconds on External Headphones only; no PCM is saved.\n'
else
  printf 'Playing process-muted synthetic tones for 10 seconds on External Headphones; no PCM is saved.\n'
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
