# Soundock

Soundockは、ビデオ会議アプリとGPT-Liveの間で、会議相手・自分・GPTの音声を共有する目的で作成された、macOS向け仮想オーディオルーターです。

複数の入力や出力を設定する必要はなく、このアプリ単体でルーティングを実現できます。

## 必要な環境

- Apple Silicon搭載Mac、macOS 14.2以降
- インストール・アンインストールができる管理者アカウント
- 「システムオーディオ録音」と「マイク」の許可
- 48 kHzの音声出力、48 kHz対応のマイク、ヘッドホンまたはイヤホン

## インストールと使い方

1. [リリースページ](https://github.com/kskwtnk/soundock/releases)から、最新のpkgファイルをダウンロードする
2. 使用中の会議・録音アプリを終了し、Finderでpkgファイルを開いてインストールする
3. 音声ドライバとhelperの更新を反映するために、Macを再起動する
4. `/Applications/Soundock.app`を開き、メニューバーの波形アイコンから物理マイクを選ぶ
5. ビデオ会議アプリとChatGPTの入力を、両方とも`Soundock Virtual Device`に設定する
6. macOSに求められた「システムオーディオ録音」と「マイク」を許可する
7. 会議と音声会話を開始し、会議相手・自分・GPTの声が必要な相手へ届くことを確認する

利用中はSoundockを起動しておきます。操作画面はメニューバーの波形アイコンから開きます。
出力先は普段のヘッドホンのままで構いません。

アプリのアップデート時もpkgでapp・driver・helper一式を導入し、Macを再起動します。

## どの音が共有されるか

Soundock入力を使用中のアプリの再生音と、選んだマイクの音を混ぜて全利用アプリへ渡します。
入力を使わず再生している別の音楽アプリなどは取り込みません。

マイクが「なし」でも、対象アプリの再生音は共有します。

## 音が届かない場合

- 「要設定」の場合は、pkg導入後の再起動と`Soundock Virtual Device`の有無を確認します。
- マイクだけ届かない場合は、マイクの選択とmacOSのマイク許可を確認します。
- 再生音だけ届かない場合は、再生元アプリもSoundock入力を実使用中か確認します。
- 警告が出ている場合は、表示内容に沿って権限・マイクを確認します。
- 反響や持続的な歪みがある場合は、会議とGPT-Liveを終了し、ヘッドホンで片方ずつ再開します。

## アンインストール

Release添付の`uninstall-soundock-<version>.sh`をダウンロードし、内容を確認して実行します。
以下はv0.3.0の例です。

```sh
cd ~/Downloads
sudo /bin/sh ./uninstall-soundock-0.3.0.sh --apply
```

配布版app、driver、helper、LaunchDaemonを削除した後、Macを再起動します。
Debug開発版の導入・削除は[開発ガイド](Soundock/docs/DEVELOPMENT.md)を参照してください。

## 開発者向け

[開発ガイド](Soundock/docs/DEVELOPMENT.md)にビルド手順と関連文書へのリンクがあります。

Appleサンプル由来コードのライセンスは[Soundock/LICENSE.txt](Soundock/LICENSE.txt)にあります。
