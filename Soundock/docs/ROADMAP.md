# ロードマップ

更新日: 2026-09-11

現在の実装と検証済み範囲は[STATUS.md](STATUS.md)を参照してください。この文書には未完了の成果だけを、
利用者への影響が大きい順に記載します。完了した項目は削除し、必要な結果だけを`STATUS.md`または
`CHANGELOG.md`へ反映します。

## 0. 音声歪みの原因分離と品質改善

MeetとChatGPT Liveの双方向経路は成立しましたが、GPT-Live待機中から会議用途で許容できない強い歪みが再現しました。
内部統計と別runのMeet録画から、最初に壊れる段階をApp→Driver ringの後、virtual input最終PCMの512-frame境界と
特定しました。修正後の実機品質確認を残しています。

成果:

- systemのみ、micのみ、system + micを分けた再現fixture
- 各段階のpeak、clipped sample、無音gap、sample discontinuity、ring fillとunderrun/overrunの記録
- process tap、physical mic、virtual device間のclock差の測定
- 特定した原因に限定したgain、buffering、drift補正またはASRC

sourceで完了:

- 複数HAL callbackがroute参照countのone-shot CASで競合し、一部の最終PCM blockがsilenceになる原因を再現
- 64 concurrent client fixtureを修正前62/64 callback参照、修正後64/64最終PCM readへ改善
- route lifetime gateだけをlock-free参照countへ変更し、gain、buffer容量、limiter、AECは未変更
- 音声を保存せず各段階を1秒間隔で比較するDebug診断fixtureを追加
- 修正後の最終virtual inputで全状態のclip、NaN/Inf、silent frame、timestamp gapが0であることを実機確認
- tap、mic、common mix、ring、最終PCMの同一時間軸timelineを実機取得
- GPT-Liveの開始・発話・停止ではclient、PID、generationが変わらないことを確認
- ChatGPTを開始時まで終了し、1→2→3→2 clientの状態遷移とclient別ring統計を実機取得
- 稼働ringのunderrun/overrunとfill発散がないことを確認
- GPT-Live待機開始で劣化し、発話終了で回復する聴感結果を取得
- 別runのMeet録画でGPT-Live稼働中だけ512-frame周期の固定位置に不連続が生じることを定量確認
- HALのclient切替時に独立ringの異なるread indexを継ぐblock重複をhost testで再現
- callbackごとのcanonical readではMeet音声がGPT-Liveへ届かない回帰を実機確認
- PCM配送を1 cycle 1 read + 全clientへの事前確保block copyへ修正し、gain、buffer容量、limiter、AECを変更せず
  host testとDebug/Release buildに合格

実機で未完了:

- per-cycle common block修正後のMeet + GPT-Live双方向配送、明瞭度、crackle、音切れ、発話終了後の復帰判定
- process tap、physical mic、virtual deviceの実効clock rateとring fillが発散しないことの確認

最初の検証順序:

1. Meetだけを起動し、physical micとbrowser再生音が正常な基準録音を取る
2. ChatGPTを起動するがLiveを開始せず、route/client変更時点の録音とring統計を取る
3. GPT-Liveを開始して待機させ、input開始時点の録音とring統計を取る
4. GPT-Liveに発話させ、output開始の前後を同じ録音内で比較する
5. 最初に劣化した段階で、tap直後、mic mix直後、App→Driver ring、virtual inputを比較する

合格条件:

- どの段階で歪みが発生するかを同じ音源の定量比較で説明できる
- Meet + ChatGPT Liveで発話が明瞭で、持続的なcrackle、clip、音切れがない
- callbackのallocation、lock、同期IPC禁止を維持する
- 音質改善とecho cancellationの効果を混同しない

## 1. N-process共通mixとecho cancellationの成立確認

単一input streamのclient別PCM配送は、legacy IOProcとAUHALを使った6経路の実機probeですべて不成立でした。
次はactive processごとの包含tapから共通sumを作り、1つのvirtual inputへ
`physical mic + sum(all active consumer outputs)`を返します。固定されたアプリ名、process数上限、対象・除外UIは
設けません。各consumer自身の再生成分は、そのconsumerのecho cancellationによる除去を評価します。

実装・確認済み:

- 全active consumerを含む1本のtapを使うN-process共通mixer
- 同一の共通PCMをclient別SPSC ringへfan-outする配送
- consumer開始・終了、tap失敗、権限変更時の安全なroute再構成
- 2 process fixtureで両clientへ両toneが届く実HAL試験
- Meet + ChatGPT Liveへphysical micと相手側再生音を双方向に渡す実機試験

未完了:

- 3 process以上と同一PID複数clientの実HAL試験
- 対応対象ごとのecho cancellationとfeedback品質判定

合格条件:

- 3 process以上でも、全consumerのoutputとphysical micが共通inputへ欠落なく届く
- ChatGPTと会議アプリが相手のoutputとphysical micを受け取る
- 各consumerが自分のoutputを再認識せず、持続的なfeedbackを発生させない
- 対象・除外アプリをSoundock UIで手動指定しない
- 合格しないconsumerを対応済みと扱わず、Soundock単独の厳密なmix-minusとも表現しない

## 2. 導入・更新・削除の成立確認

配布物が新しいMacで安全に導入・更新・削除できることを確定します。

成果:

- clean machineへの新規インストール
- `0.2.0`以降の上書き更新
- uninstall scriptによるapp、driver、helper、LaunchDaemonの削除
- 配布版を維持したままのDebug開発版導入・削除の実機確認
- 各操作後の再起動、driver表示、権限要求、基本録音の確認
- 失敗時の復旧手順と、利用者向けREADMEへの反映

合格条件:

- 公証済みpkgをFinderから導入でき、再起動後に`Soundock Virtual Device`を選択できる
- 更新後に古いhelper、driver、共有ringを使用しない
- 開発版の導入・削除後も配布版app、driver、権限、基本録音が維持される
- 削除と再起動後にSoundockのapp、音声device、helperが残らない
- 手順にない`sudo`、coreaudiod停止、SIP無効化を要求しない

## 3. 長時間安定性とclock drift

短時間の実録音だけでなく、独立したsystem tap、物理mic、virtual device clockの差を評価します。

成果:

- Built-in構成で10分以上、その後8時間のsoak test
- ring fill、XRUN、discard、実効sample rate、音切れの観測
- USB audio interfaceを使った同等試験
- 発散が観測された経路だけにdrift補正またはASRCを導入

合格条件:

- warm-up後にring fillが一方向へ発散せず、XRUN、停止、crash、明白な周期noiseがない
- 補正を追加する場合もrealtime callbackのallocation、lock、同期IPC禁止を維持する
- 観測していない環境を「補正不要」または「対応済み」と扱わない

## 4. 障害からの自動復帰

日常利用中に起きる構成変更から、古い音声を流さず復帰できるようにします。

対象:

- sleep/wake
- micの抜き差し、default変更、sample rateまたはstream構成変更
- app crashと再起動
- helper、driver、coreaudiodの再起動
- System Audio RecordingまたはMicrophone権限の取消・再許可

合格条件:

- coreaudiodや会議アプリをblockしない
- 切断中は無音になり、復帰時は新generationの空ringを使う
- 利用者がMacを再起動しないと復帰できない状態を、対応済みとして残さない

## 5. 対応環境の確定

対応を表明する環境ごとに、導入・権限・基本録音・長時間・復帰試験を行います。

候補:

- macOS 14、15、26
- Apple Silicon
- Intel Mac
- Built-in、USB、Bluetooth、AirPlayの入力

BluetoothとAirPlayはlatency、可変format、route changeが大きいため、Built-in/USBと同じ品質を
前提にしません。試験結果に基づき、対応、制限付き対応、非対応を明記します。

## 6. 音声操作と診断

実利用で必要性が確認できたものから、mute、gain、meter、limiter、fade、非RT診断を追加します。
診断を追加する場合、音声sampleや不要な個人情報を保存せず、利用者が明示的に開始したときだけ動作させます。

## 今回の対象外

- 仮想出力または物理スピーカーへのmonitor経路
- アプリ名・bundle IDによるsystem audioの取込み・除外ルール
- AudioDriverKitへの移行
- Mac App Store単独配布
- 会議アプリを置き換える独自AEC
