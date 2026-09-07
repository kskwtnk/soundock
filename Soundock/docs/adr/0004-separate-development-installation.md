# ADR-0004: Debug開発版を配布版から分離する

- Status: Accepted
- Date: 2026-09-07

## Context

従来のDebug buildは、配布版と同じapp bundle ID、driver bundle ID、device UID、Mach service、インストール先を
使用していました。そのため開発版とpkg版を交互に試すと、TCC権限とHALの保存状態を共有し、pkgのbundle version
判定によって古いdriverだけが残るなど、ソースと実際の導入物が一致しない状態を作れました。

開発中も、実際に配布したpkgがこのMacで動く状態を維持して回帰確認できる必要があります。

## Decision

Release configurationは既存の製品識別子と固定パスを維持します。Debug configurationはapp、driver、device、box、
model、AudioServerPlugIn factory、Mach serviceに`.dev`系の独立識別子を使い、driver、helper、LaunchDaemonも
別パスへ導入します。Debug appはbuild directoryから起動します。

開発版の導入・削除scriptは開発版の固定パスだけを変更し、配布版を操作しません。配布pkgはappとdriverの
relocationおよびbundle version checkを無効にし、ユーザーが明示的にpkgを実行したときは固定パスを更新します。

## Consequences

- 配布版を残したまま、開発版をbuild、導入、削除、比較できます。
- macOSには2つのvirtual inputが表示され、System Audio Recording権限もapp identityごとに扱われます。
- app間のsystem audio tap相互作用は検証対象を曖昧にするため、通常は一方だけを起動します。
- Debug識別子も継続利用する安定値として扱い、変更時は開発版の削除・再導入が必要です。
- 配布pkgはbundle内versionより古いpayloadでも固定パスを置換できるため、リリース工程でversionと内容の対応、
  署名、公証、checksumを厳格に確認します。
