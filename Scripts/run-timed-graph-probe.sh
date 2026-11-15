#!/bin/sh
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
BUILD_DIR="$PROJECT_DIR/.build/timed-graph-probe"
APP="$BUILD_DIR/Soundock Timed Graph Probe.app"
EXECUTABLE="$APP/Contents/MacOS/TimedGraphProbe"
mkdir -p "$APP/Contents/MacOS" "$BUILD_DIR/results"
xcrun clang -std=c11 -fblocks -fobjc-arc -O2 -Wall -Wextra -Werror \
  -I "$PROJECT_DIR/Sources/AudioCore" -I "$PROJECT_DIR/Sources/App" \
  -I "$PROJECT_DIR/Sources/Driver" -I "$PROJECT_DIR/Sources/ControlProtocol" \
  "$PROJECT_DIR/Tests/SoundockTimedGraphProbe.m" \
  "$PROJECT_DIR/Sources/AudioCore/SoundockRingBuffer.c" \
  "$PROJECT_DIR/Sources/AudioCore/SoundockTapRing.c" \
  "$PROJECT_DIR/Sources/AudioCore/SoundockMixer.c" \
  "$PROJECT_DIR/Sources/AudioCore/SoundockRealtimeDiagnostics.c" \
  -framework Foundation -framework CoreAudio -framework AudioToolbox \
  -o "$EXECUTABLE"
cat > "$APP/Contents/Info.plist" <<'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleExecutable</key><string>TimedGraphProbe</string>
<key>CFBundleIdentifier</key><string>com.kskwtnk.soundock.timed-graph-probe</string>
<key>CFBundleName</key><string>Soundock Timed Graph Probe</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>LSUIElement</key><true/>
<key>NSAudioCaptureUsageDescription</key><string>Capture only the probe's synthetic test tones.</string>
</dict></plist>
EOF
/usr/bin/codesign --force --sign - --timestamp=none \
  --entitlements "$PROJECT_DIR/Sources/App/SoundockApp.entitlements" "$APP"
if [ "${1:-}" = "--build-only" ]; then
  printf 'Probe: %s\n' "$APP"
  exit 0
fi
RESULT="$BUILD_DIR/results/$(date +%Y%m%d-%H%M%S)-$$.txt"
printf 'Playing two synthetic tones; a system-audio permission prompt may appear.\n'
/usr/bin/open -n -a "$APP" --args "$RESULT"
attempt=0
while [ ! -f "$RESULT" ] && [ "$attempt" -lt 45 ]; do
  sleep 1
  attempt=$((attempt + 1))
done
if [ ! -f "$RESULT" ]; then
  if [ -f "$RESULT.pid" ]; then
    PID=$(cat "$RESULT.pid")
    case "$PID" in
      ''|*[!0-9]*) ;;
      *)
        COMMAND=$(ps -ww -p "$PID" -o command= 2>/dev/null || true)
        if [ "$COMMAND" = "$EXECUTABLE $RESULT" ]; then
          kill -TERM "$PID" 2>/dev/null || true
        fi
        ;;
    esac
  fi
  printf 'Probe did not finish. Check System Audio Recording permission.\n' >&2
  exit 1
fi
cat "$RESULT"
grep -qx 'result=pass' "$RESULT"
