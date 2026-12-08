# Soundock 開発ガイド

利用者向けの導入・使い方は[リポジトリREADME](../README.md)、現在の機能と確認結果は[STATUS](STATUS.md)を参照してください。

## ソース構成

- `Soundock.xcodeproj/` — appとdriverのXcodeプロジェクト
- `Sources/App/` — UI、物理マイク入力、process tap、ルーティング
- `Sources/Driver/` — 仮想デバイスとその設定・リソース
- `Sources/ControlService/` — appとdriverへ共有メモリを渡すsystem helper
- `Sources/AudioCore/` — リング、mixer、音声経路
- `Sources/ControlProtocol/` — 制御protocol
- `Tests/` — テスト本体、fixture、probe、解析ツールのテスト
- `Scripts/` — テストのビルド・実行、解析、ビルド・導入・配布の入口

## ローカルビルド

XcodeとCommand Line Toolsを用意して実行します。

```sh
./Scripts/build-local.sh
```

host testとapp/driver/helperのDebug build・署名検証を行い、生成物をGit管理外の`.build/`へ出力します。
署名は標準でad-hoc署名を使用します。
host testだけなら`/bin/sh ./Scripts/test-host.sh`を使います。
Release pkg buildも同じテスト入口を使います。
個別のスイートは`/bin/sh ./Scripts/test-host.sh routes`のように名前を指定して実行します。

host testの責任は次のように分けます。

- `SoundockRingBufferTests` — ringの境界・並行性
- `SoundockRoutesTests` — 同一cycleの共有、連続配送、世代拒否、lifetime gate
- `SoundockControlMultiLocalTests`・`SoundockDriverLifecycleLocalTests` — 実XPC、全bank失効、再接続、停止時の参照drain、入力の追加・削除、不正なroster・manifestの拒否
- `SoundockProcessRoutingTests` — 自己音除外の組合せ
- `SoundockDriverPropertyTests` — 識別子、公開プロパティ、control通知
- `SoundockCaptureRoutesTests`・`SoundockDriverDeviceIOTests` — 下位層への呼出し契約
- `SoundockInputRouterTests`・`SoundockAppStateTests` — 制御状態の受渡し、再試行の抑制、マイクのサンプルレート変換、保存設定、入力追加・削除の完了とエラー表示

System Audio Recording権限をbuild間で安定させる場合は、KeychainにあるApple Development証明書名を指定できます。
未指定時は証明書不要のad-hoc署名です。

```sh
SOUNDOCK_DEVELOPMENT_SIGN_IDENTITY="Apple Development: Your Name (TEAMID)"   ./Scripts/build-local.sh
```

主な生成物:

- `.build/app/Build/Products/Debug/Soundock Dev.app`
- `.build/driver/Build/Products/Debug/SoundockDevDriver.driver`
- `.build/control-service-dev/com.kskwtnk.soundock.driver-control.dev`

## 開発版の導入・削除

Debug版はapp、driver、仮想入力、helperのidentityが配布版と異なり、配布版を残して導入できます。
以下のコマンドはHALへの書き込みを伴います。
内容を確認してから実行してください。

```sh
sudo ./Scripts/install-dev.sh --apply \
  "$PWD/.build/driver/Build/Products/Debug/SoundockDevDriver.driver" \
  "$PWD/.build/control-service-dev/com.kskwtnk.soundock.driver-control.dev"
```

Macを再起動し、build先の`Soundock Dev.app`を起動します。
配布版との音声取得の干渉を避けるため、通常はSoundockとSoundock Devの一方だけを起動します。
導入内容は次で確認できます。

```sh
./Scripts/verify-installed.sh --dev
./Scripts/verify-installed.sh --release
```

開発版だけを削除する場合:

```sh
sudo ./Scripts/uninstall-dev.sh --apply
```

配布版だけを削除する場合:

```sh
sudo ./Scripts/uninstall-soundock.sh --apply
```

削除後もMacを再起動します。

## 変更時の確認

共通mixの実機確認は[検証手順](COMMON_MIX_VALIDATION.md)を使います。
入力の利用開始から終了までの流れは、`/bin/sh ./Scripts/run-audio-scenario.sh`で自動判定できます。
開発版は初期状態で入力が1本なので、この試験とHAL実機音声試験の前にメニューの「+ 追加」で必要な本数まで増やします。
複数入力の開発版では、アプリに対応付けられない再生音は安全のため除外します。
「Soundockを入力にしているものだけ」は、Soundockを入力として使用中のアプリに対応付けられた再生音に限定します。

管理者権限なしでhelperの接続・共有メモリを確認する場合は`./Scripts/test-control-service.sh`を使います。
この試験はGUIのlaunchd領域に一時serviceを登録・削除します。
配布用helperの実行ファイルの絶対パスを引数に渡すと、識別子が正しくてもad-hoc署名のappは接続を拒否されることも確認します。

制御接続の並行性を追加で確認する場合は`SOUNDOCK_TEST_TSAN=1 /bin/sh ./Scripts/test-host.sh driver-control-client`を使います。
通常のXPC試験に加え、ThreadSanitizerがserial queueの同期を認識できるよう、イベントを同じqueueへ再投入した試験も実行します。

## 関連文書

- [STATUS](STATUS.md) — 現在の機能、確認結果、配布状態
- [ARCHITECTURE](ARCHITECTURE.md) — 音声経路、識別子、変更時の注意
- [COMMON_MIX_VALIDATION](COMMON_MIX_VALIDATION.md) — 音が届くかの確認
- [RELEASING](RELEASING.md) — 配布する場合の署名・pkg・公証手順
- [CHANGELOG](../CHANGELOG.md) — リリースごとの変更
