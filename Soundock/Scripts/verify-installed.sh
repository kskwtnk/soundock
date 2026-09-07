#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")

case "${1:-}" in
  --dev)
    APP="${2:-$PROJECT_DIR/.build/app/Build/Products/Debug/Soundock Dev.app}"
    DRIVER=/Library/Audio/Plug-Ins/HAL/SoundockDevDriver.driver
    HELPER=/Library/PrivilegedHelperTools/com.kskwtnk.soundock.driver-control.dev
    SERVICE_PLIST=/Library/LaunchDaemons/com.kskwtnk.soundock.driver-control.dev.plist
    APP_ID=com.kskwtnk.soundock.dev
    DRIVER_ID=com.kskwtnk.soundock.driver.dev
    DEVICE_UID=com.kskwtnk.soundock.device.dev
    SERVICE_NAME=com.kskwtnk.soundock.driver-control.dev
    ;;
  --release)
    APP=/Applications/Soundock.app
    DRIVER=/Library/Audio/Plug-Ins/HAL/SoundockDriver.driver
    HELPER=/Library/PrivilegedHelperTools/com.kskwtnk.soundock.driver-control
    SERVICE_PLIST=/Library/LaunchDaemons/com.kskwtnk.soundock.driver-control.plist
    APP_ID=com.kskwtnk.soundock
    DRIVER_ID=com.kskwtnk.soundock.driver
    DEVICE_UID=com.kskwtnk.soundock.device
    SERVICE_NAME=com.kskwtnk.soundock.driver-control
    ;;
  *)
    echo "Usage: $0 --dev [absolute-app-path]|--release" >&2
    exit 64
    ;;
esac

for bundle in "$APP" "$DRIVER"; do
  if [ ! -d "$bundle" ]; then
    echo "Missing: $bundle" >&2
    exit 66
  fi
  /usr/bin/codesign --verify --deep --strict --verbose=2 "$bundle"
done
if [ ! -f "$HELPER" ] || [ ! -f "$SERVICE_PLIST" ]; then
  echo "Missing helper or LaunchDaemon plist for $APP_ID." >&2
  exit 66
fi
/usr/bin/codesign --verify --strict --verbose=2 "$HELPER"
/usr/bin/plutil -lint "$SERVICE_PLIST" >/dev/null

ACTUAL_APP_ID=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$APP/Contents/Info.plist")
ACTUAL_DRIVER_ID=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$DRIVER/Contents/Info.plist")
ACTUAL_DEVICE_UID=$(/usr/libexec/PlistBuddy \
  -c 'Print :SoundockVirtualDeviceUID' "$APP/Contents/Info.plist" 2>/dev/null || true)
if [ -z "$ACTUAL_DEVICE_UID" ] && [ "$APP_ID" = "com.kskwtnk.soundock" ]; then
  # Releases before the development channel was introduced used this compiled-in default.
  ACTUAL_DEVICE_UID=com.kskwtnk.soundock.device
fi
ACTUAL_SERVICE_NAME=$(/usr/libexec/PlistBuddy -c \
  'Print :AudioServerPlugIn_MachServices:0' "$DRIVER/Contents/Info.plist")
ACTUAL_PLIST_LABEL=$(/usr/libexec/PlistBuddy -c 'Print :Label' "$SERVICE_PLIST")
ACTUAL_HELPER_ID=$(/usr/bin/codesign -d --verbose=4 "$HELPER" 2>&1 | \
  /usr/bin/sed -n 's/^Identifier=//p')
HELPER_ID_OK=false
if [ "$ACTUAL_HELPER_ID" = "$SERVICE_NAME" ] || \
   { [ "$APP_ID" = "com.kskwtnk.soundock" ] && [ "$ACTUAL_HELPER_ID" = "$APP_ID" ]; }; then
  # 0.2.0 signed the production helper with the app identifier.
  HELPER_ID_OK=true
fi
if [ "$ACTUAL_APP_ID" != "$APP_ID" ] || [ "$ACTUAL_DRIVER_ID" != "$DRIVER_ID" ] || \
   [ "$ACTUAL_DEVICE_UID" != "$DEVICE_UID" ] || \
   [ "$ACTUAL_SERVICE_NAME" != "$SERVICE_NAME" ] || \
   [ "$ACTUAL_PLIST_LABEL" != "$SERVICE_NAME" ] || \
   [ "$HELPER_ID_OK" != "true" ]; then
  echo "Installed components do not belong to the same channel." >&2
  exit 65
fi

echo "Verified channel: $APP_ID"
echo "App version: $(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$APP/Contents/Info.plist") ($(/usr/libexec/PlistBuddy -c 'Print :CFBundleVersion' "$APP/Contents/Info.plist"))"
echo "Driver version: $(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$DRIVER/Contents/Info.plist") ($(/usr/libexec/PlistBuddy -c 'Print :CFBundleVersion' "$DRIVER/Contents/Info.plist"))"
