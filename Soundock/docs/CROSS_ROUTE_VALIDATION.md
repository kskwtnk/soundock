# client別交差routingの実機検証

更新日: 2026-09-10

この試験は、2つのprocessが`Soundock Dev Virtual Device`を同時に入力として使ったとき、各processへ
「physical micと相手processのoutput」だけが届くことを確認します。対象アプリをSoundockで選ぶ操作はありません。

## 前提

- macOS 14.2以降（最初の確認環境はmacOS 26.6.2、Apple Silicon）
- 48 kHzに設定した通常の物理outputと、有線または十分に音漏れを抑えたヘッドホン
- `./Scripts/build-local.sh`が成功していること
- 開発版driver/helperを`install-dev.sh`で導入し、Macを再起動していること
- `Soundock Dev.app`にSystem Audio Recordingを許可していること

試験toneがphysical micへ回り込むとdigital routeと区別できません。最初はSoundockのマイクを「なし」にします。

## 2 processの自動交差routing

`Soundock/`を作業directoryにしてfixtureをbuildし、Soundock Devを起動します。

```sh
/bin/sh ./Scripts/build-mix-minus-fixture.sh
open ".build/app/Build/Products/Debug/Soundock Dev.app"
```

別のTerminalで次を実行します。2つのprocessはそれぞれtoneを再生しながら、同じvirtual inputを録音します。

```sh
mkdir -p .build/cross-route-results
.build/mix-minus-fixture/consumer 440 1 .build/cross-route-results/a &
pid_a=$!
.build/mix-minus-fixture/consumer 660 1 .build/cross-route-results/b &
pid_b=$!
wait "$pid_a"
wait "$pid_b"
/usr/bin/python3 ./Scripts/analyze-mix-minus-fixture.py .build/cross-route-results/a-0.f32 440 660
/usr/bin/python3 ./Scripts/analyze-mix-minus-fixture.py .build/cross-route-results/b-0.f32 660 440
```

両方のanalyzerが`PASS`なら合格です。Aでは自身の440 Hzが0.001未満、相手の660 Hzが0.005超、Bでは
自身の660 Hzが0.001未満、相手の440 Hzが0.005超であることを確認します。これにより、単に2つのstemを
取得できるだけでなく、driverがprocessごとに異なる音を返したことまで検証できます。

## micとprocess数の境界

最初の2 process試験が通った後に、Soundockでphysical micを1つ選びます。同じ試験を繰り返し、両録音で
相手toneとmicが聞こえ、自身のtoneが含まれないことをヘッドホンで確認します。自動解析はtoneの分離だけを
判定し、micの音質は判定しません。

続いて次の境界を確認します。

- 1 process、マイク「なし」: 録音は無音
- 1 process、マイク選択: 録音にはmicだけが届く
- 同一processから2 IOProc: 両方に同じmixが届き、一方の停止で他方が壊れない
- 3つの異なるprocess: 全routeが無音になり、Soundockに「3つ以上」の警告が表示される

## 実アプリ

fixture合格後、ChatGPTと会議アプリの入力をどちらも`Soundock Dev Virtual Device`にします。Soundock側では
physical micを1つ選ぶだけです。次を別々に確認します。

- ChatGPTはphysical micと会議相手の声を聞き、ChatGPT自身の返答を聞かない
- 会議相手はphysical micとChatGPTの返答を聞き、会議アプリ自身の再生音を送り返されない
- Zoom、ChatGPT、Safari/Chrome Meetでinput client PIDとoutput processが一致する

最後のPID対応が一致しないアプリは、アプリ名を手動設定させるのではなくprocess treeやCore Audioの公開情報から
自動で対応付ける追加実装が必要です。この実機結果が得られるまでは対応済みと記載しません。

## 失敗時に保存する情報

- macOS、Mac、physical input/output、対象アプリとversion
- Soundock画面の警告とOSStatus
- analyzerの数値と`.f32`ファイル
- System Audio Recording / Microphone許可の有無
- 1/2/3 processのどの条件で失敗したか

録音にはmicや会議音声が含まれ得ます。共有せず、調査後に`.build/cross-route-results`を削除します。
