# 実装状況

## Phase 1 — 完了

- SwiftUIアプリとAudioServerPlugInを別ターゲットとして同一Xcodeプロジェクトに収録
- Core Audio HALから入力・出力デバイスを列挙
- GUIで物理入力・出力を選択し、UIDをUserDefaultsへ保存
- `com.kskwtnk.soundock.device`の有無によるドライバ状態表示
- `Soundock Virtual Device`を2入力・2出力、48 kHz、interleaved Float32 PCMとして公開するコード
- ドライバのタイムスタンプ、開始・停止、標準プロパティ、無音入力、出力破棄
- 管理者操作を自動実行しないインストール・アンインストール補助

検証環境はXcode 26.1.1、macOS 26.1 SDK、Apple Siliconです。両ターゲットのDebugビルド、
ad-hoc署名、HALへのインストール、Audio MIDI設定とサウンド設定への表示、GUI検出、
選択保存、アンインストール後の消失を確認しました。

## Phase 2前整理 — 完了

- bundle IDとUIDを`com.kskwtnk.soundock`名前空間へ統一
- CFPlugIn Factory UUIDをSoundock固有値へ変更（AudioServerPlugIn type UUIDはApple定義値を維持）
- サンプル由来のData Source controlsをHALのOwnedObjects/ControlListから除外
- GUIの通常PickerからVirtual/Aggregate transportを除外
- 物理候補が0件の場合の空状態を追加
- ローカルビルド後のbundle ad-hoc署名と厳格検証を自動化
- インストール前の署名検証を追加

新ビルドの再インストール後、Sound設定に余分な`Data Source Item`が出ないこと、GUI Pickerに
BlackHole等のVirtual deviceやAggregate deviceが出ないこと、driver検出、物理入出力選択を実機確認しました。

## 引き続き未検証

- Intel Mac、macOS 13/14/15/26それぞれでの実機互換性
- Developer ID署名、`.pkg`化、notarization、Gatekeeper評価

インストール操作は引き続き自動化せず、ユーザーが明示的に実行します。

## Phase 2 — 実音声経路を実装、実機検証待ち

- Driver→App共有リングバッファの固定幅C ABIと純C SPSC操作を実装
- producer/consumer indexを128 byte境界で分離し、C11 atomicのrelease/acquireで公開
- overflow時のdrop-newest、underrun frame数、ABI/generation不一致の安全な拒否を実装
- ABI size/offset/alignment、64/128/256/512/1024 frame、payload/index wrap、full/empty、oversize、
  ABI/generation不一致、pthread producer/consumer stressをホストテスト済み
- system LaunchDaemonが所有する`com.kskwtnk.soundock.driver-control` Mach serviceを追加
- XPC shared-memory objectでDriver→App ring mapping、size、generationだけを交換する制御面を実装
- Driverの`WriteMix`を共有ring producerへ接続し、未接続・overflow時は非blockingでdrop
- mapping revoke時に新規callbackを閉じ、active callbackをdrainしてからunmapするatomic gateを実装
- App側に共有ring consumerと、選択した48 kHz stereo物理出力へ再生するAUHAL output engineを実装
- GUIへcontrol connection、ring fill、underrun/overrun、物理出力状態を追加
- helper、app、driverのローカルad-hoc署名、両Xcode targetのDebug build、plist/shell構文を検証済み
- 一時user LaunchAgentを使うcontrol integration testで、launchd起動、code-signing identifier認証、
  XPC handshake、`xpc_shmem` mapping、ABI/generation検証、終了後のservice解除を確認済み
- system LaunchDaemonと新driverの実機インストール後、GUIの`Driver detected`とcontrol `Connected`を確認済み
- 48 kHz stereo test toneとYouTube Musicが選択物理出力から再生され、聴感上の速度異常、停止、
  crashがないことを確認。観測ring fillは約3000〜10000 / 16384 frames、overrunは0
- app/経路の切断・再接続で、意図しない音切れやapp crashがないことを確認。新generationへの切替は未計測

このコード検証はXcode 26.1.1、macOS 26.6.2、Apple Siliconで実施しました。ASanは同環境で
runtime初期化がmain到達前に停止するため再実行できず、PR #2時点のASan/UBSan結果に今回のendpoint変更を
含むとは扱いません。通常host stressとcallback revoke並行testは成功しています。

次は実機で未検証です。

- 初回実機起動でcontrol接続は確認したが、AUHAL output enableのscope指定が逆で
  `kAudioUnitErr_InvalidElement (-10877)`になった。scopeを`Output/element 0`へ修正後、実音声再生を確認済み
- AUHALはproducer停止中もrenderを続けるため、空ring readがidle silenceをunderrunへ数百万frame加算していた。
  完全な空ringはidleとして除外し、partial readだけをunderrunへ数えるよう修正済みで再計測待ち
- `WriteMix`の実音声を選択物理出力へ再生
- 左右の明示確認、64〜1024 frame、時間を記録した10分連続再生
- app停止・再起動、helper切断、物理出力抜き差しの個別結果とgeneration更新の確認
- 実機でのring fill、underrun/overrun、概算latency
- Developer ID環境でのapp client designated requirement検証（開発版はcode-signing identifierを検査）

コード経路とホスト側検証は完了していますが、coreaudiod、system LaunchDaemon、共有mapping、実音声は
未検証です。Phase 2の合格条件は、この実機検証が終わるまで未達として扱います。

実装範囲、順序、合格条件は[Phase 2実装計画](PHASE2_PLAN.md)に固定しています。
Phase 3以降を含む全体の依存順と完了条件は[ロードマップ](ROADMAP.md)を参照してください。

## Phase 3 — 未実装

- 選択物理マイクのAUHALキャプチャ
- マイクと共有対象システム音のミックス
- App→Driver共有リングバッファと仮想入力`ReadInput`
- macOS 14.2+ Core Audio tapを利用した会議アプリ除外モード

## Phase 4 — 未実装

- 非同期サンプルレート変換とクロックドリフト制御
- 音量、ミュート、メーター、モニタリング、再接続、抜き差し、スリープ復帰
- AEC/feedback安全策、遅延・XRUN・長時間ドリフトの自動テスト
