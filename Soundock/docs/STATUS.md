# 実装状況

更新日: 2026-09-10
最新リリース: `0.2.0`

この文書は現在の実装と検証境界だけを示します。リリースごとの変更は
[変更履歴](../CHANGELOG.md)、未完了項目は[ROADMAP.md](ROADMAP.md)を参照してください。

## リリース済み0.2.0

- `Soundock Virtual Device`を48 kHz、2 ch、interleaved Float32 PCMの入力専用deviceとして公開
- global process tapのsystem audioと、`None`または選択したphysical micを1つの共通ringへmix
- Soundock inputを使用中のprocessをglobal tapから自動除外
- XPC/Mach helperを介したshared memory配布とgeneration切替
- Developer ID署名済みapp/driver/helperを含むnotarize・staple済みinstaller pkg

macOS 26.6.2、Apple SiliconでQuickTime実録音、Safari/Meet、ChatGPT Liveの自己process除外、
Debug/Release分離、上書き導入、公証済みpkgを確認しています。詳細なリリース実績は
[CHANGELOG.md](../CHANGELOG.md)に保持します。

## 未リリースsource

会議アプリとChatGPTが同じSoundock inputを使い、互いのoutputとphysical micを受け取るclient別routingを
検証中です。

- driverがclient ID、PID、incarnation、active I/Oを追跡
- helperがprotocol/bank ABI v3のclient別SPSC ringを配布
- driverがout-of-place `ProcessInput`のsecondary bufferへclient別ringを配送
- appがactive processごとの包含tapを作る実験的な2 process交差routing
- process/client変更時は全bankをrevokeし、新generationの空ringへ切替
- Debug driverが`ReadInput`とin/out-of-place `ProcessInput`を比較するclient固有信号probe

包含tapの前提は、macOS 26.6.2、Apple Silicon、48 kHz通常出力の実機fixtureで確認済みです。

```text
440 stem: expected 0.100000、660 rejected 0.000000、576000 frames
660 stem: expected 0.100000、440 rejected 0.000000、576000 frames
```

client registry、route bank、ring独立性、mic/cross mix、revoke競合はhost testで確認済みです。一方、2026-09-10の
実HAL交差routingでは2 clientの録音が実質同一となり不合格でした。A/Bとも440 Hzが約0.00664、660 Hzが
約0.04336で、現在のout-of-place `ProcessInput`配送を製品成立とは扱いません。driver固有信号によるlegacy
IOProc試験も3つのI/O方式すべてが不合格で、AUHAL client経路を次に確認します。

## 未検証・既知制約

- AUHAL clientでの`ReadInput`、in-place / out-of-place `ProcessInput`によるclient別固有信号
- Dev app/driver/helperを使ったN-process client別交差routingの実音声
- ChatGPT、Zoom、Safari/Chrome Meetのinput client PIDとoutput process objectの対応
- 同一PIDの複数client、0/1/2/3 active processの実HAL挙動
- physical micを含む実会議の音量、latency、echo、権限取消・再許可
- 長時間利用時のclock drift、ring underrun/overrun
- sleep/wake、device抜き差し、app/helper/coreaudiod再起動からの総合復帰
- clean machineでの新規導入、更新、アンインストール
- Intel Mac、macOS 13/14/15、Bluetooth、AirPlay、各種USB audio interface
- macOS 14.2未満ではprocess stemを取得できない
- speaker利用時の音響echoと独自AEC

実機fixtureの手順と結果は[PROCESS_STEM_VALIDATION.md](PROCESS_STEM_VALIDATION.md)を参照してください。
製品経路の次の実機手順は[CROSS_ROUTE_VALIDATION.md](CROSS_ROUTE_VALIDATION.md)を参照してください。
その前提となる配送probeは[CLIENT_DELIVERY_VALIDATION.md](CLIENT_DELIVERY_VALIDATION.md)を参照してください。
