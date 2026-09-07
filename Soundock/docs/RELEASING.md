# リリース手順

この手順は、Soundockを開発者本人または少人数のテスターへ配るためのものです。生成するpkgには
`Soundock.app`、HAL driver、control helper、LaunchDaemonが含まれます。インストールと更新には
管理者権限と再起動が必要です。

一般公開版として扱う前に、必ずnotarization/stapleと別Macでの導入試験を完了します。未公証pkgを
「誰でも安全に導入できる正式版」として配布しません。

## 事前条件

- Apple Developer Programのメンバーシップが有効である
- このMacのキーチェーンに、同じTeam IDの次の証明書と秘密鍵がある
  - `Developer ID Application`
  - `Developer ID Installer`
- Xcodeとcommand line toolsが利用できる
- working treeに意図しない変更がない

証明書の秘密鍵、`.p12`、Apple IDのパスワード、app-specific password、App Store Connect API keyを
リポジトリやGitHub Releaseへ保存してはいけません。

## リリースを作る

1. Xcode projectの`MARKETING_VERSION`をappとdriverで同じリリース版へ更新し、
   `CURRENT_PROJECT_VERSION`を前回配布物より大きい整数へ更新する。現在のリリース版は`0.2.0`である。
2. リリース対象のcommitを確認し、テスト、実機確認、既知制約を
   `STATUS.md`へ記録する。利用者に影響する変更は`../CHANGELOG.md`へ記録する。
3. キーチェーンに表示される証明書名を環境変数で渡してpkgを作成する。

   ```sh
   cd Soundock
   SOUNDOCK_DEVELOPER_ID_APPLICATION="Developer ID Application: Your Name (TEAMID)" \
   SOUNDOCK_DEVELOPER_ID_INSTALLER="Developer ID Installer: Your Name (TEAMID)" \
   ./Scripts/build-release-package.sh 0.2.1
   ```

   スクリプトはhost test、Release build、app/driver/helperの署名検証、pkg署名検証を行い、
   `.build/releases/Soundock-0.2.1.pkg`を生成する。署名できない場合は止まり、ad-hoc署名済みの
   代替pkgを作らない。

   pkgは`release-components.plist`によりappとdriverを固定パスの更新対象にし、bundle versionを理由に
   payloadをskipしない。これにより同じパスへ過去に入った異なるbuildとの混在を防ぐ。古いpkgを実行すれば
   downgradeも成立するため、公開済みversionとbuild番号を再利用しない。

4. pkgをAppleへnotarizeし、ticketをstapleする。認証情報を安全なKeychain profileまたはCI secretとして
   用意してから行う。この段階の自動化はDeveloper IDでの初回実行後に追加する。stapleはpkgを更新するため、
   完了後にchecksumを作り直す。

   ```sh
   cd .build/releases
   shasum -a 256 Soundock-0.2.1.pkg uninstall-soundock-0.2.1.sh \
     > Soundock-0.2.1.sha256
   ```

5. 作り直した`Soundock-<version>.sha256`でchecksumを確認する。
6. 署名したcommitへ`v0.2.1`形式のannotated tagを付け、GitHub Releaseへ公証済みpkg、
   uninstall script、checksum、リリースノートを掲載する。

## テスターの新規導入

1. GitHub Releaseから公証済みのpkgをダウンロードする。
2. Finderでpkgを開き、管理者認証をして導入する。
3. **Macを再起動する。** このpkgはcoreaudiodやLaunchDaemonを途中で再起動しない。
4. `/Applications/Soundock.app`を開き、緑色の`ドライバを検出`表示を確認する。
5. System Audio Recording権限を許可し、会議アプリの入力として`Soundock Virtual Device`を選ぶ。
6. repositoryを利用できるmaintainer環境では、`./Scripts/verify-installed.sh --release`でapp、driver、helper、
   LaunchDaemonが同じ配布チャンネルの識別子で揃っていることを確認する。

テスターは、OS版、Macの種類、pkg版、導入可否、再起動後のdriver検出、権限、音声確認結果を報告します。
エラーや音声トラブルの際、無関係なログ・録音・個人情報を添付しないようにします。

## 更新

1. Soundockと会議アプリを終了する。
2. 新しい公証済みpkgを導入する。pkgは同じパスのapp、driver、helper、plistを置き換える。
3. **Macを再起動する。**
4. `./Scripts/verify-installed.sh --release`を実行し、`Verified channel: com.kskwtnk.soundock`を確認する。
5. `Driver detected`と基本的な入力音声を確認する。

driver、helper、control protocol、永続化形式の互換性を壊す変更は、更新前に移行・ロールバック設計を
追加し、この文書とリリースノートに明記します。

## 削除

Releaseに添付した`uninstall-soundock-<version>.sh`を確認後、次をテスター本人が実行します。

```sh
sudo ./uninstall-soundock-0.2.0.sh --apply
```

その後にMacを再起動します。このスクリプトはapp、driver、helper、LaunchDaemonだけを削除し、`sudo`、
coreaudiodの停止、再起動を自動では実行しません。

## 現在の配布判断

`0.2.0`はDeveloper ID Application / Installerによるpkgの署名、Apple notarizationのAccepted、ticketのstaple、
Gatekeeper評価、展開後のapp・driver・helperの署名検証が完了しています。別Macへの上書き導入・再起動後、
QuickTimeでシステム音・マイクの両方を録音でき、収録ウィンドウを閉じて再度開いた後も音声が復帰することを
確認しました。clean machineでの新規導入・更新・削除、長時間安定性、Intel Macの互換性は未検証です。

`0.1.0`〜`0.1.4`はこの接続問題を切り分け・修正するための開発版previewでした。物理マイクのentitlement不足
（`0.1.1`で修正）、別MacでQuickTimeへ音声が届かない事象の切り分け（`0.1.2`）、共有バッファ更新の再開見逃し
（`0.1.3`で修正）、driver接続失敗後に自動再接続しない不具合（`0.1.4`で修正）を経て、`0.2.0`で解消を確認しました。
