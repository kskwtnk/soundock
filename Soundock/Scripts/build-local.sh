#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")

/bin/sh "$SCRIPT_DIR/test-driver-control-client.sh"
"$SCRIPT_DIR/test-ring-buffer.sh"
"$SCRIPT_DIR/test-mixer.sh"
"$SCRIPT_DIR/test-realtime-diagnostics.sh"
"$SCRIPT_DIR/test-phase4-diagnostics.sh"
"$SCRIPT_DIR/build-control-service.sh"

xcodebuild -project "$PROJECT_DIR/Soundock.xcodeproj" \
  -scheme Soundock -configuration Debug -sdk macosx \
  -derivedDataPath "$PROJECT_DIR/.build/app" CODE_SIGNING_ALLOWED=NO build

xcodebuild -project "$PROJECT_DIR/Soundock.xcodeproj" \
  -scheme SoundockDriver -configuration Debug -sdk macosx \
  -derivedDataPath "$PROJECT_DIR/.build/driver" CODE_SIGNING_ALLOWED=NO build

APP_BUNDLE="$PROJECT_DIR/.build/app/Build/Products/Debug/Soundock.app"
DRIVER_BUNDLE="$PROJECT_DIR/.build/driver/Build/Products/Debug/SoundockDriver.driver"
APP_ENTITLEMENTS="$PROJECT_DIR/SoundockApp/SoundockApp.entitlements"

# Sign the complete bundles for local HAL testing. Production releases use
# Developer ID identities, hardened runtime, and notarization instead.
/usr/bin/codesign --force --sign - --timestamp=none --entitlements "$APP_ENTITLEMENTS" "$APP_BUNDLE"
/usr/bin/codesign --force --sign - --timestamp=none "$DRIVER_BUNDLE"
/usr/bin/codesign --verify --deep --strict --verbose=2 "$APP_BUNDLE"
/usr/bin/codesign --verify --deep --strict --verbose=2 "$DRIVER_BUNDLE"

echo "App:    $APP_BUNDLE"
echo "Driver: $DRIVER_BUNDLE"
