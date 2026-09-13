# 共通mixの実機検証

更新日: 2026-09-13

現行は、Soundock入力を使用中のprocessの全出力とmicを同じmixへまとめ、全clientへ届けます。
以下は再利用する回帰手順です。自己toneを除く旧mix-minus analyzerは、現行の合否判定に使いません。

## 2 processの音声到達fixture

前提:

- macOS 14.2以降、通常出力48 kHz、低音量のヘッドホン
- 同じsourceからDebug app/driver/helperをbuildし、必要なdriver/helper更新とMac再起動を完了
- Soundock Devを起動し、マイクを「なし」にする。System Audio Recordingを許可する
- Soundock Dev Virtual Deviceを使用する他のアプリを終了する

buildと導入の手順は[開発ガイド](../README.md)を参照してください。buildだけでは導入driverは更新されません。
リポジトリ直下で実行します。

```sh
/bin/sh ./Soundock/Scripts/run-common-mix-fixture.sh
```

2 processが440 Hzと660 Hzを再生しながら、各1 clientで15秒間virtual inputを録音します。
両録音で両toneが0.005超となり、最後に次が表示されれば到達の判定はPASSです。

```text
PASS: both clients received the common active-consumer mix
```

このfixtureだけでは音質、sample連続性、AECは合格にしません。結果は`Soundock/.build/common-mix-results/`以下です。
FAILの場合は結果directory、analyzer出力、画面の警告、OS・機器・buildを記録します。PCMを保存するfixtureなので、
micは「なし」とし、tone以外の音を入れないでください。

## 実アプリの到達・聴感・echo

1. 2台の端末で同じMeetへ入り、Soundockを動かす側はヘッドホンを使う。もう一方を会議相手役にする。
2. Soundockで物理micを選び、MeetとChatGPTの入力を両方`Soundock Dev Virtual Device`にする。
3. 会議相手の発話、Soundock側のmic、GPT-Liveの返答を順に発生させる。
4. GPTが会議相手とmicの声を受け取り、会議相手がGPTの返答とmicの声を聞けることを確認する。
5. Meetのみ→ChatGPT起動（Live未開始）→Live待機→Live発話→発話終了→ChatGPT停止を分けて確認する。
6. 全状態で持続的な歪み・crackle・音切れがなく、停止後も品質が維持されることを聴く。
7. 会議相手に自己音が繰り返し返らず、GPTが自身の返答を再認識しないか確認する。

1〜6は基本的な配送と聴感品質、7はconsumer側のecho制御を含む利用条件の判定です。結果は分けて記録します。
公開版pkgでは入力名を`Soundock Virtual Device`へ置き換え、[公開手順](RELEASING.md)に従います。
他の会議アプリでも同じ到達先・状態を確認できますが、未試験の組合せは対応済みにしません。

## Debug限定の段階別音質診断

持続的な歪みなどを切り分ける場合に実行します。明示起動時だけ統計を保存し、**音声sampleは保存しません**。
最終virtual inputを測る診断clientが1つ追加されるため、client数と通常利用時の状態は区別します。

前提:

- 同じsourceのDebug app/driver/helperを用意し、必要なdriver/helper導入・再起動を完了
- System Audio RecordingとMicrophoneを許可し、ヘッドホンを使用
- Soundock、Soundock Dev、Meet、ChatGPT、Codexデスクトップを終了してからTerminalで測定開始
- 各アプリの入力をSoundock Dev Virtual Deviceへ設定済み

リポジトリ直下で実行します。

```sh
/bin/sh ./Soundock/Scripts/run-live-quality-diagnostics.sh
```

案内に従い、systemのみ、micのみ、system + mic、Meetのみ、ChatGPT起動、GPT-Live待機・発話・発話終了、
ChatGPT停止後を各10秒保持します。systemのみでは、入力も開いている診断process自身が低音量の440 Hzを再生します。
入力を使わない別の再生アプリを音源にすると、包含tapの対象になりません。

結果は`Soundock/.build/live-quality-results/<timestamp>/`へ保存します。app、probe、phase markerは別fileに書き、
終了後に時刻順の`timeline.jsonl`へ結合します。`summary.txt`は各phaseの差分です。開始前に余分なclientがある場合や
Debug appの内部記録が出ない場合は測定を開始しません。marker・段階が欠けたrunは判定不能です。

| 観測 | 判定時の注意 |
|---|---|
| tap、mic、mix、最終入力のpeak/RMS・clip・NaN/Inf | 最初に異常が増える段階を探す。音源が増えた際のlevel上昇だけをfeedbackと断定しない。 |
| callback frames・sample/host time・無音・large delta | timestampが連続でもsample反復は残り得る。自然な無音や単発deltaを持続的なcrackleと混同しない。 |
| ring fill・underrun・overrun・discard | 配送に使うbank先頭のcanonical ringを特定する。先頭以外は未読で満杯になり得るので、合算overrunで音質を判定しない。 |
| client/PID/generation・process重複 | Live開始前後と発話前後を分ける。同じPIDの複数clientは1 processにまとまり、重複取得しない。 |
| 10秒間のframe rate | timer誤差を含む。短い区間のrate差だけでclock driftやASRCの必要性を断定しない。 |
| 診断clientが受けた最終PCM | MeetやGPTが受けたPCMの連続性まで証明したと扱わない。実アプリの聴感・相手側結果と照合する。 |

品質不良が続く場合、clip/gain、時間軸の不連続、音響echo、consumer側の処理を分けて調べます。
同一cycleで同じ完全blockを渡し、次cycleでは次blockを渡すことが配送契約です。
累積counterとphase差分、別runの動画と同runのログを混同しません。会議録音の保存はこのfixtureには含めません。

## 保存する合格根拠

09-10、macOS 26.6.2・Apple Silicon・48 kHz・micなし・ヘッドホンで共通mix到達fixtureに合格しました。
両clientが720000 stereo framesを取得しました（`20260910-175353`）。

| 録音 | 440 Hz | 660 Hz | 判定 |
|---|---:|---:|---|
| A | 0.039638 | 0.038949 | PASS |
| B | 0.039689 | 0.038997 | PASS |

この時点では実アプリに強い歪みが残りました。09-11のPR #20最終改訂`3cf6642`でcycle単位複製を導入し、
再導入後にユーザーが2台のMacによるMeet + GPT-Liveの双方向到達と上記状態遷移の聴感品質を確認しました。
結果の記録は`6f64fbf`です。以前の持続的なガビガビ音・crackle・音切れは再現しませんでした。
これは開発版の合格であり、新しいRelease pkgの導入、全アプリのAEC、長時間の定量品質の合格ではありません。

途中の診断不備と反証は[再発防止記録](ROUTING_LESSONS.md)に集約しました。
修正前の4回の診断値を、最終改訂後の測定値に置き換えて記載しないでください。
