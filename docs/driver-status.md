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
defects still known, not guesses. Updated 2026-11-12: the Nintendo 64 family below is new since that
audit, and the FF5/FF6/CT/RD entries carry the driver bug sweep recorded in `docs/175`.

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
en: near completion. Pitch oracle-calibrated against the cartridge (+14-cent correction landed); volume and decay laws measured; $FF40 tuning decoded; the ROM-route sound effects keep S-DSP MVOL at unity in their synthesized snapshot (the new MVOL law had rendered them silent). Open: per-row pitch (rows land on 28k/32k/56k), the Fight 2 loop swallowing the ending, SFX pitch bends, one hot lead (Theme of Love), and Red Wings / Kingdom Baron still unverified.
ja: 完成に近づいています。ピッチはカートリッジと照合して補正済み（+14セント修正を反映）、音量・減衰の法則を実測、$FF40 チューニングを解析済み。ROM 経由の効果音は合成スナップショット内で S-DSP MVOL を unity に保ちます（新しい MVOL 則で無音になっていたため）。残項目: 行単位のピッチ、Fight 2 のループが終端を飲み込む問題、効果音のピッチベンド、Theme of Love の主旋律が大きすぎる問題、Red Wings / Kingdom Baron は未検証

### Final Fantasy 5 / 6 SNES — ファイナルファンタジー V / VI SNES
en: near completion. The retail corpora import and play; FF6's vibrato and LFO behaviour measured against the cartridge; the echo is the S-DSP echo, never the PSX reverb. The FF5/FF6 bug sweep landed: FF5's vibrato depth ramp (1/4, 1/2, 3/4, full over three LFO cycles), the $D5/$D6 slide amount read as literal semitones (the "0.4x law" is falsified), the S-DSP MVOL law scaling the dry path only (echo/dry was 5.19 dB low) with synthesized ROM-SFX snapshots keeping MVOL at unity, and FF6's looped-tone blips, wrong-game sample names, $DB tuning law and noise take cycles are fixed. Open: FF6 tracks 5/6's sustained loop tones where the oracle is broadband noise, Devil's Lab's noise-sweep acceptance, a click metric on the doubled-take loop seam, and the loop-marker / follow-loop UI wiring.
ja: 完成に近づいています。市販曲の取り込みと再生に対応し、FF6 のビブラートと LFO は実機と照合済み、エコーは S-DSP エコーを使用します（PSX リバーブではありません）。FF5/FF6 のバグ掃討では、FF5 のビブラート深さランプ（LFO 3 周期で 1/4→1/2→3/4→フル）、$D5/$D6 のスライド量をリテラル半音として読む修正（「0.4倍則」は否定済み）、S-DSP MVOL 則のドライ経路限定適用（エコー/ドライが 5.19 dB 低かった）と合成 ROM 効果音スナップショットの MVOL unity 化、FF6 のループ音ブリップ・別ゲームのサンプル名結合・$DB チューニング則・ノイズのテイク周期を修正しました。残項目: FF6 トラック 5/6 の持続ループ音（オラクルは広帯域ノイズ）、Devil's Lab のノイズ掃引の受け入れ判定、テイク 2 倍後のループ継ぎ目のクリック計測、ループマーカー/ループ追従 UI の配線

### Chrono Trigger SNES — クロノ・トリガー SNES
en: near completion. Whole-corpus cartridge A/B leaves only 2 duration and 1 shape differences; echo constants, the percussion kit and the PWM instrument are decoded, and a written song runs its own unmodified V4-CT driver. The CT bug sweep: the PWM row's stored sample rate is now folded into the tuning (it was 413 cents flat; oracle median +4.8 cents over 288 rows), PWM duty/LFO have their settings panel, FF6/CT loop markers are emitted, and CT sound-effect captures decode as their real effects ($6B Ozzie Laugh, $BD Ozzie Scream) and play through the cartridge's SFX route — the oracle A/B matches the burst spacing (460 ms) at 0.978 envelope correlation. Open: Fall of Zeal's bends (measured; the next step is recorded), the captured-state resume policy setting, 102's continuation/ending decode, SFX extraction, and the follow-loop UI wiring.
ja: 完成に近づいています。全曲のカートリッジ比較で残差は長さ 2 件・波形 1 件のみ。エコー定数・パーカッションキット・PWM 楽器を解析済みで、書き出しはゲーム本来の V4-CT ドライバーで動作します。CT のバグ掃討では、PWM 行の保存サンプルレートをチューニングに反映（413 セント低かった；オラクル中央値 +4.8 セント／288 行）、PWM デューティ/LFO の設定パネル、FF6/CT のループマーカー出力、CT 効果音キャプチャを実効果（$6B オズジー・ラフ、$BD オズジー・スクリーム）としてデコードしカートリッジの効果音経路で再生（オラクル A/B はバースト間隔 460 ms、包絡相関 0.978）を反映しました。残項目: Fall of Zeal のベンド（実測済み・次の手順を記録）、キャプチャ状態の再開ポリシー設定、102 の継続/エンディング解読、効果音抽出、ループ追従 UI の配線

### Radical Dreamers — ラジカルドリーマーズ
en: working. Imports, plays and writes its own BSGAME-dialect .spc; the 446-check `rd_snes` profile gate (VGMTrans-matched command-length table, 24/24 fixtures) is green. The playback-side S-DSP laws measured in the FF5/FF6/CT sweep — MVOL scaling the dry path — apply through the shared chip model; the echo-operand halving is explicitly FF4/FF5/FF6-only, and CT/RD are pinned byte-identical, so it does not apply here. Open: a whole-corpus audit — only 24 snapshot fixtures exist and no per-song cartridge A/B has been run.
ja: 動作します。BSGAME 系 .spc の取り込み・再生・書き出しに対応し、446 チェックの `rd_snes` プロファイル検証（VGMTrans と一致するコマンド長テーブル、24/24 フィクスチャ）は緑です。FF5/FF6/CT 掃討で実測した再生側の S-DSP 則（MVOL のドライ経路スケーリング）は共通チップモデル経由で適用されます。エコー量の半減則は FF4/FF5/FF6 限定で、CT/RD はバイト一致で固定されているため適用外です。残項目: 全曲規模の監査（スナップショット 24 件のみで、曲ごとのカートリッジ A/B は未実施）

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

## Nintendo 64 (Audioseq / USF)

### Super Mario 64 — スーパーマリオ64
en: supported. ROM and miniUSF rips import and play as one source: the ROM container with Yaz0 streaming, the USF set reader (sparse ROM + Project64 save state), the byte-exact VADPCM decoder, the soundfont/AudioTable parsers and the Audioseq MML engine are in, and the engine reverb is a cleanroom behaviour simulation wired into the wet bus. The 38-row song set and the Sound Effects tab open with their real titles, and a built-in N64 output driver targets the engine. Open: the drum attack character and release tails (the render is flat where the oracle swings 685..3,600 RMS), the -12 dB player volume-unity defect, absolute timing/tempo on the non-taken variation branch, the synthetic-wave base-key convention, and a listening audit of the full set.
ja: 対応済み。ROM と miniUSF リップをひとつのソースとして取り込み・再生します（ROM コンテナと Yaz0 展開、USF セット読込〈sparse ROM + Project64 セーブステート〉、バイト一致の VADPCM デコーダ、サウンドフォント/AudioTable パーサ、Audioseq MML エンジンを実装し、エンジンリバーブはクリーンルームの挙動模擬としてウェットバスに接続）。38 曲のセットと効果音タブは実タイトルで開き、内蔵 N64 出力ドライバもエンジンを対象にします。残項目: ドラムのアタックとリリース（レンダーが平坦で、オラクルは RMS 685..3,600 で振れる）、音量統一の -12 dB 欠陥、バリエーション分岐での絶対タイミング/テンポ、合成波形の基準キー規約、全曲の聴き比べ監査

### The Legend of Zelda: Ocarina of Time — ゼルダの伝説 時のオカリナ
en: supported. The extracted set and the ROM import and play: 109 sequence blobs (108 song rows), 1,437 sound-effect engine rows, AudioTable discovery by exact segment tiling, every CHAN bend and portamento carried into the model (they used to be dropped), the volumeScale (0xE0) channel multiplicand folded correctly, and the per-tone pitch-fold law exact. Open: OoT/MM vibrato on 317 SFX sites, the song-level loop pair, Kokiri Forest's sequence bytes (absent from the supplied USF, so it refuses by name), and the passage-level loudness spread the oracle measured (median -6 dB after the sample-derived-gate fix).
ja: 対応済み。展開セットと ROM を取り込み・再生します（シーケンス 109 個〈曲 108 行〉、効果音エンジン行 1,437、AudioTable は正確なセグメント分割で発見、CHAN のベンドとポルタメントはすべてモデルへ取込〈以前は破棄〉、volumeScale（0xE0）のチャンネル乗数を正しく折込み、音ごとのピッチ折返し則は厳密）。残項目: OoT/MM のビブラート（効果音 317 箇所）、曲レベルのループ対、コキリの森のシーケンスバイト（供給 USF に無いため名前付きで拒否）、サンプル由来ゲート修正後の残差（オラクル比較で中央値 -6 dB のパッセージ音量差）

### The Legend of Zelda: Majora's Mask — ゼルダの伝説 ムジュラの仮面
en: format mapped, not measured. It shares Ocarina of Time's Audioseq engine and import path; the MM deltas (the MML_VERSION split) were read from the decompilation, but this build has no MM fixture, so there is no song census, no song set and no pitch/level A/B. Open: an MM ROM or extracted set to measure against.
ja: 形式は解析済みですが実測は未実施です。時のオカリナと同じ Audioseq エンジンと取り込み経路を使い、MM の差分（MML_VERSION 分岐）は逆コンパイル資料から読み取っていますが、本ビルドには MM のフィクスチャがないため曲数調査・曲セット・音程/音量の A/B はいずれも未実施です。残項目: 実測用の MM ROM または展開セット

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
