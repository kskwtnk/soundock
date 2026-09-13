# 実装状況

更新日: 2026-09-14
公開済み: `v0.2.0` / 公開準備中: `v0.3.0`（build `3`）
音声実装の基準: PR #20マージ後の`f505a3b`。今回の準備では音声ロジックとUIを変更していません。

この文書は現在の実装と検証境界を示します。[要件](REQUIREMENTS.md)、[構成](ARCHITECTURE.md)、
[未完了の作業](ROADMAP.md)、[変更履歴](../CHANGELOG.md)をそれぞれ正本として参照してください。
過去の失敗と訂正は[ROUTING_LESSONS.md](ROUTING_LESSONS.md)に集約しています。

## v0.3.0の実装範囲

- 入力専用の`Soundock Virtual Device`を1台公開。48 kHz、2 ch、interleaved Float32 PCM。
- driverがclient ID、PID、incarnation、実際のI/Oを追跡し、active processを自動検出。
- 全active processを含む1本の包含tapと、選択した物理micから共通mixを生成。マイクは「なし」も選択可能。
- 自己音を含む同じPCMを全client ringへ書き、driverが1 I/O cycleで1回読み出したblockを全clientへ複製。
- protocol/bank ABI v3、最大64 client、各ring 16384 stereo frames。2 process固定の制約はない。
- process/client変更時に全bankをrevokeし、新generationの空ringへ切り替え。古い音声を再生しない。
- Debug開発版はapp・driver・helper・deviceを配布版と別identityに分離。
- Debug限定のclient配送probeと、明示起動時だけPCM以外の統計を保存する音質診断。

v0.2.0のglobal tapと使用中processの自動除外は、現行の製品経路では使いません。
自己音の除去を各consumerの処理に委ねる共通mixであり、Soundock単独の厳密なmix-minusではありません。

## 確認済みの範囲

実機環境はmacOS 26.6.2・Apple Silicon、通常出力48 kHz・ヘッドホンです。
ビルド環境はXcode 26.1.1 / macOS 26.1 SDK。確認のないアプリ版や機器型番は推定して補いません。

| 確認 | 結果・範囲 |
|---|---|
| 09-10 包含tap単独 | 440/660 Hzの独立取得で期待tone各0.100000、相互混入0。各576000 frames。driver配送はこの試験に含まない。 |
| 09-10 client別配送単独 | legacy IOProc / AUHAL × 3 I/O経路すべてFAIL。同一streamで異なるPCMを返す方式を却下した根拠。 |
| 09-10 共通mix fixture | 2 clientとも両toneを受信しPASS、各720000 frames。これは音声到達の試験で、後の音質修正より前の測定。 |
| 09-11 PR #20最終改訂 | 2台のMacを使い、Firefox/MeetとChatGPTアプリのGPT-Liveで、mic・Meet→GPT・GPT→Meetの到達をユーザーが確認。 |
| 同改訂の聴感 | Meetのみ、ChatGPT起動、GPT-Live待機・発話・終了、ChatGPT停止後を通して、持続的なガビガビ音・crackle・音切れが再現せず品質維持。 |
| PR #20自動検証 | 同時callbackの参照取得、512-frameの同一cycle複製とcycle間連続性、generation/revoke競合、既存host test、Debug/Release app・driver buildに合格。 |
| 09-13 公開準備のローカル検証 | 0.3.0 (3)で`build-local.sh`、Release app/driver build、4 bundleの版・識別子・ad-hoc署名、driver factory/type UUID、shell/plist/project構文、Markdownのローカルリンク確認に合格。 |
| 09-13〜14 テスト整理後 | `1f15922`で全host test、Debug app/driver build・ad-hoc署名、factory symbol、構文・ローカルリンク確認に合格。先行する削除commitでは診断toolのbuild/analyzer、GUI launchd領域のrelease/dev helper接続・mapping・session resetにも合格。 |
| 09-14 署名済みpkg作成 | `ef8517c`から0.3.0 (3)のRelease app/driver/helperとpkgをDeveloper ID署名で作成。全host test、pkg署名、固定pathへの更新policy、展開payloadの署名・版・識別子・factory・helper起動先、作成時checksum照合に合格。 |
| 09-14 pkg公証 | Apple公証Accepted、staple・ticket検証、pkg署名のnotary信頼確認、Gatekeeperの`Notarized Developer ID`評価、staple後のpkg・削除scriptのchecksum照合に合格。 |

公開候補は`Soundock-0.3.0.pkg`、公証受付IDは`643c110f-4987-43e9-92f4-bfb824446edd`です。
staple後のpkg SHA-256は`b76151bbda232b3d307c981f644b33179d6c0a2b4d6e87afcddc641ecd7a5c79`です。
導入・音声確認とReleaseへの添付には、この同じpkgを使います。

PR #20最終改訂後の合格は開発版を再導入した実機・聴感報告です。修正前の診断値を修正後の定量測定値として
扱わず、AECの抑圧量・全条件の無echo・新しいpkgでの再確認を済ませたとも扱いません。

v0.2.0ではDeveloper ID署名・公証・staple済みpkgと、別Macへの上書き導入・QuickTime録音を確認済みです。
配布版を維持したDebug版の導入・録音・削除にも過去の実績がありますが、v0.3.0のpkg検証へ転用しません。

09-13〜14のビルドはXcodeのSimulator接続警告、AppIntents抽出の省略警告、既存の未使用`try?`警告を含みますが、
macOS app/driverはすべて成功しています。Debug検証はad-hoc、上表のRelease pkgはDeveloper ID署名です。
新pkgの導入・会議音声の実機再試験は未実施です。管理者権限なしのhelper統合試験は、
pkg導入後のsystem service確認や、不正署名の拒否までを保証するものではありません。

今回作成したpkgのapp/driverはarm64 + x86_64、helperはarm64のみです。pkg全体の利用対象はApple Siliconです。
このMacの既存配布版はapp/driverとも0.2.0 (1)で、署名とチャンネルの読み取り確認に合格しました。更新は未実施です。

## v0.3.0公開前に残ること

- 公証済みv0.3.0 pkgを別Macへ導入し、app/driver/helper一式の更新と再起動後の双方向音声を確認。
- v0.3.0の新規導入・0.2.0からの更新・削除の結果を記録し、tagとGitHub Releaseを公開。

具体的な手順と判定項目は[RELEASING.md](RELEASING.md)を参照してください。文書・sourceの準備完了と
公証済み配布物の公開完了は別です。

## 既知制約・未検証条件

- 取得対象はSoundock入力を実使用中のprocess。入力を使わない別アプリの再生音は取り込まない。
- browserの同一音声process内のタブは分離しない。input PIDとoutput processが異なるアプリの関連付けは保証しない。
- 3 process以上、同一PIDの複数client、0/1 processの共通mix実音声は未検証（内部処理のhost testはあり）。
- Zoom、Safari/Chrome Meet、他のconsumer・設定での配送とecho cancellation品質は未検証。
- physical micを含む長時間会議、実測latency、clock drift、8時間soak、各種USB/Bluetooth/AirPlayは未検証。
- sleep/wake、権限取消・再許可、device抜き差し、app/helper/coreaudiod再起動からの総合復帰は未検証。
- 今回のpkgはIntel Mac非対応。macOS 13/14/15および他のOS版は未検証。現行の音声経路にはmacOS 14.2以降が必要。
- tap/process/mappingの準備失敗時にmicだけで正常継続する保証はない。macOS 14.2未満をmic専用モードとして案内しない。
- speakerからmicへの音響echoを除く独自AECはない。全アプリでの自己音再入力防止を保証しない。

再現可能な手順は[共通mix検証](COMMON_MIX_VALIDATION.md)、
[包含tap検証](PROCESS_STEM_VALIDATION.md)、[配送probe](CLIENT_DELIVERY_VALIDATION.md)に保持します。
