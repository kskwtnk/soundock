# 変更履歴

このファイルは、利用者が「更新して何が変わるか」と「更新前に知るべき制約」を確認するための記録です。
リリース時は、対応した問題、利用者に必要な操作、互換性のない変更、未解決の制約を追記します。

形式は[Keep a Changelog](https://keepachangelog.com/ja/1.1.0/)を参考にし、版は`vX.Y.Z`のGit tagと
GitHub Releaseの版に一致させます。

## [Unreleased]

### Added

- 配布版を残したまま導入・削除できる、別app・driver・virtual device・control service識別子のDebug開発版
- 配布版と開発版の構成を確認する`verify-installed.sh`

### Fixed

- pkg更新時に既存appまたはdriverのbundle version判定でpayloadがskipされ、異なる世代が混在し得る問題

### Verification

- 配布版を残した開発版の導入、両deviceでのQuickTime実録音、開発版だけの削除、削除後の配布版維持を確認

### Documentation

- 利用者向けのインストール、更新、アンインストール手順をリポジトリREADMEへ追加
- 現行仕様、実装状況、将来計画、ADR、完了済みPhaseの履歴を分離

## [0.2.0] - 最初の公開リリース

別Macで報告されていたdriver接続の無音問題を解消し、開発・検証専用だった診断画面とCSV記録機能を
リリース向けに取り除きました。

### Fixed

- driverの初回接続失敗後に自動再接続しない不具合を修正
- helperのapp/driver処理を直列化し、再接続時は古い音声を破棄して新しい共有バッファを配布
- app/driverの接続先をsystem helperへ固定
- 録音アプリの開始・終了などに伴う共有バッファ更新が速く完了すると、音声処理の再開を見逃す不具合

### Removed

- 開発・実機検証専用だった`診断`画面とCSV記録機能（Phase 4診断収集）を削除

### Verification

- 状態遷移・driver再接続の回帰テスト、app/driver Debug/Release buildとad-hoc署名検証に成功
- Developer ID署名済みpkg作成、Apple公証Accepted、staple・ticket検証、Gatekeeperの
  `Notarized Developer ID`評価に成功
- 別Macへの上書き導入・再起動後、QuickTimeでのシステム音・マイク両方の録音と、収録ウィンドウを
  閉じて再度開いた後の音声復帰を確認

## [0.1.4] - driver接続修正preview

- driverの初回接続失敗後に自動再接続しない不具合を修正
- helperのapp/driver処理を直列化し、再接続時は古い音声を破棄して新しい共有バッファを配布
- 接続先をsystem helperへ固定し、診断画面とCSVへdriverの共有メモリ受領世代を追加
- 0.1.3で報告された別Macの無音は修正版pkgでの実録音が未確認
- 長時間安定性、再接続、対応macOSとIntel Macの互換性は、まだ正式リリースの合格条件を満たしていない

## [0.1.3] - 公証済み修正preview

### Fixed

- 録音アプリの開始・終了などに伴う共有バッファ更新が速く完了すると、音声処理の再開を見逃す不具合
- 診断CSVの列数不一致により、見出しだけを保存して記録を停止していた不具合
- 診断の書込み失敗が画面に出ず、停止後に保存先も表示されなくなる問題

### Verification

- 状態遷移・CSV実書込みの回帰テスト、app/driver Debug buildとad-hoc署名検証に成功
- 既存host test、Release build、Developer ID署名済みpkg作成・展開payload署名検証に成功
- Apple公証Accepted、staple・ticket検証、Gatekeeper評価、checksum照合に成功
- 別Macで報告された無音の解消は未確認。別Mac実録音を完了するまでは通常利用向けと扱わない

## [0.1.0] - 未公開preview

### Added

- global system-audio tapと、`Soundock Virtual Device`を使用中のprocessの自動除外
- `None`または物理マイクを選択して、システム音声とマイクを仮想入力へ供給する経路
- app、HAL driver、control helper、LaunchDaemonをまとめたDeveloper ID署名用pkgの作成手順

### Known limitations

- macOS 14.2未満ではシステム音声を取得しない
- System Audio Recording権限が必要
- Developer ID署名、公証、別Macでの新規導入・更新・削除は未検証
- 長時間動作、再接続、Intel Mac、macOS 13/14/15/26の互換性は未検証
