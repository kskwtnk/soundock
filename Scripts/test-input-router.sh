#!/bin/sh
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
BUILD_DIR="$PROJECT_DIR/.build/input-router-tests"
mkdir -p "$BUILD_DIR"
for source in SoundockRingBuffer SoundockTapRing SoundockMixer SoundockRealtimeDiagnostics; do
  xcrun clang -std=c11 -O2 -Wall -Wextra -Werror -I "$PROJECT_DIR/Sources/AudioCore" -I "$PROJECT_DIR/Sources/App" -I "$PROJECT_DIR/Sources/Driver" -I "$PROJECT_DIR/Sources/ControlProtocol" \
    -c "$PROJECT_DIR/Sources/AudioCore/$source.c" -o "$BUILD_DIR/$source.o"
done
xcrun clang -std=c11 -O2 -Wall -Wextra -Werror -I "$PROJECT_DIR/Sources/AudioCore" -I "$PROJECT_DIR/Sources/App" -I "$PROJECT_DIR/Sources/ControlProtocol" \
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
