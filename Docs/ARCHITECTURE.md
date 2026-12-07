# Soundockの構成

## 音声と制御の経路

```text
対象アプリの再生音 ─ 入力ごとのprocess tap ─ ring ─┐
                                                   ├─ 入力ごとのmix ─ 共有ring ─ cycle単位の複製 ─ 仮想入力
選択した物理マイク ─ AUHAL ─ native-rate ring ─ 48 kHz変換 ─┘

Soundock.app ─ XPC/Mach ─ system control helper ─ XPC/Mach ─ SoundockDriver.driver
```

仮想入力はAudioServerPlugInとして公開し、process tapで通常の出力先を変えずに再生音を取得します。
音声は共有メモリ上のSPSCリングで渡し、XPCは接続・認証・世代・mappingの制御に使います。
これにより音声callbackがIPC応答を待たずに動作します。

## appの取得とmix

- 物理入力を列挙してUIDで選択を保存する
  - Soundock自身、Virtual device、Aggregate deviceは候補から除外する
- active clientのPIDと再生processを実行中アプリのbundleに対応付け、入力ごとにその入力を使用するアプリ自身の再生音を除外する
- 「すべてのシステム音」では対応付けられた再生中アプリを対象とし、「Soundockを入力にしているものだけ」ではいずれかのSoundock入力を使うアプリに限定する
- 対応付けできない再生processは取り込まず、clientの所有者が不明な場合は安全のため再生音をすべて除外して警告する
- 利用中の入力がない場合はtapを作らず、利用中の各入力には選択したマイクと対象の再生音をmixする
- 入力ごとに対象processをまとめたtapを作り、事前確保SPSCへ書く
- AUHAL callbackは物理マイクの実際のサンプルレートで取得し、monoをstereoへ揃えて別の事前確保SPSCへ書く
  - 非RTの専用queueで`AVAudioConverter`により48 kHzへ変換し、各入力の再生音とmixする
  - 物理マイクのサンプルレートは変更しない。converterとbufferは取得開始前に準備し、停止時はAUHALと変換workerをdrainしてから経路を破棄する
- 48 kHz stereo Float32に正規化し、system全体とmicにそれぞれ既定gain 0.5を1回適用する
  - 非有限値を0にし、最終sampleを[-1, 1]へclampする

Swiftの`AudioRouteController`は選択・generation・process構成をまとめて保持し、マイク取得とObjCのcapture graphを直列queueで管理します。
ObjCのgraphは入力ごとのtap・ring・mix buffer・lifetime gateを直接所有し、mixerは各音源に固定gain 0.5を適用します。
`RouterViewModel`は取得状態のsnapshotをメニューへ反映し、HAL通知の登録と解除は`AudioPropertyListener`が管理します。

経路の作成・開始・停止・破棄はUIとは別の直列queueで実行します。
設定中の通知は最新の選択へまとめ、古い結果をUIへ反映しません。
マイクの形式確認とAUHAL・converterの準備はtap作成前に行います。同じ入力形式の恒久的な失敗は、mappingの世代変更や内部デバイスの変更通知では再試行しません。HALの一時的な失敗は2秒以上間隔を空けて最大3回試し、入力の識別・形式・接続状態の変更、またはユーザーによる再選択で再判定します。
音源または稼働中のtapの構成が変わる場合は、古い音声用bankを1回無効化し、新しいgenerationを受け取ってから再開します。

tap・allocation・mappingの準備失敗時はmicだけの継続を保証しません。
bundleで対応付けられないprocessは推測せず、同一ブラウザ音声process内のタブは分離しません。
マイクと再生音はhost時刻による同期やclock drift補正を行いません。
通常の出力先は変更せず、仮想出力・mic monitoring・対象アプリ選択UIは持ちません。

## driverから入力へ音声を渡す仕組み

- 初期状態で1台の入力専用deviceを公開し、利用者が入力を追加できる
  - 各deviceは1本のstreamを持ち、入力は最大16台
  - 48 kHz、2 ch、interleaved Float32 PCM、1 frame/packet
- 追加した入力は番号の大きい順に削除できる
  - 最後の1台と音声入出力が動作中の入力は削除しない
  - 未使用のclient登録は削除を妨げず、削除後の登録解除も受け付ける
  - 削除した入力の状態はcallbackの安全のためdriver終了まで保持し、再追加時は同じUIDを使う
- `AddDeviceClient`でclient ID・PID・incarnationを登録し、`StartIO`または実際の`ProcessInput`でactiveと判断する
  - 終了processの残留登録は非RT control queueでPIDとprocess start時刻から掃除する
- `ReadInput`は無音化し、out-of-place `ProcessInput`のsecondary bufferへそのdeviceのPCMを返す
- `mIOCycleCounter`ごとにbank先頭ringから必要な範囲を一度だけ読み、事前確保cacheから全clientへ同じ位置のPCMを複製する
  - 同じcycle内の分割呼出しではclientごとの位置を進め、cacheの不足分だけを追加で読む
  - client IDは利用者の追跡に使い、PCMの選択に使わない
- clock・client registry・cycle cacheはdevice単位の状態にまとめる
- 未接続、未知client、準備中、ABI/generation不一致、underrunでは無音化する

HALプロパティはobject種別とselectorの定義を共有し、存在確認・書込み可否・サイズ・値の取得を行います。
公開するBox・device・stream・入力音量・入力ミュートと、その識別子・通知・設定の挙動を維持します。

## 共有メモリとcallbackの寿命

制御protocolはv6、bank ABIはv3、最大64 client、各ringは16384 stereo framesです。
配布用helperはappの初回メッセージの送信元を検証し、配布用appの識別子と同じチームのDeveloper ID Application署名を要求します。
以降のメッセージにも同じ署名要件をXPC接続に適用します。
開発用helperは開発版の識別子を要求し、ad-hoc署名を許可します。
helperは認証済みdriverのsnapshotから新しいbankを作り、appとdriverに同じ`xpc_shmem`を渡します。
driverは自身のregistryと照合してから公開します。
通常は先頭ringだけにPCMを書き、そのringを読みます。
ABI v3の残りのringは確保しますが、通常は読み書きしません。

アプリとdriverはそれぞれ1本の制御接続を共有し、内部device keyごとに独立したbankを持ちます。
いずれかの接続やclient rosterが変わる場合は、他の入力先の音源選択にも影響するため全bankを無効化してから再作成します。
内部device keyはHAL object IDや永続device UIDではありません。
driverが対象deviceの完全な一覧を通知し、一覧に含まれる全deviceの登録とrosterが揃うまで音声の処理を再開しません。
helperは一覧をappへ通知し、全deviceのbankを1通のconfigureで各接続に渡します。
appのdeviceごとの状態は単一の制御queueで管理します。
同じ再作成で発行したbankは共通generationを持ち、appは一覧とgenerationを照合して不完全なsnapshotを拒否します。
処理中に失効したbankは破棄し、次のgenerationを待ちます。
不正なdevice一覧を受け取った場合はdriver接続が切れるまで無音にします。

client/process変更時はbankを無効化し、新しいcallback参照を閉じ、既存参照を非RT側でdrainしてからunmapします。
新generationの空ringへ切り替える間は短い無音を許容し、古い音声を再生しません。
cacheはdevice start/stop時のepochとgenerationを照合します。

mappingのlifetime gateは参照countであり、別clientの同時callbackを排他しません。
同じringやcycle cacheへの再入だけはone-shot atomic gateで無音化し、待機しません。
閉鎖後に到着した失敗callbackの参照countは、再公開時に消去せず完了を待てる状態に保ちます。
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
| 表示名（1台） | `Soundock` | `Soundock Dev` |
| 表示名（2台以上） | `Soundock 1`、`Soundock 2`、… | `Soundock Dev 1`、`Soundock Dev 2`、… |
| Mach service | `com.kskwtnk.soundock.driver-control` | `com.kskwtnk.soundock.driver-control.dev` |

配布版のBox UIDは`com.kskwtnk.soundock.box`、Model UIDは`com.kskwtnk.soundock.device-model`です。
Debug版はBox UID・Model UID・factory UUIDも別で、配布版の権限や導入先と分離しています。
Apple定義のAudioServerPlugIn Type UUIDは共通です。
識別子を変更すると保存状態やデバイス同一性に影響します。
先頭deviceのUIDは従来どおりで、追加deviceはそれぞれ`.2`、`.3`のような接尾辞を持ちます。
入力数はdriverの保存領域に記録し、再起動時に復元します。
保存値がない場合と読めない場合は1台で公開します。

## 権限・配布

appのdeployment targetはmacOS 13.0、driverは12.0ですが、現行のprocess tap経路はmacOS 14.2以降を使います。
System Audio Recording許可と`NSAudioCaptureUsageDescription`、物理micにはMicrophone許可、`NSMicrophoneUsageDescription`とaudio-input entitlementが必要です。

配布はDeveloper ID署名済みapp・driver・helperを含むpkg、公証、stapleを使います。
HALへの導入には管理者権限が必要で、app/driver/helperは同時に更新します。
