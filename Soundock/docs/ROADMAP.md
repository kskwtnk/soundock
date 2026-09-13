# ロードマップ

更新日: 2026-09-13

未完了の成果だけを記載します。現行コードの要件は[REQUIREMENTS.md](REQUIREMENTS.md)、検証済みの範囲は
[STATUS.md](STATUS.md)を参照してください。共通mixの実装とMeet + GPT-Liveの基本音質修正は完了済みです。

## 今必要: v0.3.0を公開する

文書と版番号を揃えたcommitから配布物を作り、同じ配布物で導入・更新・削除と基本音声を確認します。
詳細な作業順は[RELEASING.md](RELEASING.md)を正本とします。

| 成果 | 合格条件 |
|---|---|
| sourceの確定 | app/driverのversionが0.3.0、buildが3。必要なhost test、Debug/Release build、署名・識別子・factory symbol確認が成功する。 |
| 配布物の確定 | app/driver/helperを含むDeveloper ID署名済みpkg、公証Accepted、staple・Gatekeeper・checksum検証が成功する。 |
| 別Macでの導入・更新 | 新規導入と0.2.0からの更新後に再起動し、同じ版の構成品でmic・Meet→GPT・GPT→Meetが届き、待機・発話・終了後も品質を維持する。 |
| 削除 | 添付scriptで削除後に再起動し、Soundockのapp・device・helperが残らない。 |
| 公開 | 実施結果と未検証条件をSTATUS・変更履歴に記録し、対象commitのtagと同じpkg・削除script・checksumをReleaseに掲載する。 |

この準備で再生ロジック・UIを改変しません。アプリの目的を果たせない重大な不具合が見つかった場合は、
再現条件と原因境界を特定してから別の修正範囲として扱います。

## 後回し可能: 対応アプリと利用条件を広げる

- Zoom、Safari/Chrome Meet、他の音声consumerごとに、相互配送・自己音再認識・echo・聴感を確認する。
- 3 process以上、同一PIDの複数client、0/1 processを実HALで確認する。64 client上限を無制限と表現しない。
- input PIDとoutput processの対応、同じbrowser process内の別タブが含まれる境界を確認する。
- 配布版を維持したDebug版の導入・削除を新しい配布物でも確認する。

合格条件は、対象設定で必要な音が欠落せず、自己音の再認識・持続的なfeedback・音切れがないことです。
未合格の組合せを対応済みとしません。固定アプリ名・除外UI・役割固定deviceを対処法として先取りしません。

## 後回し可能: 長時間安定性と復帰

まずBuilt-in構成で10分以上、次に8時間、必要に応じUSB機器で同じ試験を行います。
実際に配送するcanonical ringのfill・XRUN・discard・PCMの連続性・latencyを測定します。
発散が観測された経路に限り、drift補正やASRCを検討します。未読ringのoverrunや短いtimer計測だけで導入しません。

sleep/wake、micの抜き差し・rate変更、app/helper/coreaudiod再起動、権限取消・再許可については、
blockせず停止・復帰し、古い音声を再生しないことを確認します。Mac再起動なしで復帰した実績がない条件を
自動復帰済みと扱いません。

## 後回し可能: OS・機器と音声操作

macOS 14.2以降の各OS版、Intel Mac、USB/Bluetooth/AirPlayの入力・出力条件は、導入から長時間・復帰まで
結果に応じて対応範囲を決めます。現行deployment targetだけを根拠に動作保証しません。

mute・gain・meter・limiter等は実利用上の必要性が確認された場合に検討します。診断を拡張する場合も、
明示起動・PCM非保存・realtime callback内のallocation/lock/file I/O禁止を維持します。

## 今回の対象外

- 厳密なclient別mix-minusの再導入、仮想出力、物理スピーカーへのmonitor
- 対象・除外アプリの設定、役割固定の複数仮想デバイス、追加課金のRealtime API統合
- 独自AEC、AudioDriverKitへの移行、Mac App Store単独配布

方式の再検討には[再発防止記録](ROUTING_LESSONS.md)と[ADR-0007](adr/0007-common-mix-delivery.md)を先に参照します。
