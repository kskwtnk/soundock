# v0.3.0 テスト削減・統合候補

調査日: 2026-09-13。対象: `80689586ef8a0fcb1f26a1dacd0f51c31b54c734`。
状態: **提案。テスト・製品コード・実行スクリプトは変更していない。**

削除を優先するのは、未使用の旧endpoint、ABIの二重検査、旧方式の失敗を期待する再現部分、到達しない設定値の網羅です。
実際の音切れ、再接続失敗、古いPCMの再生、共有メモリの解放競合を検出する保証は残します。
以下の「統合」は、記載した保証を移してから元のケースを削除する提案です。単にファイルをまとめて件数を減らす意味ではありません。

## 調査範囲と費用

`Tests/`の全21ファイルを読み、製品の呼び出し元、関連する全`test-*`、probe/fixtureのbuild・run・analyzer、
`build-local.sh`、`build-release-package.sh`、`verify-installed.sh`、実機検証文書と照合しました。
内訳は自動検証ソース14、手動検証・音源プログラム6、probe用plist 1です。別のXCTest targetやCIテスト定義はありません。

macOS 26.6.2 / Apple Siliconで、通常buildに含まれる次の11入口を順番に1回実行し、すべて成功しました。
時間はコンパイル・起動・RTKを含む壁時計時間です。キャッシュが存在する環境での観測であり、CIや初回buildの見積もりではありません。

| 実行入口 | 秒 |
|---|---:|
| `test-routes.sh`（registry/routes、capture） | 3.143 |
| `test-driver-control-client.sh`（driver、helper status、app） | 6.423 |
| `test-ring-buffer.sh` | 0.760 |
| `test-mixer.sh` | 0.571 |
| `test-realtime-diagnostics.sh` | 0.562 |
| `test-app-state.sh` | 1.359 |
| `test-client-delivery-probe.sh` | 0.474 |
| `test-process-stem-probe.sh` | 1.137 |
| `test_common_mix_analyzer.py` | 0.476 |
| `test_live_quality_analyzer.py` | 0.108 |
| `build-live-quality-probe.sh`（buildのみ） | 0.258 |
| **合計** | **15.271** |

コンパイル費用と待機を分けるため、生成済みの9テスト実行ファイルも各1回実行しました。
driver controlは4.315秒、残る8本は各0.015〜0.066秒でした。短いassertの削除は主に保守性を改善し、大幅な速度改善にはなりません。
ログと計時値はローカルの`.build/test-review/`にあります。

launchdを操作する`test-control-service.sh`、実音声を取得・再生する手動fixture、インストール済み構成の検査は、今回は内容の精査のみです。
この調査をv0.3.0配布物の実機合格や新たな音質合格として扱いません。

## A. 代替テストを増やさず削除できるもの

行番号は調査対象commitのものです。同じファイル内でも、削除対象以外の検査・準備処理は残します。

| ID | 対象 | 削除すると見逃すもの／残る根拠 | 費用と判断 |
|---|---|---|---|
| A1 | [RingBufferTests](../Tests/SoundockRingBufferTests.c) `TestABILayout`、23〜50行 | 同じsize・alignment・offsetは[RingBuffer.h](../Shared/SoundockRingBuffer.h) 72〜98行の`_Static_assert`でbuild時に検査済み。現在の固定128-byte構造で、実行時だけが検出する不具合はない。ABI変更時の審査は引き続き必要。 | layoutの二重管理を削除。実行時間への効果はほぼない。 |
| A2 | 同上 `TestDriverRingEndpoint`（389）、`TestDriverReadInputSilence`（446）、`TestDriverReadInputDropsStaleBacklog`（485）、`TestDriverReadInputRecoversProducerHeadroom`（558）、`TestEndpointConcurrentRevoke`（676）と専用`EndpointStressContext`/writer | 対象の`SoundockDriverRingEndpoint*`は製品から呼ばれていない。Xcode Sourcesには残るが、現行driver/control clientは`SoundockRouteView`を使用する。削除で見逃すのは未使用endpointの破損。現行の寿命・無音化はroutes側で扱う。 | 最優先。旧APIのための準備・256反復・revoke待機をまとめて削除可能。`test-ring-buffer.sh`と`test-driver-control-client.sh`の不要なendpointリンクも外せる。製品側の死んだコード整理は別変更。 |
| A3 | 同上 `TestMonotonicIndexIntegerWrap`、202〜230行 | 48 kHzで64-bit frame indexが一周するには約1218万年必要。mapping更新でindexは初期化される。実用的な会議時間でこの条件は起きない。 | 整数型の周回を人工的に作る検査は削除。通常のpayload末尾を跨ぐwrap試験は残す。 |
| A4 | 同上 `TestCallbackSizes`、93〜126行 | 64/128/256/512/1024で同じ単純往復を反復。合計1984 framesで2048容量の末尾も跨がない。小さいringの満杯・wrap・partialと、`common_timeline`の実ringを使う512-frame全PCM照合が残る。 | サイズ別の独立分岐は製品にない。現行のコピー量・順序の保証を重複するため削除。 |
| A5 | [MixerTests](../Tests/SoundockMixerTests.c) `TestSanitizeAndClamp`末尾、106〜110行のfinite/range反復 | 直前に全8 samplesを有限かつ範囲内の具体値と比較している。NaNは等値比較にも失敗する。 | 同じ結果の再確認だけなので削除。NAN/±Infを入力するケース自体は残す。 |
| A6 | 同上 `TestDefensiveInputs`のNULL configuration（115〜120）、`FLT_MAX` gain（122〜125）、NaN gain（141〜147） | 製品は非NULLのconfigurationと固定0.5 gainを渡す。UI等から異常gainを入力する経路はない。削除で失うのは公開製品が提供しない設定の防御動作の保証。 | 現行製品に結び付かない網羅を削除。残すケースのconfigurationは通常値で初期化する。PCM自体のNAN/Inf/過大値、短い入力の無音補完、書き込み境界、0-frameの検査は残す。 |
| A7 | 同上 `TestMicrophoneNormalization`の3-channel拒否、77〜81行 | [AudioInputRouter.swift](../SoundockApp/AudioInputRouter.swift) 148行で1/2 ch以外を開始前に拒否し、callbackには検査済みch数を渡す。 | 同じ拒否を下位の正常化関数で再検査するケースを削除。mono複製・stereoの左右を保つ検査は残す。 |
| A8 | [RoutesTests](../Tests/SoundockRoutesTests.c) `registry`の106〜113行 | observed clientへの後続StartIOとStopIOは、同じ関数のpendingシナリオ63〜66行で検査している。 | 重複した再登録・activationシーケンスを削除。StartIOなしで直接StopIOになる43〜51行は別条件なので残す。 |
| A9 | 同上 `common_timeline`前半、197〜217行 | 旧per-client readで`0,0,1,1,2,2`とブロックが反復することを期待する部分。現行cycle readを壊してもここは成功する。後半が「同一cycleは同じ完全block、次cycleは次block」を検査する。 | 旧不具合の実演を通常回帰から削除。反例と経緯は[ROUTING_LESSONS](ROUTING_LESSONS.md)に残す。 |
| A10 | [DriverControlClientTests](../Tests/SoundockDriverControlClientTests.c) 59〜74行の`system` mappingと`system_object`関連処理 | 作成後にconfigurationへ渡していない。テスト対象が読むのは`mixed`だけ。未使用メモリを作成できることしか確認していない。 | 旧構成のfixture残骸を削除。これは独立ケースの削減ではなく、テスト準備の削減。 |
| A11 | [ControlStatusTests](../Tests/SoundockControlStatusTests.c) `TestAppStatus`の55〜57行 | フィールド省略でready=0になる52〜54行の直後に、明示0でも同じ結果を検査。どちらも同じXPC getterに入り、省略時0はライブラリの動作。 | 明示0でconfigureをもう一度処理する部分を削除。省略→未ready、status→ready、revoke→未接続は残す。 |
| A12 | [RealtimeDiagnosticsTests](../Tests/SoundockRealtimeDiagnosticsTests.c) 49行のNULL/NULL照会 | 製品のsnapshot呼び出しは作成済みobserverと出力先を渡す。ここだけの削除で見逃す現行の音声・診断不具合は特定できない。 | 小さいが不要な防御入力検査として削除候補。PCM統計とsnapshot整合性は別の保証として残す。 |
| A13 | [RingBufferTests](../Tests/SoundockRingBufferTests.c) `TestTapRingLifecycle`冒頭599〜600行の不正容量3でのCreate | 非2冪の容量拒否は同ファイルの`TestInvalidInitialization`が7で検査済み。製品のtap容量は固定16384で、利用者が3等を指定する経路はない。 | wrapperでも同じ無効容量を作るケースを削除。下位ringのalignment・generation・容量制約はメモリ安全性の契約として一箇所に残す。 |
| A14 | [RealtimeDiagnosticsTests](../Tests/SoundockRealtimeDiagnosticsTests.c) 55〜57行の生成直後のzero snapshot | Createは同じResetを呼び、初期counterを0にする。既知record後にResetして0へ戻る69〜74行が残るため、初期値だけの再列挙の追加価値は小さい。 | 生成後のzero照合を削除。Create成功、実record値、使用後のResetは残す。 |

**A2と混同しないもの:** `SoundockRouteRead`は未使用ではありません。[SoundockDriver.c](../SoundockDriver.c) 4346〜4351行で、
cycle情報のないhostに対するfallbackとして使っています。そのためper-client readのテスト全削除は提案しません。
また、`SoundockRingTrimToFill`は現行tap ringとcycle readでも使うので、A2と一緒にその検査を削除しません。

## B. 保証を移して削除・統合するもの

| ID | 対象 | 元の検査を削除する前に残す内容 | 見逃しと費用の比較 |
|---|---|---|---|
| B1 | [RoutesTests](../Tests/SoundockRoutesTests.c) `routing`のmic有無×4clientの混合計算、133〜155行 | 既知の完成済みPCMを`WriteAll`へ渡し、fan-outと部分readの無音を検査する形に縮小。gain計算はMixerTests、tap/micからの経路接続はCaptureRoutesTestsへ集約する。通常配送の保証は`common_timeline`に置く。 | 同じ0.5倍計算を3層で確認する負担を削減。generation不一致、valid取消、満杯時drop、空bankは残す。これらは各層固有の停止条件。 |
| B2 | 同上 `registry`のnoisy 22登録シナリオ、68〜77行 | pendingシナリオへ「登録済みだが一度も入力要求のない3つ目のclient」を加え、それだけは最後までinactiveと確認する。 | 登録だけで全processをtapへ入れてしまう現実の回帰を維持し、22件を作る別シナリオを削除。64件上限の検査は独立して残す。 |
| B3 | [CaptureRoutesTests](../Tests/SoundockCaptureRoutesTests.m) pair（194〜216）、singleのmic再実行（247〜253）、too_many（255〜278） | 最初のsnapshotを「3 unique PID、うち1 PIDは2 client」にして、micなし/ありを1回ずつ通す。singleはsystem-onlyの自己音到達だけ残す。独立したthird-processブロックとsingleのmic混合を削除する。 | 重複PIDの二重取得、2 process上限の再導入、1 process時の全無音、mic経路切替を一組で検出できる。単にthird-processを消すと、過去の2-consumer制約復活を見逃す。 |
| B4 | 同上 `routes->count`/`common.running`の直接比較とPID列挙順の比較 | 本番コードがHALへ渡した包含processの**集合**、tapが1本であること、最終PCMに置き換える。`routes->common.tap`等、callback実行に必要なfixture接続は残す。 | 順序・内部変数名だけの変更で壊れる検査を削る。`FakeIO`が常に成功するため`running==true`はHALの実動作の証拠にならない。一方、`isExclusive==false`等は本番が正しいAPI設定を作る検査なので残す。 |
| B5 | [MixerTests](../Tests/SoundockMixerTests.c) `TestSourceCombinations`と`TestAtomicSourceControl` | `Create/GetConfiguration → SetSources → GetConfiguration → Process`を一続きにし、4通りのenabled組合せを出力PCMで確認。初期0.5 gainは既知の混合結果で検査する。getterのbooleanを列挙する独立ケースを削除。 | setter/getterの対応違いを取りこぼさず、「atomic」という名前でも実際は直列getter試験である二重構成をなくす。Cのatomic自体を検証するケースは増やさない。 |
| B6 | 同上 `TestCallbackSizes`、156〜174行 | 5サイズの先頭/末尾だけの比較を、代表512-frameの全出力と前後guard確認1回へ統合する。短い/欠けた入力とaliasingは既存ケースで維持。 | 途中frameの破損・書き過ぎを検出できる形へ置換。サイズごとに異なる製品分岐はない。現状は約0.018秒の実行なので速度改善を理由にしない。 |
| B7 | [RingBufferTests](../Tests/SoundockRingBufferTests.c) `TestTapRingLifecycle`と`TestTapRingDropsStartupBacklog` | 実容量ringを満たす→4096-frameまで古いPCMを捨てる→残るPCM確認→reset→古いPCMが読めない、を1シナリオにする。full/overrun自体の網羅は下位ringテストへ寄せる。 | tap wrapper独自のtrim値・generation更新・reset時の無音は残す。fill/read/writeのgetterを各段階で全列挙する重複は削除。reset後の診断counterクリアは1回確認する。 |
| B8 | [RoutesTests](../Tests/SoundockRoutesTests.c) `concurrent_entries`（293）と`race`（330） | 共有参照を保持するreaderを開始済みと確認し、closeは参照解放まで完了せず、解放後に完了・以後readは無音となる寿命試験へ統合する。同時entryが不当に失敗しない検査を同じfixtureへ残し、無制限待機にtimeoutを設ける。 | `race`はreader開始の同期がなく、1000回回しても実際に競合した保証がない。64本が個別ringを読める結果も、現行cacheの同時PCM配送の証拠ではない。単なる反復を削り、unmap中の参照と誤った排他を検出する保証を残す。 |
| B9 | [RealtimeDiagnosticsTests](../Tests/SoundockRealtimeDiagnosticsTests.c) `record_stress`/`snapshot_stress`の各10万回反復 | 同時実行を開始同期し、更新中に取得できた整合snapshotが実在することと最終counterを確認する短い試験へ置換する。CPU速度だけで決めた反復数を削る。 | 現状はGetSnapshotが失敗した回を全て無視し、readerがwriterと重ならなくても通る。統計値の食い違いを検出する価値はあるため、ストレス部分の丸ごと削除はしない。 |
| B10 | [DriverControlClientTests](../Tests/SoundockDriverControlClientTests.c) 最後の固定2秒待機、134〜146行 | stop前に予約されたretryを、テストのtimer境界で制御して発火させ、接続・mappingが復活しないことを確認して固定sleepを削除する。実XPCで不在serviceから復帰する前半は1回残す。 | 本体実行4.315秒のうち明示待機2秒が候補。queue barrierだけへの置換では未来のtimerが発火しないので不十分。テスト内の境界制御で実現できなければ現状維持。時短のため製品retryロジックを変えない。 |
| B11 | [AppControlClientTests](../Tests/SoundockAppControlClientTests.c) 53〜63行の2 ring読み出し・stats再列挙 | real XPCで受け取ったmappingに書ける検査とclient/PID/incarnationの対応は残す。内部read indexが順に0/1となる再確認はroutes/ringへ寄せ、statsは異なる値を持つ2clientが正しく区別される1回の確認へ縮小する。 | 非canonical ringのfillが増える現行診断でclient対応を失うと調査を誤る。一方、ここでのper-client直接read成功はMeet/GPTの配送合格ではない。 |
| B12 | [ControlStatusTests](../Tests/SoundockControlStatusTests.c) `TestAppStatus`（40〜69行） | app側status/revokeをAppControlClientTestsの実接続シナリオへ移し、helper側は送信statusと古いpeer拒否の検査に絞る。移行後はhelperテストからAppRingClient.cの直接includeと専用app生成を削除できる。 | app側message処理とhelperの内部状態を一つのfixtureへ結び付ける負担を減らす。helperのdriver入替・app切断・古いACKは異なる分岐で、重複として削らない。 |
| B13 | [test_live_quality_analyzer.py](../Tests/test_live_quality_analyzer.py) `test_load_and_phase_markers`（48）と`test_per_client_ring_summary`（63） | 後者の入力でend markerをstartより前に置く等、本当に時刻ソートが必要な順序にし、期待phaseのring差分が出るCLI試験1回へ統合。前者を削除する。出力はclient識別・差分値を検査し、タブ文字と列順全体への依存は必要な範囲に減らす。 | 現在の前者はstage recordこそ順不同だがmarkerは既にstart→end。`load`をソートしない実装にメモリ内で差し替えても成功した。並べ替え欠落を現在のテストが検出するとは言えない。 |
| B14 | [test_common_mix_analyzer.py](../Tests/test_common_mix_analyzer.py)と[test_process_stem_analyzer.py](../Tests/test_process_stem_analyzer.py)の波形生成、対応する2 analyzerのFloat32読込・tone射影 | analyzer共通処理を整理する場合に限り、波形fixtureと「既知振幅を読める」検査を共通化する。commonの全tone存在/欠落とstemの他process混入判定はそれぞれ残す。 | 共通の数式を別々に保守する費用は減るが、存在を求める条件と除外を求める条件は重複しない。現状2本のテストを先に削除しない。既知sineを入力し振幅を判定する試験は、単に数学ライブラリを試すものではない。 |

B8の同時entry検査は過去の実不具合に対応します。「利用者は2アプリだから64を2にすれば同じ」という削り方はしません。
64本には競合を起こす目的があり、過去に不当なentry失敗を露出させました。統合後もそれを検出する条件を確認します。
一方、単一cycleのPCM配送は`common_timeline`で別に確認し、共有参照の試験を配送合格として報告しません。

## C. 調査用ツール・実行入口の削減

| ID | 対象 | 提案／削除で失う保証 | 費用と条件 |
|---|---|---|---|
| C1 | [test-client-delivery-probe.sh](../Scripts/test-client-delivery-probe.sh)、[ClientDeliveryProbe.c](../Tests/SoundockClientDeliveryProbe.c)、[analyzer tests](../Tests/test_client_delivery_probe_analyzer.py) | `build-local.sh`から通常呼び出しを削除し、手動の旧方式再検証時にbuildとanalyzer自己確認を行う入口へ集約する。6 HAL経路のprobe本体・手順は独立して残す。 | 約0.474秒/通常build。通常入口が今検査するのは合成fileの判定とprobeのコンパイルだけ。実HALの6経路を走らせていない。現行の共通PCM不具合の検出は失わない。 |
| C2 | [test-process-stem-probe.sh](../Scripts/test-process-stem-probe.sh)、[ProcessStemProbe.m](../Tests/SoundockProcessStemProbe.m)、[StemTone.c](../Tests/SoundockStemTone.c)、[probe plist](../Tests/ProcessStemProbe-Info.plist)、[analyzer tests](../Tests/test_process_stem_analyzer.py) | 通常buildから外し、`run-process-stem-probe.sh`側でbuild・署名と必要なanalyzer確認をまとめて実行する。取得段階を切り分ける道具として保持。 | 約1.137秒/通常build。製品とは別に書かれたtap生成・録音プログラムで、build成功は製品経路の検証ではない。OS変更時や取得障害時の独立診断には価値がある。 |
| C3 | [build-live-quality-probe.sh](../Scripts/build-live-quality-probe.sh)の通常build呼び出し | `run-live-quality-diagnostics.sh`が起動前に既にbuildするため、`build-local.sh`での先行buildを削除可能。[LiveQualityProbe.c](../Tests/SoundockLiveQualityProbe.c)本体は残す。 | 約0.258秒/通常build。診断toolのコンパイル不良の発見が診断実行時へ移る。製品本体の検査や音声品質判定は失わない。 |
| C4 | [analyze-mix-minus-fixture.py](../Scripts/analyze-mix-minus-fixture.py)全体 | 削除可能。self toneを不合格にする旧判定で、現行スクリプト・現行合格手順から参照されていない。過去の再現が必要な場合は対象commitから取得する。 | 自動検証時間は変わらない。共通mixを誤って不合格にする古い判定と、その保守負担を取り除く。**[MixMinusFixture.c](../Tests/SoundockMixMinusFixture.c)とbuild scriptは現行共通mix試験が再利用しているため削除しない。** |
| C5 | [SoundockPhase2Tone.c](../Tests/SoundockPhase2Tone.c)と[generate-phase2-test-tone.sh](../Scripts/generate-phase2-test-tone.sh) | 両方削除候補。現行文書・build・runから接続されていない旧左右別tone生成器。 | 失うのは旧手動手順用WAVを再生成する便利機能で、自動で不具合を検出する保証はない。他のfixtureは同じ左右分離信号ではないので、同等の音源で代替済みとは説明しない。 |
| C6 | `build-local.sh` 13〜17行と`build-release-package.sh` 50〜54行の同じ5 test script | host testの入口を一箇所へ統合する。公開工程が同じsource/toolchainの合格を確認済みなら、その工程内での二重実行を省く。単独のrelease実行では合格確認を省略しない。 | 今回の計時では重複分は約9.675秒。現在のrelease側はroutes/capture/analyzerを実行しないため、そのまま「release側だけ残す」は不可。sourceの一致を確認できない過去の成功ログを流用しない。 |

C1〜C3は合計約1.869秒の通常build削減候補です。全15.271秒の約12%であり、劇的な高速化とは言えません。
これらは「削除してよいテスト本体」と「毎回実行する必要のない調査tool」を区別した判断です。
Debug/Releaseの署名・bundle ID・pkg内容・導入後の確認は、対象artifactや失敗箇所が異なるため重複扱いしません。

## 全ファイルの最終判断

各ファイルの残す保証は次のとおりです。削減候補がないファイルも含みます。

| 自動検証ソース | 判断・削除すると見逃す現実的な不具合 |
|---|---|
| [SoundockRingBufferTests.c](../Tests/SoundockRingBufferTests.c) | A1〜A4/A13/B7を削減。満杯時drop、payload wrap、partial read、generation/ABI/短いmapping/壊れたindex拒否、初期化制約、SPSCでのsample欠落・順序破壊、trim境界は残す。これらは音切れ・古い音声・メモリ破壊につながる。 |
| [SoundockRoutesTests.c](../Tests/SoundockRoutesTests.c) | A8/A9、B1/B2/B8。実入力によるactivation、device停止/再開、client再利用のincarnation、上限、同一cycleの完全複製、次cycleの前進、cache reset、fallbackの無音化・寿命を残す。 |
| [SoundockCaptureRoutesTests.m](../Tests/SoundockCaptureRoutesTests.m) | B3/B4。本番の包含tap設定、unique PID化、mic有無の異なるproducer経路、process解決失敗時にtapを作らず無音となる検査は残す。HALをfakeにしたことだけで自己検証とは判定しない。本番`.m`のcallbackを実行している。 |
| [SoundockMixerTests.c](../Tests/SoundockMixerTests.c) | A5〜A7/B5/B6。mic mono/stereo、source有無、短い入力とaliasing、PCMの有限化・clamp・境界を残す。`memcmp`使用だけを理由にstereo確認を消すと、誤ったch数/コピー長を見逃す。 |
| [SoundockDriverControlClientTests.c](../Tests/SoundockDriverControlClientTests.c) | A10/B10。実XPCのmapping、初回service不在からの自動retry、切断直後のrevokeと復帰、不正configure拒否、stop後のretry禁止を残す。偽serviceも実際のclient実装を通るため一律削除不可。 |
| [SoundockAppControlClientTests.c](../Tests/SoundockAppControlClientTests.c) | B11/B12。初回失敗から手動再start、実mappingの書き込み、generation更新、古いwriterの拒否を残す。driverの自動retryとは異なる契約。 |
| [SoundockControlStatusTests.c](../Tests/SoundockControlStatusTests.c) | A11/B12。helper自身によるmapping取消、driver ACKと旧peer/旧generation拒否、app/driver各切断、rosterのversion・revision・送信role拒否、helper再起動のgeneration seedを残す。別clientのテストだけではhelperの処理ミスを検出できない。 |
| [SoundockControlIntegrationTests.c](../Tests/SoundockControlIntegrationTests.c) | **削除候補なし。** 実launchdと署名identityによる正規app接続、zero-consumer mapping、session resetを通す唯一の入口。release/devのservice・identity取り違えを検出するので2modeを残す。ただし正規接続の成功だけで不正署名の拒否やroot/system domainを検証したとは扱わない。 |
| [SoundockRealtimeDiagnosticsTests.c](../Tests/SoundockRealtimeDiagnosticsTests.c) | A12/A14/B9。既知PCMのRMS材料・clip/nonfinite・無音・timestamp gapとreset、整合snapshotを残す。診断値を誤って読んでルーティングを再設計した過去があり、計算の正しさには実用価値がある。 |
| [SoundockAppStateTests.swift](../Tests/SoundockAppStateTests.swift) | **削除候補なし。** 26行で、timer間に完了するgeneration変更、一時的なstats=0、通常再接続、helper再起動で値が小さくなる場合を検査する。削除すると接続表示は同じなのに音声が再開しない実不具合を見逃す。 |
| [test_common_mix_analyzer.py](../Tests/test_common_mix_analyzer.py) | 正常/欠落の2ケースは残す。片方の音がない録音を合格にしてしまう誤判定を防ぐ。B14は共通処理整理後のみ。 |
| [test_live_quality_analyzer.py](../Tests/test_live_quality_analyzer.py) | B13で3ケースを2つの責務へ集約。累積値ではなく区間差分を使う検査と、順序の復元・client別差分のCLI検査を残す。 |
| [test_process_stem_analyzer.py](../Tests/test_process_stem_analyzer.py) | C2で通常buildから外す。独立診断を残す間は正常分離と混入の誤判定防止を残す。B14は条件付き。 |
| [test_client_delivery_probe_analyzer.py](../Tests/test_client_delivery_probe_analyzer.py) | C1で通常buildから外す。probeを再実行する入口に異なるsignature/同一signatureの最小2ケースを残す。後者は「別clientなら別PCM」という誤った合格を防ぐ。 |

手動用6プログラムとplistはC1〜C5で判断済みです。共通mix fixtureは両consumerへの実音声到達、live-quality probeは
app外の最終入力統計を観測するため、互いにもunit testにも統合して削除できません。tone生成やAUHAL初期化の見た目が似ていても、
独立process、複数IOProc、PCM保存の有無、OS権限という目的の違いがあります。

## 削減を実施するときの順序

1. AとC4/C5の明確な不要部分を削除する。host testと、影響するbuild入口の成功を確認する。
2. C1〜C3を通常buildから外し、手動入口が自己完結してbuild・必要な判定確認を行えるようにする。
3. Bを責務単位で統合し、対応する現実の失敗を検出できることを確認してから旧ケースを消す。
4. C6は公開時の合格確認と結び付けて行う。artifact固有の検査は残す。

今回の精査では製品ロジック・UIを変える必要は認めていません。検証方式の弱さを直すために本体を再設計しません。
統合に必要なテスト境界を用意できない候補は、削除済みとして数えず保留にします。件数・カバレッジ維持も削減率も合格条件にしません。
