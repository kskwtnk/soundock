# Soundock 開発ガイド

## プロトタイプとしての到達点

Soundockは、ビデオ会議アプリとGPT-Liveの間で、会議相手・物理マイク・GPTの音声を共有するmacOS向け仮想オーディオルーターです。
物理マイクを選び、利用アプリが同じ仮想入力を使うことで目的を満たしており、現状でプロトタイプとして完成しています。

新しい作業はユーザーの依頼に基づいて扱います。

実装本体と成果物・一時ファイルは`Soundock/`以下に置きます。

## 作業時の参照と伝え方

- 現在の機能と確認結果は[STATUS](Soundock/docs/STATUS.md)、使い方は[README](README.md)を参照する
- 実装を変えるときは[構成](Soundock/docs/ARCHITECTURE.md)、ビルド・導入は[開発ガイド](Soundock/docs/DEVELOPMENT.md)を参照する
- 結論、理由、必要な行動の順に短く伝える
  - 確認を依頼する場合は手順・前提・合否基準を用意する
- 実装や確認結果が変わったときだけ関連文書を更新する
  - 過去の実験・作業ログはGit履歴を参照する
- ユーザーの実機確認を反映し、確認していない結果や機器・アプリの版番号を補わない

## 文書の書き方

- READMEやSTATUSなどは現在の正確な情報を優先し、古くなった記述は残さず更新・削除する
  - 過去の状態や作業経緯は、明示的に履歴を残す指示がある場合や、ADR・CHANGELOGなど履歴を扱う文書に記載する
  - 過去の記述を現在の事実と取り違えないよう、関連文書を確認して整合させる
- 読者が必要とする情報を簡潔に伝え、作業の経緯や確認者を不用意に書かない
- 本文は句点を付け、句点ごとに改行する
- 話題や関心、責任の単位が変わるところで段落を分ける
- 箇条書きには句点を使わず、内容ごとに項目を分け、補足や従属する内容はネストする

## 維持する構成と判断

- 仮想入力はAudioServerPlugIn形式の`.driver`、GUIはSwift/SwiftUI、音声取得はCore Audio HAL/AUHALとprocess tapを使う
- 制御はMach/XPC、音声は共有メモリ上のSPSCリングで渡し、音声サンプルをXPCで逐次送らない
- Soundock入力を実使用中のprocessの再生音と物理micを共通mixにし、全clientへ同じPCMを渡す
- ringは1 device I/O cycleにつき1回だけ読み、同じblockを全clientへ複製し、clientごとに時間軸を進めない
- client IDや別bufferアドレスだけでのclient別PCM配送が実現できないため、mix-minus方式を採用しない
- 対象・除外アプリの設定、役割固定の複数device、追加課金のRealtime API統合を勝手に解決策へ加えない

## 安定識別子と音声形式

- App bundle ID: `com.kskwtnk.soundock`
- Driver bundle ID: `com.kskwtnk.soundock.driver`
- Device UID: `com.kskwtnk.soundock.device`
- Box UID: `com.kskwtnk.soundock.box`
- Model UID: `com.kskwtnk.soundock.device-model`
- 仮想入力名: `Soundock Virtual Device`
- 音声形式: 48 kHz、2 ch、interleaved Float32 PCM
- Deployment target: app macOS 13.0 / driver macOS 12.0
  - 現行のprocess tap経路にはmacOS 14.2以降が必要

識別子とApple定義のAudioServerPlugIn Type UUIDは、明示的な移行設計なしに変更しません。
Debug版は配布版と別identityです。

対応表は[構成](Soundock/docs/ARCHITECTURE.md)にあります。

## 音声処理の安全性

- I/O callbackは事前確保メモリ、atomic、時間上限のあるコピー・ミックスだけで完結する
- callback内で動的メモリ確保・解放、Swift ARCを伴う生成、lock・待機・同期XPC、ログ・file I/O、UserDefaults、デバイス列挙・設定変更、ネットワーク・権限要求、converter/engine生成破棄を行わない
- consumer不在、underrun、overrun、切断時はblockせず無音化または安全に破棄し、世代変更後に古い音声を再生しない
- Soundock自身、Virtual device、Aggregate deviceを物理I/O候補に含めない
- 仮想出力や物理出力へのmic monitoringを追加せず、通常の出力先を変更しない
- coreaudiod内のdriverからCore Audio client HAL APIを呼ばない

## ビルド・配布・Git

通常は`Soundock/Scripts/build-local.sh`でhost test、app/driver/helperのDebug build、ad-hoc署名と検証を行います。
変更箇所に応じて構文、bundle ID、driver factory symbol、共通mixの回帰を確認します。
文書のみの変更では音声の実機再試験を要求しません。
実施した検証と省略した検証は区別して報告します。

HALへの導入・削除とMac再起動は、手順と影響を示したうえでユーザーが実行します。
エージェントから`sudo`、`killall coreaudiod`、再起動を自動実行しません。
SIP無効化を前提にしません。
配布時はDeveloper ID署名済みapp/driver/helperを含むpkg、公証、stapleを使います。
AudioDriverKit entitlementやMac App Store単独配布は、この構成の前提ではありません。

- 既存のユーザー変更を上書き・削除しない
- 生成物、`.build/`、DerivedData、個人用Xcode設定をコミットしない
- コミットはレビュー可能な単位に分け、PRには変更内容と実施した検証を書く
  - コミットメッセージはコンベンショナルコミット形式で英語で記載する
  - プルリクエストのタイトルと本文は日本語で記載する
- Appleサンプル由来コードの[LICENSE](Soundock/LICENSE.txt)を維持する
