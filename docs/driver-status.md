# 8Cetra driver status

This file is the **editable source** for the **Driver Status** list (the "i" button in the Open dialog and
the Song List's Target Driver pane). Edit it and restart 8Cetra — no rebuild is needed. The packaged app
ships this same file beside `8Cetra.exe`; a development run reads it from this path.

To edit, `## Name` starts a group and `### Game — ゲーム名` starts an entry (the Japanese title is optional).
`en: ...` and `ja: ...` are the status lines; either may be omitted. Keep one of each per entry.

Updated 2026-12-19: condensed the status text and moved Mega Man X, X2 and X3 into their own Capcom V3 SNES group.
Updated 2026-12-20: Parasite Eve targets FF9 and Xenogears targets its own xgpsx playback driver (capability audit, docs/247).
Updated 2026-12-22: added Star Wars: Rogue Squadron (Factor 5 MusyX) under Nintendo 64.
Updated 2026-12-23: added The Legend of Zelda: A Link to the Past (N-SPC ROM + 116 multi-voice SFX) and fixed Super Metroid / ALttP / SMW N-SPC tempo laws.
Updated 2026-12-27: added the Sega Mega Drive / Sega CD / 32X family — Sonic 1/2/3 & Knuckles, Knuckles' Chaotix, Sonic CD ISO and Genesis VGM/VGZ — and the original-driver Streets of Rage 1–3 music/SFX catalogues with software/hardware LFO and PSG vibrato support. The 32X VU strip is 14 cells (6 FM + 4 PSG + 4 PWM).
Updated 2026-12-27: fixed Streets of Rage 3's 60 Hz driver cadence and 10 kHz DAC rate, Genesis PSG noise/volume, SMPS slurs/SFX pitch bends, and driver pitch/volume automation.
Updated 2026-12-28: fixed SNES SPC export after Arrange to Driver (FF4->FF6 and cross-driver arrangements, target ROM BRR transplant, supplied-base slot mapping, and per-slot tuning/ADSR tables).
Updated 2026-12-28: Sonic CD ISO now also includes the 78 non-blank FM sound effects from MDINIT.MMD, executed through the original SMPS FM Z80 driver with their individual FM sequence tracks.
Updated 2026-12-30: explicit VGM/VGZ imports now match the original-driver ROM/ISO music: Sonic DAC drum streams keep their real mixed sample rates at 44.1 kHz, fast SoR/SMPS pitch writes become pitch slides, and Sonic CD's streamed RF5C164 PCM is recorded from the chip's real playback state instead of truncating at a RAM snapshot.
Updated 2026-12-30: added SNESMOD SPC input (49/49 corpus) and fixed its pattern decoding, Qxy retriggers, noise, software/hardware envelopes, pitch/PMON, timer/tempo law, note cuts/delays/mute and Song List preview; added Sonic CD FM sequence tracks/SFX, Genesis renderer calibration, read-only Genesis export refusal, Add Effect Sample Offset/Sustaining, and SNES cross-driver / FF7→FF4 export-arrange parity.
Updated 2026-12-31: 8Cetra 0.8.26 release.

## Sega Mega Drive / Sega CD / 32X

### Sonic the Hedgehog / Sonic the Hedgehog 2 / Sonic 3 & Knuckles — ソニック・ザ・ヘッジホッグ / 2 / 3 & ナックルズ
en: working. `.md` ROMs execute their original 68k/Z80 SMPS drivers; music and SFX catalogues preview in the modal. True game DAC samples are imported from the ROM (Sonic 1 Kick/Snare/Timpani, Sonic 2's seven DAC samples, Sonic 3 banked DAC ids), not captured YM2612 writes. Songs capture their full loop with an explicit 4/4 meter; PSG noise uses the hardware SN76489 clock. Open: full listening audit of every song and effect.
ja: 動作します。`.md` ROM の元の 68k/Z80 SMPS ドライバーを実行し、曲と効果音のカタログをモーダルでプレビューします。実ゲームの DAC サンプル（Sonic 1 の Kick/Snare/Timpani、Sonic 2 の 7 つの DAC サンプル、Sonic 3 のバンク付き DAC ID）を ROM から取り込み、YM2612 の生書き込みは使いません。曲はループ全体を捕捉し 4/4 拍子を明示、PSG ノイズは実機 SN76489 のクロックを使用。残項目: 全曲・全効果音の聴き比べ監査。

### Streets of Rage / Streets of Rage 2 / Streets of Rage 3 — ベア・ナックル 怒りの鉄拳 / ストリート・オブ・レイジ 2 / ストリート・オブ・レイジ 3
en: working. `.md` ROMs execute their original MUCOM 68000, Mucom-MD 0.85 and Ancient Music Driver 1.00 code, including the Z80 DAC/PCM sides, to import their music and game SFX catalogues. Driver pitch bends become the hub Pitch Wheel lane, YM2612 total-level writes become Volume automation, software pitch LFOs become hub vibrato for FM and PSG, and the YM2612 hardware LFO is applied. DAC samples and full-song loops come from the ROM tables. Open: a listening audit of every song and effect.
ja: 動作します。`.md` ROM の元の MUCOM 68000、Mucom-MD 0.85、Ancient Music Driver 1.00（Z80 の DAC/PCM 側を含む）を実行し、曲と効果音のカタログを取り込みます。ドライバーのピッチベンドをハブの Pitch Wheel レーンへ、YM2612 のトータルレベル書き込みを Volume オートメーションへ変換し、ソフトウェアのピッチ LFO を FM と PSG のハブ・ビブラートにします。YM2612 のハードウェア LFO も適用し、DAC サンプルと全曲ループは ROM のテーブルから取得します。残項目: 全曲・全効果音の聴き比べ監査。

### Knuckles' Chaotix — カオティクス
en: working. `.32x` ROM executes its literal Z80 driver; the four 32X PWM voices play whole samples from the ROM table with their own notes, rates (11,000 Hz base), L/R volume and pan — no mixed drum-loop capture. Full-song loops, 4/4 meter and 14 VU cells.
ja: 動作します。`.32x` ROM のリテラル Z80 ドライバーを実行し、32X PWM の 4 ボイスが ROM テーブルのサンプル全体を、音符・レート（基準 11,000 Hz）・左右音量・パン付きで再生します（混合ドラムループのキャプチャはしません）。全曲ループ、4/4 拍子、14 VU セルに対応。

### Sonic CD — ソニック・ザ・ヘッジホッグCD
en: working. `.iso` root `SNCBNK*.BIN` banks: all 9 banks' music and 70/70 real PCM SFX rows run through the original 68k SMPS-PCM driver. `MDINIT.MMD` also supplies 78/78 non-blank FM SFX rows (90h–DFh), executed by the original SMPS FM Z80 driver with their FM sequence tracks. The ISO is detected before the PSX scanner; music, PCM SFX and FM SFX preview in the modal.
ja: 動作します。`.iso` の `SNCBNK*.BIN` バンクは 9 バンクすべての曲と 70/70 の実 PCM 効果音行を元の 68k SMPS-PCM ドライバーで実行します。さらに `MDINIT.MMD` から 78/78 の実 FM 効果音行（90h–DFh）を元の SMPS FM Z80 ドライバーで実行し、FM シーケンストラックも取り込みます。ISO は PSX スキャナより先に判定され、曲・PCM 効果音・FM 効果音をモーダルでプレビューできます。

### Genesis-family VGM/VGZ import — Genesis 系 VGM/VGZ 取り込み
en: working. Explicit VGM/VGZ opens import YM2612 FM/DAC, SN76489 PSG, RF5C164 and 32X PWM; game ROM paths never read VGM. DAC streams are rebuilt on the 44.1 kHz grid, fast pitch writes reach the slide lane, and RF5C164 samples are recorded from the streaming chip state, matching the original ROM/ISO drivers. Open: listening audit of every VGM and reusable-sample segmentation for VGM-only sources.
ja: 動作します。明示的に開いた VGM/VGZ から YM2612 FM/DAC、SN76489 PSG、RF5C164、32X PWM を取り込みます。ゲーム ROM の経路は VGM を読みません。DAC ストリームは 44.1 kHz グリッドで再構成し、高速なピッチ書き込みはスライドレーンへ渡し、RF5C164 サンプルはストリーミング中の実チップ状態から録音するため、元の ROM/ISO ドライバーの再生と一致します。残項目: 全 VGM の聴き比べ監査と、VGM のみの入力向けの再利用可能サンプル分割。

## Nintendo GameCube / Wii

### GameCube JAudio (Zelda Collector's Edition, Wind Waker, Twilight Princess)
en: working. GC DSP (AX) playback with JAS envelopes, a fitted room and per-track bank selection. Open: real AX room laws, streamed BGM, GC SET export (not supported).
ja: 動作します。GC DSP (AX) 再生と JAS エンベロープ、調整済みルーム、トラック別バンク選択に対応。残項目: 実機 AX ルーム法則、ストリーム BGM、GC SET 書き出し（未対応）。

### Super Mario Sunshine (early JAI)
en: working. ISO/GCM discs open; early JAI banks key on the C-DF wave id and AAF wave-bank id. Open: remaining envelope and stream edges.
ja: 動作します。ISO/GCM ディスクを開け、初期 JAI バンクは C-DF ウェーブ ID と AAF ウェーブバンク ID で参照。残項目: 残るエンベロープとストリームの境界。

### Wii JAudio2 (Mega Man 9, Wii Shop Channel)
en: working. Imports RSEQ + RBNK/RWAR/RWSD and bakes the bank for other engines. Mega Man 9/10's split _S1/_S2/_TR/_NO sequences open as one song via Open Group. Open: stereo RWAR waves, mod range/type/delay laws.
ja: 動作します。RSEQ + RBNK/RWAR/RWSD を取り込み、バンクを他のエンジン向けに焼き込みます。Mega Man 9/10 の分割シーケンスは Open Group で 1 曲に統合可能。残項目: ステレオ RWAR 波形、モジュレーションの範囲/種類/遅延。

### Luigi's Mansion (JAS)
en: working. JAS waves key on C-DF WaveID; note-on voices, 0x08 shift, 0x0C sign extension and the tempo map are fixed. Open: full-set listening audit.
ja: 動作します。JAS の波形を C-DF WaveID で参照し、ノートオン、0x08 シフト、0x0C 符号拡張、テンポマップを修正。残項目: 全曲の聴き比べ監査。

## AKAO PlayStation

### Final Fantasy 7 — ファイナルファンタジー VII
en: near completion. Import, playback and export verified end to end; exports load in the real FF7 player. Open: sequence-side reverb conversion, deep audit. Some instrument sources are unverified AI-prefilled leads; owner-confirmed rows are marked.
ja: 完成に近づいています。取り込み・再生・書き出しを検証済みで、書き出しは実 FF7 プレイヤーで読み込み確認済み。残項目: シーケンス側リバーブ変換、詳細監査。楽器の出典には未検証の AI 仮入力があり、所有者確認済みは user-confirmed と表示します。

### Parasite Eve — パラサイト・イヴ
en: working. AKAO VERSION_2 importer; all 38 documents import and render. Open: pan law differs from FF7, key-split region volume not applied, unknown-articulation program changes skipped and counted, no PE writer (imports target FF9).
ja: 動作します。AKAO VERSION_2 の取り込みに対応し、38 文書すべてを取り込み・再生可能。残項目: パン法則が FF7 と不一致、キースプリット領域の音量未適用、未知アーティキュレーションのスキップ（件数記録）、PE 書き出しなし（FF9 を対象）。

### Final Fantasy 8 — ファイナルファンタジー VIII
en: near completion. Retail corpus imports and plays with multisample instruments; the MiniPSF writer round-trips. Open: deep audit.
ja: 完成に近づいています。市販曲の取り込み・再生（マルチサンプル対応）と MiniPSF 書き出しの往復を検証済み。残項目: 詳細監査。

### Final Fantasy 9 — ファイナルファンタジー IX
en: near completion. All 1,696 retail tracks import and play; the self-contained PSF writer round-trips. Open: deep audit.
ja: 完成に近づいています。市販曲 1,696 トラックを取り込み・再生でき、単体 PSF 書き出しも往復検証済み。残項目: 詳細監査。

## AKAO SNES

### Final Fantasy 4 SNES — ファイナルファンタジー IV SNES
en: near completion. Pitch, volume and decay laws are measured against the cartridge; ROM-route SFX keep MVOL at unity. Open: per-row pitch, the Fight 2 loop swallowing the ending, SFX pitch bends, Red Wings / Kingdom Baron unverified. Some instrument sources are unverified AI-prefilled leads; owner-confirmed rows are marked.
ja: 完成に近づいています。ピッチ・音量・減衰の法則をカートリッジと照合し、ROM 効果音も MVOL unity を維持。残項目: 行単位ピッチ、Fight 2 ループの終端、効果音のピッチベンド、Red Wings / Kingdom Baron 未検証。出典には未検証の AI 仮入力があり、所有者確認済みは user-confirmed と表示します。

### Final Fantasy 5 / 6 SNES — ファイナルファンタジー V / VI SNES
en: near completion. FF5 vibrato ramp, slides and MVOL dry-path scaling, plus FF6 loop-tone blips, tuning and noise cycles are fixed against the cartridge. Open: FF6 tracks 5/6 loop tones, Devil's Lab noise, the doubled-take loop seam, follow-loop UI. Some instrument sources are unverified AI-prefilled leads; owner-confirmed rows are marked.
ja: 完成に近づいています。FF5 のビブラート深さランプ・スライド則・MVOL ドライ経路、FF6 のループ音ブリップ・チューニング・ノイズ周期を実機照合で修正済み。残項目: FF6 トラック 5/6 のループ音、Devil's Lab のノイズ、テイク 2 倍のループ継ぎ目、ループ追従 UI。出典には未検証の AI 仮入力があり、所有者確認済みは user-confirmed と表示します。

### Chrono Trigger SNES — クロノ・トリガー SNES
en: near completion. Whole-corpus cartridge A/B leaves 3 small residuals; PWM instrument, loop markers and captured SFX play through the cartridge's SFX route. Open: Fall of Zeal bends, 102's ending decode, SFX extraction, follow-loop UI. Some instrument sources are unverified AI-prefilled leads; owner-confirmed rows are marked.
ja: 完成に近づいています。全曲カートリッジ比較の残差は 3 件のみで、PWM 楽器・ループマーカー・実効果音もカートリッジの SFX 経路で再生。残項目: Fall of Zeal のベンド、102 のエンディング解読、効果音抽出、ループ追従 UI。出典には未検証の AI 仮入力があり、所有者確認済みは user-confirmed と表示します。

### Radical Dreamers — ラジカルドリーマーズ
en: working. Imports, plays and writes BSGAME-dialect .spc; the 446-check profile gate is green. Open: whole-corpus cartridge A/B (only 24 snapshot fixtures).
ja: 動作します。BSGAME 系 .spc の取り込み・再生・書き出しに対応し、446 チェックのプロファイル検証も合格。残項目: 全曲規模のカートリッジ A/B（フィクスチャ 24 件のみ）。

## Suzuki SNES

### Seiken Densetsu 2 SNES — 聖剣伝説2 SNES
en: near completion. Driver disassembled and laws measured; echo and pitch fixed (median +0.7 cents). Re-check older reports on the current build.
ja: ほぼ完成です。ドライバーを逆アセンブルして法則を実測し、エコーとピッチを修正（中央値 +0.7 セント）。古い報告は現行ビルドで再確認してください。

### Seiken Densetsu 3 SNES — 聖剣伝説3 SNES
en: near completion. Same accuracy rounds as SD2. Open: the vibrato Hz law.
ja: ほぼ完成です。SD2 と同じ精度向上を適用。残項目: ビブラートの Hz 法則。

### Super Mario RPG — スーパーマリオRPG
en: near completion. Pitch slides and the SD2/SD3 accuracy fixes apply. Open: the vibrato Hz law, drums at SRCN $FF (a song-data limit).
ja: ほぼ完成です。ピッチスライドと SD2/SD3 の精度修正を適用済み。残項目: ビブラートの Hz 法則、SRCN $FF のドラム（曲データ側の制限）。

## N-SPC

### The Legend of Zelda: A Link to the Past — ゼルダの伝説 神々のトライフォース
en: working. Raw USA ROM opens 33 unique songs across Banks 1–3 and 116 primary multi-voice SFX chains (up to 5 simultaneous voices) with S-DSP playback, .spc export roundtrip and hardware $38 (136.72 BPM) SFX preview tempo. Open: full listening audit.
ja: 動作します。米国版 ROM からバンク 1〜3 の 33 曲と 116 件のマルチボイス効果音チェーン（最大 5 音同時）を開き、S-DSP 再生・.spc 書き出し往復・実機 $38（136.72 BPM）の効果音プレビューテンポに対応。残項目: 全曲の聴き比べ監査。

### Super Mario World SNES — スーパーマリオワールド SNES
en: beta. All 36 stock songs decode from the ROM alone; loop region, 256-pass unroll and Song List SFX preview tempo ($38 / 136.72 BPM) fixed. Open: rough sequences, pitch-law boundary words, SFX.
ja: ベータ版です。ROM だけから全 36 曲を解析し、ループ領域・256 パス展開・ソングリスト効果音プレビューテンポ（$38 / 136.72 BPM）を修正済み。残項目: シーケンスの乱れ、ピッチ法則の境界語、効果音。

### Super Mario All-Stars SNES — スーパーマリオコレクション SNES
en: beta. Same dialect and fixes as Super Mario World, targeting the SMW writer.
ja: ベータ版です。スーパーマリオワールドと同じ系統・修正で、書き出し先は SMW ライターです。

### Super Metroid SNES — スーパーメトロイド SNES
en: working. Existing N-SPC reader with an R&D1 profile: vcmd table 31 entries apart, own note/volume tables, $F4 per-track subtranspose, tracker found from the song number. All 36 snapshots decode and bridge to S-DSP; tick-0 $E7 tempos are preserved (the $20 boot default is now a fallback only). Open: no .spc writer (exports use the fallback target), listening audit.
ja: 動作します。既存 N-SPC リーダーの RD1 プロファイルで読みます（vcmd テーブル間隔 31、独自のノート/音量テーブル、$F4 トラック内トランスポーズ、曲番号からトラッカーを特定）。36 本すべてがデコードされ S-DSP へブリッジされ、tick 0 の $E7 テンポを保持します（$20 初期値は未指定時のフォールバック）。残項目: .spc 書き出しなし（フォールバック対象を使用）、聴き比べ監査。

### ActRaiser 1 and 2 — アクトレイザー 1・2
en: beta. Loop-region fix applies. Open: sequences and tuning still off; no cartridge capture harness for this family.
ja: ベータ版です。ループ領域の修正を適用済み。残項目: シーケンスとチューニングの乱れ、このファミリーの検証環境なし。

### Super Castlevania IV / TMNT IV (Konami N-SPC) — 悪魔城ドラキュラ / タートルズ (Konami N-SPC)
en: working. Existing N-SPC reader with the Konami profile (`konaminspc`): Konami LZSS decompression, SCIV (35 ROM songs, 36 snapshots, 109 resident SFX at `$116B`) and TMNT IV (29 unique ROM songs, 42 snapshots, 48 resident SFX at `$1100`). Open: no .spc writer (playback-only pending target), listening audit.
ja: 動作します。既存 N-SPC リーダーのコナミプロファイル（`konaminspc`）で読みます（Konami LZSS 展開、悪魔城ドラキュラ 35 曲 / 36 スナップショット / `$116B` の常駐効果音 109 件、タートルズ IV 29 曲 / 42 スナップショット / `$1100` の常駐効果音 48 件）。残項目: .spc 書き出しなし（再生専用の保留対象）、聴き比べ監査。

## Konami SNES

### Contra III: The Alien Wars / Castlevania: Dracula X — 魂斗羅スピリッツ / 悪魔城ドラキュラXX
en: working. Konami proprietary SPC700 driver V1–V6 (`konamisnes`): Contra III (V1: 15 snapshots, USA LoROM cartridge with 20 song scripts, 93 resident SFX at `$03E6`) and Dracula X (V6: 20 snapshots, `(5,5,2)` vcmd widths, 77 resident SFX at `$0CF2`). Uses version-specific volume/pan/tempo tables and S-DSP echo. Open: no .spc writer (playback-only pending target), Dracula X ROM route, listening audit.
ja: 動作します。コナミ独自 SPC700 ドライバー V1〜V6（`konamisnes`）に対応します（魂斗羅スピリッツ V1: 15 スナップショット、USA LoROM の 20 曲スクリプト、`$03E6` の常駐効果音 93 件、悪魔城ドラキュラXX V6: 20 スナップショット、`(5,5,2)` コマンド幅、`$0CF2` の常駐効果音 77 件）。バージョン別の音量/パン/テンポ表と S-DSP エコーを使用。残項目: .spc 書き出しなし（再生専用の保留対象）、悪魔城ドラキュラXX の ROM 経路、聴き比べ監査。

## SNESMOD

### Impulse Tracker modules converted to S-DSP SPCs — Impulse Tracker モジュールの SPC700 変換
en: working. SNESMOD (`snesmod`) reads the extended SMCONV v0.1.6 lineage (module at ARAM `$1AC1`; upstream `$1A00`): 49/49 corpus SPCs probe, decode and build source-BRR banks. The decoder implements the packed pattern grammar, measured timer law (numerator `$4E00`/`$5000`, PPQN 24), software GAIN/envelope chain, M/Z hardware ADSR, header and command echo, and the S48 wavetable. S48 sample 0 uses the shared Chrono Trigger PwmPulse row (31 duty frames, 33/64..63/64, 3.048 Hz LFO, 60.0988 Hz update); non-PWM songs use the native S-DSP engine through the hub projection, PWM songs the bridged Player. Open: no .spc writer (playback-only pending target), ZMODE filter/noise/pitchmod rendering, mid-note hub pitch slides, listening audit.
ja: 動作します。SNESMOD（`snesmod`）は拡張 SMCONV v0.1.6 系の SPC を読みます（モジュールは ARAM `$1AC1`、上流は `$1A00`）。コーパス 49/49 本すべてで検出・デコード・ソース BRR バンク構築が成功します。パック済みパターン文法、実測タイマー則（分子 `$4E00`/`$5000`、PPQN 24）、ソフトウェア GAIN/エンベロープ連鎖、M/Z のハードウェア ADSR、ヘッダーおよびコマンドのエコー、S48 ウェーブテーブルを実装しました。S48 のサンプル 0 はクロノ・トリガーと共通の PwmPulse 行（31 デューティフレーム、33/64〜63/64、3.048 Hz LFO、60.0988 Hz 更新）を使い、非 PWM 曲はハブ投影経由のネイティブ S-DSP エンジン、PWM 曲はブリッジ Player で再生します。残項目: .spc 書き出しなし（再生専用の保留対象）、ZMODE フィルター/ノイズ/ピッチモジュレーションの描画、音符途中のハブ・ピッチスライド、聴き比べ監査。

## Neverland SNES

### Lufia & the Fortress of Doom SNES — エストポリス伝記 SNES
en: working. Neverland SPC700 driver (SFC, ARAM $2800) decoded across all 35 stock snapshots: notes, playlist loops ($FB/$FC), $FF echo/ADSR/noise sub-opcodes, percussion and ROM loading. Playlist transposition verified against spcplay (0x83 tokens, median +5.7 cents). Open: two known driver ADSR bugs reproduced faithfully; ROM LZ song blocks not decoded.
ja: 動作します。Neverland SPC700 ドライバー（ARAM $2800 の SFC）を 35 本すべてで解析済み（ノート、プレイリストループ $FB/$FC、$FF のエコー/ADSR/ノイズ副オペコード、パーカッション、ROM 読込）。プレイリスト移調は spcplay と照合（0x83 トークン、中央値 +5.7 セント）。残項目: 既知の ADSR 副オペコード 2 件のバグは忠実に再現、ROM LZ 曲ブロックは未解析。

### Lufia II: Rise of the Sinistrals SNES — エストポリス伝記II SNES
en: working. Same Neverland family (S2C, ARAM $4400) decoded across all 63 stock snapshots; sample-bank truncation, pitch bends, drum fallback, echo delays and SPC title fallback fixed. 113 Battle #2 solo pairs are within 0.8–2.8 cents of the oracle. Open: ROM LZ song-block compression, Underground Market load-song variant.
ja: 動作します。同系 Neverland ドライバー（ARAM $4400 の S2C）を 63 本すべてで解析。サンプルバンク切断・ピッチベンド・ドラム代替・エコーディレイ・SPC タイトル代替を修正し、113 組の Battle #2 ソロ比較はオラクル比 0.8〜2.8 セント。残項目: ROM LZ 圧縮の解析、Underground Market のロード曲変種。

## Capcom V3 SNES

### Mega Man X SNES — ロックマンX SNES
en: working. Capcom V3 SPC700 driver at its own addresses: 35/35 snapshots and all 33 ROM song blocks decode; the resident SFX bank is playable. LFO/Portamento/Pitch tabs cover the V3 commands; the family targets the shared capcomv3 output. Open: $1B echo preset layout, SFX event names, two filtered table entries.
ja: 動作します。カプコン V3 SPC700 ドライバーを固有のアドレスで解析し、35/35 スナップショットと ROM の 33 曲ブロックすべてをデコード、常駐 SFX バンクも再生可能。LFO/ポルタメント/ピッチのタブが V3 コマンドを表示し、ファミリーは共通の capcomv3 出力を対象とします。残項目: $1B エコープリセットのレコード配置、SFX イベント名、除外された 2 エントリー。

### Mega Man X2 SNES — ロックマンX2 SNES
en: working. Same Capcom V3 engine; 32/32 snapshots decode with no unknown events. Playback follows the running driver: measured pitch law, channel 4's slur glide, the snapshot's echo state (EDL $02 / EFB $3C), GAIN-mode one-shot SFX and the 96-sound resident SFX bank. Open: $1B echo preset table, repeat-until runtime semantics, retail sound test (not reachable from the rip).
ja: 動作します。同じカプコン V3 エンジンで、32/32 スナップショットを未知イベントなしで解析。再生は実行中ドライバーの実測ピッチ法則、チャンネル 4 のスラーグライド、スナップショット自身のエコー状態（EDL $02 / EFB $3C）、GAIN モードのワンショット SFX、常駐 96 音 SFX バンクを使用。残項目: $1B エコープリセット表、リピート実行時意味論、製品版のサウンドテスト（リップからは到達不可）。

### Mega Man X3 SNES — ロックマンX3 SNES
en: working. Opens through the same Capcom V3 reader, tabs and capcomv3 output: the SPC set (31 snapshots) and ROM open, with a 45-row instrument bank (Introduction: 8 tracks / 278 notes). Open: full cartridge audit and X3-specific laws not yet measured.
ja: 動作します。同じ Capcom V3 リーダー・タブ・capcomv3 出力で開け、SPC セット（31 本）と ROM をデコードします（楽器バンク 45 行、Introduction は 8 トラック / 278 ノート）。残項目: カートリッジとの全曲監査と X3 固有の法則は未実測。

## Nintendo 64 (Audioseq / USF / MusyX)

### Super Mario 64 — スーパーマリオ64
en: supported. ROM and miniUSF rips import and play via the byte-exact VADPCM decoder and Audioseq MML engine, with a cleanroom reverb on the wet bus. Open: drum attack/release tails, the -12 dB volume defect, full-set listening audit.
ja: 対応済み。ROM と miniUSF リップをバイト一致の VADPCM デコーダと Audioseq MML エンジンで再生し、クリーンルームのリバーブをウェットバスに接続。残項目: ドラムのアタック/リリース、-12 dB 音量欠陥、全曲の聴き比べ監査。

### The Legend of Zelda: Ocarina of Time — ゼルダの伝説 時のオカリナ
en: supported. 108 songs and 1,437 SFX rows import and play with bends, portamento and volumeScale. A voice-length fix restores tuned voices' full length. Open: SFX vibrato, the song-level loop pair, Kokiri Forest's missing bytes, passage loudness spread.
ja: 対応済み。曲 108 行と効果音 1,437 行をベンド・ポルタメント・volumeScale 付きで取り込み・再生。声長修正で調律された声が本来の長さで鳴ります。残項目: 効果音ビブラート、曲レベルのループ対、コキリの森の欠落バイト、パッセージ音量差。

### The Legend of Zelda: Majora's Mask — ゼルダの伝説 ムジュラの仮面
en: supported, lightly measured. Same engine and import path as Ocarina of Time, with MM's MML deltas from the decompilation and the same voice-length fix. Open: full song census, pitch/level A/B against the cartridge or extracted set.
ja: 対応済み（実測は部分的）。時のオカリナと同じエンジン・経路で、MM の MML 差分と声長修正を反映。残項目: 全曲調査、実機/抽出セットとの音程・音量 A/B。

### Conker's Bad Fur Day — Conker's Bad Fur Day
en: supported. Cartridge opens directly: 149 sequences and 2,786 bank sounds import (0 parse errors). Streamed MP3 voices named by CC27/CC26 decode as named tracks/samples and survive IT/MIDI/SF2 export. Open: UI FX pages, the full 453-stream MP3 catalogue, boss-phase loops, SFX catalogue edges.
ja: 対応済み。カートリッジを直接開け、149 シーケンスと 2,786 バンク音を取り込み（解析エラー 0）。CC27/CC26 指定のストリーム MP3 は名前付きトラック/サンプルになり IT/MIDI/SF2 書き出しにも残ります。残項目: UI のエフェクトページ、MP3 453 件のカタログ、ボスフェーズのループ、効果音カタログの残る境界。

### GoldenEye 007 — ゴールデンアイ 007
en: supported. 63 songs and 261 SFX rows import via the two B1 banks and compact-sequence player (division 384); timing and note-off laws match the decomp. Playback uses 24 voices, the game's AL_FX_CUSTOM room, equal-power CC91 and per-voice pan. Open: quiet aux-bus return (~28 dB under dry), one-shot sample endings, full listening audit.
ja: 対応済み。63 曲と効果音 261 行を 2 つの B1 バンクとコンパクトシーケンスプレイヤー（division 384）で取り込み、タイミングとノートオフの法則を逆コンパイルと照合済み。再生は 24 ボイス、AL_FX_CUSTOM ルーム、等パワー CC91、ボイスごとのパンを使用。残項目: 補助バスのリターン音量（ドライより約 28 dB 小さい）、ワンショットサンプルの終端、全曲聴き比べ。

### Banjo-Kazooie — バンジョーとカズーイの大冒険
en: supported. Imports 173 compact sequences and both B1 banks from the ROM asset table (5,575 entries). Oracle A/B reaches 0.973 envelope correlation on Bubblegloop Swamp. Open: Banjo-Tooie, per-song level calibration, full listening audit.
ja: 対応済み。ROM のアセットテーブル（5,575 件）から 173 曲と 2 つの B1 バンクを取り込みます。Bubblegloop Swamp でオラクルとのエンベロープ相関 0.973。残項目: Banjo-Tooie、曲ごとの音量校正、全曲聴き比べ。

### Donkey Kong 64 — ドンキーコング64
en: supported. Opens via Master Pointer Table -> Table 0: 174 GZIP compact sequences (165,562 notes) and two LZB-compressed B1 banks import; oracle A/B verified. Open: runtime channel-mute layers, full 174-song listening audit.
ja: 対応済み。Master Pointer Table -> Table 0 から 174 曲の GZIP コンパクトシーケンス（165,562 ノート）と LZB 圧縮の B1 バンク 2 つを取り込みます。オラクル A/B でも検証済み。残項目: 実行時のチャンネルミュート層、全 174 曲の聴き比べ監査。

### Star Wars: Rogue Squadron (Factor 5 MusyX) — スター・ウォーズ 出撃! ローグ中隊
en: supported (not perfect yet; will be improved further later). Raw N64 cartridge imports 95 songs, 128 SFX and 165 samples through the SoundMacro VM and Factor 5 REE reverb, targeting the N64 output driver. Open: full listening audit, remaining envelope/sample balance edges, pitch-bend and controller-record lanes, native _SNG writer.
ja: 対応済み（まだ完全ではなく、今後さらに改善予定です）。N64 カートリッジから 95 曲・効果音 128 件・165 サンプルを SoundMacro VM と Factor 5 REE リバーブ付きで取り込み、N64 出力ドライバーを対象とします。残項目: 全曲の聴き比べ監査、残るエンベロープ/サンプルのバランス調整、ピッチベンドとコントローラーレコードのレーン、ネイティブ _SNG 書き出し。

## NES 2A03

### Final Fantasy 1/2/3 FC/NES — ファイナルファンタジー 1/2/3 FC/NES
en: mid to near completion. Imports play with per-song measured legato. Open: volume issues and SFX extraction; no NES writer (imports target the FF7 driver).
ja: ほぼ完成に近づいています。曲ごとに実測したレガートで再生します。残項目: 音量、効果音抽出。NES ライターはなく FF7 ドライバー対象。

## Sony SEQ/VAB

### Final Fantasy 5 PSX — ファイナルファンタジー V PS1
en: working. Full retail corpus (56/56) imports and plays; targets the FF9 driver. Open: deep audit.
ja: 動作します。市販全曲（56/56）を取り込み・再生、FF9 ドライバー対象。残項目: 詳細監査。

### Final Fantasy 1/2 (Origins) PS1 — ファイナルファンタジー 1/2 (Origins) PS1
en: working. Origins corpus (36/36) imports and plays; targets the FF9 driver. Open: deep audit.
ja: 動作します。Origins 収録曲（36/36）を取り込み・再生、FF9 ドライバー対象。残項目: 詳細監査。

## TOSE SNTp

### Final Fantasy 6 PSX — ファイナルファンタジー VI PS1
en: working. Retail corpus (85/85) imports and plays; targets the FF9 driver. Open: tempo handling is a placeholder.
ja: 動作します。市販全曲（85/85）を取り込み・再生、FF9 ドライバー対象。残項目: テンポ処理は仮実装。

### Chrono Trigger PSX — クロノ・トリガー PSX
en: working. Retail corpus (75/75) imports and plays; maps to the FF9 driver. Open: tempo handling is a placeholder.
ja: 動作します。市販全曲（75/75）を取り込み・再生、FF9 にマッピング。残項目: テンポ処理は仮実装。

## Square SMD/WDS

### Xenogears PSX — ゼノギアス PS1
en: working. Imports and plays through its own xgpsx output driver (OneToOne allocation, playback-only; no native XG PSF writer yet). The 25-track SMD header is preserved and the session's target is xgpsx, not FF9. Open: deep audit.
ja: 動作します。専用の xgpsx 出力ドライバー（OneToOne 割り当て・再生専用、ネイティブの XG PSF 書き出しは未対応）で取り込み・再生します。25 トラックの SMD ヘッダーは保持され、対象は FF9 ではなく xgpsx です。残項目: 詳細監査。

### Final Fantasy Tactics PSX — ファイナルファンタジー タクティクス PS1
en: working. Same SMD grammar as Xenogears with the dwds bank variant (byte-offset ptBody/ptLoop, six-byte envelopes). Verified on two songs (Character Making 21 tracks / 578 notes; Decisive Battle 17 tracks / 2,931 notes); the Xenogears corpus is unchanged. Open: no FFT writer (imports target the FF9 driver).
ja: 動作します。シーケンスはゼノギアスの SMD 文法と同じで、サンプルバンクは dwds 変種（バイトオフセットの ptBody/ptLoop、6 バイトエンベロープ）です。2 曲で検証済み（Character Making 21 トラック / 578 ノート、Decisive Battle 17 トラック / 2,931 ノート）。残項目: FFT 書き出しなし（FF9 ドライバー対象）。

## Square PS2 (SPU2)

### Final Fantasy X PS2 — ファイナルファンタジー X PS2
en: mid to near completion. PSF2 import with its own writer; 128-opcode driver reaches 37 tracks over 48 voices. Open: PS2's two-unit reverb sends (FFX oracle trace is next).
ja: ほぼ完成に近づいています。PSF2 の取り込みと専用書き出しに対応し、128 オペコードのドライバーは 48 ボイス上で 37 トラックまで検証済み。残項目: PS2 の 2 ユニット・リバーブ送り（FFX 実機トレースが次のステップ）。

## Nintendo DS (SDAT)

### Final Fantasy 3/4 DS — ファイナルファンタジー III/IV DS
en: mid to near completion. Samples transcode to PSX ADPCM and exact-grid loop-rate solve landed. Open: no DS writer; targets the FF9 driver.
ja: ほぼ完成に近づいています。サンプルの PSX ADPCM 変換と正確なループ周波数解決を反映済み。残項目: DS 用書き出しなし、FF9 ドライバー対象。

### Chrono Trigger DS — クロノ・トリガー DS
en: mid to near completion. Same state as FF3/4 DS: samples transcode, loops fixed. Open: no DS writer; targets the FF9 driver.
ja: ほぼ完成に近づいています。FF3/4 DS と同じ状態。残項目: DS 用書き出しなし、FF9 ドライバー対象。

## Impulse Tracker

### Impulse Tracker (.it)
en: near completion. Import and export verified against a 469-module corpus with write→read round trips, covering instrument envelopes, Qxy rolls and glide. Open: listening audit on complex modules.
ja: 完成に近づいています。469 モジュールのコーパスで書き込み→読み込みの往復を検証済み（音色エンベロープ、Qxy ロール、グライドを含む）。残項目: 複雑なモジュールでの聴き比べ監査。
