# 包含process tapの独立stem検証

更新日: 2026-09-13。状態: 2 process同時取得は実機合格。現在の配送方式は共通mix。

## 目的

2つの音源processをA/Bとし、各processだけを包含するCore Audio tapから独立したPCMを同時に取得できるか
確認します。取得段階だけの独立probeであり、仮想入力へclient別PCMを返す試験ではありません。

```text
Aの出力 → Aの包含tap → A専用録音file
Bの出力 → Bの包含tap → B専用録音file
```

`initStereoMixdownOfProcesses:`で指定processだけを取得し、driver、helper、Soundockの共有ringは使いません。
PR #18の除外tapを含む経路は不合格でしたが、当時の最終録音だけでtapのみを原因とした結論は撤回しています。
経緯は[ROUTING_LESSONS.md](ROUTING_LESSONS.md)を参照してください。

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

## 製品経路との関係

現行製品は全active processを1本の包含tapにまとめ、全clientへ共通PCMを配送します。
その回帰は[COMMON_MIX_VALIDATION.md](COMMON_MIX_VALIDATION.md)で判定します。
単一input streamのclient別PCMは[別probe](CLIENT_DELIVERY_VALIDATION.md)で不成立でした。
この取得PASSを理由にclient別mix-minusを再採用しません。対応アプリ拡大・長時間試験は[ROADMAP.md](ROADMAP.md)にあります。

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
