# Architecture Decision Records

ADRは、現在または過去の重要な技術判断について「なぜその方式を選んだか」を保存します。
現在の構成そのものは[ARCHITECTURE.md](../ARCHITECTURE.md)を正本とします。

ADRを追加するのは、device identity、対応OS、配布方式、権限、IPC ABI、realtime安全性など、
後から変更すると互換性または製品挙動へ影響する判断に限ります。通常の実装詳細や作業記録には使用しません。

## 一覧

- [ADR-0001: 仮想デバイスにAudioServerPlugInを使用する](0001-use-audioserverplugin.md)
- [ADR-0002: 制御面と音声データ面を分離する](0002-separate-control-and-audio-data.md)
- [ADR-0003: 入力専用deviceとglobal process tapを使用する](0003-input-only-global-tap.md) — 取得・除外方式は0007で置換
- [ADR-0004: Debug開発版を配布版から分離する](0004-separate-development-installation.md)
- [ADR-0005: 包含process tapによる独立stemを検証する](0005-inclusive-process-stems.md) — 配送成立の前提を訂正、0006/0007で置換
- [ADR-0006: 単一input streamのclient別PCM配送を採用しない](0006-reject-per-client-pcm-on-one-input-stream.md)
- [ADR-0007: 共通mixを1 I/O cycleに1回読み、全clientへ複製する](0007-common-mix-delivery.md) — 現行方式

## 形式

各ADRにはstatus、context、decision、consequencesを記載します。採用済みADRの結論が変わる場合は
本文を書き換えず、新しいADRを追加して`Superseded`を示します。
