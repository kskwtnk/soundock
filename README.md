# Soundock

Soundockは、Macのシステム音声と物理マイクを1つの仮想入力へまとめ、ZoomやGoogle Meetなどへ渡す
macOS向け仮想オーディオルーターです。BlackHole、GarageBand、複数出力装置を個別に設定する必要はありません。

## 必要な環境

- macOS 13.0以降
- システム音声も共有する場合はmacOS 14.2以降
- インストールとアンインストールができる管理者アカウント
- システム音声には「システムオーディオ録音」、マイクには「マイク」の許可

現在の検証済み環境と未検証条件は[実装状況](Soundock/docs/STATUS.md)を確認してください。

## インストール

1. [GitHub Releases](https://github.com/kskwtnk/soundock/releases)から公証済みの
   `Soundock-<version>.pkg`をダウンロードします。
2. Finderでpkgを開き、画面の案内に従ってインストールします。管理者認証が必要です。
3. **Macを再起動します。** 音声ドライバを確実に読み込むために必要です。
4. `/Applications/Soundock.app`を開きます。
5. macOSから求められた「システムオーディオ録音」と「マイク」を許可します。
6. Soundockで使用する物理マイクを選びます。システム音声だけを送る場合は`None`を選びます。
7. Zoom、Google Meetなどの入力デバイスで`Soundock Virtual Device`を選びます。

Soundockは入力デバイスです。macOSの出力先は、普段使用しているスピーカーまたはヘッドホンのままで構いません。

### 更新

Soundockと使用中の会議・録音アプリを終了し、新しいpkgを同じ手順でインストールしてからMacを再起動します。

## アンインストール

Releaseに添付されている`uninstall-soundock-<version>.sh`をpkgと同じフォルダへダウンロードし、
内容を確認してからターミナルで次を実行します。

```sh
cd ~/Downloads
chmod +x uninstall-soundock-<version>.sh
sudo ./uninstall-soundock-<version>.sh --apply
```

完了後にMacを再起動します。このスクリプトは`Soundock.app`、音声ドライバ、control helper、
LaunchDaemonだけを削除します。スクリプト自身が`sudo`を実行したり、音声サービスやMacを自動で再起動したりはしません。

ソースを取得済みの場合は、同じ処理を行う`Soundock/Scripts/uninstall-soundock.sh`も利用できます。

## 公開版0.2.0の動作

- システム音声はアプリを個別指定せず、全体を取り込みます。
- マイクは`None`または物理マイクを選択できます。
- `Soundock Virtual Device`を使用中のプロセス自身の再生音は、フィードバック防止のため自動で除外します。
- Soundockは仮想出力やモニター出力を公開しません。

プロセス単位の除外には制約があります。たとえばChatGPT LiveがSoundockを入力として使用中の場合、
同じChatGPTプロセスの再生音も共有されません。詳しくは[現行アーキテクチャ](Soundock/docs/ARCHITECTURE.md)を
参照してください。

## 開発中の変更

現在のsourceはper-client mix-minusへの変更実装済み・実機未検証です。各consumerには自分のprocess出力だけを
除いた入力を返す構成です。公開済みpkgの確認結果とは異なります。
[状態](Soundock/docs/STATUS.md)と[Dev版での実機検証手順](Soundock/docs/MIX_MINUS_VALIDATION.md)を参照してください。

## 開発者向け

ソース構成、ローカルビルド、開発用driverの導入手順は[開発ガイド](Soundock/README.md)にあります。
文書の役割と正本は[ドキュメント案内](Soundock/docs/README.md)を参照してください。

Appleサンプル由来コードのライセンスは[Soundock/LICENSE.txt](Soundock/LICENSE.txt)にあります。
