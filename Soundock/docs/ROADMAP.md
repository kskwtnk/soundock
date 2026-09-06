# Phase 2以降のロードマップ

更新日: 2026-09-04

## 現在地

2026-09-07追記: 別MacでApp→Driver ringの読出しが停止する接続問題を修正し、0.2.0として公開した。
driver接続の自動再試行、helperの共有状態の直列化、mapping受領確認を実装し、別Macへの上書き導入・
再起動後にシステム音・マイクの両方の実録音を確認した。長時間安定性・drift評価は今後の課題として残る。
詳細は[実装状況](IMPLEMENTATION_STATUS.md)冒頭と[配布検証手順](RELEASE.md)末尾を参照。

Phase 1とPhase 2前整理は完了しています。現行のSoundock Virtual Deviceは入力専用であり、
Monitor output機能とoutput streamは公開していません。

仕様変更前に次の実機確認を行いましたが、出力経路の履歴です。

- `Soundock Virtual Device`がmacOSの音声デバイス一覧に1台として表示される
- サンプル由来の余分な`Data Source Item`が表示されない
- GUIが`Driver detected`を表示する
- GUIの物理デバイス候補からVirtual/Aggregate deviceが除外される
- 選択状態が保存される
- driverのインストール・アンインストールが正常に完了する

仮想入力は`None`を含む物理マイク選択と、global system-audio tapを実装済みです。Core Audioから
`Soundock Virtual Device`を入力として使用中のprocessを検出して自動除外します。macOS 26.1 / Apple Siliconで
SafariのYouTube・YouTube Music→Meetと、ChatGPT Liveの自動除外・別micへの変更後の復帰をsmoke確認しました。
長時間、consumer開始・終了、入力専用driverの実機表示、終了・再起動は未検証です。
Developer ID、Intel/他macOSは未検証です。

## 依存関係

```text
仕様変更前のPhase 2: system outputを物理出力へ転送（廃止）
   |
   v
Phase 3: mic取得・mix・virtual inputへ供給
   |
   v
Phase 4: global system-audio tap・自動除外・drift/SRC・運用耐性・音声安全性
   |
   v
Release readiness: 署名・pkg・notarization・互換性試験
```

各Phaseは、その合格条件と直前Phaseの回帰試験を満たしてから閉じます。

## 仕様変更前のPhase 2 — システム音声のモニター出力（廃止）

詳細な実装単位は[PHASE2_PLAN.md](PHASE2_PLAN.md)を正本とします。

成果物:

- Driverの`WriteMix`からシステム音声を取り出すrealtime-safeなproducer
- Driver→App共有SPSCリングバッファとABI/version管理
- 音声データを運ばないMach/XPC制御チャネル
- App側AUHAL出力と、選択した物理出力への再生
- app未起動、切断、underrun、overrun、再起動時の安全な状態遷移
- 接続状態とXRUN統計のGUI表示

合格条件の要点:

- 48 kHz stereoのテスト音声が正しい速度・左右で物理出力から聞こえる
- 10分連続再生で停止、クラッシュ、明白な周期ノイズがない
- app停止・再起動、物理出力の抜き差しでcoreaudiodを巻き込まない
- realtime pathにallocation、lock、ログ、同期IPCがない

この経路は現行仕様では廃止しています。Phase 2ではmic capture、mix、virtual inputへの音声供給、汎用SRCを実装しませんでした。

## Phase 3 — マイクとシステム音声の仮想入力化（完了）

詳細な実装単位は[PHASE3_PLAN.md](PHASE3_PLAN.md)を正本とします。Phase 2の主要経路と実機検証は
着手ゲートを通過済みです。実機で各callback sizeを強制する試験は後続の互換性試験とし、
64/128/256/512/1024 frameのホストテストと実機の通常callbackでの安定再生を着手条件とします。

成果物:

- 選択した物理マイクをAUHALでcapture
- mono/stereo入力の正規化と基本ゲイン
- システム音声とマイクのFloat32 stereo mix
- App→Driver共有SPSCリングバッファ
- Driverの`ReadInput`からZoom/Meet等へmixed audioを供給
- microphone permission導線と拒否・取消時の状態表示
- （旧）macOS 14.2以降でCore Audio tapを使う会議アプリ除外方式の試作。2026-09-04の仕様変更で廃止

合格条件:

1. Zoom/Meet相当の入力メーターで、物理マイクとテスト音声の両方を確認できる
2. micのみ、systemのみ、両方、muteの各組み合わせが期待どおりになる
3. app未起動・権限拒否・入力切断時は仮想入力が安全に無音になる
4. clipping、NaN、異常増幅が仮想入力へ出ない
5. ヘッドホン構成で3分の双方向試験を行い、再帰ループがない
6. 会議アプリ出力を共有音声へ戻すエコー問題について、対応OSと制約が文書化されている
7. mono micが左右へ正しく展開され、mix gainの既定値とclipping防止規則がテストされている
8. microphone/System Audio Recording権限の許可、拒否、後から取消の各状態から安全に復帰できる

Phase 3完了時点は機能MVPです。独立クロック間の長時間安定性はPhase 4で扱います。

2026-09-03に実施した旧仕様の4 source組み合わせ、app再起動、権限取消・復帰、入力機器抜き差し、
約198秒の双方向録音、および会議アプリ除外tapの結果は履歴として保持します。2026-09-04の仕様変更後の
global system audio、System Audio Recording権限、自動除外、開始・終了時の再構成は未検証です。

## Phase 4 — 長時間安定性と製品品質

詳細な依存順、非対象範囲、計測契約は[PHASE4_PLAN.md](PHASE4_PLAN.md)を正本とし、
実機試験は[PHASE4_VALIDATION.md](PHASE4_VALIDATION.md)に従います。

成果物:

- global tapと、virtual inputを実使用するprocess objectの自動除外
- 0件・未起動時のマイクまたは無音経路と、選択解除・終了・再起動時の安全なtap再構成
- 物理入力・process tap・仮想デバイス間の非同期SRC
- リング充填量とhost/sample time観測によるクロックドリフト補正
- buffer size、latency、safety offset変更への追従
- 入力デバイスの抜き差し、default変更、Bluetooth route changeへの再接続
- sleep/wake、app crash、driver再接続、OS音声再構成への耐性
- 音量、mute、meter、limiter、fade
- feedback検知、エコー防止方針
- XRUN、ring fill、実効sample rate、再接続回数の診断
- realtime規約とring bufferの自動テスト、長時間soak test
- Phase 3で実施した3分試験を超える10分以上のsoakとclock drift評価

合格条件:

1. Built-in/USBの8時間連続試験でring fillが目標中心から発散せず、warm-up後のXRUNが0件で、音声停止やクラッシュがない
2. 物理デバイスの抜き差し、sleep/wake、app再起動から自動回復する
3. Built-in/USBを必須対象として検証し、Bluetooth/AirPlayの対応可否と制約を明記する
4. 通常レベルの入力でclippingせず、mute/fade/limiterがclick noiseを発生させない
5. 対応macOSごとの回帰試験結果と既知制約が文書化される
6. realtime callbackのコードレビューと負荷試験に合格する

初期品質目標は、Built-in/USBでring fillのp95が容量の25〜75%以内とします。Bluetooth/AirPlayは
この目標の対象外とし、測定値と制約を別に記録します。
機器固有条件で目標を変更する場合は、理由と測定結果を残します。

## Release readiness — 配布可能化

Phase 4の音声品質とは別のリリースゲートとして扱います。

- Developer ID Applicationでapp/driverを署名し、Hardened Runtimeを構成
- Developer ID Installer署名済みpkgでHAL driverを配置
- pkg/appをnotarizeし、ticketをstaple
- clean machineで初回インストール、アップグレード、ロールバック、アンインストールを確認
- Gatekeeper、権限表示、再起動案内、ログ収集、バージョン互換性を確認
- macOS 13以降の対象バージョンとApple Silicon/Intelのサポート範囲を決定
- ライセンス表示とAppleサンプル由来コードの帰属を確認

Mac App Storeは共有HAL driverを配置できないため、現在の製品構成の主要配布先にはしません。

## Phaseごとの文書運用

- 着手時: 対象Phaseの詳細計画、非対象範囲、合格条件を固定する
- 実装中: 設計判断、ABI変更、既知制約を設計書へ反映する
- 検証時: build結果と実機結果を分けて記録する
- 完了時: `IMPLEMENTATION_STATUS.md`の現在地を更新し、次Phaseの着手条件を確認する
