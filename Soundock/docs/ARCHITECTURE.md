# Soundockの構成

現行のv0.3.0は、全利用アプリへ同じ音声を渡す共通mixです。現在の機能と確認結果は[STATUS](STATUS.md)にあります。

## 音声と制御の経路

```text
Soundock入力を実使用中のprocessの再生音 ─ 包含process tap ─┐
                                                        ├─ 共通mix ─ 共有ring ─ cycle単位の複製 ─ 仮想入力
選択した物理マイク ───────────────────── AUHAL ──────────┘

Soundock.app ── XPC/Mach ── system control helper ── XPC/Mach ── SoundockDriver.driver
```

仮想入力はAudioServerPlugInとして公開します。process tapは通常の出力先を変えずに再生音を取得するためのもので、
仮想入力の代替ではありません。音声は共有メモリ上のSPSCリングで渡し、XPCは接続・認証・世代・mappingの制御に使います。
これにより音声callbackがIPC応答を待たずに動作します。

## appの取得とmix

- 物理入力を列挙してUIDで選択を保存する。Soundock自身、Virtual device、Aggregate deviceは候補から除外する。
- driverが知らせるactive clientのPIDをprocess objectへ解決し、重複PIDをまとめて1本のprivate stereo tapに含める。
- 0 processではtapを作らない。1 processでも自身の再生音を含める。
- マイクが「なし」ならtap callbackが共通mixを直接全client ringへ書く。
- マイク選択時はtapがローカルSPSCへ書き、AUHAL callbackがマイクとmixして全client ringへ書く。producerは1つ。
- 48 kHz stereo Float32に正規化し、system全体とmicにそれぞれ既定gain 0.5を1回適用する。
  非有限値を0にし、最終sampleを[-1, 1]へclampする。

process解決・tap・allocation・mappingの準備失敗時はmic配送gateも開きません。
入力と再生が別processの場合の関連付けは推測せず、同一ブラウザ音声process内のタブは分離しません。
通常の出力先は変更せず、仮想出力・mic monitoring・対象アプリ選択UIは持ちません。

## driverの配送

- 入力専用deviceと1本のstreamを公開する。48 kHz、2 ch、interleaved Float32 PCM、1 frame/packet。
- `AddDeviceClient`でclient ID・PID・incarnationを登録し、`StartIO`または実際の`ProcessInput`でactiveと判断する。
  終了processの残留登録は非RT control queueでPIDとprocess start時刻から掃除する。
- `ReadInput`は無音化し、out-of-place `ProcessInput`のsecondary bufferへ共通PCMを返す。
- `mIOCycleCounter`ごとにbank先頭ringを1回読み、事前確保cacheから全clientへ同じblockを複製する。
  client IDは利用者の追跡に使い、PCMの選択に使わない。
- 未接続、未知client、準備中、ABI/generation不一致、underrunでは無音化する。

client別にread位置を切り替えると音が不連続になり、callbackごとにringを進めると音声を取り合います。
現在のcycle単位複製を維持します。単一streamでclient別PCMを返す方式は実機で不成立だったため採用していません。
自己音が共通mixに含まれることと、相手へechoが届くことは別で、後者は各アプリの処理にも依存します。

## 共有メモリとcallbackの寿命

protocol/bank ABIはv3、最大64 client、各ringは16384 stereo framesです。helperは認証済みdriverのsnapshotから
新しいbankを作り、appとdriverに同じ`xpc_shmem`を渡します。driverは自身のregistryと照合してから公開します。
全ringへ同一PCMを書きますが、通常の配送で読むのは先頭ringだけです。残りは現行ABIの一部として保持します。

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
| 表示名 | `Soundock Virtual Device` | `Soundock Dev Virtual Device` |
| Mach service | `com.kskwtnk.soundock.driver-control` | `com.kskwtnk.soundock.driver-control.dev` |

配布版のBox UIDは`com.kskwtnk.soundock.box`、Model UIDは`com.kskwtnk.soundock.device-model`です。
Debug版はBox UID・Model UID・factory UUIDも別で、配布版の権限や導入先と分離しています。
Apple定義のAudioServerPlugIn Type UUIDは共通です。識別子を変更すると保存状態やデバイス同一性に影響します。

## 権限・配布・診断

appのdeployment targetはmacOS 13.0、driverは12.0ですが、現行のprocess tap経路はmacOS 14.2以降を使います。
System Audio Recording許可と`NSAudioCaptureUsageDescription`、物理micにはMicrophone許可、
`NSMicrophoneUsageDescription`とaudio-input entitlementが必要です。

配布はDeveloper ID署名済みapp・driver・helperを含むpkg、公証、stapleを使います。
HALへの導入には管理者権限が必要で、app/driver/helperは同時に更新します。

Debug版は`SOUNDOCK_DEBUG_DIAGNOSTICS_PATH`指定時だけ非RT timerが統計をJSONLへ保存します。
PCM sampleは保存しません。先頭以外の未読ringのoverrunを配送不良と混同せず、実際に読むringと聴感を照合します。
