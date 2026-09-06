# 実装状況

## 0.1.4修正preview — driver接続の復帰と観測（2026-09-07）

別Macの`0.1.3`診断CSV（20260907-035151、20行、約19.292秒）では、input/tap callbackが
継続して増加する一方、mixed generationは5、fill/write indexは16,384、read indexは0で固定。
overrunは926,208 frames増加した。利用者から、記録中はQuickTimeの新規オーディオ収録で
`Soundock Virtual Device`を選択済みだったと確認した。これは取り込みcallback停止ではなく、
App→Driver ringが消費されていない状態である。CSVにはdriver接続情報がなく、接続失敗・mapping失敗・
HAL入力処理のどれが別Macの直接原因か、また取得sampleが非無音かまでは断定できない。

コード調査と修正:

- driverは初回XPC lookupが`CONNECTION_INVALID`になると永続的に未接続のままだった。
  無効なconnectionを破棄し、非RT queueで1/2/4/8/16/30秒上限の再試行を行う。
- helperのaccepted peerはlistenerのmain queueを継承しないため、app/driverによるgState更新が競合し得た。
  全peerをmain queueへ明示的に揃え、接続、切断、generation更新を直列化する。
- app/driverのlookupをsystem LaunchDaemonへ固定。ユーザー領域の同名helperと別ringを取得する可能性を除く。
- driver切断時はappのmappingもrevokeし、driver再接続時にfresh generationを配布する。
  再接続前に溜まった音声を新driverへ渡さない。停止済み・置換済みconnectionの遅延eventは無視する。
- driverが両mappingの検証・公開を完了したgenerationをhelperへ返し、helperが現在のdriver/世代を照合して
  appへ通知。UIはapp→helper接続とdriverの共有メモリ接続を分ける。
- CSV v5はv4の53列に`driver_ready_generation`を追加した54列。空欄は未確認（旧helper含む）、0は
  接続未完了、正数はdriverの受領済み世代。同じ値の`mixed_generation`と読出し進行を別々に確認する。
  解析器はv4/v5を受け付ける。protocol version 2・ring ABI・UIDは維持し、旧helperは未確認表示となる。

検証:

- 元の0.1.3 driver clientを使い、初回lookupだけを存在しないserviceへ向けるテストで復帰せずタイムアウトすることを再現。
  修正版では匿名XPC listenerと実際の`xpc_shmem`を使い、再接続後のFloat32 sample読出しに成功。
- 再切断時のzero-fill、再接続、無効mapping拒否、retry予約中の停止、旧peer/旧世代/偽app応答の拒否、
  新driverへのfresh ring配布、旧helper時の未確認表示をhost testで確認。
- `build-local.sh`の既存host test、app/driver Debug build、helper/app/driverのad-hoc署名検証に成功。
- app/driver Release buildに成功。環境はXcode 26.1.1 / macOS 26.6.2 / macOS 26.1 SDK / Apple Silicon。

今回の変更を含むDeveloper ID署名pkg、公証、別Macでの実音声、再起動時のHAL接続、Intel/他OS、
長時間動作は未検証。元の0.1.3の公証結果を今回へ流用しない。再導入の合格条件は[RELEASE.md](RELEASE.md)末尾。

## 0.1.3修正候補 — 別Macの無音を調査中

- `0.1.2`の診断CSVはheaderが52列、実データが53列で、最初のappendが必ず失敗していた。
  不足していた`input_safety_offset_frames`を追加。開始直後にも1行を書き込み、
  書込みエラーと停止後の保存先を診断欄に表示する。待ち時間や利用者の操作が原因ではない。
- virtual-input consumerの変更時に音声処理を停止しgenerationを更新するが、XPCの
  `Connected → Connecting → Connected`が1秒pollの間に完了すると、接続enumだけの比較では
  再開処理を呼ばず無音になる不具合を修正。非zero generationの変化も再構成の契機とする。
- 状態観測のhost testで高速reset、低速reset、欠落snapshot、同一generation、
  helper再起動相当のgeneration減少を確認。実Swift CSV writerで53列のデータ行保存を確認。
- Xcode 26.1.1 / macOS 26.6.2 / Apple Siliconでapp/driverのDebug buildとad-hoc署名検証に成功。
- 同環境で既存ring/mixer/realtime/解析host test、app/driver Release build、
  Developer ID署名済み`Soundock-0.1.3.pkg`作成とpkg署名検証に成功。
  展開payloadのapp/driver/helper署名、マイクentitlement、factory symbol、plist/shell構文、
  checksumも確認済み。
- `Soundock-0.1.3.pkg`のApple公証はAccepted（submission:
  `56e29536-6d7c-4c85-90b9-ee7f91b512ef`）。staple、ticket検証、Gatekeeperの
  `Notarized Developer ID`評価、pkg署名検証、staple後のchecksum再生成・照合に成功。
- この変更が報告された別Macの無音を解消するかは未検証。別Mac実録音・Intel/他OSも未検証。
  build/host testの成功を音声到達の証拠として扱わない。

## 現行仕様（2026-09-05）

- `Soundock Virtual Device`は2チャンネルのinput streamだけを公開し、output streamを公開しない
- Monitor output、物理出力の選択・AUHAL再生経路、system/fan-outの現行UI表示を削除
- macOS 14.2+ではglobal process tapでシステム音声を取り込み、アプリ別の対象・除外・代替設定は提供しない
- Core Audio process objectのinput device listとactive input I/Oを照合し、`Soundock Virtual Device`を実際に
  使用中のプロセスだけをglobal tapから自動除外する。Safari Web AppやChromium/Electron helperをbundle IDで
  扱い分けない
- マイクは`None`を含む選択式。`None`はsystemのみ、物理マイク選択時はsystem + micをmixed inputへ加える
- tapまたは除外対象の再構成前にcallbackを停止・drainし、tap ringをresetする。App→Driver ringもcontrol helperの
  generation resetでrevokeしてから新mappingを配布するため、旧generationの音声を継続しない
- Phase 3のcontrol protocol version 2、SPSC ring、zero-fill、停止順序は維持（generation reset commandを追加）
- system audio captureにはmacOS 14.2以降とSystem Audio Recording権限が必要
- app/driverのDebug build、host test、ad-hoc署名検証は成功。Xcode 26.1.1 / macOS 26.1 / Apple Siliconの
  手動導入環境でSystem Audio Recording権限、SafariのYouTube・YouTube Music→Meet、ChatGPT Liveの
  virtual-input consumer自動除外と物理mic変更後の復帰をsmoke確認。長時間、consumer開始・終了時の無音切替、
  他OS/Intel、Developer ID配布は未検証
- Developer ID証明書でapp、driver、control helperを署名し、installer pkg `Soundock-0.1.0.pkg`を作成。
  app/driver/helperとpkgの署名検証、展開後payloadの署名検証に成功
- `Soundock-0.1.0.pkg`のnotarizationはAcceptedとなり、ticketのstapleとGatekeeper評価に成功
- `Soundock-0.1.0.pkg`のapp署名には物理マイク用の`com.apple.security.device.audio-input` entitlementがなく、
  別Macで物理マイクのTCC許可を要求できないことを確認。修正は`0.1.1`として再署名・公証と別Mac実機確認が必要
- `Soundock-0.1.1.pkg`では別Macで物理マイクのTCC許可まで確認したが、QuickTimeへのマイク音・システム音声は
  未到達。入力経路のcallbackとring統計を画面から観測する`0.1.2`を作成して原因を切り分ける
- clean machineでの新規導入・アップグレード・アンインストールは未検証

## Phase 1 — 完了（仕様変更前の履歴）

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

## Phase 2前整理 — 完了（仕様変更前の履歴）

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

## 仕様変更前のPhase 2 — Built-in出力のMVP実機検証完了（履歴）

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
- 48 kHz stereo test toneで左右と速度を確認し、YouTube Musicを10分連続再生して停止、crash、
  明白な周期noiseがないことを確認
- 観測ring fillは約3000〜10000 / 16384 frames、overrunは0
- producer停止中の空ringをidleとして扱う修正後、停止中にunderrunが増加しないことを確認
- app終了・再起動後にgenerationが更新され、古いring内容を再生せず再接続することを確認
- 3.5 mm EarPodsの着脱で、停止・crashなく内蔵出力のスピーカー／ヘッドホン切替に追従することを確認
- 2ch以上の48 kHz物理出力へstereoを渡せるよう、多ch出力を拒否していた事前判定を修正
- 現在44.1 kHzでも48 kHz対応の物理出力は、AUHAL開始前に48 kHzへ自動設定するよう修正
- Studio Display Speakers（8ch、選択前44.1 kHz）を48 kHzへ自動設定し、実音声が再生されることを確認

このコード検証はXcode 26.1.1、macOS 26.6.2、Apple Siliconで実施しました。ASanは同環境で
runtime初期化がmain到達前に停止するため再実行できず、PR #2時点のASan/UBSan結果に今回のendpoint変更を
含むとは扱いません。通常host stressとcallback revoke並行testは成功しています。

2026-09-02にMacBook Air Speakersを物理出力として、Phase 2のBuilt-in出力MVPを実機確認しました。
初回確認で見つかった次の2点は修正後に再検証済みです。

- 初回実機起動でcontrol接続は確認したが、AUHAL output enableのscope指定が逆で
  `kAudioUnitErr_InvalidElement (-10877)`になった。scopeを`Output/element 0`へ修正後、実音声再生を確認済み
- AUHALはproducer停止中もrenderを続けるため、空ring readがidle silenceをunderrunへ数百万frame加算していた。
  完全な空ringはidleとして除外し、partial readだけをunderrunへ数えるよう修正後、停止中に増加しないことを確認済み

次は追加の互換性・性能検証として未実施です。

- 独立したUSB audio deviceの抜き差しと復旧
- 実機でcallback sizeを強制変更する互換性試験（64/128/256/512/1024 frameはホストテスト済み）
- 実測latency
- Developer ID環境でのapp client designated requirement検証（開発版はcode-signing identifierを検査）

coreaudiod、system LaunchDaemon、共有mapping、実音声を含むBuilt-in出力の主要経路は実機検証済みです。
上記の未実施項目とIntel/他macOS/Developer ID条件を検証済みとは扱いません。

実装範囲、順序、合格条件は[Phase 2実装計画](PHASE2_PLAN.md)に固定しています。
Phase 3以降を含む全体の依存順と完了条件は[ロードマップ](ROADMAP.md)を参照してください。

## Phase 3 — 完了

以下のPhase 3記録は仕様変更前の実装・検証履歴です。system/micの個別toggle、mute、会議アプリ除外tapの
記述は現行UI・入力経路の合否判定には使用しません。現行仕様は末尾のPhase 4記録を正とします。

詳細な実装順、非対象範囲、合格条件は[Phase 3実装計画](PHASE3_PLAN.md)に固定しました。
Phase 2の主要経路と着手ゲートは確認済みです。共有ring ABI、generation切替、callback停止順序を
Phase 3でも維持する方針を固定しました。

- control protocolをversion 2へ更新し、Driver→Appのsystem ringとApp→Driverのmixed ringを
  独立したmappingとして同一generationで配布
- App側にmixed ring producer、Driver側にmixed ring consumerを追加
- Driverの`ReadInput`は先に全体をzero-fillし、取得できたframeだけをmixed ringから上書き
- 入力consumer不在中にmixed ringが満杯になった場合、`ReadInput`開始時またはbacklog過多時に古い音声を
  4096 frames（約85 ms）まで破棄し、producer用のheadroomと低遅延を回復する
- 未接続、short read、ABI/generation不一致、接続解除時は未取得部分を無音のまま継続
- 両ringのmapping revokeは新規callbackを閉じ、active callbackをdrainしてからunmap
- ring endpoint、64/128/256/512/1024 frame、両ringの独立性、XPC mappingをホストテスト済み
- app/driver/helperのDebug buildとローカルad-hoc署名検証済み
- system ring読出しとmixed ring書込みのcallback gateを方向別に分離し、物理出力と入力の
  同時callbackが互いをdropしないよう修正
- microphone権限の未決定、許可、拒否、取消を非realtime側で監視し、未許可時は入力経路を開始しない
- 選択UIDを開始直前に再解決し、48 kHz対応のmono/stereo物理入力だけをAUHAL inputへ接続
- AUHAL callbackで事前確保bufferへcaptureし、monoは左右へ複製、stereoは維持してmixed ringへ書込み
- 入力デバイスの生存、sample rate、stream構成変更を監視し、停止・再構成する導線を追加
- system音は共有ringのsingle consumerを物理出力callbackに固定し、App内の独立SPSC ringへ
  fan-outしてmixer callbackへ渡す。共有ringを複数consumerから読まない
- system/micを既定gain `0.5`ずつで加算し、source不足は無音、NaN/Infは0、結果は`[-1, 1]`へclamp
- system/micの有効状態はC atomic maskからcallbackごとにsnapshotし、UI側とのdata raceを避ける
- mixerのsource組み合わせ、欠損frame、alias、NaN/Inf、巨大有限値、clamp、64/128/256/512/1024 frameを
  pure Cホストテスト済み
- GUIからsystemのみ、micのみ、両方、muteを切替でき、設定をUserDefaultsへ保存
- control接続待ち・切断、権限待ち・拒否、入力開始・実行、非対応format、device不在、失敗を区別
- Driver→App、App→Driver、App内fan-out ringのgeneration、fill、underrun、overrunを非realtime timerで表示
- mixed ringはwrite/read indexと、consumer開始時に破棄した古いframeの累積値も表示し、
  backlog回復が実機で動いたかを判別可能
- 同じUID・権限・接続状態のrunning engineは再利用し、選択・device property変更時だけ対象AUHALを再構成
- 不正なcontrol再設定では旧mappingをrevokeし、古いgenerationの音声を継続しない
- Driver `ReadInput`の未接続・empty・short read時zero-fillを共通C関数化し、tailを含むホストテストを追加
- Phase 3主経路の実機手順、観測値、合否、後続へ送る試験を
  [Phase 3実機検証手順](PHASE3_VALIDATION.md)へ固定

実機HALへversion 2 helper/driverをインストールし、Sound設定への入出力表示、マイク権限許可、
QuickTime入力meterの反応と録音、停止・crashがないことを確認済みです。consumer不在中に
16,384 framesまで満杯になったmixed ringは、QuickTime起動時に古い12,288 framesを破棄して
4,096 framesへ回復し、録音中は3,584 framesで安定しました。録音中のoverrun増加は0で、
QuickTime終了後にconsumer不在となると再び満杯になる安全な動作も確認済みです。
systemのみ、microphoneのみ、両方、両方OFFの4組み合わせは、QuickTimeの入力meterと録音音声が
それぞれ期待どおりに切り替わり、使用中のoverrun増加、error、停止、crashがないことを確認済みです。
QuickTimeを開いたままappを終了するとvirtual inputが無音になり、app再起動後はgenerationが
3から4へ更新されました。終了前の古い音声を再生せず、新しい音声供給が復帰することを確認済みです。
システム設定でSoundockのmicrophone権限を取消すとpermission表示がDeniedへ変わってvirtual inputが
無音になり、再許可後はAuthorizedへ戻って古い音声を再生せず供給が復帰することを確認済みです。
一体型のexternal microphone/headphonesを録音中に外すと、crashせずMacBook内蔵マイク／スピーカーへ
自動fallbackしました。再接続した機器はRefreshなしで候補へ戻り、再選択後に録音が復帰しました。
ヘッドホン構成でsystem audioとmicrophoneを約198秒同時録音し、両方の音声、無停止、無crash、
明白な周期noise・音切れ・feedback・再帰loopがないことを確認しました。system fan-out overrunは
増加せず、mixed discardedは8,000 frames増えましたが聴感問題はありませんでした。
10分以上のsoakは未実施で、独立clock drift評価とともにPhase 4へ移管します。
system音のfan-outは物理出力callbackが動作している間だけ供給されます。独立クロック間の長時間drift補正は
Phase 4の対象です。

- Phase 3時点の会議アプリ除外tap試作は、2026-09-04の仕様変更で廃止。以下の実機結果は履歴であり、
  現行のglobal system-audio方式へ適用しない

## Phase 4 — グローバルシステム音声入力と計測契約を実装、実機検証は未実施

[Phase 4実装計画](PHASE4_PLAN.md)と[Phase 4計測・実機検証手順](PHASE4_VALIDATION.md)を追加し、
Phase 3 ABI・generation・停止順序・realtime規約を維持したまま、計測、drift判断、補正、再接続、
音声品質、長時間試験へ進む依存順を固定しました。

Phase 4.2の診断基盤として、input/tap callbackが固定回数のlock-free atomic操作だけで
host/sample time、frame数、callback回数を更新し、非realtime側の1秒timerが既存ring統計、
device timing、engine状態とともにCSVへ保存する実装を追加しました。診断はユーザーが明示的に
開始した場合だけ動作し、音声sampleを保存しません。CSVからgeneration別のfill傾向、実効frame rate、
ppm、予測XRUN時点を再計算する標準ライブラリだけの解析スクリプトとホストテストも追加しました。
画面表示用に取得したring snapshotをCSVでも再利用し、診断ON時にcallback gateとの競合を増やさない構成です。
snapshotのvalidity、source有効状態、mixed consumer動作、再接続回数、切断理由、無音化・復帰時刻も記録します。

現行入力仕様として、macOS 14.2以降では`initStereoGlobalTapButExcludeProcesses:`で通常のシステム再生音を
取得します。Core Audio process objectの`kAudioProcessPropertyIsRunningInput`とinput device listから
`Soundock Virtual Device`を実使用するprocess objectだけを検出して除外するため、Safari Web Appや
Chromium/Electron helperをアプリ設定で扱い分けません。マイクは`None`を含む選択式で、`None`ではtap callbackだけ、
物理mic選択時はtap ringとmicをmixしてApp→Driver ringへ書きます。consumerの開始・終了や選択変更時はcallbackを
停止・drainし、tap ring resetとcontrol helperのgeneration reset/revokeを完了してから新mappingを開始します。

この経路にはmacOS 14.2以降と`NSAudioCaptureUsageDescription`に基づくSystem Audio Recording権限が必要です。
権限がない、またはOSが対象外の場合はsystem音を供給せず、物理micが選択され許可済みならmicのみ、それ以外は無音です。

host testとapp/driver Debug build、ad-hoc署名検証は成功しています。Safari Web Appを含むglobal system音、
System Audio Recording権限、virtual-input consumer自動除外のsmoke実機検証は次のとおりです。

- Xcode 26.1.1 / macOS 26.1 / Apple Siliconで、Debug driver/helperをユーザーが手動導入・再起動後に確認
- `None`選択時、SafariのYouTubeおよびYouTube Music（話し声を含む）がMeetの`Soundock Virtual Device`入力へ届く
- ChatGPT LiveがSoundockを入力に使用中は、ChatGPTの再生音がQuickTime録音およびMeetへ入らない
- ChatGPT Liveの入力を別の物理micへ変更すると、同じ再生音がQuickTime録音およびMeetへ届く

これはCore Audio process object単位の自動除外が働くことを示すsmoke結果です。除外対象processの出力は
feedback防止のため同時に取り込まれません。長時間、consumer開始・終了の切替中に旧音声が出ないこと、
output stream非公開の実機確認、他OS/Intel、Developer ID配布は未実施です。

realtime observerと解析器のホストテスト、Soundock app targetのDebug buildは成功しています。
以下の実機CSV記録はoutput streamとMonitor outputが存在した仕様変更前のbuildによる参考履歴です。
2026-09-04にBuilt-in microphone/speakersで約17秒の診断CSVを実機生成し、48 kHz / 512-frameの
device timing、input/output callback counter、timestamp validityが保存されることを確認しました。
virtual input consumer不在は`mixed_consumer_active=0`として通常稼働区間から除外され、満杯のmixed ringと
増加するdropをclock driftへ誤分類しませんでした。続いてQuickTimeの入力meter待機をconsumerとして
約27秒収集し、mixed fill 3,584〜4,096 frames、区間内overrun/underrun/discarded増分0を確認しました。
短時間集計ではproducer/consumer差約389 ppm、fill傾向約196 frames/minを取得できましたが、開始・停止境界と
callback量子化の影響が大きいためdrift判定には使用しません。さらにmacOS出力をSoundockへ設定し、
QuickTime録音中に10秒の48 kHz stereo既知音源を再生しました。約54秒の有効区間でmixed fillは
3,584〜4,096 frames、区間内XRUN/discard増分0、短時間rate差は約-197 ppmでした。これらの短時間値は
`--warmup-seconds 0`で算出し、drift判断には使用しません。試験後はmacOS出力を
MacBook Air Speakersへ復元済みです。

同日にBuilt-in microphone/speakers、48 kHz、512 frames、generation 14で本人利用開始前の診断を実施しました。
CSV全体706.8秒、標準60秒warm-up後646.3秒の連続区間を保存し、5秒超のsample欠落はありませんでした。
system fillは2,560〜3,584 frames、mixed fillは1,024〜2,048 framesで、rate差はそれぞれ+16.5 ppm、
-16.5 ppmでした。warm-up後のsystem/mixed/fan-outでXRUN/discard区間内増分は0、session/generationは固定され、
Soundock、QuickTime、controlの停止・crashはありませんでした。計測面の本人利用開始ゲートは合格です。
12分20秒の録音を聴感確認し、明白な音切れ、feedback、再帰loopがないことを確認したため、本人利用開始ゲートは合格です。
±16.5 ppmと反対方向のfill傾向は継続観測対象ですが、単一の10分試験だけで
ASRCを実装せず、本人利用で再現した場合に補正を検討します。診断ON/OFF比較、製品品質の再接続は未検証です。

引き続き未実装:

- 非同期サンプルレート変換とクロックドリフト制御
- 音量、ミュート、メーター、再接続、抜き差し、スリープ復帰
- AEC/feedback安全策、遅延・XRUN・長時間ドリフトの自動テスト
- reconnect診断の実機状態遷移と復帰時間の検証
