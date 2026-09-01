#!/bin/sh
set -eu

TARGET_DIR=/Library/Audio/Plug-Ins/HAL
TARGET_BUNDLE="$TARGET_DIR/SoundockDriver.driver"

if [ "${1:-}" != "--apply" ] || [ -z "${2:-}" ]; then
  echo "Usage: sudo $0 --apply /absolute/path/to/SoundockDriver.driver" >&2
  echo "This script never invokes sudo itself." >&2
  exit 64
fi
if [ "$(id -u)" -ne 0 ]; then
  echo "Administrator privileges are required. Review this script, then invoke it with sudo." >&2
  exit 77
fi

SOURCE_BUNDLE=$2
if [ ! -d "$SOURCE_BUNDLE" ] || [ "$(basename -- "$SOURCE_BUNDLE")" != "SoundockDriver.driver" ]; then
  echo "Expected an existing SoundockDriver.driver bundle." >&2
  exit 66
fi

if ! /usr/bin/codesign --verify --deep --strict --verbose=2 "$SOURCE_BUNDLE"; then
  echo "Driver bundle signature verification failed. Run Scripts/build-local.sh again." >&2
  exit 65
fi

/usr/bin/install -d -o root -g wheel -m 755 "$TARGET_DIR"
/usr/bin/ditto "$SOURCE_BUNDLE" "$TARGET_BUNDLE"
/usr/sbin/chown -R root:wheel "$TARGET_BUNDLE"
/bin/chmod -R go-w "$TARGET_BUNDLE"
echo "Installed $TARGET_BUNDLE"
echo "Restart macOS to load the driver. No service was restarted automatically."
