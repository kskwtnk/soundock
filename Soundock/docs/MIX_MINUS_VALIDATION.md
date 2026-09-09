# Per-client mix-minus実機検証

状態: 未実施。host test成功は、以下の実機合格を意味しない。

## 前提・導入

macOS 14.2以降、System Audio Recording許可、48 kHz出力、ヘッドホンを用意する。
音がmicを介して戻る経路を除くため、最初はmic `None`、通常出力は低音量のヘッドホンにする。
既存会議・録音と配布版Soundockを終了する。Dev専用のapp/driver/helperを使い、配布版は上書きしない。

リポジトリルートでビルドする。インストールスクリプトの引数は相対パスを拒否するため、`REPO_DIR`は絶対パスで指定する。

```sh
REPO_DIR="/absolute/path/to/soundock"
cd "$REPO_DIR"
sh "$REPO_DIR/Soundock/Scripts/build-local.sh"
sh "$REPO_DIR/Soundock/Scripts/build-mix-minus-fixture.sh"
```

以下は**ユーザー自身が実行する管理者操作**。driverとhelperを更新し、Macを再起動する。
更新中は音声アプリへ影響するため、会議中には実施しない。SIP変更は不要。

```sh
sudo "$REPO_DIR/Soundock/Scripts/install-dev.sh" --apply \
  "$REPO_DIR/Soundock/.build/driver/Build/Products/Debug/SoundockDevDriver.driver" \
  "$REPO_DIR/Soundock/.build/control-service-dev/com.kskwtnk.soundock.driver-control.dev"
```

再起動後、今回buildした `"$REPO_DIR/Soundock/.build/app/Build/Products/Debug/Soundock Dev.app"` を起動する。
v2の公開版appを同時起動しない。Audio MIDI設定でSoundockは入力2chだけ、出力候補なしを確認する。

別ターミナルで、driverのclientライフサイクルとappのroute準備結果を同時に採取する。

```sh
/usr/bin/log stream --level info --style compact \
  --predicate 'eventMessage CONTAINS[c] "Soundock registered client" OR eventMessage CONTAINS[c] "Soundock IO action" OR eventMessage CONTAINS[c] "Soundock device IO" OR eventMessage CONTAINS[c] "Soundock observed ProcessInput" OR eventMessage CONTAINS[c] "Soundock pruned" OR eventMessage CONTAINS[c] "Soundock route prepare" OR eventMessage CONTAINS[c] "Soundock tap ready" OR eventMessage CONTAINS[c] "Soundock route process unavailable" OR eventMessage CONTAINS[c] "Soundock route tap unavailable" OR eventMessage CONTAINS[c] "Soundock routes:"'
```

合格時は、最初のStartIO直後は明示されたclientだけがactiveになり、続いて
`Soundock observed ProcessInput client ...` が各clientについて出る。最終的に
`routes: clients 2, processes 2, ready 1 failures 0x0` が観測される。`clients 20+`や
`failures 0x1`はTCC許可ではなく、古いHAL登録または解決不能PIDを示す。

## 0 / 1 consumer

0: 録音・会議・fixtureを全て閉じ、30秒待つ。app/coreaudiodがcrashせず、通常の再生が続くこと。
次の非RTログで `clients 0, processes 0` を確認する。private tap破棄後にこの状態を記録する。

```sh
/usr/bin/log stream --level info --predicate 'eventMessage CONTAINS "Soundock routes:"'
```

1: AをSoundock入力にし、A自身と通常出力のBから区別できる音声を再生する。
Aの録音でBは聞こえ、A自身は聞こえないこと。次にphysical micを選び、声が追加されること。
`None`へ戻すと声だけが消えること。mic試験時もヘッドホンを維持する。

## 2 / 3 consumerの定量fixture

fixtureは1 process内で通常出力toneとSoundock入力IOProcを同時に起動し、15秒間のstereo Float32を保存する。
以下は音を再生するため、ユーザーが明示的に実行する。各processのPIDを標準エラーへ表示する。

```sh
"$REPO_DIR/Soundock/.build/mix-minus-fixture/consumer" 440 1 "$REPO_DIR/Soundock/.build/mix-minus-fixture/A" &
"$REPO_DIR/Soundock/.build/mix-minus-fixture/consumer" 660 1 "$REPO_DIR/Soundock/.build/mix-minus-fixture/B" &
wait
python3 "$REPO_DIR/Soundock/Scripts/analyze-mix-minus-fixture.py" "$REPO_DIR/Soundock/.build/mix-minus-fixture/A-0.f32" 440 660
python3 "$REPO_DIR/Soundock/Scripts/analyze-mix-minus-fixture.py" "$REPO_DIR/Soundock/.build/mix-minus-fixture/B-0.f32" 660 440
```

A/Bを同様に起動し、さらに以下を同時実行して3 consumersを試す。

```sh
"$REPO_DIR/Soundock/.build/mix-minus-fixture/consumer" 880 1 "$REPO_DIR/Soundock/.build/mix-minus-fixture/C" &
```

3者の録音は次で判定する（A/Bも上のコマンドで同時に再起動しておく）。

```sh
python3 "$REPO_DIR/Soundock/Scripts/analyze-mix-minus-fixture.py" "$REPO_DIR/Soundock/.build/mix-minus-fixture/A-0.f32" 440 660 880
python3 "$REPO_DIR/Soundock/Scripts/analyze-mix-minus-fixture.py" "$REPO_DIR/Soundock/.build/mix-minus-fixture/B-0.f32" 660 440 880
python3 "$REPO_DIR/Soundock/Scripts/analyze-mix-minus-fixture.py" "$REPO_DIR/Soundock/.build/mix-minus-fixture/C-0.f32" 880 440 660
```

合格: 全出力がPASS。先頭・末尾2秒を除き、self振幅<0.001、cross振幅>0.005。
全無音は不合格。音量・出力sample rate・権限が前提どおりか確認して記録する。
実HALがhost ID 0だけで`ReadInput`/`ProcessInput`を要求する、または`ProcessInput`へclientIDを渡さないなど、
client別deliveryが成立しなければ、この設計の実機ゲートは不合格。
その場合に未知IDへ共通mixを返す回避はしない。

## 同一process複数client

Aの第2引数を `2` とし、Bのtoneを同時再生する。A-0/A-1の両方が440を除外し660を含むこと。
HALが2 IOProcを異なるclientIDとして登録したか、非RTログの `Soundock registered client ... process ...` で照合する。
同じPID・異なるIDが得られなければ、fixture成功だけで「同一PID複数client検証済み」としない。

## 実アプリとlifecycle

ChatGPT LiveとMeet/ZoomをそれぞれSoundock入力にする。各出力は相手側の録音/入力メーターへ届き、
自身の録音には戻らないこと。会議アプリのAEC/AGCによる音量変化はfixture結果と分けて記録する。
3者も同じ期待（A=B+C、B=A+C、C=A+B）で確認する。

consumer起動・終了・再起動、Soundock app終了・再起動、mic None↔physical、System Audio Recording拒否、
mic拒否を各3回行う。再接続後に古いtone/発話の末尾が再生されず、crashや持続feedbackがないこと。
権限不足・route準備中は無音が合格。権限復帰後は通常pollと再試行を含め10秒待って判定する。
helper再接続の自動処理はhost testで確認し、実system helper再起動は管理者による導入・再起動シナリオで確認する。

最後に通常構成で10分動かし、音切れ、CPU、latency、ring underrun/overrunを記録する。
8時間・Intel・他OS・Developer ID版は別試験とする。外部network echoの完全防止と独自AECは今回の対象外。
