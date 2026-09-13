# Soundock

Soundockは、会議相手の声と自分のマイク音声をGPT-Liveへ渡し、GPT-Liveの返答を会議へ届けるmacOS向け
仮想オーディオルーターです。BlackHole、GarageBand、複数出力装置を別々に設定する必要はありません。

Soundockでマイクを1つ選び、会議アプリとChatGPTの入力を同じ`Soundock Virtual Device`に設定します。
普段のヘッドホンへの出力はそのまま使えます。

このREADMEは**v0.3.0向け**です。v0.3.0は公開準備中で、公開済みv0.2.0とは再生音を取り込む対象が変わります。
公開状況と実機確認の範囲は[実装状況](Soundock/docs/STATUS.md)を参照してください。

## 必要な環境

- Apple Silicon搭載Mac、macOS 14.2以降
- インストール・アンインストールができる管理者アカウント
- 「システムオーディオ録音」の許可と、マイクを使う場合は「マイク」の許可
- 48 kHzの音声出力と、48 kHz対応のマイク
- ヘッドホンまたはイヤホン

macOS 26.6.2・Apple Siliconで、Meet（Firefox）とChatGPTアプリの音声会話による双方向の音声到達と
聴感品質を確認しています。Zoom、Safari/ChromeのMeet、その他のOS・音声機器での
v0.3.0相当の動作は未検証です。今回の配布pkgはApple Silicon向けで、Intel Macでは利用できません。
詳細は[検証範囲](Soundock/docs/STATUS.md)にあります。

## インストールと使い方

1. [GitHub Releases](https://github.com/kskwtnk/soundock/releases)で対象版の公開を確認し、公証済みの
   `Soundock-<version>.pkg`をダウンロードします。
2. Soundockと使用中の会議・録音アプリを終了し、Finderでpkgを開きます。画面に従って管理者認証を行います。
3. **Macを再起動します。** 音声ドライバとhelperの更新を反映するために必要です。
4. `/Applications/Soundock.app`を開き、マイクを選びます。マイクを送らない場合は「なし」にします。
5. 会議アプリとChatGPTの入力を、両方とも`Soundock Virtual Device`に設定します。
6. macOSに求められた「システムオーディオ録音」と「マイク」を許可します。許可後も音が届かない場合は
   Soundockと利用アプリを開き直します。
7. 会議相手の声、自分の声、GPT-Liveの返答を順に試し、それぞれ必要な相手へ届くことを確認します。

入力としてSoundockを選ぶだけでなく、会議や音声会話を開始して入力を使用する必要があります。
Soundockは利用中も起動しておきます。出力先は普段のヘッドホンのままにし、Soundockへの出力切替は不要です。

### 更新

新しいpkgを上記と同じ手順で導入し、Macを再起動します。v0.2.0からはapp・driver・helper一式の更新が必要です。
appだけを差し替える方法では更新できません。

## どの音が共有されるか

- **Soundock入力を使用中のプロセスの再生音**と、選んだマイクの音を混ぜて共有します。
- MeetとGPT-Liveが両方Soundockを入力にすると、両方の再生音が同じ仮想入力に入ります。
- Soundock入力を使わず再生している別の音楽アプリなどは取り込みません。
- 同じブラウザ音声プロセス内の別タブは区別されず、そこからの再生音が含まれる場合があります。
- マイクが「なし」でも、対象プロセスの再生音は共有します。

v0.2.0の「全体の再生音を取り込み、Soundock入力を使用中のプロセスを除外する」動作から変更しています。
録音アプリでSoundockを選ぶだけで、他の全アプリの再生音が録れるわけではありません。

Soundockは全アプリに同じ音を渡し、受信先自身の再生音も含めます。自己音の再送・再認識を抑えられるかは
各アプリのエコーキャンセル等に依存します。Soundock独自のエコーキャンセルはありません。
ヘッドホンを使っても、すべてのアプリ・設定で自己音が除去される保証はありません。

## 音が届かない場合

- 「要設定」と表示される場合は、pkg導入後の再起動と`Soundock Virtual Device`の有無を確認してください。
  「ドライバを検出」はデバイスの存在を示し、音声到達そのものを保証する表示ではありません。
- マイクだけ届かない場合は、選択が「なし」になっていないかと、macOSのマイク許可を確認してください。
- 再生音だけ届かない場合は、再生元もSoundock入力を実使用中か確認してください。入力と再生が別の
  helperプロセスになるアプリでは取り込めないことがあります。
- 警告が出ている場合は、その内容に沿って権限・マイクを確認します。tapの開始失敗は権限拒否とは限りません。
- 反響や持続的な歪みがある場合は、会議とGPT-Liveを一度終了し、ヘッドホンで片方ずつ再開してください。
  再現するアプリの組合せと発生状態を[Issue](https://github.com/kskwtnk/soundock/issues)で報告できます。

## アンインストール

Releaseに添付されている`uninstall-soundock-<version>.sh`をダウンロードし、内容を確認して実行します。
v0.3.0のファイル名での例です。

```sh
cd ~/Downloads
sudo /bin/sh ./uninstall-soundock-0.3.0.sh --apply
```

`--apply`で配布版app、音声ドライバ、helper、LaunchDaemonを削除し、完了後に利用者がMacを再起動します。
スクリプトは音声サービスやMacを自動で再起動しません。Debug開発版は別管理です。
開発版の削除は[開発ガイド](Soundock/README.md)を参照してください。

## 開発者向け

[開発ガイド](Soundock/README.md)にソース構成とローカルビルド手順があります。
[文書案内](Soundock/docs/README.md)から要件・構成・検証・公開手順を参照できます。
ルーティング変更前には[過去の判断と再発防止](Soundock/docs/ROUTING_LESSONS.md)を読んでください。
Appleサンプル由来コードのライセンスは[Soundock/LICENSE.txt](Soundock/LICENSE.txt)にあります。
