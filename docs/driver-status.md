# 8Cetra driver status

This file is the **editable source of truth** for the list the app shows in the **Driver Status**
modal (the "i" button in the Open dialog and in the Song List modal's Target Driver pane). Edit it and
restart 8Cetra — no rebuild is needed. The packaged app ships this same file beside `8Cetra.exe`; a
development run reads it from this path.

How to edit:

* `## Name` starts a group (the music-system family).
* `### Game — ゲーム名` starts one entry. The game title may be written once (English only) or with
  ` — ` between the English and Japanese forms.
* `en: ...` is the English status sentence and `ja: ...` the Japanese one. Either may be omitted; the
  other language is then used for both.
* Keep one `en:`/`ja:` line per entry. Long sentences wrap fine in the app.

Updated 2026-12-13 (0.8.19): the Capcom V3 SNES family now reads Mega Man X, X2 and X3 through one
shared reader and targets one `capcomv3` output, with LFO/Portamento/Pitch tabs; Parasite Eve
(AKAO VERSION_2), Final Fantasy Tactics (SMD/WDS) and Super Metroid (R&D1 N-SPC) join the list; and a
Mega Man 9/10 channel group opens as one consolidated song.

## Nintendo GameCube / Wii

### GameCube JAudio (Zelda Collector's Edition, Wind Waker, Twilight Princess)
en: working. Imports and plays through its own GC DSP (AX) engine — a 320-voice pool, JAS envelopes and a fitted AX room stand-in — with per-track bank selection and the program timeline carried. Open: real AX room laws, streamed BGM, and GC SET export (a named refusal).
ja: 動作します。独自の GC DSP (AX) エンジン（320 ボイスプール、JAS エンベロープ、調整済み AX ルーム代替）で再生し、トラックごとのバンク選択とプログラムタイムラインを保持します。残項目: 実機 AX ルーム法則、ストリーム BGM、GC SET 書き出し（明示的な拒否）。

### Super Mario Sunshine (early JAI)
en: working. ISO/GCM discs open, and the early JAI sample banks are keyed by the C-DF wave id and the AAF wave-bank id — the list-position lookup that loaded wrong waves is fixed. Open: the remaining envelope and stream edges.
ja: 動作します。ISO/GCM ディスクを開け、初期 JAI のサンプルバンクは C-DF ウェーブ ID と AAF ウェーブバンク ID で引きます（リスト位置で誤った波形を読む不具合は修正済み）。残項目: 残るエンベロープとストリームの境界。

### Wii JAudio2 (Mega Man 9, Wii Shop Channel)
en: working. RSEQ + RBNK/RWAR/RWSD import, and the source bank bakes into the portable AkaoBank so a converted Wii song plays on the other engines. Mega Man 9/10's split music — one song written as `_S1`/`_S2`/`_TR`/`_NO` sequences to imitate the NES's channel limits — now opens as ONE consolidated song through **Open Group** (Stage Select: 662 notes over 8 tracks, samples unioned by id), and a member whose ticks-per-quarter disagrees refuses the group by name. Open: stereo RWAR waves are refused, and the mod range/type/delay commands are unmeasured.
ja: 動作します。RSEQ + RBNK/RWAR/RWSD を取り込み、元のバンクを移植可能な AkaoBank に焼き込むため、変換した Wii 曲を他のエンジンでも再生できます。Mega Man 9/10 のように NES のチャンネル制限を模して `_S1`/`_S2`/`_TR`/`_NO` に分かれた曲は、**Open Group** で1曲に統合して開けるようになりました（Stage Select: 8トラックに662ノート、サンプルは ID で統合）。ticks-per-quarter が一致しないメンバーは理由付きでグループを拒否します。残項目: ステレオ RWAR 波形は拒否、モジュレーションの範囲/種類/遅延は未測定。

### Luigi's Mansion (JAS)
en: working. The JAS wave lookup now keys on the C-DF WaveID (every WSYS entry differs from list position), and the early-walker fixes restore note-on voices, the 0x08 shift / 0x0C sign-extension and the tempo map. Open: a full-set listening audit.
ja: 動作します。JAS の波形参照は C-DF WaveID で引くようになり（WSYS の全エントリがリスト位置と不一致）、初期ウォーカーの修正でノートオン時のボイス、0x08 シフト / 0x0C 符号拡張、テンポマップを復元しました。残項目: 全曲の聴き比べ監査。

## AKAO PlayStation

### Final Fantasy 7 — ファイナルファンタジー VII
en: near completion. Import, playback and export verified end to end, and exports load in the real FF7 player. Open: sequence-side reverb conversion and the deep audit round. Source prefill: some instrument source attributions were AI-prefilled from the VGM Sound Sources workbook and are not verified - treat them as leads; owner-confirmed rows are marked user-confirmed.
ja: 完成に近づいています。取り込み・再生・書き出しを検証済みで、書き出しは実 FF7 プレイヤーで読み込み確認済み。残項目: シーケンス側リバーブ変換、詳細監査 出典の一部は VGM Sound Sources から AI で仮入力した未検証の情報で、誤りを含みます。手がかりとして扱い、所有者が確認した行は user-confirmed と表示します。

### Parasite Eve — パラサイト・イヴ
en: working (docs/235). The AKAO VERSION_2 input driver is new in this release: the rip set's 38 documents could not be opened at all before it (VERSION_2 keeps its track-pointer table at `0x20` and has the `0xFC` sub-opcode escape that VERSION_1_0 lacks). The importer reads the `0x20`-byte sequence header, the `0xFC` sub-opcode map (tempo, reverb depth, drum on/off, jumps, loops, time signature, measure, volume fade), key-split instruments as appended bank rows, and the six-byte drum records whose sixth byte is the record's reverb send; all 38 documents import and render through the real Player. Open: the FF7 pan law is not Parasite Eve's (measured L/R 0.0932 at pan 119 where FF7 gives 0.127), a key-split region's own volume byte is not applied, unknown-articulation program changes are skipped and counted, and there is no `pe` writer (imports target FF7).
ja: 動作します (docs/235)。AKAO VERSION_2 入力ドライバーは本リリースで新規追加です（以前はリップセットの38文書を一切開けませんでした。VERSION_2 はトラックポインタ表が `0x20` にあり、VERSION_1_0 に無い `0xFC` 副オペコードを持ちます）。`0x20` バイトのシーケンスヘッダー、`0xFC` 副オペコード（テンポ、リバーブ深さ、ドラムのオン/オフ、ジャンプ、ループ、拍子、小節、音量フェード）、追加バンク行としてのキースプリット楽器、6バイトのドラムレコード（6バイト目がレコードのリバーブ送り）を読み、38文書すべてを取り込み・再生します。残項目: FF7 のパン法則はパラサイト・イヴのものではない（パン119で実測 L/R 0.0932、FF7 は 0.127）、キースプリット領域自身の音量バイト未適用、存在しないアーティキュレーションを指すプログラムチェンジは件数付きでスキップ、`pe` 書き出しは無く取り込み先は FF7。

### Final Fantasy 8 — ファイナルファンタジー VIII
en: near completion. The retail corpus imports and plays with multisample instruments, and the MiniPSF writer round-trips. Open: the deep audit round.
ja: 完成に近づいています。市販曲の取り込み・再生（マルチサンプル対応）と MiniPSF 書き出しの往復検証済み。残項目: 詳細監査

### Final Fantasy 9 — ファイナルファンタジー IX
en: near completion. The 1,696-track retail corpus imports and plays, and the self-contained PSF writer round-trips. Open: the deep audit round.
ja: 完成に近づいています。1,696 曲の市販曲を取り込み・再生でき、単体 PSF 書き出しも往復検証済み。残項目: 詳細監査

## AKAO SNES

### Final Fantasy 4 SNES — ファイナルファンタジー IV SNES
en: near completion. Pitch, volume and decay laws are measured against the cartridge (+14-cent pitch correction landed) and ROM-route SFX keep MVOL at unity. Open: per-row pitch, the Fight 2 loop swallowing the ending, SFX pitch bends, and Red Wings / Kingdom Baron unverified. Source prefill: some instrument source attributions were AI-prefilled from the VGM Sound Sources workbook and are not verified - treat them as leads; owner-confirmed rows are marked user-confirmed.
ja: 完成に近づいています。ピッチ・音量・減衰の法則をカートリッジと照合（+14セント補正済み）し、ROM 効果音も MVOL unity を維持します。残項目: 行単位ピッチ、Fight 2 ループの終端問題、効果音のピッチベンド、Red Wings / Kingdom Baron 未検証 出典の一部は VGM Sound Sources から AI で仮入力した未検証の情報で、誤りを含みます。手がかりとして扱い、所有者が確認した行は user-confirmed と表示します。

### Final Fantasy 5 / 6 SNES — ファイナルファンタジー V / VI SNES
en: near completion. FF5's vibrato depth ramp, slide laws, MVOL dry-path scaling and FF6's loop-tone blips, tuning and noise cycles are all fixed against the cartridge. Open: FF6 tracks 5/6 loop tones, Devil's Lab noise acceptance, the doubled-take loop seam, and follow-loop UI wiring. Source prefill: some instrument source attributions were AI-prefilled from the VGM Sound Sources workbook and are not verified - treat them as leads; owner-confirmed rows are marked user-confirmed.
ja: 完成に近づいています。FF5 のビブラート深さランプ・スライド則・MVOL ドライ経路則、FF6 のループ音ブリップ・チューニング・ノイズ周期を実機照合の上で修正済み。残項目: FF6 トラック 5/6 のループ音、Devil's Lab のノイズ判定、テイク 2 倍のループ継ぎ目、ループ追従 UI 配線 出典の一部は VGM Sound Sources から AI で仮入力した未検証の情報で、誤りを含みます。手がかりとして扱い、所有者が確認した行は user-confirmed と表示します。

### Chrono Trigger SNES — クロノ・トリガー SNES
en: near completion. Whole-corpus cartridge A/B leaves only 3 small residuals, and the PWM instrument, loop markers and real SFX captures (Ozzie Laugh/Scream) play through the cartridge's SFX route. Open: Fall of Zeal's bends, 102's ending decode, SFX extraction, and follow-loop UI wiring. Source prefill: some instrument source attributions were AI-prefilled from the VGM Sound Sources workbook and are not verified - treat them as leads; owner-confirmed rows are marked user-confirmed.
ja: 完成に近づいています。全曲カートリッジ比較の残差は 3 件のみで、PWM 楽器・ループマーカー・実効果音（オズジーの笑い/悲鳴）もカートリッジの SFX 経路で再生します。残項目: Fall of Zeal のベンド、102 のエンディング解読、効果音抽出、ループ追従 UI 配線 出典の一部は VGM Sound Sources から AI で仮入力した未検証の情報で、誤りを含みます。手がかりとして扱い、所有者が確認した行は user-confirmed と表示します。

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

### Super Metroid SNES — スーパーメトロイド SNES
en: working. Super Metroid runs Nintendo R&D1's N-SPC driver, so the existing reader gains an RD1 profile rather than a new driver: the vcmd table is 31 entries apart (not the canonical 27), the note quantize/volume tables are the driver's own at ARAM `$5800`/`$5808`, `$F4` is a per-track subtranspose in 1/256 semitones, and the tracker is located from the engine's song number because the song table shares its ARAM region. All 36 stock snapshots probe and decode with no unknown opcode and bridge to the S-DSP engine. Open: no .spc writer (an export uses the registry's fallback target) and a listening audit.
ja: 動作します。スーパーメトロイドは任天堂 R&D1 の N-SPC ドライバーなので、新しいドライバーではなく既存リーダーに RD1 プロファイルを追加しました（vcmd テーブルは標準の27ではなく31エントリー間隔、ノート量子化/音量テーブルはドライバー独自の ARAM `$5800`/`$5808`、`$F4` は 1/256 半音単位のトラック内トランスポーズ、曲テーブルが同じ ARAM 領域を共有するためトラッカーは曲番号から特定）。36本のスナップショットすべてが未知オペコードなしでプローブ・デコードに成功し S-DSP エンジンへブリッジします。残項目: .spc 書き出し（レジストリのフォールバック対象を使用）と聴き比べ監査。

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

### Mega Man X2 SNES — ロックマンX2 SNES
en: working (docs/237). Capcom's "V3" SPC700 driver decodes across all 32 stock snapshots with zero unknown events, and the playback laws are now the running driver's own instead of an approximation: the pitch law is pinned to the snapshot's live DSP registers (the low-key `$0CA0` floor and the 14-bit wrap included), channel 4's slur run glides, the music echo is the snapshot's own EDL `$02` / EFB `$3C` state (the EON/EVOL it was initialised from were the boot zeros, which is why music had no echo), the SFX rows are the live GAIN-mode one-shots, and the resident 96-sound SFX bank is audited against the cartridge. Playback bridges onto the S-DSP engine; no .spc writer yet. Open: the `$1B` echo preset table, repeat-until runtime semantics, and the retail sound test (not reachable from the rip).
ja: 動作します (docs/237)。カプコン「V3」SPC700ドライバーを32本のスナップショットすべてで未知イベントゼロで解析し、再生法則も近似ではなく実行中ドライバーの実測値になりました。ピッチ法則はスナップショットの実 DSP レジスタに固定（低音域 `$0CA0` の下限と14ビットの折り返しを含む）、チャンネル4のスラーはグライドし、曲のエコーはスナップショット自身の EDL `$02` / EFB `$3C` 状態を使用します（初期化元の EON/EVOL がブート時のゼロだったため曲にエコーが掛かっていませんでした）。SFX 行は実機の GAIN モードのワンショット、常駐96音の SFX バンクはカートリッジと照合済み。再生は S-DSP エンジンへブリッジ。.spc 書き出しは未対応。残項目: `$1B` エコープリセット表、リピート実行時意味論、製品版のサウンドテスト（リップからは到達不可）。

### Mega Man X SNES — ロックマンX SNES
en: working (docs/238). The same Capcom "V3" SPC700 engine as MMX2 at Mega Man X's addresses: header `$0DB0`, instrument table `$47AC` (43 rows), DIR page `$47`, BRR `$48AE`. All 35 stock snapshots probe and decode, every one of the 33 ROM song blocks matches a snapshot header (the rip supplies the track names), and each block's synthesised ROM snapshot decodes identically to its SPC (note count, length, loop). The resident SFX bank is listed and playable: 164 big-endian pointers at `$1C02`, 162 shaped `[priority][8 pointers]` blocks. The Capcom LFO is one `$1A` command (0/1 depth, 2 shared rate, 3 reset); the rack now offers LFO/Portamento/Pitch tabs filled by `deriveCapcomLanes`, and the family targets one `capcomv3` output instead of per-game targets. MMX3's SPC set and ROM open through the same reader. Open: the `$1B` echo preset record layout, SFX event names, and the two filtered table entries.
ja: 動作します (docs/238)。MMX2 と同じカプコン「V3」SPC700 ドライバーを Mega Man X のアドレス（ヘッダー `$0DB0`、楽器テーブル `$47AC` 43行、DIR ページ `$47`、BRR `$48AE`）で解析。35本のスナップショットすべてがプローブ・デコードに成功し、ROM の33曲ブロックはすべてスナップショットのヘッダーと一致（曲名はリップ由来）。各ブロックのROM合成スナップショットは実スナップショットとノート数・長さ・ループが一致します。常駐SFXバンク（`$1C02` の164ポインタ、162ブロック）も一覧・再生可能。カプコンのLFOは `$1A` 1コマンド（0/1 デプス、2 共有レート、3 リセット）で、ラックに LFO/ポルタメント/ピッチのタブを追加し `deriveCapcomLanes` が値を供給します。ファミリーの出力ターゲットは `capcomv3` 1つに統合。MMX3 のSPC/ROMも同じリーダーで開きます。残項目: `$1B` エコープリセットのレコード配置、SFXイベント名、除外された2エントリー。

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

### Conker's Bad Fur Day — Conker's Bad Fur Day
en: supported. The cartridge opens directly: 149 sequences and 2,786 bank sounds import (all 149 decoded, 0 parse errors), the compact-sequence loops expand into the model, and playback runs on the N64 RSP engine with the game's own two aux-bus FX blocks located structurally — the resonant filter across its tabs and one set of effects on every path. Streamed MP3 voices named by a sequence's CC27/CC26 pair are decoded and carried as named tracks/samples (the Great Mighty Poo's five streams are audible and survive IT/MIDI/SF2 export). Open: the effects pages in the UI, the full 453-stream MP3 catalogue, boss-phase loop switching, and the SFX catalogue's remaining edges.
ja: 対応済み。カートリッジを直接開けます。149 シーケンスとバンク音 2,786 件を取り込み（全 149 曲デコード、解析エラー 0）、コンパクトシーケンスのループをモデルに展開し、ゲーム自身の 2 つの補助バス FX ブロックを構造的に特定して N64 RSP エンジンで再生します（共鳴フィルターは全タブ、全経路で同一のエフェクト）。シーケンスの CC27/CC26 が指定するストリーム MP3 ボーカルはデコードされ、名前付きトラック／サンプルとして取り込まれます（グレート・マイティ・プーの 5 ストリームは再生可能で、IT/MIDI/SF2 書き出しにも含まれます）。残項目: UI のエフェクトページ、MP3 ストリーム 453 件のカタログ、ボスフェーズのループ切り替え、効果音カタログの残る境界。

### GoldenEye 007 — ゴールデンアイ 007
en: supported. The ROM imports 63 songs and 261 sound-effect rows through the game's two `B1` banks and its compact-sequence player (division 384), with FIFO compact-sequence note-off matching, tick-0 pre-loopstart tempo retention, and tie ladders expanded into the model and every event's tick law checked against the decompilation. Playback runs on the N64 RSP engine at the synth's real 24-voice ceiling, through the game's own `AL_FX_CUSTOM` room, the equal-power CC91 send, the per-voice pan law (channel pan plus each sound's own `samplePan`), and re-calibrated mix headroom (0.7). Open: the aux bus's return level (measured ~28 dB under the dry), notes on one-shot samples ending at the sample, and a full listening audit against the oracle.
ja: 対応済み。ROM から 63 曲と効果音 261 行を、ゲーム自身の 2 つの `B1` バンクとコンパクトシーケンスプレイヤー（division 384）経由で取り込みます。FIFO ノートオフ整合・tick-0 ループ前テンポ保持・タイ展開と逆コンパイル照合済み。再生は N64 RSP エンジンで、シンセ本来の 24 ボイス上限、ゲーム自身の `AL_FX_CUSTOM` ルーム、等パワーの CC91 センド、ボイスごとのパン法則、再調整済みヘッドルーム（0.7）を使用します。残項目: 補助バスのリターン音量（実測でドライより約 28 dB 小さい）、ワンショットサンプルの終端で切れるノート、オラクルとの全曲聴き比べ。

### Banjo-Kazooie — バンジョーとカズーイの大冒険
en: supported. The ROM's asset table (5,575 entries) opens structurally, inflating 173 compact sequences (`1172` chunks, division 384) and both `B1` banks (music: 86 instruments / 244 sounds; SFX: 1 instrument / 402 sounds) using `+0` ADPCM frame alignment (`PlainOffsetsAtBase`), `sEffectsChain` (six sections on a 6,400-sample line at 22 kHz), and the sound player's `-6000` cent SFX rate law (`2*keyBase - 60`). Oracle A/B reaches 0.973 envelope correlation on Bubblegloop Swamp. Open: Banjo-Tooie, per-song level calibration across the corpus, and full listening audit.
ja: 対応済み。ROM のアセットテーブル（5,575 件）を構造検出し、173 曲のコンパクトシーケンス（`1172` 圧縮、division 384）と 2 つの `B1` バンク（曲: 86 楽器 / 244 音、効果音: 1 楽器 / 402 音）を `+0` ADPCM フレーム整列（`PlainOffsetsAtBase`）、`sEffectsChain`（22 kHz / 6,400 サンプル線の 6 セクション）、効果音レート法則（`2*keyBase - 60`）で取り込み・再生します。残項目: バンジョーとカズーイの大冒険2（Banjo-Tooie）、全曲レベルの個別校正、全曲聴き比べ監査。

### Donkey Kong 64 — ドンキーコング64
en: supported. Opens via Master Pointer Table -> Table 0 (174 non-empty GZIP compact sequences, division 384, 165,562 notes decoded) and BlastCorps-LZB-compressed `B1` banks (music: 95 instruments / 303 sounds / 285 waves; SFX: 1 instrument / 1,126 sounds / 889 waves) with `+0` ADPCM framing, bit-exact `ALADPCMloop.state` seeding (`PlainOffsetsDirect`), over-64 bank allocation (`128..255` overflow), and `D_global_asm_807452D0` (eight sections on an 8,816-sample line at 22,050 Hz). Oracle A/B verified (DK Rap 0.916 chroma / 0.832 env correlation, Jungle Japes Starting Area 0.924 chroma, 0 clipped). Open: interactive runtime per-channel mute layers (`alCSPSetChlVol`) and full 174-song listening audit.
ja: 対応済み。Master Pointer Table -> Table 0 から全 174 曲の GZIP コンパクトシーケンス（division 384、165,562 ノート）と BlastCorps LZB 圧縮された `B1` バンク（曲: 95 楽器 / 303 音 / 285 波形、効果音: 1 楽器 / 1,126 音 / 889 波形）を構造検出し、`+0` ADPCM フレーム・完全一致の `ALADPCMloop.state` 初期値（`PlainOffsetsDirect`）・64 超えプログラム割り当て（`128..255`）・`D_global_asm_807452D0`（22,050 Hz / 8,816 サンプル線の 8 セクション）で再生します。残項目: ゲーム実行時の動的チャンネルミュート層（`alCSPSetChlVol`）、全 174 曲の聴き比べ監査。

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

### Final Fantasy Tactics PSX — ファイナルファンタジー タクティクス PS1
en: working. Final Fantasy Tactics' sequences are the Xenogears SMD grammar unchanged, and its sample banks use the `dwds` variant (byte-offset `ptBody`/`ptLoop`, six-byte envelopes), so the family's reader accepts them and derives the game id structurally. Verified on two songs: Character Making 21 tracks / 578 notes and Decisive Battle 17 tracks / 2,931 notes, with the Xenogears corpus unchanged. Open: no FFT writer; imports target the FF9 driver.
ja: 動作します。ファイナルファンタジー タクティクスのシーケンスはゼノギアスの SMD 文法そのままで、サンプルバンクは `dwds` 変種（バイトオフセットの `ptBody`/`ptLoop`、6バイトのエンベロープ）なので、同ファミリーのリーダーが受け入れ、ゲーム ID を構造から判定します。2曲で検証済み: Character Making 21トラック/578ノート、Decisive Battle 17トラック/2,931ノート。ゼノギアスのコーパスは不変。残項目: FFT 書き出しは無く、取り込み先は FF9 ドライバー。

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
en: near completion. Import and export verified against a 469-module corpus with write→read round trips, including the instrument envelopes (the bank ADSR, or the hub's ADSR lane where the bank register is a bake's transparent pair), Qxy rolls and glide. Open: a listening audit on complex modules.
ja: 完成に近づいています。469 モジュールのコーパスと書き込み→読み込み往復で検証済み（音色エンベロープはバンク ADSR、バンクのレジスタがベイクの透過ペアの場合はハブの ADSR レーン、Qxy ロール、グライド含む）。残項目: 複雑なモジュールでの聴き比べ監査
