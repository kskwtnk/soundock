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

## 作業前の確認

[要件](docs/REQUIREMENTS.md)と[実装状況](docs/STATUS.md)を読み、ルーティングを変える場合は
[判断と再発防止](docs/ROUTING_LESSONS.md)も参照してください。以下のコマンドは、特記がなければ
リポジトリ直下から`cd Soundock`した状態で実行します。

現行は全active processの出力とmicの共通mixです。QuickTime等の入力選択だけでは、入力を使用しない別の
再生アプリの音は入りません。旧global tap版の録音手順をそのまま回帰判定に使わないでください。

## ローカルビルド

前提はXcodeとCommand Line Toolsです。通常の検証には次を使います。

```sh
./Scripts/build-local.sh
```

このスクリプトはhost test、appとdriverのDebug build、helper build、ローカルテスト用ad-hoc署名、署名検証を行います。
診断probeは各手動検証の入口でbuildし、必要なanalyzer確認を行います。
テストの責務と削減判断は[TEST_REVIEW.md](docs/TEST_REVIEW.md)を参照してください。
host testだけを実行する場合は`/bin/sh ./Scripts/test-host.sh`を使います。
Debug buildとRelease pkg buildも同じ入口を呼び、署名・構成品の検証は各buildで行います。
生成物はGit管理外の`.build/`へ出力されます。

active consumerだけを包含できることの実機検証は、製品driverを変更せず次で実行します。

```sh
./Scripts/run-process-stem-probe.sh
```

低音量のヘッドホンと48 kHzの通常出力が必要です。詳細と合否基準は
[包含process tapの独立stem検証](docs/PROCESS_STEM_VALIDATION.md)を参照してください。

開発版app/driver/helperを導入した後のN-process共通mix検証は、
[共通mixの実機検証](docs/COMMON_MIX_VALIDATION.md)に従います。この試験はSoundock Dev Virtual Deviceを
実際の入力として使うため、上記probeとは別に開発版の導入とMacの再起動が必要です。

Meet + GPT-Liveの音質を段階別に診断する場合も同じ文書に従い、次を実行します。明示起動したDebug診断だけが
統計を保存し、PCM sampleは保存しません。

```sh
./Scripts/run-live-quality-diagnostics.sh
```

[単一deviceのclient別配送検証](docs/CLIENT_DELIVERY_VALIDATION.md)は、却下したclient別PCM方式の実機根拠です。

System Audio Recording権限をbuild間で安定させたい場合は、KeychainにあるApple Development証明書名を
`SOUNDOCK_DEVELOPMENT_SIGN_IDENTITY`へ指定できます。未指定時は証明書不要のad-hoc署名です。

```sh
SOUNDOCK_DEVELOPMENT_SIGN_IDENTITY="Apple Development: Your Name (TEAMID)" \
  ./Scripts/build-local.sh
```

主要な生成物:

- `.build/app/Build/Products/Debug/Soundock Dev.app`
- `.build/driver/Build/Products/Debug/SoundockDevDriver.driver`
- `.build/control-service-dev/com.kskwtnk.soundock.driver-control.dev`

Debug buildは、インストール済みの配布版を上書きしない独立した開発チャンネルです。app、driver、
virtual device、control serviceの識別子と表示名が配布版とは異なります。配布版pkgを入れたまま開発版を
導入・削除できます。ただし、system audio tapや録音アプリとの組合せを切り分けやすくするため、通常は
`Soundock`と`Soundock Dev`の一方だけを起動します。

control serviceのプロセス間mappingだけを管理者権限なしで検証する場合は、次を実行します。

```sh
./Scripts/test-control-service.sh
```

## 開発版の導入

> [!CAUTION]
> 以下はソースから作ったDebug buildをローカルMacへ入れる開発者向け手順です。
> 公開版の利用者はルートREADMEのpkg手順を使用してください。

`/Library/Audio/Plug-Ins/HAL`への書込みには管理者権限が必要です。内容を確認したうえで、
ユーザー自身が明示的に実行します。

```sh
sudo ./Scripts/install-dev.sh --apply \
  "$PWD/.build/driver/Build/Products/Debug/SoundockDevDriver.driver" \
  "$PWD/.build/control-service-dev/com.kskwtnk.soundock.driver-control.dev"
```

このスクリプトが変更するのは、名前に`Dev`または`.dev`を含むdriver、helper、LaunchDaemonだけです。
`/Applications/Soundock.app`と配布版driverには触れません。導入後にMacを再起動し、Debug appはbuild先から
起動します。開発中にcoreaudiodだけを再起動すると音声アプリを中断するため、スクリプトからは行いません。

導入された配布版と開発版の構成が混在していないことは、次で確認できます。

```sh
./Scripts/verify-installed.sh --release
./Scripts/verify-installed.sh --dev
```

### 配布版との両立を実機確認する

以下の音声確認は、配布版も共通mix方式のv0.3.0である場合です。v0.2.0を残して検証する場合は、
配布版の音声合否を[0.2.0の変更履歴](CHANGELOG.md)と当時のglobal取得・consumer除外仕様で判定します。

1. Soundock、会議・録音アプリを終了し、`./Scripts/verify-installed.sh --release`が成功することを確認する。
2. `./Scripts/build-local.sh`を実行し、上記の`install-dev.sh`で開発版driver/helperを導入する。
3. Macを再起動する。
4. `verify-installed.sh`を`--release`と`--dev`の両方で実行する。
5. Audio MIDI設定または録音アプリで`Soundock Virtual Device`と`Soundock Dev Virtual Device`の両方を確認する。
6. 配布版appだけを起動し、会議アプリとChatGPTの入力を前者へ設定して、micと互いの再生音が届くことを確認してから終了する。
7. Debug appだけを起動し、必要なら別のSystem Audio Recording権限を許可し、両アプリの入力を後者へ設定して同じ確認を行う。
8. `uninstall-dev.sh`を実行して再起動し、開発版deviceだけが消え、配布版の検出と録音が維持されることを確認する。

合格条件は、各appが同じチャンネルのdriverを検出し、期待する音声が届き、開発版の導入・削除の前後で
配布版のファイル、署名、device、権限が維持されることです。「ドライバを検出」表示だけでは音声の合格にしません。
両appの同時起動はこの確認の対象外です。

開発版だけを削除する場合:

```sh
sudo ./Scripts/uninstall-dev.sh --apply
```

配布版のapp、driver、helper、LaunchDaemonを削除する場合（Debug開発版は残る）:

```sh
sudo ./Scripts/uninstall-soundock.sh --apply
```

どちらも実行後にMacを再起動します。旧`install-driver.sh`は、Debug artifactを配布版のパスへ入れる事故を
防ぐため廃止しました。`uninstall-driver.sh`は互換用に開発版だけを削除します。

## 文書

- [ドキュメント案内](docs/README.md) — 読者別の入口と更新ルール
- [実装状況](docs/STATUS.md) — 現在動く範囲、検証済み環境、既知制約
- [要件](docs/REQUIREMENTS.md) — 利用者の目的、現行動作、製品範囲
- [判断と再発防止](docs/ROUTING_LESSONS.md) — mix-minusから共通mixへ至った根拠とAI向けの注意点
- [現行アーキテクチャ](docs/ARCHITECTURE.md) — 現在の構成と不変条件
- [ロードマップ](docs/ROADMAP.md) — 未完了の成果と優先順
- [単一deviceのclient別配送検証](docs/CLIENT_DELIVERY_VALIDATION.md) — HAL I/O段階を分離する手順
- [N-process共通mixの実機検証](docs/COMMON_MIX_VALIDATION.md) — 開発版の共通音声配送を判定する手順
- [リリース手順](docs/RELEASING.md) — maintainer向け署名・pkg・公証手順
- [ADR](docs/adr/README.md) — 重要な技術判断とその理由
- [変更履歴](CHANGELOG.md) — リリースごとの利用者影響

識別子、音声形式、realtime規約などの固定事項は、リポジトリ直下の`AGENTS.md`と
[現行アーキテクチャ](docs/ARCHITECTURE.md)を参照してください。
