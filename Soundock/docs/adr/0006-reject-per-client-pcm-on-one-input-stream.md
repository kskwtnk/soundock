# ADR-0006: 単一input streamのclient別PCM配送を採用しない

- Status: Accepted
- Date: 2026-09-10
- Supersedes: ADR-0005のclient別HAL配送に関する前提

現行の共通mix採用とcycle単位の配送契約は[ADR-0007](0007-common-mix-delivery.md)で確定しました。
以下の末尾にある「未合格」「未検証」は途中段階の記録です。最終改訂の実機合格範囲は
[STATUS.md](../STATUS.md)を参照してください。「任意数」は2 process固定をやめる設計方針で、実装上は最大64 clientです。

## Context

任意数のconsumerへ厳密なmix-minusを渡すには、consumer `i`ごとに次の異なる信号が必要です。

```text
destination[i] = physical mic + sum(process stem[j], j != i)
```

包含process tapからprocessごとの独立stemを取得できることは実機で確認済みです。一方、1つの
AudioServerPlugIn input streamから、同じ48 kHz stereo形式を使う複数HAL clientへ異なるPCMを返せるかは
未確定でした。製品交差routingでは2 clientの録音が同一となったため、tap、app mix、helper、shared memoryを
外し、Debug driverが`inClientID`由来の定数を直接書くprobeで配送段階だけを検査しました。

macOS 26.6.2、Apple Siliconでlegacy IOProcとAUHALの双方について、`ReadInput`、in-place
`ProcessInput`、out-of-place `ProcessInput`の6経路を確認しました。すべての経路で2 clientの録音は実質同一で、
client固有の定数にはなりませんでした。

## Decision

1つのAudioServerPlugIn input stream内で`inClientID`ごとにPCMを書き分ける方式を採用しません。
clientごとに異なるmixをclient別ringへ格納し、`ProcessInput` secondary bufferで書き分ける追加調整による
製品成立を見込みません。現行ABIのclient別ringは維持し、全ringへ同じ共通PCMを書きますが、driverは1本の
canonical ringをdevice I/O cycleごとに1回だけ読み、同じcycleの全clientへcacheした同一blockを返します。
`inClientID`はPCMの選択に使いません。

包含process tapによる独立stem取得は有効な部品として維持します。ただし、そのstemから作った異なるmixを
単一streamの各clientへ厳密に配送できるとは扱いません。

次方式は、次の制約を明示したうえで別の技術ゲートとして評価します。

- 1つのvirtual inputへ`physical mic + sum(active consumer outputs)`という共通mixを配送する
- active consumerはSoundock inputの利用状況から自動検出し、アプリ選択・除外UIを設けない
- 各consumer自身の再生成分の除去は、そのconsumerが持つecho cancellationに委ねる
- ChatGPT Liveと代表的な会議アプリで、自己音声の再入力とfeedbackが許容範囲になる場合だけ採用する

これは任意数のconsumerと単一deviceを両立できますが、Soundockだけで行うsample-exactなmix-minusでは
ありません。

## Consequences

- 1 device、1 input選択、固定アプリ名なしという利用体験を維持できます。
- process数に応じたdevice追加や、役割名を埋め込んだdeviceは導入しません。
- 同じstreamを受ける全consumerへPCMが共通であるというHALの実挙動に沿った構成になります。
- 自己音声除去の品質はChatGPTと会議アプリのecho cancellation実装に依存します。
- echo cancellationがvirtual inputで機能しないconsumerでは、自己音声の再認識やfeedbackを防げません。
- 厳密なdigital mix-minusを必須とする場合、consumerごとに別の配送endpointまたはconsumer内部との連携が
  必要であり、今回の単一device・汎用アプリという要件とは両立しません。

2026-09-10に2 process fixtureで両clientへ両toneが届き、MeetとChatGPT Liveでも双方向の音声経路を確認しました。
ただし実アプリ音声には強い歪みがあり、共通mix方式の音質とecho cancellationは未合格です。

2026-09-11のclient別ring統計と別runのMeet録画では、GPT-Live待機中にHALが独立ringの異なるread indexを切り替え、
最終PCMへ512-frame周期の不連続を作ることを確認しました。これは同じstreamのPCMが共通であるという判断を補強し、
client別ringをPCM選択へ使わないcanonical readへ実装を限定する根拠です。host testとbuildは合格していますが、
修正後の実機音質は未検証です。

callbackごとにcanonical ringを進める初版修正は、Meet音声がGPT-Liveへ届かない実機回帰を起こしました。同じI/O cycleの
複数clientへ同じblockを複製する必要があるため、`mIOCycleCounter`単位の事前確保cacheを追加しました。この改訂版は
host testとDebug/Release buildに合格しました。2026-09-11の実機再確認でもMeetとGPT-Liveの双方向配送、待機・発話中の
明瞭度、発話終了・ChatGPT停止後の品質維持に合格しました。これは共通PCM配送の成立を示しますが、consumer固有の
echo cancellationをSoundockの内部改善として扱いません。
