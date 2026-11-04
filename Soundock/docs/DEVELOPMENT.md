# Soundock 開発ガイド

利用者向けの導入・使い方は[リポジトリREADME](../../README.md)、現在の機能と確認結果は[STATUS](STATUS.md)を参照してください。

## ソース構成

- `Soundock.xcodeproj` — SwiftUI appの`Soundock`と、AudioServerPlugInの`SoundockDriver`の2 targets
- `SoundockApp/` — UI、物理マイク入力、process tap、ルーティング
- `SoundockDriver.c` — 入力専用の仮想デバイス
- `SoundockControlService/` — appとdriverへ共有メモリを渡すsystem helper
- `Shared/` — SPSCリング、制御protocol、mixer、callback向けC実装
- `Tests/` — テスト本体、fixture、probe、解析ツールのテスト
- `Scripts/` — テストのビルド・実行、解析、ビルド・導入・配布の入口

## ローカルビルド

XcodeとCommand Line Toolsを用意して実行します。

```sh
./Soundock/Scripts/build-local.sh
```

host testとapp/driver/helperのDebug build・署名検証を行い、生成物をGit管理外の`.build/`へ出力します。
署名は標準でad-hoc署名を使用します。
host testだけなら`/bin/sh ./Soundock/Scripts/test-host.sh`を使います。
Release pkg buildも同じテスト入口を使います。

System Audio Recording権限をbuild間で安定させる場合は、KeychainにあるApple Development証明書名を指定できます。
未指定時は証明書不要のad-hoc署名です。

```sh
SOUNDOCK_DEVELOPMENT_SIGN_IDENTITY="Apple Development: Your Name (TEAMID)"   ./Soundock/Scripts/build-local.sh
```

主な生成物:

- `Soundock/.build/app/Build/Products/Debug/Soundock Dev.app`
- `Soundock/.build/driver/Build/Products/Debug/SoundockDevDriver.driver`
- `Soundock/.build/control-service-dev/com.kskwtnk.soundock.driver-control.dev`

## 開発版の導入・削除

Debug版はapp、driver、仮想入力、helperのidentityが配布版と異なり、配布版を残して導入できます。
以下のコマンドはHALへの書き込みを伴います。
内容を確認してから実行してください。

```sh
sudo ./Soundock/Scripts/install-dev.sh --apply \
  "$PWD/Soundock/.build/driver/Build/Products/Debug/SoundockDevDriver.driver" \
  "$PWD/Soundock/.build/control-service-dev/com.kskwtnk.soundock.driver-control.dev"
```

Macを再起動し、build先の`Soundock Dev.app`を起動します。
配布版との音声取得の干渉を避けるため、通常はSoundockとSoundock Devの一方だけを起動します。
導入内容は次で確認できます。

```sh
./Soundock/Scripts/verify-installed.sh --dev
./Soundock/Scripts/verify-installed.sh --release
```

開発版だけを削除する場合:

```sh
sudo ./Soundock/Scripts/uninstall-dev.sh --apply
```

配布版だけを削除する場合:

```sh
sudo ./Soundock/Scripts/uninstall-soundock.sh --apply
```

削除後もMacを再起動します。

## 変更時の確認

共通mixの実機確認と音質診断は[検証手順](COMMON_MIX_VALIDATION.md)を使います。
「すべてのシステム音」は、Macで再生するすべての音を取り込みます。
「Soundockを入力にしているものだけ」は、Soundockを入力として使用中のアプリの再生音を取り込みます。

管理者権限なしでhelperの接続・共有メモリを確認する場合は`./Soundock/Scripts/test-control-service.sh`を使います。
この試験はGUIのlaunchd領域に一時serviceを登録・削除します。

## 関連文書

- [STATUS](STATUS.md) — 現在の機能、確認結果、配布状態
- [ARCHITECTURE](ARCHITECTURE.md) — 音声経路、識別子、変更時の注意
- [COMMON_MIX_VALIDATION](COMMON_MIX_VALIDATION.md) — 音声到達の確認と音質診断
- [RELEASING](RELEASING.md) — 配布する場合の署名・pkg・公証手順
- [CHANGELOG](../CHANGELOG.md) — リリースごとの変更
