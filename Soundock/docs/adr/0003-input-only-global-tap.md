# ADR-0003: 入力専用deviceとglobal process tapを使用する

- Status: Partially superseded by [ADR-0007](0007-common-mix-delivery.md)
- Date: 2026-09-05

現行は入力専用を維持し、global取得・consumer除外を包含tapと共通mixへ置き換えました。
以下は0.2.0当時の判断です。「自己音を戻すと必ずfeedbackになる」という断定や、14.2未満のmic専用動作を
現行要件へ転用しません。

## Context

初期実装は仮想outputへ送られたsystem audioをSoundock.appから物理outputへ戻し、その音をmicとmixする
monitor方式でした。この方式では利用者がmacOSのoutput先をSoundockへ変更する必要があり、物理出力への再生、
複数clock、再帰loopをSoundockが追加で管理します。

Core Audio process tapを使えば、macOS 14.2以降で通常のoutput先を変えずにsystem audioを取得できます。
一方、会議アプリの再生音まで仮想入力へ戻すと、相手の声を送り返すfeedbackが起きます。

## Decision

- virtual deviceはinput streamだけを公開します。
- system audioはglobal process tapで取得し、アプリ別の対象・除外設定を持ちません。
- `Soundock Virtual Device`をactive inputとして実使用中のCore Audio processだけをtapから自動除外します。
- 物理micは`None`を含む選択式にします。
- consumerまたは除外対象の変化時はtap callbackを停止・drainし、ringを新generationへ切り替えます。

この判断は、完了済みのmonitor output方式を置き換えます。

## Consequences

- 利用者はmacOSの通常output先を変更せずにSoundockを使えます。
- system audioにはmacOS 14.2以降とSystem Audio Recording許可が必要です。
- macOS 14.2未満ではmicのみ、または無音になります。
- 除外はprocess単位なので、Soundockを入力として使用中のprocess自身が再生する必要な音も同時には共有できません。
- 仮想output、物理output再生、アプリ名やbundle IDの例外UIは製品仕様から外れます。
