# client別交差routingの実機検証

更新日: 2026-09-10

この文書は、Soundock Devを実際にインストールしたMacで、次の順に確認するための手順です。

1. 2つのテストprocessへ、互いの音だけが届く
2. マイクを追加しても、自分自身の音は届かない
3. 1 process、同一PIDの複数client、3 process以上が安全な境界で動く
4. 最後にChatGPTと会議アプリで同じ経路を確認する

アプリ名や除外アプリをSoundockへ登録する操作はありません。Soundock入力を使用中のprocessを自動検出します。

> [!IMPORTANT]
> 2026-09-10の最初の試験では、A/Bが実質同じ入力を受け取り不合格でした。先に
> [単一deviceのclient別配送検証](CLIENT_DELIVERY_VALIDATION.md)を実行し、PASSしたHAL I/O経路を製品routingへ
> 反映するまで、この交差routing試験を再実行しません。

## 0. 前提と注意

この手順のコマンドは、リポジトリが次の場所にある前提です。

```sh
cd /Users/watanuki.keisuke/Repositories/soundock
```

別の場所にcloneしている場合は、最初の`cd`だけ自分のパスへ変更してください。以降の相対パスは、すべて
リポジトリ直下で実行します。

必要なもの:

- macOS 14.2以降（最初の確認環境はmacOS 26.6.2、Apple Silicon）
- 48 kHzで動作する物理output
- 音漏れを避ける有線ヘッドホン（スピーカーは使わない）
- Macの管理者パスワード（開発版driver導入時のみ）

検証中は、会議アプリ、ChatGPT、録音アプリなどで`Soundock Dev Virtual Device`を入力に選ばないでください。
最初のfixture試験ではSoundockのマイクを「なし」にし、toneがphysical micへ回り込まない状態にします。

## 1. buildと開発版の導入（初回またはコード変更後）

### 1-1. build

Terminal 1で、次をそのまま貼り付けます。

```sh
cd /Users/watanuki.keisuke/Repositories/soundock
./Soundock/Scripts/build-local.sh
```

最後にapp、driver、helperの署名検証が表示され、終了コードが`0`なら成功です。
失敗した場合は、以降へ進まずエラー全文を保存してください。

### 1-2. 既存の導入状態を確認

```sh
cd /Users/watanuki.keisuke/Repositories/soundock
/bin/sh ./Soundock/Scripts/verify-installed.sh --dev
```

まだ導入していない場合の`Missing:`は想定内です。既に別のSoundock Devが動いている場合は終了します。

### 1-3. 開発版driver/helperを導入

次のコマンドは`sudo`を使います。表示内容を確認し、ユーザー自身がパスワードを入力して実行してください。
配布版の`Soundock.app`や配布版driverは変更しません。

```sh
cd /Users/watanuki.keisuke/Repositories/soundock
sudo /bin/sh ./Soundock/Scripts/install-dev.sh --apply \
  "/Users/watanuki.keisuke/Repositories/soundock/Soundock/.build/driver/Build/Products/Debug/SoundockDevDriver.driver" \
  "/Users/watanuki.keisuke/Repositories/soundock/Soundock/.build/control-service-dev/com.kskwtnk.soundock.driver-control.dev"
```

その後、Macを再起動します。再起動しないとAudioServerPlugInが読み込まれないことがあります。

再起動後、Terminal 1で導入結果を確認します。

```sh
cd /Users/watanuki.keisuke/Repositories/soundock
/bin/sh ./Soundock/Scripts/verify-installed.sh --dev
```

`Verified channel: com.kskwtnk.soundock.dev`が表示されれば、開発版の組み合わせは正しい状態です。

## 2. Soundock Devを起動して権限を許可

Terminal 1で次を実行します。

```sh
cd /Users/watanuki.keisuke/Repositories/soundock
open "/Users/watanuki.keisuke/Repositories/soundock/Soundock/.build/app/Build/Products/Debug/Soundock Dev.app"
```

画面で次を確認します。

- `ドライバを検出`が緑色
- マイクの選択は最初に`なし`

macOSがSystem Audio Recordingを尋ねたら許可します。許可画面が出ない、または最初の録音が無音の場合は、
システム設定のSoundock Devの権限を確認してアプリを再起動します。

## 3. fixtureで2 process交差routingを確認

### 3-1. fixtureをbuild

Soundock Devを起動したまま、Terminal 2で次を貼り付けます。

```sh
cd /Users/watanuki.keisuke/Repositories/soundock
/bin/sh ./Soundock/Scripts/build-mix-minus-fixture.sh
```

終了コードが`0`なら、次へ進みます。

### 3-2. 2つの録音processを同時に開始

Terminal 2で、次を一括貼り付けます。各processは15秒間動作します。

```sh
cd /Users/watanuki.keisuke/Repositories/soundock
RESULT_DIR="/Users/watanuki.keisuke/Repositories/soundock/Soundock/.build/cross-route-results"
mkdir -p "$RESULT_DIR"
rm -f "$RESULT_DIR"/a-0.f32 "$RESULT_DIR"/b-0.f32
"/Users/watanuki.keisuke/Repositories/soundock/Soundock/.build/mix-minus-fixture/consumer" 440 1 "$RESULT_DIR/a" &
PID_A=$!
"/Users/watanuki.keisuke/Repositories/soundock/Soundock/.build/mix-minus-fixture/consumer" 660 1 "$RESULT_DIR/b" &
PID_B=$!
wait "$PID_A"
wait "$PID_B"
```

Terminal 2に`a-0.f32: 720000 stereo frames`と`b-0.f32: 720000 stereo frames`に近い表示が出れば、録音自体は完了です。
数値が少なくても、次のanalyzerが「fewer than five seconds」と言わなければ解析できます。

### 3-3. 周波数を自動判定

同じTerminal 2で次を一括貼り付けます。

```sh
cd /Users/watanuki.keisuke/Repositories/soundock
/usr/bin/python3 ./Soundock/Scripts/analyze-mix-minus-fixture.py \
  "/Users/watanuki.keisuke/Repositories/soundock/Soundock/.build/cross-route-results/a-0.f32" 440 660
/usr/bin/python3 ./Soundock/Scripts/analyze-mix-minus-fixture.py \
  "/Users/watanuki.keisuke/Repositories/soundock/Soundock/.build/cross-route-results/b-0.f32" 660 440
```

合格結果は、各コマンドの最後が`PASS`になることです。

- A録音: 440 Hz（自分）が`0.001未満`、660 Hz（相手）が`0.005超`
- B録音: 660 Hz（自分）が`0.001未満`、440 Hz（相手）が`0.005超`

どちらかが`FAIL`、録音が無音、または自分のtoneが残る場合は、結果ディレクトリを消さずに保存し、
Soundock画面の警告とmacOSのバージョンを記録します。

## 4. マイクを追加した交差routing

2 process試験が`PASS`になった後、Soundock Devのマイク欄で物理マイクを1つ選びます。初回はMac内蔵マイクで構いません。
許可を求められたらMicrophoneを許可します。

同じ「3-2」「3-3」をもう一度実行します。自動判定で確認できるのはtoneの分離だけなので、録音中にヘッドホンで次を確認します。

- A（440 Hzを再生したprocess）には、Bの660 Hzと自分のマイクが聞こえる
- B（660 Hzを再生したprocess）には、Aの440 Hzと自分のマイクが聞こえる
- Aには自分の440 Hz、Bには自分の660 Hzが返ってこない

音量が大きすぎる場合は、物理outputの音量を下げます。スピーカーへ切り替えると、micにtoneが回り込み判定できません。

## 5. 境界条件（必要な場合）

### 5-1. 1 process

Soundockのマイクを`なし`に戻し、Terminal 2で次を実行します。

```sh
cd /Users/watanuki.keisuke/Repositories/soundock
RESULT_DIR="/Users/watanuki.keisuke/Repositories/soundock/Soundock/.build/cross-route-results/one"
mkdir -p "$RESULT_DIR"
"/Users/watanuki.keisuke/Repositories/soundock/Soundock/.build/mix-minus-fixture/consumer" 440 1 "$RESULT_DIR/one"
```

この録音は無音であることが期待値です。マイクを選んだ状態で同じ操作をすると、toneではなくマイクだけが届きます。

### 5-2. 同一PIDの複数client

fixtureの第2引数を`2`に変更して実行します。

```sh
cd /Users/watanuki.keisuke/Repositories/soundock
RESULT_DIR="/Users/watanuki.keisuke/Repositories/soundock/Soundock/.build/cross-route-results/same-pid"
mkdir -p "$RESULT_DIR"
"/Users/watanuki.keisuke/Repositories/soundock/Soundock/.build/mix-minus-fixture/consumer" 440 2 "$RESULT_DIR/one"
```

`one-0.f32`と`one-1.f32`をそれぞれ解析し、同じ結果になることを確認します。

### 5-3. 3つの異なるprocess

この条件では、意図しない音声共有を避けるため全routeが無音になります。3つ目を開始した後、Soundock画面に
「Soundock入力を使っているアプリが3つ以上あります」という警告が出ることを確認します。これは失敗ではなく、
安全停止の合格結果です。

## 6. 実アプリ（fixture合格後のみ）

fixtureが合格した後、ChatGPTと会議アプリを終了し、次の順で起動します。

1. Soundock Devを起動し、物理マイクを1つ選ぶ
2. 会議アプリの入力デバイスを`Soundock Dev Virtual Device`にする
3. ChatGPTの入力デバイスを`Soundock Dev Virtual Device`にする
4. 会議アプリから短く発話する
5. ChatGPTから返答を発生させる

確認すること:

- ChatGPTへ、物理マイクと会議アプリの相手の声が届く
- 会議アプリへ、物理マイクとChatGPTの返答音声が届く
- ChatGPT自身の返答がChatGPTへ再入力されない
- 会議アプリ自身の再生音が会議へ再送信されない

アプリによっては、入力clientのPIDと再生音を出すprocessが一致しない場合があります。その場合は、
この実装の自動process対応付けでは検証不成立です。アプリ名を手動登録して合格扱いにはしません。

## 7. 失敗時に残すものと削除

失敗時は次を保存します。

- `a-0.f32`、`b-0.f32`とanalyzerの出力
- Soundock画面の警告、OSStatus
- macOS、Mac、物理input/output、対象アプリとversion
- 1/2/3 processのどの条件で失敗したか

録音にはマイクや会議音声が含まれる可能性があります。共有せず、確認後に必要なら次で削除します。

```sh
rm -rf "/Users/watanuki.keisuke/Repositories/soundock/Soundock/.build/cross-route-results"
```
