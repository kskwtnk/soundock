# プロトタイプの現状

更新日: 2026-09-23

Soundockは、ビデオ会議アプリとGPT-Liveの間で、会議相手・物理マイク・GPTの音声を共有できます。
物理マイクを選び、両アプリの入力をSoundockにすることで目的を満たしており、現状でプロトタイプとして完成しています。

## 備えている機能

- 入力専用の`Soundock`を1台公開
  - 48 kHz、2 ch、interleaved Float32 PCM
- Soundock入力を実使用中のprocessの再生音、またはすべてのシステム再生音を選び、物理マイクと共通の音声にする
- 全利用アプリに同じ音声を渡す。物理マイクは「なし」も選択でき、通常の出力先は変更しない
- メニューバーに常駐し、波形アイコンから入力デバイスの選択・状態確認を行う
- 利用アプリや共有メモリの切替時は古い音声を破棄する
- 配布版と共存するDebug開発版と、不具合調査時に明示起動する音質診断を備える

## 確認結果

ビデオ会議アプリとGPT-Liveの双方向の音声到達・聴感品質をユーザーが確認済みです。
Zoomアプリ、Meet（Firefox・Chrome）での利用を確認しています。
既存の実機記録はmacOS 26.6.2・Apple Silicon・48 kHz出力・ヘッドホンです。
メニューバー常駐、メニューからのマイク選択・状態表示・終了をユーザーが実機で確認済みです。

自動検証はmacOS 26.7 / Xcode 27.0 / macOS 27.0 SDKで、host test、Debug app/driver/helperのbuild・ad-hoc署名、共通mix fixtureのbuildを確認済みです。
「すべてのシステム音」モードはDebug appのbuildを確認済みです。ユーザーがMeetとGPT-Liveを使い、基本的な音声到達を実機で確認しました。配布pkgでの確認は未実施です。

## 利用上の制約

- 初期設定の「すべてのシステム音」では通知音や音楽なども取り込む。「Soundockを入力にしているものだけ」では別processの再生音は取り込まない
- 同じブラウザ音声process内のタブは分離しない
- 入力と再生が別processのアプリの関連付けを推測しない
- 共通音声には自己音も含み、echoの抑制は各アプリの処理に依存する
- 現行の音声経路にはmacOS 14.2以降が必要
- 音声取得の準備失敗時はmicだけの正常継続を保証しない
- 設定変更後に一時的な無音を観測したことがある。再現せず、原因は未確定
- 配布pkgはApple Silicon向け
  - helperがarm64のみのためIntel Macでは利用できない

## 配布状態

[v0.3.0](https://github.com/kskwtnk/soundock/releases/tag/v0.3.0)を公開済みです。
Developer ID署名・公証・staple済みのpkg、削除スクリプト、checksumを配布しています。

音声経路は[構成](ARCHITECTURE.md)、変更時の確認方法は[共通mixの検証](COMMON_MIX_VALIDATION.md)を参照してください。
