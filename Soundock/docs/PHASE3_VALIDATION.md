# Phase 3 実機検証手順

更新日: 2026-09-03

> 注記（2026-09-04）: 7章の会議アプリ除外tap結果は旧仕様の履歴です。現行仕様の合否判定や
> 実機検証済みの根拠には使用せず、選択アプリinclusive方式はPhase 4手順で再検証します。
> system output、物理出力、Monitor outputに関する本文の手順・結果も仕様変更前の履歴です。

## 目的と安全上の前提

Phase 3の主経路で、物理マイクとsystem音が`Soundock Virtual Device`の入力へ届き、
切断や権限拒否時は無音になることを確認します。主経路の確認後、会議アプリ除外tapと
System Audio Recording権限を別試験として確認します。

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

## 7. 会議アプリ除外tap（旧仕様・廃止）

この試験では、会議アプリの相手側音声をvirtual inputへ戻さず、別アプリのsystem音と物理マイクだけを
共有できることを確認します。実際の通話相手は不要です。会議アプリのspeaker test音など、識別できる音を
使用してください。Google Meetをブラウザで使う場合は、選択したブラウザ全体が除外対象です。

1. 会議アプリを起動し、speaker test音を再生できる状態にする
2. 別の音声再生アプリで識別できるtest toneまたは音楽を再生する
3. Soundockで`Exclude meeting app`をONにし、会議アプリを選択する
4. macOSのSystem Audio Recording許可が表示された場合は許可し、必要なら案内どおりappを再起動する
5. QuickTimeの入力を`Soundock Virtual Device`にして録音し、物理マイクへ話す
6. 別アプリの音とマイクは録音され、会議アプリのspeaker test音は録音されないことを確認する
7. 会議アプリを終了して再起動し、Soundockがcrashせず、再選択または自動再構成後も同じ結果になることを確認する
8. System Audio Recording許可をOFFにし、tapが開始失敗または無音へ安全に遷移してcrashしないことを確認する

合格条件:

- tap表示が`Running`となり、別アプリのsystem音と物理マイクをvirtual inputで録音できる
- 選択した会議アプリの音声はvirtual inputへ含まれない
- tap ringのoverrunが録音中に増え続けず、明白な周期noise、停止、crash、再帰loopがない
- 会議アプリの終了・再起動と権限取消でcoreaudiodや録音アプリを巻き込まない

既知制約:

- macOS 14.2未満では利用できない
- 選択時に会議アプリがCore Audioへ接続している必要がある
- bundle IDが異なるhelper processがtap開始後に音声出力を始めた場合は、自動で除外集合へ追加しない
- 独立clock間の長時間drift、遅延測定、10分以上のsoakはPhase 4で扱う

実機結果（2026-09-03）:

- tapは`Running`となり、別アプリのsystem音と物理microphoneをvirtual inputで録音
- 選択した会議アプリの音声だけが録音から除外された
- 録音中にtap ringのoverrunは増え続けず、noise、停止、crash、再帰loopなし
- 会議アプリの終了・再起動後も除外経路が復帰
- System Audio Recording権限の取消時は安全に停止または失敗状態へ遷移し、再許可後に復帰
- 権限と会議アプリの状態遷移を通してcoreaudiodと録音アプリへの影響なし

## 8. 記録する情報

- macOS、Xcode、Mac architecture
- 物理マイク名・channel数・接続方式、物理出力名
- microphone許可、拒否、取消、再許可の結果
- 4つのsource組み合わせの結果
- app再起動前後のgeneration
- Driver→App、App→Driver、system fan-outのring fill、underrun、overrun
- 3分試験の停止、crash、周期noise、再帰ループの有無
- 会議アプリ除外tap、System Audio Recording許可・取消、tap ring統計の結果
- 未実施項目と、その理由

実機結果を`IMPLEMENTATION_STATUS.md`へ反映するまで、Phase 3の主経路を実機検証済みとは扱いません。
