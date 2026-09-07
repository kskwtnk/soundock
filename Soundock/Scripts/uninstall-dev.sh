#!/bin/sh
set -eu

if [ "${1:-}" != "--apply" ]; then
  echo "Usage: sudo $0 --apply" >&2
  echo "This removes only Soundock Dev components." >&2
  exit 64
fi
if [ "$(id -u)" -ne 0 ]; then
  echo "Administrator privileges are required. Review this script, then invoke it with sudo." >&2
  exit 77
fi

for path in \
  /Library/Audio/Plug-Ins/HAL/SoundockDevDriver.driver \
  /Library/PrivilegedHelperTools/com.kskwtnk.soundock.driver-control.dev \
  /Library/LaunchDaemons/com.kskwtnk.soundock.driver-control.dev.plist
do
  if [ -e "$path" ]; then
    /bin/rm -R "$path"
    echo "Removed $path"
  fi
done

echo "Production Soundock components were not changed. Restart macOS to complete removal."
