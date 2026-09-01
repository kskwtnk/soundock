#!/bin/sh
set -eu

TARGET_BUNDLE=/Library/Audio/Plug-Ins/HAL/SoundockDriver.driver

if [ "${1:-}" != "--apply" ]; then
  echo "Usage: sudo $0 --apply" >&2
  echo "This removes only $TARGET_BUNDLE and never invokes sudo itself." >&2
  exit 64
fi
if [ "$(id -u)" -ne 0 ]; then
  echo "Administrator privileges are required. Review this script, then invoke it with sudo." >&2
  exit 77
fi
if [ ! -d "$TARGET_BUNDLE" ]; then
  echo "Driver is not installed: $TARGET_BUNDLE"
  exit 0
fi

/bin/rm -R "$TARGET_BUNDLE"
echo "Removed $TARGET_BUNDLE"
echo "Restart macOS to complete the uninstall. No service was restarted automatically."
