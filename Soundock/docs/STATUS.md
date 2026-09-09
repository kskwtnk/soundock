# 実装状況

更新日: 2026-09-09
最新リリース: `0.2.0`

この文書は現在の実装と検証境界だけを示します。リリースごとの変更は
[変更履歴](../CHANGELOG.md)、実装過程はGit履歴にあります。

## 実装済み

- `Soundock Virtual Device`を48 kHz、2 ch、interleaved Float32 PCMの入力専用デバイスとして公開
- macOS 14.2以降でglobal process tapからシステム音声を取得
- `None`または物理マイクを選択し、システム音声のみ、またはシステム音声とマイクを仮想入力へ供給
- clientID/PIDをdriverで登録し、process別tapで自分だけを除外、client別の独立ringへ配信する変更を実装。2 consumer実機試験では両出力に両toneが入り不合格のため、成立済みとは扱わない。`AddDeviceClient`はidentity登録だけとし、`StartIO`または実際の`ProcessInput`到達を観測したclientだけをactiveへ取り込む。終了済みPIDの残留登録は非RTの1秒周期掃除でも除外する。
- XPC/Mach control helperを介して共有メモリをappとdriverへ配布
- 切断・再接続・consumer変更時にgenerationを更新し、古いring内容を次の接続へ渡さない
- driver未接続、ring underrun、権限不足時にcoreaudiodを止めず無音を供給
- Developer ID署名済みapp、driver、helperを含むinstaller pkgの作成
- Apple notarization、staple、Gatekeeper評価
- Debug app、driver、virtual device、control serviceを配布版と別namespace・別パスでbuild、導入、削除
- pkg更新時に固定パスのappとdriverをbundle versionでskipせず置換するcomponent設定

仮想出力、物理出力へのmonitor経路、アプリ別の取込み・除外設定、診断画面、CSV記録機能はありません。

## 検証済み

以下はmix-minus変更前の確認結果です。今回の検証結果とは区別します。

`0.2.0`について次を確認しています。

- Xcode 26.1.1、macOS 26.6.2、macOS 26.1 SDK、Apple Siliconでhost test、
  app/driverのDebug・Release build、ad-hoc署名検証
- Developer ID署名済みpkgの署名、Apple notarization、staple、ticket、Gatekeeper評価
- 別Macへの上書き導入と再起動
- QuickTimeでシステム音声と物理マイクを同時に実録音
- QuickTimeの収録ウィンドウを閉じて再度開いた後の音声復帰
- SafariのYouTube・YouTube MusicからMeetへのシステム音声入力
- ChatGPT LiveがSoundockを使用中のprocess自動除外と、別マイクへ変更した後の取込み復帰

現在の未リリース`0.2.1 (2)` sourceについて次を確認しています。

- 開発チャンネル変更後のhost test、Debug/Release build、app・driver・helperの署名と識別子
- 配布版と開発版それぞれのMach/XPC control service接続test
- 検査用pkgの`relocatable=false`、version skipなし、app/driver upgrade対象の生成結果
- このMacで配布版`0.2.0 (1)`を残したまま開発版`0.2.1 (2)`を導入し、両deviceの同時列挙、
  各appのdriver検出、System Audio Recording権限、QuickTime実録音を確認
- 開発版だけを削除・再起動後、開発版deviceが消え、配布版の構成確認と実録音が維持されることを確認

## 未検証・既知制約

- clean machineでの新規導入、更新、アンインストール
- 長時間利用時のclock drift、音切れ、ring underrun/overrun
- sleep/wake、物理機器の頻繁な抜き差し、helperまたはcoreaudiod再起動からの総合復帰
- Intel Mac
- macOS 13、14、15および検証環境以外のmacOS 26
- Bluetooth、AirPlay、各種USB audio interface
- macOS 14.2未満ではsystem audioを取得できない
- System Audio Recordingが未許可ならsystem audioを供給しない
- マイクが未選択、未許可、または利用不能ならmic audioを供給しない
- process自身の再生音を他consumerへ共有するper-client mix-minusは、2 consumer実機試験で各出力が同じ2音になり不合格。HALのclient別`ProcessInput`呼出しとbuffer分離、およびprocess tapの実際の除外音声を診断中。

未完了項目の優先順と合格条件は[ロードマップ](ROADMAP.md)を参照してください。

## Per-client mix-minus（未リリース）

 per-client mix-minusへの変更は実装済みだが、**2 consumer実機試験は不合格・調査中**。

「Soundockを入力として使うprocess自身の再生音を他のconsumerにも共有できない」という旧制約を、
processごとの除外tapとclientごとのdelivery ringへ変更した。実機で解決済みとは扱わない。

- 1 input-only device、安定bundle ID/UID、mic `None` / deviceの操作を維持。
- 最大64登録client、同一PIDの複数client、0/1/N active client、generation切替を実装。
- protocol/bank ABI v3。旧v2との混在は無音。app・driver・helperを同時更新する必要がある。
- registry（StartIOまたはProcessInput観測によるclient単位のactive化と終了済みPIDの掃除を含む）、ring独立性、A/B/C成分、mic、revoke競合、実際のCATapDescriptionとcallbackの模擬HAL test、
  app/driverの匿名XPC再接続と切断drain、helperのrole/revision/generation判定をhost testで確認。
- `build-local.sh`: host tests、app/driver Debug、helper build、ad-hoc署名検証に成功。
- realtime callbackではログせず、driver側でoperation/client/main・secondary buffer/frame/call count、tap側でPID別callback/input frames/ring書込みframes/RMS/peakを固定長lock-free atomicへ記録し、非RTの1秒周期で出力する診断を追加。host testと旧構成の実機ログ採取に成功。
- 追加診断でHALは両clientへ独立したReadInput/ProcessInputとsecondary bufferを渡していることを確認。一方、録音波形は両方とも局所的に660 Hzだったため、processごとに別private aggregate/IOProcを作る構成を廃止し、全process tapを1個のprivate aggregateと1本のIOProcへ統合。non-stacked/stacked双方の実機試験で`buffers 2 channels 4 unmapped 0`とtap別callback/writeは成立したが、両録音が同じ440 Hz優勢となった。複数singleton除外global tapから独立PCMを得る前提は不成立。
- 一時user LaunchAgentによる署名identifier認証・v3空mapping・generation reset試験に成功。
- plist/shell構文、bundle ID、Driver factory symbolとfixture buildを確認。
- 環境: Xcode 26.5 / macOS 26.5 SDK / macOS 26.6.2 / Apple Silicon。従来の26.1 SDK検証とは別。

実機結果: HALは2 consumerへ別client ID、別ReadInput/ProcessInput、別secondary bufferを提供している。
旧別aggregate構成、non-stacked単一aggregate、stacked単一aggregateはいずれもA/Bが同じsourceへ収束して不合格。
単一aggregateは2 tap、2 buffers、4 channels、`unmapped 0`、両tapのcallback/written frames進行まで確認済み。

未検証: 後継routing方式、0/1/3 consumer実音声、同一PID複数IOProc、権限変更、
process/app/helper再起動、CPU/latency、長時間、他macOS/Intel、今回のDeveloper ID配布。
物理micとtap間のASRCは未実装。process objectは非RTの通常1秒pollで再解決する。
全session切替に伴う短い無音は既知の動作である。

[実機検証手順](MIX_MINUS_VALIDATION.md)に実行手段と合否基準を記載した。
過去の実装過程はGit履歴、リリース実績は上記と[CHANGELOG](../CHANGELOG.md)に保持する。

最新main `5bfbfe5` へのrebase後、Dev namespaceの`build-local.sh`（全host tests・Debug build・署名・識別子確認）と、
Dev/Release両control serviceの一時user LaunchAgent接続試験に成功。fixtureの対象もDev deviceへ合わせた。実機音声は未検証。
