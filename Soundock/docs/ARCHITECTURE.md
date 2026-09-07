# Soundock 現行アーキテクチャ

更新日: 2026-09-07

この文書は現在の実装構成と、変更時に維持すべき契約を説明します。方式を選んだ理由は
[ADR](adr/README.md)、未実装の改善は[ロードマップ](ROADMAP.md)に分離します。

## システム構成

```text
macOS / apps
    │ global process tap (macOS 14.2+)
    ▼
system audio ── tap ring ──┐
                           ├─ mix ── App→Driver ring ── SoundockDriver.driver ── Meet / Zoom
physical mic ── AUHAL ─────┘

Soundock.app ── XPC/Mach ── system control helper ── XPC/Mach ── SoundockDriver.driver
```

Soundockは入力専用の`Soundock Virtual Device`を公開します。仮想出力や、システム音声を物理スピーカーへ
戻すmonitor経路はありません。

## コンポーネント

### Soundock.app

- 物理入力を列挙し、永続UIDで選択を保存する
- Soundock自身、Virtual device、Aggregate deviceを入力候補から除外する
- AUHALで選択した物理マイクを取得する
- Core Audio global process tapでシステム音声を取得する
- virtual inputを使用中のprocessを監視し、そのprocessをglobal tapから除外する
- tapとmicをFloat32 stereoへ正規化し、App→Driver ringへ書く
- 権限、接続、デバイス変更を非realtime側で処理する

マイクが`None`ならsystem audioだけをringへ書きます。マイクを選択した場合はsystem audioとmicをmixします。
System Audio Recordingを利用できない場合は、利用可能なmicだけを供給します。

### SoundockDriver.driver

- HALへ1つのdeviceとinput streamだけを公開する
- 48 kHz、2 ch、32-bit Float32、interleaved、1 frame/packetを提示する
- `ReadInput`でApp→Driver ringから読み、会議・録音アプリへ渡す
- 未接続、ABI不一致、古いgeneration、underrunでは先にzero-fillした無音を維持する
- coreaudiod内からCore Audio client HAL APIを呼ばない

安定識別子:

| 対象 | 値 |
|---|---|
| App bundle ID | `com.kskwtnk.soundock` |
| Driver bundle ID | `com.kskwtnk.soundock.driver` |
| Device UID | `com.kskwtnk.soundock.device` |
| Box UID | `com.kskwtnk.soundock.box` |
| Model UID | `com.kskwtnk.soundock.device-model` |
| 表示名 | `Soundock Virtual Device` |

これらはmacOSの保存状態とデバイス同一性に影響するため、移行設計なしに変更しません。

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

### control helper

system LaunchDaemonとして`com.kskwtnk.soundock.driver-control` Mach serviceを提供します。

- appとdriverの接続を認証する
- 共有メモリを所有し、`xpc_shmem`として両clientへ渡す
- mappingのgenerationと接続状態を直列に管理する
- driver切断時にapp mappingもrevokeし、再接続時に空の新generationを配布する
- driverがmappingを検証・公開したことを`driver-ready`で確認する

`driver-ready`はmapping公開の確認であり、音声の到達や録音成功を保証するものではありません。

## 制御面と音声データ面

制御面はXPC/Mach、音声データ面は共有メモリ上のSPSCリングに分離します。XPCメッセージにはrole、
protocol version、mapping size、generation、shared-memory handle、状態だけを含め、音声sampleを含めません。

control protocol version 2は方向ごとに2つのmappingを配布します。

- Driver→App: 過去の双方向ABIとの互換性のために残す予約mapping。現行経路では未使用
- App→Driver: 仮想入力へ渡すmixed stereo frames

ring headerはABI version、capacity、channels、format、generation、read/write index、XRUN counterを持ちます。
indexは単調増加する64-bit atomicで、producerとconsumerが所有するindexを別cache lineへ置きます。

mappingを破棄するときは、次の順序を守ります。

1. atomic gateで新しいcallback参照を閉じる
2. active callbackが0になるまで非realtime側でdrainする
3. 公開pointerを外す
4. unmapする

app再接続、helper再起動、tap再構成、virtual-input consumer変更では新generationへ切り替え、
以前のring内容を再生しません。

## realtime処理の契約

AudioServerPlugInのI/O処理とAUHAL callbackでは次を行いません。

- 動的メモリ確保・解放、Swift ARCを伴うobject生成
- mutex、semaphore、待機、同期XPC
- ログ、ファイルI/O、UserDefaults、device列挙・設定変更
- ネットワーク、権限要求、converterやengineの生成・破棄

callbackは事前確保memory、atomic、時間上限のあるcopyとmixだけで完結します。consumer不在、
underrun、overrun、app切断時もcoreaudiodをblockせず、無音化または安全な破棄で継続します。

## フィードバック防止

Core Audio process objectのactive input I/Oとinput device listを照合し、`Soundock Virtual Device`を
実際に使用中のprocessだけをglobal tapから除外します。アプリ名やbundle IDによる例外リストは持ちません。

除外単位はprocessです。Soundockを入力として使うprocessが同時に再生する音も取得されません。
これは一部の音を共有できない代わりに、再帰ループを防ぐための現行仕様です。AECとfeedback detectorはありません。

## 権限と対応OS

- App deployment target: macOS 13.0
- Driver deployment target: macOS 12.0
- system audio: macOS 14.2以降、`NSAudioCaptureUsageDescription`、System Audio Recording許可
- physical mic: `NSMicrophoneUsageDescription`、audio-input entitlement、Microphone許可

macOS 14.2未満ではsystem audioを取得せず、選択済みで許可された物理mic、または無音を供給します。

## 配布

基本配布物はDeveloper ID署名済みapp、driver、control helperを含むinstaller pkgです。pkgをnotarizeし、
ticketをstapleします。driverを`/Library/Audio/Plug-Ins/HAL`へ配置するため、現在の構成は
Mac App Store単独では配布しません。AudioDriverKit entitlementは使用しません。

pkgのappとdriverはrelocationとbundle versionによるskipを無効にし、固定パスのbundleを明示的な更新対象として
置換します。これは、同じパスに残った古い開発bundleと新しい配布bundleが混在することを防ぐためです。

maintainer向けの具体的な作成・検証手順は[RELEASING.md](RELEASING.md)にあります。
