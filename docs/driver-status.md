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

Updated 2026-11-12: the Lufia (Neverland) family is new, the Zelda 64 entries carry the voice-length
gate fix of docs/181, and every entry below is a short summary; the measurement detail lives in `docs/`.

## Nintendo GameCube / Wii

### GameCube JAudio (Zelda Collector's Edition, Wind Waker demo, Twilight Princess)
en: playable through its OWN GameCube DSP output engine (2026-11-14): `GcDspRenderer` sounds the source's own ADPCM4 samples through a 64-voice software simulation, so the UI says playback "GC DSP" (declared "GC DSP") and the PS1 SPU is no longer the fallback. Open > Folder on an extracted GameCube tree (or File > a `.gcset`, ISO/GCM/RVZ disc image) and the set's own sequence documents are listed; per-track bank selection (a TP document picks bank 13 on some tracks and bank 11 on others) and the program timeline are carried, so each track sounds its own instrument. Collector's Edition shell: `zeldamain.bms` (4 tracks, 2,713 notes, 6 native samples; the sequenced song is the disc's dummy test BGM - its menu theme is streamed and not sequenced). Twilight Princess: 168 documents, song 0 has 1434 notes / 780 native samples (u16 drum wave ids and note-off lengths included). Named limits, printed by the engine: GC envelopes are unmeasured (hub ADSR lane/default), the AX reverb room table is unmeasured (plays dry), and GC SET EXPORT is a named refusal. Remaining open: tempo map/display loop markers, WW demo JAI v1 bank, and streamed BGM/stream playback.
ja: 独自のゲームキューブ DSP 出力エンジンで再生できます（2026-11-14）: `GcDspRenderer` は入力の ADPCM4 サンプルをそのまま 64 ボイスのソフトウェアシミュレーションで鳴らし、UI は再生 "GC DSP"（宣言 "GC DSP"）と表示します。PS1 SPU フォールバックは不要になりました。展開済み GC ツリー（または `.gcset`、ISO/GCM/RVZ ディスクイメージ）を開くとセット内の文書が一覧表示されます。トラックごとのバンク選択（TP の文書はトラックによってバンク 13 と 11 を選ぶ）とプログラムタイムラインを保持するため、各トラックが自分の楽器で鳴ります。コレクターズエディション: `zeldamain.bms`（4 トラック、2,733 ノート、6 ネイティブサンプル。この曲はディスクのダミーテスト BGM で、メニューテーマはストリームです）。トワイライトプリンセス: 168 文書（曲 0 で 1434 ノート / 673 ネイティブサンプル）。制限（エンジンが報告）: GC エンベロープは未測定（ハブ ADSR または既定値）、AX リバーブは未測定のためドライ、GC SET 書き出しは未実装の明示的拒否。残項目: テンポマップ/表示ループマーカー、WW デモの JAI v1 バンク、ストリーム再生。

## AKAO PlayStation

### Final Fantasy 7 — ファイナルファンタジー VII
en: near completion. Import, playback and export verified end to end, and exports load in the real FF7 player. Open: sequence-side reverb conversion and the deep audit round.
ja: 完成に近づいています。取り込み・再生・書き出しを検証済みで、書き出しは実 FF7 プレイヤーで読み込み確認済み。残項目: シーケンス側リバーブ変換、詳細監査

### Final Fantasy 8 — ファイナルファンタジー VIII
en: near completion. The retail corpus imports and plays with multisample instruments, and the MiniPSF writer round-trips. Open: the deep audit round.
ja: 完成に近づいています。市販曲の取り込み・再生（マルチサンプル対応）と MiniPSF 書き出しの往復検証済み。残項目: 詳細監査

### Final Fantasy 9 — ファイナルファンタジー IX
en: near completion. The 1,696-track retail corpus imports and plays, and the self-contained PSF writer round-trips. Open: the deep audit round.
ja: 完成に近づいています。1,696 曲の市販曲を取り込み・再生でき、単体 PSF 書き出しも往復検証済み。残項目: 詳細監査

## AKAO SNES

### Final Fantasy 4 SNES — ファイナルファンタジー IV SNES
en: near completion. Pitch, volume and decay laws are measured against the cartridge (+14-cent pitch correction landed) and ROM-route SFX keep MVOL at unity. Open: per-row pitch, the Fight 2 loop swallowing the ending, SFX pitch bends, and Red Wings / Kingdom Baron unverified.
ja: 完成に近づいています。ピッチ・音量・減衰の法則をカートリッジと照合（+14セント補正済み）し、ROM 効果音も MVOL unity を維持します。残項目: 行単位ピッチ、Fight 2 ループの終端問題、効果音のピッチベンド、Red Wings / Kingdom Baron 未検証

### Final Fantasy 5 / 6 SNES — ファイナルファンタジー V / VI SNES
en: near completion. FF5's vibrato depth ramp, slide laws, MVOL dry-path scaling and FF6's loop-tone blips, tuning and noise cycles are all fixed against the cartridge. Open: FF6 tracks 5/6 loop tones, Devil's Lab noise acceptance, the doubled-take loop seam, and follow-loop UI wiring.
ja: 完成に近づいています。FF5 のビブラート深さランプ・スライド則・MVOL ドライ経路則、FF6 のループ音ブリップ・チューニング・ノイズ周期を実機照合の上で修正済み。残項目: FF6 トラック 5/6 のループ音、Devil's Lab のノイズ判定、テイク 2 倍のループ継ぎ目、ループ追従 UI 配線

### Chrono Trigger SNES — クロノ・トリガー SNES
en: near completion. Whole-corpus cartridge A/B leaves only 3 small residuals, and the PWM instrument, loop markers and real SFX captures (Ozzie Laugh/Scream) play through the cartridge's SFX route. Open: Fall of Zeal's bends, 102's ending decode, SFX extraction, and follow-loop UI wiring.
ja: 完成に近づいています。全曲カートリッジ比較の残差は 3 件のみで、PWM 楽器・ループマーカー・実効果音（オズジーの笑い/悲鳴）もカートリッジの SFX 経路で再生します。残項目: Fall of Zeal のベンド、102 のエンディング解読、効果音抽出、ループ追従 UI 配線

### Radical Dreamers — ラジカルドリーマーズ
en: working. Imports, plays and writes its own BSGAME-dialect .spc, with the 446-check profile gate green. Open: a whole-corpus cartridge A/B (only 24 snapshot fixtures exist).
ja: 動作します。BSGAME 系 .spc の取り込み・再生・書き出しに対応し、446 チェックのプロファイル検証も緑です。残項目: 全曲規模のカートリッジ A/B（フィクスチャ 24 件のみ）

## Suzuki SNES

### Seiken Densetsu 2 SNES — 聖剣伝説2 SNES
en: near completion. The driver was disassembled and every law measured; the echo capture is fixed and the pitch law is exact (+0.7 cents median). Re-check older reports on the current build.
ja: ほぼ完成です。ドライバーを逆アセンブルして全法則を実測し、エコー取得を修正、ピッチ法則も正確（中央値 +0.7セント）。古い報告は現行ビルドで再確認してください

### Seiken Densetsu 3 SNES — 聖剣伝説3 SNES
en: near completion. Same accuracy rounds as SD2: laws measured, echo fixed, pitch exact. Open: the vibrato Hz law.
ja: ほぼ完成です。SD2 と同じ精度ラウンドで法則実測・エコー修正・ピッチ正確。残項目: ビブラートの Hz 法則

### Super Mario RPG — スーパーマリオRPG
en: near completion. Pitch slides are in and the SD2/SD3 accuracy fixes apply here too. Open: the vibrato Hz law and drums at SRCN $FF (a data limit in the songs).
ja: ほぼ完成です。ピッチスライド対応、SD2/SD3 の精度修正も適用済み。残項目: ビブラートの Hz 法則、SRCN $FF のドラム（曲データ側の制限）

## N-SPC

### Super Mario World SNES — スーパーマリオワールド SNES
en: beta. All 36 stock songs decode from the ROM alone; the loop region and 256-pass unroll are fixed. Open: rough sequences, pitch-law boundary words, SFX.
ja: ベータ版です。ROM だけから全 36 曲を解析し、ループ領域と 256 パス展開を修正済み。残項目: シーケンスの乱れ、ピッチ法則の境界語、効果音

### Super Mario All-Stars SNES — スーパーマリオコレクション SNES
en: beta. The same dialect and fixes as Super Mario World, targeting the SMW writer.
ja: ベータ版です。スーパーマリオワールドと同じ系統・修正で、書き出し先は SMW ライターです

### ActRaiser 1 and 2 — アクトレイザー 1・2
en: beta. The loop-region fix applies here too. Open: sequences and tuning still off; no cartridge capture harness for this family.
ja: ベータ版です。ループ領域の修正を適用済み。残項目: シーケンスとチューニングの乱れ、このファミリーの検証環境なし

## Neverland SNES

### Lufia & the Fortress of Doom SNES — エストポリス伝記 SNES
en: working. The Neverland SPC700 driver (`SFC` at ARAM $2800) is fully decoded across all 35 stock .spc snapshots — notes, playlist loops ($FB/$FC), the $FF echo/ADSR/noise sub-opcodes, percussion and ROM loading — and playlist transposition is audio-oracle verified (0x83 tokens, median +5.7 cents vs spcplay). Open: the driver's two known ADSR sub-opcode bugs are reproduced faithfully, and ROM LZ song blocks are not yet decoded.
ja: 動作します。ネバーランド SPC700 ドライバー（ARAM $2800 の SFC）を 35 曲すべてのスナップショットで解析済み — ノート・プレイリストループ（$FB/$FC）・$FF のエコー/ADSR/ノイズ副オペコード・パーカッション・ROM 読込 — で、プレイリスト移調も音声オラクル検証済み（0x83 トークン、spcplay 比中央値 +5.7セント）。残項目: ドライバー固有の ADSR 副オペコード 2 件のバグは忠実に再現、ROM LZ 曲ブロックは未解析

### Lufia II: Rise of the Sinistrals SNES — エストポリス伝記II SNES
en: working. The same driver family (`S2C` at ARAM $4400) decoded across all 63 stock snapshots, with sample-bank truncation, pitch bends, drum fallback, echo delays and SPC title fallback fixed; 113 Battle #2 solo pairs sit within 0.8–2.8 cents of the oracle. Open: the ROM LZ compression format for song blocks, and the Underground Market load-song variant.
ja: 動作します。同系ドライバー（ARAM $4400 の S2C）を 63 曲すべてで解析し、サンプルバンク切断・ピッチベンド・ドラム代替・エコーディレイ・SPC タイトル代替を修正済み。113 Battle #2 のソロ比較はオラクル比 0.8〜2.8セント。残項目: ROM LZ 圧縮の解析、Underground Market のロードルーチン変種

## Nintendo 64 (Audioseq / USF)

### Super Mario 64 — スーパーマリオ64
en: supported. ROM and miniUSF rips import and play through the byte-exact VADPCM decoder and the Audioseq MML engine, with a cleanroom engine-reverb on the wet bus. Open: drum attack character and release tails, the -12 dB volume defect, and a listening audit of the full set.
ja: 対応済み。ROM と miniUSF リップをバイト一致の VADPCM デコーダと Audioseq MML エンジンで再生し、クリーンルームのエンジンリバーブもウェットバスに接続。残項目: ドラムのアタック/リリース、-12 dB 音量欠陥、全曲の聴き比べ監査

### The Legend of Zelda: Ocarina of Time — ゼルダの伝説 時のオカリナ
en: supported. 108 song rows and 1,437 sound-effect rows import and play, with every bend, portamento and volumeScale carried into the model. The voice-length gate now divides by the playback rate, not the storage base, so tuned voices play their full length again (docs/181; e.g. FONT_SFX_1_023 back to its true 5.48 s). Open: SFX vibrato sites, the song-level loop pair, Kokiri Forest's missing sequence bytes, and passage-level loudness spread.
ja: 対応済み。曲 108 行と効果音 1,437 行を取り込み・再生し、ベンド・ポルタメント・volumeScale はすべてモデルに反映します。声長ゲートは保存ベースレートではなく再生レートで割るようになり（docs/181）、調律された声が再び最後まで鳴ります（例: FONT_SFX_1_023 が本来の 5.48 秒に復帰）。残項目: 効果音ビブラート、曲レベルのループ対、コキリの森の欠落シーケンス、パッセージ音量差

### The Legend of Zelda: Majora's Mask — ゼルダの伝説 ムジュラの仮面
en: supported, lightly measured. Shares Ocarina of Time's engine and import path with the MM MML deltas read from the decompilation, and the same voice-length gate fix landed (FONT_SFX_1_023 restored to its true 1.30 s, docs/181). Open: a full song census and pitch/level A/B against a cartridge or extracted set.
ja: 対応済み（実測は部分的）。時のオカリナと同じエンジン・取り込み経路で、MM の MML 差分は逆コンパイル資料から反映し、声長ゲート修正も適用済み（FONT_SFX_1_023 が本来の 1.30 秒に復帰、docs/181）。残項目: 全曲調査と実機との音程/音量 A/B

## NES 2A03

### Final Fantasy 1/2/3 FC/NES — ファイナルファンタジー 1/2/3 FC/NES
en: mid to near completion. Imports play with per-song measured legato. Open: volume issues and SFX extraction; no NES writer, so imports target the FF7 driver.
ja: ほぼ完成に近づいています。曲ごとに実測したレガートで再生します。残項目: 音量、効果音抽出。NES ライターはなく FF7 ドライバー対象

## Sony SEQ/VAB

### Final Fantasy 5 PSX — ファイナルファンタジー V PS1
en: working. The full retail corpus (56/56) imports and plays; targets the FF9 driver. Open: the deep audit round.
ja: 動作します。市販全曲（56/56）を取り込み・再生、FF9 ドライバー対象。残項目: 詳細監査

### Final Fantasy 1/2 (Origins) PS1 — ファイナルファンタジー 1/2 (Origins) PS1
en: working. The Origins corpus (36/36) imports and plays; targets the FF9 driver. Open: the deep audit round.
ja: 動作します。Origins 収録曲（36/36）を取り込み・再生、FF9 ドライバー対象。残項目: 詳細監査

## TOSE SNTp

### Final Fantasy 6 PSX — ファイナルファンタジー VI PS1
en: working. The retail corpus (85/85) imports and plays; targets the FF9 driver. Open: tempo handling is still a placeholder.
ja: 動作します。市販全曲（85/85）を取り込み・再生、FF9 ドライバー対象。残項目: テンポ処理は仮実装

### Chrono Trigger PSX — クロノ・トリガー PSX
en: working. The retail corpus (75/75) imports and plays; maps to the FF9 driver. Open: tempo handling is still a placeholder.
ja: 動作します。市販全曲（75/75）を取り込み・再生、FF9 にマッピング。残項目: テンポ処理は仮実装

## Square SMD/WDS

### Xenogears PSX — ゼノギアス PS1
en: working. Imports and plays; the 25-track SMD header survives whole through the FF9 target. Open: the deep audit round.
ja: 動作します。取り込み・再生対応、25 トラックの SMD ヘッダーは FF9 対象を経由して保持。残項目: 詳細監査

## Square PS2 (SPU2)

### Final Fantasy X PS2 — ファイナルファンタジー X PS2
en: mid to near completion. PSF2 import with its own writer; the 128-opcode driver reaches 37 tracks over 48 voices. Open: the PS2's two-unit reverb sends (an FFX oracle trace is the next step).
ja: ほぼ完成に近づいています。PSF2 の取り込みと専用書き出し、128 オペコードのドライバーは 48 ボイス上で 37 トラックまで検証済み。残項目: PS2 の 2 ユニット・リバーブ送り（FFX 実機トレースが次のステップ）

## Nintendo DS (SDAT)

### Final Fantasy 3/4 DS — ファイナルファンタジー III/IV DS
en: mid to near completion. Samples transcode to PSX ADPCM and the exact-grid loop-rate solve landed. Open: no DS output writer; targets the FF9 driver.
ja: ほぼ完成に近づいています。サンプルの PSX ADPCM 変換と正確なループ周波数解決を反映済み。残項目: DS 用書き出しなし、FF9 ドライバー対象

### Chrono Trigger DS — クロノ・トリガー DS
en: mid to near completion. Same state as FF3/4 DS: samples transcode, loops fixed. Open: no DS output writer; targets the FF9 driver.
ja: ほぼ完成に近づいています。FF3/4 DS と同じ状態。残項目: DS 用書き出しなし、FF9 ドライバー対象

## Impulse Tracker

### Impulse Tracker (.it)
en: near completion. Import and export verified against a 469-module corpus with write→read round trips, including bank-ADSR envelopes, Qxy rolls and glide. Open: a listening audit on complex modules.
ja: 完成に近づいています。469 モジュールのコーパスと書き込み→読み込み往復で検証済み（バンク ADSR エンベロープ、Qxy ロール、グライド含む）。残項目: 複雑なモジュールでの聴き比べ監査
