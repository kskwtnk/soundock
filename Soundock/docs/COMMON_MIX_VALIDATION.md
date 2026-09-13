# N-process共通mixの実機検証

更新日: 2026-09-11

この検証は、Soundock inputを使用中のprocessを自動検出し、その全outputを含む共通mixが同じvirtual inputを
使う全clientへ届くことを確認します。対象・除外アプリの登録はありません。

このfixtureが確認するのはSoundockのcapture・mix・配送です。ChatGPTや会議アプリ自身のecho cancellationは
fixtureに含まれないため、自己音声の再認識とfeedbackは別の実アプリ試験で判定します。

## 前提

- macOS 14.2以降
- 48 kHzで動作する物理output
- `Soundock Dev`を起動し、物理マイクを「なし」にする
- `Soundock Dev Virtual Device`を使用する他のアプリを終了する
- toneの音漏れを避けるためヘッドホンを使う
- System Audio Recordingを許可する

コード変更後は`./Soundock/Scripts/build-local.sh`でbuildし、ユーザー自身で開発版driver/helperを更新してMacを
再起動します。導入方法は[README](../README.md)の開発版手順を参照してください。

## 実行

リポジトリ直下で次を実行します。

```sh
cd /Users/watanuki.keisuke/Repositories/soundock
/bin/sh ./Soundock/Scripts/run-common-mix-fixture.sh
```

2つのprocessが440 Hzと660 Hzを再生しながら、各1 clientで15秒間virtual inputを録音します。合格時は両録音で
440 Hzと660 Hzがともに0.005超となり、最後に次が表示されます。

```text
PASS: both clients received the common active-consumer mix
```

FAILの場合は、表示された結果directory、analyzer出力、Soundock画面の警告、macOSとMacの情報を保存します。
録音にはfixture toneだけが入る想定ですが、マイクを選択していた場合は周囲の音も含まれます。

## fixture合格後の実アプリ確認

1. Soundock Devで使用する物理マイクを1つ選ぶ
2. 会議アプリとChatGPTの入力を`Soundock Dev Virtual Device`にする
3. ヘッドホンを使い、会議側の発話、物理マイク、ChatGPTの返答を順に発生させる
4. ChatGPTが会議側の発話と物理マイクを認識することを確認する
5. 会議側にChatGPTの返答と物理マイクが届くことを確認する
6. ChatGPTが自身の返答を再認識せず、会議側も自身の再生音を再送信しないことを確認する

最後の項目は各アプリのecho cancellationに依存します。成立しないアプリは対応済みと扱いません。

## 2026-09-10の実機結果

macOS 26.6.2、Apple Silicon、physical micなし、ヘッドホン使用で2 process fixtureに合格しました。両clientが
720000 stereo framesを録音し、どちらにも440 Hzと660 Hzが届きました。

| 録音 | 440 Hz | 660 Hz | 判定 |
|---|---:|---:|---|
| A | 0.039638 (-28.0 dBFS) | 0.038949 (-28.2 dBFS) | PASS |
| B | 0.039689 (-28.0 dBFS) | 0.038997 (-28.2 dBFS) | PASS |

結果directoryは`.build/common-mix-results/20260910-175353`です。

MeetとChatGPT Liveでも、physical micと相手側の再生音を双方向に渡せることを確認しました。Meet単独では
physical micとbrowser再生音の品質に明白な問題はありませんでした。一方、ChatGPTを起動した時点、または
GPT-Liveが発話を開始した時点から、音声が強く歪みました。どちらが正確な開始条件かは未判定です。この結果は
経路の成立を示しますが、音質、echo cancellation、長時間安定性の合格を示しません。

## Meet + GPT-Live音質診断

Debug sourceは、明示的に次を実行したときだけ段階別統計を保存します。通常利用時には動作せず、診断中も
音声sampleは保存しません。最終virtual inputを測る無音outputの診断clientが1つ追加されるため、結果のactive
client数にはMeet、ChatGPTに加えてこのclientが含まれます。

前提:

- 上記のDebug app、driver、helperを同じcommitからbuild済み
- 開発版driver/helperをユーザー自身で導入し、Macを再起動済み
- `Soundock Dev Virtual Device`が表示され、Soundock、Soundock Dev、Meet、ChatGPT、Codexデスクトップを終了済み
- ヘッドホンを使用し、各アプリのinputだけを`Soundock Dev Virtual Device`へ設定

リポジトリ直下で実行します。

```sh
cd /Users/watanuki.keisuke/Repositories/soundock
/bin/sh ./Soundock/Scripts/run-live-quality-diagnostics.sh
```

画面の指示に従い、systemのみ、micのみ、system + mic、Meetのみ、ChatGPT起動、GPT-Live待機、GPT-Live発話中、
発話終了後、ChatGPT停止後を各10秒保持します。結果directoryの`timeline.jsonl`は同じwall-clock上の生統計、
`summary.txt`は段階別の差分です。app、最終PCM probe、phase markerは測定中に別fileへ書き、全processの終了後に
`timeline.jsonl`へ結合してからtimestamp順で解析します。

systemのみの区間は、診断client自身が低音量の440 Hzを通常outputへ出します。このprocessはvirtual inputも
使用するため包含tapの対象となり、任意の非consumer appを再生してもtapへ入らないという判定誤りを避けます。
Soundock app段階のrecordが起動後10秒以内に現れない場合、fixtureは測定開始前に失敗します。
診断probe以外のSoundock input clientが開始前からactiveな場合も、ChatGPT参加前後を比較できないため開始前に失敗します。

主な判定:

- `process_tap`で先にpeak/RMSやlarge-deltaが増えた場合は、Soundock内部配送より前のfeedback/AEC側を疑う
- `process_tap`と`common_mix`が連続なのに`virtual-input`だけsilent frame、timestamp gap、ring underrunが増えた場合は内部配送不良
- clip/NaN/Infは、最初にcounterが増えた段階を原因境界とする
- `app_to_driver_rings`のfillが一方向に発散する場合だけclock drift対策を検討する
- `app_to_driver_client:*`で配送中のclient ringだけをPID/IDごとに比較し、未読ringのoverrunを配送破損と混同しない
- `process_pids`の`duplicate-process`はfalseであること。同一PIDの複数clientは1つのprocess tap対象へまとめられる
- GPT出力終了またはChatGPT停止後に新たなunderrun/overrun、timestamp gap、長い無音が継続せず、聴感も戻ること

echo cancellationの成否は、tap直後ですでに自己音声が増幅しているかと、Soundock内部のring/最終PCM不連続を
分けて判断します。このfixtureの数字だけでAEC対応済みとは判定しません。

### 2026-09-11の初回結果

結果directoryは`.build/live-quality-results/20260911-151638`です。最終virtual inputでは全9区間を通して
clipとNaN/Infが0で、systemのみを除く区間のsilent frameと全区間のtimestamp gapが0でした。callback quantumは
512 framesで一定でした。systemのみは診断processがoutputを持たない初版fixtureだったため無音であり、製品経路の
不合格とは判定しません。

このrunではDebug appのSwift compilation conditionに`DEBUG`がなく、app内部のtap、mic、mix、ring統計が
コンパイルから外れていました。上記のpreflightと診断toneを追加してsourceを修正済みです。したがって初回結果は
driver修正後の最終PCMが連続していた証拠として保持しますが、内部段階、clock差、AEC/feedback、聴感品質の最終判定には
使用しません。

### 2026-09-11の2回目結果

結果directoryは`.build/live-quality-results/20260911-154008`です。app内部統計294件と最終PCM統計は取得しましたが、
同一`timeline.jsonl`を3 processが独立したfile offsetで書いたため、appがprobe統計とphase markerを上書きしました。
最後の`post-chatgpt-stop`終了markerしか残らず、phase別結果は判定不能です。上記のprocess別file方式へ修正し、
このrunを音質の合否判定には使用しません。

### 2026-09-11の3回目結果

結果directoryは`.build/live-quality-results/20260911-154908`です。全phaseについてprocess tap、physical mic、
common mix、tap→mic ring、App→Driver ring合算、最終virtual inputを取得できました。全PCM段階でclip、NaN/Inf、
timestamp gapは0、callback quantumは512 framesで一定でした。tap→mic ringは全phaseでunderrun、overrun、discardが
0でした。

GPT-Liveの開始、発話開始、発話終了、停止ではroute generation、client数、PIDに変化がありませんでした。
PID照合ではFirefoxがMeet、ChatGPT.app配下のAudioServiceがChatGPTでした。ただしChatGPT AudioServiceは
system-only開始前からactiveであり、ChatGPT起動前後の状態遷移は未成立です。

App→Driverの合算統計は継続的なoverrun/discardを示しましたが、client別ringのどれが読まれているかを区別できません。
単一streamのHAL処理では未読ringが存在し得るため、この合算値だけをPCM配送破損またはclock driftの根拠にはしません。
Debug診断をclient ID/PID別ring統計へ拡張済みで、再測定と聴感結果を待ちます。

### 2026-09-11の4回目結果

結果directoryは`.build/live-quality-results/20260911-171425`です。開始時は診断probeだけの1 client、Meet追加後は
Firefoxを含む2 client、ChatGPT追加後は3 client、ChatGPT停止後は2 clientへ遷移しました。全PCM段階でclip、
NaN/Inf、timestamp gapは0、callback quantumは512 framesで一定でした。tap→mic ringのunderrun、overrun、
discardも全phaseで0です。

診断probeとFirefox/Meetのclient ringは全phaseでoverrun 0でした。ChatGPT ringはアプリ起動直後とGPT出力終了後に
read/write 0で満杯になりましたが、GPT-Live待機・発話中はoverrun 0でwrite/read indexが約48 kHz進みました。
稼働ringのfillは約3696〜4592 framesで発散せず、全ringでunderrun 0です。GPT発話開始・終了時にroute generationは
変わっていません。したがってclock driftまたは停止中ChatGPT ringの満杯が他clientのPCMを壊した証拠はありません。

1つのinput streamに対するclient別readに伴い、同一PCMを持つ各ringでも古いframeのdiscardが継続します。
同runの聴感では、GPT-Live待機開始時にガビガビ音が始まり、発話終了時に回復しました。

同日の別runを録画したMeet音声では、ユーザーがGPT-Liveを起動した約33秒以降のうち33〜52秒を稼働区間として
比較しました。512 frames（約10.67 ms）ごとの固定sample位置にだけ不連続が集中し、callback境界の正規化sample差
中央値は0.241、境界と近傍sampleの比は3.58でした。開始前は0.060と0.99、終了後は0.039と1.06です。録画全体の
peakは0.682でclipはありません。録画は診断runとは別なので、phase markerとの秒単位対応には使っていません。

内部段階ではclip、NaN/Inf、underrun、clock発散がなく、録画では最終PCMだけにcallback周期の段差があるため、
最初の破損段階はApp→Driver ringの後、virtual input最終PCMです。driverが`inClientID`ごとの独立ringを読むと、
HALのclient切替ごとに異なるread位置を継ぎ、同じblockの反復または飛びが生じます。host testで従来方式のblock反復を
再現しました。

callbackごとに1本のcanonical ringを進めた初版修正では、Meet音声がGPT-Liveへ届かない回帰が実機で発生しました。
改訂版はHALの`mIOCycleCounter`ごとにringを1回だけ読み、同じcycleの全既知clientへ事前確保cacheから同じblockを
コピーします。host testでは2 clientが各cycleの同じ512-frame blockを受け取り、cycle間も連続します。

改訂版を実機へ再導入し、2台のMacを使うMeet + GPT-Live構成で、Meet音声とphysical micがGPT-Liveへ届き、
GPT-Live音声がMeetへ届くことを確認しました。Meetのみ、ChatGPT起動、GPT-Live待機、発話中、発話終了後、
ChatGPT停止後を通して、以前の持続的なガビガビ音、crackle、clip、音切れは再現せず、終了後も品質を維持しました。
単一の`Soundock Dev Virtual Device`とphysical mic選択だけの操作性も維持しており、この音質診断はPASSです。
使われないclient ringのoverrunは合否対象にせず、canonical ringのunderrun、overrun、fillと最終PCMの不連続を
Soundock内部品質の判定に使います。各consumerのecho cancellation効果は別判定です。
