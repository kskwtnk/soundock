# Soundock v0.3.0 要件

更新日: 2026-09-14。現行コードを基準とする製品要件です。公開・検証状況は[STATUS.md](STATUS.md)を参照してください。

## 利用者が実現すること

会議相手の声と自分のマイク音声をChatGPTの音声会話（本リポジトリではGPT-Live）へ渡し、GPT-Liveの返答を
会議参加者へ届けます。Soundockで選ぶのは物理マイク1つ、マイクを送らない場合は「なし」です。
利用アプリは同じ`Soundock Virtual Device`を入力に選び、普段の出力先を使い続けます。

BlackHole、GarageBand、複数出力装置を別途構成する必要はありません。SoundockはChatGPTの外部音声入力として
働き、Realtime APIのクライアントやAPI課金経路を追加しません。

## 現行の動作契約

| 対象 | 要件と現在の挙動 |
|---|---|
| 仮想デバイス | 配布版は入力専用1台、48 kHz・2 ch・interleaved Float32 PCM。仮想出力とmic monitorは持たない。 |
| 再生音の対象 | Soundock入力を実使用中のHAL clientのPIDを自動検出し、対応するprocessの出力を包含する。Mac全体の録音ではない。 |
| 共通入力 | 全active processの出力と任意の物理micを混ぜ、全clientへ同じPCMを渡す。受信先自身の再生音も含む。 |
| プロセス単位 | 同一PIDの複数clientは再生音を重複取得しない。同じブラウザ音声process内の別タブは区別しない。別helperの関連付けをアプリ名で推測しない。 |
| 件数 | 2 process固定ではない。現在のregistry/bankには64 clientの上限があり、任意数・無制限とは表明しない。3 process以上の実機品質は未検証。 |
| 0 / 1 process | 0件ではtapを作らない。1件ではそのprocessの再生音と選択micを返す。「1件ならmicのみ」は旧方式。 |
| マイク | 物理入力のみ選択可能。選択を保存し、消失時は「なし」へ戻す。選択micの権限不足ではrouteを開始しない。 |
| 再構成 | client/process/micや共有mappingの変更時は停止・drainし、新generationへ切り替える。短い無音を許容し、古い音声を再生しない。 |
| 失敗時 | process解決、tap開始、共有mappingの準備に失敗したrouteは安全に停止・無音化する。micだけへの正常縮退を保証しない。 |
| 音量 | system全体とmicへ既定gainを1回ずつ適用する。UIにgain、meter、mute操作はない。クリップ防止の高度なlimiterやASRCは未実装。 |

例えば、MeetとGPT-Liveの両方が入力としてSoundockを使えば両方の再生音を取り込みます。別の音楽アプリが
Soundock入力を使わず再生しているだけなら、その音は対象外です。同じブラウザprocessにまとめられた再生音は
含まれることがあります。この違いを「アプリを自動選択するので全システム音が入る」と説明しないでください。

## 音質とechoの責任境界

Soundockは共通PCMの連続した配送を担います。各consumerが自己音を再送・再認識しないかは、そのアプリの
echo cancellation等の処理と利用条件に依存します。独自AECやsample-exactなmix-minusを提供するとは表明しません。
最初の確認条件はヘッドホンです。実機合格はMeet（Firefox）+ ChatGPTアプリの確認構成に限り、
Zoomや別ブラウザ・アプリ版へ自動的に広げません。

基本受入条件は、会議相手・mic・GPT返答が必要な相手へ明瞭に届き、GPT-Liveの待機・発話・終了後に
持続的な歪みや音切れがないことです。独立fixtureによる配送判定と実アプリでのecho・聴感判定を区別します。
手順は[COMMON_MIX_VALIDATION.md](COMMON_MIX_VALIDATION.md)にあります。

## 環境と配布

- 今回の配布pkgはApple Silicon向け。helperがarm64のみのため、Intel Macでは利用できない。
- この音声経路にはmacOS 14.2以降のprocess tapが必要。app 13.0 / driver 12.0のdeployment targetは動作保証範囲ではない。
- System Audio Recording許可、mic選択時はMicrophone許可が必要。48 kHzのtap出力と48 kHz対応の物理micを使う。
- app・driver・helper・LaunchDaemonを揃えたDeveloper ID署名・公証・staple済みpkgを配布する。
- protocol/bank ABI v3へ更新するため0.2.0の構成品と混在させない。導入・更新・削除後は利用者がMacを再起動する。
- Debug開発版は別identityであり、配布版と区別して導入・削除する。

## 今回の対象外

- 対象・除外アプリの手動登録、ChatGPT専用など役割固定の複数仮想デバイス
- OpenAI Realtime APIへの置換、独自会議・音声会話クライアント
- 仮想出力、物理スピーカーへのmonitor、macOSの既定出力の自動切替
- 独自AEC、全アプリでの自己音除去保証、未検証OS・機器での動作保証
- AudioDriverKitへの移行、Mac App Store単独配布

変更理由と却下済み前提は[ROUTING_LESSONS.md](ROUTING_LESSONS.md)と[ADR](adr/README.md)を参照してください。
