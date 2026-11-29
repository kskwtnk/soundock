#!/bin/sh
# Builds the separately bundled HAL probe apps A, B and C into
# .build/multi-hal-probe. Each bundle has its own identity so Soundock treats
# the probes as distinct client applications.
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
BUILD_DIR="$PROJECT_DIR/.build/multi-hal-probe"

for name in A B C; do
  APP="$BUILD_DIR/Soundock HAL Probe $name.app"
  EXECUTABLE="$APP/Contents/MacOS/HALProbe"
  if [ -f "$EXECUTABLE" ] && [ "$EXECUTABLE" -nt "$PROJECT_DIR/Tests/SoundockMultiHALProbe.m" ] &&
     [ "$EXECUTABLE" -nt "$PROJECT_DIR/Tests/SoundockProbeAnalysis.h" ] &&
     [ "$EXECUTABLE" -nt "$SCRIPT_DIR/build-hal-probes.sh" ] &&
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
