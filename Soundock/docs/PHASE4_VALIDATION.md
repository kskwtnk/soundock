# Phase 4 計測・実機検証手順

更新日: 2026-09-03

## 目的

長時間試験を始める前に、独立clock間の差、ring fillの発散、XRUN、再接続を同じ基準で
記録できるようにします。この文書は4.1の測定契約です。4.2の診断収集が実装されるまでは、
10分以上のsoakをユーザーへ要求しません。

## 安全上の前提

- エージェントとアプリは`sudo`、`killall coreaudiod`、Mac再起動を実行しない
- HALへのinstallと再起動が必要な場合は、影響を確認したユーザーだけが明示的に実行する
- speakerでmic monitoringを有効にしない。双方向試験はヘッドホンを使用する
- 切断・sleep/wake試験では録音中データが失われる前提で、重要な音声アプリを終了する

## 収集するsample

1秒ごとに次を単一のmonotonic timestampへ関連付けて保存します。

- session ID、generation、control/output/input/tap state
- 選択した入力・出力device UID、sample rate、buffer frame size、latency、safety offset
- system shared、mixed shared、system fan-out、tap ringのcapacityとfill
- 各ringのwrite/read frame index、underrun、overrun、discarded累積値
- input/output/tap callbackの直近host time、sample time、frame数、callback累積回数
- reconnect回数、最後の切断理由、無音化開始時刻、復帰時刻
- system/mic source有効状態

機器名やUIDに個人情報が含まれる場合があるため、外部共有前に確認します。音声sampleそのものは診断へ保存しません。

## 集計規則

- 同一sessionかつ同一generationの連続sampleだけでcounter/index差分を計算する
- generation変更、counter減少、時刻の逆行、5秒超のsample欠落では区間を分割する
- 完全idle、virtual input consumer不在、source無効中は通常稼働区間から除外し、別状態として残す
- 最初の60秒をwarm-upとして通常稼働集計から分ける。機器固有で延長する場合は時間と理由を残す
- fillはcapacity比でmin、max、平均、p50、p95と1分あたりの線形傾向を計算する
- 実効frame rateはindex差分をmonotonic経過秒で割り、producerとconsumerを別々に求める
- rate差はproducer基準のppmでも表し、fill傾向から0%または100%へ達する予測時刻を計算する
- XRUN/discardedは累積値ではなく測定区間内の増分も記録する
- consumer開始時の4096-frame backlog trimとconsumer不在中のdiscardはclock driftと別分類にする
- 外挿値には「推定」、実際に経過した試験結果には「実測」と明記する

## 10分以上の入力soak

前提:

1. 4.2の診断収集が10分以上のsampleを保存・再解析できる
2. host testと`build-local.sh`が成功している
3. 必要なapp/driver/helperがユーザー操作で実機へ導入済みである
4. ヘッドホン、識別可能なsystem音、物理mic、virtual input録音手段が揃っている

操作:

1. 診断sessionを開始し、接続状態とgenerationを記録する
2. systemとmicをONにし、virtual input consumerの録音を開始する
3. 既知の音源を継続再生し、マイクへ一定間隔で識別音を入力する
4. 10分以上継続し、途中でsource、device、権限を変更しない
5. 録音を止める前に診断sessionを停止・保存する
6. CSV等の原データと集計結果、録音時間、聴感所見を対応付ける

4.3の初回判定:

- Soundock、観測app、coreaudiodの停止またはcrashがない
- 通常稼働区間でoverrun/underrunが増え続けない
- fill傾向、write/read実効rate差、discarded増分を数値として取得できる
- 明白な周期noise、音切れ、feedback、再帰loopがない

この試験への合格だけでdrift補正不要とは判断しません。8時間への外挿と、可能ならより長い実測を使って
4.4の補正対象を決めます。

## reconnect系の検証単位

次は一度に混ぜず、各試験で「安全な無音化」と「新しい音声だけでの復帰」を分けて観測します。

1. app終了・再起動
2. helper/driver control connection interruption
3. 物理mic抜去・再接続
4. 物理出力抜去・再接続
5. 独立USB audio deviceの抜き差し
6. default input/output変更
7. sleep/wake
8. microphone/System Audio Recording権限取消・再許可

各試験の合格条件:

- 切断後は古いring内容を出さず、無音または安全なdropへ遷移する
- callback、Soundock、観測app、coreaudiodが停止・crashしない
- 復帰時は必要ならgenerationが更新され、切断前の音声を再生しない
- 復帰時間、再接続回数、失敗理由が診断へ残る
- 自動復帰対象ではユーザーのRefreshや再選択なしにrunningへ戻る

## 8時間完了試験

Built-inと独立USBを別sessionとして実施します。Bluetooth/AirPlayは別枠です。

合格条件:

- warm-up後の通常稼働区間でXRUN増分0
- ring fillのp95が容量25〜75%で、時間に対して発散しない
- 音声停止、crash、明白な周期noise、再帰loopがない
- 推奨bufferでBuilt-in/USBのmonitor latencyが実測50 ms未満
- 終了後に原データ、集計、環境、未検証条件を保存する

機器固有条件で基準を変える場合は、変更前の結果、理由、新基準を`IMPLEMENTATION_STATUS.md`へ記録します。

## 現時点でユーザー確認が必要なもの

4.1の文書化とhost/build検証にはユーザー操作は不要です。実機の10分/8時間soak、HALへの再導入、
USB機器の抜き差し、sleep/wakeは4.2完了後に手順と観測手段を提示し、ユーザーが実施します。
