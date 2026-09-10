# N-process共通mixの実機検証

更新日: 2026-09-10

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
