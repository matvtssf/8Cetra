# 8Cetra driver status

This file is the **editable source of truth** for the list the app shows in **Help ▸ Driver Status**
(the Song Info modal's "i" button). Edit it and restart 8Cetra — no rebuild is needed. The packaged app
ships this same file beside `8Cetra.exe`; a development run reads it from this path.

How to edit:

* `## Name` starts a group (the music-system family).
* `### Game — ゲーム名` starts one entry. The game title may be written once (English only) or with
  ` — ` between the English and Japanese forms.
* `en: ...` is the English status sentence and `ja: ...` the Japanese one. Either may be omitted; the
  other language is then used for both.
* Keep one `en:`/`ja:` line per entry. Long sentences wrap fine in the app.

Compatibility audit 2026-11-07: every supported driver below was reviewed against the measurement
rounds recorded in `docs/` (oracle A/Bs, cartridge comparisons, round-trip exports). "Open" names the
defects still known, not guesses.

## AKAO PlayStation

### Final Fantasy 7 — ファイナルファンタジー VII
en: near completion. Import, playback and export verified end to end; vibrato and reverb measured against the game; exports load in the real FF7 player. Open: sequence-side reverb conversion, and the deep audit round.
ja: 完成に近づいています。取り込み・再生・書き出しは一通り検証され、ビブラートとリバーブは実機と照合、書き出しも実プレイヤーで読み込み確認済みです。残項目: シーケンス側のリバーブ変換と詳細監査

### Final Fantasy 8 — ファイナルファンタジー VIII
en: near completion. The retail corpus imports and plays; multisample instruments supported; the VERSION_3_1 MiniPSF writer round-trips. Open: the deep audit round.
ja: 完成に近づいています。市販曲の取り込みと再生、マルチサンプル楽器に対応し、VERSION_3_1 MiniPSF 書き出しも往復検証済みです。残項目: 詳細監査

### Final Fantasy 9 — ファイナルファンタジー IX
en: near completion. The 1,696-track retail corpus imports and plays; the self-contained VERSION_3_2 PSF writer round-trips. Open: the deep audit round.
ja: 完成に近づいています。1,696 曲の市販曲を取り込み・再生でき、単体 VERSION_3_2 PSF 書き出しも往復検証済みです。残項目: 詳細監査

## AKAO SNES

### Final Fantasy 4 SNES — ファイナルファンタジー IV SNES
en: near completion. Pitch oracle-calibrated against the cartridge (+14-cent correction landed); volume and decay laws measured; $FF40 tuning decoded. Open: per-row pitch (rows land on 28k/32k/56k), the Fight 2 loop swallowing the ending, SFX pitch bends, one hot lead (Theme of Love), and Red Wings / Kingdom Baron still unverified.
ja: 完成に近づいています。ピッチはカートリッジと照合して補正済み（+14セント修正を反映）、音量・減衰の法則を実測、$FF40 チューニングを解析済み。残項目: 行単位のピッチ、Fight 2 のループが終端を飲み込む問題、効果音のピッチベンド、Theme of Love の主旋律が大きすぎる問題、Red Wings / Kingdom Baron は未検証

### Final Fantasy 5 / 6 SNES — ファイナルファンタジー V / VI SNES
en: near completion. The retail corpora import and play; FF6's vibrato and LFO behaviour measured against the cartridge. The echo is the S-DSP echo, never the PSX reverb. Open: the deep audit round.
ja: 完成に近づいています。市販曲の取り込みと再生に対応し、FF6 のビブラートと LFO は実機と照合済みです。エコーは S-DSP のエコーを使用します（PSX リバーブではありません）。残項目: 詳細監査

### Chrono Trigger SNES — クロノ・トリガー SNES
en: near completion. Whole-corpus cartridge A/B leaves only 2 duration and 1 shape differences; echo constants, the percussion kit and the PWM instrument are decoded, and the song runs its own unmodified V4-CT driver when written. Open: SFX extraction.
ja: 完成に近づいています。全曲のカートリッジ比較で残差は長さ 2 件・波形 1 件のみ。エコー定数・パーカッションキット・PWM 楽器を解析済みで、書き出しはゲーム本来の V4-CT ドライバーで動作します。残項目: 効果音の抽出

### Radical Dreamers — ラジカルドリーマーズ
en: working but lightly covered. Imports, plays and writes its own BSGAME-dialect .spc, audited on 24 snapshot fixtures only — not yet the whole corpus.
ja: 動作しますが検証は限定的です。BSGAME 系 .spc の取り込み・再生・書き出しに対応し、24 曲のスナップショットで監査済み。全曲規模の監査はまだです

## Suzuki SNES

### Seiken Densetsu 2 SNES — 聖剣伝説2 SNES
en: mid to near completion. The 2026-11-07 accuracy rounds disassembled the driver and measured every law; the wrong-register echo capture is fixed and the pitch law is exact (+0.7 cents median). Earlier echo / corrupted-pitch / wrong-sample reports should be re-checked on the current build.
ja: ほぼ完成に近づいています。2026-11-07 の精度向上ラウンドでドライバーを逆アセンブルし全法則を実測。レジスタ取り違えだったエコー取得を修正し、ピッチ法則も正確になりました（中央値 +0.7セント）。以前のエコー・音程崩れ・サンプル違いの報告は現行ビルドで再確認してください

### Seiken Densetsu 3 SNES — 聖剣伝説3 SNES
en: mid to near completion. Same accuracy rounds as SD2: driver laws measured, echo capture fixed, pitch law exact. Open: the vibrato Hz law.
ja: ほぼ完成に近づいています。SD2 と同じ精度向上ラウンドで法則を実測、エコー取得を修正、ピッチ法則も正確です。残項目: ビブラートの Hz 法則

### Super Mario RPG — スーパーマリオRPG
en: mid to near completion. Pitch slides (E5/F6) are implemented now, and the SD2/SD3 accuracy fixes apply here too. Open: the vibrato Hz law, and drums whose sample sits at SRCN $FF (a data limit in the song itself, not a decoder bug).
ja: ほぼ完成に近づいています。ピッチスライド（E5/F6）に対応し、SD2/SD3 の精度修正もここに適用済みです。残項目: ビブラートの Hz 法則と、SRCN $FF にサンプルがあるドラム（デコーダではなく曲データ側の制限です）

## N-SPC

### Super Mario World SNES — スーパーマリオワールド SNES
en: beta. All 36 stock songs decode from the ROM alone; the loop region and 256-pass unroll are fixed. Open: sequences still rough, pitch-law boundary words, SFX.
ja: ベータ版です。ROM だけから全 36 曲を解析し、ループ領域と 256 パス展開は修正済み。残項目: シーケンスの乱れ、ピッチ法則の境界語、効果音

### Super Mario All-Stars SNES — スーパーマリオコレクション SNES
en: beta. The same Earlier dialect as Super Mario World, with the same fixes and the same open items; it targets the SMW writer.
ja: ベータ版です。スーパーマリオワールドと同じ Earlier 系で、修正も残項目も同じ。書き出し先は SMW ライターです

### ActRaiser 1 and 2 — アクトレイザー 1・2
en: beta. The loop-region fix applies here too. Open: sequences and tuning are still off; no cartridge capture harness for this family yet.
ja: ベータ版です。ループ領域の修正はここにも適用済み。残項目: シーケンスとチューニングの乱れ。このファミリー向けのカートリッジ検証環境はまだありません

## NES 2A03

### Final Fantasy 1/2/3 FC/NES — ファイナルファンタジー 1/2/3 FC/NES
en: mid to near completion. Imports play with legato measured per song (docs/10). Open: volume issues and SFX extraction; there is no NES output writer, so imports target the FF7 driver.
ja: ほぼ完成に近づいています。レガートを実測の上で適用した取り込み曲が再生されます（docs/10）。残項目: 音量と効果音の抽出。NES 用の出力ライターはなく、取り込み曲は FF7 ドライバーを対象にします

## Sony SEQ/VAB

### Final Fantasy 5 PSX — ファイナルファンタジー V PS1
en: working. The full retail corpus (56/56) imports and plays. No native writer — targets the FF9 driver. Open: the deep audit round.
ja: 動作します。市販全曲（56/56）の取り込みと再生に対応。ネイティブの書き出しはなく FF9 ドライバーを対象にします。残項目: 詳細監査

### Final Fantasy 1/2 (Origins) PS1 — ファイナルファンタジー 1/2 (Origins) PS1
en: working. The Origins corpus (36/36) imports and plays. No native writer — targets the FF9 driver. Open: the deep audit round.
ja: 動作します。Origins 収録曲（36/36）の取り込みと再生に対応。ネイティブの書き出しはなく FF9 ドライバーを対象にします。残項目: 詳細監査

## TOSE SNTp

### Final Fantasy 6 PSX — ファイナルファンタジー VI PS1
en: working. The retail corpus (85/85) imports and plays. Open: tempo handling is still a placeholder; targets the FF9 driver.
ja: 動作します。市販全曲（85/85）の取り込みと再生に対応。残項目: テンポ処理はまだ仮実装。FF9 ドライバーを対象にします

### Chrono Trigger PSX — クロノ・トリガー PSX
en: working. The retail corpus (75/75) imports and plays. Open: tempo handling is still a placeholder; no output driver — maps to FF9.
ja: 動作します。市販全曲（75/75）の取り込みと再生に対応。残項目: テンポ処理はまだ仮実装。出力ドライバーはなく FF9 にマッピングされます

## Square SMD/WDS

### Xenogears PSX — ゼノギアス PS1
en: working. Imports and plays; the 25-track SMD header survives whole through the FF9 target. Open: the deep audit round.
ja: 動作します。取り込みと再生に対応し、25 トラックの SMD ヘッダーも FF9 対象を経由してそのまま保たれます。残項目: 詳細監査

## Square PS2 (SPU2)

### Final Fantasy X PS2 — ファイナルファンタジー X PS2
en: mid to near completion. PSF2 import and its own PSF2 writer; the 128-opcode driver is decoded and songs reach 37 tracks over 48 voices. Open: the PS2's two-unit reverb sends are unmodeled (an FFX oracle trace is the standing next step).
ja: ほぼ完成に近づいています。PSF2 の取り込みと専用書き出しに対応し、128 オペコードのドライバーを解析、48 ボイス上で最大 37 トラックを検証済み。残項目: PS2 の 2 ユニット・リバーブ送りは未対応（FFX 実機トレースが次のステップです）

## Nintendo DS (SDAT)

### Final Fantasy 3/4 DS — ファイナルファンタジー III/IV DS
en: mid to near completion. Samples transcode to PSX ADPCM and the exact-grid loop-rate solve landed. Open: no DS output writer (export refuses DS sources); targets the FF9 driver; needs the deep audit round.
ja: ほぼ完成に近づいています。サンプルは PSX ADPCM に変換され、正確なグリッドのループ周波数解決も反映済み。残項目: DS 用の出力ライターなし（書き出しは DS ソースを拒否します）、FF9 ドライバー対象、詳細監査

### Chrono Trigger DS — クロノ・トリガー DS
en: mid to near completion. Same state as FF3/4 DS: samples transcode, loops fixed. Open: no DS output writer; targets the FF9 driver; needs the deep audit round.
ja: ほぼ完成に近づいています。FF3/4 DS と同じ状態です。残項目: DS 用の出力ライターなし、FF9 ドライバー対象、詳細監査

## Impulse Tracker

### Impulse Tracker (.it)
en: near completion. Import and export both landed, verified against a 469-module corpus with write→read round trips; bank-ADSR envelopes with delay, Qxy rolls, the reverb gate, tremolo LFOs and the glide fallback are in. Open: a listening audit on complex modules.
ja: 完成に近づいています。取り込み・書き出しとも実装済みで、469 モジュールのコーパスと書き込み→読み込みの往復で検証。バンク ADSR エンベロープ（ディレイ付き）、Qxy ロール、リバーブゲート、トレモロ LFO、グライド代替に対応。残項目: 複雑なモジュールでの聴き比べ監査
