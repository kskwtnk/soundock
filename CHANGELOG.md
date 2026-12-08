# 変更履歴

## [0.5.0](https://github.com/kskwtnk/soundock/releases/tag/v0.5.0)

- メニューから仮想マイクを追加・削除でき、会議アプリとChatGPTに異なる入力を割り当てられるように変更
- 入力ごとに、その入力を使うアプリ自身の再生音を除外し、同じ入力を使う全アプリに同じ音声を配送
- appとdriverにMITライセンス全文を同梱

更新する場合は`Soundock-0.5.0.pkg`でapp・driver・helperを一緒に導入し、Macを再起動してください。
appとdriverの表示は`0.5.0 (6)`です。

## [0.4.1](https://github.com/kskwtnk/soundock/releases/tag/v0.4.1)

- 24 kHzなどの物理マイク入力を本来のサンプルレートで取得し、Soundock内部で48 kHzへ変換するように変更
- 入力切り替えや初期化失敗時に音声経路の再設定を繰り返す処理を抑制
- 音声経路の設定処理をUIから分離
- 状態が変わっていない場合のメニュー更新を停止

更新時はpkgでapp・driver・helper一式を導入し、Macを再起動してください。
appとdriverの表示は`0.4.1 (5)`です。
物理マイクのサンプルレートは変更しません。
通常の音声出力は48 kHzが必要です。

## [0.4.0](https://github.com/kskwtnk/soundock/releases/tag/v0.4.0)

- 再生音の取り込み方に「すべてのシステム音」を追加し、初期設定に変更
- 従来の「Soundockを入力にしているものだけ」も設定から選択可能

ユーザーが公証済み配布pkgを導入・再起動し、appとdriverの`0.4.0 (4)`表示とMeet・GPT-Liveの音声到達を確認しています。設定変更後の一時的な無音も観測されましたが、その後は再現せず原因は未確定です。

## [0.3.0](https://github.com/kskwtnk/soundock/releases/tag/v0.3.0)

ビデオ会議アプリとGPT-Liveの間で、会議相手・物理マイク・GPTの音声を共有する共通mix方式へ変更しました。

- Soundock入力を実使用中のprocessの再生音を取得し、選択したマイクと混ぜて全利用アプリへ同じ音声を渡す
- 共通音声を1 I/O cycleに1回読み、各clientへ複製することで、同時利用時の持続的な歪み・音切れを修正
- 共有メモリ参照の競合、入力clientの実使用判定、終了processの残留登録を修正
- 配布版と共存できるDebug開発版、導入内容の確認script、明示起動する音質診断を追加
- pkg更新時に古い構成品が残る問題を修正
  - protocol v3への更新にはapp・driver・helper一式の導入と再起動が必要

Zoomアプリ、Meet（Firefox・Chrome）とGPT-Liveでの利用を確認済みです。
共有音声には自己音も含まれ、echoの抑制は各アプリの処理に依存します。
現在の機能・利用上の制約・pkgの配布状態は[STATUS](Docs/STATUS.md)にあります。

## [0.2.0]

- driverの初回接続失敗後の再接続と、共有メモリ更新後に音声処理が再開しない問題を修正
- helperのapp/driver処理を直列化し、再接続時は古い音声を破棄して新しい共有メモリを配布
- app/driverの接続先をsystem helperへ固定
- 開発用の診断画面・CSV記録を削除
- Developer ID署名・公証・staple済みpkgを公開。別Macへの上書き導入・再起動後のQuickTime録音と音声復帰を確認

この版はMac全体の再生音を取得し、Soundock入力を使用中のprocessを除外する方式です。

## [0.1.4]

- driverの再接続、helperの処理順、世代切替を修正
- 接続先をsystem helperへ固定し、診断画面とCSVにdriverの共有メモリ受領世代を追加

## [0.1.3]

- 共有メモリ更新後の音声再開、診断CSVの列数不一致、書込み失敗と保存先の表示を修正
- Developer ID署名・公証・staple済みpkgを作成

## [0.1.2](https://github.com/kskwtnk/soundock/releases/tag/v0.1.2) - 診断用Preview

`v0.1.1`で確認したQuickTimeへのマイク音・システム音声が届かない事象を、音声sampleを保存せずに入力経路の数値から切り分ける診断用previewです。

- control service接続状態、マイクAUHAL callbackとsystem tap callbackの回数・framesを表示
- App→Driver ringのgeneration、write/read位置、fillとtap ringのfill・overrunを表示
- CSV診断の開始・停止を追加
- `Soundock-0.1.2.pkg`、SHA-256 checksum、削除スクリプトを添付
- `v0.1.1`の上へ導入して再起動し、QuickTimeで`Soundock Virtual Device`を録音して診断値を確認

この版は無音問題を解決したものではなく、別Macでの診断値から原因を確定するためのpreviewです。

## [0.1.1](https://github.com/kskwtnk/soundock/releases/tag/v0.1.1) - Preview

`v0.1.0`で物理マイクの権限を要求できなかった問題を修正しました。

- Soundock.appの署名に物理マイク入力用の`com.apple.security.device.audio-input` entitlementを追加
- `Soundock-0.1.1.pkg`、SHA-256 checksum、削除スクリプトを添付
- `v0.1.0`へ上書き導入後にMacを再起動し、物理マイクを選択してマイク許可を確認

別Macでの物理マイク許可・実音声入力、clean machineでの新規導入・更新・削除、長時間安定性、Intel Macおよび複数macOSでの互換性は未確認です。

## [0.1.0]

- global system-audio tap、入力使用processの自動除外、物理マイクとのmixを実装
- app・HAL driver・control helper・LaunchDaemonをまとめるpkg作成手順を追加
