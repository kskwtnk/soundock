# Soundock 開発ガイド

このディレクトリには、SoundockのSwiftUIアプリ、AudioServerPlugIn、control helper、共有音声処理、
テスト、ビルドスクリプトがあります。利用者向けの導入・削除手順はリポジトリの
[README](../README.md)を参照してください。

## ソース構成

- `Soundock.xcodeproj`
  - `Soundock` — SwiftUIアプリとRouter Engine
  - `SoundockDriver` — 入力専用AudioServerPlugIn `.driver`
- `SoundockApp/` — UI、物理マイク入力、system audio tap、ルーティング
- `SoundockDriver.c` — `Soundock Virtual Device`を公開するdriver
- `SoundockControlService/` — appとdriverへ共有メモリを渡すsystem helper
- `Shared/` — SPSCリング、制御protocol、mixer、callback向けC実装
- `Tests/` — realtime処理、状態遷移、control接続のhost test
- `Scripts/` — ローカルbuild、開発用導入、release package作成
- `docs/` — 現行仕様、実装状況、ロードマップ、ADR、履歴

## ローカルビルド

前提はXcodeとCommand Line Toolsです。通常の検証には次を使います。

```sh
./Scripts/build-local.sh
```

このスクリプトはhost test、appとdriverのDebug build、ローカルテスト用ad-hoc署名、署名検証を行います。
生成物はGit管理外の`.build/`へ出力されます。

主要な生成物:

- `.build/app/Build/Products/Debug/Soundock.app`
- `.build/driver/Build/Products/Debug/SoundockDriver.driver`
- `.build/control-service/com.kskwtnk.soundock.driver-control`

control serviceのプロセス間mappingだけを管理者権限なしで検証する場合は、次を実行します。

```sh
./Scripts/test-control-service.sh
```

## 開発用driverの導入

> [!CAUTION]
> 以下はソースから作ったDebug buildをローカルMacへ入れる開発者向け手順です。
> 公開版の利用者はルートREADMEのpkg手順を使用してください。

`/Library/Audio/Plug-Ins/HAL`への書込みには管理者権限が必要です。内容を確認したうえで、
ユーザー自身が明示的に実行します。

```sh
sudo ./Scripts/install-driver.sh --apply \
  .build/driver/Build/Products/Debug/SoundockDriver.driver \
  .build/control-service/com.kskwtnk.soundock.driver-control
```

導入後にMacを再起動します。開発中は`sudo killall coreaudiod`で再読込みできる場合がありますが、
実行中の音声アプリを中断するため、スクリプトからは実行しません。

開発用driverだけを削除する場合:

```sh
sudo ./Scripts/uninstall-driver.sh --apply
```

appを含むSoundock一式を削除する場合:

```sh
sudo ./Scripts/uninstall-soundock.sh --apply
```

どちらも実行後にMacを再起動します。

## 文書

- [ドキュメント案内](docs/README.md) — 読者別の入口と更新ルール
- [実装状況](docs/STATUS.md) — 現在動く範囲、検証済み環境、既知制約
- [現行アーキテクチャ](docs/ARCHITECTURE.md) — 現在の構成と不変条件
- [ロードマップ](docs/ROADMAP.md) — 未完了の成果と優先順
- [リリース手順](docs/RELEASING.md) — maintainer向け署名・pkg・公証手順
- [ADR](docs/adr/README.md) — 重要な技術判断とその理由
- [変更履歴](CHANGELOG.md) — リリースごとの利用者影響

識別子、音声形式、realtime規約などの固定事項は、リポジトリ直下の`AGENTS.md`と
[現行アーキテクチャ](docs/ARCHITECTURE.md)を参照してください。
