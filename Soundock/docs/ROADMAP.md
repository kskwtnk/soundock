# ロードマップ

更新日: 2026-09-07

現在の実装と検証済み範囲は[STATUS.md](STATUS.md)を参照してください。この文書には未完了の成果だけを、
利用者への影響が大きい順に記載します。完了した項目は削除し、必要な結果だけを`STATUS.md`または
`CHANGELOG.md`へ反映します。

## 優先: per-client mix-minusの実機成立確認

process別のself除外tapとclient別の独立SPSC、protocol/bank ABI v3へ変更実装済み。
2 consumer実機試験はself除外が成立せず不合格。
[ADR-0005](adr/0005-per-client-mix-minus.md)と[実機検証手順](MIX_MINUS_VALIDATION.md)を正本とする。
0/1/2/3 consumers、同一PID複数client、権限とlifecycleの試験を通し、AにはB/Cが入りA自身が入らないことを確認する。
Debugは既存のDevチャンネルを使用し、配布版を上書きしない。全session切替中の短い無音は既知の動作。
このゲートを満たすまで音声共有の完成・実機確認済みとは扱わない。

2 consumer不合格ログから、HALはclient別ProcessInputと別secondary bufferを提供している一方、両録音の
局所波形が660 Hzであることを確認。processごとの別private aggregate/IOProcを廃止し、全tapを1 aggregate・
1 IOProcへ統合し、non-stacked/stackedの双方を実機確認した。どちらも`buffers 2 channels 4 unmapped 0`、
tap別callback/write、client別secondary bufferが成立したまま両録音が440 Hz優勢となったため、複数singleton除外
global tapを独立mix-minusとして使う方式は不成立と判定する。これ以上aggregate設定を調整せず、既存の
BlackHole＋Multi-Output＋GarageBand経路をSoundock内部で再現するloopback方式、base tap＋consumer stem方式、
per-consumer deviceを別ADRで比較する。実際に成功していたBlackHole入力PCMも比較計測し、AEC依存を推定で決めない。

## 1. 導入・更新・削除の成立確認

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

## 2. 長時間安定性とclock drift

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

## 3. 障害からの自動復帰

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

## 4. 対応環境の確定

対応を表明する環境ごとに、導入・権限・基本録音・長時間・復帰試験を行います。

候補:

- macOS 14、15、26
- Apple Silicon
- Intel Mac
- Built-in、USB、Bluetooth、AirPlayの入力

BluetoothとAirPlayはlatency、可変format、route changeが大きいため、Built-in/USBと同じ品質を
前提にしません。試験結果に基づき、対応、制限付き対応、非対応を明記します。

## 5. 音声操作と診断

実利用で必要性が確認できたものから、mute、gain、meter、limiter、fade、非RT診断を追加します。
診断を追加する場合、音声sampleや不要な個人情報を保存せず、利用者が明示的に開始したときだけ動作させます。

## 今回の対象外

- 仮想出力または物理スピーカーへのmonitor経路
- アプリ名・bundle IDによるsystem audioの取込み・除外ルール
- AudioDriverKitへの移行
- Mac App Store単独配布
- 会議アプリを置き換える独自AEC
