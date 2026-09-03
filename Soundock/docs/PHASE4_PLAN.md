# Phase 4 実装計画

更新日: 2026-09-03

## 目的

Phase 3で固定した双方向音声経路を維持しながら、独立した物理入力・物理出力・仮想デバイスの
クロック差を測定し、長時間利用、切断、sleep/wakeでも音声停止や古い音声の再生を起こさない
製品品質へ進めます。補正方式は先に決めず、ring fill、frame index、XRUN、host/sample timeを
同じ時系列で測定した結果から選びます。

## 着手ゲートと固定事項

- Phase 3の共有ring ABI、control protocol version 2、generationの意味を変更しない
- mappingはcallbackを閉じ、active callbackをdrainし、公開参照を外してからunmapする
- Driver `ReadInput`の先行zero-fillと、切断・不一致時の安全な無音化を維持する
- callbackではallocation、lock、ログ、同期IPC、HAL操作、converter生成破棄を行わない
- Phase 3の4 source組み合わせ、権限取消・復帰、会議アプリ除外tapを回帰対象とする
- ASanはmacOS 26.6.2 / Xcode 26.1.1でmain到達前に停止するため、利用可能な合格証跡に含めない

## 依存順

```text
4.1 計測契約とsoak手順
  -> 4.2 非RT診断収集
  -> 4.3 Built-in/USBでdrift実測
  -> 4.4 必要な経路だけdrift補正/ASRC
  -> 4.5 reconnect・hot-plug・sleep/wake
  -> 4.6 gain・mute・meter・fade・limiter
  -> 4.7 feedback安全策とtap helper追従
  -> 4.8 8時間soakとPhase 3回帰
```

各単位は前段の観測値または再現手順を入力とします。配布作業と他OS/Intel互換性は音声経路の
変更へ混ぜず、Release readinessで扱います。

## 実装単位

### 4.1 計測契約とsoak手順（最初の実装単位）

- [Phase 4検証手順](PHASE4_VALIDATION.md)に前提、操作、観測項目、合否、記録形式を固定する
- ringごとにgeneration、fill、write/read index、underrun、overrun、discardedを1秒間隔で記録する
- engine/tap状態、選択device UID、nominal sample rate、buffer size、latency、safety offsetも同じ時系列へ載せる
- input/output/tap callbackのhost time、sample time、frame数、callback回数をatomic snapshotとして観測する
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
- tap経路は主経路と別ringとして識別する

合格条件:

1. 10分以上のsampleを欠落時刻込みで保存し、同じ入力から再計算できる
2. generation切替を跨いでもindex差分がoverflowせず、sessionが分割される
3. 収集ON/OFFでhost testと通常callbackのXRUN結果が変わらない

実装状況（2026-09-03）:

- callbackのhost/sample time、frame数、回数をlock-free atomic snapshotへ記録
- 既存ring統計、device timing、engine状態とともに明示開始時だけ1 HzのCSVへ保存
- snapshot validity、source/consumer状態、再接続回数、切断理由、無音化・復帰時刻をCSVへ保存
- UI用ring snapshotを再利用し、診断ONによるcallback gate競合を追加しない
- generation/gap/counter resetで区間を分け、warm-up後のfill統計、rate、ppm、予測XRUN時点をJSON集計
- observerと解析器のhost test、app targetのDebug buildは成功
- 実機CSV、10分収集、診断ON/OFF比較、reconnect回数・理由・復帰時間は未検証

### 4.3 driftとlatencyの実測

- Built-in入出力を必須、独立USB audio deviceを利用可能な場合の必須追加条件とする
- system、mic、mixed、tapの各ringについてfill傾向とproducer/consumer実効rate差を測る
- 固定4096-frameへのbacklog trimとconsumer不在時のdiscardを通常稼働中のclock差から分離する
- tap開始からvirtual input到達までの遅延を識別可能な信号で測る
- 10分以上の入力soak後、ASRC設計判断に必要なら1時間以上へ延長する

判定は「音が途切れなかった」だけで行いません。fillの傾き、XRUN、discarded、実効rate差を残し、
8時間へ外挿した発散量と実測値を分けて記録します。

### 4.4 drift補正 / ASRC

- 実測で発散したclock境界だけにelastic bufferと補正を入れる
- fill中央を目標とし、host/sample timeとfill errorから小さく連続したratioを求める
- converterと作業bufferは非RT側で構築・事前確保し、callbackではbounded処理だけを行う
- ratio上限、lock範囲、異常時の無音化、再同期条件をホストテストで固定する
- 突発的なsample drop/duplicateを通常の補正手段にしない

方式は4.3の結果を受け、AudioConverterまたは高品質polyphase ASRCから選択します。

### 4.5 reconnect、hot-plug、sleep/wake

- 切断時の即時無音化と、利用可能になった後の再構成・fade-inを別状態として扱う
- default route変更で保存済み明示選択を勝手に上書きしない
- device UID再解決、generation更新、古いring破棄、再試行backoff、再接続回数を検証する
- Built-inと独立USBの抜き差し、sleep/wake、app/helper再起動を個別に試す

### 4.6 音量と音声品質

- system/mic gain、mute、meter、短いfade、limiterを順に追加する
- control値はatomic snapshotでcallbackへ渡し、急変をsample単位またはblock内で平滑化する
- meterはcallback側でboundedな数値集計だけを行い、表示更新は非RT側で行う
- mic monitoringは既定OFFを維持する

### 4.7 feedback安全策とtap helper追従

- speaker利用時の警告を先に提供し、AECだけをエコー防止保証にしない
- feedback detectorと緊急mic muteは誤検知・復帰条件を測定してから有効化する
- VoiceProcessingIO/AECは正しいfar-end referenceを与えられる場合だけ評価する
- 別bundle IDのhelper追従はtapの除外集合再構成として主経路から分離する

### 4.8 完了検証

- Built-inと独立USBで8時間連続試験を行う
- warm-up後XRUN 0、停止・crashなし、fill p95が容量25〜75%を初期基準とする
- 推奨bufferでBuilt-in/USB monitor latency 50 ms未満を初期基準とする
- Phase 3の4 source、権限、generation、会議アプリ除外tapを回帰する
- realtime callbackのコードレビューと負荷試験を行う

USB機器が用意できない場合、Built-in結果だけでPhase 4完了とはしません。未検証条件として残します。

## 今必要な作業

- 4.1の計測契約と検証手順の固定
- 4.2の非RT診断収集と解析
- Built-in/USBでのdrift、fill、XRUN、latency実測
- 実測で必要性を確認した経路のdrift補正
- reconnect、hot-plug、sleep/wakeの安全な無音化と復帰
- gain/mute/fade/limiter、feedback安全策、8時間soak

## 後回し可能な作業

- Bluetooth/AirPlay対応可否と制約の確定
- 任意sample rateと2ch超micのchannel選択
- tap開始後に増えた別bundle ID helper processの追従
- AEC採否（far-end referenceを正しく構成できる場合に限る）

これらはPhase 4完了条件への影響を測定で明示しますが、Built-in/USBの主経路より先に実装しません。

## 今回の対象外

- Developer ID署名、pkg、notarization、Gatekeeper、clean machine配布試験
- Intel Macと他macOSの互換性試験
- Mac App Store向けの別製品構成
- driver/control protocol/ring ABIの互換性移行

配布と環境互換性はRelease readinessの独立した変更・検証単位です。
