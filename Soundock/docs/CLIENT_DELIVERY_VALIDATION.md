# 単一deviceのclient別配送検証

更新日: 2026-09-10

この検証は、1台の`Soundock Dev Virtual Device`から複数のHAL clientへ異なるPCMを返せるI/O段階を
特定します。process tap、Soundock appのmix、physical mic、helperからのPCMは使用しません。Debug driverが
`inClientID`から生成した固有の2 channel信号を直接返すため、失敗箇所をclient配送だけに限定できます。

## 検証する3経路

1. `ReadInput`のmain bufferへclient固有信号を書く
2. in-place `ProcessInput`のmain bufferへclient固有信号を書く
3. out-of-place `ProcessInput`のsecondary bufferへclient固有信号を書く

3は現在の製品routingが採用した経路です。1または2だけが成功した場合は、その経路へclient別ring readを移します。
すべて失敗した場合に限り、単一device内のclient別PCMがこのHAL構成では成立しないと判断します。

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
記録された経路だけが`PASS`です。終了行の`Passing modes:`が空なら、単一deviceの3候補すべてが不成立です。

結果directoryは`.build/client-delivery-probe/results/<timestamp>`です。出力全文とdirectory pathを保存します。
この検証にSystem Audio Recording、Microphone許可、ヘッドホンは不要です。
