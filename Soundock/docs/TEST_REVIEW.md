# テストの責務と削減判断

更新日: 2026-09-14。v0.3.0公開準備で製品ロジック・UIを変えず、テストと実行入口を整理しました。
削除前の全34候補と根拠はcommit `a4f032b`の本ファイルで確認できます。
この文書は残す保証と、追加削減を判断する際の境界を保持します。

## 今回の整理

- 未使用の旧`SoundockDriverRingEndpoint`専用5テスト、ABIの二重検査、約1218万年後のindex周回試験、
  同じ処理のcallbackサイズ列挙、到達しないgain/入力設定、旧不具合の反復を期待する実演を削除。
- 同じ混合計算はmixer、取得経路は本番capture callback、完成PCMの複製はroutesへ集約。
  3 unique PIDと同一PIDの複数clientを一組にし、micなし/あり・1 process時の自己音を確認する。
- tap ringの起動時backlog破棄とresetを一つの実容量シナリオへ統合。mixerのsource切替はgetter値だけでなく出力で確認する。
- 診断analyzerの時刻ソートとclient別集計を一つのCLI試験へ統合。end markerを先に置き、ソート欠落が失敗になる入力を使う。
- client配送probeとprocess stem probeのbuild・analyzer確認を各手動入口へ移動。
  live-quality probeは診断起動時にbuildする。通常buildで調査用toolを毎回buildしない。
- 現行手順に接続されていない旧mix-minus analyzerとPhase2のWAV生成器を削除。

削除commit `44d2735`でhost test、Debug app/driver build・署名、診断toolのbuild/analyzer確認に成功しました。
管理者権限なしのGUI launchd領域で、release/dev両helperの接続・mapping・session resetにも合格しました。
これはローカルad-hoc署名の統合試験で、配布pkgを導入したsystem serviceの検証ではありません。

成功後の再精査では、mixerの重複guard検査を削除し、Debug/Releaseのhost test一覧を`test-host.sh`へ統合しました。
追加整理commit `1f15922`で全host testとDebug app/driver build・署名を再実行し、すべて成功しました。
driver factory symbol、shell/Python/plist構文、文書のローカルリンクにも問題はありません。
残る追加削減の候補は下表の条件を伴うため、保証を失う単純削除は行いません。

このテスト整理後に会議音声の実機再試験、Release app/driverの再build、Developer ID署名済みpkgの作成・導入は
行っていません。通常テストやprobeのbuild成功を、それらの合格に転用しません。

## 残す保証

| 検証 | 削除すると見逃す現実的な不具合 |
|---|---|
| [RingBufferTests](../Tests/SoundockRingBufferTests.c) | 満杯時の破壊、payload末尾のwrap、partial read、SPSCのsample欠落・順序破壊、ABI/generation/短いmapping/壊れたindex、初期化制約、trim境界。 |
| 同ファイルのtap ring | 起動時の古い音声、reset後の残留PCM・古い診断counter。下位ringの単純往復を繰り返さない。 |
| [RoutesTests](../Tests/SoundockRoutesTests.c) | 登録だけのclientの誤採用、StartIOなしの実入力、device停止・再開、incarnation更新、64件上限、同一cycleの完全複製と次cycleへの前進、cache reset、revokeの寿命。 |
| [CaptureRoutesTests](../Tests/SoundockCaptureRoutesTests.m) | 包含/除外の設定逆転、PID重複、2 process制約の復活、mic経路の接続漏れ、1 process時の全無音、process解決失敗後の誤配送。本番callbackを実行するが、実HAL合格ではない。 |
| [MixerTests](../Tests/SoundockMixerTests.c) | source切替の誤り、mono/stereo変換、欠けた入力、aliasing、NAN/Inf/clamp、0 frame、コピーの書き過ぎ。 |
| [DriverControlClientTests](../Tests/SoundockDriverControlClientTests.c) | 初回service不在・切断からの自動retry、不正configure、revoke後やstop後のmapping復活。実XPCの接続とmappingを使う。 |
| [AppControlClientTests](../Tests/SoundockAppControlClientTests.c) | 初回失敗からの再start、実mapping書込、client別statsの取り違え、古いgenerationのwriter。driverの自動retryと異なる契約。 |
| [ControlStatusTests](../Tests/SoundockControlStatusTests.c) | helperによる取消、旧peer/旧generationのACK採用、app/driver各切断、rosterのrole/version/revision不正、helper再起動のgeneration衝突。 |
| [ControlIntegrationTests](../Tests/SoundockControlIntegrationTests.c) | launchd、署名identity、release/dev service名の取り違え、zero-consumer mappingとsession reset。正規app接続のみで不正署名拒否まで合格にしない。 |
| [RealtimeDiagnosticsTests](../Tests/SoundockRealtimeDiagnosticsTests.c) | PCM統計・無音・timestamp gap・reset・snapshot整合性の誤り。誤診を防ぐために維持する。 |
| [AppStateTests](../Tests/SoundockAppStateTests.swift) | UIのpoll間に完了したgeneration変更の見落とし、一時stats=0での再起動反復、helper再起動後の再開失敗。 |
| [common mix analyzer](../Tests/test_common_mix_analyzer.py) | 片方の音がない録音を合格にする誤判定。正常/欠落の2ケース。 |
| [live quality analyzer](../Tests/test_live_quality_analyzer.py) | 累積値と区間差分の混同、時刻ソート欠落、client別統計の誤表示。 |
| [process stem analyzer](../Tests/test_process_stem_analyzer.py) | 独立取得probeの分離/混入誤判定。手動probe入口で確認する。 |
| [client delivery analyzer](../Tests/test_client_delivery_probe_analyzer.py) | 同じPCMを受けた別clientを「別PCM配送に成功」とする誤判定。手動probe入口で確認する。 |

`SoundockRouteRead`はcycle情報のないhostのfallbackとして製品に残ります。未使用の旧endpointと混同して削除しません。
共通mix用の録音プログラムは旧名`SoundockMixMinusFixture.c`のまま再利用しているため維持します。
独立process tap・client配送・最終入力統計のprobeは検証する境界が異なります。

## 追加削減の条件

| 対象 | 現時点での判断 |
|---|---|
| routesの64同時entryと1000回revoke、診断の10万回snapshot | 実際の同時entry失敗・寿命・不整合の保証を失う単純削除は不可。同期と観測条件を持つ試験への置換が必要。 |
| driver stop後の固定2秒待機 | 未来に予約したretryの不発を確認する。queue barrierだけでは代替不可。timer境界を制御するfixtureなしで削除しない。 |
| helperテスト内のapp status fixture | app/helper両側の別契約を確認している。移動のためのfake接続や準備が増えるなら、少数の直接確認を残す方が簡単。 |
| common/stem analyzerの波形生成 | 存在/除外は異なる判定。小さいfixtureを共有するだけのために新しいテスト基盤を作らない。 |
| Debug/Release buildのhost test再実行 | 一覧の二重管理は`test-host.sh`への統合で解消。両buildは別々に起動でき、source変更もあり得るため前回成功を根拠にskipしない。Release側もroutes/capture/analyzerを含む同じhost testを実行する。 |

件数・カバレッジ・削減率を目標にしません。残す各保証について現実的な失敗があり、削除より維持が安いかで判断します。
署名・bundle ID・pkg内容・導入後の確認は異なるartifactを検査するので、同名の確認を理由にまとめて削除しません。
