# ADR-0001: 仮想デバイスにAudioServerPlugInを使用する

- Status: Accepted
- Date: 2026-09-01

## Context

Soundockは物理ハードウェアではなく、ZoomやGoogle Meetから選択できる純粋な仮想入力deviceを公開する必要があります。
候補にはAudioServerPlugIn、AudioDriverKit、既存のBlackHoleへの依存がありました。

AudioDriverKitは物理audio device向けで、System Extension、DriverKit entitlement、provisioning、
ユーザー承認を追加で必要とします。BlackHoleは初期検証には有用ですが、利用者に別製品と複数deviceの設定を要求します。

## Decision

`SoundockDriver.driver`をAudioServerPlugInとして実装し、Soundock固有のbundle ID、Device UID、
Factory UUIDを使用します。Apple定義のAudioServerPlugIn Type UUIDは変更しません。

## Consequences

- Soundock単体で一貫したdevice名、format、IPC、更新手順を提供できます。
- driverはcoreaudiod内で動くため、realtime安全性とHAL契約をSoundock側で維持する必要があります。
- 配布には`/Library/Audio/Plug-Ins/HAL`への管理者権限付きinstall、Developer ID署名、公証、再起動が必要です。
- 現在の構成をMac App Storeだけで配布することはできません。
- AudioDriverKit entitlementは不要です。
