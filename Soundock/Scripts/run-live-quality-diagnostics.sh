#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
APP="$PROJECT_DIR/.build/app/Build/Products/Debug/Soundock Dev.app"
APP_EXEC="$APP/Contents/MacOS/Soundock Dev"
PROBE=$(/bin/sh "$SCRIPT_DIR/build-live-quality-probe.sh")
RESULT_DIR="$PROJECT_DIR/.build/live-quality-results/$(date +%Y%m%d-%H%M%S)"
TIMELINE="$RESULT_DIR/timeline.jsonl"
APP_TIMELINE="$RESULT_DIR/app.jsonl"
PROBE_TIMELINE="$RESULT_DIR/probe.jsonl"
MARKER_TIMELINE="$RESULT_DIR/markers.jsonl"
mkdir -p "$RESULT_DIR"
: > "$APP_TIMELINE"
: > "$PROBE_TIMELINE"
: > "$MARKER_TIMELINE"

if [ ! -x "$APP_EXEC" ]; then
  echo "Debugアプリが見つかりません。先に ./Soundock/Scripts/build-local.sh を実行してください。" >&2
  exit 1
fi

marker() {
  /usr/bin/python3 -c \
    'import json,sys,time; print(json.dumps({"source":"marker","unix_time":time.time(),"event":sys.argv[1],"phase":sys.argv[2]}))' \
    "$1" "$2" >> "$MARKER_TIMELINE"
}

app_pid=""
probe_pid=""
cleanup() {
  if [ -n "$probe_pid" ]; then
    kill -TERM "$probe_pid" 2>/dev/null || true
    wait "$probe_pid" 2>/dev/null || true
  fi
  if [ -n "$app_pid" ]; then
    kill -TERM "$app_pid" 2>/dev/null || true
    wait "$app_pid" 2>/dev/null || true
  fi
  : > "$TIMELINE"
  /bin/cat "$APP_TIMELINE" "$PROBE_TIMELINE" "$MARKER_TIMELINE" >> "$TIMELINE"
}
trap cleanup EXIT HUP INT TERM

echo "続行する前にSoundock、Soundock Dev、ビデオ会議アプリ、ChatGPT（Codexデスクトップを含む）を終了してください。"
echo "このfixtureは統計値だけを保存し、PCM音声は保存しません。"
echo "最終virtual input PCMを測定するため、無音の診断用input clientを1つ追加します。"
printf "Returnキーを押すとDebugアプリと診断probeを起動します: "
read -r _

SOUNDOCK_DEBUG_DIAGNOSTICS_PATH="$APP_TIMELINE" "$APP_EXEC" \
  > "$RESULT_DIR/app-console.log" 2>&1 &
app_pid=$!
app_metrics_ready=0
for _attempt in 1 2 3 4 5 6 7 8 9 10; do
  if /usr/bin/grep -q 'soundock-app' "$APP_TIMELINE"; then
    app_metrics_ready=1
    break
  fi
  if ! kill -0 "$app_pid" 2>/dev/null; then
    echo "診断開始前にSoundock Devが終了しました。$RESULT_DIR/app-console.log を確認してください。" >&2
    exit 1
  fi
  sleep 1
done
if [ "$app_metrics_ready" -ne 1 ]; then
  echo "Soundock Devからアプリ内部段階の統計が出力されませんでした。Debugアプリを再buildしてください。" >&2
  exit 1
fi
"$PROBE" 1800 >> "$PROBE_TIMELINE" 2> "$RESULT_DIR/probe.log" &
probe_pid=$!

baseline_pids=""
baseline_ready=0
for _attempt in 1 2 3 4 5 6 7 8 9 10; do
  baseline_pids=$(/usr/bin/python3 -c '
import json, sys
try:
    records = [json.loads(line) for line in open(sys.argv[1]) if line.strip()]
    clients = records[-1].get("clients", []) if records else []
    print(",".join(str(item.get("pid", 0)) for item in clients))
except (OSError, ValueError):
    pass
' "$APP_TIMELINE")
  if [ "$baseline_pids" = "$probe_pid" ]; then
    baseline_ready=1
    break
  fi
  sleep 1
done
if [ "$baseline_ready" -ne 1 ]; then
  echo "診断probe以外のSoundock input clientが開始前からactiveです（PID: ${baseline_pids:-不明}）。" >&2
  echo "ビデオ会議アプリ、ChatGPT、Codexデスクトップを終了してから、診断を最初から実行してください。" >&2
  exit 1
fi

capture_phase() {
  phase=$1
  instruction=$2
  echo
  echo "$instruction"
  printf "準備ができたらReturnキーを押してください。10秒間測定します: "
  read -r _
  marker start "$phase"
  sleep 10
  marker end "$phase"
}

echo
echo "Soundock Devで物理マイクを未選択にし、ビデオ会議アプリとChatGPTを終了した状態にしてください。"
printf "準備ができたらReturnキーを押してください。診断probeが440 Hzのsystem-only音を再生し、10秒間測定します: "
read -r _
kill -USR1 "$probe_pid"
marker start system-only
sleep 10
marker end system-only
kill -USR2 "$probe_pid"
capture_phase microphone-only \
  "物理マイクを選択し、意図的なシステム音声の再生をすべて止めて、一定の調子で話してください。"
capture_phase system-plus-microphone \
  "物理マイクを選択したまま、音割れのないシステム音声を再生し、一定の調子で話してください。"
capture_phase meet-only \
  "ビデオ会議アプリだけを起動し、入力にSoundock Dev Virtual Deviceを選択して、マイク音声と会議相手の音声を流してください。"
capture_phase chatgpt-open \
  "ChatGPTを起動しますが、GPT-Liveは開始しないでください。ビデオ会議アプリでは直前と同じ音声状態を保ってください。"
capture_phase gpt-live-idle \
  "GPT-Liveを開始し、GPTが発話していない状態にしてください。ビデオ会議アプリでは直前と同じ音声状態を保ってください。"
capture_phase gpt-live-speaking \
  "ビデオ会議アプリを動作させたまま、GPT-Liveに音声を出力させてください。"
capture_phase gpt-live-output-ended \
  "GPT-Liveの発話を終了させ、Liveセッションは継続してください。"
capture_phase post-chatgpt-stop \
  "GPT-Liveを停止するかChatGPTを終了し、ビデオ会議アプリで直前と同じ音声をもう一度流してください。"

cleanup
app_pid=""
probe_pid=""
trap - EXIT HUP INT TERM
if ! /usr/bin/python3 "$SCRIPT_DIR/analyze-live-quality-diagnostics.py" "$TIMELINE" \
  > "$RESULT_DIR/summary.txt" 2>&1; then
  /bin/cat "$RESULT_DIR/summary.txt" >&2
  echo "診断結果を解析できませんでした。結果directoryを開発者へ共有してください: $RESULT_DIR" >&2
  exit 1
fi
/bin/cat "$RESULT_DIR/summary.txt"
echo "結果: $RESULT_DIR"
