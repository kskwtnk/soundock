# Soundockの構成

## 音声と制御の経路

```text
選択した範囲の再生音 ─ process tap ──────────────┐
                                                                ├─ 共通mix ─ 共有ring ─ cycle単位の複製 ─ 仮想入力
選択した物理マイク ─ AUHAL ─ native-rate ring ─ 48 kHz変換 ─┘

Soundock.app ─ XPC/Mach ─ system control helper ─ XPC/Mach ─ SoundockDriver.driver
```

仮想入力はAudioServerPlugInとして公開し、process tapで通常の出力先を変えずに再生音を取得します。
音声は共有メモリ上のSPSCリングで渡し、XPCは接続・認証・世代・mappingの制御に使います。
これにより音声callbackがIPC応答を待たずに動作します。

## appの取得とmix

- 物理入力を列挙してUIDで選択を保存する
  - Soundock自身、Virtual device、Aggregate deviceは候補から除外する
- 初期設定の「すべてのシステム音」ではglobal stereo tapを使い、active clientのPID解決は取り込み条件にしない
- 「Soundockを入力にしているものだけ」ではdriverが知らせるactive clientのPIDをprocess objectへ解決し、重複PIDをまとめて1本のprivate stereo tapに含める
- 0 clientではtapを作らず、対象が1 processだけの場合も自身の再生音を含める
- マイクが「なし」ならtap callbackが共通mixを直接全client ringへ書く
- マイク選択時はtapがローカルSPSCへ書く。AUHAL callbackは物理マイクの実際のサンプルレートで取得し、monoをstereoへ揃えて別の事前確保SPSCへ書く
  - 非RTの専用queueで`AVAudioConverter`により48 kHzへ変換し、既存の共通mix処理から全client ringへ書く。producerはこの変換workerの1つ
  - 物理マイクのサンプルレートは変更しない。converterとbufferは取得開始前に準備し、停止時はAUHALと変換workerをdrainしてから経路を破棄する
- 48 kHz stereo Float32に正規化し、system全体とmicにそれぞれ既定gain 0.5を1回適用する
  - 非有限値を0にし、最終sampleを[-1, 1]へclampする

経路の作成・開始・停止・破棄はUIとは別の直列queueで実行します。設定中の通知は最新の選択へまとめ、古い結果をUIへ反映しません。
マイクの形式確認とAUHAL・converterの準備はtap作成前に行います。同じ入力形式の恒久的な失敗は、mappingの世代変更や内部デバイスの変更通知では再試行しません。HALの一時的な失敗は2秒以上間隔を空けて最大3回試し、入力の識別・形式・接続状態の変更、またはユーザーによる再選択で再判定します。
音源または稼働中のtapの構成が変わる場合は、古い配送bankを1回無効化し、新しいgenerationを受け取ってから再開します。

対象process限定モードでのprocess解決、またはtap・allocation・mappingの準備失敗時はmic配送gateも開きません。
入力と再生が別processの場合の関連付けは推測せず、同一ブラウザ音声process内のタブは分離しません。
通常の出力先は変更せず、仮想出力・mic monitoring・対象アプリ選択UIは持ちません。

## driverの配送

- 入力専用deviceと1本のstreamを公開する
  - 48 kHz、2 ch、interleaved Float32 PCM、1 frame/packet
- `AddDeviceClient`でclient ID・PID・incarnationを登録し、`StartIO`または実際の`ProcessInput`でactiveと判断する
  - 終了processの残留登録は非RT control queueでPIDとprocess start時刻から掃除する
- `ReadInput`は無音化し、out-of-place `ProcessInput`のsecondary bufferへ共通PCMを返す
- `mIOCycleCounter`ごとにbank先頭ringを1回読み、事前確保cacheから全clientへ同じblockを複製する
  - client IDは利用者の追跡に使い、PCMの選択に使わない
- 未接続、未知client、準備中、ABI/generation不一致、underrunでは無音化する

## 共有メモリとcallbackの寿命

protocol/bank ABIはv3、最大64 client、各ringは16384 stereo framesです。
helperは認証済みdriverのsnapshotから新しいbankを作り、appとdriverに同じ`xpc_shmem`を渡します。
driverは自身のregistryと照合してから公開します。
全ringへ同一PCMを書き、通常の配送では先頭ringを読みます。

client/process変更時はbankを無効化し、新しいcallback参照を閉じ、既存参照を非RT側でdrainしてからunmapします。
新generationの空ringへ切り替える間は短い無音を許容し、古い音声を再生しません。
cacheはdevice start/stop時のepochとgenerationを照合します。

mappingのlifetime gateは参照countであり、別clientの同時callbackを排他しません。
同じringやcycle cacheへの再入だけはone-shot atomic gateで無音化し、待機しません。
callback内は事前確保メモリ、atomic、時間上限のあるcopy/mixに限定します。
メモリ確保・解放、lock、待機、ログ・file I/O、デバイス操作、権限要求、同期XPCを行いません。
coreaudiod内のdriverからCore Audio client HAL APIを呼びません。

## 識別子と開発チャンネル

| 対象 | 配布版 | Debug開発版 |
|---|---|---|
| App bundle ID | `com.kskwtnk.soundock` | `com.kskwtnk.soundock.dev` |
| Driver bundle ID | `com.kskwtnk.soundock.driver` | `com.kskwtnk.soundock.driver.dev` |
| Driver bundle | `SoundockDriver.driver` | `SoundockDevDriver.driver` |
| Device UID | `com.kskwtnk.soundock.device` | `com.kskwtnk.soundock.device.dev` |
| 表示名 | `Soundock` | `Soundock Dev` |
| Mach service | `com.kskwtnk.soundock.driver-control` | `com.kskwtnk.soundock.driver-control.dev` |

配布版のBox UIDは`com.kskwtnk.soundock.box`、Model UIDは`com.kskwtnk.soundock.device-model`です。
Debug版はBox UID・Model UID・factory UUIDも別で、配布版の権限や導入先と分離しています。
Apple定義のAudioServerPlugIn Type UUIDは共通です。
識別子を変更すると保存状態やデバイス同一性に影響します。

## 権限・配布・診断

appのdeployment targetはmacOS 13.0、driverは12.0ですが、現行のprocess tap経路はmacOS 14.2以降を使います。
System Audio Recording許可と`NSAudioCaptureUsageDescription`、物理micにはMicrophone許可、`NSMicrophoneUsageDescription`とaudio-input entitlementが必要です。

配布はDeveloper ID署名済みapp・driver・helperを含むpkg、公証、stapleを使います。
HALへの導入には管理者権限が必要で、app/driver/helperは同時に更新します。

Debug版は`SOUNDOCK_DEBUG_DIAGNOSTICS_PATH`指定時だけ非RT timerが統計をJSONLへ保存します。
PCM sampleは保存しません。先頭以外の未読ringのoverrunを配送不良と混同せず、実際に読むringと聴感を照合します。
