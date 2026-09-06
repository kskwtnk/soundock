# Soundock 実現方式設計書

更新日: 2026-09-05

## 1. 結論

純粋な仮想入力デバイスにはAudioServerPlugIn形式の`.driver`を採用する。AppleのAudioDriverKit公式サンプルは、
仮想デバイスにはAudio Server Driver Plug-inを使うのがベストプラクティスであり、AudioDriverKitは物理オーディオ
デバイスのみをサポートすると明記している。AudioDriverKitを使うとSystem Extension、DriverKit entitlement、
provisioning、ユーザー承認が追加で必要になり、今回の純粋なソフトウェアデバイスには不適切である。

```text
macOS / apps
    │ global process tap (macOS 14.2+)
    ▼
global tap (auto-excludes active virtual-input consumers) ── tap ring ──┐
                                    ├─ mix ── input ring ──▶ SoundockDriver.driver ──▶ Meet / Zoom
physical microphone ── AUHAL ──────┘

Control plane: GUI / Driver ── XPC/Mach ── system control helper
```

Phase 1では`.driver`公開とGUI選択保存までを実装し、リングバッファ以降は無音/破棄である。

## 2. 技術比較

| 技術 | 役割 | 採否 |
|---|---|---|
| Core Audio HAL | 入力デバイス列挙、AUHAL I/O、タイムスタンプの基盤 | 採用 |
| AudioServerPlugIn `.driver` | coreaudiod内で仮想AudioObject/Streamを公開 | 採用。Appleの仮想デバイス向け公式サンプルと一致 |
| AudioDriverKit / DriverKit | 物理機器ドライバをuser-space Driver Extensionで実装 | 不採用。純粋仮想デバイスには非推奨かつentitlement/承認が過剰 |
| Core Audio tap | システム全体の再生音を権限付きで取得しaggregate inputとして使う | macOS 14.2+のPhase 4入力経路 |
| AVAudioEngine | DSPグラフ、ミックス、試作 | 補助採用。製品I/Oはデバイス指定とクロック制御が明確なAUHALを推奨 |
| Audio Unit / AUHAL | 指定物理マイクのキャプチャ | Phase 2以降の主I/O |
| XPC/Mach | 設定、状態、共有メモリハンドル交換 | Phase 2以降。音声サンプルをメッセージ単位では送らない |

Core Audio tapは`AudioHardwareCreateProcessTap`でプロセス出力を取得し、aggregate deviceの入力として利用するAPIで、
`NSAudioCaptureUsageDescription`と初回のSystem Audio Recording許可が必要である。Soundockは
`initStereoGlobalTapButExcludeProcesses:`を使い、Core Audio process objectのinput device listとactive input I/Oを
照合して`Soundock Virtual Device`を使用中のプロセスだけを除外する。アプリ名、bundle ID、helper processを
設定対象にせず、Safari Web Appを含む通常のシステム再生音を取得する。マイクは`None`を含む選択式である。

## 3. コンポーネント責務

### GUIアプリ / Router Engine

- AudioObject APIで入力デバイスを列挙し、永続UIDで選択を保存
- 仮想デバイス自身と、Virtual/Aggregate deviceを入力候補から除外
- ドライバ接続、状態、XRUN、実効サンプルレート、遅延を表示
- AUHALで物理マイクをcapture
- 物理マイクは48 kHz対応のmono/stereoだけをMVP対象とし、monoを左右へ複製して入力ringへ書く
- `None`を含む物理マイク選択を保存し、未選択時はtap callbackをApp→Driver ringの唯一のproducerにする
- microphone権限はAUHAL構築前の非realtime側で確認・要求し、拒否・取消時は入力ringを無音化する
- global tapを非realtime側で開始・停止・再構成する。アプリ別の対象・除外・代替UIは持たない
- virtual inputを実使用するprocess objectの変化を非realtime側で監視し、tapと共有ring generationを更新して
  古い音声を再生しない
- SRC、ゲイン、ソース切替、ミックス、メーター、再接続を担当
- GUI/MainActorとリアルタイム処理を分離

### AudioServerPlugIn

- HALへ1 deviceとinput streamだけを公開する（output streamは公開しない）
- 2 ch、48 kHz、32-bit Float32、1 frame/packet、interleavedを提示
- host timeとsample timeの一貫したzero timestampを提供
- `ReadInput`でApp→Driver mixed ringから読む。`WriteMix`は実装しない
- アプリ未接続・underrun時は必ず無音。入力ringの空き不足時は新しいblockを破棄し、
  mixed inputはconsumer開始・backlog過多時にconsumer側で古い音声を捨てて低遅延と空きを回復
- 設定変更通知とI/O start/stopをHAL契約どおり処理

AudioServerPlugInは制限されたcoreaudiod環境で実行され、プラグイン自身からCore Audioのclient HAL APIを呼んではならない。
外部Mach serviceへ接続する場合はInfo.plistの`AudioServerPlugIn_MachServices`に列挙する。

## 4. IPCとリングバッファ

制御面はXPC/Mach、データ面は共有メモリに分ける。XPCメッセージでオーディオバッファを毎周期送ると、allocation、
serialization、priority inversionが発生するため不採用とする。

Phase 2では`com.kskwtnk.soundock.driver-control`をsystem LaunchDaemonのMach serviceとして登録した。
Phase 3ではcontrol protocol version 2とし、helperが方向ごとに独立した2つの`MAP_SHARED`領域を
同一generationで作成して`xpc_shmem` objectとしてAppとDriverへ渡す。両clientは各mappingを
`SoundockRingValidate`してからcallbackへ公開する。制御メッセージはrole、protocol version、mapped size、
generation、2つのshared-memory handleだけを扱い、音声sampleを含めない。AudioServerPlugIn側は同service名を
`AudioServerPlugIn_MachServices`へ列挙する。

mapping revokeでは、まずatomic gateで新規callback参照を閉じ、active callbackが0になるまで非realtime側で待ち、
公開pointerを消してからunmapする。app再接続、helper再起動、tap再構成ではnew generationのmappingを配布し、
旧ringを再生しない。

現行の入力専用構成では、AppのAUHAL入力callbackがglobal tap ringと選択した物理micをmixして
App→Driver ringへ書く。マイクが`None`ならtap callbackが単独でApp→Driver ringへ書く。Phase 3で固定したDriver→App mappingはcontrol protocol version 2のABI維持のため
残すが、現在のHAL output callbackからは消費しない。

共有領域は方向ごとに1本のSPSCリングを持つ。

- Driver→App: Phase 3 ABIとして保持する予約mapping（現行の入力経路では未使用）
- App→Driver: mixed virtual input stereo frames
- header: ABI version、capacity、channels、format、atomic read/write index、generation、XRUN counters
- payload: power-of-two frame capacityのinterleaved Float32
- indexは単調増加64-bit atomic。writerとreaderが所有するindexを分離しcache line paddingする
- 接続時にMach memory entry相当のhandleをcontrol channelで交換
- 再接続時はgenerationを更新し、旧mappingをリアルタイムスレッド外で破棄

helperはdriver接続を`_coreaudiod` UID、app接続を接続processのcode-signing identifier
`com.kskwtnk.soundock`で検査する。Developer ID配布ではidentifierに加えてdesignated requirementを固定し、
同じidentifierを自己署名した別processによるring取得も拒否する。

Phase 1にはIPCを入れない。Phase 2でMach service名を確定して`AudioServerPlugIn_MachServices`を追加する。

### 0.1.3後の接続復帰・診断拡張

app/driverは`XPC_CONNECTION_MACH_SERVICE_PRIVILEGED`でsystem LaunchDaemonを検索する。
helperはaccepted peerにもmain queueを明示し、全clientの共有状態を直列に処理する。driverはlookup失敗や
切断時にcallback gateを閉じてmappingを破棄し、非RT queueのtimerで最大30秒間隔までbackoffして再接続する。
driver切断時はappをrevokeし、再接続時には新generationの空ringを配布する。

protocol v2へ任意の`driver-ready`/`driver-status`メッセージを追加する。driverが両mappingを検証・公開した
後にgenerationを返し、helperは登録済みdriver本人かつ現generationの場合だけ受領完了をappへ通知する。
これは音声の到達保証ではなくmapping公開の確認であり、実際の読出し進行・録音結果と区別する。
旧helper/未接続時はappで未確認、旧driver接続時は受領確認待ちとなる。ring ABI、protocol version、UIDは変更しない。

## 5. クロック、サンプルレート、遅延

仮想デバイスは48 kHz固定でhost timeからsample timeを生成する。物理入力、process tap、仮想デバイスは独立クロックで、
公称48 kHzでも実速度は一致しない。単純コピーは数分〜数時間でring underrun/overrunになる。

製品版は次を行う。

1. 入力tapと物理micのelastic bufferを観測する。
2. AudioConverterまたは高品質polyphase ASRCの比率を小さく連続補正する。
3. host time/sample timeの観測とring fill errorからPI制御し、急なsample drop/duplicateを避ける。
4. デバイス変更時だけ非RT側でconverterを再構築し、短いfadeを入れる。

目標初期値は128〜512 frames/device、共有ring 4096〜16384 frames。実値はBluetooth/AirPlayを含む実機測定で決める。
mono micはL/Rへ複製し、2ch超の入力はGUIでsource channelを選択する。

## 6. リアルタイムスレッド規約

callback内で避ける処理:

- malloc/free、Swift ARCを伴うobject生成、Array/String/Dictionary操作
- mutex、semaphore、同期XPC、ファイルI/O、ログ、UserDefaults
- Core Audioデバイス列挙・property変更
- ネットワーク、permission request、例外、待機
- converter/engineの生成破棄

callbackは事前確保メモリ、atomic、bounded copy/mix、既存converterのrenderだけを使う。UI更新はatomic snapshotを
非RT timerが読み取る。DSPはdenormal対策、NaN clamp、saturating gain、fadeを行う。

## 7. ループ、ハウリング、エコー

Soundockは仮想出力を公開しないため、macOSの既定出力をSoundockへ向けるモニター経路を構成しない。
仮想入力へ混ぜるのはglobal process tapと選択した物理micだけである。

- 物理入力Pickerから仮想デバイスを除外する
- macOS 14.2+ではCore Audio global tapから、virtual inputを実際に使用中のprocess objectだけを自動除外する
- Meet/Zoomなどがvirtual inputを使用開始・停止した場合は非RT側でtapとshared ringをnew generationへ再構成する
- tapの除外粒度はprocess単位である。virtual inputを使用中のprocessが同時に再生する音（例: ChatGPT Liveの声）は、
  feedback防止を優先して取り込まない。入力を物理micへ戻した後はそのprocessの再生音を取り込める
- AECとfeedback detectorは今回の対象外とし、通常の会議アプリ側のエコー対策を利用する
- app/driver切断時は無音化し、古いring内容を再生しない

macOS 14.2未満ではglobal process tapを利用できないため、システム音声は取得せず物理micのみを供給する。
この場合も仮想出力を追加したり、全system音を代替経路で取得したりはしない。

## 8. 権限、署名、配布

### 権限

- 物理マイク: `NSMicrophoneUsageDescription`、`com.apple.security.device.audio-input` entitlementとユーザー許可
- Core Audio tap: `NSAudioCaptureUsageDescription`とSystem Audio Recording許可（macOS 14.2+）
- AudioServerPlugIn自体にDriverKit entitlementは不要
- AudioDriverKitを選ぶ場合のみ`com.apple.developer.driverkit`、DriverKit Audio Family等が必要

### ローカル開発

署名なしビルドはコンパイル検証用。`/Library/Audio/Plug-Ins/HAL`への配置は明示的な管理者操作と再起動を要する。
AudioServerPlugIn方式の通常開発でSIP無効化を前提にしない。Appleの別サンプルにあるSIP無効化手順は、ad hoc署名の
DriverKit extensionを含む構成に対するもので、本設計には適用しない。

### Developer ID配布

- アプリと`.driver`を適切なDeveloper IDで署名
- Hardened Runtime、secure timestampを有効化
- Developer ID Installer署名済み`.pkg`で`/Library/Audio/Plug-Ins/HAL`へ配置
- app/driver/pkg（必要ならdmg）を`notarytool`へ提出し、ticketをstaple
- clean machineでGatekeeper、アップグレード、アンインストールを検証

### Mac App Store

Mac App StoreではApp Sandboxが必須で、アプリは自己完結し、共有場所へコードやresourceをインストールできず、root権限も
要求できない。従って`/Library/Audio/Plug-Ins/HAL`へ`.driver`を置く本構成の主要配布先にはできない。App Store版を
検討するなら、Core Audio tapのみの制限版など、共有driverを不要にする別製品設計が必要である。

## 9. macOS差異

- AudioServerPlugIn: 現行Appleサンプルの対応表記はmacOS 12.0+。Phase 1アプリのdeployment targetは13.0
- Core Audio tap: macOS 14.2+かつSystem Audio Recording権限。満たさない場合はシステム音声を取得せず、
  選択した物理マイクまたは無音を維持する
- macOS 26 SDKにはSwiftの`AudioHardware*`型もあるが、互換範囲を保つためMVPはC AudioObject APIを使用
- Bluetooth/AirPlayは大きいlatency、可変format、route changeを伴い、Phase 4で個別検証が必要
- OSアップデートごとにcoreaudiod sandbox、署名、HAL loadingをclean machineで回帰試験する

## 10. BlackHole利用との比較

| 項目 | BlackHole利用 | 自前AudioServerPlugIn |
|---|---|---|
| 初期開発 | 速い。routing appだけでPhase 2/3に集中可能 | HAL object/property/timestamp/installerまで必要 |
| UX | BlackHoleとaggregate/mixer設定が残りやすい | 製品名1つに統合できる |
| 制御 | driver内部、UID、更新を制御しにくい | format、IPC、診断、更新を一貫制御 |
| 保守/安全 | 実績あるdriverに依存 | realtime、署名、OS互換性を自社で負担 |
| 推奨用途 | 機能検証、社内prototype | 配布UXが要件になった製品版 |

最短で音声処理を検証するならBlackHoleを内部依存として一時採用する価値はある。一方、ユーザーが別製品を設定せず
「Soundock」だけを選ぶUXには、自前driverとinstallerが必要である。

## 11. 実装フェーズ

1. **Phase 1（完了）**: device公開、GUI列挙・選択保存、status、ローカルad-hoc署名、install/uninstall検証
2. **Phase 2前整理（実装済み）**: 正式ID、固有Factory UUID、ダミーData Source非公開、物理Picker、署名検証
3. **Phase 2**: Driver→App ring、AUHAL physical render、再接続、underrun処理
4. **Phase 3**: physical mic capture、mix、App→Driver ring
5. **Phase 4**: global tapとvirtual-input consumer自動除外、ASRC/drift、gain/mute/meter、hot-plug/sleep、AEC/feedback safety、長時間安定性
6. **Release readiness**: Developer ID署名、pkg、notarization、clean machine互換性試験

## 12. 公式資料

- [Creating an Audio Server Driver Plug-in](https://developer.apple.com/documentation/coreaudio/creating-an-audio-server-driver-plug-in)
- [Creating an audio device driver (AudioDriverKit)](https://developer.apple.com/documentation/audiodriverkit/creating-an-audio-device-driver)
- [Capturing system audio with Core Audio taps](https://developer.apple.com/documentation/coreaudio/capturing-system-audio-with-core-audio-taps)
- [Audio Server PlugIn MachServices QA1811](https://developer.apple.com/library/archive/qa/qa1811/_index.html)
- [Notarizing macOS software before distribution](https://developer.apple.com/documentation/security/notarizing-macos-software-before-distribution)
- [Preparing your app for distribution](https://developer.apple.com/documentation/xcode/preparing-your-app-for-distribution)
- [App Review Guidelines](https://developer.apple.com/app-store/review/guidelines/)
