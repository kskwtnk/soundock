# チーム向けpreviewリリース手順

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

1. appとdriverの`CFBundleShortVersionString`を同じリリース版へ更新する。現在の修正候補版は
   `0.1.3`である。
2. リリース対象のcommitを確認し、テスト、実機確認、既知制約を
   `IMPLEMENTATION_STATUS.md`へ記録する。
3. キーチェーンに表示される証明書名を環境変数で渡してpkgを作成する。

   ```sh
   cd Soundock
   SOUNDOCK_DEVELOPER_ID_APPLICATION="Developer ID Application: Your Name (TEAMID)" \
   SOUNDOCK_DEVELOPER_ID_INSTALLER="Developer ID Installer: Your Name (TEAMID)" \
   ./Scripts/build-release-package.sh 0.1.0
   ```

   スクリプトはhost test、Release build、app/driver/helperの署名検証、pkg署名検証を行い、
   `.build/releases/Soundock-0.1.0.pkg`を生成する。署名できない場合は止まり、ad-hoc署名済みの
   代替pkgを作らない。

4. pkgをAppleへnotarizeし、ticketをstapleする。認証情報を安全なKeychain profileまたはCI secretとして
   用意してから行う。この段階の自動化はDeveloper IDでの初回実行後に追加する。stapleはpkgを更新するため、
   完了後にchecksumを作り直す。

   ```sh
   cd .build/releases
   shasum -a 256 Soundock-0.1.0.pkg uninstall-soundock-0.1.0.sh \
     > Soundock-0.1.0.sha256
   ```

5. 作り直した`Soundock-<version>.sha256`でchecksumを確認する。
6. 署名したcommitへ`v0.1.0`形式のannotated tagを付け、GitHubのprivate Releaseへ公証済みpkg、
   uninstall script、checksum、リリースノートを掲載する。

## テスターの新規導入

1. GitHub Releaseから公証済みのpkgをダウンロードする。
2. Finderでpkgを開き、管理者認証をして導入する。
3. **Macを再起動する。** このpkgはcoreaudiodやLaunchDaemonを途中で再起動しない。
4. `/Applications/Soundock.app`を開き、緑色の`ドライバを検出`表示を確認する。
5. System Audio Recording権限を許可し、会議アプリの入力として`Soundock Virtual Device`を選ぶ。

テスターは、OS版、Macの種類、pkg版、導入可否、再起動後のdriver検出、権限、音声確認結果を報告します。
エラーや音声トラブルの際、無関係なログ・録音・個人情報を添付しないようにします。

## 更新

1. Soundockと会議アプリを終了する。
2. 新しい公証済みpkgを導入する。pkgは同じパスのapp、driver、helper、plistを置き換える。
3. **Macを再起動する。**
4. `Driver detected`と基本的な入力音声を確認する。

driver、helper、control protocol、永続化形式の互換性を壊す変更は、更新前に移行・ロールバック設計を
追加し、この文書とリリースノートに明記します。

## 削除

Releaseに添付した`uninstall-soundock-<version>.sh`を確認後、次をテスター本人が実行します。

```sh
sudo ./uninstall-soundock-0.1.0.sh --apply
```

その後にMacを再起動します。このスクリプトはapp、driver、helper、LaunchDaemonだけを削除し、`sudo`、
coreaudiodの停止、再起動を自動では実行しません。

## 現在の配布判断

Developer ID Application / Installerによる`0.1.0` pkgの署名、Apple notarizationのAccepted、ticketのstaple、
Gatekeeper評価、展開後のapp・driver・helperの署名検証は完了しています。clean machineでの新規導入・更新・削除は
未検証です。また、長時間安定性、再接続、対応macOS・Intel Macの互換性もリリースゲートを満たしていません。最初の
pkgは、範囲を限定したpreviewとして検証します。

`0.1.0`には物理マイク用entitlementがなく、物理マイクのTCC許可を要求できません。`0.1.1`では物理マイク許可まで
確認しましたが、別MacのQuickTimeへマイク音・システム音声が届かない事象を確認しています。`0.1.2`はcallbackと
ring統計を表示する診断用previewであり、入力経路の原因を切り分けるまで通常利用向けには配布しません。

`0.1.3`ではgeneration更新後の再開見逃しと診断CSVの列数不一致を修正しています。
Apple公証Accepted、staple、ticket検証、Gatekeeper評価、staple後のchecksum照合は完了しました。
別Macでの無音解消は未確認です。別Mac確認は、既存版の上書き導入と再起動（アンインストール不要）で行います。
QuickTimeの新規オーディオ収録を開いた状態でSoundockの診断を開始し、システム音を再生してマイクへ発声します。
合格条件は実録音で両方の音を確認でき、QuickTimeの収録ウィンドウを閉じて再度開いた後も音声が復帰することです。
CSVは開始直後にデータ行が入り、継続中は毎秒増える必要があります。まだ無音の場合、診断停止後も表示される
保存先のCSVでControl、input/tap callback、mixed write/readのどこが止まっているかを判定します。

## 0.1.3後のdriver接続修正版の検証

現時点は未リリースのソース修正で、修正版の公証済みpkgはまだ作成していない。別Macの0.1.3 CSVでは
入力callbackが動作している一方、mixed read indexは約19秒間0だった。初回接続失敗後の再試行とhelperの
共有状態競合を修正したが、実機での直接原因・無音解消は未確定である。

修正を含むcommitに新しい版を割り当て、上記のDeveloper ID署名・公証・stapleを終えたpkgが用意できてから、
既存の導入先で次を行う。既存の0.1.3 pkgの再導入では修正を検証できない。

1. SoundockとQuickTimeを終了し、修正版pkgで上書き導入してMacを再起動する。アンインストールは不要。
2. `/Applications/Soundock.app`を開き、物理マイクを選択する。QuickTimeの新規オーディオ収録で
   `Soundock Virtual Device`を入力に選び、Soundockの診断を開始する。
3. システム音を再生し、マイクへ発声して約20秒録音する。診断のdriver欄が共有メモリ接続済みになるか、
   App→Driverの読出し位置が増えるかを確認する。
4. QuickTimeの収録ウィンドウを閉じ、再度開いて同じ入力を選び、音声の復帰を確認する。
5. 診断を停止しCSVを保存する。合格条件は録音でシステム音・マイクの両方を聞けること、再度開いた後も復帰し、
   読出しが進むこと。共有メモリ接続済みの表示だけでは合格にしない。

CSV v5の`driver_ready_generation`は、空欄なら未確認（旧helperまたは接続待ち）、0ならdriverのmapping受領未完了。
正数かつ`mixed_generation`と一致すればdriverは同じmappingを公開済みである。それでも`mixed_read_index`が
増えない場合はHALの入力処理側を調査し、0/空欄が続く場合はdriver→helperの接続・認証・mapping側を調査する。
CSVには音声sampleを含めない。今回の修正はdriver接続回復のhost test済みであり、OS起動順序・coreaudiod sandbox・
Developer IDでの接続を含む実機試験の代替にはならない。
