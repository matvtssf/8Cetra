# 197 — Wii JAudio2: Mega Man 9's RSEQ/RBNK music in the hub

**Date:** 2026-11-14. **Scope:** make the user's decrypted ShowMiiWads extraction of
`gc/mm9/Mega Man 9 (USA) (WiiWare)` load and play in 8Cetra, with **no Wii common key in the product**.
**Oracles:** `I:\music work\mm9_sequences` (112 SMF, 107 DLS, 111 SF2, WAV/BRR samples), provided by the user.
**Fixture data:** decrypted `.app` contents (`00000002.app` = U8 with `rockman9.brsar`), read-only.

## 197.1 The key question

Retail WADs encrypt their contents with a title key that is itself encrypted by the Wii Common Key. ShowMiiWads
decrypts on extraction because it carries/handles that key internally; that is why the `.app` files start with
plaintext (`rm9_...`, `55 AA 38 2D`, a DOL header) and not ciphertext. 8Cetra does **not** embed, ask for or
store any Wii key. Its `.wad` Open route now gives one sentence: **WAD files must be extracted and decrypted
before their contents can be loaded**; open the extracted `.app` folder. No `WadKeys` value is used by the
product path, and the only key-like constant in the tree is the synthetic AES known-answer vector in the WAD
codec test (00 01 .. 0F, explicitly not a console key).

## 197.2 What was implemented

| Piece | File |
|---|---|
| RSEQ container + SSEQ-family command decoder | `core/include/akseq/codec/wii/rseq.h`, `core/src/codec/wii/rseq.cpp` |
| RBNK bank tree, RWAR/BRWAV waves, RWSD sounds, PCM8/PCM16/ADPCM4 decode, hub material | `core/include/akseq/codec/wii/rbnk.h`, `core/src/codec/wii/rbnk.cpp`, `rwsd.cpp` |
| BRSAR asset scan -> HubScore + display model + PCM material; WJ2S envelope; extracted-folder builder | `core/include/akseq/codec/wii/wii_import.h`, `core/src/codec/wii/wii_import.cpp` |
| GC driver accepts WJ2S as another SetImage (same `gc` driver: GameCube/Wii JAudio family) | `core/src/driver/builtin_inputs.cpp` |
| Open route: `.app` filter and extracted-folder detection | `ui/shell.cpp` |
| Tests | `tests/mm9_rseq.cpp`, `tests/mm9_bank.cpp`, `tests/mm9_import.cpp` |

The loader builds a `WJ2S` envelope from the folder's `.app` files (U8 -> `rockman9.brsar`), and the `gc` driver
lists the BRSAR's 132 `SEQ_*` documents and imports the selected one. The hub score is authoritative; the display
model carries notes + A1 + E8 so the editor and transport work; the GC DSP engine sounds the decoded PCM.

## 197.3 Measured RSEQ (132/132 members)

```
0x00 RSEQ | 0x04 BOM 0xFEFF | 0x06 version 0x0100 | 0x08 size | 0x0C hdrLen=0x20 | 0x0E sectionCount=2
sections: DATA (payload at 0x2C) and LABL
preamble: [0xFE,u16 trackMask]? u8 0xB0,u8 timebase(=96) (0x88,u8 track,u24 off)* track0
note <0x80: [pitch][velocity][gate VLQ]   rest 0x80: [ticks VLQ]   program 0x81: [u8]
jump 0x89, call 0x8A, return 0xFD, fin 0xFF, tempo 0xE1 u16 BPM, timebase 0xB0 u8 (96)
```
A note does **not** advance the clock; only a rest does. This rule is what makes the SMF timings exact.

Oracle: 132 documents, 110 with SMF, **0 decode failures**, 35,045 RSEQ notes (33,845 in oracle songs), **33,071
exact** on (tick,pitch,velocity,gate), 33,307 on content, **100/110 songs note-set identical**, PPQN 110/110, tempo
109/110. Ten differences are classified in `scratch/mm9/rseq/FINDINGS.md` (one-note pickups, SMF extra parts, and
`SEQ_WILY2_S1`'s SMF being a different arrangement). A sensitivity test flips the clock rule and drops exact matches
to 402/33,845, so the check can fail.

## 197.4 Measured bank/waves

- RBNK_000: 128 slots, **19 programs** (0 = 128-key drum kit), 72 wave indices.
- RWAR_004: **72 waves** = 70 PCM8 + 2 ADPCM4, 8 looped, 782,599 stored samples; 0..3 @48k, rest @44.1k.
- PCM8 is signed, `int8 << 8`; ADPCM4 frame is **8 bytes / 14 samples** (not 9/16), scale/predictor law in
  `rbnk.h`; loop history matches the decoded stream exactly.
- WAV oracle: **8/8 exact** (sample-for-sample); SF2 72/72 frame counts/rates/root keys agree; DLS 70/70 distinct
  (rate, frames) pairs agree.
- RWSD: five files pair with RWAR_000/001/002/003/005 (20/19/14/34/9 one-note sounds); RWAR_004 is the BGM bank's
  archive (no RWSD partner).

## 197.5 Product route

- Open > **WiiWare Extracted Contents (*.app)** -> any `.app` in the extracted folder -> the folder is built as a
  WJ2S set -> the usual picker lists **132 sequences**.
- Or `--gc-set "<extracted folder>" --gc-song 0`.
- `SEQ_STAGESELECT_S1`: 117 notes / 2 tracks / 142 BPM / 6,528 ticks; GC DSP engine: **117/117 notes resolve**,
  72 native PCM samples; screenshot `scratch/mm9/mm9-stageselect.png`.
- No key is read, written or required for the extracted path.

## 197.6 Named limits

- The RSEQ parameter lanes ARE projected: C0 Pan, C1 Volume, C3 Transpose, C4 Pitch Bend (signed), CA Mod
  Depth, CB Mod Speed and D5 Volume2/Expression become the canonical AA/A3/C0/B5/A8 events and the hub's
  Pan/Volume/Expression/Vibrato/Pitch-slide lanes. The AX modulation law is approximated (rate = 8 Hz +
  0.1 Hz per speed byte, depth in cents); C5 Bend Range is read but the bend is carried as the source's signed
  semitone byte. C4 is represented on the Pitch page as a standing signed pitch value (the A4 gesture form
  rebuilt the page against a moved model and crashed on a second-track selection); the audio hub still carries
  the bend as a HubPitchSlide. ADSR (D0–D3), portamento, tie, priority and the LFO waveform tables are still
  not projected.
- Bank LFO/graph-envelope/randomizer tables, velocity layers beyond the first InstParam, `waveDataLocationType`
  1/2, and ADPCM gain/8.24 channel-volume laws are not projected.
- Sound effects are the RWSD one-note wave sounds (20/19/14/34/9 in five archives) and are NOT listed as
  editable songs yet; the picker lists the 132 RSEQ music documents.
- The standalone `.wad` route remains metadata-only for encrypted retail WADs; the extracted `.app` route is the
  key-free playback route.
- `SEQ_WILY2_S1`'s SMF oracle is a different arrangement; the RSEQ decode is the game's data.

## 197.7 Tests

```
pwsh -File tools/devbuild.ps1 -Target mm9_rseq,mm9_bank,mm9_import
$env:AKSEQ_MM9_APP_DIR='C:\AI_Work\Akao_Sequencer\gc\mm9\Mega Man 9 (USA) (WiiWare)'
.\build-ui\tests\mm9_import.exe
```
`mm9_rseq` 161 synthetic + 189 oracle checks; `mm9_bank` synthetic + real bank/WAV/SF2 checks; `mm9_import`
checks the folder -> BRSAR -> hub -> GC engine chain. Without fixture env vars each exits 3 = CTest SKIP.


---

## 197.8 Build / packaged verification (2026-11-14)

- Package: `dist/8Cetra-b35c368f-win64.zip`, SHA256
  `98EA4E130DB67D72F5CC8E91DE9CB473539CEB3E3B1FF327FB6A999AAFA3DCB2`.
- Packaged route: `8Cetra.exe --gc-set "<extracted folder>" --gc-song 0` lists **132** documents; the report says
  `bank: Wii JAudio2 BGM bank (RBNK, 72 waves, 19 programs)` and the track rows read `Wii program 2` /
  `Wii drum kit (program 0)`.
- Packaged engine: `declared="GC DSP" running="GC DSP" fallback=0 built=1 active=1`, **117/117 notes resolve**,
  72 native PCM samples for `SEQ_STAGESELECT_S1` (2 tracks, 142 BPM, 6,528 ticks, 00:28.60).
- Tests: `mm9_rseq` (161 synthetic + 189 oracle checks), `mm9_bank`, `mm9_import` (folder -> BRSAR -> hub -> GC DSP,
  including an audible-render assertion); `gate_ui`, `gate_song_info`, `loc_catalog`, `wad_codec`, `driver_registry`,
  `gc_codec`, `gc_driver`, `gc_engine` pass. Without fixture env vars the MM9 tests SKIP (exit 3). Full ctest not run.
- The extracted `.app` files are the user's local data and are not committed or packaged.


---

## 197.9 Effect lanes and the 4/4 meter (2026-11-14, second product pass)

The user's report "why are there no effect tabs? velocity is obviously being used but you're not representing
it. there's no pitch bend tabs or vibrato being used" had two causes:

1. The imported display model carried only notes and A1/E8, so `edit::effectRack` had nothing to make a tab
   from. The RSEQ parameter commands now emit the canonical events:
   - `C0 Pan` -> `0xAA Pan`; `C1 Volume` -> `0xA3 Volume`; `D5 Volume2` -> `0xA8 Expression`
   - `CA Mod Depth` -> `0xB5 VibratoDepth`; `CB Mod Speed` -> the hub vibrato rate
   - `C4 Pitch Bend` -> `0xA4 PitchWheel` (raw[0] length 1, raw[1] signed delta); `C3 Transpose` -> `0xC0`
   - the per-note RSEQ velocity byte is the `edit::NoteVelocities` side table, keyed by the final display note
     offset (so the Velocity tab exists and is editable).
2. `refreshEffectRack()` ran during the load before any track was selected and cleared the strip. It now falls
   back to track 0 and is refreshed again after the load, so the tabs appear without a click.

The same pass gives both families a **4/4 meter**: a `0xFD` TimeSignature event (ticksPerBeat, 4) and
`HubTiming::meterMap` entry, because neither BMS nor RSEQ carries a meter command in this corpus. The transport
now shows `4/4`, and the Tempo tab reads it through `edit::findTimeSignature`.

Verified on `SEQ_BOSS_S1` (index 40): the first track shows **8 tabs** (Main, Tempo, Markers, Volume, Pan,
Vibrato, Velocity, Pitch Wheel) and the second track **7** (no per-note velocity variation there); the Pitch
page uses the 302 C4 pitch-bend commands and the Vibrato page the 94 CA depth commands. The stage-select
screenshot `scratch/mm9/mm9-effects.png` shows the tabs plus the `4/4` transport readout. `tests/mm9_import.cpp` now also asserts the 4/4 meter; `tests/gc_codec.cpp` asserts the GC model's
4/4 meter.


---

## 197.10 Final package: effect lanes, 4/4 meter, extracted-only WAD (2026-11-14)

- Package: `dist/8Cetra-55ca1392-win64.zip`, SHA256
  `39D0EDFA232491C6F98F84059C84183BA92ABDB40311E73C546401F4446DBC5C` (40.7 MB, 71 entries).
- Packaged WAD behaviour: selecting the retail Mega Man 9 WAD (or `--gc-set <file>.wad`) prints exactly
  **“WAD files must be extracted and decrypted before their contents can be loaded. Extract the WAD (for example
  with ShowMiiWads) and open the extracted .app folder.”** No key is requested, read or stored.
- Packaged `.app` route: `bank: Wii JAudio2 BGM bank (RBNK, 72 waves, 19 programs)`; `SEQ_STAGESELECT_S1` =
  117/117 notes, 72 native samples, `declared="GC DSP" running="GC DSP" fallback=0 built=1 active=1`.
- Packaged effect rack: stage select **7 tabs** (Main/Tempo/Markers/Volume/Pan/Vibrato/Velocity); `SEQ_BOSS_S1`
  track 1 **8** (adds Pitch Wheel), track 2 **7**; both tracks select without a crash. The transport reads **4/4**
  in the packaged build (`scratch/mm9/final-effects.png`).
- Key audit: no Wii key material is embedded, read from a file, requested or stored. `WadKeys` is only the codec's
  caller-supplied type and the product never constructs it. The WAD codec test's AES key is now generated at
  runtime (bytes 00..0F); no key string is stored in the test either.
- Tests at this commit: `mm9_import` (16 PASS, including boss Pitch+Vibrato and the 4/4 meter), `mm9_rseq`
  (161 synthetic + 189 oracle), `mm9_bank`, `wad_codec` (synthetic; fixture-gated sections SKIP without
  `AKSEQ_WAD_MM9`), `gc_codec`/`gc_driver`/`gc_engine`, `gate_ui`, `gate_song_info`, `loc_catalog` (14,770
  checks), `driver_registry`, `ui-strings` en+ja 344/344.


### Folder open / preview follow-up (2026-11-14)

The `.app` folder route now works from **Open Folder** (the detector used to require `.baa/.bms/seq*.arc`), and
the Songs tab has a GC/Wii catalogue so its Preview button has rows. The preview builds a `GcDspRenderer` from
the WJ2S set's BRSAR and the same 72 PCM samples the sequencer plays; `--preview-song 0` reports `playing` and
feeds the VU strip. Opening the parent of the extraction also finds the nested `.app` folder.


### FF4 Wii: the second RSEQ dialect (2026-11-14, user: "C:\...\gc\ff4_wii\ff4 ... detected sequences aren't previewing or opening ... any reason why?")

The FF4 Wii extraction (75 RSEQ documents, one RBNK with **76 programs / 459 waves**) is a legal JAudio2 BRSAR
but a different RSEQ dialect from MM9. The first error was `unobserved RSEQ command 0xD0 on track 1`; after each
command was added the next one appeared, so the decoder now supports the measured family layout rather than a
per-corpus list:

- **0xB0/0xC0/0xD0 families take one u8; 0xE0 takes two** (mrst/BrawlLib's RSEQ reader). This covers FF4's
  `C6` priority, `D0–D3` ADSR, `D5`, `E3` sweep, etc. The names are recorded; roles not projected are named.
- **0xA1 variable prefix**: skipped as a prefix; the following command is decoded normally. FF4's
  `A1 D5 00` (volume2 from variable 0) therefore keeps its command stream aligned. **0xF0 extended command**
  consumes its subcommand plus three argument bytes; **0xFC loop-end marker** has no operands.
- **Two more preamble forms**: FF4 documents can omit `0xB0` and start directly with the `0x88` track table, or
  start directly with track 0's command stream and no table. Both use JAudio's default **96** ticks per quarter.
  A mask with no bit 0 (all tracks opened from the table) is accepted; MM9's track-0 form is unchanged.

Measured: all **75/75 documents decode and import**; the first document has 728 notes over 11 tracks and 459
native PCM samples. `--gc-set` opens it, and `--preview-song N` reports `playing` through the same
`GcDspRenderer`. The `mm9_rseq` public-table checks now pin C6/D0–D3/A1/F0/FC widths. Named limits: ADSR/priority/
extended-command roles are decoded and named but not projected; the A1 variable indirection is ignored (the
command's literal operand is used).

The earlier "no music / no preview" symptoms had two independent causes, both fixed: the Songs tab had no GC
catalogue (`SongListPane::Mode::Gc`, so its Preview button had no rows), and `previewPlaySong` refused GC rows
instead of building the native engine.


### Package 033db997 (FF4 Wii dialect, 2026-11-14)

- `dist/8Cetra-033db997-win64.zip`, SHA256
  `DC643C12E2695FB63E9DFA4B45814711DA47D18C709D18AC5CFFA82EF6B21389`.
- Packaged FF4: `75 RSEQ document(s), 76 bank program(s), 459 wave(s)`; first document
  `projected 728 notes over 11 track(s); 459 PCM sample(s)`; engine `declared/running GC DSP`, `fallback=0`,
  **728/728** notes resolve. Preview of document 66 reports `previewSong 66: playing`; document 0 feeds the
  VU strip (`previewMask=0x000F9D`).
- Packaged parent-folder / preview behavior from fa5e705a is retained. The retail WAD refusal is unchanged.
- Raw scan of the extraction: 75/75 decode, 75/75 import.


### Wii source instruments/samples (2026-11-14)

The Wii driver adapter now publishes the BRSAR's own `InstrumentModel`: 19 instruments / 72 samples for MM9 and
76 / 459 for FF4 Wii, with the source sample names and the key/drum regions. The Instruments and Samples tabs
therefore show the Wii source bank (`GameCube / Wii source bank`) rather than the FF7 fallback; the sample list
is no longer zero. The Samples tab's waveform still needs a decoded AkaoBank (named), because GC/Wii material is
PCM/ADPCM4 rather than an Akao articulation bank.


---

## 197.11 Looped-sample attacks on the Wii side (2026-11-14)

The user's *"FF4's notes are also getting cut prematurely in their attacks so a lot of notes have silence before
they play" / "samples getting clobbered despite notes playing in the intro"* was the **shared** renderer, not the
RSEQ/RBNK decode. The engine started a looped sample at its loop point instead of playing the one-shot prefix
`[0, loopStart)` first (docs/194 §194.11 has the full measurement and the fix in `core/src/play/sdsp_engine.cpp`).
Measured through the shipping Wii import (`scratch/gc/obj/wii_render_probe.exe "gc\ff4_wii\ff4" 0 8 out.wav`):

| FF4 Wii document 0 (SEQ_0) | value |
|---|---|
| native PCM samples | 459 |
| looped samples | 295 |
| looped with `loopStart > 0` (an attack prefix) | **295** |
| longest prefix | 75,302 frames |
| notes | 728 over 11 tracks, all resolved |
| bank | RBNK, 459 waves, 76 programs |

So every looped FF4 instrument lost its attack before the fix; the fix is engine-side and therefore applies to
MM9 and the Shop Channel too. The RBNK InstParam `attack/decay/sustain/release/hold` bytes were still **carried
but not interpreted** at that point: the RSAR/RBNK format states them as bytes whose envelope-rate law is not in
the archive. §197.13 measures the one family the user's own SF2 conversion preserves (127/127/127/release) and
projects it; every other byte family still keeps the engine's documented default ADSR and is counted.

Package `dist/8Cetra-890f0ba4-win64.zip` (SHA256
`281ED9CE4CED7CEBADC9A02A7AC90DBF44A9EB7E06C81CF824A38549C8984D47`) carries the fix. Packaged verification:
FF4 Wii document 0 imports as `SEQ_0`, 459 native samples, 728/728 notes resolve, and the Samples tab reads
`SAMPLES (459) · GAMECUBE / WII SOURCE BANK` with the native waveform (`76748 sample(s) · looped`, loop
72736..76748) and the status bar `GameCube JAudio: SEQ_0 loaded (GC DSP)`
(`scratch/gc/shots/ff4-samples-890f0ba4.png`).


---

## 197.12 The Wii Shop Channel BRSAR: the bank was the wrong one (2026-11-14)

The user found the Shop Channel music in an extracted WiiWare channel and an old "midi and seq" conversion:

- fixture (READ-ONLY): `gc/wiishop/Wii Shop Channel (World) (v20) (Channel)`, 17 `.app` files; the BRSAR is in
  `00000002.app` at offset 0x1CFB40 (1,505,216 bytes, RSAR 1.4): **5 RSEQ, 5 RBNK, 7 RWAR** bodies.
- reference: `i:\music work\wiishop`, 60 files / 18,987,910 bytes — **`TWL_SHOP_BGM.mid`** (SMF type 1, 16 tracks,
  48 PPQN, 150 BPM, 1737 notes, 168 beats), `TWL_SHOP_BGM.sf2` (13 presets incl. a drum kit, 24 samples),
  25 FastTracker `.xi`, 22 `.wav` (32 kHz, `_PMX` chunks) and 12 MP3s.

**The `i:\music work\wiishop` folder is the DSi (TWL) shop-theme recreation, not a conversion of this BRSAR**:
no file in the folder starts with `RSEQ`/`BMS`/`JAS`, the SF2's sample lengths/rates match none of this BRSAR's
69 waves, and its envelopes are converter constants (attack 5.2 ms, decay 1 ms, sustain 0 dB, release 1 ms
looped / 8 s one-shot, no reverb send). Exact (tick,pitch,velocity) overlap against `SEQ_4` is **0/1326** at
as-is, half and double tick scaling; the best pitch-sequence prefix over all 12x16 track pairings is **1 note**.
It stays out of the verification loop. **The real conversion the user later supplied (`gc/wiishop/WIPL_BGM_SHOP.mid`
and `.sf2`, §197.13) is the oracle this document uses.**

Measured `SEQ_4` (96 tpq, **148 BPM**, 12 tracks, **1326 notes**, loop 768..6912, programs 0..11, one per track;
six tracks are one-pitch (60) one-shot lines, six are pitched). The document names are product indices: SYMB has
no `SEQ_*` names (the file's own BGM names are `WIPL_BGM_SHOP` / `WIPL_BGM_MUTEKI`), so the picker says
`SEQ_0..SEQ_4` and docs 0..3 are the one-note SE documents.

### The defect: "the first RBNK" and "the largest archive"

The importer took the BRSAR's **first** RBNK body and then the **largest** RWAR that could hold its wave
indices. For this file that is the 11-program SFX bank plus the 23-wave `RWAR_005`, while the Shop music's
programs 0..11 belong to the **12-program bank at 0xFF5A0** and its waves 0..9 to **`RWAR_006` (10 waves)**.
Measured consequence of the wrong pair (before): 10 material samples of **198..6,211 frames (6..194 ms)**, none
looped; **455 of 1326 notes have a gate longer than the sample they play** (hard cut); 43 notes (tracks 7/11) hit
a missing or default sample; track 11's program 11 had `instrumentId=(EMPTY)`; the engine's default-instrument
fallback then sounded sample 0 for those notes silently. With the right pair, 818 notes land on looped 44.1 kHz
PCM16 waves.

### What changed (core/src/codec/wii/wii_import.cpp, core/src/play/sdsp_engine.cpp)

1. **Bank selection by the document's programs.** All RBNK bodies are parsed and ranked: every program the RSEQ
   names must be present; then an exact program span (the highest program number + 1 — drums are 0..N here); then
   the smallest span that still covers; then the most covered programs. The chosen body, its candidate count and
   any uncovered program are report lines.
2. **Archive selection by exact fit.** An archive whose wave count equals the bank's highest index + 1 wins; else
   the smallest archive that still holds every index. `RWAR_006` is reported as `an exact fit for the bank's
   waves 0..9`.
3. **Wave-decode failures are printed.** `decodeWave` refuses multi-channel waves (20 of these 69 are stereo);
   that list used to be dropped, which hid the reason a note had no sample. It now appears as `Wii <line>` in
   the import report. Stereo decoding itself is still a named gap (the mono decoder refuses; the Shop music
   bank's 10 waves are all mono, so the music resolves without it).
4. **The default instrument no longer covers a named-but-missing program.** `SdspEngine` sounds its default
   sample 0 only for a note that states **no program** (`program < 0`); a note naming a program the bank does not
   have stays missing and is counted (the Shop track 11 case above).

### Measured after

| | before | after |
|---|---|---|
| bank | 11 programs / 23 waves | **12 programs / 10 waves (`RWAR_006`)** |
| notes resolving to a sample | 1322/1326 | **1326/1326** |
| native samples | 10 (6-194 ms one-shots) | **10 (5 looped PCM16 44.1 kHz with an attack prefix)** |
| Shop SE document 0 | 11-program bank RWAR_005 (largest) | **11-program bank + 11-wave `RWAR_000` (exact)** |

Verified in the dev build: `--gc-set "<shop folder>" --gc-song 4 --gc-engine-report` prints `bank: RBNK at
BRSAR+1045920 (12 programs, 5 candidate(s))`, `archive: RWAR_006 is an exact fit for the bank's waves 0..9`,
`projected 1326 notes over 12 track(s); 10 PCM sample(s)`, and `1326/1326 planned note(s) resolve`. The new
fixture-gated half of `tests/mm9_import.cpp` (`AKSEQ_WIISHOP_APP_DIR`) pins all of it, plus that a Shop SE
document stays on the 11/11 pair; without the variable the test still SKIPs (exit 3).

Reverb: neither the RBNK InstParam (0x30 bytes: wave, ADSR, note-off type, key, volume/pan, pitch, three ruint
table refs) nor `SEQ_4` (params C0/C1/C4/C7) carries an FX send, and the reference has no reverb send either.
The shared GC/Wii engine now runs a NAMED clean-room AUX room on the AX bus (docs/194 §194.13): the Wii target
inherits it, with the same honest label ("clean-room stand-in; the game's AXFX parameters are not in the
archive") and the source's send lanes honoured where a source states them.

### Package 8ff95401 (Wii Shop Channel bank/archive selection, 2026-11-14)

- `dist/8Cetra-8ff95401-win64.zip`, SHA256
  `0CCE4A34F8E66BE7ADEE54032595A8EDE1ADA0D8A43834477FE3F4A7C90C5F5C` (40.7 MB, 71 entries). It supersedes
  `890f0ba4`, whose GC loop-attack/envelope fixes and verification (docs/194 §194.11) are unchanged in it.
- Packaged Wii Shop Channel, `--gc-song 4 --gc-engine-report`: `bank: RBNK at BRSAR+1045920 (12 programs, 5
  candidate(s))`, `archive: RWAR_006 is an exact fit for the bank's waves 0..9`, `projected 1326 notes over 12
  track(s); 10 PCM sample(s)`, and `plan 1326 note(s) ... 1326/1326 planned note(s) resolve` (was 1322/1326 on
  the first bank + RWAR_005). The piano-roll audit also reads `drawn=1326 ... rows: 1326/1326 notes inside their
  row`.
- Tests: `tests/mm9_import.cpp` with `AKSEQ_WIISHOP_APP_DIR` (12 checks on the Shop set, + the SE-document
  pair), the MM9 fixture import (72 waves, 117/117 notes), `gc_engine`/`gc_codec`/`gc_driver` with their
  fixtures, and `pwsh -File tools/verify_area.ps1` 21/21 passed (12.1 s).
- Named gaps kept: stereo RWAR waves are refused by name (20/69 in this BRSAR; the Shop music bank's 10 are
  mono, so the music resolves), the RBNK InstParam ADSR bytes are projected only for the family measured in
  §197.13 (127/127/127/release), and the document names remain `SEQ_<n>` (the BRSAR's own `WIPL_BGM_SHOP` name is
  not tied to a sequence by the parsed tables yet).


---

## 197.13 The real Shop conversion: a note-level oracle, the SF2 proves the bank, and the RBNK envelopes

The user then supplied the actual conversion of this archive as `gc/wiishop/WIPL_BGM_SHOP.mid` and
`gc/wiishop/WIPL_BGM_SHOP.sf2` (both dated 2017-10-01, named after the BRSAR's own BGM sound). They are user data,
read-only, and not committed. They settle three questions at once.

### The MIDI is a 1:1 structural oracle for our RSEQ decode

| | MIDI | our `SEQ_4` |
|---|---|---|
| format / division | 1 / **48** | — / **96 ticks per quarter** |
| tracks / notes | 12 / **1326** | 12 / **1326** |
| tempo | 148 BPM | 148 BPM |
| track names | `Track: 0xFFE4F`, `0xFFF7A`, … | the RSEQ stream offsets of those tracks |

- Per-track note counts and **pitch sequences are identical for all 12 tracks** (265/140/83/12/211/106/4/4/148/155/159/39).
- Exact `(tick, pitch, gate)` overlap: **1326/1326**. The conversion copied the RSEQ tick numbers and gates
  unchanged into a 48-division SMF; our document states 96 ticks per quarter, so at 48 PPQN/148 BPM the MIDI
  would play at half our duration. That playback-speed disagreement is the converter's, not a note-data
  difference; the tick grid itself is the same, which is what the comparison uses (MM9's own SMF oracle, with
  division 96, is the one that pins the timebase).
- The MIDI velocities are all 64: the conversion dropped them, so it is **not** a velocity oracle. Our per-note
  velocities (the RSEQ byte) still come from the archive.

### The SF2 proves the §197.12 bank/archive fix independently

`WIPL_BGM_SHOP.sf2`: **12 presets** named `Instr bnk0 num0` … `num11` and **10 samples**. Every sample's length
and rate matches a wave of `RWAR_006` exactly, and the root keys and loops match too:

| SF2 sample | length | rate | loop | root |
|---|---|---|---|---|
| 0 | 1,423 | 44,100 | — | 60 |
| 1 | 25,964 | 32,000 | — | 60 |
| 2 | 1,161 | 44,100 | — | 60 |
| 3 | 17,407 | 44,100 | — | 60 |
| 4 | 1,557 | 44,100 | 754..1,557 | 69 |
| 5 | 6,471 | 44,100 | 4,666..6,471 | 43 |
| 6 | 4,212 | 44,100 | — | 60 |
| 7 | 9,763 | 44,100 | 3,241..9,763 | 73 |
| 8 | 11,615 | 44,100 | 10,780..11,615 | 78 |
| 9 | 2,958 | 44,100 | 2,851..2,958 | 80 |

`10/10` lengths and rates equal `RWAR_006`'s waves (which the corrected import selects); the 5 looped samples
match the 5 looped waves, with the SF2's loop points exactly 2 samples lower than the BRSAR's own values
(756/4,668/3,243/10,782/2,853) — the converter's own interpolation offset, not ours. The 11-program/23-wave bank
the old importer chose would have matched none of these.

### The RBNK envelope bytes, measured through the SF2

The conversion preserves the bank's InstParam envelopes as SF2 generators. For the music bank (all programs
`attack/decay/sustain = 127`, `hold = 0`, release varying):

| RBNK release byte | SF2 `releaseVolEnv` | time |
|---|---|---|
| 120 | -5361 tc | 45.3 ms |
| 121 | (not present) | 36.9 ms (geometric interpolation) |
| 122 | -6063 tc | 30.1 ms |
| 123 | -6561 tc | 22.6 ms |
| 124 | -7263 tc | 15.1 ms |
| 125 | -8463 tc | 7.48 ms |
| 126 | -9663 tc | 3.77 ms |
| 127 | -23361 tc | 1.31 ms |

`attack 127` is `attackVolEnv -11959` = **1.0 ms**, `decay 127` is `decayVolEnv -32768` = **no decay**, and
`sustain 127` is `sustainVolEnv 0 cB` = **full level**. The import now projects exactly that measured family into
a `HubAdsrLane` at each program change (core/src/codec/wii/wii_import.cpp, `rbnkMeasuredEnvelope`); any other byte
family keeps the engine's documented default and is counted in the report. Measured: the Shop music gets **12 ADSR
lane points** (one per program), sustain 1.0, program 1's release 45 ms, program 3's 1.3 ms; `tests/mm9_import`
pins it. The JAS2 time law for the *other* byte values is still not measured — no table is invented for them.

The SF2's preset zone also carries generator 16 = 700. Under the standard SF2 numbering that is
`reverbEffectsSend` = 70%; this file's numbering is non-standard (sampleID at 53 instead of 52, root key at 58), so
it could be the chorus send. It is the same constant on all 12 presets, so it reads as a converter default rather
than a value read from the game; it is **not** used as a reverb source parameter. The renderer's reverb is the
clean-room AX AUX room stand-in of docs/194 §194.13 (named in the engine report and Song Info), not that
constant.

### What is still different / not verified

- The MIDI's 48-division playback speed is not adopted as *the MIDI's* speed (see §197.14: the RSEQ default
  timebase is now 48, which makes our 58.0 s match the conversion's 58.0 s).
- The 12 MP3s in the DSi set are a different arrangement and are not used.

### Package 2f39552b (Shop conversion oracle + RBNK envelope lanes, 2026-11-14)

- `dist/8Cetra-2f39552b-win64.zip`, SHA256
  `54B98C53058C5E91EBEA391A155C4E99E048DEE5B021D7E11B9C07C721C61582` (40.7 MB, 71 entries). It supersedes
  `8ff95401` (the bank/archive fix is unchanged in it).
- Packaged Wii Shop, `--gc-song 4 --gc-engine-report`: `bank: RBNK at BRSAR+1045920 (12 programs, 5
  candidate(s))`, `archive: RWAR_006 is an exact fit for the bank's waves 0..9`, `RBNK envelope(s): 12 hub ADSR
  lane point(s) from the measured byte family ...`, `plan 1326 note(s) ... 1326/1326 planned note(s) resolve`.
- Tests: `tests/mm9_import.cpp` with `AKSEQ_WIISHOP_APP_DIR` — the Shop music's 1326/1326, bank/archive pair,
  10 waves, 5 looped-with-prefix, 12 ADSR lanes, sustain 1.0, release 45 ms / 1.3 ms, and the SE document's
  11/11 pair; the MM9 fixture import still passes (72 waves, 117/117 notes).


### Inspiration and credit: Jasper's custom BRSAR VGMTrans build

**Jasper's custom BRSAR-enabled VGMTrans build** was one of the inspirations for adding GameCube/Wii JAudio
support to 8Cetra. It is an acknowledgement of the idea, not of code: **no code from that build is used here.**
The Wii/GameCube codec in this project is written from the public JAudio format documentation named in
§197.1/§197.2 (the dusklight JAudio notes, JAMTools, libJAudio, BrawlLib and mrst's RSEQ reader) and measured
against the user's own decrypted archives; the About dialog's Acknowledgements paragraph names the build for the
same reason. If a later change ever copies any of its code, that paragraph and the file provenance comments must
say so explicitly — until then this is a credit, not a provenance claim.


---

## 197.14 The Shop music's speed and its PCM16 loops (user report, 2026-11-14)

The user, after the package that added the measured RBNK envelope lanes: *"wii shop is working (some samples are
not working properly and the speed is too fast but at least it's playing)"*. Two measured defects, both fixed.

### The speed: the timebase-less form defaults to 48, not 96

`SEQ_4`'s payload is `FE 0FFF` (track mask) followed directly by the `0x88` track table — no `0xB0` timebase
command (verified byte by byte: `scratch/gc/wiishop/rseq_preamble.py`). The decoder had taken "the JAudio default"
as 96 ticks per quarter, which played the document in 29.0 s. The user's own conversion of the same archive
(`WIPL_BGM_SHOP.mid`) is SMF division **48** with the same tick numbers and tempo **148**, i.e. **58.0 s**, and
the user's ear says ours was too fast. SSEQ, the NDS ancestor of RSEQ, defaults to 48 ticks per quarter. The
decoder now uses **48** for both timebase-less forms (core/src/codec/wii/rseq.cpp); MM9 and the FF4 documents
that state `0xB0 0x60` keep their explicit 96 (census: MM9 123/123 scanned bodies explicit 96, FF4 59 explicit
96 + 13 default, Shop 2/2 scanned default). Measured: the packaged transport now reads **0.00s/58.02s** where it
read 29.01 s.

### The samples: the PCM16 loop start carries a two-sample bias

The five looped waves of the selected archive (`RWAR_006`, all PCM16 44.1 kHz) stored loop starts
756/4668/3243/10782/2853. Measured on the decoded PCM, the wrap at the stored point jumps 15-29x a typical
sample step (for wave 4: |x[756] - x[1556]| = 7,400 against a median step of 259), while the wrap two samples
earlier is seamless (|x[754] - x[1556]| = 11). The user's SF2 conversion stores exactly those lower values
(754/4666/3241/10780/2851), so the field includes the PCM16 playback path's two-sample lookahead. The decoder
now subtracts 2 from a looped PCM16 wave's loop start (core/src/codec/wii/rbnk.cpp); ADPCM4 loops and one-shots
are unchanged (ADPCM4 is frame-based and its loop histories still match the MM9 WAV oracle).

The decoded PCM was also compared with the SF2's `smpl` chunk sample for sample
(`scratch/gc/wiishop/compare_samples.py`): the five **ADPCM4** one-shots are **bit-exact** (rms difference 0,
correlation 1.00000), and the five **PCM16** waves match after one leading sample — the source carries a
two-byte zero before the PCM16 data (the SF2 converter drops it; the SF2's loop points correspond to the
corrected values). The engine keeps reading from DATA+8, whose leading zero is inaudible and whose loop seam at
754 is the seamless one.

### What was checked and what it did NOT change

- The envelope lanes added in §197.13 are kept: an A/B render with and without them (58.0 s each,
  `scratch/gc/ref/wiishop_env.wav` / `wiishop_noenv.wav`) is 1.6 dB louder with the lanes and has **no** added
  clicks (0 sample-to-sample jumps over 0.20 full scale in either render; max jump 0.138 vs 0.131).
- All ten samples audition (the new shipped-binary check below): peaks 2,520-3,225, none silent.
- Tests: `mm9_rseq` pins the 48 default on a hand-built timebase-less preamble; `mm9_import` (with
  `AKSEQ_WIISHOP_APP_DIR`) pins the five corrected loop starts. MM9/FF4 fixtures still pass.


**Packaged (2026-11-14, HEAD `ddf06cef`):** `dist/8Cetra-ddf06cef-win64.zip` (SHA256
`A04CA8E680EC73380FC87294EAEE9FCE3545F907559435438EE6CE419E16842F`) is the first package carrying the 48
timebase Shop length (58.02 s), the PCM16 loop `-2` bias, the bare `.bms` open route and the clean-room AX AUX
room (docs/194 §194.13/§194.14); the packaged Shop import and the 1326/1326 draw were re-verified there.
`8Cetra-2f39552b-win64.zip` was pruned by the packager.

**Repackaged (2026-11-14, HEAD `25f9a5d2`):** `dist/8Cetra-25f9a5d2-win64.zip` (SHA256
`4CC75EC03BF1B0A61C8194E74A827631E8382BDF503249BA2EB11BA8A4355957`) supersedes `ddf06cef`; packaged Shop
verification with `--play`: `playing=1 tick=142/6870 0.00s/58.02s`, audition `playing=1 peak=3458`, and the
Samples-tab waveform draws (screenshot `scratch/gc/shots/kakariko-samples-waveform.png`).

**Repackaged with the fitted AUX room (2026-11-14, HEAD `0f5716af`):** `dist/8Cetra-0f5716af-win64.zip` (SHA256
`66CF73BEABDE91F6E84F01B94497B6ACA859BD2091D0EEF2625D31D1FD9E8ABF`) supersedes `a5f793f2`; packaged Shop
`--play` reads `playing=1 0.00s/58.02s`, the engine report prints the fitted room parameters, and the Samples-tab
audition stays dry (`peak=3110`).

**Repackaged (2026-11-14, HEAD `f05d89ab`):** `dist/8Cetra-f05d89ab-win64.zip` (SHA256
`62B6DF97D2A462F2A3A5A7F7ECC02F17A79B1995CDEBCECF277174F570648102`, 72 entries) supersedes `0f5716af`; packaged
Shop `--play` `playing=1 0.00s/58.02s`, dry audition `peak=3110`, and the package now carries the VGMTrans zlib
notice under `third-party`.

**Shared-engine follow-ups (2026-11-14):** the GC/Wii pool is now a 128-voice software pool (the hardware count is
unmeasured; 64 stole 55 voices in TP kakariko's dense half, 128 steals none at a demand of 111-118), and the AUX
send is per-track when the source states a reverb register (TP shop04: 5 send points, one each on tracks 1/2/3/8/9; the Wii Shop's
sequences state none and keep the uniform send). docs/194 §194.13 records the measurements and tests.

**Repackaged (2026-11-14, HEAD `a8e63ba0`):** `dist/8Cetra-a8e63ba0-win64.zip` (SHA256
`C8C0DC1D5882A4392423997AEBAB2F291795F38AE889C3533BE4D13922CE96EA`, 72 entries); packaged kakariko reports the
128-voice pool with 661/661 notes, shop04 reports its 5 per-track reverb sends, Shop `--play` reads
`playing=1 0.00s/58.02s`, dry audition `peak=3110`.

**Repackaged (2026-11-15, HEAD `eac819f2`):** `dist/8Cetra-eac819f2-win64.zip` (SHA256
`0DB7C2DE9BD409CDFF7BFF3AAF4E4BA11328393C611402A159764AAA2497F517`); packaged kakariko reports the 320-voice pool
and the AX AUX delay with per-track sends, Shop `--play` `playing=1 0.00s/58.02s`.

**Packaged (2026-11-15, HEAD `04ca4b81`):** `dist/8Cetra-04ca4b81-win64.zip` (SHA256
`ACAC7B9837E99AE2878E86062E699530C5775E5E73B024F432725D1AC0FED04D`). Verified: the per-song AUX effect flips the
engine report as intended (`gc/auxEffect/shop04.bms = room` -> `reverb (key 'shop04.bms')`, removed -> `delay
(key 'shop04.bms')`), gate_song_info 135/135, loc_catalog 14840/14840.

**Repackaged (2026-11-15, HEAD `9de3bfd7`):** `dist/8Cetra-9de3bfd7-win64.zip` (SHA256
`21AC59BDF62BE2CD885D3A661DFBB677F5A558F88326E7055611B3F64043D395`); packaged indoor.bms reports 292 notes /
19,561 ticks with loop ticks 430..19,630, and the Wii Shop still plays.

**Repackaged (2026-11-15, HEAD `e470c7f7`):** `dist/8Cetra-e470c7f7-win64.zip` (SHA256
`54B80D7EB502BF8171A3367AF9E513CCFF29434584568444CF3467FD148026A3`); packaged indoor.bms reports 292 notes /
loop 430..19630 / 10 pan points carried but not sounded (music is mono), and the Wii Shop plays.

**Repackaged (2026-11-15, HEAD `13436e72`):** `dist/8Cetra-13436e72-win64.zip` (SHA256
`B43EDC44731007560BAF2934CDA63EF37F09A8FA37C1989346B3206DD7589357`); the package renders every configured voice
(kakariko RMS -26.1 -> -19.2 dB) and indoor.bms still reports 292 notes / loop 430..19630; the Wii Shop plays.

**Repackaged (2026-11-15, AFC fix commit `a95f6589`):** `dist/8Cetra-baf22e3e-win64.zip` (SHA256
`BC9B4E93A158B471E348223D79D945F3116587EBA75F45C938C5A57CC1FE0F6B`) - streamed music rows (Japan PCM16 and
English AFC both load), AFC format-0 decode, howl extreme-ratio law, release x2, echo->room settings key,
silent-stub warning.

**Repackaged (2026-11-15, stream fixes):** `dist/8Cetra-9d8e9342-win64.zip` (SHA256
`FBD1373C2591345B0EAD57F7F3D4B1BA37884FAD8B1DFD008E91E9E5B05871CB`) - AFC continuous-history decode (no
block-boundary distortion, 0 clipped samples) and dry stream previews (no added echo, user-confirmed).

**Repackaged (2026-11-15, JAI v1 preview):** `dist/8Cetra-294ebe88-win64.zip` (SHA256
`450E89DBB28B774284D6761C90DD8C942652A63CF8CCDCAE5F7CED25CC0EDC9F`) - Wind Waker JAI v1 sequences preview from
the RVZ (93 songs), the ARAM pane follows a preview's engine, the stream rows (Collection, TP) still play, and
Twilight Princess' JAS2 catalogue (295 songs) loads unchanged.

**Repackaged (2026-11-15, JAI v1 preview + import):** `dist/8Cetra-b74eb63e-win64.zip` (SHA256
`5E9993317D83F87DA4CAD8FFFA47E10AB06FFB947C5AEA1D8B9685A903104D88`) - the Wind Waker (USA) RVZ's sequences
preview and import into the sequencer (baachan: JAI v1 bank label, 6 canonical tracks, 319 notes drawn, 172.77 s at
50 BPM, GC DSP engine); the Zelda Collection stream row still loads; Twilight Princess' JAS2 catalogue (295 songs,
1,357 notes) is unchanged. The build tree also carried other agents' uncommitted edits (their check-in rows were
active), so a rebuild from a clean HEAD is advisable for a release.

**Repackaged (2026-11-16, source-driven reverb):** `dist/8Cetra-090fb0f5-win64.zip` (SHA256
`3E346FB9E0138A480271DB3A3F873DD459DDE38BF729187D8A3F8A14704A2B08`) - JAI sample fix (bank ids by header id),
Wii/GC AUX room defaults, no-source-send = dry, room wet 0.30.

**Repackaged (2026-11-16, per-song reverb stand-in):** `dist/8Cetra-d1d0263c-win64.zip` (SHA256
`58BB6B00197C2D6EBC16F18CEEF7F20F67E4C901608FEEDCC2230255B3D9FFED`) - the Wii Shop's SEQ_4 carries no source
send, so an explicitly chosen room/delay now applies the 0.35 stand-in send; un-chosen songs stay dry (Mega Man 9).
