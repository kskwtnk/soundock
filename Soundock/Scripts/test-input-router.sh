#!/bin/sh
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
BUILD_DIR="$PROJECT_DIR/.build/input-router-tests"
mkdir -p "$BUILD_DIR"
for source in SoundockRingBuffer SoundockTapRing SoundockMixer SoundockRealtimeDiagnostics; do
  xcrun clang -std=c11 -O2 -Wall -Wextra -Werror -I "$PROJECT_DIR/Shared" \
    -c "$PROJECT_DIR/Shared/$source.c" -o "$BUILD_DIR/$source.o"
done
xcrun clang -std=c11 -O2 -Wall -Wextra -Werror \
  -c "$PROJECT_DIR/Tests/SoundockInputRouterTestStubs.c" -o "$BUILD_DIR/stubs.o"
cat > "$BUILD_DIR/test-bridge.h" <<EOF
#include "$PROJECT_DIR/SoundockApp/SoundockApp-Bridging-Header.h"
void SoundockTestResetRoutes(void);
uint32_t SoundockTestConfigureCount(void);
uint32_t SoundockTestResetCount(void);
void SoundockTestChangeGeneration(void);
void SoundockTestFailTap(bool);
EOF
xcrun swiftc -module-cache-path "$BUILD_DIR/ModuleCache" \
  -import-objc-header "$BUILD_DIR/test-bridge.h" \
  "$PROJECT_DIR/SoundockApp/AudioInputRouter.swift" \
  "$PROJECT_DIR/SoundockApp/AudioDevice.swift" \
  "$PROJECT_DIR/SoundockApp/RouterViewModel.swift" \
  "$PROJECT_DIR/SoundockApp/SoundockInputConfiguration.swift" \
  "$PROJECT_DIR/Tests/SoundockInputRouterTests.swift" \
  "$BUILD_DIR/stubs.o" "$BUILD_DIR/SoundockRingBuffer.o" "$BUILD_DIR/SoundockTapRing.o" \
  "$BUILD_DIR/SoundockMixer.o" "$BUILD_DIR/SoundockRealtimeDiagnostics.o" \
  -o "$BUILD_DIR/SoundockInputRouterTests"
"$BUILD_DIR/SoundockInputRouterTests"
