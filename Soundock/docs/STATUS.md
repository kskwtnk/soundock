# 実装状況

更新日: 2026-09-10
最新リリース: `0.2.0`

この文書は現在の実装と検証境界だけを示します。リリースごとの変更は
[変更履歴](../CHANGELOG.md)、実装過程はGit履歴にあります。

## 実装済み

- `Soundock Virtual Device`を48 kHz、2 ch、interleaved Float32 PCMの入力専用デバイスとして公開
- macOS 14.2以降でglobal process tapからシステム音声を取得
- `None`または物理マイクを選択し、システム音声のみ、またはシステム音声とマイクを仮想入力へ供給
- Soundockを入力として使用中のCore Audio processを検出し、そのprocessの再生音をtapから自動除外
- XPC/Mach control helperを介して共有メモリをappとdriverへ配布
- 切断・再接続・consumer変更時にgenerationを更新し、古いring内容を次の接続へ渡さない
- driver未接続、ring underrun、権限不足時にcoreaudiodを止めず無音を供給
- Developer ID署名済みapp、driver、helperを含むinstaller pkgの作成
- Apple notarization、staple、Gatekeeper評価
- Debug app、driver、virtual device、control serviceを配布版と別namespace・別パスでbuild、導入、削除
- pkg更新時に固定パスのappとdriverをbundle versionでskipせず置換するcomponent設定

仮想出力、物理出力へのmonitor経路、アプリ別の取込み・除外設定、診断画面、CSV記録機能はありません。

## 未リリースの検証コード

- 2つのtone processを起動し、各processだけを包含するCore Audio tapを別々に同時取得する
  `Soundock Process Stem Probe.app`を追加
- 440 Hz/660 Hzの混入を定量判定する解析スクリプトと自動testを追加
- 検証用appは製品のapp、driver、helper、control protocolを変更せず、`.build/`内だけで動作

build、署名、解析器testに加え、macOS 26.6.2、Apple Silicon、48 kHz通常出力で2つの包含tapを同時実行し、
各tapが期待tone 0.100000、相手tone 0.000000、576000 framesを取得することを確認しました。製品routingは
まだ従来のinput-only global tapのままです。手順、結果、次の未検証範囲は
[包含process tapの独立stem検証](PROCESS_STEM_VALIDATION.md)を参照してください。

## 検証済み

`0.2.0`について次を確認しています。

- Xcode 26.1.1、macOS 26.6.2、macOS 26.1 SDK、Apple Siliconでhost test、
  app/driverのDebug・Release build、ad-hoc署名検証
- Developer ID署名済みpkgの署名、Apple notarization、staple、ticket、Gatekeeper評価
- 別Macへの上書き導入と再起動
- QuickTimeでシステム音声と物理マイクを同時に実録音
- QuickTimeの収録ウィンドウを閉じて再度開いた後の音声復帰
- SafariのYouTube・YouTube MusicからMeetへのシステム音声入力
- ChatGPT LiveがSoundockを使用中のprocess自動除外と、別マイクへ変更した後の取込み復帰

現在の未リリース`0.2.1 (2)` sourceについて次を確認しています。

- 開発チャンネル変更後のhost test、Debug/Release build、app・driver・helperの署名と識別子
- 配布版と開発版それぞれのMach/XPC control service接続test
- 検査用pkgの`relocatable=false`、version skipなし、app/driver upgrade対象の生成結果
- このMacで配布版`0.2.0 (1)`を残したまま開発版`0.2.1 (2)`を導入し、両deviceの同時列挙、
  各appのdriver検出、System Audio Recording権限、QuickTime実録音を確認
- 開発版だけを削除・再起動後、開発版deviceが消え、配布版の構成確認と実録音が維持されることを確認

## 未検証・既知制約

- clean machineでの新規導入、更新、アンインストール
- 長時間利用時のclock drift、音切れ、ring underrun/overrun
- sleep/wake、物理機器の頻繁な抜き差し、helperまたはcoreaudiod再起動からの総合復帰
- Intel Mac
- macOS 13、14、15および検証環境以外のmacOS 26
- Bluetooth、AirPlay、各種USB audio interface
- macOS 14.2未満ではsystem audioを取得できない
- System Audio Recordingが未許可ならsystem audioを供給しない
- マイクが未選択、未許可、または利用不能ならmic audioを供給しない
- 自動除外はprocess単位のため、Soundockを入力として使うprocess自身の再生音は同時に共有できない

未完了項目の優先順と合格条件は[ロードマップ](ROADMAP.md)を参照してください。
