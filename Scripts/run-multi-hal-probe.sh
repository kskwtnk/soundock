#!/bin/sh
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
BUILD_DIR="$PROJECT_DIR/.build/multi-hal-probe"
RESULT_DIR="$BUILD_DIR/results/$(date +%Y%m%d-%H%M%S)-$$"
MODE="${1:-cross}"
case "$MODE" in cross|shared|third|triple|mic) ;; *) echo "Usage: $0 [cross|shared|third|triple|mic]" >&2; exit 64 ;; esac
mkdir -p "$RESULT_DIR"

for name in A B C; do
  APP="$BUILD_DIR/Soundock HAL Probe $name.app"
  EXECUTABLE="$APP/Contents/MacOS/HALProbe"
  if [ -f "$EXECUTABLE" ] && [ "$EXECUTABLE" -nt "$PROJECT_DIR/Tests/SoundockMultiHALProbe.m" ] &&
     [ "$EXECUTABLE" -nt "$SCRIPT_DIR/run-multi-hal-probe.sh" ] &&
     /usr/bin/codesign --verify --strict "$APP" 2>/dev/null; then
    continue
  fi
  mkdir -p "$APP/Contents/MacOS"
  xcrun clang -std=c11 -fobjc-arc -fblocks -O2 -Wall -Wextra -Werror \
    "$PROJECT_DIR/Tests/SoundockMultiHALProbe.m" -framework AppKit \
    -framework AudioToolbox -framework CoreAudio -o "$EXECUTABLE"
  cat > "$APP/Contents/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleExecutable</key><string>HALProbe</string>
<key>CFBundleIdentifier</key><string>com.kskwtnk.soundock.hal-probe-$name</string>
<key>CFBundleName</key><string>Soundock HAL Probe $name</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>LSUIElement</key><true/>
<key>NSMicrophoneUsageDescription</key><string>Measure the Soundock development input using synthetic tones.</string>
</dict></plist>
EOF
  /usr/bin/codesign --force --sign - --timestamp=none "$APP"
done
TONE_A=440
TONE_B=660
if [ "$MODE" = mic ]; then
  TONE_A=0
  TONE_B=0
  printf 'Measuring microphone input for 6 seconds; no tones or PCM files.\n'
else
  printf 'Playing synthetic tones for 10 seconds on External Headphones only; no PCM is saved.\n'
fi
/usr/bin/open -n -a "$BUILD_DIR/Soundock HAL Probe A.app" --args \
  com.kskwtnk.soundock.device.dev "$TONE_A" "$RESULT_DIR/a.txt" "$RESULT_DIR/start"
sleep 4
SECOND_UID=com.kskwtnk.soundock.device.dev.2
if [ "$MODE" = shared ]; then SECOND_UID=com.kskwtnk.soundock.device.dev; fi
if [ "$MODE" = third ]; then SECOND_UID=com.kskwtnk.soundock.device.dev.3; fi
/usr/bin/open -n -a "$BUILD_DIR/Soundock HAL Probe B.app" --args \
  "$SECOND_UID" "$TONE_B" "$RESULT_DIR/b.txt" "$RESULT_DIR/start"
if [ "$MODE" = shared ] || [ "$MODE" = triple ]; then
  sleep 4
  THIRD_UID=com.kskwtnk.soundock.device.dev.2
  if [ "$MODE" = triple ]; then THIRD_UID=com.kskwtnk.soundock.device.dev.3; fi
  /usr/bin/open -n -a "$BUILD_DIR/Soundock HAL Probe C.app" --args \
    "$THIRD_UID" 880 "$RESULT_DIR/c.txt" "$RESULT_DIR/start"
fi
cleanup() {
  for name in A B C; do
    case "$name" in A) result="$RESULT_DIR/a.txt" ;; B) result="$RESULT_DIR/b.txt" ;; C) result="$RESULT_DIR/c.txt" ;; esac
    if [ -f "$result.pid" ]; then
      pid=$(cat "$result.pid")
      case "$pid" in
        ''|*[!0-9]*) ;;
        *)
          command=$(ps -ww -p "$pid" -o command= 2>/dev/null || true)
          case "$command" in "$BUILD_DIR/Soundock HAL Probe $name.app/Contents/MacOS/HALProbe "*) kill -TERM "$pid" 2>/dev/null || true ;; esac
          ;;
      esac
    fi
  done
}
trap cleanup EXIT HUP INT TERM
attempt=0
while { [ ! -f "$RESULT_DIR/a.txt.ready" ] || [ ! -f "$RESULT_DIR/b.txt.ready" ] ||
        { { [ "$MODE" = shared ] || [ "$MODE" = triple ]; } && [ ! -f "$RESULT_DIR/c.txt.ready" ]; }; } &&
      [ ! -f "$RESULT_DIR/a.txt" ] && [ ! -f "$RESULT_DIR/b.txt" ] &&
      { { [ "$MODE" != shared ] && [ "$MODE" != triple ]; } || [ ! -f "$RESULT_DIR/c.txt" ]; } && [ "$attempt" -lt 20 ]; do
  sleep 1
  attempt=$((attempt + 1))
done
if [ ! -f "$RESULT_DIR/a.txt.ready" ] || [ ! -f "$RESULT_DIR/b.txt.ready" ] ||
   { { [ "$MODE" = shared ] || [ "$MODE" = triple ]; } && [ ! -f "$RESULT_DIR/c.txt.ready" ]; }; then
  echo "Probe inputs did not become ready." >&2
  for result in "$RESULT_DIR/a.txt" "$RESULT_DIR/b.txt" "$RESULT_DIR/c.txt"; do
    if [ -f "$result" ]; then cat "$result"; fi
  done
  exit 1
fi
sleep 2
touch "$RESULT_DIR/start"
attempt=0
while { [ ! -f "$RESULT_DIR/a.txt" ] || [ ! -f "$RESULT_DIR/b.txt" ] ||
        { { [ "$MODE" = shared ] || [ "$MODE" = triple ]; } && [ ! -f "$RESULT_DIR/c.txt" ]; }; } && [ "$attempt" -lt 20 ]; do
  sleep 1
  attempt=$((attempt + 1))
done
if [ ! -f "$RESULT_DIR/a.txt" ] || [ ! -f "$RESULT_DIR/b.txt" ] ||
   { { [ "$MODE" = shared ] || [ "$MODE" = triple ]; } && [ ! -f "$RESULT_DIR/c.txt" ]; }; then
  echo "Probe did not finish; check application and audio permissions." >&2
  exit 1
fi
cat "$RESULT_DIR/a.txt" "$RESULT_DIR/b.txt"
if [ "$MODE" = shared ] || [ "$MODE" = triple ]; then cat "$RESULT_DIR/c.txt"; fi
/usr/bin/python3 - "$MODE" "$RESULT_DIR/a.txt" "$RESULT_DIR/b.txt" "$RESULT_DIR/c.txt" <<'PY'
import sys
def read(path):
    with open(path, encoding="utf-8") as f:
        return {key: float(value) for key, value in
                (line.strip().split("=", 1) for line in f)}
mode = sys.argv[1]
a, b = map(read, sys.argv[2:4])
ready = (a["status"] == b["status"] == 0 and
         a["frames"] >= (5 if mode == "mic" else 9) * 48000 and
         b["frames"] >= (5 if mode == "mic" else 9) * 48000)
if mode == "mic":
    ok = ready and all(result["nonfinite"] == 0 and result["rms"] > 0.00001 for result in (a, b))
    print(f"{'PASS' if ok else 'FAIL'}: microphone signal at both inputs")
    sys.exit(0 if ok else 1)
if mode in ("shared", "triple"):
    c = read(sys.argv[4])
    ready = ready and c["status"] == 0 and c["frames"] >= 9 * 48000
def window_ok(i):
    def amp(result, tone): return result.get(f"w{i}_{tone}", 0.0)
    if mode in ("cross", "third"):
        return (amp(a, "660") > 0.0002 and amp(b, "440") > 0.0002 and
                amp(a, "440") < amp(a, "660") * 0.05 and
                amp(b, "660") < amp(b, "440") * 0.05)
    if mode == "triple":
        return all(
            amp(result, other1) > 0.0002 and amp(result, other2) > 0.0002 and
            amp(result, own) < min(amp(result, other1), amp(result, other2)) * 0.05
            for result, own, other1, other2 in
            ((a, "440", "660", "880"), (b, "660", "440", "880"),
             (c, "880", "440", "660")))
    return (amp(a, "880") > 0.0002 and amp(b, "880") > 0.0002 and
            all(amp(result, tone) < amp(result, "880") * 0.05
                for result in (a, b) for tone in ("440", "660")) and
            amp(c, "440") > 0.0002 and amp(c, "660") > 0.0002 and
            amp(c, "880") < min(amp(c, "440"), amp(c, "660")) * 0.05)
windows = [window_ok(i) for i in range(6)]
ok = ready and any(windows[i] and windows[i + 1] for i in range(5))
print("one-second windows:", windows)
print(f"{'PASS' if ok else 'FAIL'}: {mode} routing")
sys.exit(0 if ok else 1)
PY
