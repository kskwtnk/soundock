#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
SIGN_IDENTITY=${SOUNDOCK_DEVELOPMENT_SIGN_IDENTITY:--}

/bin/sh "$SCRIPT_DIR/test-routes.sh"
/bin/sh "$SCRIPT_DIR/test-client-delivery-probe.sh"
/usr/bin/python3 -m unittest "$PROJECT_DIR/Tests/test_common_mix_analyzer.py"
/usr/bin/python3 -m unittest "$PROJECT_DIR/Tests/test_live_quality_analyzer.py"
/bin/sh "$SCRIPT_DIR/build-live-quality-probe.sh" >/dev/null
/bin/sh "$SCRIPT_DIR/test-driver-control-client.sh"
"$SCRIPT_DIR/test-ring-buffer.sh"
"$SCRIPT_DIR/test-mixer.sh"
"$SCRIPT_DIR/test-realtime-diagnostics.sh"
"$SCRIPT_DIR/test-app-state.sh"
SOUNDOCK_DEVELOPMENT_SIGN_IDENTITY="$SIGN_IDENTITY" \
  /bin/sh "$SCRIPT_DIR/test-process-stem-probe.sh"
SOUNDOCK_SIGN_IDENTITY="$SIGN_IDENTITY" "$SCRIPT_DIR/build-control-service.sh" --dev

xcodebuild -project "$PROJECT_DIR/Soundock.xcodeproj" \
  -scheme Soundock -configuration Debug -sdk macosx \
  -derivedDataPath "$PROJECT_DIR/.build/app" CODE_SIGNING_ALLOWED=NO build

xcodebuild -project "$PROJECT_DIR/Soundock.xcodeproj" \
  -scheme SoundockDriver -configuration Debug -sdk macosx \
  -derivedDataPath "$PROJECT_DIR/.build/driver" CODE_SIGNING_ALLOWED=NO build

APP_BUNDLE="$PROJECT_DIR/.build/app/Build/Products/Debug/Soundock Dev.app"
DRIVER_BUNDLE="$PROJECT_DIR/.build/driver/Build/Products/Debug/SoundockDevDriver.driver"
APP_ENTITLEMENTS="$PROJECT_DIR/SoundockApp/SoundockApp.entitlements"

if ! /usr/bin/strings "$APP_BUNDLE/Contents/MacOS/Soundock Dev" |
  /usr/bin/grep -q SOUNDOCK_DEBUG_DIAGNOSTICS_PATH; then
  echo "Debug app must include the explicitly enabled diagnostics recorder." >&2
  exit 65
fi

# Sign the complete bundles for local HAL testing. Production releases use
# Developer ID identities, hardened runtime, and notarization instead.
if [ "$SIGN_IDENTITY" = "-" ]; then
  /usr/bin/codesign --force --sign - --timestamp=none \
    --entitlements "$APP_ENTITLEMENTS" "$APP_BUNDLE"
  /usr/bin/codesign --force --sign - --timestamp=none "$DRIVER_BUNDLE"
else
  /usr/bin/codesign --force --sign "$SIGN_IDENTITY" --options runtime --timestamp \
    --entitlements "$APP_ENTITLEMENTS" "$APP_BUNDLE"
  /usr/bin/codesign --force --sign "$SIGN_IDENTITY" --options runtime --timestamp "$DRIVER_BUNDLE"
fi
/usr/bin/codesign --verify --deep --strict --verbose=2 "$APP_BUNDLE"
/usr/bin/codesign --verify --deep --strict --verbose=2 "$DRIVER_BUNDLE"

if [ "$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$APP_BUNDLE/Contents/Info.plist")" != \
     "com.kskwtnk.soundock.dev" ]; then
  echo "Debug app must use the development bundle identifier." >&2
  exit 65
fi
if [ "$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$DRIVER_BUNDLE/Contents/Info.plist")" != \
     "com.kskwtnk.soundock.driver.dev" ]; then
  echo "Debug driver must use the development bundle identifier." >&2
  exit 65
fi
if [ "$(/usr/libexec/PlistBuddy -c 'Print :SoundockVirtualDeviceUID' "$APP_BUNDLE/Contents/Info.plist")" != \
     "com.kskwtnk.soundock.device.dev" ]; then
  echo "Debug app must resolve the development virtual device." >&2
  exit 65
fi
if [ "$(/usr/libexec/PlistBuddy -c 'Print :AudioServerPlugIn_MachServices:0' "$DRIVER_BUNDLE/Contents/Info.plist")" != \
     "com.kskwtnk.soundock.driver-control.dev" ]; then
  echo "Debug driver must use the development control service." >&2
  exit 65
fi

echo "App:    $APP_BUNDLE"
echo "Driver: $DRIVER_BUNDLE"
