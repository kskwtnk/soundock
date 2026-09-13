# 音声ルーティングの判断と再発防止

更新日: 2026-09-13。対象: v0.3.0の共通mixに至る2026-09-07〜11の調査。

この文書は、過去のAIの断定を現行仕様として再利用しないための常設記録です。作業ログの全文は保持せず、
判断を変えた証拠と再検証の条件を残します。現在の要件は[REQUIREMENTS.md](REQUIREMENTS.md)、
実装は[ARCHITECTURE.md](ARCHITECTURE.md)、合格範囲は[STATUS.md](STATUS.md)を正本とします。

## AIが最初に押さえること

- 目的は「会議相手と自分の声をGPT-Liveへ、GPT-Liveの返答を会議へ渡す」こと。厳密なmix-minus自体は要求ではない。
- 単一の仮想入力と物理マイク選択を維持する。対象・除外アプリの登録、役割固定の複数device、追加課金のAPI統合は採用しない。
- 現行は、Soundock入力を実使用中のprocessの全再生音とmicを混ぜ、全clientへ同じPCMを返す。自己音も含む。
- `client ID`、別bufferアドレス、独立ring、tap生成成功は、受信アプリへ異なるPCMが届いた証拠ではない。
- 単一input streamのclient別PCMは、今回のmacOS/HAL構成の6経路probeで不成立。新しい独立実証なしに再採用しない。
- 共通streamは1 I/O cycleにつきringを1回読み、同じblockを全clientへコピーする。clientごとに時間軸を進めない。
- 自己音が入力へ戻ることと、会議相手へエコーが届くことは別。Soundock内部配送とconsumer側の音声処理を別々に評価する。
- BlackHole構成の成功はユーザーの実績。成功理由をAECだけと断定できる比較録音・AEC切替試験は残っていない。

## 何を間違えたか

AIは、自己音の再入力を避けるための理想的な数式を、利用者の目的より強い必須要件へ置き換えました。
さらにAPIの引数や内部構造から実HALの配送能力を推測し、未実証の方式を「実現可能」「正しい解決策」と断定しました。
実際に動いていた手動構成を比較基準として先に調べず、設定を増やす案や同じ未実証の配送方式へ戻ったことが遠回りの原因です。

| 当時の判断 | 実際に分かったこと・訂正 |
|---|---|
| 「Meetの除外を解除すると必ずエコーになる」 | 共通入力に自己音は入るが、その後のAEC等でどう扱われるかは別。実際に共通mixで双方向利用が成立した。自己音の含有だけで製品不成立と断定できない。 |
| 「`inClientID`があるので1入力からclient別mix-minusを返せる」 | 初めは「1入力では違う音を渡せない」、次にはAPI引数だけで「可能」と、実証なしに結論を反転した。clientの識別と独立した最終PCM配送は別の能力で、2 clientの最終録音が必要だった。 |
| 「別PID・別secondary bufferだからHAL配送は成立、原因はtap」 | bufferアドレスはcallback中の作業領域の観測にすぎない。後段で各アプリが何を受け取ったかは証明しない。PR #18引き継ぎと旧ADR-0005に残したこの結論は撤回する。 |
| 「包含tapがPASSしたのでclient別ringへ接続してよい」 | PASSはdriverを通さない独立音源取得だけ。配送は未合格のままで、PR #18と同じFAILを再現した。 |
| 「全ringへ同じPCMを書けば共通入力になる」 | 独立したread位置を切り替えると、同じ音源でも別時刻のblockを継ぎ、512-frame周期の段差を作る。 |
| 「全callbackで同じringを読めば直る」 | 1 cycle内で複数回消費するとclient間で音を取り合う。1回読んだblockを複製する必要があった。 |
| 「clip・underrunが0だから音質は正常、残りはAEC」 | 追加した診断clientと実アプリが受け取るPCMは同一と仮定できない。波形のblock反復・欠落は、その統計だけでは除外できなかった。 |
| 「BlackHoleではAECが効いたがSoundockでは効かない」 | 手動構成の実PCM、遅延、アプリ設定との対照測定がない。Soundock側には独立に修正すべき配送不良があり、AECだけへの原因帰属は不適切だった。 |

## 手動構成・却下方式・現行方式の違い

`M`は物理マイク、`A`はMeetが再生する会議相手の声、`B`はGPT-Liveの返答です。以下は音の構成を示す式で、
gain・遅延・アプリの音声処理を省略しています。

ユーザーが成功を報告した手動構成:

```text
Meet / GPT-Liveの出力 → 複数出力装置 → イヤホン
                                  └→ BlackHole
物理マイク → GarageBand（入力モニタリングON）→ BlackHole
BlackHole入力 → Meet / GPT-Live
```

申告された接続をそのまま読むと共通入力は`M + A + B`です。ただし当時のアプリ個別出力設定やBlackHole入力の
比較録音は確認できず、実際の全sampleがこの式だったことや成功原因までは確定できません。

| 項目 | BlackHole + GarageBand（申告構成） | 試みたclient別mix-minus | v0.3.0の現行実装 |
|---|---|---|---|
| Meet / GPTへの入力 | 同じ`M + A + B`と推定 | Meetへ`M + B`、GPTへ`M + A` | 同じ`M + A + B` |
| 再生音の取得 | 仮想出力へのloopback | processごとの除外tap、後に包含stem | 全active processを含む1本の包含tap |
| 通常の出力先 | 複数出力装置を設定 | 普段の出力を維持 | 普段の出力を維持 |
| マイクの追加 | GarageBandでmonitor | SoundockのAUHAL | SoundockのAUHAL |
| 自己音の除去 | 当時の効果・設定は未測定 | Soundockで配送前に除去する設計 | Soundockは除去せず、consumer側の処理に依存 |
| その他の再生音 | 複数出力装置を通る音 | 当初のglobal除外案は他アプリも含む | Soundock入力を使わない別processは含まない |

現行方式が手動構成に近いのは「同じmixを渡す」という点です。BlackHoleの仮想出力やGarageBandのmonitorを
Soundock内へそのまま移植したわけではありません。ヘッドホンは音響的な回り込みを減らしますが、デジタル入力から
自己音を引く機能ではありません。

一般にWebRTCではAEC等のecho制御が推奨されますが、特定アプリ・仮想入力での実効性を保証する規定ではありません。
この一般論だけでMeetやChatGPTの成功理由を確定しないでください。
([RFC 7874 §5](https://datatracker.ietf.org/doc/html/rfc7874#section-5))

Xcode 26.1.1 SDKの`AudioServerPlugIn.h`で、`ProcessInput`はcanonical形式の入力に対する信号処理段階と
定義されています。APIの存在から受信先ごとの独立streamまで推定せず、今回の配送判断は下記probeの実測に基づきます。
([AppleのProcessInput](https://developer.apple.com/documentation/coreaudio/audioserverpluginiooperation/kaudioserverpluginiooperationprocessinput))

## 調査の経緯と判断が変わった証拠

| 日付・範囲 | 試したことと観測 | 残すべき結論 |
|---|---|---|
| 09-07、最初の相談 | 0.2.0はSoundock入力使用processをglobal tapからまとめて除外。Meetの声がGPTへ届かない。AIは2入力案、次に単一入力のclient別mix-minusを提案。 | 共通除外が双方向利用の目的と衝突した。mix-minus必須への飛躍は不要だった。 |
| 09-08〜09、PR #18 | 2件目のStartIOがactive判定へ反映されない。登録の一括採用では待機・残留clientが約20件混入。実I/O観測、dead process掃除、世代切替を修正。 | `AddDeviceClient`は使用開始ではない。registry修正後もA/Bの録音はほぼ同一で、配送問題は残った。 |
| 09-09〜10、PR #18引き継ぎ | out-of-place化、tap/aggregateのUID分離・alive待ち、別aggregate／単一non-stacked／単一stackedを試行。2録音は同じ主成分へ収束。 | 方式は不合格。ただし最終録音とbufferアドレスから「tapだけが原因、HALは正常」とした局所化は証拠不足。 |
| 同調査の実行手順 | worktree移動後に再buildせず旧appで試験。相対pathを受け付けないinstall手順、ログの検索漏れ・非公開表示もあった。 | source、build成果物、導入driver、実行appを一致させない比較は無効。再起動を繰り返す前に試験条件を直す。 |
| 09-10、包含stem | 440/660 Hzの別processを2 tapで取得。期待toneは各0.100000、相互混入0、各576000 framesでPASS。その後の製品交差配送は2録音が同じ比率になりFAIL。 | 取得と配送を分けた試験なのに、取得PASSを配送採用の根拠へ拡張した。 |
| 09-10、配送単独probe | tap・mic・app mix・ring音声を外し、driverがclient ID由来の固有信号を出力。legacy IOProc／AUHAL × ReadInput／in-place／out-of-placeの6経路すべてFAIL。 | 今回の単一streamで異なるPCMを返す設計を却下。Appleの全OS・全構成での不可能性を証明したとは扱わない。 |
| 09-10、PR #19 | 1本の包含tapによる共通mixへ変更。2 clientとも440/660 Hzが約0.039でPASS。Meet + GPT-Liveの双方向到達も確認。ただし強い歪み。 | 経路は成立、音質は未合格。この段階で完成とはしない。 |
| 09-11、PR #20 | 同時callbackの参照取得競合を修正。診断を整え、GPT-Live待機中から劣化し入力停止側で回復することを確認。別runの会議録画で512-frame周期の不連続、peak 0.682でclipなし。 | 内部ringのread位置切替によるblock反復・飛びをhost testでも再現。gain・AEC・clock driftの推測で修正しない。 |
| 09-11、PR #20改訂 | canonical ringをcallbackごとに読む初版でMeet→GPTが欠落。`mIOCycleCounter`ごとに1回読み、cacheから全clientへ複製。 | 同一cycleの完全なblock配送とcycle間の連続性を両立。2台のMacによるMeet + GPT-Live再確認で双方向到達と聴感品質が合格。 |

音質診断にも不備がありました。Debug条件欠落による内部統計なし、複数processによるphase marker上書き、
開始前からChatGPTがactive、未読ringを含む合算overrunを順に解消しています。欠けた観測を「異常なし」とは扱いません。
別runの録画と統計は同じ秒数で照合せず、最終改訂後の合格はユーザーの実機・聴感報告として記録します。
修正前の数値を改訂後の定量測定値へ付け替えてはいけません。

## 次の変更時の判定手順

1. 利用者が欲しい音の到達先と設定数を先に固定する。新しい方式が目的を満たすか、成功済み構成と比較する。
2. 取得・mix・共有ring・HAL受信・実アプリ処理のどこを検証するか明記し、期待PCMと失敗時の次の判断を用意する。
3. APIの存在やhost testだけでHAL契約を補完しない。音源分離とclient別配送は独立に最終録音で実証する。
4. 共通mixの試験では両toneを期待する。旧mix-minus analyzerでself toneが検出されるのは現仕様の正常動作。
5. 再build・再導入の必要性を変更箇所から決め、作業directoryと成果物の絶対path、署名・version、起動appを確認する。
6. 音質は状態遷移、client/PID/generation、実際に読むring、sample連続性を同じrunで観測する。聴感と食い違えば測定範囲を疑う。
7. 反証が出たら旧結論をADRと引き継ぎで明示的に撤回する。「HAL配送は成立」など過去の要約を事実としてコピーしない。

## 根拠へ戻る入口

公開リポジトリ内の測定条件・値は[包含stem](PROCESS_STEM_VALIDATION.md)、[配送単独probe](CLIENT_DELIVERY_VALIDATION.md)、
[共通mixの回帰手順](COMMON_MIX_VALIDATION.md)を参照してください。変更は
[PR #18](https://github.com/kskwtnk/soundock/pull/18)、
[PR #19](https://github.com/kskwtnk/soundock/pull/19)、
[PR #20](https://github.com/kskwtnk/soundock/pull/20)で追跡できます。PR #18の「HAL配送は成立」という説明は上記訂正と併読します。
現行配送の主要変更は`3b1052e`（同時参照）、`d3f14ed`（初版canonical read）、`3cf6642`（cycle単位複製）、
実機合格の記録は`6f64fbf`です。過去の一時成果物や会議録音は公開資料に含めません。

以下は調査に使用したCodexタスクです。閲覧権限が必要で、公開読者がこれらを開かなくても本文だけで判断できます。

- [Meet音声をGPT-Liveへルーティング](thread://01a079de-bd06-78f0-b01c-41e83299d26a?hostId=local)
- [Fix 2-consumer mix-minus routing (2)](thread://01a07e74-60c2-7192-9d32-a05c7e378e0b?hostId=local)
- [Soundock PR #18 調査引き継ぎ](thread://01a08470-415b-7800-9767-b1c424dfa157?hostId=local)
- [音声ルーティングを再設計](thread://01a08932-4e1f-7052-9ad5-7a8756d56b60?hostId=local)
- [Diagnose Meet GPT-Live audio](thread://01a08abe-8ae4-7662-a8ba-a60c5753bdcb?hostId=local)
