# ADR-0005: per-client mix-minus routing

日付: 2026-09-07。状態: 採用・実装済み、実機未検証。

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
物理micは1系統。`None`は各tapが、選択時は単一AUHALがmixとbounded fan-outを行う。
control protocol/bank ABIを3へ更新し、helper所有のdynamic ring bankを配布する。
最大64登録client、capacity超過・未準備・不一致は無音。
変更時は全sessionをrevoke/drainし、fresh memoryとgenerationを配布する。

## Alternatives

- 全consumerの一括除外: local self-loopは防げるが、相互音声共有を満たさない。
- consumerごとの別device: UIDとユーザー操作を増やし、1 deviceの条件に反する。
- 1個のSPSCを複数clientでread: read indexの所有権が壊れる。
- global mixからself信号を減算: 別capture間の遅延・clock・gain差でself成分が残り得る。
- clientごとにtapとmicを複製: 同じprocessのcaptureを共有できず、mic資源と負荷が増える。
- 差分route publication: 無音切替を減らせるが、複数producerとmapping reclamationの契約が複雑になる。
  今回は全session切替で安全性を明確にする。

## Consequences

A outputはA用tapに含まれずB用tapには含まれる。Bも対称。通常system音と選択micは各入力へ届く構造になる。
同一PID複数clientは同じmixを独立readできる。アプリ名や2つの特定アプリへの依存はない。
変更時に全consumerへ短い無音が生じる。tap数、CPU、memoryはactive process数に応じて増える。
v2 app/helper/driverとの混在は音声互換性を持たず、3つ同時の更新が必要。
process単位より広いアプリ/helper群の自己音、外部network echo、AEC、長時間driftは今回の保証外。
API構築とdeterministic PCMはhost testで検証するが、実HALと会議アプリでの成立は別の実機ゲートとする。
