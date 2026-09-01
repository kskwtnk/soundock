#!/bin/sh
set -eu

TARGET_DIR=/Library/Audio/Plug-Ins/HAL
TARGET_BUNDLE="$TARGET_DIR/SoundockDriver.driver"
HELPER_DIR=/Library/PrivilegedHelperTools
HELPER_PATH="$HELPER_DIR/com.kskwtnk.soundock.driver-control"
LAUNCHD_DIR=/Library/LaunchDaemons
LAUNCHD_PATH="$LAUNCHD_DIR/com.kskwtnk.soundock.driver-control.plist"
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
LAUNCHD_SOURCE="$SCRIPT_DIR/../SoundockControlService/com.kskwtnk.soundock.driver-control.plist"

if [ "${1:-}" != "--apply" ] || [ -z "${2:-}" ] || [ -z "${3:-}" ]; then
  echo "Usage: sudo $0 --apply /absolute/path/to/SoundockDriver.driver /absolute/path/to/com.kskwtnk.soundock.driver-control" >&2
  echo "This script never invokes sudo itself." >&2
  exit 64
fi
if [ "$(id -u)" -ne 0 ]; then
  echo "Administrator privileges are required. Review this script, then invoke it with sudo." >&2
  exit 77
fi

SOURCE_BUNDLE=$2
SOURCE_HELPER=$3
if [ ! -d "$SOURCE_BUNDLE" ] || [ "$(basename -- "$SOURCE_BUNDLE")" != "SoundockDriver.driver" ]; then
  echo "Expected an existing SoundockDriver.driver bundle." >&2
  exit 66
fi
if [ ! -f "$SOURCE_HELPER" ] || [ "$(basename -- "$SOURCE_HELPER")" != "com.kskwtnk.soundock.driver-control" ]; then
  echo "Expected the built Soundock control-service executable." >&2
  exit 66
fi
if [ ! -f "$LAUNCHD_SOURCE" ]; then
  echo "Missing launchd plist: $LAUNCHD_SOURCE" >&2
  exit 66
fi

if ! /usr/bin/codesign --verify --deep --strict --verbose=2 "$SOURCE_BUNDLE"; then
  echo "Driver bundle signature verification failed. Run Scripts/build-local.sh again." >&2
  exit 65
fi
if ! /usr/bin/codesign --verify --strict --verbose=2 "$SOURCE_HELPER"; then
  echo "Control service signature verification failed. Run Scripts/build-local.sh again." >&2
  exit 65
fi

/usr/bin/install -d -o root -g wheel -m 755 "$TARGET_DIR"
/usr/bin/install -d -o root -g wheel -m 755 "$HELPER_DIR" "$LAUNCHD_DIR"
/usr/bin/ditto "$SOURCE_BUNDLE" "$TARGET_BUNDLE"
/usr/sbin/chown -R root:wheel "$TARGET_BUNDLE"
/bin/chmod -R go-w "$TARGET_BUNDLE"
/usr/bin/install -o root -g wheel -m 755 "$SOURCE_HELPER" "$HELPER_PATH"
/usr/bin/install -o root -g wheel -m 644 "$LAUNCHD_SOURCE" "$LAUNCHD_PATH"
echo "Installed $TARGET_BUNDLE"
echo "Installed $HELPER_PATH"
echo "Installed $LAUNCHD_PATH"
echo "Restart macOS to load the driver and control service. No service was restarted automatically."
