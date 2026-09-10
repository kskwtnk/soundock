# ロードマップ

更新日: 2026-09-10

現在の実装と検証済み範囲は[STATUS.md](STATUS.md)を参照してください。この文書には未完了の成果だけを、
利用者への影響が大きい順に記載します。完了した項目は削除し、必要な結果だけを`STATUS.md`または
`CHANGELOG.md`へ反映します。

## 0. 単一deviceのclient別配送経路確定

同じSoundock virtual inputを使うprocessへ、それぞれ異なるPCMを返せるHAL I/O段階を実機で確定します。
2026-09-10の交差routing試験では2つの録音が実質同一となり、現在のout-of-place `ProcessInput`方式は
不合格でした。tapやmixを外したDebug driver固有信号で原因を配送段階だけに限定します。

成果:

- 2 clientへ固有信号を返すdriver probe
- legacy IOProcとAUHALそれぞれでの`ReadInput`、in/out-of-place `ProcessInput`比較
- client ID、PID、I/O context、録音signatureの対応記録

合格条件:

- AUHALを含む少なくとも1つの公開HAL I/O経路で2 clientの録音signatureが安定して異なる
- PASSした経路を製品のclient別ring readに採用する
- 全経路FAILなら単一deviceでの厳密なclient別PCMを不成立として設計判断をやり直す

## 1. N-process交差routing実機確認

配送経路の合格後、active processごとの包含tapから共通sumを作り、各clientには自身のstemだけを引いた
`mic + sum(all stems) - own stem`を返します。固定されたアプリ名や2 process上限は設けません。

合格条件:

- consumer AにはBのtoneだけ、consumer BにはAのtoneだけが規定閾値で届く
- 3 process以上でも各clientへ自身以外のstemだけが届く
- 同一PIDの複数clientは同じmixを独立して受け取る
- ChatGPTと会議アプリが互いのoutputとphysical micを受け取り、自身のoutputを受け取らない
- 対象・除外アプリをSoundock UIで手動指定しない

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
