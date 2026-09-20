# Soundock 開発ガイド

利用者向けの導入・使い方は[リポジトリREADME](../README.md)、現在の機能と確認結果は
[STATUS](docs/STATUS.md)を参照してください。プロトタイプは現状で目的を満たしています。
以下のコマンドは、特記がなければリポジトリ直下から`cd Soundock`した状態で実行します。

## ソース構成

- `Soundock.xcodeproj` — SwiftUI appの`Soundock`と、AudioServerPlugInの`SoundockDriver`の2 target
- `SoundockApp/` — UI、物理マイク入力、process tap、ルーティング
- `SoundockDriver.c` — 入力専用の仮想デバイス
- `SoundockControlService/` — appとdriverへ共有メモリを渡すsystem helper
- `Shared/` — SPSCリング、制御protocol、mixer、callback向けC実装
- `Tests/`・`Scripts/` — 回帰テスト、実機確認、ビルド・導入・配布用ツール

## ローカルビルド

XcodeとCommand Line Toolsを用意して実行します。

```sh
./Scripts/build-local.sh
```

host test、app/driver/helperのDebug build、ad-hoc署名と検証を行い、生成物をGit管理外の`.build/`へ出力します。
host testだけなら`/bin/sh ./Scripts/test-host.sh`を使います。Release pkg buildも同じテスト入口を使います。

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
以下はHALへの書込みを伴うため、内容を確認したうえでユーザー自身が実行します。

```sh
sudo ./Scripts/install-dev.sh --apply   "$PWD/.build/driver/Build/Products/Debug/SoundockDevDriver.driver"   "$PWD/.build/control-service-dev/com.kskwtnk.soundock.driver-control.dev"
```

Macを再起動し、build先の`Soundock Dev.app`を起動します。配布版との音声取得の干渉を避けるため、
通常はSoundockとSoundock Devの一方だけを起動します。導入内容は次で確認できます。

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

削除後もMacを再起動します。各scriptは対象チャンネルだけを操作し、音声サービスやMacを自動再起動しません。
旧`install-driver.sh`は案内のみ、`uninstall-driver.sh`は開発版削除への互換入口です。

## 変更時の確認

共通mixの実機確認と音質診断は[検証手順](docs/COMMON_MIX_VALIDATION.md)を使います。
Soundock入力を使用しない別アプリの再生音は取り込みません。

管理者権限なしでhelperの接続・共有メモリを確認する場合は`./Scripts/test-control-service.sh`を使います。
この試験はGUIのlaunchd領域に一時serviceを登録・削除します。

## 関連文書

- [STATUS](docs/STATUS.md) — 現在の機能、確認結果、配布状態
- [ARCHITECTURE](docs/ARCHITECTURE.md) — 音声経路、識別子、変更時の注意
- [COMMON_MIX_VALIDATION](docs/COMMON_MIX_VALIDATION.md) — 音声到達の確認と音質診断
- [RELEASING](docs/RELEASING.md) — 配布する場合の署名・pkg・公証手順
- [CHANGELOG](CHANGELOG.md) — リリースごとの変更
