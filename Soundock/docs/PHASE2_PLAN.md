# Phase 2 実装計画

> 注記（2026-09-04）: 本文書は仕様変更前のMonitor output経路の履歴です。現行のSoundock Virtual Deviceは
> input streamだけを公開し、物理出力再生は実装しません。

## 目的

macOSが`Soundock Virtual Device`の出力ストリームへ書き込んだシステム音声を、
Soundockアプリが受け取り、GUIで選択された物理出力へ再生します。

```text
macOS / 各アプリ
        |
        v
Soundock Virtual Device (output stream)
        |
        v
Driver -> 共有リングバッファ -> Soundock.app -> AUHAL -> 物理出力
```

Phase 2では物理マイクの取得と仮想入力へのミックスは行いません。それらはPhase 3です。

## 着手条件

- Phase 1のインストール、表示、選択保存、アンインストール試験が合格している
- app bundle IDが`com.kskwtnk.soundock`である
- driver bundle IDが`com.kskwtnk.soundock.driver`である
- device UIDが`com.kskwtnk.soundock.device`である
- Phase 2前整理後の再スモークテストに合格している

## 実装単位

### 2.1 Driver側の出力取得

- `DoIOOperation`の`kAudioServerPlugInIOOperationWriteMix`でFloat32 stereoデータを受け取る
- realtime threadではコピーとアトミックなインデックス更新だけを行う
- ロック、メモリ確保、Objective-C/Swift、ログ、ファイルI/O、XPC送信を行わない
- consumer不在またはbuffer overflow時は音声を捨て、HALをブロックしない

### 2.2 Driver–App共有メモリ

- 固定容量のsingle-producer/single-consumerリングバッファを使用する
- データ領域とread/write frame indexを共有メモリに置く
- headerにmagic、ABI version、header size、capacity frames、channels、sample format、generation、
  read/write frame index、underrun/overrun counterを持つ
- headerとpayloadのサイズ・アライメントをCの固定幅型で定義し、Swift側と共有する。ABI不一致時は接続せず無音化する
- ring capacityは2の累乗とし、read/write indexは単調増加する64-bit atomicにする
- writerはpayload書き込み後にwrite indexをrelease storeし、readerはacquire loadしてからpayloadを読む。
  read indexも同じ所有権規則を逆方向に適用する
- producer所有indexとconsumer所有indexを別cache lineへ配置する
- 制御接続にはMach/XPCを使い、音声サンプル自体はXPCメッセージで運ばない
- Mach service名は`com.kskwtnk.soundock.driver-control`に固定し、driver plistの
  `AudioServerPlugIn_MachServices`へ登録する
- system LaunchDaemonのcontrol helperが`MAP_SHARED` ringを所有し、XPC shared-memory objectとして
  DriverとAppへ配布する。control messageはhandle、size、generation、状態だけを運ぶ
- Driver先行、App先行、App終了、クラッシュ、再起動の全順序で安全に切断・再接続できるようにする
- 再接続時はgenerationを更新し、realtime外で旧mappingを破棄する。旧generationの音声を再生しない

### 2.3 App側の物理出力再生

- 選択済みUIDから現在の`AudioDeviceID`を解決する
- output AUHALを構成し、render callbackでリングバッファから読み出す
- データ不足時は残りを無音で埋め、callbackを停止させない
- Phase 2では48 kHzかつ2ch以上の物理出力を対象とし、Soundockのstereo音声をAUHALで先頭2chへ渡す。
  48 kHz対応機器が別のnominal rateになっている場合は、非realtime側で48 kHzへ設定してから開始する。
  対応できないformatではengineを開始せず、GUIに非対応状態を表示する。汎用SRCはPhase 4で追加する
- デバイス変更、抜き差し、default変更を検知し、安全に再構成する
- AUHAL停止、callback解除、共有ring切断の順序を固定し、解放済みmemoryをcallbackが参照しないようにする

### 2.4 状態表示と診断

- GUIにDriver接続、物理出力接続、再生中、エラーの状態を表示する
- underrun/overrun件数を非realtime側で表示または取得できるようにする
- ring fill、callback frame count、host/sample time、概算latencyを非realtime側でsnapshotできるようにする
- ログは非realtime threadから`os_log`へ送る

## Phase 2 合格条件

1. macOSの出力を`Soundock Virtual Device`にすると、テスト音声が選択した物理出力から聞こえる
2. 左右チャンネルが正しく、48 kHzの音声が速度・ピッチ変化なしで再生される
3. 10分連続再生でクラッシュ、停止、明白な周期ノイズがない
4. Soundockアプリ終了中もcoreaudiodが停止せず、仮想出力への書き込みがブロックされない
5. アプリ再起動後に再接続して再生を再開できる
6. 物理出力の抜き差しでクラッシュせず、GUIが切断状態を示す
7. Driver realtime pathにロック、動的メモリ確保、ログ、XPC送信がないことをコードレビューで確認する
8. 既存のPhase 1機能（デバイス公開、GUI列挙・保存、アンインストール）が退行していない
9. ホストテストで64/128/256/512/1024 frameを検証し、実機ではデバイスが通常使用するcallbackで停止がない
10. ABI version不一致、古いgeneration、非対応物理formatが安全な無音・エラー表示になる

テスト音源は左右を識別できる48 kHz stereo toneとし、通常再生、App停止・再起動、物理出力抜き差しを
再現可能な手順として記録します。完了時に使用buffer size、概算latency、underrun/overrun、ring fill範囲を残します。

## Phase 2では扱わないもの

- 物理マイクの取得
- システム音声とマイクのミックス
- 仮想入力への音声供給
- 任意サンプルレート間の高品質変換と長時間クロックドリフト補正
- 音量、ミュート、メーター、AEC
- Developer ID署名、notarization、インストーラ製品化

## Phase 3へ進む判断

上記合格条件を満たした時点で、DriverからAppへの片方向経路と物理出力再生を固定します。
その後、同じ共有メモリ基盤にAppからDriverへの逆方向リングバッファを追加し、物理マイク取得と
仮想入力の`ReadInput`実装へ進みます。Phase 2の途中で双方向化やミックスを先取りしません。
