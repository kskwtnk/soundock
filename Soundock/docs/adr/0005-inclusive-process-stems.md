# ADR-0005: 包含process tapによる独立stemを検証する

- Status: Superseded by [ADR-0006](0006-reject-per-client-pcm-on-one-input-stream.md) / [ADR-0007](0007-common-mix-delivery.md)
- Date: 2026-09-10

訂正: 以下の「client別HAL配送は成立」は当時の誤った推論でした。別bufferアドレスや独立ringは最終PCMの分離を
証明せず、後の配送単独probeは6経路すべて不合格でした。包含stem取得のPASSだけが有効な実証です。
下記の交差配送・役割固定device案・次工程は履歴であり、現行の要件や作業計画として使いません。

## Context

Soundockの目標は、physical micと会議アプリの再生をChatGPTへ渡し、physical micとChatGPTの再生を
会議アプリへ渡すことです。利用者が対象・除外アプリをSoundockで設定せず、両アプリが同じvirtual inputを
選ぶだけで成立させます。

PR #18では1台のinput-only device内のclient識別とclient別HAL配送は成立しました。一方、各consumerだけを
除外する複数global process tapは、別aggregate、単一non-stacked aggregate、単一stacked aggregateの
いずれでも同じPCMへ収束し、実機で不成立でした。

## Decision

global mixからselfを除外または減算せず、active virtual-input consumerごとに、そのprocessだけを包含する
stereo process tapを作ります。各tapを独立stemとし、受信先process自身を除くstemと1系統のphysical micだけを
加算します。

```text
destination[i] = physical mic + sum(process stem[j], j != i)
```

最初は製品app、driver、control protocolを変更せず、2つのtone processと2つの包含tapだけの検証用appで
独立PCM取得を実機判定します。このゲートが合格した場合だけ、PR #18で成立したclient registry、
client別ring、`ProcessInput`配送を必要な範囲で再設計します。

## Consequences

- 他のsystem audioを既定で含めず、会議とChatGPTの相互routingに必要な音だけを構成できます。
- Soundock側のアプリ選択・除外UIは不要です。
- virtual outputや通常output先の変更は不要です。
- process tapにはmacOS 14.2以降とSystem Audio Recording許可が必要です。
- browserやhelperを使うappでは、input clientとoutput processが一致しない可能性を実機確認します。
- speakerからphysical micへ戻る音響echoはdigital routingでは除去できないため、最初の合格環境は
  ヘッドホンとします。
- 検証が不合格ならこの方式は採用せず、2つの役割固定full-duplex virtual deviceを次の候補にします。

2026-09-10に440 Hzと660 Hzの別processを2本の包含tapで同時取得し、双方で期待tone 0.100000、
相手tone 0.000000、576000 framesを確認しました。独立stemの技術ゲートは合格です。次は製品routingと
実アプリのprocess対応を、この判断に基づいて実装・検証します。
