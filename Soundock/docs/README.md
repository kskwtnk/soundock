# Soundock ドキュメント

文書は、現在の事実と過去の経緯を混ぜないように次の役割へ分けます。

## 読者別の入口

| 読みたい内容 | 正本 |
|---|---|
| インストール、更新、アンインストール、基本的な使い方 | [リポジトリREADME](../../README.md) |
| ソース構成、ローカルbuild、開発用導入 | [開発ガイド](../README.md) |
| 現在実装されている機能、検証済み範囲、既知制約 | [STATUS.md](STATUS.md) |
| 現在のコンポーネント構成、データ経路、安全上の不変条件 | [ARCHITECTURE.md](ARCHITECTURE.md) |
| これから実装・検証する成果と優先順 | [ROADMAP.md](ROADMAP.md) |
| 包含process tapの実機手順と定量合否 | [PROCESS_STEM_VALIDATION.md](PROCESS_STEM_VALIDATION.md) |
| 単一deviceのclient別配送実機手順 | [CLIENT_DELIVERY_VALIDATION.md](CLIENT_DELIVERY_VALIDATION.md) |
| 開発版のclient別交差routing実機手順 | [CROSS_ROUTE_VALIDATION.md](CROSS_ROUTE_VALIDATION.md) |
| 重要な技術選択、その背景、代替案 | [ADR](adr/README.md) |
| maintainer向けの署名、pkg作成、公証、公開 | [RELEASING.md](RELEASING.md) |
| リリースごとの利用者影響 | [CHANGELOG.md](../CHANGELOG.md) |

## 更新ルール

- `STATUS.md`は現在形だけで書き、リリース済み変更の利用者影響は`CHANGELOG.md`へ移す。
- `ARCHITECTURE.md`は現在の実装を説明する。採用理由や却下案はADRへ置き、将来案は`ROADMAP.md`へ置く。
- `ROADMAP.md`は未完了の成果だけを扱う。完了した項目は削除し、必要な結果を`STATUS.md`へ反映する。
- ADRは一度採用した判断を上書きしない。判断が変わる場合は新しいADRで旧ADRを置き換える。
- リリース時は`CHANGELOG.md`、`STATUS.md`、必要なら利用者向けREADMEを同時に更新する。

完了済みの計画書、検証メモ、実装過程はworking treeへ残しません。必要な場合はGit履歴から確認します。
今後の計画はPhase番号ではなく、利用者または運用上の成果で表します。
