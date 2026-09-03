# Soundock MVP

macOSに2入力・2出力、48 kHz、Float32 PCMの`Soundock Virtual Device`を公開する
AudioServerPlugInと、物理マイク・物理出力を選択して保存するSwiftUIアプリです。

これは**Phase 3完了時点の機能MVP**です。Driver `WriteMix`から共有ring、XPC/Mach control helper、
AppのAUHALを経由して選択物理出力へ転送します。ローカルbuild、host test、MacBook Air Speakersでの
10分連続再生と再接続を確認済みです。USB等の着脱可能な物理出力、他macOS/Intel、Developer ID配布は
未検証です。3.5 mm EarPodsへの切替とStudio Display Speakersでの再生は確認済みです。
App→Driver共有ring、Driver `ReadInput`、48 kHz mono/stereo物理micのAUHAL取得を実装済みです。
system/micの基本ミックス、NaN/Inf除去、clampを実装し、4つのsource組み合わせをGUIで切替できます。
仮想入力への実音声供給、権限・切断状態遷移、macOS 14.2+の会議アプリ除外tapを実機確認済みです。
10分以上の入力soak、独立clock drift補正、他macOS/Intel、Developer ID配布はPhase 4以降の対象です。

詳細は[設計書](docs/DESIGN.md)、[実装状況](docs/IMPLEMENTATION_STATUS.md)、
[ロードマップ](docs/ROADMAP.md)、[Phase 2実装計画](docs/PHASE2_PLAN.md)、
[Phase 2実機検証手順](docs/PHASE2_VALIDATION.md)、
[Phase 3実装計画](docs/PHASE3_PLAN.md)、
[Phase 3実機検証手順](docs/PHASE3_VALIDATION.md)、
[Phase 4実装計画](docs/PHASE4_PLAN.md)、
[Phase 4計測・実機検証手順](docs/PHASE4_VALIDATION.md)を参照してください。

## 構成

- `Soundock.xcodeproj`
  - `Soundock` — SwiftUI GUIアプリ
  - `SoundockDriver` — AudioServerPlugIn `.driver`
- `SoundockDriver.c` — Apple公式NullAudioサンプルを改名・48 kHz固定化したPhase 1ドライバ
- `SoundockApp/` — Core Audioデバイス列挙、選択保存、ドライバ状態表示
- `Scripts/` — ビルドおよび、明示実行専用のインストール補助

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

アプリの`Start diagnostics`を明示的に押した場合だけ、音声を含まないring/callback統計を1秒ごとに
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

再起動後にAudio MIDI設定またはサウンド設定で`Soundock Virtual Device`を確認し、
GUIアプリを起動して`Driver detected`になることを確認します。

識別子はアプリ`com.kskwtnk.soundock`、ドライバ`com.kskwtnk.soundock.driver`、
仮想デバイスUID`com.kskwtnk.soundock.device`です。GUIの通常PickerはVirtualおよび
Aggregate transportを除外し、物理・Bluetooth・AirPlay等の実出力候補だけを表示します。

### アンインストール

```sh
sudo ./Scripts/uninstall-driver.sh --apply
```

その後、Macを再起動します。

## 本番配布

Developer ID配布を想定します。アプリと`.driver`を署名し、Hardened Runtimeを有効にし、
Developer ID Installer署名済み`.pkg`を作成して、パッケージ全体をnotarize/stapleします。

Mac App Storeアプリは自己完結・Sandbox必須で共有場所へコードをインストールできないため、この`.driver`方式の
単一パッケージ配布先には適しません。
