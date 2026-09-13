# 実装状況

更新日: 2026-09-11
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

会議アプリとChatGPTが同じSoundock inputを使い、全active consumerのoutputとphysical micを受け取る共通mixを
実装し、Meet + GPT-Liveの実機試験に合格しています。

- driverがclient ID、PID、incarnation、active I/Oを追跡
- helperがprotocol/bank ABI v3のclient別SPSC ringを配布
- appが全active processを含む1本のtapを自動構成し、process数に依存しない共通mixを生成
- 共通mixを全client ringへfan-outし、driverが1 cycleで1回読んだblockを全`ProcessInput` callbackへ配送
- process/client変更時は全bankをrevokeし、新generationの空ringへ切替
- Debug driverが`ReadInput`とin/out-of-place `ProcessInput`を比較するclient固有信号probe

包含tapの前提は、macOS 26.6.2、Apple Silicon、48 kHz通常出力の実機fixtureで確認済みです。

```text
440 stem: expected 0.100000、660 rejected 0.000000、576000 frames
660 stem: expected 0.100000、440 rejected 0.000000、576000 frames
```

client registry、route bank、ring独立性、common mix、mic mix、revoke競合はhost testで確認済みです。一方、2026-09-10の
実HAL交差routingでは2 clientの録音が実質同一となり不合格でした。さらにdriver固有信号を使い、legacy IOProcと
AUHALそれぞれで`ReadInput`、in-place / out-of-place `ProcessInput`を確認しましたが、6経路すべてで2 clientの
録音は実質同一でした。したがって、現在のclient別ringと`ProcessInput`配送を製品設計として採用しません。

sourceは、active consumer outputsとphysical micの共通mixを1つのvirtual inputへ流すN-process方式へ変更済みです。
host test、Debug app/driver build、2 processの実HAL fixtureに合格しました。fixtureのA/B録音はいずれも720000 framesで、
440 Hzが約0.0396、660 Hzが約0.0390でした。MeetとChatGPT Liveでもphysical micと相手側の再生音を双方向に
渡せました。

Meet単独ではphysical micとbrowser再生音の品質に明白な問題はありませんでした。ChatGPTを起動した時点、または
GPT-Liveが発話を開始した時点から、会議用途で許容できない強い歪みが発生しました。劣化開始の正確な境界は
未判定です。経路の技術成立は確認できましたが、音質とecho cancellationは不合格または未判定であり、
製品完成とは扱いません。

source診断では、driver側のroute lifetime gateが同時callbackを共有参照として受け入れず、one-shot CASの競合を
mapping無効と同じsilenceへ変換していたことを特定しました。64本の異なるclient callbackを同時に入れるhost fixtureで、
修正前は62/64 callbackだけが参照を取得し、失敗した2 blockは実装上silenceになりました。gateをlock-freeな
参照countへ修正後は3回連続64/64で、既存のgeneration/revoke競合試験にも合格しています。Meet単独の
1 consumerでは生じにくく、ChatGPT参加後の
複数consumerで顕在化する実機症状と一致します。gain、buffer容量、limiter、AECは変更していません。

Debug sourceには、process tap直後、physical mic正規化直後、共通mix、tap→mic ring、client別App→Driver ring、
virtual input最終PCMを同じ時刻で集計する明示起動式fixtureを追加しました。音声sampleは保存しません。
実機合格には後述の内部段階再測定と聴感確認が必要であり、この修正を完成とは扱いません。

2026-09-11の修正後実機診断では、virtual input最終PCMについて、Meetのみ、ChatGPT起動、GPT-Live待機、
GPT-Live発話中、発話終了後、ChatGPT停止後の全区間でclip、NaN/Inf、silent frame、timestamp gapが0でした。
callbackは全区間512 framesで、10秒区間のwall-clock換算rateは47975.3〜48057.9 frames/sでした。短時間の
timer誤差を含むためclock driftの根拠にはしません。Debug appのSwift条件に`DEBUG`がなく内部段階の記録が
出なかったfixture不備は修正済みです。2回目のrunでは内部統計を取得できましたが、app、probe、markerによる
同一fileへの複数process書き込みでphase markerが上書きされました。各processを別fileへ記録し、終了後に時刻順で
解析するよう修正済みです。

3回目のrunでは全phaseと全段階を取得でき、clip、NaN/Inf、timestamp gapはすべて0、callback quantumは
512 framesで一定、tap→mic ringのunderrun、overrun、discardは0でした。GPT-Liveの開始・発話・停止では
client、PID、generationの変更はありませんでした。ただしChatGPT AudioServiceがsystem-only開始前からactiveで、
ChatGPT起動前後の比較にはなっていません。App→Driverの合算ring統計には継続的なoverrun/discardがありますが、
未読ringと配送中ringを区別できないため、client ID/PID別ring統計を追加済みです。client別再測定と聴感結果は未取得です。

4回目のrunでは開始時1 client、Meet追加後2、ChatGPT追加後3、ChatGPT停止後2へ遷移し、client別統計を取得しました。
全PCM段階のclip、NaN/Inf、timestamp gapは0、callback quantumは512 framesで一定でした。診断probeとFirefox/Meetの
ringは全phaseでoverrun 0です。ChatGPT ringはアプリ起動直後とGPT出力終了後に停止して満杯になりますが、GPT-Live
待機・発話中はwrite/read indexが約48 kHzで進み、fillは全稼働ringで約3696〜4592 frames、underrunは0でした。GPT発話開始・
終了でgeneration変更はなく、ring fillの発散もないためclock driftまたは未読ChatGPT ringによる他client破損の根拠は
ありません。一方、client別readに伴う各ringのdiscardは継続していました。同runの聴感では、GPT-Live待機開始時に
ガビガビ音が始まり、発話終了時に回復しました。稼働ring間のfill差は最大832 framesで、HALがclient IDを切り替える
たびに別の時間位置を継ぐ条件と一致します。

別runのMeet画面録画でも、GPT-Live稼働区間から512 frames（約10.67 ms）周期の同じsample位置に不連続が現れ、
終了後に消えました。33〜52秒の稼働区間ではcallback境界の正規化sample差中央値が0.241、近傍sample比が3.58で、
開始前は0.060と0.99、終了後は0.039と1.06でした。peakは0.682でclipはなく、段差の固定周期はAAC圧縮後にも残って
います。動画は診断runとは別時間軸のため、phase markerとの秒単位照合には使っていません。

以上から、最初に壊れる段階をApp→Driver ringの後、virtual input最終PCMのcallback境界と特定しました。原因は、
全ringに同じPCMを書いていても、driverが`inClientID`ごとの独立したread indexを交互に読み、異なる時間位置のblockを
1本のstreamへ継いでいたことです。host testは従来方式のblock重複と、1本のcanonical ringを読む修正後の連続性を
再現しています。

最初の修正では、全client callbackがcanonical ringをそれぞれ進める実装にしたため、実機でMeet音声がGPT-Liveへ
入らない回帰が発生しました。これは同じdevice I/O cycle内の複数clientへ同じblockを複製できていないためです。
sourceは`mIOCycleCounter`ごとにcanonical ringを1回だけ読み、事前確保cacheから同じblockを各既知clientへコピーする
方式へ修正しました。512-frameのhost testでは2 clientが各cycleの同じ完全なblockを受け取り、cycle間も連続します。
Debug/Release buildとhost testに合格しています。gain、buffer容量、limiter、AECは変更していません。

2026-09-11に改訂版を実機へ再導入し、2台のMacを使うMeet + GPT-Live構成で、Meet再生音とphysical micが
GPT-Liveへ届き、GPT-Live再生音がMeetへ届くことを確認しました。Meetのみ、ChatGPT起動、GPT-Live待機、発話中、
発話終了後、ChatGPT停止後を通して、以前の持続的なガビガビ音、crackle、clip、音切れは再現せず、終了後も品質を
維持しました。単一の`Soundock Dev Virtual Device`とphysical mic選択だけの操作性も維持しています。
これはSoundock内部PCM配送の実機合格であり、各consumer固有のecho cancellation効果を保証するものではありません。

## 未検証・既知制約

- 共通mixを使ったChatGPT Live、Zoom、Safari/Chrome Meetのecho cancellationとfeedback品質
- 3 process以上、同一PIDの複数client、0/1 processでの共通mix実音声
- ChatGPT、Zoom、Safari/Chrome Meetのinput client PIDとoutput process objectの対応
- physical micを含む実会議の音量、latency、echo、権限取消・再許可
- 長時間利用時のclock drift、ring underrun/overrun
- sleep/wake、device抜き差し、app/helper/coreaudiod再起動からの総合復帰
- clean machineでの新規導入、更新、アンインストール
- Intel Mac、macOS 13/14/15、Bluetooth、AirPlay、各種USB audio interface
- macOS 14.2未満ではprocess stemを取得できない
- speaker利用時の音響echoと独自AEC

実機fixtureの手順と結果は[PROCESS_STEM_VALIDATION.md](PROCESS_STEM_VALIDATION.md)を参照してください。
製品経路の次の実機手順は[COMMON_MIX_VALIDATION.md](COMMON_MIX_VALIDATION.md)を参照してください。
その前提となる配送probeは[CLIENT_DELIVERY_VALIDATION.md](CLIENT_DELIVERY_VALIDATION.md)を参照してください。
