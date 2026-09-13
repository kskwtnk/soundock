# 変更履歴

このファイルは、利用者が「更新して何が変わるか」と「更新前に知るべき制約」を確認するための記録です。
リリース時は、対応した問題、利用者に必要な操作、互換性のない変更、未解決の制約を追記します。

形式は[Keep a Changelog](https://keepachangelog.com/ja/1.1.0/)を参考にし、版は`vX.Y.Z`のGit tagと
GitHub Releaseの版に一致させます。

## [0.3.0] - 公開準備中

Meetの会議相手と自分のマイクの声をGPT-Liveへ、GPT-Liveの返答を会議へ渡す共通mix方式へ変更しました。
Soundockでマイクを選び、利用アプリが同じ仮想入力を使う操作で利用できます。

### Changed

- 取得対象を「Mac全体から入力使用processを除外」から「Soundock入力を実使用中のprocessの再生音を包含」へ変更
- 全利用アプリへ同じ音声を配送。受信先自身の再生音も含み、echoの抑制は各アプリの処理に依存
- 2 process固定の交差routingを採用せず、active processをまとめた1本のtapを使用（実装上最大64 client）
- control protocolと共有route bankをv3へ変更。app・driver・helper一式をpkgで更新し、Macの再起動が必要

### Fixed

- Meet + GPT-Live同時使用で音声が持続的に歪む問題。共通入力を1 I/O cycleに1回読み、同じblockを各clientへ渡す
- driverの同時callbackが共有mappingの参照取得で競合し、一部を無音化する問題
- 入力clientの実使用と待機中の登録を区別し、終了processの残留登録を掃除
- pkg更新時に既存app/driverのbundle version判定でpayloadがskipされ、異なる世代が混在し得る問題

### Added

- 配布版を残したまま導入・削除できる、別app・driver・virtual device・control service識別子のDebug開発版
- 配布版と開発版の構成を確認する`verify-installed.sh`
- Debug限定のclient配送probeと、明示起動時に音声sampleを保存せず段階別統計を記録する診断

### Verification

- macOS 26.6.2・Apple Siliconの開発版で、2 processの共通mix fixtureと、2台のMacを使ったMeet（Firefox）+ GPT-Liveの双方向到達を確認
- PR #20最終改訂後、Live待機・発話・終了とChatGPT停止後を通して、持続的なガビガビ音・crackle・音切れが再現しないことを確認
- 共通blockの複製・連続性、同時callback、generation/revoke等のhost test、Debug/Release buildを確認
- 09-13の公開準備で0.3.0 (3)のDebug/Release app・driver build、既存host test、ローカルad-hoc署名・識別子・factory・文書リンクを再確認
- 09-14に0.3.0 (3)のDeveloper ID署名済みpkgを作成。全host test、Release build、pkgと展開payloadの署名・構成品・作成時checksumを確認
- Apple公証Accepted、staple・ticket検証、Gatekeeperの`Notarized Developer ID`評価、最終checksum照合に成功
- 配布版を維持したDebug版導入・録音・削除は過去の実績あり。0.3.0の公証済みpkgによる導入・更新・削除と音声確認は公開前の残作業

### Known limitations

- Soundock入力を使わない別processの再生音は取り込まない。旧版の全システム音録音とは用途が変わる
- 同じbrowser音声process内の別タブは分離しない。入力と再生が別helperのアプリでの取得は保証しない
- Soundock独自のAECや厳密なmix-minusはない。Zoom、Safari/Chrome Meet、その他の組合せのecho・音質は未検証
- 今回の配布pkgはApple Silicon向け（helperがarm64のみ）。Intel Macでは利用できない
- 3 process以上、長時間・復帰、他のOS・音声機器は未検証
- 現行の音声経路はmacOS 14.2以降が必要。より古いOSでのmic専用動作は保証しない

### Documentation

- README、要件、構成、実装状況、公開手順を現行コードへ統一
- mix-minus採用時の誤認、独立取得とHAL配送の違い、共通mixへ至った証拠と再発防止を常設記録へ整理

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
