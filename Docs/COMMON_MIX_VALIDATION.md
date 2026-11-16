# 共通mixの確認と音質診断

音声経路を変更した場合の回帰確認と、不具合が起きた場合の診断手順です。

## 複数入力に音が届くか確認する

前提:

- macOS 14.2以降、通常出力48 kHz、低音量のヘッドホン
- 同じsourceからDebug app/driver/helperをbuildし、必要な導入とMac再起動を完了
- Soundock Devを起動し、System Audio Recordingとマイクを許可する
- マイクと再生音を識別できる、別アプリの2つの録音・通話clientを用意する
- 録音結果を保存する場合は周囲の人の同意を得て、不要になった録音を削除する

導入方法は[開発ガイド](DEVELOPMENT.md)を参照してください。

1. 2つの入力`Soundock Dev 1`と`Soundock Dev 2`が表示されることを確認する
2. 一方のclientに`Soundock Dev 1`、もう一方に`Soundock Dev 2`を設定し、「Soundockを入力にしているものだけ」を選ぶ
3. 各clientから異なる音を再生し、もう一方の入力には届き、再生元自身の入力には届かないことを確認する
4. マイクを選び、両方の入力にマイクの音が届くことを確認する
5. 同じ入力を2つのclientが使う場合、その入力の両clientへ同じ音声が届き、どちらの自己再生音も含まれないことを確認する
6. 「入力を追加」で3つ目を追加し、アプリとMacの再起動後も表示されることを確認する

clientの所有アプリを判別できない場合、再生音は安全側に除外されます。
同じブラウザのタブは別clientとして分離できないため、別アプリを使ってください。
旧`run-common-mix-fixture.sh`は自己音を含む単一入力方式向けであり、この検証には使いません。

合成音で確認する場合は、マイクを「なし」にし、接続済みの`External Headphones`を用意して次を実行します。
試験アプリだけがこの出力先を直接使い、見つからない場合は再生せずに失敗します。
10秒の合成音を送り、音声サンプルは保存せず周波数別の統計を記録します。
最後の6秒間を50ミリ秒ずつに区切り、各区間の周波数別の振幅を判定します。
対象の音が各区間で中央値の半分を超え、除外対象が対象音の5%未満であることと、試験アプリ自身の入出力のtimestampに欠落や不連続がないことを確認します。
50ミリ秒より短い音切れや混入をすべて検出できるわけではなく、この判定だけで音質全体を保証するものではありません。
旧形式の統計には50ミリ秒ごとの振幅がないため、新しい判定には使えません。

```sh
/bin/sh ./Scripts/run-multi-hal-probe.sh shared
```

3つの入力を用意した場合、同じ再生processを複数のtapで取得できるかも確認できます。

```sh
/bin/sh ./Scripts/run-multi-hal-probe.sh triple
```

既定では、各試験アプリ自身を対象に`CATapMuted`のprocess tapを作成してから合成音を開始します。
tapの作成や設定確認に失敗した場合は再生を開始しません。
音を聞いて確認する場合は、第2引数に`audible`を指定します。
どちらの場合も`External Headphones`以外には出力しません。

```sh
/bin/sh ./Scripts/run-multi-hal-probe.sh shared audible
```

再生専用の3つ目の試験アプリを加え、取り込みモードによる違いを判定できます。
それぞれSoundock Devで対応するモードを選んで実行します。
再生専用アプリのrender callbackも確認します。

```sh
# 「すべてのシステム音」
/bin/sh ./Scripts/run-multi-hal-probe.sh scope-all silent
# 「Soundockを入力にしているものだけ」
/bin/sh ./Scripts/run-multi-hal-probe.sh scope-limited silent
```

## ビデオ会議アプリとGPT-Live

1. 2台の端末で同じビデオ会議に参加する。Soundock側はヘッドホンを使い、もう一方を会議相手役にする
2. Soundockで物理micを選び、ビデオ会議アプリに`Soundock Dev 1`、ChatGPTに`Soundock Dev 2`を設定する
3. 会議相手・Soundock側のmic・GPT-Liveの返答を順に発生させ、必要な相手へ届くことを確認する
4. 会議のみ→ChatGPT起動→Live待機→Live発話→発話終了→ChatGPT停止を通して、持続的な歪み・音切れがないことを聴く
5. 会議相手に自己音が繰り返し返らず、GPTが自身の返答を再認識しないことを確認する

同じ入力を使うアプリ同士の再生音は共有されません。
入力モニターなど別アプリによる再取り込みは防止対象ではありません。

## 低いサンプルレートのマイクと切り替え

前提は、変更を含むDebug app/driver/helperのbuild・導入を完了し、通常版を終了してSoundock Devだけを起動していることです。マイク許可を与え、会議相手役の端末か録音アプリでSoundock Devの入力音声を確認します。

1. 内蔵マイクで音声が届くことを確認し、AirPodsなど24 kHzのマイクへ切り替える
2. マイクの声と対象アプリの再生音が両方届き、メニューを開いて別の入力を選べることを確認する
3. 内蔵マイクへ戻し、AirPodsへの切り替えも繰り返す。古い音声の再生、持続的な音切れ・歪み、操作不能がないことを確認する
4. AirPodsを選択した状態でSoundock Devを終了・起動し、操作できることと音が届くことを確認する
5. AirPodsの接続を外し、メニューを操作して内蔵マイクへ切り替えられることを確認する
6. 再生音の2つのモードで同じ確認を行う

合格条件は、マイクのサンプルレートをSoundockが48 kHzへ変更せず、音声が届き、操作が続けられ、音声経路の開始・停止が連発しないことです。24 kHzからの変換で元のマイクの音質が向上するとは扱いません。聴感と遅延は相手側で確認します。

## Debug限定の音質診断

複数入力の経路では、稼働中の入力ごとにtap・mix統計を記録します。
要約には入力ごとの統計と、従来どおり先頭の稼働中入力の統計を表示します。
以下の手順の結果だけで音質や音声経路の正常性を判断しないでください。
統計だけを保存し、PCM sampleは保存しません。
診断clientが1つ追加されるため、通常利用とclient数が異なります。

前提:

- 同じsourceのDebug app/driver/helperを用意し、必要な導入・再起動を完了
- System Audio RecordingとMicrophoneを許可し、ヘッドホンを使用
- Soundock、Soundock Dev、ビデオ会議アプリ、ChatGPT、Codexデスクトップを終了
- 利用アプリの入力をSoundock Devへ設定済み

リポジトリ直下で実行します。

```sh
/bin/sh ./Scripts/run-live-quality-diagnostics.sh
```

案内に従って音源とアプリの状態を切り替え、各10秒保持します。
systemのみの段階では、入力も開いている診断process自身が440 Hzを再生します。
開発中の複数入力では、診断process自身の再生音はその入力から除外されます。
「Soundockを入力にしているものだけ」で別の再生アプリを使う場合も、Soundock入力を実使用中である必要があります。

結果は`.build/live-quality-results/<timestamp>/`へ保存します。
`timeline.jsonl`にapp・probe・phase markerをまとめ、`summary.txt`に各段階の差分を出力します。

- 音声経路に使うbank先頭ringのfill・underrun・discardを確認する
- peak/RMS・clip・非有限値と、PCMの反復・欠落は別に見る。統計が正常でも聴感の異常を否定しない
- 10秒間のframe rateにはtimer誤差がある。これだけでclock driftや補正の必要性を断定しない
- 診断clientの結果だけで会議アプリが受けた音を断定せず、相手側の聴感と照合する
- markerや内部統計が欠けたrunを正常と扱わず、別runの記録を時刻で突き合わせない
