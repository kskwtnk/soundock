# Soundock MVP

macOSに2入力・2出力、48 kHz、Float32 PCMの`Soundock Virtual Device`を公開する
AudioServerPlugInと、物理マイク・物理出力を選択して保存するSwiftUIアプリです。

これは**Phase 1プロトタイプ**です。ドライバは選択可能な仮想デバイスとして動作しますが、
現時点のI/OはAppleのNullAudioサンプルと同じく、入力は無音、出力は破棄されます。
物理出力への転送、物理マイクの取得、ミックス、IPCはまだ実装していません。

詳細は[設計書](docs/DESIGN.md)、[実装状況](docs/IMPLEMENTATION_STATUS.md)、
[ロードマップ](docs/ROADMAP.md)、[Phase 2実装計画](docs/PHASE2_PLAN.md)を参照してください。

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

生成物:

- `.build/app/Build/Products/Debug/Soundock.app`
- `.build/driver/Build/Products/Debug/SoundockDriver.driver`

## ローカルインストール

`/Library/Audio/Plug-Ins/HAL`への書き込みには管理者権限が必要です。
アプリやスクリプトが勝手に`sudo`を実行することはありません。内容を確認してから、ユーザー自身が明示的に実行してください。

```sh
sudo ./Scripts/install-driver.sh --apply \
  .build/driver/Build/Products/Debug/SoundockDriver.driver
```

その後、Macを再起動します。開発中に限り`sudo killall coreaudiod`で再読込できる場合がありますが、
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
