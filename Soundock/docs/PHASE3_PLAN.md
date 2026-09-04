# Phase 3 実装計画

更新日: 2026-09-02

> 注記（2026-09-04）: 本文書の3.6に記載した会議アプリ除外tap試作は仕様変更により廃止しました。
> 現行仕様はPhase 4計画に従い、選択bundle IDのinclusive process tapを使用します。
> また、本文書のsystem output・物理出力経路は仕様変更前の履歴であり、現行driverはinput streamだけを公開します。

## 目的

選択した物理マイクを取得し、共有対象のシステム音声と48 kHz / 2 ch / interleaved Float32で
ミックスして、`Soundock Virtual Device`の入力ストリームから会議アプリへ供給します。

```text
物理マイク -> AUHAL capture --+
                              +-> normalize / mix -> App→Driver ring -> ReadInput -> Zoom / Meet
system output -> Driver→App ring+
```

Phase 3完了時点は機能MVPです。独立クロック間の長時間ドリフト補正、汎用SRC、AEC、
feedback検知、製品品質の再接続処理はPhase 4で扱います。

## 着手ゲート

Phase 3の音声実装は、次のPhase 2合格証跡が揃ってから開始します。

- Driverの`WriteMix`がDriver→App共有リングへ接続されている
- Mach/XPC制御チャネルでmappingとgenerationを安全に交換できる
- AppのAUHAL render callbackが選択物理出力へ48 kHz stereoを再生できる
- app停止・再起動、物理出力切断、ring underrun/overrun時にcoreaudiodを停止させない
- 左右識別音源の10分連続再生、64/128/256/512/1024 frameのホストテスト、
  実機の通常callbackでの安定再生、Phase 1回帰に合格している
- 検証環境、buffer size、XRUN、ring fill、未検証条件が`IMPLEMENTATION_STATUS.md`に記録されている

Phase 2はMacBook Air Speakers、3.5 mm EarPods、Studio Display Speakersで主要経路を実機確認し、
このゲートを通過しました。64/128/256/512/1024 frameはホストテスト済みで、実機で各callback sizeを
強制する試験は後続の互換性試験です。実績と未検証条件は[実装状況](IMPLEMENTATION_STATUS.md)、
Phase 2の固定仕様は[Phase 2実装計画](PHASE2_PLAN.md)を参照してください。

## 固定するデータ経路と責務

### Driver

- `WriteMix`はsystem outputをDriver→App ringへ書く
- `ReadInput`はApp→Driver ringからmixed audioを読み、不足分を必ず無音で埋める
- callbackでは固定時間のcopy、zero-fill、lock-free atomic操作だけを行う
- app未接続、ABI/generation不一致、破損indexでは無音またはdropとして継続する
- mappingの交換・破棄とgeneration更新はrealtime外で行い、callback停止確認前にunmapしない

### Router Engine

- 保存UIDから物理`AudioDeviceID`を毎回解決し、仮想・Aggregate deviceを拒否する
- AUHAL input callbackで物理マイクを取得する
- monoはL/Rへ複製し、stereoはL/Rを維持する。2ch超はMVPの対応外として開始しない
- Driver→App ringのsystem audioとmicを事前確保buffer上でミックスする
- mixed audioをApp→Driver ringへ書き、overrun時はdrop-newestでcallbackを止めない
- callback停止、参照解除、mapping破棄の順序を固定する

### GUI / 状態管理

- microphone permissionの未決定、許可、拒否、取消を表示する
- Driver、mic、physical output、virtual input供給の状態とXRUN snapshotを非realtime側で表示する
- 権限拒否・取消、入力切断、engine停止時はvirtual inputを安全に無音化する
- system/micの有効・無効を切り替えられるようにする。mic monitoringは既定OFFのままとする

## 実装単位

### 3.1 Phase 2ゲートの固定

- Phase 2の実機結果、測定値、未検証条件が記録済みであることを確認する
- 共有ring ABIは方向ごとに独立したmappingで再利用し、ABI version、header layout、index所有権を変更しない
- generation変更は新しいmappingを空で初期化してから公開し、旧generationの音声を再利用しない
- mapping停止順序は、新規callbackを閉じ、active callbackをdrainし、公開参照を外してからunmapとする
- 64/128/256/512/1024 frameはホストテスト、実機は通常callbackでの安定再生を着手条件とする

### 3.2 App→Driver共有リング

- 既存ABIを方向ごとに独立したSPSC mappingとして再利用する
- Appをproducer、Driverをconsumerとし、Driver→App ringとはindexとXRUN counterを共有しない
- connection handshakeで両方向のhandle、mapped size、generationを一貫して交換する
- 再接続時は両ringを新generationで空にし、旧音声を再生しない
- `ReadInput`は短いreadのtail、未接続、検証失敗をzero-fillする

### 3.3 物理マイクAUHAL capture

- `NSMicrophoneUsageDescription`を維持し、engine開始前に非realtime側で権限を確認・要求する
- 選択UIDを`AudioDeviceID`へ解決し、48 kHzで利用できるmono/stereo inputだけをMVP対象とする
- AUHALとcallback bufferは非realtime側で構築・事前確保する
- callbackはmono→stereo展開またはstereo copyだけを行い、非対応formatはengineを開始しない
- permission取消とdevice切断を検知したらcaptureを停止し、virtual inputを無音へ遷移させる

### 3.4 ミキサー

- micとsystemをinterleaved Float32 stereoへ正規化する
- 既定gainはsystem `0.5`、mic `0.5`とし、各sourceの有効・無効をatomic stateで読む
- 非有限値を`0`へ置換し、加算結果を`[-1, 1]`へclampしてNaN、Inf、異常増幅をDriverへ渡さない
- system不足時はmicだけ、mic不足時はsystemだけ、両方不足時は無音を生成する
- Phase 3では固定gainとhard clampに限定し、滑らかなfade、limiter、meterはPhase 4へ送る

### 3.5 EngineとGUIの状態遷移

- selected input/output、permission、Driver connectionの変更を単一の非realtime coordinatorで直列化する
- `stopped`、`waitingForPermission`、`connecting`、`running`、`unsupportedFormat`、`disconnected`、`failed`
  を区別する
- UI更新はatomic snapshotをtimerで読み、callbackからSwiftUI、`os_log`、UserDefaultsへ触れない
- micのみ、systemのみ、両方、muteの切替を提供する

### 3.6 会議アプリtapの旧試作（廃止）

- macOS 14.2以降だけで`AudioHardwareCreateProcessTap`を使う実験経路を分離する
- `NSAudioCaptureUsageDescription`とSystem Audio Recording権限の許可、拒否、取消を確認する
- Zoom/Meet等の会議プロセスを除外する方式と、共有対象プロセスを明示選択する方式を比較する
- 対応OS、プロセス識別の信頼性、aggregate device、遅延、権限UXを測定して採否を`DESIGN.md`へ記録する
- tapをPhase 3の主経路や仮想デバイスの代替にはしない

試作は、選択した実行中アプリのbundle familyをHAL process objectへ解決し、Soundock自身とともに
プロセス除外型のstereo global tapから除外する方式を採用しました。tapはprivate aggregate deviceへ接続し、主経路とは
別のApp内SPSC ringからmixerへ供給します。会議アプリ本体の終了・再起動は非realtime側で再構成します。
別bundle IDのhelperが開始後に増える場合の追従、遅延測定、長時間driftは試作後の既知制約です。

### 3.7 テストと実機検証

- mixerのmono展開、source組み合わせ、clamp、NaN/Inf、可変frame数をホストテストする
- App→Driver ringのwrap、short read、generation変更、接続断、並行stressをテストする
- Driver callbackの未接続・underrun時zero-fillとrealtime規約をレビューする
- Zoom/Meet相当の入力meterでmicとsystem toneを確認する
- ヘッドホン構成で3分の双方向試験を行い、再帰ループ、停止、明白な周期ノイズがないことを確認する
- 3分をPhase 3の機能・短時間安定性gateとし、10分以上のsoakとclock drift評価はPhase 4で行う
- microphone権限の許可、拒否、後から取消、再許可を確認する

主経路の再現手順と合否基準は[Phase 3実機検証手順](PHASE3_VALIDATION.md)を正本とします。
System Audio Recording権限は3.6の会議アプリ除外tapを試作した後に確認し、物理マイク主経路の
実機検証には要求しません。

## 合格条件

1. virtual inputの入力meterで物理micと左右識別system toneの両方を確認できる
2. micのみ、systemのみ、両方、muteの4組み合わせが期待どおりになる
3. app未起動、権限拒否・取消、入力切断、ABI/generation不一致でvirtual inputが無音になる
4. mono micが左右へ同値展開され、NaN、Inf、`[-1, 1]`外のsampleがDriverへ渡らない
5. ホストテストで64/128/256/512/1024 frameに境界外アクセスや停止がなく、実機の通常callbackで
   安定して供給でき、callback内allocation・lock・同期IPCがない
6. app停止・再起動後に旧generationの音声を再生せず、安全に供給を再開できる
7. ヘッドホン構成の3分双方向試験でcoreaudiodの停止、再帰ループ、明白な周期ノイズがない
8. macOS 14.2+の会議アプリ除外tapについて採否、権限、対応OS、既知制約が文書化されている
9. Phase 2の物理出力転送とPhase 1の公開・列挙・保存・インストール補助が退行していない

## Phase 3では扱わないもの

- 独立クロック間の非同期SRCと長時間ドリフト補正
- 任意sample rate、Bluetooth/AirPlay、2ch超micの製品対応
- meter、滑らかなvolume/mute/fade、limiter
- mic monitoring、VoiceProcessingIO/AEC、feedback detector
- hot-plug、sleep/wake、default route変更の製品品質までの自動回復
- Developer ID署名、pkg、notarization、互換性試験

これらはPhase 4またはRelease readinessで扱います。ただし切断・権限失効時に無音化し、
coreaudiodを巻き込まない最低限の安全遷移はPhase 3の必須範囲です。

## Phase 4へ進む判断

上記合格条件を満たし、固定48 kHz構成で双方向経路が機能することを実機確認した時点でPhase 3を閉じます。
その後、ring fillとhost/sample timeの計測結果を使ってASRC、drift制御、長時間安定性へ進みます。
