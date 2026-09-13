# ADR-0007: 共通mixを1 I/O cycleに1回読み、全clientへ複製する

- Status: Accepted
- Date: 2026-09-13（実装・実機合格: 2026-09-11）
- Supersedes: ADR-0003のglobal取得・consumer除外、ADR-0005のclient別mix-minusと配送成立の前提
- Refines: ADR-0006の共通mix評価を現行方式として確定

## Context

目的は、会議の議論をGPT-Liveへ渡し、返答を会議へ返すことです。厳密な自己音除去をSoundock内で行うことは
利用者の必須要件ではありません。単一入力device、物理mic選択、対象・除外アプリの登録不要を維持します。

process別の音声取得は独立fixtureで成立しましたが、単一input streamのclient別PCMは6経路の実機probeで不成立でした。
別bufferアドレスやclient別ringを根拠に「HAL配送は成立」としたPR #18・旧ADR-0005の判断は撤回します。
これは今回の検証構成で採用できないという判断で、すべてのmacOS/HAL構成で不可能と証明したものではありません。

共通mixへ切り替えた後も、独立ringのread位置を切り替える実装が512-frame周期の不連続を作りました。
さらに1本のringを各callbackで進める初版修正では、同一cycleで音声を取り合い、Meet→GPTの欠落を起こしました。
経緯と再発防止は[ROUTING_LESSONS.md](../ROUTING_LESSONS.md)を参照してください。

## Decision

- Soundock入力を実使用中のclientからPIDを解決し、重複PIDをまとめ、全processを含む1本の包含tapを作る。
- `physical mic + all active process outputs`の共通mixを生成し、全clientへ同じPCMを返す。自己stemを引かない。
- 現行ABI v3のclient別ringを維持する。appは全ringへ同じPCMを書き、driverはbank先頭ringだけを配送に使う。
- HALの`mIOCycleCounter`ごとにringを1回だけ読み、事前確保cacheから同じcycleの全既知clientへ同じblockをコピーする。
- cacheはgenerationとdevice start/stopのepochを照合し、古いblockを再利用しない。reentrant callbackでは待機せず無音化する。
- 自己音再認識・echoの抑制はconsumer側の処理に依存する。独自AEC、厳密なmix-minus、全アプリでの無echoを保証しない。
- 仮想出力、monitor、役割固定device、対象・除外UI、Realtime API統合を追加しない。

## Consequences

- 単一入力とmic選択で、MeetとGPT-Liveの双方向利用を維持できる。
- BlackHole + GarageBandに近い共通mixだが、通常出力はmacOSに任せ、Soundockが再生を中継する必要はない。
- 取り込みはactive processだけ。他の音楽アプリ等を含むMac全体の録音は現仕様ではない。
- 2 process固定ではないが、実装上64 clientの上限がある。3 process以上や別consumerでの実機品質は別検証。
- 先頭以外のringは未読で満杯になり得る。配送品質はcanonical ringと最終PCMで判定し、全ring合算overrunで判定しない。
- 09-11の最終改訂は2台のMacでのMeet + GPT-Live双方向到達と聴感品質に合格。各consumerのAEC効果の定量検証とは区別する。

旧ADRの本文は当時の判断として残します。現在の動作・採用理由はこのADRと[ARCHITECTURE.md](../ARCHITECTURE.md)を優先します。
