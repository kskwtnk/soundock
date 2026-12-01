#!/bin/sh
set -eu

usage() {
  echo "Usage: SOUNDOCK_DEVELOPER_ID_APPLICATION='Developer ID Application: Name (TEAMID)' \\" >&2
  echo "       SOUNDOCK_DEVELOPER_ID_INSTALLER='Developer ID Installer: Name (TEAMID)' \\" >&2
  echo "       $0 VERSION" >&2
  echo "Builds a signed, but not notarized, installer pkg in .build/releases/." >&2
  exit 64
}

if [ "$#" -ne 1 ]; then
  usage
fi

VERSION=$1
case "$VERSION" in
  ''|*[!0-9.]*|.*|*.) usage ;;
esac

APPLICATION_IDENTITY=${SOUNDOCK_DEVELOPER_ID_APPLICATION:-}
INSTALLER_IDENTITY=${SOUNDOCK_DEVELOPER_ID_INSTALLER:-}
if [ -z "$APPLICATION_IDENTITY" ] || [ -z "$INSTALLER_IDENTITY" ]; then
  echo "Both SOUNDOCK_DEVELOPER_ID_APPLICATION and SOUNDOCK_DEVELOPER_ID_INSTALLER are required." >&2
  usage
fi

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
RELEASE_DIR="$PROJECT_DIR/.build/releases"
/bin/mkdir -p "$PROJECT_DIR/.build"
WORK_DIR=$(/usr/bin/mktemp -d "$PROJECT_DIR/.build/release-package.XXXXXX")
PAYLOAD_DIR="$WORK_DIR/payload"
APP_BUNDLE="$PROJECT_DIR/.build/release-app/Build/Products/Release/Soundock.app"
DRIVER_BUNDLE="$PROJECT_DIR/.build/release-driver/Build/Products/Release/SoundockDriver.driver"
HELPER="$PROJECT_DIR/.build/control-service-release/com.kskwtnk.soundock.driver-control"
PAYLOAD_APP="$PAYLOAD_DIR/Applications/Soundock.app"
PAYLOAD_DRIVER="$PAYLOAD_DIR/Library/Audio/Plug-Ins/HAL/SoundockDriver.driver"
PAYLOAD_HELPER="$PAYLOAD_DIR/Library/PrivilegedHelperTools/com.kskwtnk.soundock.driver-control"
APP_ENTITLEMENTS="$PROJECT_DIR/Sources/App/SoundockApp.entitlements"
PACKAGE="$RELEASE_DIR/Soundock-$VERSION.pkg"
EXPANDED_PACKAGE="$WORK_DIR/expanded-package"

cleanup() {
  /bin/rm -rf "$WORK_DIR"
}
trap cleanup EXIT HUP INT TERM

bundle_version() {
  /usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$1/Contents/Info.plist"
}

/bin/sh "$SCRIPT_DIR/test-host.sh"
SOUNDOCK_SIGN_IDENTITY="$APPLICATION_IDENTITY" "$SCRIPT_DIR/build-control-service.sh" --release

xcodebuild -project "$PROJECT_DIR/Soundock.xcodeproj" \
  -scheme Soundock -configuration Release -sdk macosx \
  -derivedDataPath "$PROJECT_DIR/.build/release-app" CODE_SIGNING_ALLOWED=NO build

xcodebuild -project "$PROJECT_DIR/Soundock.xcodeproj" \
  -scheme SoundockDriver -configuration Release -sdk macosx \
  -derivedDataPath "$PROJECT_DIR/.build/release-driver" CODE_SIGNING_ALLOWED=NO build

if [ ! -d "$APP_BUNDLE" ] || [ ! -d "$DRIVER_BUNDLE" ] || [ ! -f "$HELPER" ]; then
  echo "Release build did not produce every installable component." >&2
  exit 65
fi
if [ "$(bundle_version "$APP_BUNDLE")" != "$VERSION" ] || [ "$(bundle_version "$DRIVER_BUNDLE")" != "$VERSION" ]; then
  echo "VERSION must match CFBundleShortVersionString in both app and driver Info.plist files." >&2
  exit 65
fi
if [ "$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$APP_BUNDLE/Contents/Info.plist")" != \
     "com.kskwtnk.soundock" ] || \
   [ "$(/usr/libexec/PlistBuddy -c 'Print :SoundockVirtualDeviceUID' "$APP_BUNDLE/Contents/Info.plist")" != \
     "com.kskwtnk.soundock.device" ] || \
   [ "$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$DRIVER_BUNDLE/Contents/Info.plist")" != \
     "com.kskwtnk.soundock.driver" ] || \
   [ "$(/usr/libexec/PlistBuddy -c 'Print :AudioServerPlugIn_MachServices:0' "$DRIVER_BUNDLE/Contents/Info.plist")" != \
     "com.kskwtnk.soundock.driver-control" ]; then
  echo "Release artifacts must use the production app, device, driver and control-service identifiers." >&2
  exit 65
fi

/bin/mkdir -p "$PAYLOAD_DIR/Applications" \
  "$PAYLOAD_DIR/Library/Audio/Plug-Ins/HAL" \
  "$PAYLOAD_DIR/Library/PrivilegedHelperTools" \
  "$PAYLOAD_DIR/Library/LaunchDaemons" \
  "$RELEASE_DIR"
/usr/bin/ditto --norsrc --noextattr "$APP_BUNDLE" "$PAYLOAD_DIR/Applications/Soundock.app"
/usr/bin/ditto --norsrc --noextattr "$DRIVER_BUNDLE" "$PAYLOAD_DIR/Library/Audio/Plug-Ins/HAL/SoundockDriver.driver"
/usr/bin/install -m 755 "$HELPER" \
  "$PAYLOAD_DIR/Library/PrivilegedHelperTools/com.kskwtnk.soundock.driver-control"
/usr/bin/install -m 644 \
  "$PROJECT_DIR/Sources/ControlService/com.kskwtnk.soundock.driver-control.plist" \
  "$PAYLOAD_DIR/Library/LaunchDaemons/com.kskwtnk.soundock.driver-control.plist"
/usr/bin/xattr -cr "$PAYLOAD_DIR"

# Sign the final payload after every copy and metadata transformation. Nothing may
# modify these files between signing and pkgbuild.
/usr/bin/codesign --force --sign "$APPLICATION_IDENTITY" --options runtime --timestamp \
  --entitlements "$APP_ENTITLEMENTS" "$PAYLOAD_APP"
/usr/bin/codesign --force --sign "$APPLICATION_IDENTITY" --options runtime --timestamp \
  "$PAYLOAD_DRIVER"
/usr/bin/codesign --force --sign "$APPLICATION_IDENTITY" --options runtime --timestamp \
  --identifier com.kskwtnk.soundock.driver-control \
  "$PAYLOAD_HELPER"
/usr/bin/codesign --verify --deep --strict --verbose=2 "$PAYLOAD_APP"
/usr/bin/codesign --verify --deep --strict --verbose=2 "$PAYLOAD_DRIVER"
/usr/bin/codesign --verify --strict --verbose=2 "$PAYLOAD_HELPER"
HELPER_IDENTIFIER=$(/usr/bin/codesign -d --verbose=4 "$PAYLOAD_HELPER" 2>&1 | \
  /usr/bin/sed -n 's/^Identifier=//p')
if [ "$HELPER_IDENTIFIER" != "com.kskwtnk.soundock.driver-control" ]; then
  echo "Release control service must use the production identifier." >&2
  exit 65
fi

/usr/bin/pkgbuild --root "$PAYLOAD_DIR" \
  --component-plist "$SCRIPT_DIR/release-components.plist" \
  --identifier com.kskwtnk.soundock.installer \
  --version "$VERSION" \
  --install-location / \
  --ownership recommended \
  --sign "$INSTALLER_IDENTITY" \
  "$PACKAGE"
/usr/sbin/pkgutil --check-signature "$PACKAGE"
/usr/sbin/pkgutil --expand-full "$PACKAGE" "$EXPANDED_PACKAGE"
for bundle in Applications/Soundock.app Library/Audio/Plug-Ins/HAL/SoundockDriver.driver; do
  /usr/bin/cmp "$PROJECT_DIR/LICENSE.txt" "$EXPANDED_PACKAGE/Payload/$bundle/Contents/Resources/LICENSE.txt"
done
PACKAGE_INFO="$EXPANDED_PACKAGE/PackageInfo"
if [ "$(/usr/bin/xmllint --xpath 'string(/pkg-info/@relocatable)' "$PACKAGE_INFO")" != "false" ] || \
   [ "$(/usr/bin/xmllint --xpath 'count(/pkg-info/bundle-version/bundle)' "$PACKAGE_INFO")" != "0" ] || \
   [ "$(/usr/bin/xmllint --xpath \
     'count(/pkg-info/upgrade-bundle/bundle[@id="com.kskwtnk.soundock"])' "$PACKAGE_INFO")" != "1" ] || \
   [ "$(/usr/bin/xmllint --xpath \
     'count(/pkg-info/upgrade-bundle/bundle[@id="com.kskwtnk.soundock.driver"])' "$PACKAGE_INFO")" != "1" ]; then
  echo "Package component policy does not guarantee fixed-path app and driver replacement." >&2
  exit 65
fi
/usr/bin/codesign --verify --deep --strict --verbose=2 \
  "$EXPANDED_PACKAGE/Payload/Applications/Soundock.app"
/usr/bin/codesign --verify --deep --strict --verbose=2 \
  "$EXPANDED_PACKAGE/Payload/Library/Audio/Plug-Ins/HAL/SoundockDriver.driver"
/usr/bin/codesign --verify --strict --verbose=2 \
  "$EXPANDED_PACKAGE/Payload/Library/PrivilegedHelperTools/com.kskwtnk.soundock.driver-control"
/bin/cp "$SCRIPT_DIR/uninstall-soundock.sh" "$RELEASE_DIR/uninstall-soundock-$VERSION.sh"
/bin/chmod 755 "$RELEASE_DIR/uninstall-soundock-$VERSION.sh"
(
  cd "$RELEASE_DIR"
  /usr/bin/shasum -a 256 "Soundock-$VERSION.pkg" "uninstall-soundock-$VERSION.sh" \
    > "Soundock-$VERSION.sha256"
)

echo "Created signed, not notarized package: $PACKAGE"
echo "Created uninstall script: $RELEASE_DIR/uninstall-soundock-$VERSION.sh"
echo "Created checksums: $RELEASE_DIR/Soundock-$VERSION.sha256"
echo "Next: notarize and staple it, then test it on a separate Mac before sharing it."
