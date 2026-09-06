# Soundock MVP

macOSに2チャンネル入力専用、48 kHz、Float32 PCMの`Soundock Virtual Device`を公開する
AudioServerPlugInと、物理マイクを選択して保存するSwiftUIアプリです。

これは**Phase 4のグローバルシステム音声入力実装**です。macOS 14.2以降ではCore Audioのglobal
process tapで通常のシステム再生音を取得し、XPC/Mach control helperと共有ringを経由して仮想入力へ供給します。
Safari Web AppやChromium/Electronのhelperを含め、音を出すプロセスをアプリ名・bundle IDで選ぶ必要はありません。
Core Audio process objectから`Soundock Virtual Device`を入力として実行中のプロセスを検出し、そのプロセスだけを
global tapから自動除外してフィードバックループを防ぎます。開始・終了や除外対象の変化では、callbackを停止・drainし、
tap ringとApp→Driver ringを新generationへ切り替えるため、切替前の音声は仮想入力へ継続しません。
システム音声の取得にはmacOS 14.2以降と**System Audio Recording**権限が必要です。
仮想出力とMonitor output機能は公開せず、macOSの出力先候補にSoundockを表示しません。
Xcode 26.1.1 / macOS 26.1 / Apple Siliconで、手動導入後にSystem Audio Recording権限を許可し、
SafariのYouTube・YouTube Musicの音声がMeetへ届くことを確認しました。ChatGPT LiveがSoundockを入力に
使用中は、ChatGPTプロセスの再生音がQuickTime録音・Meetへ入らず、入力を別マイクへ変更後は届くことも確認しました。
これはprocess単位の自動除外が動作した証跡です。長時間、consumer開始・終了時の無音切替、他macOS/Intel、
Developer ID配布は未検証です。

詳細は[設計書](docs/DESIGN.md)、[実装状況](docs/IMPLEMENTATION_STATUS.md)、
[ロードマップ](docs/ROADMAP.md)、[Phase 2実装計画](docs/PHASE2_PLAN.md)、
[Phase 2実機検証手順](docs/PHASE2_VALIDATION.md)、
[Phase 3実装計画](docs/PHASE3_PLAN.md)、
[Phase 3実機検証手順](docs/PHASE3_VALIDATION.md)、
[Phase 4実装計画](docs/PHASE4_PLAN.md)、
[Phase 4計測・実機検証手順](docs/PHASE4_VALIDATION.md)、
[変更履歴](CHANGELOG.md)、[チーム向けpreviewリリース手順](docs/RELEASE.md)を参照してください。

## 0.1.3後の接続修正について

別Macの0.1.3で、音声取得callbackが動いているのにdriverが共有バッファを読まない状態を確認しました。
このブランチは接続失敗後の再試行とhelperの競合を修正し、診断欄にdriverの共有メモリ接続を追加しています。
`アプリ → helper: Connected`だけではdriverの接続・録音成功を意味しません。
今回の修正は未リリースで、別Macでの無音解消は未確認です。[検証手順](docs/RELEASE.md)を参照してください。

## 構成

- `Soundock.xcodeproj`
  - `Soundock` — SwiftUI GUIアプリ
  - `SoundockDriver` — AudioServerPlugIn `.driver`
- `SoundockDriver.c` — Apple公式NullAudioサンプルを改名・48 kHz固定化したPhase 1ドライバ
- `SoundockApp/` — Core Audio入力デバイス列挙、選択保存、ドライバ状態表示
- `Scripts/` — ビルドおよび、明示実行専用のインストール補助

## 仮想入力へ取り込む音声

システム音声は常にグローバルに取り込みます。アプリ名、除外アプリ、代替アプリを選ぶUIはありません。
物理マイクは`None`を含む選択式です。

- `None`: システム音声のみ
- 物理マイクを選択: システム音声 + 選択した物理マイク

マイク選択はUserDefaultsへ保存されます。macOS 14.2未満またはSystem Audio Recording権限がない場合は
システム音声を取得できません。マイクが選択され利用可能ならマイクのみを供給し、`None`なら無音を維持します。

Core Audio tapの除外単位はprocessです。そのため、ChatGPT LiveのようにSoundockを入力として使用する
processの出力音は、feedback防止のため同時には取り込みません。入力を物理マイクへ変更すれば、そのprocessの
出力音は再びsystem audioとして取り込まれます。

Appleサンプル由来コードのライセンスは`LICENSE.txt`を参照してください。

## ローカルビルド（ad-hoc署名）

Xcode 26.1.1 / macOS 26.1 SDKで次を検証済みです。スクリプトはビルド後にアプリと
ドライバbundle全体をローカルテスト用にad-hoc署名し、署名検証まで行います。

```sh
./Scripts/build-local.sh
```

Mach/XPC control serviceのprocess間mappingは、管理者権限を使わない一時user LaunchAgentで検証できます。

```sh
./Scripts/test-control-service.sh
```

### Phase 4開発診断

アプリの`診断`を開いて`診断を開始`を明示的に押した場合だけ、音声を含まないring/callback統計を1秒ごとに
`~/Library/Application Support/Soundock/Diagnostics/`のCSVへ保存します。停止後、次のコマンドで
generation別のfill傾向、実効frame rate、ppm、予測XRUN時点をJSONへ集計できます。

```sh
rtk ./Scripts/analyze-phase4-diagnostics.py \
  "$HOME/Library/Application Support/Soundock/Diagnostics/<file>.csv"
```

これはPhase 4の開発・実機検証用です。既定では停止しており、音声sampleは保存しません。

生成物:

- `.build/app/Build/Products/Debug/Soundock.app`
- `.build/driver/Build/Products/Debug/SoundockDriver.driver`
- `.build/control-service/com.kskwtnk.soundock.driver-control`

## ローカルインストール

`/Library/Audio/Plug-Ins/HAL`への書き込みには管理者権限が必要です。
アプリやスクリプトが勝手に`sudo`を実行することはありません。内容を確認してから、ユーザー自身が明示的に実行してください。

```sh
sudo ./Scripts/install-driver.sh --apply \
  .build/driver/Build/Products/Debug/SoundockDriver.driver \
  .build/control-service/com.kskwtnk.soundock.driver-control
```

この操作はdriverに加えて、control helperを`/Library/PrivilegedHelperTools`、launchd plistを
`/Library/LaunchDaemons`へ配置します。その後、Macを再起動します。開発中に限り
`sudo killall coreaudiod`で再読込できる場合がありますが、
実行中の音声アプリを中断するため、このリポジトリでは自動実行しません。

再起動後にAudio MIDI設定またはサウンド設定の入力デバイス一覧で`Soundock Virtual Device`を確認し、
GUIアプリの緑色の`ドライバを検出`表示を確認します。

識別子はアプリ`com.kskwtnk.soundock`、ドライバ`com.kskwtnk.soundock.driver`、
仮想デバイスUID`com.kskwtnk.soundock.device`です。GUIの通常PickerはVirtualおよび
Aggregate transportを除外し、物理・Bluetooth・AirPlay等の実入力候補だけを表示します。

### アンインストール

```sh
sudo ./Scripts/uninstall-driver.sh --apply
```

その後、Macを再起動します。

## チーム向けpreview配布

Developer ID証明書が利用可能になった後は、次のスクリプトがRelease buildを署名し、app、driver、
control helper、LaunchDaemonを含む1つのinstaller pkgを作成します。証明書名はキーチェーンにある
`Developer ID Application`と`Developer ID Installer`の表示名を指定します。

```sh
SOUNDOCK_DEVELOPER_ID_APPLICATION="Developer ID Application: Your Name (TEAMID)" \
SOUNDOCK_DEVELOPER_ID_INSTALLER="Developer ID Installer: Your Name (TEAMID)" \
./Scripts/build-release-package.sh 0.1.0
```

成果物は`.build/releases/`に作られます。作成されたpkgは**署名済みであっても、この時点では未公証**です。
チームへ配る前に、[リリース手順](docs/RELEASE.md)に従ってnotarizationとstaple、別のMacでの
新規導入・アップグレード確認を完了してください。受け手向けのインストール、更新、削除手順も同文書に
あります。

## 本番配布

Developer ID配布を想定します。アプリと`.driver`を署名し、Hardened Runtimeを有効にし、
Developer ID Installer署名済み`.pkg`を作成して、パッケージ全体をnotarize/stapleします。

Mac App Storeアプリは自己完結・Sandbox必須で共有場所へコードをインストールできないため、この`.driver`方式の
単一パッケージ配布先には適しません。
