#!/bin/sh
# Builds the separately bundled HAL probe apps A, B and C into
# .build/multi-hal-probe. Each bundle has its own identity so Soundock treats
# the probes as distinct client applications.
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
BUILD_DIR="$PROJECT_DIR/.build/multi-hal-probe"
# A fixed identity (e.g. Apple Development) keeps microphone and System Audio
# Recording permissions across rebuilds; ad-hoc signatures change every build.
# Hardened runtime is not used, so no audio-input entitlement is needed.
SIGN_IDENTITY=${SOUNDOCK_DEVELOPMENT_SIGN_IDENTITY:--}

for name in A B C; do
  APP="$BUILD_DIR/Soundock HAL Probe $name.app"
  EXECUTABLE="$APP/Contents/MacOS/HALProbe"
  # Outside the bundle so it is not part of the sealed resources.
  STAMP="$BUILD_DIR/.sign-identity-$name"
  if [ -f "$EXECUTABLE" ] && [ -f "$STAMP" ] && [ "$(cat "$STAMP")" = "$SIGN_IDENTITY" ] && [ "$EXECUTABLE" -nt "$PROJECT_DIR/Tests/SoundockMultiHALProbe.m" ] &&
     [ "$EXECUTABLE" -nt "$PROJECT_DIR/Tests/SoundockProbeAnalysis.h" ] &&
     [ "$EXECUTABLE" -nt "$SCRIPT_DIR/build-hal-probes.sh" ] &&
     /usr/bin/codesign --verify --strict "$APP" 2>/dev/null; then
    continue
  fi
  mkdir -p "$APP/Contents/MacOS"
  xcrun clang -std=c11 -fobjc-arc -fblocks -O2 -Wall -Wextra -Werror \
    "$PROJECT_DIR/Tests/SoundockMultiHALProbe.m" -framework AppKit -framework AVFoundation \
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
  rm -f "$STAMP"
  /usr/bin/codesign --force --sign "$SIGN_IDENTITY" --timestamp=none "$APP"
  printf '%s' "$SIGN_IDENTITY" > "$STAMP"
done
