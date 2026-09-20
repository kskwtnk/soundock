# Soundock

Soundockは、ビデオ会議アプリとChatGPTの音声会話（GPT-Live）の間で、会議相手・自分・GPTの音声を
共有するmacOS向け仮想オーディオルーターです。

Soundockで物理マイクを選び、ビデオ会議アプリとChatGPTの入力を同じ`Soundock Virtual Device`に設定します。
BlackHole、GarageBand、複数出力装置の個別設定は不要で、普段のヘッドホンへの出力をそのまま使えます。
この機能で利用目的を満たしており、プロトタイプとして完成しています。

このREADMEは**v0.3.0向け**です。公開済みのv0.2.0とは再生音を取り込む対象が異なります。
v0.3.0の配布状態は[実装状況](Soundock/docs/STATUS.md)を参照してください。

## 必要な環境

- Apple Silicon搭載Mac、macOS 14.2以降（今回のpkgはIntel Mac非対応）
- インストール・アンインストールができる管理者アカウント
- 「システムオーディオ録音」の許可と、マイクを使う場合は「マイク」の許可
- 48 kHzの音声出力、48 kHz対応のマイク、ヘッドホンまたはイヤホン

ZoomアプリやMeet（Firefox・Chrome）とGPT-Liveでの利用をユーザーが確認しています。

## インストールと使い方

1. [GitHub Releases](https://github.com/kskwtnk/soundock/releases)で対象版の公開を確認し、公証済みの
   `Soundock-<version>.pkg`をダウンロードします。
2. Soundockと使用中の会議・録音アプリを終了し、Finderでpkgを開いて管理者認証を行います。
3. **Macを再起動します。** 音声ドライバとhelperの更新を反映するために必要です。
4. `/Applications/Soundock.app`を開き、物理マイクを選びます。マイクを送らない場合は「なし」にします。
5. ビデオ会議アプリとChatGPTの入力を、両方とも`Soundock Virtual Device`に設定します。
6. macOSに求められた「システムオーディオ録音」と「マイク」を許可します。音が届かない場合は
   Soundockと利用アプリを開き直します。
7. 会議と音声会話を開始し、会議相手・自分・GPTの声が必要な相手へ届くことを確認します。

利用中はSoundockを起動しておきます。出力先は普段のヘッドホンのままで構いません。
更新も同じ手順です。v0.2.0からはapp・driver・helper一式の更新が必要で、appだけの差し替えでは更新できません。

## どの音が共有されるか

- Soundock入力を実使用中のアプリの再生音と、選んだマイクの音を混ぜて全利用アプリへ渡します。
- 入力を使わず再生している別の音楽アプリなどは取り込みません。
- 取得はprocess単位です。同じブラウザ音声process内の別タブは区別せず、入力と再生が別processのアプリでは取り込めない場合があります。
- マイクが「なし」でも、対象アプリの再生音は共有します。

共有する音には受信先自身の再生音も含まれます。自己音の再送・再認識の抑制は各アプリのエコーキャンセル等に
依存し、Soundock独自のエコーキャンセルはありません。

## 音が届かない場合

- 「要設定」の場合は、pkg導入後の再起動と`Soundock Virtual Device`の有無を確認します。
- マイクだけ届かない場合は、マイクの選択とmacOSのマイク許可を確認します。
- 再生音だけ届かない場合は、再生元アプリもSoundock入力を実使用中か確認します。
- 警告が出ている場合は、表示内容に沿って権限・マイクを確認します。
- 反響や持続的な歪みがある場合は、会議とGPT-Liveを終了し、ヘッドホンで片方ずつ再開します。
  再現する組合せと発生状態を[Issue](https://github.com/kskwtnk/soundock/issues)で報告できます。

## アンインストール

Release添付の`uninstall-soundock-<version>.sh`をダウンロードし、内容を確認して実行します。v0.3.0の例です。

```sh
cd ~/Downloads
sudo /bin/sh ./uninstall-soundock-0.3.0.sh --apply
```

配布版app、driver、helper、LaunchDaemonを削除した後、Macを再起動します。スクリプトは自動再起動しません。
Debug開発版の導入・削除は[開発ガイド](Soundock/README.md)を参照してください。

## 開発者向け

[開発ガイド](Soundock/README.md)にビルド手順と関連文書へのリンクがあります。
Appleサンプル由来コードのライセンスは[Soundock/LICENSE.txt](Soundock/LICENSE.txt)にあります。
