#!/bin/sh
set -eu

DRIVER_TARGET=/Library/Audio/Plug-Ins/HAL/SoundockDevDriver.driver
HELPER_TARGET=/Library/PrivilegedHelperTools/com.kskwtnk.soundock.driver-control.dev
PLIST_TARGET=/Library/LaunchDaemons/com.kskwtnk.soundock.driver-control.dev.plist
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PLIST_SOURCE="$SCRIPT_DIR/../SoundockControlService/com.kskwtnk.soundock.driver-control.dev.plist"

if [ "${1:-}" != "--apply" ] || [ -z "${2:-}" ] || [ -z "${3:-}" ]; then
  echo "Usage: sudo $0 --apply /absolute/path/to/SoundockDevDriver.driver /absolute/path/to/com.kskwtnk.soundock.driver-control.dev" >&2
  exit 64
fi
if [ "$(id -u)" -ne 0 ]; then
  echo "Administrator privileges are required. Review this script, then invoke it with sudo." >&2
  exit 77
fi

DRIVER_SOURCE=$2
HELPER_SOURCE=$3
case "$DRIVER_SOURCE" in
  /*) ;;
  *) echo "Driver path must be absolute." >&2; exit 64 ;;
esac
case "$HELPER_SOURCE" in
  /*) ;;
  *) echo "Control-service path must be absolute." >&2; exit 64 ;;
esac
if [ ! -d "$DRIVER_SOURCE" ] || [ "$(basename -- "$DRIVER_SOURCE")" != "SoundockDevDriver.driver" ]; then
  echo "Expected an existing SoundockDevDriver.driver bundle." >&2
  exit 66
fi
if [ ! -f "$HELPER_SOURCE" ] || [ "$(basename -- "$HELPER_SOURCE")" != "com.kskwtnk.soundock.driver-control.dev" ]; then
  echo "Expected the development control-service executable." >&2
  exit 66
fi
if [ "$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$DRIVER_SOURCE/Contents/Info.plist")" != \
     "com.kskwtnk.soundock.driver.dev" ]; then
  echo "Refusing to install a non-development driver." >&2
  exit 65
fi

/usr/bin/codesign --verify --deep --strict --verbose=2 "$DRIVER_SOURCE"
/usr/bin/codesign --verify --strict --verbose=2 "$HELPER_SOURCE"
HELPER_IDENTIFIER=$(/usr/bin/codesign -d --verbose=4 "$HELPER_SOURCE" 2>&1 | \
  /usr/bin/sed -n 's/^Identifier=//p')
if [ "$HELPER_IDENTIFIER" != "com.kskwtnk.soundock.driver-control.dev" ]; then
  echo "Refusing to install a non-development control service." >&2
  exit 65
fi
/usr/bin/install -d -o root -g wheel -m 755 "/Library/Audio/Plug-Ins/HAL" \
  /Library/PrivilegedHelperTools /Library/LaunchDaemons
if [ -e "$DRIVER_TARGET" ]; then
  /bin/rm -R "$DRIVER_TARGET"
fi
/usr/bin/ditto "$DRIVER_SOURCE" "$DRIVER_TARGET"
/usr/sbin/chown -R root:wheel "$DRIVER_TARGET"
/bin/chmod -R go-w "$DRIVER_TARGET"
/usr/bin/install -o root -g wheel -m 755 "$HELPER_SOURCE" "$HELPER_TARGET"
/usr/bin/install -o root -g wheel -m 644 "$PLIST_SOURCE" "$PLIST_TARGET"

echo "Installed development driver and helper only. Production Soundock paths were not changed."
echo "Restart macOS before using Soundock Dev Virtual Device."
