#!/bin/sh
set -eu

TARGET_BUNDLE=/Library/Audio/Plug-Ins/HAL/SoundockDriver.driver
HELPER_PATH=/Library/PrivilegedHelperTools/com.kskwtnk.soundock.driver-control
LAUNCHD_PATH=/Library/LaunchDaemons/com.kskwtnk.soundock.driver-control.plist

if [ "${1:-}" != "--apply" ]; then
  echo "Usage: sudo $0 --apply" >&2
  echo "This removes only $TARGET_BUNDLE and never invokes sudo itself." >&2
  exit 64
fi
if [ "$(id -u)" -ne 0 ]; then
  echo "Administrator privileges are required. Review this script, then invoke it with sudo." >&2
  exit 77
fi
if [ -d "$TARGET_BUNDLE" ]; then
  /bin/rm -R "$TARGET_BUNDLE"
  echo "Removed $TARGET_BUNDLE"
fi
if [ -f "$HELPER_PATH" ]; then
  /bin/rm "$HELPER_PATH"
  echo "Removed $HELPER_PATH"
fi
if [ -f "$LAUNCHD_PATH" ]; then
  /bin/rm "$LAUNCHD_PATH"
  echo "Removed $LAUNCHD_PATH"
fi
echo "Restart macOS to complete the uninstall. No service was stopped automatically."
