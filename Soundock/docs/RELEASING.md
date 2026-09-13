# リリース手順

更新日: 2026-09-14。今回の対象は`v0.3.0`（app/driverのversion `0.3.0`、build `3`）です。
配布物は`Soundock.app`、HAL driver、control helper、LaunchDaemonを含むpkgです。
公開準備・ローカルbuildの合格と、公証済みpkgの公開完了は区別します。現在の到達点は[STATUS.md](STATUS.md)を参照してください。

## 事前条件

- XcodeとCommand Line Toolsが利用できる。
- Apple Developer Programと、同じTeam IDのDeveloper ID Application / Installer証明書・秘密鍵が利用できる。
- notarization認証をKeychain profileへ登録済み（確認環境では`SoundockNotary`。別の登録名なら置換）。
- 公開対象commitを確定でき、意図しないworking tree変更がない。
- pkgを別Macで導入・更新・削除でき、再起動と短い音声確認を実施できる。

証明書・秘密鍵・Apple IDのパスワード・API keyはリポジトリやReleaseへ保存しません。
以下はmaintainerが公開時に実行する手順です。HAL導入・削除・Mac再起動は利用者本人が実行します。

## 1. sourceと版番号を確定する

リポジトリ直下でbranch、commit、差分を確認します。

```sh
git status --short --branch
git rev-parse HEAD
git diff --check
```

`Soundock/Soundock.xcodeproj/project.pbxproj`の全app/driver configurationで
`MARKETING_VERSION = 0.3.0`、`CURRENT_PROJECT_VERSION = 3`を揃えます。
公開済みのversion/buildを別内容で再利用せず、後から作り直す場合も配布した番号との対応を記録します。

```sh
cd Soundock
./Scripts/build-local.sh
```

この手順は共通mix・client配送・診断を含むhost testとDebug build・署名検証を行います。
`build-release-package.sh`も同じ`test-host.sh`を呼びます。Debug/Releaseそれぞれの構成品は各buildで検証します。
同じsourceでDebug検証が済んでいる場合、文書だけの変更を理由にDebug buildを繰り返す必要はありません。
[要件](REQUIREMENTS.md)、[STATUS](STATUS.md)、[変更履歴](../CHANGELOG.md)、利用者READMEの整合を確認します。

## 2. Release pkgを作る

`Soundock/`で、Keychainに表示される実際の証明書名を指定します。

```sh
SOUNDOCK_DEVELOPER_ID_APPLICATION="Developer ID Application: Your Name (TEAMID)" \
SOUNDOCK_DEVELOPER_ID_INSTALLER="Developer ID Installer: Your Name (TEAMID)" \
./Scripts/build-release-package.sh 0.3.0
```

生成物は以下です。

- `.build/releases/Soundock-0.3.0.pkg`
- `.build/releases/uninstall-soundock-0.3.0.sh`
- `.build/releases/Soundock-0.3.0.sha256`（staple後に作り直す）

scriptはRelease app/driver/helperのbuild・署名、app/driverの版と識別子、helperの署名identifier、
pkg署名と固定pathへの置換policyを検査します。生成時点では未公証です。
現行のhelper buildはbuild機のarchitecture向けです。今回のpkgはarm64 helperを含むApple Silicon向けで、
app/driverがuniversalであることだけを根拠にIntel対応と案内しません。
署名に失敗した場合は停止し、ad-hoc版を公開用pkgにしません。

`release-components.plist`はapp/driverのrelocationとbundle versionによるpayload skipを無効にします。
古いpkgでも固定pathを置き換え得るため、ファイル名だけを新しくしたpkgや、同じversionで異なる内容を配布しません。

## 3. 公証・staple・配布物の検証

`Soundock/`から実行します。認証情報を直接コマンドへ書かず、登録済みのprofileを使います。

```sh
xcrun notarytool submit .build/releases/Soundock-0.3.0.pkg \
  --keychain-profile "SoundockNotary" --wait
xcrun stapler staple .build/releases/Soundock-0.3.0.pkg
xcrun stapler validate .build/releases/Soundock-0.3.0.pkg
pkgutil --check-signature .build/releases/Soundock-0.3.0.pkg
spctl --assess --type install --verbose=4 .build/releases/Soundock-0.3.0.pkg
```

`notarytool`の`Accepted`を確認してからstapleへ進みます。staple検証とGatekeeperの評価も成功した場合だけ
次へ進みます。公証の受付ID、対象commit、pkg名をリリース記録へ残し、失敗した提出を合格扱いにしません。

staple後にchecksumを更新して照合します。

```sh
cd .build/releases
shasum -a 256 Soundock-0.3.0.pkg uninstall-soundock-0.3.0.sh > Soundock-0.3.0.sha256
shasum -a 256 -c Soundock-0.3.0.sha256
```

## 4. 同じpkgで導入・更新・削除を確認する

前提は、Apple Silicon搭載Mac、macOS 14.2以降、48 kHz出力と対応mic、ヘッドホン、MeetとGPT-Live、会議相手役の別端末です。
別Macへ配る対象pkgとsha256を使い、会議中ではない時間に行います。

| 操作 | 手順と合格条件 |
|---|---|
| 新規導入 | Soundock未導入のMacでpkgをFinderから導入し再起動。appと`Soundock Virtual Device`が現れ、必要な権限を許可できる。 |
| 0.2.0から更新 | Soundockと音声アプリを終了し、同じpkgを上書き導入して再起動。appだけ差し替えない。app/driverがともに0.3.0 (3)でhelperも新payloadと一致する。 |
| 基本音声 | Soundockでmicを選び、MeetとChatGPTの入力を両方Soundockにする。別端末の会議相手の声とmicがGPTへ、GPTの返答とmicが会議相手へ届く。 |
| 音質と復帰 | Meetのみ→ChatGPT起動→Live待機→発話→発話終了→ChatGPT停止の順に確認。持続的な歪み・crackle・音切れがなく、終了後も品質を維持する。 |
| echoの確認 | 会議相手の声が相手へ繰り返し戻らず、GPTが自分の返答を再認識しない。consumer固有の処理に依存するため、アプリ名・版・設定も記録する。 |
| 削除 | 添付scriptで削除後に再起動。配布版app、仮想device、helper、LaunchDaemonが残らない。 |

maintainerは`Soundock/`で次を実行します。

```sh
./Scripts/verify-installed.sh --release
```

`Verified channel: com.kskwtnk.soundock`に加えて、表示されるapp/driverの**両方**が`0.3.0 (3)`であることを確認します。
このscriptはチャンネルと署名を検査しますが、版の一致や実際にロードされたdriverの世代までは保証しません。
再起動と基本音声確認も必要です。helperはpayloadのバイナリとSHA-256を比較できます（同じpkgの作成Macでは以下）。

```sh
shasum -a 256 \
  .build/control-service-release/com.kskwtnk.soundock.driver-control \
  /Library/PrivilegedHelperTools/com.kskwtnk.soundock.driver-control
```

system audioを確認するために、Soundock入力を使っていない別アプリを再生してQuickTimeで録る旧手順は使いません。
現行の取得対象とは異なります。新規・更新・削除の結果は、OS、Mac、mic/出力、アプリ版、pkg checksum、確認日とともに
STATUSへ記録します。未実施項目は明記し、以前のpkgやDebugでの合格を転記しません。

## 5. 公開する

公開前に、配布物の検証結果をSTATUSとCHANGELOGへ反映し、READMEの公開準備中表示を更新します。
[変更履歴の0.3.0](../CHANGELOG.md)をRelease本文の基礎とし、公開日、確認済み構成、未検証条件を記載します。
公開commitとbuild対象が一致することを確認して`v0.3.0`のannotated tagを付けます。
文書だけの追記を後から行った場合は、音声sourceとversionがbuild対象から変わっていないことを確認します。

GitHub Releaseに載せるのは、上で確認した同じpkg、削除script、sha256の3点です。
`.build`全体、Debug app、診断PCM、会議録音、個人の設定・認証情報は添付しません。

## 更新・ロールバック・削除

0.3.0はcontrol protocol / route bank ABI v3です。0.2.0のapp・driver・helperとの部分更新はできません。
更新中に古いhelperが動き続ける時間があるため、導入後はMacを再起動します。

戻す場合も、音声アプリを終了して旧版の公証済みpkg一式を導入し、再起動します。
0.2.0へ戻るとglobal取得・使用中process除外へ戻るため、MeetとGPT-Liveの双方向利用は同じ動作になりません。
ロールバックは音声仕様も戻す操作です。0.3.0からのロールバック実機結果は未取得です。

削除は利用者がダウンロード先で実行します。

```sh
sudo /bin/sh ./uninstall-soundock-0.3.0.sh --apply
```

その後にMacを再起動します。配布版app/driver/helper/LaunchDaemonを削除し、Debug開発版は残ります。
Debugだけの削除は[開発ガイド](../README.md)を参照してください。scriptは`sudo`、coreaudiod停止、再起動を自動実行しません。
