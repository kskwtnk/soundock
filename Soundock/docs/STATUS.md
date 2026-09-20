# プロトタイプの現状

更新日: 2026-09-20

Soundockは、ビデオ会議アプリとGPT-Liveの間で、会議相手・物理マイク・GPTの音声を共有できます。
物理マイクを選び、両アプリの入力をSoundockにすることで目的を満たしており、現状でプロトタイプとして完成しています。
追加機能や対応環境の拡大を残作業として扱いません。

## 備えている機能

- 入力専用の`Soundock Virtual Device`を1台公開。48 kHz、2 ch、interleaved Float32 PCM。
- Soundock入力を実使用中のprocessを自動検出し、その再生音と選択した物理マイクを共通の音声にする。
- 全利用アプリに同じ音声を渡す。物理マイクは「なし」も選択でき、通常の出力先は変更しない。
- 利用アプリや共有メモリの切替時は古い音声を破棄する。
- 配布版と共存するDebug開発版と、不具合調査時に明示起動する音質診断を備える。

## 確認結果

ビデオ会議アプリとGPT-Liveの双方向の音声到達・聴感品質をユーザーが確認済みです。
Zoomアプリ、Meet（Firefox・Chrome）での利用を確認しています。
既存の実機記録はmacOS 26.6.2・Apple Silicon・48 kHz出力・ヘッドホンです。

今回の整理ではmacOS 26.7 / Xcode 27.0 / macOS 27.0 SDKで、既存host test、Debug app/driver/helperのbuild・
ad-hoc署名、改名したfixtureのbuild、構文・文書リンクを確認しました。音声処理は変更せず、導入・実音声の再試験は行っていません。

## 利用上の制約

- Soundock入力を使わない別processの再生音は取り込まない。同じブラウザ音声process内のタブは分離しない。
- 入力と再生が別processのアプリの関連付けを推測しない。
- 共通音声には自己音も含む。echoの抑制は各アプリの処理に依存する。
- 現行の音声経路にはmacOS 14.2以降が必要。音声取得の準備失敗時はmicだけの正常継続を保証しない。
- 今回の配布pkgはApple Silicon向け。helperがarm64のみのためIntel Macでは利用できない。

## 配布状態

公開済みは`v0.2.0`。`v0.3.0`（build `3`）はDeveloper ID署名・公証・staple済みのpkgを作成済みで、未公開です。
このpkgでの導入・更新・削除の確認記録はありません。配布する場合は[リリース手順](RELEASING.md)を使います。

- 配布候補: `Soundock-0.3.0.pkg`（build元: `ef8517c`）
- 公証受付ID: `643c110f-4987-43e9-92f4-bfb824446edd`
- staple後SHA-256: `b76151bbda232b3d307c981f644b33179d6c0a2b4d6e87afcddc641ecd7a5c79`

音声経路は[構成](ARCHITECTURE.md)、変更時の確認方法は[共通mixの検証](COMMON_MIX_VALIDATION.md)を参照してください。
