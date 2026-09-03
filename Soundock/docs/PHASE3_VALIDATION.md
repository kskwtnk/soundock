# Phase 3 実機検証手順

更新日: 2026-09-03

## 目的と安全上の前提

Phase 3の主経路で、物理マイクとsystem音が`Soundock Virtual Device`の入力へ届き、
切断や権限拒否時は無音になることを確認します。会議アプリ除外tapとSystem Audio Recording権限は
主経路完成後の別試験であり、この手順には含めません。

インストールは管理者権限を伴い、現在の音声経路を中断します。エージェントやスクリプトは`sudo`、
`killall coreaudiod`、再起動を自動実行しません。作業中の音声アプリを終了し、ヘッドホンを接続してから、
ユーザー自身が次の管理者操作を実行してください。

## 1. 自動検証とインストール

```sh
cd Soundock
./Scripts/build-local.sh
./Scripts/test-control-service.sh
sudo ./Scripts/install-driver.sh --apply \
  .build/driver/Build/Products/Debug/SoundockDriver.driver \
  .build/control-service/com.kskwtnk.soundock.driver-control
```

Macを再起動します。再起動後、Audio MIDI設定で`Soundock Virtual Device`が2入力・2出力、48 kHzとして
表示されることを確認します。

合格条件:

- `build-local.sh`と`test-control-service.sh`が成功する
- 再起動後に仮想デバイスが入力・出力の両方へ表示される

## 2. 検証環境を構成する

1. ヘッドホンを物理出力へ接続する
2. macOSの出力を`Soundock Virtual Device`へ変更する
3. Soundockを起動し、物理マイクとヘッドホン出力を選択する
4. microphone許可が表示された場合は、まず`許可`を選ぶ
5. GUIでcontrolが`Connected`、physical outputとmicrophone captureがrunningになることを確認する
6. QuickTime Playerの「新規オーディオ収録」を開き、入力に`Soundock Virtual Device`を選択する

QuickTime Playerは入力meterの観測に使用します。録音開始は必須ではありません。

合格条件:

- Soundock自身、Virtual device、Aggregate deviceが物理入出力Pickerへ出ない
- 許可後にmicrophone captureがrunningとなる
- virtual input、system fan-outのgenerationとring統計がGUIに表示される

## 3. 4つのsource組み合わせ

```sh
./Scripts/generate-phase2-test-tone.sh
```

生成した`.build/test-audio/soundock-phase2-test.wav`を使用します。0〜1秒は左440 Hz、1〜2秒は
右660 Hz、2〜10秒は両chです。

| System audio | Microphone | 操作 | QuickTime入力meterの期待値 |
|---|---|---|---|
| ON | OFF | `afplay .build/test-audio/soundock-phase2-test.wav` | toneの間だけ反応する |
| OFF | ON | toneを再生しながらマイクへ話す | 声だけに反応する |
| ON | ON | toneを再生しながらマイクへ話す | toneと声の両方に反応する |
| OFF | OFF | toneを再生しながらマイクへ話す | 無音のまま |

各組み合わせでvirtual inputのoverrun、system fan-outのoverrun、画面上のerrorを記録します。
mono→stereo同値展開、NaN/Inf除去、clamp、64/128/256/512/1024 frameは同じ実装を使う
ホストテストで確認するため、実機でcallback sizeを強制変更する必要はありません。

合格条件:

- meterが表の期待どおりに反応する
- source切替で停止やアプリのcrashがない
- 通常callbackでvirtual inputの供給が継続する
- 入力consumer不在中にvirtual input ringが満杯でも、録音開始後は約85 ms分まで古いbacklogを
  破棄してfillが回復し、virtual inputのoverrunが増え続けない
- 満杯から録音を開始した場合は`Discarded`が約12,288 frames増え、`Write`と`Read`が
  その後ほぼ同じ速度で進む

実機結果（2026-09-03、External Microphone / External Headphones、QuickTime Player）:

- QuickTime起動前: fill 16,384、consumer不在のためoverrun増加
- QuickTime起動時: 12,288 framesを破棄し、fill 4,096へ回復
- 録音中: fill 3,584、overrun増加0、write/read indexが同じ速度で進行
- 録音終了後: consumer不在となりfill 16,384へ戻る。停止・crashなし

4つのsource組み合わせの実機結果（2026-09-03）:

- systemのみ: test toneだけに反応
- microphoneのみ: 話し声だけに反応
- system + microphone: test toneと話し声の両方に反応
- 両方OFF: 無音
- 全組み合わせで録音中のvirtual input overrun増加、error、停止、crashなし

## 4. app再起動と安全な無音化

1. tone再生中にSoundockを終了する
2. QuickTime入力meterが無音になり、QuickTimeと他の音声アプリが継続することを確認する
3. Soundockを再起動し、control再接続後のgenerationが終了前から変わることを確認する
4. 再接続直後に終了前の古いtoneや声が再生されないことを確認する
5. 新しくtoneを再生し、入力meterが再び反応することを確認する

実機結果（2026-09-03）:

- app終了前generation 3、再起動後generation 4
- app終了中はvirtual inputが無音になり、QuickTimeと音声システムは継続
- 再接続後に終了前の古い音声を再生せず、新しい音声供給が復帰

合格条件:

- app不在中は無音で、coreaudiodや観測アプリを巻き込まない
- generationが更新され、古いring内容を再生しない
- 再起動後に新しい音声だけを供給する

## 5. microphone権限の拒否・取消・再許可

初回許可をまだ選んでいない環境では、拒否を先に確認できます。すでに許可済みの場合は、macOSの
「システム設定 > プライバシーとセキュリティ > マイク」でSoundockの許可をOFFにします。

1. 許可を拒否またはOFFにする
2. GUIがpermission deniedを示し、QuickTime入力meterが無音になることを確認する
3. system設定で許可をONに戻す
4. Soundockの`Refresh devices`を押し、必要ならアプリを再起動する
5. captureがrunningへ戻り、新しい声だけがmeterへ届くことを確認する

合格条件:

- 拒否・取消時はvirtual inputが無音になり、crashしない
- 再許可後に安全に再開できる
- 取消前のring内容を再生しない

実機結果（2026-09-03）:

- microphoneのみ有効な状態で権限を取消すとDeniedへ遷移し、virtual inputは無音化
- 再許可後はAuthorizedへ戻り、古い音声を再生せず話し声の供給が復帰
- 取消・再許可を通してerror、停止、crashなし

## 6. 入力切断と3分試験

着脱可能なUSBマイクがある場合だけ、音声供給中に抜き差しし、GUIが停止・切断または利用可能なfallbackへ
遷移することを確認します。USBマイクがなければ、この項目は未検証として記録し、Phase 3の主経路確認を
止める条件にはしません。

ヘッドホン構成でsystemとmicrophoneをONにし、既知の音源を3分再生しながら断続的にマイクへ話します。

合格条件:

- 3分間、coreaudiod停止、Soundock/観測アプリのcrash、明白な周期noise、再帰ループがない
- 終了時の各ring fill、underrun、overrunを記録する
- USBマイクを試した場合、抜去時は無音化し、再選択またはRefresh後に復帰する

入力切断の実機結果（2026-09-03、一体型external microphone/headphones）:

- 録音中の抜去でcrashせず、MacBook内蔵マイク／スピーカーへ自動fallback
- 再接続した機器はRefreshなしでPickerへ再表示
- 再選択後、そのままQuickTime録音が復帰

3分双方向試験の実機結果（2026-09-03）:

- 約198秒、system audioとmicrophoneを同時録音し、両方の音声を確認
- 停止、crash、明白な周期noise、音切れ、feedback、再帰loopなし
- system fan-out overrunは開始前後とも199,680で増加なし
- mixed discardedは24,576から32,576へ増加したが、聴感上の問題なし。長時間drift制御はPhase 4
- 録音停止後はconsumer不在となり、mixed fill 16,384へ戻ることを確認
- 3分はPhase 3の機能・短時間安定性gate。10分以上のsoakとclock drift評価はPhase 4へ移管

## 7. 記録する情報

- macOS、Xcode、Mac architecture
- 物理マイク名・channel数・接続方式、物理出力名
- microphone許可、拒否、取消、再許可の結果
- 4つのsource組み合わせの結果
- app再起動前後のgeneration
- Driver→App、App→Driver、system fan-outのring fill、underrun、overrun
- 3分試験の停止、crash、周期noise、再帰ループの有無
- 未実施項目と、その理由

実機結果を`IMPLEMENTATION_STATUS.md`へ反映するまで、Phase 3の主経路を実機検証済みとは扱いません。
