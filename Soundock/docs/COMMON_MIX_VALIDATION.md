# 共通mixの確認と音質診断

音声経路を変更した場合の回帰確認と、不具合が起きた場合の診断手順です。
現在のプロトタイプに追加の合格条件を設けるものではありません。

## 2 processの音声到達fixture

前提:

- macOS 14.2以降、通常出力48 kHz、低音量のヘッドホン
- 同じsourceからDebug app/driver/helperをbuildし、必要な導入とMac再起動を完了
- Soundock Devを起動し、マイクを「なし」にする。System Audio Recordingを許可する
- Soundock Dev Virtual Deviceを使用する他のアプリを終了する

導入方法は[開発ガイド](../README.md)を参照してください。リポジトリ直下で実行します。

```sh
/bin/sh ./Soundock/Scripts/run-common-mix-fixture.sh
```

このscriptは`build-common-mix-fixture.sh`で`SoundockCommonMixFixture.c`をbuildし、2 processを起動します。
440 Hzと660 Hzを再生しながら各clientが15秒間録音し、両録音で両toneが0.005超なら次を表示します。

```text
PASS: both clients received the common active-consumer mix
```

結果は`Soundock/.build/common-mix-results/`以下です。録音を保存するため、micは「なし」にし、tone以外の音を入れません。
このfixtureは音声の到達を確認します。聴感・echoは次の実アプリ確認で判断します。

## ビデオ会議アプリとGPT-Live

1. 2台の端末で同じビデオ会議に参加する。Soundock側はヘッドホンを使い、もう一方を会議相手役にする。
2. Soundockで物理micを選び、ビデオ会議アプリとChatGPTの入力を両方`Soundock Dev Virtual Device`にする。
3. 会議相手・Soundock側のmic・GPT-Liveの返答を順に発生させ、必要な相手へ届くことを確認する。
4. 会議のみ→ChatGPT起動→Live待機→Live発話→発話終了→ChatGPT停止を通して、持続的な歪み・音切れがないことを聴く。
5. 会議相手に自己音が繰り返し返らず、GPTが自身の返答を再認識しないことを確認する。

公開版では入力名を`Soundock Virtual Device`に置き換えます。echoの抑制は各アプリの処理にも依存します。

## Debug限定の音質診断

不具合を切り分ける場合に実行します。統計だけを保存し、PCM sampleは保存しません。
診断clientが1つ追加されるため、通常利用とclient数が異なります。

前提:

- 同じsourceのDebug app/driver/helperを用意し、必要な導入・再起動を完了
- System Audio RecordingとMicrophoneを許可し、ヘッドホンを使用
- Soundock、Soundock Dev、ビデオ会議アプリ、ChatGPT、Codexデスクトップを終了
- 利用アプリの入力をSoundock Dev Virtual Deviceへ設定済み

リポジトリ直下で実行します。

```sh
/bin/sh ./Soundock/Scripts/run-live-quality-diagnostics.sh
```

案内に従って音源とアプリの状態を切り替え、各10秒保持します。systemのみの段階では、入力も開いている
診断process自身が440 Hzを再生します。別の再生アプリを使う場合も、Soundock入力を実使用中である必要があります。

結果は`Soundock/.build/live-quality-results/<timestamp>/`へ保存します。
`timeline.jsonl`にapp・probe・phase markerをまとめ、`summary.txt`に各段階の差分を出力します。

- 配送に使うbank先頭ringのfill・underrun・discardを確認する。未読ringのoverrun合計で音質を判断しない。
- peak/RMS・clip・非有限値と、PCMの反復・欠落は別に見る。統計が正常でも聴感の異常を否定しない。
- 10秒間のframe rateにはtimer誤差がある。これだけでclock driftや補正の必要性を断定しない。
- 診断clientの結果だけで会議アプリが受けた音を断定せず、相手側の聴感と照合する。
- markerや内部統計が欠けたrunを正常と扱わず、別runの記録を時刻で突き合わせない。
