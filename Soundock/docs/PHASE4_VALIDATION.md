# Phase 4 計測・実機検証手順

更新日: 2026-09-04

## 目的

長時間試験を始める前に、独立clock間の差、ring fillの発散、XRUN、再接続を同じ基準で
記録できるようにします。この文書は4.1の測定契約です。4.2の診断収集が実装されるまでは、
10分以上のsoakをユーザーへ要求しません。

現行のvirtual inputは、macOS 14.2以降でglobal process tapからシステム再生音を取り込みます。ユーザーは
対象・除外・代替アプリを選びません。Core Audio process objectのactive inputとdevice listを照合し、
`Soundock Virtual Device`を実使用するprocessだけをtapから自動除外します。マイクは`None`または物理デバイスを
選択します。System audio captureにはSystem Audio Recording権限が必要です。過去の選択アプリ方式の結果は現行仕様の
検証結果へ流用しません。

## グローバル入力のsmoke結果（2026-09-05）

Xcode 26.1.1 / macOS 26.1 / Apple Siliconで、Debug driver/helperをユーザーが手動導入し再起動後に実施しました。
System Audio Recording権限を許可し、Meetの入力を`Soundock Virtual Device`、Soundockのマイクを`None`に設定しました。

- SafariのYouTubeおよびYouTube Musicの話し声がMeetの相手側へ届いた
- ChatGPT LiveがSoundockを入力として使用中は、ChatGPTの再生音がQuickTime録音とMeetの両方へ入らなかった
- ChatGPT Liveの入力を物理micへ変更すると、その再生音がQuickTime録音とMeetの両方へ届いた

この結果はglobal tapとprocess単位の自動除外のsmoke確認である。除外対象processの出力を同時に取り込まないことは
feedback防止の意図どおりである。長時間再生、consumer開始・終了時のgeneration切替、切替中に旧ring音声が出ないこと、
physical micとの長時間mixは未検証である。

## 安全上の前提

- エージェントとアプリは`sudo`、`killall coreaudiod`、Mac再起動を実行しない
- HALへのinstallと再起動が必要な場合は、影響を確認したユーザーだけが明示的に実行する
- Soundockは出力を公開せずmic monitoringも行わない。アプリの再生音を同時に確認する場合はヘッドホンを使用する
- 切断・sleep/wake試験では録音中データが失われる前提で、重要な音声アプリを終了する

## 収集するsample

1秒ごとに次を単一のmonotonic timestampへ関連付けて保存します。

- session ID、generation、control/input/tap state
- 選択した入力device UID、sample rate、buffer frame size、latency、safety offset
- mixed shared、tap ringのcapacityとfill
- 各ringのwrite/read frame index、underrun、overrun、discarded累積値
- input/tap callbackの直近host time、sample time、frame数、callback累積回数
- reconnect回数、最後の切断理由、無音化開始時刻、復帰時刻
- virtual-input consumerの自動除外状態、microphone選択状態、global tap有効状態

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

## グローバルシステム音声方式の入力soak

前提:

1. 4.2の診断収集が10分以上のsampleを保存・再解析できる
2. host testと`build-local.sh`が成功している
3. 必要なapp/driver/helperがユーザー操作で実機へ導入済みである
4. ヘッドホン、Safari Web Appを含む識別可能なシステム音、必要なら物理mic、virtual input録音手段が揃っている

操作:

1. 診断sessionを開始し、接続状態とgenerationを記録する
2. マイクを`None`または物理デバイスへ設定して、virtual input consumerの録音を開始する
3. Safari Web Appを含む通常のシステム再生音、通知音、別のアプリの音を発生させる
4. マイク選択時は一定間隔で識別音を入力し、system-onlyとsystem + micを十分な時間観測する
5. 10分以上継続し、各区間で選択状態、device、権限を記録する
6. 録音を止める前に診断sessionを停止・保存する
7. CSV等の原データと集計結果、録音時間、聴感所見を対応付ける

4.3の初回判定:

- Soundock、観測app、coreaudiodの停止またはcrashがない
- 通常稼働区間でoverrun/underrunが増え続けない
- fill傾向、write/read実効rate差、discarded増分を数値として取得できる
- `None`ではglobal system audioだけ、物理mic選択ではglobal system audio + micが入力に含まれる
- Safari Web Appを含む通常のシステム再生音が入る
- virtual input consumerの開始・終了では古いtap/mixed ring音声が再生されず、新generationだけで復帰する
- consumer processのbundle ID・helper構成に依存せず、自動除外が再構成される
- 明白な周期noise、音切れ、feedback、再帰loopがない

この試験への合格だけでdrift補正不要とは判断しません。本人利用で同じfill傾向、XRUN、音切れが
再現するかを観測し、必要になった経路だけを4.4の補正対象にします。

## 仕様変更前の診断収集smoke結果（schema v2、参考履歴）

以下はMonitor outputを含む旧構成の結果であり、現行のinput-only構成の検証結果ではありません。
2026-09-04にBuilt-in microphone/speakers、generation 11で3回の短時間診断sessionを実行しました。

- `soundock-diagnostics-20260904-074458-7cf98246.csv`はheaderを含む17行で保存され、
  1秒sample、device timing、callback timestampのvalidityを確認
- inputは48 kHz、512 framesとして記録され、callback counterとframe累積値が増加
- virtual input consumer不在は`mixed_consumer_active=0`として記録され、解析器の通常稼働区間から除外
- consumer不在でmixed ringが満杯になりoverrunが増える既知の安全なdropを、clock driftと誤分類しないことを確認
- Soundock、control、input engineに停止・crashなし
- `soundock-diagnostics-20260904-075609-4b0a5de6.csv`はheaderを含む28行。QuickTimeの入力を
  Soundockへ設定し、録音開始前のmeter待機をvirtual input consumerとして約27秒収集
- consumer稼働中のmixed fillは3,584〜4,096 frames、区間内overrun/underrun/discarded増分は0
- 短時間集計ではmixed producer/consumer差を約389 ppm、fill傾向を約196 frames/minとして取得
- `soundock-diagnostics-20260904-100939-db967473.csv`はheaderを含む166行。旧構成でmacOS出力をSoundock、
  QuickTime録音をconsumerとして、10秒の48 kHz stereo既知音源を再生
- 約54秒の有効な録音区間でmixed fillは3,584〜4,096 frames、区間内overrun/underrun/discarded増分は0
- 同区間の短時間集計はproducer/consumer差約-197 ppm。連続system音は10秒だけのためdrift判定には不使用
- 試験終了後、macOS出力をMacBook Air Speakersへ復元し、System Settingsの選択状態を確認

このsmokeは保存形式、状態分類、virtual input consumer稼働中の短時間fill/rate収集の確認です。
旧構成のsystem音を連続供給したfan-outのrate、10分以上の欠落なし収集、診断ON/OFFのXRUN比較はまだ確認していません。
約27秒・54秒の値はcallback量子化と開始・停止境界の影響が大きいため、drift量や補正要否の判定には使用しません。
上記の短時間値はsmoke確認のため解析器へ`--warmup-seconds 0`を指定して算出しました。10分以上の判定では
標準の60秒warm-upを適用します。

## 仕様変更前の本人利用開始前10分結果

以下の結果は除外tap方式のため、現行のglobal system-audio方式の検証証跡ではありません。
現行仕様での0/1/複数件、未選択音声の非混入、終了・再起動の確認を別途実施します。

2026-09-04にBuilt-in microphone/speakers、48 kHz、512 frames、generation 14で実施しました。
macOS出力をSoundockへ設定し、QuickTimeでSoundock入力を12分20秒録音しました。system/micはON、
会議アプリ除外tapはOFFです。開始時に10秒の48 kHz stereo既知音源を低音量で再生しました。

- CSV: `soundock-diagnostics-20260904-122725-b869e492.csv`
- 全体706.8秒、headerを含む669行、668 sample
- 60秒warm-up後646.3秒、611 sample。sample gapは1.033〜1.125秒で5秒超の欠落なし
- system fill: min 2,560、max 3,584、p95 3,584、傾向+40.4 frames/min、rate差+16.5 ppm
- mixed fill: min 1,024、max 2,048、p95 2,048、傾向-40.2 frames/min、rate差-16.5 ppm
- system/mixed/fan-outのwarm-up後underrun、overrun、discarded区間内増分0
- sessionとgenerationは全区間で固定され、Soundock、QuickTime、controlの停止・crashなし
- 試験後、macOS出力をMacBook Air Speakersへ復元し、System Settingsで確認
- 12分20秒の録音を聴感確認し、明白な音切れ、feedback、再帰loopなし

本人利用開始条件に合格しました。±16.5 ppmとsystem/mixedの反対方向のfill傾向はclock差の兆候ですが、単一の10分試験だけで
補正方式を決めず、本人利用での再現を観測します。この結果だけでdrift補正不要とは判断しません。

## reconnect系の検証単位

次は一度に混ぜず、各試験で「安全な無音化」と「新しい音声だけでの復帰」を分けて観測します。

1. app終了・再起動
2. helper/driver control connection interruption
3. 物理mic抜去・再接続
4. 独立USB audio deviceの抜き差し
5. default input変更
6. sleep/wake
7. microphone/System Audio Recording権限取消・再許可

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
- 推奨bufferでBuilt-in/USBのinput latencyを測定し、許容値を確認する
- 終了後に原データ、集計、環境、未検証条件を保存する

機器固有条件で基準を変える場合は、変更前の結果、理由、新基準を`IMPLEMENTATION_STATUS.md`へ記録します。

## 現時点でユーザー確認が必要なもの

4.1の文書化とhost/build検証にはユーザー操作は不要です。実機の10分/8時間soak、HALへの再導入、
USB機器の抜き差し、sleep/wakeは4.2完了後に手順と観測手段を提示し、ユーザーが実施します。
