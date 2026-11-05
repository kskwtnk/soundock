#!/bin/sh
set -eu

APP_BUNDLE=/Applications/Soundock.app
DRIVER_BUNDLE=/Library/Audio/Plug-Ins/HAL/SoundockDriver.driver
HELPER_PATH=/Library/PrivilegedHelperTools/com.kskwtnk.soundock.driver-control
LAUNCHD_PATH=/Library/LaunchDaemons/com.kskwtnk.soundock.driver-control.plist

if [ "${1:-}" != "--apply" ]; then
  echo "Usage: sudo $0 --apply" >&2
  echo "This removes Soundock app, driver, control helper, and launchd plist. It never invokes sudo itself." >&2
  exit 64
fi
if [ "$(id -u)" -ne 0 ]; then
  echo "Administrator privileges are required. Review this script, then invoke it with sudo." >&2
  exit 77
fi

for path in "$APP_BUNDLE" "$DRIVER_BUNDLE" "$HELPER_PATH" "$LAUNCHD_PATH"; do
  if [ -e "$path" ]; then
    /bin/rm -R "$path"
    echo "Removed $path"
  fi
done
echo "Restart macOS to complete the uninstall. No service was stopped automatically."
