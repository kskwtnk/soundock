# Per-client mix-minus architecture

更新: 2026-09-09。変更実装済み、2 consumer実機試験は不合格・診断中。
[ADR-0005](adr/0005-per-client-mix-minus.md)を参照。

## 音声経路

ユーザーに公開するdeviceは入力専用の `Soundock Virtual Device` 1個。
app/driver bundle ID、Device/Box/Model UID、48 kHz stereo interleaved Float32は変更しない。
仮想output、monitor、アプリ手動指定UI、AECは追加しない。

```text
process Aを除外するglobal tap ─┐
process Bを除外するglobal tap ─┴─ stacked private aggregate 1個 / IOProc 1本
                                  ├─ buffer 0 → CaptureRoute A ─ ring(client A1/A2)
                                  └─ buffer 1 → CaptureRoute B ─ ring(client B1)
physical mic ─ AUHAL 1系統 ─ 各CaptureRouteのmixへ
```

CaptureRouteは同じPIDのactive client間で共有する。各tapへ渡す除外配列は **そのprocess object 1個のみ**。
A/B/...のtap UIDを1個のstacked private aggregateのtap listへ順序付きで格納し、aggregate IOProcが
tapごとのstereo buffer（またはflattened multi-channel buffer）を同じ順序のCaptureRouteへ分配する。
別々のprivate aggregateをprocessごとに並行駆動しない。
Aの再生音はA用tapに含まれず、B用tapには含まれる。Bについても対称である。
通常の他process音声は各tapに含まれる。別PIDのbrowser/helper音声を「同じアプリ」とみなして除外しない。
保証の粒度は要求どおりprocessであり、ネットワークを経由する外部・多段echo loopは保証対象外。

`None`では各tap callbackが自分のsubscriberへ直接fan-outする。
物理mic選択時は、各tapが独立したローカルSPSCへ書き、**1本だけのAUHAL callback**が各tap ringを読み、
同じmic blockとmixしてclient別ringへfan-outする。micをconsumer数分captureしない。
既存のsystem/mic各0.5 gain、finite化、clampを1回だけ適用する。
選択micが未許可、process未解決、tap生成失敗のrouteはmicも含め無音になる。

### 開発チャンネル

Debug buildは、上記の配布版とは別の識別子とインストール先を使用します。

| 対象 | 配布版 | Debug開発版 |
|---|---|---|
| App bundle ID | `com.kskwtnk.soundock` | `com.kskwtnk.soundock.dev` |
| Driver bundle ID | `com.kskwtnk.soundock.driver` | `com.kskwtnk.soundock.driver.dev` |
| Driver bundle | `SoundockDriver.driver` | `SoundockDevDriver.driver` |
| Device UID | `com.kskwtnk.soundock.device` | `com.kskwtnk.soundock.device.dev` |
| 表示名 | `Soundock Virtual Device` | `Soundock Dev Virtual Device` |
| Mach service | `com.kskwtnk.soundock.driver-control` | `com.kskwtnk.soundock.driver-control.dev` |

Box UID、Model UID、AudioServerPlugIn factory UUIDも開発版専用です。Apple定義のplugin type UUIDだけは共通です。
この分離により、開発版の導入・削除は配布版bundle、HAL deviceの同一性、TCC上のapp identityを変更しません。
両driverの同時存在は許容しますが、通常の機能確認ではappを同時起動しません。


## SDK契約とidentity

Xcode 26.5 / macOS 26.5 SDKのローカルヘッダで確認した。

- `AudioServerPlugIn.h`: `AddDeviceClient`のメモリは呼出し中のみ有効。`mClientID`は同一processのclientを区別し、
  `StartIO`、`StopIO`、`DoIOOperation`の`inClientID`に対応する。`mProcessID`は`pid_t`。
  `mBundleID`をCF objectのまま保持するならretainが必要。本実装は呼出し中に256 byte以内の診断用UTF-8へコピーし、
  CF objectを保持しない。省略・変換失敗はroutingに影響しない。
- `kAudioServerPlugInHostClientID == 0`は実clientではなくhost要求用。本実装では未知IDと同様に無音。
- `WillDoIOOperation`はI/O cycle外で呼ばれ、clientによって実施operationを変えられる。
  `ReadInput`はnative bufferをin-placeで無音化し、`ProcessInput`はout-of-placeで
  secondary canonical bufferへclient別ringを読む。HALがmain bufferを複数clientで共有しても、
  受信者別のPCMを書き戻さない。
- `AudioHardware.h`: `kAudioHardwarePropertyTranslatePIDToProcessObject`へqualifierとして`pid_t`を渡し、
  戻ったAudioObjectIDを利用する。該当processなしは成功でも`kAudioObjectUnknown`になり得る。
  `kAudioProcessPropertyPID`を逆照合する。これらのclient HAL APIはappの非RT側でのみ使用する。
- `CATapDescription.h`: `initStereoGlobalTapButExcludeProcesses:`の要素はPIDではなくprocess AudioObjectID。
  singleton配列でglobal-minus-selfを構成する。process restore / bundle-ID追従は利用しない。
private aggregate生成後は `kAudioDevicePropertyDeviceIsAlive` をnon-RTで確認してから
全tap共通のIOProcを開始する。生成直後の未準備ストリームを読み込まない。

registryは追加ごとにincarnationを採番し、StartIO/StopIOの参照数を保持する。active一覧だけを送る。
`AddDeviceClient`はidentity登録だけであり、PIDが生きていることもactiveの根拠にしない。HALが追加IOProcへの
`StartIO`を省略する場合は、realtimeの`ProcessInput(inClientID)`到達を固定長atomic setへ記録し、
非RT制御キューがそのclientだけをactive化する。待機登録を一括採用しないため、列挙や古いHAL登録が
録音経路へ混入しない。device-levelのStartIO/StopIOをライフサイクル境界としてactive状態を管理し、
HALがプロセス終了時にRemoveDeviceClientを省略した登録は、非RT制御キューの1秒周期PID掃除でrouteから除外する。
同じclientIDの再利用でもincarnationとrevisionが変わり、古いconfigurationはdriverで拒否される。
PIDを永続識別子として保存しない。appは構成時と通常1秒の状態pollでprocess objectを再解決する。
objectの変化・消失が検出されたら無効化して再構成し、生成失敗は5 pollごとに再試行する。
HALからのStopIO/Removeはpollを待たずdriverのmappingを閉じる。
OSのprocess-object変更通知からpollまでの時間と、実際のHALが返すclient IDは実機検証対象である。

## 制御・共有memory

protocolは **v3**。旧v2のsystem/mixedの2 mappingは使用しない。
新しいbank ABIは3、各ring内部の既存SPSC ABIは維持する。bankには固定幅のsnapshot、revision、generation、
有効atomicフラグと、active client数分の独立ringを置く。ABI sizeとlock-free atomicをcompile時に検査する。
制御メッセージは認証role、client一覧、revision、generation、size、shmem handle、driver-readyのみ。
PCMをXPCへ格納しない。

helperが認証済みdriverから一覧を受領し、全sessionをfreshなshared memoryへ切り替える。
登録driver以外の一覧、古いrevision、不正client一覧、protocol不一致を拒否する。
driverは自身の現在のregistry snapshotと全client/incarnationを照合してからmappingを公開する。
helper再起動はrandom seedからgenerationを採番し、再接続では旧objectを再利用しない。
同じconnection内の古いgenerationも拒否する。driver-readyは登録driverと現generationを照合する。
0 clientsではheaderだけで音声ring/tapは0個。driver不在のapp接続もこの空状態を表現できる。

source変更時はappがshared validを落としてからcallbackを停止する。helperのrevokeもvalidを先に落とす。
各peerはatomic gateを閉じ、active callbackを非RT側でdrainし、pointerを消してunmapする。
RTはgateを1回のCASで取得し、client IDを最大64件走査して該当ringを読む。
同一clientにcallbackが重なった場合はslot gateで片方を無音にし、SPSCを維持する。
異なるclientのread indexも、異なるprocessのproducerも独立している。
切替中の旧CaptureRouteは保持したgenerationをwriterに渡すため、新sessionへ旧PCMを書けない。

## Lifecycleとcapacity

Add → 非RT registryへidentityコピー → StartIOまたはProcessInput観測でそのclientだけactive → helperへsnapshot → fresh bank →
appのprocess解決とtap生成 → client別delivery。準備中は無音。StopIO/Removeではdriverが直ちにgateを閉じる。
簡潔な停止契約を優先し、1 routeの変更でも全sessionを作り直す。subscriberが0のtapは停止・破棄される。
変更中は他consumerにも短い無音が生じる。無停止で差分更新する設計は今回採らない。

`SOUNDOCK_MAX_CLIENTS = 64`。登録済みinactive clientもregistry容量に数える。
最大PCM共有領域は約8.1 MiB（16384 frames × 2 ch × 4 bytes × 64）。
processごとのローカルringと事前確保scratchも上限64。CPU負荷はprocess数とclient数に応じて増える。
64同時tapの実時間性能を検証済みとは扱わない。capacity超過は登録拒否counterと非RTログに記録し、
超過clientは未知IDとして無音。極端に小さいアプリ固定枠は作らない。

## RT契約

AudioServerPlugIn I/O、AUHAL、tap callbackは事前確保メモリ、lock-free atomic、有限copy/mix/fan-outだけを扱う。
malloc/free、Swift ARCを伴う生成、Array/Dictionary操作、mutex/semaphore/待機、同期XPC、ログ、file I/O、
UserDefaults、device列挙・property変更、権限要求、converter/engine生成破棄を置かない。
registry、process解決、tap/aggregate/IOProc構築、mapping、subscriber構成、drain、unmapは非RT側に置く。
ProcessInputのclientID観測と実HAL診断だけは固定長atomic storageへの通知に限定する。診断は
operation/client ID、main/secondary buffer address、frame/call countを保持し、registry変更・ログ・XPC公開は
1秒周期の非RT制御キューで行う。tap callbackもPIDごとのcallback/input frames、ring書込みframes、
入力RMS/peakだけをlock-free atomicへ加算し、SwiftUI側の既存1秒timerからsnapshotをログ出力する。
AUHAL callbackを止め、さらにC側mic fan-out gateを閉じてdrainしてからCaptureRouteを変更するため、RT側のroute配列は固定される。

ReadInputとProcessInputは最初に全destinationをzero-fillする。未接続、未知client、準備前、generation不一致、revoked、
underrun、競合したslotは無音。既存のdrop-newest overrunと4096-frame targetのconsumer backlog trimを維持する。
ASRC、長時間drift補正、任意format、独自AECは追加しない。

実機導入・合格条件は[検証手順](MIX_MINUS_VALIDATION.md)、検証済みの境界は[STATUS](STATUS.md)を参照。

## 配布


基本配布物はDeveloper ID署名済みapp、driver、control helperを含むinstaller pkgです。pkgをnotarizeし、
ticketをstapleします。driverを`/Library/Audio/Plug-Ins/HAL`へ配置するため、現在の構成は
Mac App Store単独では配布しません。AudioDriverKit entitlementは使用しません。

pkgのappとdriverはrelocationとbundle versionによるskipを無効にし、固定パスのbundleを明示的な更新対象として
置換します。これは、同じパスに残った古い開発bundleと新しい配布bundleが混在することを防ぐためです。

maintainer向けの具体的な作成・検証手順は[RELEASING.md](RELEASING.md)にあります。
