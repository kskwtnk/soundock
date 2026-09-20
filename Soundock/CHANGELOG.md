# 変更履歴

## [0.3.0] - 未公開

ビデオ会議アプリとGPT-Liveの間で、会議相手・物理マイク・GPTの音声を共有する共通mix方式へ変更しました。
この機能で利用目的を満たし、プロトタイプとして完成しています。

- Soundock入力を実使用中のprocessの再生音を取得し、選択したマイクと混ぜて全利用アプリへ同じ音声を渡す。
- 共通音声を1 I/O cycleに1回読み、各clientへ複製することで、同時利用時の持続的な歪み・音切れを修正。
- 共有メモリ参照の競合、入力clientの実使用判定、終了processの残留登録を修正。
- 配布版と共存できるDebug開発版、導入内容の確認script、明示起動する音質診断を追加。
- pkg更新時に古い構成品が残る問題を修正。protocol v3への更新にはapp・driver・helper一式の導入と再起動が必要。
- 不要な計画・重複文書と旧方式の実験を削除。共通mixの検証用fixtureを実態に合う名称へ変更。

Zoomアプリ、Meet（Firefox・Chrome）とGPT-Liveでの利用をユーザーが確認済みです。
共有音声には自己音も含まれ、echoの抑制は各アプリの処理に依存します。
現在の機能・利用上の制約・pkgの配布状態は[STATUS](docs/STATUS.md)にあります。

## [0.2.0] - 最初の公開リリース

- driverの初回接続失敗後の再接続と、共有メモリ更新後に音声処理が再開しない問題を修正。
- helperのapp/driver処理を直列化し、再接続時は古い音声を破棄して新しい共有メモリを配布。
- app/driverの接続先をsystem helperへ固定。
- 開発用の診断画面・CSV記録を削除。
- Developer ID署名・公証・staple済みpkgを公開。別Macへの上書き導入・再起動後のQuickTime録音と音声復帰を確認。

この版はMac全体の再生音を取得し、Soundock入力を使用中のprocessを除外する方式です。

## [0.1.4] - driver接続修正preview

- driverの再接続、helperの処理順、世代切替を修正。
- 接続先をsystem helperへ固定し、診断画面とCSVにdriverの共有メモリ受領世代を追加。

## [0.1.3] - 公証済み修正preview

- 共有メモリ更新後の音声再開、診断CSVの列数不一致、書込み失敗と保存先の表示を修正。
- Developer ID署名・公証・staple済みpkgを作成。

## [0.1.0] - 未公開preview

- global system-audio tap、入力使用processの自動除外、物理マイクとのmixを実装。
- app・HAL driver・control helper・LaunchDaemonをまとめるpkg作成手順を追加。
