# 配布する場合の手順

署名済みpkgの作成・公証・公開手順です。
コマンドはv0.5.0（app/driver version `0.5.0`、build `6`）を例にしています。
新しいリリースではversionとbuild番号を置き換えてください。

## 前提とビルド

- XcodeとCommand Line Tools、Apple Developer Programを利用できる
- 同じTeam IDのDeveloper ID Application / Installer証明書・秘密鍵をKeychainに用意する
- 公証用の認証情報をKeychain profileに登録する（以下の例では`soundock-notary`）
- 配布するpkgで導入・更新・削除と短い音声確認を実施できるMacを用意する
- 配布用helperが正規の署名元のappのみを受け入れることを確認し、開発版と同じ識別子照合だけの構成は配布しない

秘密鍵・パスワード・API keyをリポジトリやReleaseに保存しません。
HALへの導入・削除と再起動はユーザー自身が実行します。

リポジトリ直下で対象commitと差分を確認します。

```sh
git status --short --branch
git rev-parse HEAD
git diff --check
```

`Soundock.xcodeproj/project.pbxproj`の全app/driver configurationでversion/buildを揃え、公開済みの番号を異なる内容に再利用しません。

```sh
./Scripts/build-local.sh
```

host testとDebug build・署名を確認します。
同じsourceで確認済みなら文書変更だけを理由に再buildする必要はありません。

## pkg作成と公証

リポジトリ直下でKeychainにある証明書名を指定します。

```sh
SOUNDOCK_DEVELOPER_ID_APPLICATION="Developer ID Application: Your Name (TEAMID)" \
SOUNDOCK_DEVELOPER_ID_INSTALLER="Developer ID Installer: Your Name (TEAMID)" \
./Scripts/build-release-package.sh 0.5.0
```

scriptはhost test、Release app/driver/helperのbuild・署名、版・識別子・pkg署名・更新policyを検査します。
完成したpkgを展開し、appとdriverに同梱した`Contents/Resources/LICENSE.txt`がリポジトリのライセンス全文と一致することも検査します。
生成物は`.build/releases/`のpkg、削除script、sha256です。
署名に失敗したad-hoc版を配布しません。
helperはbuild機のarchitecture向けで、v0.4.1のpkgはApple Silicon向けでした。
`release-components.plist`は固定pathへの置換を指定するため、古いpkgでも既存構成品を置換する点に注意します。

リポジトリ直下で公証・stapleと配布物の検証を行います。

```sh
xcrun notarytool submit .build/releases/Soundock-0.5.0.pkg \
  --keychain-profile "soundock-notary" --wait
xcrun stapler staple .build/releases/Soundock-0.5.0.pkg
xcrun stapler validate .build/releases/Soundock-0.5.0.pkg
pkgutil --check-signature .build/releases/Soundock-0.5.0.pkg
spctl --assess --type install --verbose=4 .build/releases/Soundock-0.5.0.pkg
```

公証の`Accepted`を確認してからstapleし、ticket・署名・Gatekeeper評価の成功を確認します。
公証受付IDとbuild元commitを記録し、staple後にchecksumを更新します。

```sh
(
  cd .build/releases
  shasum -a 256 Soundock-0.5.0.pkg uninstall-soundock-0.5.0.sh > Soundock-0.5.0.sha256
  shasum -a 256 -c Soundock-0.5.0.sha256
)
```

## 配布するpkgの確認

Apple Silicon搭載Mac、macOS 14.2以降、48 kHz出力、1chまたは2chの物理マイク、ヘッドホン、ビデオ会議アプリとGPT-Liveを用意します。
音が届くかの確認には会議相手役の別端末を使います。
配布するものと同じpkg・sha256で確認します。

| 操作 | 確認内容 |
|---|---|
| 新規導入 | pkgをFinderから導入して再起動。appと仮想入力が現れ、権限を許可できる。 |
| 更新 | 既存appと音声アプリを終了し、pkg一式を上書き導入して再起動。app/driver/helperが同じ配布物に揃う。 |
| 音声 | [配布版の実アプリ確認](COMMON_MIX_VALIDATION.md#配布版のビデオ会議とgpt-live)で、会議相手・mic・GPTの声の到達と聴感を確認する。 |
| 削除 | 添付scriptで削除して再起動。配布版app・仮想入力・helper・LaunchDaemonが残らない。 |

リポジトリ直下で、導入済みのチャンネルと署名を確認できます。

```sh
./Scripts/verify-installed.sh --release
```

表示されるapp/driverの両方が`0.5.0 (6)`であることも確認します。
helperは作成Macで次のchecksumを比較できます。

```sh
shasum -a 256 \
  .build/control-service-release/com.kskwtnk.soundock.driver-control \
  /Library/PrivilegedHelperTools/com.kskwtnk.soundock.driver-control
```

このscriptだけではロードされたdriverや音が届くかを確認できないため、再起動と音声確認を省略しません。
確認の詳細は対象pkg・実施日とともにリリースまたはプルリクエストに記録し、現在の確認範囲をSTATUSへ反映します。
[低いサンプルレートのマイクと切り替え](COMMON_MIX_VALIDATION.md#低いサンプルレートのマイクと切り替え)も確認します。

## 公開・削除・旧版への戻し方

STATUS、CHANGELOG、利用者READMEを公開内容に揃え、対象commitに版のtagを付けます。
GitHub Releaseには同じpkg、削除script、staple後sha256を添付します。
リリースノートには[CHANGELOG](../CHANGELOG.md)の該当バージョンの本文を使い、変更内容と更新方法を記載します。
現在の確認範囲はSTATUSに記載します。
Debug app、`.build`全体、診断PCM、会議録音、個人設定・認証情報は添付しません。

削除は利用者がダウンロード先で実行し、その後Macを再起動します。

```sh
sudo /bin/sh ./uninstall-soundock-0.5.0.sh --apply
```

Debug版は残ります。
開発版の削除は[開発ガイド](DEVELOPMENT.md)を参照してください。
旧版へ戻す場合も公証済みpkg一式を導入して再起動します。
