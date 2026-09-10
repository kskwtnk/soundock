#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
BUILD_DIR="$PROJECT_DIR/.build/process-stem-probe"
APP_BUNDLE="$BUILD_DIR/Soundock Process Stem Probe.app"
CONTENTS="$APP_BUNDLE/Contents"
SIGN_IDENTITY=${SOUNDOCK_DEVELOPMENT_SIGN_IDENTITY:--}

/bin/rm -rf "$APP_BUNDLE"
mkdir -p "$CONTENTS/MacOS" "$CONTENTS/Resources"
cp "$PROJECT_DIR/Tests/ProcessStemProbe-Info.plist" "$CONTENTS/Info.plist"

xcrun clang -std=c11 -O2 -Wall -Wextra -Werror \
  -mmacosx-version-min=14.2 \
  "$PROJECT_DIR/Tests/SoundockStemTone.c" \
  -framework AudioToolbox -framework CoreAudio \
  -o "$CONTENTS/Resources/SoundockStemTone"

xcrun clang -std=c11 -fobjc-arc -O2 -Wall -Wextra -Werror \
  -mmacosx-version-min=14.2 \
  "$PROJECT_DIR/Tests/SoundockProcessStemProbe.m" \
  -framework Foundation -framework AudioToolbox -framework CoreAudio \
  -o "$CONTENTS/MacOS/SoundockProcessStemProbe"

if [ "$SIGN_IDENTITY" = "-" ]; then
  /usr/bin/codesign --force --sign - --timestamp=none "$APP_BUNDLE"
else
  /usr/bin/codesign --force --sign "$SIGN_IDENTITY" --options runtime --timestamp "$APP_BUNDLE"
fi
/usr/bin/codesign --verify --deep --strict --verbose=2 "$APP_BUNDLE"

echo "$APP_BUNDLE"
