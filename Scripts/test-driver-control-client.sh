#!/bin/sh
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
BUILD_DIR="$PROJECT_DIR/.build/driver-control-tests"
mkdir -p "$BUILD_DIR"
xcrun clang -std=c11 -fblocks -O2 -Wall -Wextra -Werror \
  -I "$PROJECT_DIR/Sources/AudioCore" -I "$PROJECT_DIR/Sources/App" -I "$PROJECT_DIR/Sources/Driver" -I "$PROJECT_DIR/Sources/ControlProtocol" \
  "$PROJECT_DIR/Tests/SoundockDriverControlClientTests.c" \
  "$PROJECT_DIR/Sources/AudioCore/SoundockRingBuffer.c" \
  -o "$BUILD_DIR/SoundockDriverControlClientTests"
"$BUILD_DIR/SoundockDriverControlClientTests"

xcrun clang -std=c11 -fblocks -O2 -Wall -Wextra -Werror \
  -I "$PROJECT_DIR/Sources/AudioCore" -I "$PROJECT_DIR/Sources/App" -I "$PROJECT_DIR/Sources/Driver" -I "$PROJECT_DIR/Sources/ControlProtocol" \
  "$PROJECT_DIR/Tests/SoundockControlServiceTests.c" \
  "$PROJECT_DIR/Sources/AudioCore/SoundockRingBuffer.c" \
  -framework CoreFoundation -framework Security \
  -o "$BUILD_DIR/SoundockControlServiceTests"
"$BUILD_DIR/SoundockControlServiceTests"

xcrun clang -std=c11 -fblocks -O2 -Wall -Wextra -Werror \
  -I "$PROJECT_DIR/Sources/AudioCore" -I "$PROJECT_DIR/Sources/App" -I "$PROJECT_DIR/Sources/Driver" -I "$PROJECT_DIR/Sources/ControlProtocol" \
  "$PROJECT_DIR/Tests/SoundockAppControlClientTests.c" \
  "$PROJECT_DIR/Sources/AudioCore/SoundockRingBuffer.c" \
  -o "$BUILD_DIR/SoundockAppControlClientTests"
"$BUILD_DIR/SoundockAppControlClientTests"

xcrun clang -std=c11 -fblocks -O2 -Wall -Wextra -Werror \
  -I "$PROJECT_DIR/Sources/AudioCore" -I "$PROJECT_DIR/Sources/App" -I "$PROJECT_DIR/Sources/Driver" -I "$PROJECT_DIR/Sources/ControlProtocol" \
  "$PROJECT_DIR/Tests/SoundockControlMultiLocalTests.c" \
  "$PROJECT_DIR/Sources/AudioCore/SoundockRingBuffer.c" \
  -framework CoreFoundation -framework Security \
  -o "$BUILD_DIR/SoundockControlMultiLocalTests"
/usr/bin/codesign --force --sign - --timestamp=none --identifier com.kskwtnk.soundock \
  "$BUILD_DIR/SoundockControlMultiLocalTests"
"$BUILD_DIR/SoundockControlMultiLocalTests"

xcrun clang -std=c11 -fblocks -O2 -Wall -Wextra -Werror \
  -I "$PROJECT_DIR/Sources/AudioCore" -I "$PROJECT_DIR/Sources/App" -I "$PROJECT_DIR/Sources/Driver" -I "$PROJECT_DIR/Sources/ControlProtocol" \
  "$PROJECT_DIR/Tests/SoundockDriverLifecycleLocalTests.c" \
  "$PROJECT_DIR/Sources/AudioCore/SoundockRingBuffer.c" \
  -framework CoreAudio -framework CoreFoundation -framework Security \
  -o "$BUILD_DIR/SoundockDriverLifecycleLocalTests"
/usr/bin/codesign --force --sign - --timestamp=none --identifier com.kskwtnk.soundock \
  "$BUILD_DIR/SoundockDriverLifecycleLocalTests"
"$BUILD_DIR/SoundockDriverLifecycleLocalTests"
"$BUILD_DIR/SoundockDriverLifecycleLocalTests" --restore
"$BUILD_DIR/SoundockDriverLifecycleLocalTests" --restore-two

# TSan's XPC interceptor does not model the target serial queue. This optional
# variant re-dispatches XPC events to that same queue so TSan observes the
# queue synchronization; the unmodified-XPC test above always runs first.
if [ "${SOUNDOCK_TEST_TSAN:-0}" = 1 ]; then
  xcrun clang -std=c11 -fblocks -O1 -g -fsanitize=thread \
    -DSOUNDOCK_TEST_TSAN_DISPATCH_XPC=1 -Wall -Wextra -Werror \
    -I "$PROJECT_DIR/Sources/AudioCore" -I "$PROJECT_DIR/Sources/App" -I "$PROJECT_DIR/Sources/Driver" -I "$PROJECT_DIR/Sources/ControlProtocol" \
    "$PROJECT_DIR/Tests/SoundockControlMultiLocalTests.c" \
    "$PROJECT_DIR/Sources/AudioCore/SoundockRingBuffer.c" \
    -framework CoreFoundation -framework Security \
    -o "$BUILD_DIR/SoundockControlMultiLocalTSan"
  /usr/bin/codesign --force --sign - --timestamp=none --identifier com.kskwtnk.soundock \
    "$BUILD_DIR/SoundockControlMultiLocalTSan"
  TSAN_OPTIONS=halt_on_error=1 "$BUILD_DIR/SoundockControlMultiLocalTSan"
  xcrun clang -std=c11 -fblocks -O1 -g -fsanitize=thread \
    -DSOUNDOCK_TEST_TSAN_DISPATCH_XPC=1 -Wall -Wextra -Werror \
    -I "$PROJECT_DIR/Sources/AudioCore" -I "$PROJECT_DIR/Sources/App" -I "$PROJECT_DIR/Sources/Driver" -I "$PROJECT_DIR/Sources/ControlProtocol" \
    "$PROJECT_DIR/Tests/SoundockDriverLifecycleLocalTests.c" \
    "$PROJECT_DIR/Sources/AudioCore/SoundockRingBuffer.c" \
    -framework CoreAudio -framework CoreFoundation -framework Security \
    -o "$BUILD_DIR/SoundockDriverLifecycleLocalTSan"
  /usr/bin/codesign --force --sign - --timestamp=none --identifier com.kskwtnk.soundock \
    "$BUILD_DIR/SoundockDriverLifecycleLocalTSan"
  TSAN_OPTIONS=halt_on_error=1 "$BUILD_DIR/SoundockDriverLifecycleLocalTSan"
  TSAN_OPTIONS=halt_on_error=1 "$BUILD_DIR/SoundockDriverLifecycleLocalTSan" --restore
  TSAN_OPTIONS=halt_on_error=1 "$BUILD_DIR/SoundockDriverLifecycleLocalTSan" --restore-two
fi
