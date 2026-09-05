# Phase 4 実装計画

更新日: 2026-09-04

## 目的

Phase 3で固定した制御・リング基盤を維持しながら、入力専用デバイスでまず開発者本人が日常の会議で使い始められる
品質へ進めます。その後、社内の少人数へ共有し、利用実績と問題報告を蓄積してからOSS公開を
判断します。正式な商用リリースを前提とした全環境・長時間の網羅検証は、個人利用開始を妨げる
必須条件にしません。

補正方式は先に決めず、ring fill、frame index、XRUN、host/sample timeを同じ時系列で測定した
結果から選びます。通常利用で再現しないリスクに対する機能を先回りで実装せず、問題が観測された
経路だけを修正します。

## 現行の入力仕様（2026-09-05変更）

Soundockはglobal process tapでシステム全体の再生音を取得します。アプリごとの対象・除外・代替設定は持ちません。
macOS 14.2以降では`initStereoGlobalTapButExcludeProcesses:`へ、Core Audio process objectが
`Soundock Virtual Device`を入力として実際に使用中であることを確認できたprocessだけを渡します。
物理マイクは`None`を含む選択式です。`None`ではtap callbackだけがinput ringへ書き、選択時はtap ringと
micをmixします。除外対象またはマイク選択の変化ではtap callbackをdrainし、tap ringとApp→Driver ringを
new generationへ切り替えて古い音声を再生しません。System audio captureにはmacOS 14.2以降とSystem Audio Recording権限が必要です。
Soundock Virtual Deviceはinput streamだけを公開し、仮想出力とMonitor output経路は持ちません。

## 想定する公開段階

### A. 本人利用（最優先）

- Built-inまたは普段使う1構成で、global system audioと必要なmicを同時に10分以上virtual inputへ供給できる
- 停止・crash・明白な音切れ・feedback・再帰loopがない
- 診断CSVを必要時だけ取得でき、問題発生時に状態を持ち帰れる
- app再起動または機器の再選択で安全に復帰できる

この条件を満たしたら、未検証項目を明記したうえで日常利用を開始します。8時間試験、USB、
sleep/wake、全macOS対応は本人利用の開始条件ではありません。

### B. 社内の少人数への共有

- 本人利用で複数回の会議または合計1時間以上の利用実績がある
- 利用するMac・機器で導入、入力選択、問題時の復旧手順が短く説明されている
- crash、音声停止、相手へ意図しない音を送る問題が残っていない
- 診断ファイルの内容と共有時のプライバシー注意が説明されている

人数を限定し、未検証環境では試用版として扱います。全員の機器構成を事前に網羅しません。

### C. OSS公開

- ライセンス、ビルド、手動導入・削除、既知の制約、診断方法が公開可能な状態である
- 社内試用で見つかった重大問題が解消されている
- 対応済み環境と未検証環境を区別して記載する

Developer ID、pkg、notarization、Intel Mac、複数macOS、8時間soakはOSS公開の絶対条件ではなく、
必要性と協力可能な試験環境に応じて個別に進めます。

## 着手ゲートと固定事項

- Phase 3の共有ring ABI、control protocol version 2、generationの意味を変更しない
- mappingはcallbackを閉じ、active callbackをdrainし、公開参照を外してからunmapする
- Driver `ReadInput`の先行zero-fillと、切断・不一致時の安全な無音化を維持する
- callbackではallocation、lock、ログ、同期IPC、HAL操作、converter生成破棄を行わない
- Phase 3のmic経路、権限取消・復帰、generation、停止順序、zero-fillを回帰対象とする
- `None`/物理mic選択、virtual input consumerの開始・終了、System Audio Recording権限の変化を回帰対象とする
- ASanはmacOS 26.6.2 / Xcode 26.1.1でmain到達前に停止するため、利用可能な合格証跡に含めない

## 依存順

```text
4.1 計測契約とsoak手順
  -> 4.2 非RT診断収集
  -> 4.3 普段使うBuilt-in構成で10分確認
  -> 本人利用を開始
  -> 4.4 観測された場合だけdrift補正/ASRC
  -> 4.5 本人利用で必要なreconnectと音声操作
  -> 社内少人数へ共有
  -> 4.6 利用報告に基づく品質改善
  -> 4.7 OSS公開準備
```

各単位は前段の観測値または再現手順を入力とします。本人利用開始後も診断可能な状態を維持し、
実利用で問題が出た場合は再現条件を次の実装単位へ戻します。

## 実装単位

### 4.1 計測契約とsoak手順（最初の実装単位）

- [Phase 4検証手順](PHASE4_VALIDATION.md)に前提、操作、観測項目、合否、記録形式を固定する
- ringごとにgeneration、fill、write/read index、underrun、overrun、discardedを1秒間隔で記録する
- input engine/tap状態、選択device UID、nominal sample rate、buffer size、latency、safety offsetも同じ時系列へ載せる
- input/tap callbackのhost time、sample time、frame数、callback回数をatomic snapshotとして観測する
- generation変更とcounter resetをdriftとして誤集計しない規則を固定する
- 10分試験は計測出力を保存・解析できる4.2完了後にだけ実施する

合格条件:

1. 何を実行し、何を記録し、どの値なら合格かがユーザー操作前に一意である
2. idle、consumer不在、generation変更を通常稼働中のXRUNやdriftと区別できる
3. Phase 3 ABI、callback、停止順序に変更がない

### 4.2 非RT診断収集

- 既存atomic snapshotを1 Hzで読み、CSVまたは同等の機械可読形式へ保存する
- callbackからファイルI/OやUI更新を行わず、収集開始・停止・保存失敗を非RT側で扱う
- fillのmin/max/平均/p95、counter差分、write/read実効frame rate、線形傾向、rate差のppm、
  現在の傾きが続いた場合の予測XRUN時点をsession/generation単位で集計する
- reconnect回数と無音化から復帰までの時間を記録する
- global tap経路とmixed input経路を別ringとして識別する

合格条件:

1. 短時間sampleを欠落時刻込みで保存し、同じ入力から再計算できる。10分保存は4.3で確認する
2. generation切替を跨いでもindex差分がoverflowせず、sessionが分割される
3. 収集ON/OFFでhost testと通常callbackのXRUN結果が変わらない

実装状況（2026-09-04）:

- callbackのhost/sample time、frame数、回数をlock-free atomic snapshotへ記録
- 既存ring統計、device timing、engine状態とともに明示開始時だけ1 HzのCSVへ保存
- snapshot validity、source/consumer状態、再接続回数、切断理由、無音化・復帰時刻をCSVへ保存
- UI用ring snapshotを再利用し、診断ONによるcallback gate競合を追加しない
- generation/gap/counter resetで区間を分け、warm-up後のfill統計、rate、ppm、予測XRUN時点をJSON集計
- observerと解析器のhost test、app targetのDebug buildは成功
- 短時間の実機CSVとconsumer有無の分類は確認済み
- Built-in構成の10分収集は確認済み
- 診断ON/OFF比較、reconnect回数・理由・復帰時間は未検証

### 4.2a グローバルシステム音声入力

- global tapがSafari Web Appを含むシステム再生音を入力へ加える
- マイクは`None`または物理micを選び、system-onlyまたはsystem + micをmixed ringへ供給する
- Core Audio process objectのactive inputとdevice listから、virtual inputを実使用するprocessだけを自動除外する
- process tapの開始・停止・再構成、process object解決、HAL操作は非realtime側だけで行う
- virtual input consumerの開始・終了でtap callbackをdrainし、両ringをnew generationへ再構成する

合格条件:

1. global tapへ実使用中のvirtual-input consumer processだけが渡され、bundle ID例外を使わない
2. `None`でsystem-only、物理mic選択でsystem + micを供給できる
3. consumer開始・終了時にtap ringおよびmixed ringの古い音声が再生されない
4. callbackにallocation、lock、ログ、同期IPC、HAL操作、converter生成破棄がない

実装状況（2026-09-05）:

- C tap層を`initStereoGlobalTapButExcludeProcesses:`へ変更
- UIから対象・除外・代替アプリの選択を除去し、マイクを`None`を含む選択式へ変更
- Core Audio process objectのactive input/device listを1秒timerで非RT監視し、virtual-input consumerの変化で再構成
- tap停止後にtap ringをresetし、control helperへgeneration resetを要求してApp→Driver ringも新mappingへ切替
- app/driverのDebug build、主要host test、ad-hoc署名検証は成功。System Audio Recording権限、global音声、
  Safari Web App、consumer自動除外のsmoke実機検証をXcode 26.1.1 / macOS 26.1 / Apple Siliconで実施。
  SafariのYouTube・YouTube Music→Meetを確認し、ChatGPT LiveがSoundockを入力に使用中は除外され、
  別micへ変更後に再び取り込まれることを確認。長時間と切替中の旧音声不在は未検証

### 4.3 本人利用開始前の10分確認

- 普段使うBuilt-in入力構成で、global system audioと必要なmicを同時に10分以上使用する
- mixed ringとtap ringについてfill傾向とproducer/consumer実効rate差を測る
- 固定4096-frameへのbacklog trimとconsumer不在時のdiscardを通常稼働中のclock差から分離する
- 停止・crash、明白な音切れ、feedback、再帰loopがないことを確認する
- global tap、USB、latencyは本人がその構成を使う直前、または問題調査で必要になった時に測る

判定は「音が途切れなかった」だけで行いません。fillの傾き、XRUN、discarded、実効rate差を残し、
短時間の揺れと継続的な発散を区別します。10分で明確な発散がなく本人利用にも問題がなければ、
補正を先送りして利用を開始します。補正不要とは断定しません。

仕様変更前の実測結果（2026-09-04、除外tap方式）:

以下は廃止した除外方式の結果であり、現行のglobal system-audio方式の実機検証結果ではありません。
現行方式では同じ10分試験を再実施する必要があります。

- Built-in mic/speakers、48 kHz、512 frames、system/mic ON、generation 14固定
- CSV全体706.8秒、標準60秒warm-up後646.3秒（約10分46秒）、5秒超のsample欠落なし
- system fill 2,560〜3,584 frames、傾向+40.4 frames/min、producer/consumer差+16.5 ppm
- mixed fill 1,024〜2,048 frames、傾向-40.2 frames/min、producer/consumer差-16.5 ppm
- warm-up後のmixed/tap ringでunderrun、overrun、discardedの区間内増分0
- Soundock、QuickTime、controlの停止・crashなし
- 12分20秒の録音を聴感確認し、明白な音切れ、feedback、再帰loopなし

本人利用開始ゲートは合格です。±16.5 ppmと反対方向のfill傾向は継続観測対象ですが、
単一の10分試験だけでASRCを実装する決定材料にはしません。本人利用中に同じ傾向、XRUN、音切れが
再現した場合に4.4へ進みます。

### 4.4 drift補正 / ASRC

- 実測で発散したclock境界だけにelastic bufferと補正を入れる
- fill中央を目標とし、host/sample timeとfill errorから小さく連続したratioを求める
- converterと作業bufferは非RT側で構築・事前確保し、callbackではbounded処理だけを行う
- ratio上限、lock範囲、異常時の無音化、再同期条件をホストテストで固定する
- 突発的なsample drop/duplicateを通常の補正手段にしない

方式は4.3の結果を受け、AudioConverterまたは高品質polyphase ASRCから選択します。

### 4.5 本人利用で必要なreconnectと音声操作

- 切断時の即時無音化と、利用可能になった後の再構成・fade-inを別状態として扱う
- default route変更で保存済み明示選択を勝手に上書きしない
- device UID再解決、generation更新、古いring破棄、再試行backoff、再接続回数を検証する
- まずapp/helper再起動と、本人が普段使う機器の抜き差しを対象にする
- USB、sleep/wake、default route変更は実際に使う構成または問題報告があった場合に追加する
- system/mic muteと基本gainを優先し、meter、fade、limiterは操作上必要になった順に追加する

### 4.6 利用報告に基づく品質改善

- 本人・社内試用で再現した問題を、影響と頻度の高い順に修正する
- 必要になったsystem/mic gain、mute、meter、短いfade、limiterを追加する
- control値はatomic snapshotでcallbackへ渡し、急変をsample単位またはblock内で平滑化する
- meterはcallback側でboundedな数値集計だけを行い、表示更新は非RT側で行う
- 仮想出力とmic monitoringは今回の構成に含めない
- 利用実績のないBluetooth/AirPlay、任意sample rate、2ch超micは先取りしない

### 4.7 OSS公開準備

- README、導入・削除、既知の制約、診断共有時の注意、ライセンス表示を整える
- 再現可能なhost testと普段使う構成の実機結果を公開する
- 未検証のOS、Mac、機器を明示し、対応済みと推定しない
- feedback対策、AEC、tap helper追従、長時間・他環境試験はissueまたは後続計画として分離できる
- 8時間soakは常時利用や商用品質を主張する段階で必要性を再評価する

## 今必要な作業

- 普段使うBuilt-in構成で、`None`/物理mic選択とglobal system audioを10分確認する
- 収集中のfill、XRUN、discarded、実効rate差を解析する
- 結果と既知の制約を記録し、本人利用を開始する
- 本人利用で再現した重大問題だけを優先して修正する

## 後回し可能な作業

- ASRC/drift補正（10分または実利用で継続的な発散を確認した場合だけ）
- USB、Bluetooth/AirPlay、任意sample rate、2ch超mic
- sleep/wake、default route変更、未選択helper process追従
- gain/meter/fade/limiterのうち本人利用で困っていない操作
- AEC、feedback detector、8時間soak

これらは未検証または未実装として残しますが、本人利用開始を妨げません。社内共有前には、共有相手が
実際に使う構成に関係する項目だけを再評価します。

## 今回の対象外

- 商用配布を前提としたDeveloper ID署名、pkg、notarization、Gatekeeper、clean machine配布試験
- 利用予定のないIntel Macと他macOSの網羅的な互換性試験
- Mac App Store向けの別製品構成
- driver/control protocol/ring ABIの互換性移行

OSS公開時も、これらを完了済みと見せず既知の制約として明記します。
