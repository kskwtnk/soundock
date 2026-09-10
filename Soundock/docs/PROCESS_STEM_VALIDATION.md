# 包含process tapの独立stem検証

状態: 2 process同時取得の実機音声結果は合格。

## 目的

Soundock入力を使用する2 processをA/Bとしたとき、各processの出力だけを包含するCore Audio tapから
独立したPCMを同時に取得できるか確認します。これは次のroutingを実装する前の技術ゲートです。

```text
Aへの入力 = physical mic + Bのoutput stem
Bへの入力 = physical mic + Aのoutput stem
```

PR #18で不成立だった「processごとのsingleton除外global tap」と異なり、この検証では
`initStereoMixdownOfProcesses:`で指定processだけを取得します。driver、helper、Soundockの共有ringは使いません。

## 前提

- macOS 14.2以降
- 通常出力を48 kHzに設定
- System Audio Recordingを許可できること
- 低音量のヘッドホン。検証中は440 Hzと660 Hzのtoneが約12秒流れます

driverやhelperの導入、管理者権限、SIP変更、coreaudiod再起動は不要です。

## 実行

リポジトリの`Soundock/`で次を実行します。

```sh
./Scripts/run-process-stem-probe.sh
```

スクリプトは検証用appをbuild・署名して起動します。appは別processとして440 Hzと660 Hzを再生し、
各PIDに対応するCore Audio process objectを解決して、包含tapを1本ずつ同時に開始します。
初回にmacOSのSystem Audio Recording確認が表示された場合は許可します。許可前のcallbackが無音だった場合は、
app終了後に同じコマンドをもう一度実行します。

結果は`.build/process-stem-probe/results/<timestamp>/`へ保存されます。

- `stem-440.f32`: 440 Hz processだけを指定したtap
- `stem-660.f32`: 660 Hz processだけを指定したtap
- `probe-result.txt`: PID、process object、取得frame数

## 合否

先頭・末尾2秒を除いた左channelを解析します。

```text
stem-440: 440 Hz > 0.005、660 Hz < 0.001
stem-660: 660 Hz > 0.005、440 Hz < 0.001
```

両方が`PASS`なら包含tapの独立stem取得は成立です。全無音、両tone混在、両tapが同じtoneへ収束、
5秒未満の取得は不合格です。build成功やtap/aggregate作成成功だけで成立とは判定しません。

## 合格後の次段階

1. Zoom、ChatGPT、Safari/Chrome上のMeetで、virtual input clientのprocessとoutput processの対応を記録する。
2. 全active processを1本の包含tapで共通mixにし、全clientへ同じPCMを配送する。
3. fixtureで全clientが全toneを受信することを確認してからphysical micを追加する。
4. ヘッドホンで各アプリのecho cancellationを確認し、その後にclock driftとspeaker利用時の音響echoを評価する。

単一input streamのclient別PCM配送は別probeで不成立となったため、独立stemをclient別mix-minusには使用しません。

## 2026-09-10の実機結果

macOS 26.6.2、Apple Silicon、48 kHz通常出力で2つの包含tapを同時実行しました。

```text
440 stem: expected 0.100000、660 rejected 0.000000 -> PASS
660 stem: expected 0.100000、440 rejected 0.000000 -> PASS
両stem: 576000 frames、tap OSStatus 0
```

包含process tapは指定したprocessのPCMを独立して返すという技術ゲートに合格しました。これはfixtureでの
source分離を示すものであり、ChatGPT、Zoom、Meetのhelper process対応、client別delivery、physical mic mix、
長時間安定性が検証済みという意味ではありません。
