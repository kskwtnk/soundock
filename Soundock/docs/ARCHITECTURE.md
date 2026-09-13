# Soundock 現行アーキテクチャ

更新日: 2026-09-13

この文書はv0.3.0向けsourceの構成と、変更時に維持すべき契約を説明します。[要件](REQUIREMENTS.md)、
[実機検証境界](STATUS.md)、[現行方式の判断](adr/0007-common-mix-delivery.md)を併読してください。

全clientへ同じPCMを渡す共通mixで、Meet + GPT-Liveの双方向配送と聴感品質に実機で合格しています。
自己音声の除去は各consumerのecho cancellation等に依存し、Soundock単独のsample-exactなmix-minusとは扱いません。
単一streamのclient別配送を却下した経緯は[再発防止記録](ROUTING_LESSONS.md)にあります。

## システム構成

```text
active consumer outputs ─ 1 inclusive process tap ─┐
                                                    ├─ common mix ─ identical client rings ─ per-cycle cache ─ virtual input
physical mic ───────────── AUHAL 1系統 ─────────────┘

Soundock.app ── XPC/Mach ── system control helper ── XPC/Mach ── SoundockDriver.driver
```

Soundockは入力専用の`Soundock Virtual Device`を1台だけ公開します。通常の物理output先、仮想output、
物理outputへのmonitor経路、対象・除外アプリを選ぶUIはありません。

activeなvirtual-input consumerをprocess単位でまとめます。0 processではtapを作らず、1 process以上では全processを
含む1本のprivate tapを作ります。2 process固定ではありませんが、registry/bankの上限は64 clientです。同一PIDの複数clientを含む全clientのringへ
同じ共通mixを書きます。driverはそのうち1本を1 device I/O cycleにつき1回だけ読み、同じcycleの全client callbackへ
事前確保cacheから同じblockをコピーします。

## Soundock.app

- 物理入力を列挙し、永続UIDで選択を保存する
- Soundock自身、Virtual device、Aggregate deviceを物理入力候補から除外する
- AUHAL 1系統で選択したphysical micを取得する
- Soundock inputを実際に開始したclientのPIDをdriverから受け取る
- PIDをCore Audio process objectへ解決し、全active processを包含するprivate stereo tapを1本作る
- active processの共通mixとmicを48 kHz stereo Float32へ正規化し、同じPCMを全client ringへfan-outする
- 権限、process変更、tap/aggregate構築、mapping変更を非realtime側で処理する

包含tapは専用のprivate aggregateとIOProcを1つ持ちます。包含方向は2つのtone processを別々に取得した実機fixtureで
確認済みです。global tapや`initStereoGlobalTapButExcludeProcesses:`は製品routeに使いません。

physical micが「なし」の場合、tap callbackが共通mixを全client ringへ直接書きます。mic選択時はtapがローカルSPSCへ
書き、AUHAL callbackが同じsystem blockとmic blockをmixして全client ringへ書きます。いずれもproducerは1つです。

数式での`mic + sum(outputs)`は音源の構成を表します。現在のmixerの既定gainはsystem全体0.5、mic 0.5で、
それぞれ1回だけ適用します。非有限値を0にし、最終sampleを[-1, 1]へclampします。これは独自AEC、動的limiter、
ASRCではなく、任意の音量・process数で無歪みになる保証でもありません。

process解決・tap・allocation・mappingのいずれかに失敗するとrouteを成功扱いせず、mic配送gateも開きません。
「tap失敗ならmicだけ継続」とは扱いません。入力を使わない別processの音は対象外であり、同一browser音声processの
複数タブは分離しません。`SoundockResolveProcess`はclient PIDとの一致を検査し、別helperを名前から推測しません。

## SoundockDriver.driver

- HALへ1つのdeviceとinput streamだけを公開する
- 48 kHz、2 ch、32-bit Float32、interleaved、1 frame/packetを提示する
- `AddDeviceClient`でclient ID、PID、incarnationを非RT registryへ登録する
- `StartIO`または実際の`ProcessInput(inClientID)`到達をactiveの根拠にする
- `ReadInput`のnative bufferは無音化し、out-of-place `ProcessInput`のsecondary bufferへ共通PCMを返す
- HALの`mIOCycleCounter`ごとにbank先頭のcanonical ringを1回だけ読み、同じcycleの各`inClientID`へ同じblockを返す。
  client IDはactive processと既知clientの追跡に使い、PCMの選択には使わない
- 未接続、未知client、route準備中、ABI/generation不一致、underrunでは無音を維持する
- coreaudiod内からCore Audio client HAL APIを呼ばない

HALが終了processの`RemoveDeviceClient`を省略した場合は、driverの非RT control queueがPIDとprocess start時刻で
残留登録を掃除します。device-levelのstart/stopをsession境界として扱い、古いactive状態を次のrunへ持ち越しません。

## 制御面と共有memory

control protocol version 3は、active client snapshotとclient数分のSPSC ringを持つdynamic route bankを使います。
ringは別々ですが、appは同一の共通mixを全ringへ書き、driverは先頭ringのread indexだけを共通streamの時間軸に
使います。同じdevice I/O cycleの2件目以降はringを進めず、最大16384 framesの事前確保cacheをコピーします。
残りのringは現行ABIとroute snapshotを維持するため残しますが、PCM配送には使いません。旧version 2の2 mappingとは
音声互換性がないため、app、driver、helperを同時に更新します。

bankは最大64 client、各ringは16384 stereo framesです。headerにはrevision、generation、client ID、PID、
incarnation、valid atomicを持ちます。helperは認証済みdriverのsnapshotからfresh bankを作り、appとdriverへ
同じ`xpc_shmem`を配布します。driverは自身のregistryとsnapshotを照合してから公開します。

client/process変更時は次の順序を守ります。

1. shared bankのvalidを落とす
2. atomic gateで新しいcallback参照を閉じる
3. active callbackを非RT側でdrainする
4. pointerを外してunmapする
5. 新generationの空ringを公開する

1 routeの変更でも全sessionを切り替えるため短い無音が生じますが、以前のring内容は再生しません。

## realtime処理の契約

AudioServerPlugIn I/O、AUHAL、tap callbackは、事前確保memory、lock-free atomic、時間上限のあるcopyとmixだけで
完結します。次を禁止します。

- 動的memory確保・解放、Swift ARCを伴うobject生成
- mutex、semaphore、待機、同期XPC
- ログ、file I/O、UserDefaults、device列挙・property変更
- network、権限要求、converter/engineの生成破棄

callbackは未知client、consumer不在、overrun、underrun、競合、切断時もblockせず、無音化または安全なdropで
継続します。cycle cacheとcanonical ringへのreentrant callbackはone-shot atomic gateで片方を無音化し、待機せず
SPSCのproducer/consumer所有権を守ります。cacheはdevice start/stopでepochを更新し、古いPCMを再利用しません。

bank mappingのlifetime gateは同時callbackを排他しません。lock-free参照countとして全clientの並行参照を受け入れ、
非RTのrevokeだけがgateを閉じて既存参照をdrainします。別clientのcallbackをlifetime gateのCAS競合でsilenceへ
変換してはなりません。共通streamのcanonical ringは1 consumerを前提とし、同じringへのreentrant readだけを
slot gateで無音化します。

Debug buildで`SOUNDOCK_DEBUG_DIAGNOSTICS_PATH`が明示された場合だけ、非RT timerが1秒ごとの統計をJSONLへ
追記します。callback内では事前確保observerへ固定回数のatomic更新を行い、ログ、allocation、lock、file I/Oを
行いません。記録対象はlevel/count/timestamp/ring/client metadataだけで、PCM sampleは保存しません。

## 識別子と開発チャンネル

| 対象 | 配布版 | Debug開発版 |
|---|---|---|
| App bundle ID | `com.kskwtnk.soundock` | `com.kskwtnk.soundock.dev` |
| Driver bundle ID | `com.kskwtnk.soundock.driver` | `com.kskwtnk.soundock.driver.dev` |
| Driver bundle | `SoundockDriver.driver` | `SoundockDevDriver.driver` |
| Device UID | `com.kskwtnk.soundock.device` | `com.kskwtnk.soundock.device.dev` |
| 表示名 | `Soundock Virtual Device` | `Soundock Dev Virtual Device` |
| Mach service | `com.kskwtnk.soundock.driver-control` | `com.kskwtnk.soundock.driver-control.dev` |

配布版のBox UIDとModel UIDは`com.kskwtnk.soundock.box`、`com.kskwtnk.soundock.device-model`です。
Debug版はBox UID、Model UID、factory UUIDも別namespaceです。Apple定義のAudioServerPlugIn type UUIDは共通です。

## 権限、対応OS、配布

- App deployment target: macOS 13.0
- Driver deployment target: macOS 12.0
- process tapによる現行音声経路: macOS 14.2以降、`NSAudioCaptureUsageDescription`、System Audio Recording許可
- physical mic: `NSMicrophoneUsageDescription`、audio-input entitlement、Microphone許可

deployment targetは実機互換性の保証ではありません。macOS 14.2未満、System Audio Recording未許可、
process解決またはtap生成失敗時は共通routeを利用できず、mic専用への正常縮退も保証しません。
speakerからphysical micへ戻る音響echoはdigital routingの保証外で、最初の実機合格環境はヘッドホンです。

基本配布物はDeveloper ID署名済みapp、driver、control helperを含むinstaller pkgです。driverを
`/Library/Audio/Plug-Ins/HAL`へ配置するため、Mac App Store単独配布やAudioDriverKit entitlementは前提にしません。
