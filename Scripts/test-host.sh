#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")

compile_c() {
  xcrun clang -std=c11 -Wall -Wextra -Werror \
    -I "$PROJECT_DIR" -I "$PROJECT_DIR/Sources/AudioCore" -I "$PROJECT_DIR/Sources/App" \
    -I "$PROJECT_DIR/Sources/Driver" -I "$PROJECT_DIR/Sources/ControlProtocol" "$@"
}

suite_routes() {
mkdir -p "$PROJECT_DIR/.build/routes-tests"
compile_c -O2 \
  "$PROJECT_DIR/Tests/SoundockRoutesTests.c" "$PROJECT_DIR/Sources/AudioCore/SoundockRingBuffer.c" -o "$PROJECT_DIR/.build/routes-tests/routes"
"$PROJECT_DIR/.build/routes-tests/routes"
compile_c -fblocks -fobjc-arc -O2 \
  "$PROJECT_DIR/Tests/SoundockCaptureRoutesTests.m" "$PROJECT_DIR/Sources/AudioCore/SoundockRingBuffer.c" \
  "$PROJECT_DIR/Sources/AudioCore/SoundockTapRing.c" "$PROJECT_DIR/Sources/AudioCore/SoundockMixer.c" \
  "$PROJECT_DIR/Sources/AudioCore/SoundockRealtimeDiagnostics.c" \
  -framework Foundation -framework CoreAudio -o "$PROJECT_DIR/.build/routes-tests/capture"
"$PROJECT_DIR/.build/routes-tests/capture"
}

suite_driver_control_client() {
BUILD_DIR="$PROJECT_DIR/.build/driver-control-tests"
mkdir -p "$BUILD_DIR"
compile_c -fblocks -O2 \
  "$PROJECT_DIR/Tests/SoundockDriverControlClientTests.c" \
  "$PROJECT_DIR/Sources/AudioCore/SoundockRingBuffer.c" \
  -o "$BUILD_DIR/SoundockDriverControlClientTests"
"$BUILD_DIR/SoundockDriverControlClientTests"

compile_c -fblocks -O2 \
  "$PROJECT_DIR/Tests/SoundockControlServiceTests.c" \
  "$PROJECT_DIR/Sources/AudioCore/SoundockRingBuffer.c" \
  -framework CoreFoundation -framework Security \
  -o "$BUILD_DIR/SoundockControlServiceTests"
"$BUILD_DIR/SoundockControlServiceTests"

compile_c -fblocks -O2 \
  "$PROJECT_DIR/Tests/SoundockAppControlClientTests.c" \
  "$PROJECT_DIR/Sources/AudioCore/SoundockRingBuffer.c" \
  -o "$BUILD_DIR/SoundockAppControlClientTests"
"$BUILD_DIR/SoundockAppControlClientTests"

compile_c -fblocks -O2 \
  "$PROJECT_DIR/Tests/SoundockControlMultiLocalTests.c" \
  "$PROJECT_DIR/Sources/AudioCore/SoundockRingBuffer.c" \
  -framework CoreFoundation -framework Security \
  -o "$BUILD_DIR/SoundockControlMultiLocalTests"
/usr/bin/codesign --force --sign - --timestamp=none --identifier com.kskwtnk.soundock \
  "$BUILD_DIR/SoundockControlMultiLocalTests"
"$BUILD_DIR/SoundockControlMultiLocalTests"

compile_c -fblocks -O2 \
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
  compile_c -fblocks -O1 -g -fsanitize=thread \
    -DSOUNDOCK_TEST_TSAN_DISPATCH_XPC=1 \
    "$PROJECT_DIR/Tests/SoundockControlMultiLocalTests.c" \
    "$PROJECT_DIR/Sources/AudioCore/SoundockRingBuffer.c" \
    -framework CoreFoundation -framework Security \
    -o "$BUILD_DIR/SoundockControlMultiLocalTSan"
  /usr/bin/codesign --force --sign - --timestamp=none --identifier com.kskwtnk.soundock \
    "$BUILD_DIR/SoundockControlMultiLocalTSan"
  TSAN_OPTIONS=halt_on_error=1 "$BUILD_DIR/SoundockControlMultiLocalTSan"
  compile_c -fblocks -O1 -g -fsanitize=thread \
    -DSOUNDOCK_TEST_TSAN_DISPATCH_XPC=1 \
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
}

suite_driver_properties() {
BUILD_DIR="$PROJECT_DIR/.build/driver-property-tests"

/bin/mkdir -p "$BUILD_DIR"
compile_c -fblocks \
  "$PROJECT_DIR/Tests/SoundockDriverPropertyTests.c" \
  "$PROJECT_DIR/Sources/Driver/SoundockDriver.c" \
  "$PROJECT_DIR/Sources/Driver/SoundockDriverControlClient.c" \
  "$PROJECT_DIR/Sources/AudioCore/SoundockRingBuffer.c" \
  -framework CoreAudio -framework CoreFoundation \
  -o "$BUILD_DIR/SoundockDriverPropertyTests"

"$BUILD_DIR/SoundockDriverPropertyTests"

compile_c -fblocks \
  "$PROJECT_DIR/Tests/SoundockDriverDeviceIOTests.c" \
  "$PROJECT_DIR/Sources/Driver/SoundockDriverControlClient.c" \
  "$PROJECT_DIR/Sources/AudioCore/SoundockRingBuffer.c" \
  -framework CoreAudio -framework CoreFoundation \
  -o "$BUILD_DIR/SoundockDriverDeviceIOTests"

"$BUILD_DIR/SoundockDriverDeviceIOTests"
}

suite_ring_buffer() {
TEST_BUILD_DIR="$PROJECT_DIR/.build/tests"
TEST_BINARY="$TEST_BUILD_DIR/SoundockRingBufferTests"

mkdir -p "$TEST_BUILD_DIR"

compile_c -O2 -pedantic -pthread \
  "$PROJECT_DIR/Sources/AudioCore/SoundockRingBuffer.c" \
  "$PROJECT_DIR/Sources/AudioCore/SoundockTapRing.c" \
  "$PROJECT_DIR/Tests/SoundockRingBufferTests.c" \
  -o "$TEST_BINARY"

"$TEST_BINARY"
}

suite_process_routing() {
BUILD_DIR="$PROJECT_DIR/.build/process-routing-tests"
mkdir -p "$BUILD_DIR"
xcrun swiftc \
  "$PROJECT_DIR/Sources/App/SoundockProcessRouting.swift" \
  "$PROJECT_DIR/Tests/SoundockProcessRoutingTests.swift" \
  -o "$BUILD_DIR/SoundockProcessRoutingTests"
"$BUILD_DIR/SoundockProcessRoutingTests"
}

suite_mixer() {
TEST_BUILD_DIR="$PROJECT_DIR/.build/tests"
TEST_BINARY="$TEST_BUILD_DIR/SoundockMixerTests"

mkdir -p "$TEST_BUILD_DIR"
compile_c -O2 -pedantic \
  "$PROJECT_DIR/Sources/AudioCore/SoundockMixer.c" \
  "$PROJECT_DIR/Tests/SoundockMixerTests.c" \
  -o "$TEST_BINARY"

"$TEST_BINARY"
}

suite_realtime_diagnostics() {
TEST_BUILD_DIR="$PROJECT_DIR/.build/tests"
TEST_BINARY="$TEST_BUILD_DIR/SoundockRealtimeDiagnosticsTests"

mkdir -p "$TEST_BUILD_DIR"
compile_c -O2 -pedantic -pthread \
  "$PROJECT_DIR/Sources/AudioCore/SoundockRealtimeDiagnostics.c" \
  "$PROJECT_DIR/Tests/SoundockRealtimeDiagnosticsTests.c" \
  -o "$TEST_BINARY"

"$TEST_BINARY"
}

suite_app_state() {
BUILD_DIR="$PROJECT_DIR/.build/app-state-tests"
mkdir -p "$BUILD_DIR"
xcrun swiftc -module-cache-path "$BUILD_DIR/ModuleCache" \
  "$PROJECT_DIR/Sources/App/SoundockInputConfiguration.swift" \
  "$PROJECT_DIR/Tests/SoundockAppStateTests.swift" \
  -o "$BUILD_DIR/SoundockAppStateTests"
"$BUILD_DIR/SoundockAppStateTests"
}

suite_input_router() {
BUILD_DIR="$PROJECT_DIR/.build/input-router-tests"
mkdir -p "$BUILD_DIR"
for source in SoundockRingBuffer SoundockTapRing SoundockMixer SoundockRealtimeDiagnostics; do
  compile_c -O2 \
    -c "$PROJECT_DIR/Sources/AudioCore/$source.c" -o "$BUILD_DIR/$source.o"
done
compile_c -O2 \
  -c "$PROJECT_DIR/Tests/SoundockInputRouterTestStubs.c" -o "$BUILD_DIR/stubs.o"
cat > "$BUILD_DIR/test-bridge.h" <<EOF
#include "$PROJECT_DIR/Sources/App/SoundockApp-Bridging-Header.h"
void SoundockTestResetRoutes(void);
uint32_t SoundockTestConfigureCount(void);
uint32_t SoundockTestResetCount(void);
void SoundockTestChangeGeneration(void);
void SoundockTestFailTap(bool);
void SoundockTestSetDeviceCount(size_t);
uint32_t SoundockTestExtraCreated(void);
uint32_t SoundockTestExtraDestroyed(void);
uint32_t SoundockTestExtraStarted(void);
void SoundockTestFailDeviceCreate(uint64_t);
void SoundockTestFailDevice(uint64_t);
uint32_t SoundockTestLastDestinations(void);
uint32_t SoundockTestLastSources(void);
bool SoundockTestLastSelection(uint32_t);
EOF
xcrun swiftc -Xcc -I"$PROJECT_DIR/Sources/AudioCore" -Xcc -I"$PROJECT_DIR/Sources/App" -Xcc -I"$PROJECT_DIR/Sources/ControlProtocol" -module-cache-path "$BUILD_DIR/ModuleCache" \
  -import-objc-header "$BUILD_DIR/test-bridge.h" \
  "$PROJECT_DIR/Sources/App/AudioInputRouter.swift" \
  "$PROJECT_DIR/Sources/App/AudioDevice.swift" \
  "$PROJECT_DIR/Sources/App/RouterViewModel.swift" \
  "$PROJECT_DIR/Sources/App/SoundockInputConfiguration.swift" \
  "$PROJECT_DIR/Sources/App/SoundockProcessRouting.swift" \
  "$PROJECT_DIR/Tests/SoundockInputRouterTests.swift" \
  "$BUILD_DIR/stubs.o" "$BUILD_DIR/SoundockRingBuffer.o" "$BUILD_DIR/SoundockTapRing.o" \
  "$BUILD_DIR/SoundockMixer.o" "$BUILD_DIR/SoundockRealtimeDiagnostics.o" \
  -o "$BUILD_DIR/SoundockInputRouterTests"
"$BUILD_DIR/SoundockInputRouterTests"
}

suite_probe() {
# Compile the HAL probe without launching it or touching audio devices.
compile_c -fobjc-arc -fblocks -O2 -fsyntax-only \
  "$PROJECT_DIR/Tests/SoundockMultiHALProbe.m"
mkdir -p "$PROJECT_DIR/.build/probe-tests"
compile_c -O2 \
  "$PROJECT_DIR/Tests/SoundockProbeAnalysisTests.c" -lm \
  -o "$PROJECT_DIR/.build/probe-tests/analysis"
"$PROJECT_DIR/.build/probe-tests/analysis"
/usr/bin/python3 -m unittest \
  "$PROJECT_DIR/Tests/test_live_quality_analyzer.py" \
  "$PROJECT_DIR/Tests/test_multi_hal_analyzer.py"
}

suites="routes driver-control-client driver-properties ring-buffer process-routing mixer realtime-diagnostics app-state input-router probe"
if [ "$#" -gt 1 ]; then
  echo "Usage: $0 [suite]" >&2
  exit 2
fi
if [ "$#" -eq 1 ]; then
  case " $suites " in
    *" $1 "*) suites=$1 ;;
    *) echo "Unknown suite: $1" >&2; exit 2 ;;
  esac
fi
for suite in $suites; do
  case "$suite" in
    routes) suite_routes ;;
    driver-control-client) suite_driver_control_client ;;
    driver-properties) suite_driver_properties ;;
    ring-buffer) suite_ring_buffer ;;
    process-routing) suite_process_routing ;;
    mixer) suite_mixer ;;
    realtime-diagnostics) suite_realtime_diagnostics ;;
    app-state) suite_app_state ;;
    input-router) suite_input_router ;;
    probe) suite_probe ;;
  esac
done
