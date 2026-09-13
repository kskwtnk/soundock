# Soundock 開発ガイド

このファイルは、このリポジトリで作業するすべてのエージェントが最初に参照する常設コンテキストです。

## プロジェクトの目的

Soundockは、会議相手と物理マイクの声をGPT-Liveへ、GPT-Liveの返答を会議へ渡すmacOS向け仮想オーディオルーターです。Soundock入力を実使用中のprocessの再生音とmicを共通mixにし、単一の仮想入力から全clientへ同じPCMを渡します。ユーザーがBlackHole、GarageBand、複数出力装置を個別設定せず、物理マイクの選択だけで使える体験を維持します。

実装本体は`Soundock/`以下にあります。既存の範囲外へ成果物や一時ファイルを追加しないでください。

## コミュニケーション

- 相手が判断または行動できることを最優先し、結論、理由、次の行動の順で伝える。
- 技術用語や曖昧な分類をそのまま使わず、今回の対象と対象外を具体例で区別する。
- 試験や確認を求める前に、実行手順、必要な前提、観測項目、合否基準が現状で揃っているか確認する。実行手段のない確認を要求しない。
- リスクと作業を「今必要」「後回し可能」「今回の対象外」に分け、重要度の異なる事項を同列に扱わない。
- 文書量ではなく意思決定への有用性を優先する。本筋は短く保ち、詳細は判断に必要な範囲または求められた場合に示す。
- 相手に技術知識を前提とせず、技術上の事実を利用者・事業上の影響へ翻訳する。
- 追加情報は結論が変わる場合にだけ求め、なぜ必要かを明示する。

## 作業開始時に読むもの

1. `Soundock/docs/STATUS.md` — 現在実装済み・未実装・実機検証済みの境界
2. `Soundock/docs/ROADMAP.md` — 未完了の成果、依存順、合格条件
3. `Soundock/docs/ARCHITECTURE.md` — 現行構成、データ経路、安全上の不変条件
4. 作業に関係する`Soundock/docs/adr/` — 採用方式と判断理由
5. `Soundock/README.md` — ソース構成、ローカルビルド、開発用インストール手順
6. `Soundock/docs/REQUIREMENTS.md` — 利用目的、現行挙動、製品範囲
7. ルーティング変更・音質調査では`Soundock/docs/ROUTING_LESSONS.md` — 過去の誤認、反証、再発防止

実装状況が変わる変更では、コードと同じコミットまたは直後の文書コミットで`STATUS.md`と必要な
現行文書を更新してください。未検証の機能を「動作する」「完成」と記載しないでください。
完了済みの作業ログや一時検証メモはGit履歴から確認します。再利用する検証手順、ADR、再発防止の記録には、
判断に必要な最小の根拠を保持します。過去の仮説や不合格を現在の状態と混ぜないでください。

## 固定した技術判断

- 純粋な仮想デバイスはAudioServerPlugIn形式の`.driver`で公開する。物理機器向けのAudioDriverKitを持ち込まない。
- GUI/Router EngineはSwift/SwiftUIとCore Audio HAL/AUHALで実装する。
- 制御面はMach/XPC、音声データ面は共有メモリ上のSPSCリングバッファに分離する。音声サンプルをXPCメッセージ単位で運ばない。
- Core Audioの包含process tapはmacOS 14.2以降の再生音取得の主経路であり、仮想入力deviceの代替ではない。
- client IDや別bufferアドレスを、単一streamからclient別PCMを配送できる証拠にしない。却下経緯はADR-0006/0007を参照する。
- 共通PCMは1 device I/O cycleにつきringを1回だけ読み、同じblockを全clientへ複製する。client別にread位置を切り替えない。
- 自己音を含むことだけでecho不成立と断定しない。Soundockの連続PCM配送と各consumerのecho cancellationを分けて評価する。
- 対象・除外アプリの設定、役割固定の複数device、追加課金のRealtime API統合を解決策として持ち込まない。
- `ROADMAP.md`で定めた成果の境界を守り、後続項目を先取りして変更範囲と検証範囲を曖昧にしない。

## 安定識別子と音声形式

- App bundle ID: `com.kskwtnk.soundock`
- Driver bundle ID: `com.kskwtnk.soundock.driver`
- Device UID: `com.kskwtnk.soundock.device`
- Box UID: `com.kskwtnk.soundock.box`
- Model UID: `com.kskwtnk.soundock.device-model`
- 仮想デバイス表示名: `Soundock Virtual Device`
- MVP形式: 48 kHz、2 ch、interleaved Float32 PCM
- App deployment target: macOS 13.0
- Driver deployment target: macOS 12.0

これらはmacOSの保存状態やデバイス同一性に影響するため、明示的な移行設計なしに変更しないでください。Apple定義のAudioServerPlugIn Type UUIDも変更しないでください。

## リアルタイムオーディオ規約

AudioServerPlugInのI/O処理およびAUHAL callbackでは、次を禁止します。

- 動的メモリ確保・解放、Swift ARCを伴うオブジェクト生成
- mutex、semaphore、待機、同期XPC
- ログ、ファイルI/O、UserDefaults、デバイス列挙・設定変更
- ネットワーク、権限要求、converter/engineの生成破棄

callbackは事前確保メモリ、atomic、時間上限のあるコピー・ミックスだけで完結させます。consumer不在、underrun、overrun、アプリ切断時にもcoreaudiodをブロックせず、無音化または安全な破棄で継続してください。

## 安全性とルーティング

- Soundock自身、他のVirtual device、Aggregate deviceを通常の物理I/O候補に含めない。
- 仮想出力と物理出力へのmic monitoring経路は持たない。通常の出力先を変更しない。
- 共通mixにはconsumer自身の再生音も含む。独自AECや厳密なmix-minusを提供するとは説明しない。ヘッドホンとspeakerの試験結果を混同しない。
- app/driverの切断やgeneration変更後に古いリング内容を再生しない。
- coreaudiod内で動くdriverからCore Audio client HAL APIを呼ばない。

## ビルドと検証

通常のローカル検証は`Soundock/Scripts/build-local.sh`を使います。このスクリプトはappとdriverをDebugビルドし、ローカルテスト用のad-hoc署名と署名検証を行います。

現在の確認環境は`Soundock/docs/STATUS.md`を正本とします。記載されていないmacOS、Xcode、
hardwareでの動作を検証済みと推定しないでください。

HALへのインストール・アンインストールは管理者権限を伴います。エージェントやアプリから`sudo`、`killall coreaudiod`、再起動を自動実行しないでください。必要な場合は手順と影響を示し、ユーザーが明示的に実行します。SIP無効化を開発前提にしないでください。

最低限、変更内容に応じて次を確認します。

- 両Xcode targetのビルド
- plistとshell scriptの構文
- app/driver bundle IDと署名
- Driver factory symbol
- 変更対象の要件・検証手順の合格条件
- 既存の共通mix配送とMeet + GPT-Live利用に回帰がないこと

実機、OS、署名方式など未検証の条件は最終報告と`STATUS.md`へ明記してください。

## 配布上の前提

本製品の基本配布方式はDeveloper ID署名済みapp/driverを含むInstaller pkg、notarization、stapleです。`/Library/Audio/Plug-Ins/HAL`へdriverを配置するため、現在の構成をMac App Store単独で配布できるとは扱わないでください。DriverKit entitlementはこのAudioServerPlugIn構成には不要です。

Appleサンプル由来コードを変更・再配布するときは`Soundock/LICENSE.txt`の表示と条件を維持してください。

## Git運用

- ユーザーの既存変更を上書き・削除しない。
- 生成物、`.build/`、DerivedData、個人用Xcode設定をコミットしない。
- コミットは、実装、検証補助、文書などレビュー可能な単位に分ける。
- PR本文は、実装済み範囲、実機確認結果、未検証条件、次の成果を明確に分ける。
