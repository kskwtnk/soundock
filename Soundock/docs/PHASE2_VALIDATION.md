# Phase 2 実機検証手順

> 注記（2026-09-04）: 本文書は仕様変更前のMonitor output経路の検証履歴です。現行の合否判定には使用しません。

## 前提

この手順は管理者権限を伴い、現在の音声経路を中断します。エージェントやスクリプトは`sudo`、
`killall coreaudiod`、再起動を自動実行しません。作業中の音声アプリを終了し、ユーザー自身が実行してください。

## 1. Buildとインストール

```sh
cd Soundock
./Scripts/build-local.sh
./Scripts/test-control-service.sh
sudo ./Scripts/install-driver.sh --apply \
  .build/driver/Build/Products/Debug/SoundockDriver.driver \
  .build/control-service/com.kskwtnk.soundock.driver-control
```

`test-control-service.sh`はuser domainへ一時LaunchAgentを登録し、XPC shared-memory mappingを検証後、
終了時に登録解除します。管理者権限は使いません。

Macを再起動します。再起動後、Audio MIDI設定で`Soundock Virtual Device`が入力・出力に表示されることを確認します。

## 2. 左右・速度・基本経路

```sh
./Scripts/generate-phase2-test-tone.sh
```

1. Sound設定の出力を`Soundock Virtual Device`へ変更する
2. Soundockアプリを起動し、48 kHz stereoの物理出力を選択する
3. GUIがcontrol `Connected`、physical output routing `running`を示すことを確認する
4. `afplay .build/test-audio/soundock-phase2-test.wav`を実行する
5. 0〜1秒は左440 Hz、1〜2秒は右660 Hz、2〜10秒は両方から聞こえることを確認する
6. pitchと再生時間が変化せず、ring fill、underrun、overrunを記録する

## 3. callbackと連続再生

- 64/128/256/512/1024 frameの境界処理は`build-local.sh`内のホストテストで確認する
- test toneまたは既知の48 kHz stereo音源を10分連続再生する
- 停止、クラッシュ、明白な周期noise、左右反転、速度変化がないことを確認する
- 終了時のring fill範囲、underrun/overrun、概算latencyを記録する

## 4. 切断と再接続

- 音声再生中にSoundockアプリを終了し、coreaudiodと他の音声アプリが継続することを確認する
- Soundockアプリを再起動し、古い音声を再生せず新しいgenerationで再接続することを確認する
- GUIに表示されるgeneration番号が再起動前後で変わることを記録する
- 物理出力を抜き差しし、クラッシュせずGUIが停止またはerror状態を示すことを確認する
- 再選択またはRefresh後に安全に再開できることを確認する

## 5. 記録する未検証条件

- macOSとXcode version、Mac architecture、物理出力名、接続方式
- callback/buffer size、ring fill範囲、underrun/overrun、latency
- helper、app、driverの署名方式
- 再現したerrorと復旧手順

合格結果を`IMPLEMENTATION_STATUS.md`へ反映するまでPhase 2は完了扱いにしません。

## 2026-09-02 実機結果

- 48 kHz stereo test toneとYouTube Musicを選択物理出力から再生できた
- 聴感上の速度異常、停止、crashなし
- ring fillは約3000〜10000 / 16384 frames、overrun 0
- 修正版ではproducer停止中にidle underrunが増加しない
- 10分連続再生で停止、crash、明白な周期noiseなし
- app終了・再起動でgenerationが更新され、古い音声を再生せず再接続した
- 切断・再接続で意図しない音切れやapp crashなし
- producer停止後、旧実装ではidle silenceがunderrunへ約300万〜400万frames加算された

最後の値は音声障害ではなく診断定義の問題でした。完全な空ringをidle silenceとして除外し、partial readだけを
underrunへ数えるよう修正し、再計測で解消を確認しました。左右・速度、10分試験、generation切替、古い音声を
再生しないことまで確認済みです。

MacBook Air Speakersで上記を確認しました。3.5 mm EarPodsの着脱でも停止・crashなく内蔵出力の
スピーカー／ヘッドホン切替に追従しました。独立したUSB audio deviceの抜き差し、latency測定、
helper単体の強制切断は未確認です。

Studio Display Speakersは8chかつ選択前44.1 kHzでした。2ch限定判定を2ch以上へ変更し、選択時に
48 kHzへ自動設定する修正後、routingが開始して実音声が再生されることを確認しました。
