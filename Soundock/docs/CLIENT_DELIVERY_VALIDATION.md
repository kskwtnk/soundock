# 単一deviceのclient別配送検証

更新日: 2026-09-10

この検証は、1台の`Soundock Dev Virtual Device`から複数のHAL clientへ異なるPCMを返せるI/O段階を
特定します。process tap、Soundock appのmix、physical mic、helperからのPCMは使用しません。Debug driverが
`inClientID`から生成した固有の2 channel信号を直接返すため、失敗箇所をclient配送だけに限定できます。

## 検証する6経路

2種類のclient APIそれぞれで、3つのdriver I/O経路を確認します。

- legacy `AudioDeviceCreateIOProcID`: tone fixtureと同じ低水準HAL client
- AUHAL: ChatGPTや会議アプリの一般的なaudio unit入力に近いclient

各APIで`ReadInput` main buffer、in-place `ProcessInput` main buffer、out-of-place `ProcessInput` secondary
bufferを比較します。最後の経路は現在の製品routingが採用した方式です。legacyがFAILでもAUHALがPASSすれば、
実アプリ経路を維持できる可能性があります。6経路すべてがFAILした場合に限り、今回のHAL構成では単一device内の
client別PCMを成立させられないと判断します。

## 安全性

- 検査propertyと信号生成は`DEBUG` buildだけに含まれ、Release driverはproperty自体を公開しません。
- 信号はvirtual inputへだけ書かれ、physical outputからtoneを再生しません。
- probe modeはdevice I/O停止中だけ変更でき、script終了時に`off`へ戻します。
- callbackは固定長loopだけで、allocation、lock、log、IPCを行いません。

## 手順

`Soundock/`を作業directoryにしてbuildします。

```sh
./Scripts/build-local.sh
```

開発版driver/helperを更新します。管理者権限を使うため、内容を確認してユーザー自身が実行します。

```sh
sudo ./Scripts/install-dev.sh --apply \
  "$PWD/.build/driver/Build/Products/Debug/SoundockDevDriver.driver" \
  "$PWD/.build/control-service-dev/com.kskwtnk.soundock.driver-control.dev"
```

Macを再起動した後、`Soundock Dev`と`Soundock Dev Virtual Device`を入力にしている全アプリを終了します。
続いて次を実行します。

```sh
/bin/sh ./Scripts/run-client-delivery-probe.sh
```

各経路について、2つの録音のL/R平均値、時間変動、signature間距離を表示します。異なるclient固有値が安定して
記録された経路だけが`PASS`です。終了行の`Passing paths:`が空なら、legacy/AUHALの6候補すべてが不成立です。

## 実機結果

2026-09-10、macOS 26.6.2、Apple Siliconで6経路すべてがFAILしました。

| client API | driver I/O経路 | A deviation | B deviation | A/B separation |
|---|---|---:|---:|---:|
| legacy | `ReadInput` | 0.037285 | 0.037335 | 0.000084 |
| legacy | in-place `ProcessInput` | 0.032051 | 0.032081 | 0.000081 |
| legacy | out-of-place `ProcessInput` | 0.039117 | 0.039109 | 0.000087 |
| AUHAL | `ReadInput` | 0.016123 | 0.016151 | 0.000013 |
| AUHAL | in-place `ProcessInput` | 0.021146 | 0.021111 | 0.000027 |
| AUHAL | out-of-place `ProcessInput` | 0.046343 | 0.046349 | 0.000434 |

合格には各録音のdeviationが0.001未満、A/B separationが0.001超である必要があります。全経路でA/B差より
録音内の変動が大幅に大きく、2 clientは安定した別signatureではなく、実質同じ時間変化するPCMを受けました。
この結果により、同じ48 kHz stereo形式を使う複数clientへ、1つのAudioServerPlugIn input streamから
`inClientID`ごとに異なるPCMを返す設計は不成立と判断します。

確認結果は`.build/client-delivery-probe/results/20260910-154704`に保存しました。

今後の再検証結果は`.build/client-delivery-probe/results/<timestamp>`へ出力されます。この検証に
System Audio Recording、Microphone許可、ヘッドホンは不要です。
