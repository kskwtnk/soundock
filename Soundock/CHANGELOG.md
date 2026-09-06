# 変更履歴

このファイルは、利用者が「更新して何が変わるか」と「更新前に知るべき制約」を確認するための記録です。
リリース時は、対応した問題、利用者に必要な操作、互換性のない変更、未解決の制約を追記します。

形式は[Keep a Changelog](https://keepachangelog.com/ja/1.1.0/)を参考にし、版は`vX.Y.Z`のGit tagと
GitHub Releaseの版に一致させます。

## [Unreleased]

- Developer ID証明書の有効化後に、署名済み・公証済みの最初のpreview pkgを作成する予定
- 長時間安定性、再接続、対応macOSとIntel Macの互換性は、まだ正式リリースの合格条件を満たしていない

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
