# ADR-0005: per-client mix-minus routing

日付: 2026-09-07。状態: 実装済み、2 consumer実機不成立・再設計判断待ち。

## Context

従来はSoundockを入力として使用中の全processを1つのglobal tapから除外していた。
A/B双方がSoundockを使うと互いの出力も消え、相互に音声を渡せなかった。
AudioServerPlugInは同じprocessの複数clientを識別できるため、captureとdeliveryを分離する必要がある。

本ADRは[ADR-0003](0003-input-only-global-tap.md)の全consumer一括除外と権限不足時のmic fallbackをsupersedeする。
入力専用device、global tap、手動アプリ選択なしの判断は維持する。
[ADR-0004](0004-separate-development-installation.md)のDev/Release分離も維持する。

## Decision

1台のinput-only deviceのまま、processごとにsingleton除外global tapを作る。
clientID→PID/incarnation→CaptureRoute→client専用SPSCという対応にする。
全process tapは1個のstacked private aggregate deviceのtap listへ順序付きで格納し、1本のIOProcが
aggregateの各stereo bufferを同じ順序のCaptureRouteへ渡す。processごとに別aggregate/IOProcを作らない。
物理micは1系統。`None`は各tapが、選択時は単一AUHALがmixとbounded fan-outを行う。
control protocol/bank ABIを3へ更新し、helper所有のdynamic ring bankを配布する。
最大64登録client、capacity超過・未準備・不一致は無音。
変更時は全sessionをrevoke/drainし、fresh memoryとgenerationを配布する。

`AddDeviceClient`はidentity登録だけとし、`StartIO`または実際に到達した
`ProcessInput(inClientID)`をactive認定の根拠にする。HALが複数IOProcを登録しても、待機登録を
一括採用しない。`ReadInput`はnative bufferを無音化し、受信者別ringの読み出しはclient IDが
保持される`ProcessInput`に置く。`ReadInput`はnative main bufferを無音化し、`ProcessInput`は
out-of-placeのsecondary bufferへclient別ringを書き込む。ProcessInputの到達はrealtime callbackから固定長atomic setへ
通知し、registry変更・route公開・ログは非RT control queueで行う。

## Alternatives

- 全consumerの一括除外: local self-loopは防げるが、相互音声共有を満たさない。
- consumerごとの別device: UIDとユーザー操作を増やし、1 deviceの条件に反する。
- 1個のSPSCを複数clientでread: read indexの所有権が壊れる。
- ReadInputだけでclient別配信: HALによってnative input bufferが共有されると、A/Bへ同じPCMが返る。
- global mixからself信号を減算: 別capture間の遅延・clock・gain差でself成分が残り得る。
- clientごとにtapとmicを複製: 同じprocessのcaptureを共有できず、mic資源と負荷が増える。
- process tapごとにprivate aggregate/IOProcを作る: 2 consumer実機試験で、tap IDとaggregate IDは別でも
  両consumerへ同じ660 Hz sourceが届いた。TapListが複数tapを保持できる公式構成に統合し、buffer→route対応を
  1 callback内で固定する。
- non-stacked aggregate: 1 aggregate・2 tapの実機試験でHALは2 buffers / 4 channelsを返したが、両bufferが
  同じ440 Hz sourceへ収束した。独立したtap streamを要求するためstacked aggregateへ変更する。
- stacked aggregate: 同じ2 consumer試験で2 buffers / 4 channels、`unmapped 0`、tap別callback/write、
  HALのclient別secondary bufferまでは成立したが、両consumerが再び同じ440 Hz sourceを受信した。
  複数のsingleton除外global tapから独立mix-minusを得る前提は、この実機では不成立と判定する。
- 差分route publication: 無音切替を減らせるが、複数producerとmapping reclamationの契約が複雑になる。
  今回は全session切替で安全性を明確にする。

## Consequences

A outputはA用tapに含まれずB用tapには含まれる。Bも対称。通常system音と選択micは各入力へ届く構造になる。
全tapが同じaggregate clockとcallbackを共有するため、tap間のbuffer対応とcallback境界も1か所で管理する。
同一PID複数clientは同じmixを独立readできる。アプリ名や2つの特定アプリへの依存はない。
変更時に全consumerへ短い無音が生じる。tap数、CPU、memoryはactive process数に応じて増える。
v2 app/helper/driverとの混在は音声互換性を持たず、3つ同時の更新が必要。
process単位より広いアプリ/helper群の自己音、外部network echo、AEC、長時間driftは今回の保証外。
API構築とdeterministic PCMはhost testで検証するが、実HALと会議アプリでの成立は別の実機ゲートとする。
2026-09-10の実機ゲートでnon-stacked/stackedの双方が同一PCMへ収束したため、このDecisionを完成方式として
採用しない。後継方式は別ADRで決定する。
