# 171 — N64 user-report round: USF sets, the wrong-sample fixes, and the engine's own reverb

**Status:** implemented 2026-11-10; issues 1 and 3 complete, issue 2 complete in its measured scope
with one open level defect recorded below. This document is the round's record: what the user
reported, what was measured, what changed, and what is honest to still call open.

The user's three reports, verbatim:

1. *"Loading a folder full of miniUSFs does not load the music"*
2. *"Loading an N64 rom does not load the song list, it opens music that looks like there's sequence
   data but the samples are wrong, and when I go to the song list after the fact, no song plays."*
3. *"We should be trying to do a software simulation of the reverb these music systems use, which
   means you'll have to look at the decompiled source code and do a cleanroom remake of it."*

---

## 171.1 Issue 1 — a folder of miniUSFs is one source (USF/miniUSF input)

**Format, measured.** `Mario64N64\` and `Zelda64N64\` are USF set rips: a `PSF!` container with
version byte `0x21` whose reserved area is two SR64 sparse sections — a **sparse ROM image** (only the
address ranges the running game read, stored as byte-swapped dwords) and a **Project64 v1.4 save
state**. Each song is one `.miniusf`; the folder ships one shared `.usflib`. A miniUSF's own save
state is a one-patch override of the library state: the MIPS immediate of the sequence-play call,
i.e. the game's sequence-table id. Evidence: `scratch/n64/work/usf/NOTES.md`,
`scratch/n64/work/usf/registry.json` (38 SM64 ids, 109 OoT ids incl. `seq_name`/`seq_asset`).

**Mapped onto this build's pipeline.** `core/src/codec/n64/n64_usf.cpp` (new) reads a miniUSF and its
library and builds the same `N64SetImage` the extracted-directory loader and the ROM locator produce,
so `importN64Set` and the registered `n64` driver consume it unchanged. The recovered sequence bytes
are validated by decoding (N1 walker); a song whose bytes the sparse ROM did not carry is refused by
name — measured: OoT *Kokiri Forest* (`NA_BGM_KOKIRI_FOREST`, id 60) has 0 of its 3,984 bytes in
the local USF and is `NoSequence`, never zero-filled. Public API: `scanUsfFolder`, `inspectUsfSong`,
`buildUsfSet` (`core/include/akseq/codec/n64/n64_usf.h`).

**The app route.** `ui/n64_preview.h` treats a USF file or folder as its own source kind: the folder
is scanned, and the Songs tab lists the rip's tracks in its own order with the **real titles from the
USF tags** (the long-standing "sequence_XX" placeholder disappears for USF users). Because a USF
deliberately omits most soundfont/sample payload ranges, a folder that also contains the game's own
ROM (the shipped fixtures do) uses the ROM locator's **table-aligned** set as the document set —
AudioTables with the sequence table's own indices and `gBankSetsData`, Soundfont, SampleBank — while
the USF catalogue contributes the titles and order. Rows whose sequence-table entry the ROM carries
open through the ordinary N64 import; a song that differs only by save-state patch shares its
sequence and the report says so. Without a companion ROM the sequences still import and the bank
degrades with the importer's existing named line.

**Measured, real fixtures (user data, read-only):**

| set | rows | member 1 | bank |
|---|---|---|---|
| `Mario64N64\` | 38 titles | `02 Title Theme` → sequence 2 | 82/82 program uses, 20 articulations / 20 samples, 190,064 PSX bytes |
| `Zelda64N64\` | 108 titles (Kokiri refused by name) | `02 Enter Ganondorf` → sequence 35 | 52/52 uses, 13 articulations / 13 samples, 486,960 PSX bytes |

`n64_usf` gate: 37 synthetic checks (exit 3 SKIP without fixtures) and 75 checks PASS with
`AKSEQ_N64_DIR`; the OoT index law (ids 2–86 ordinal == id; ids 88–108 ordinal == id−1; id 87 is the
table's pointer entry, alias followed to blob 40) is pinned there.

Spot-check of the SM64 set: Title Theme sequence bytes cross-checked against the user's `.z64`
`gMusicData`; Title Theme opens with 23 tracks / 4,008 notes and a working preview (Songs-tab
screenshot inspected 2026-11-10).

---

## 171.2 Issue 2 — the wrong samples, the missing song list, and the dead list rows

Three independent defects, each measured before its fix.

### (a) No `0xA1 ProgramChange` was ever emitted

The import mapped notes, volume, pan and tempo but never selected an instrument, so every note played
the bank's default articulation. Fixed in the bank→mapper hand-off: the collectors now return one
`N64ProgramUseSite` per usable-key note and both bank phases hand `sites` + `modelProgram` to the
mapper, which emits `0xA1` at a note's tick whenever the program changes (key splits and drums each
carry their own; drums at `kPercussionProgramBase + index`). Unresolved notes keep the previous
program and are counted. Real ROM: sequence 1 bakes 16 A1 (was 0), sequence 2 (Title Theme) 708 →
716 after the fallback below. `importN64SequenceOnly` and the degraded Zelda64 bank still emit none.

### (b) The loop plan dropped program uses outright

39 of Title Theme's 82 program uses were refused because a long loop body could not be placed on the
PSX 28-sample grid inside its rate band, so 564 of 4,008 notes had no resolved use and kept the
previous program (the audible "wrong samples"). The bank builder now climbs a fallback ladder
(docs/167 §167.5.5): exact grid → block-grid snap with the pitch residual folded into `fineTuneCents`
(accepted at ≤100 cents) → one-shot with the loop dropped and named. A fallback never drops a use.

Real ROM before → after (`psfinfo --n64-import`):

| song | uses resolved | notes without a use | loop fallback | worst loop residual | SNR line |
|---|---|---|---|---|---|
| seq 1 | 30/35 → **35/35** | 9/76 → **0** | 5 rows | 13 cents | sentinel → **19.9 dB measured** |
| seq 2 Title Theme | 43/82 → **82/82** | 564/4008 → **0** | 39 rows | 27 cents | sentinel → **19.8 dB measured** |

The old `worst SNR 0.0 dB` was a >100 dB sentinel, not a broken sample; it now prints a measured value
or `>100 dB`, and its disappearance is the independent confirmation.

### (c) The Song List could not play an N64 row, and opening a ROM did not show it

`previewPlaySong` had no N64 branch, so a single click on a Songs-tab row fell through to the
folder-file preview whose row number names a different file — silence. The N64 branch now imports the
row through `importN64SetSong` (music) or `decodeN64SoundEffect` (effects) and auditions it in a
sandbox Player carrying the imported bank, exactly the twin of `openN64Song`. The shared adoption body
`loadN64ImportedSong` now brings the Songs tab to the front after any N64 load, with the active member
highlighted. Measured: `--n64-rom <ROM> --n64-song 1 --preview-song 2` prints `previewSong 2: playing`
and `channelMeters previewing=1 feeds=144 moving=9 ... PASS`; the Songs-tab screenshot shows the list
with the active row.

### (d) Open defect found, not applied — the Player's volume-unity halving

A measured level audit (evidence: `scratch/n64/work/levelcheck/NOTES.md`) found the N64 render is
~14 dB quieter than the USF oracle. Timbre now matches (spectral centroid 1,335 Hz vs oracle 1,272;
>2 kHz energy share 0.220 vs 0.220), and the model chain is correct, but `core/src/play/player.cpp`
uses `kVolumeUnity = 0x3FFF` — the **register** word — as the chip's **internal** volume level. The
chip's internal unity is twice that (`VoiceVolume::fromRegister` doubles the 15-bit field;
`kUnity = 32766` is pinned by `tests/spu_gauss.cpp`). Result: −6.02 dB per voice plus −6.02 dB main
volume = **−12.04 dB for every source and driver**. A scratch patch to `0x7FFE` raised the N64 render
+12.05 dB and closed the oracle gap to 1.8 dB RMS. This is a global playback change with amplitude
pins to rebaseline, so it is recorded here rather than slipped into this round; it is the next
playback increment.

Attack is *not* an envelope defect: an isolated-note harness reproduced the articulation's
`measurePsxEnvelope` exactly (sustain 0.875, attack 10–90 % 6.19 ms of a 7.76 ms full attack), with no
sequence-ADSR override and no loop-start fade-in. The residual transient-character difference is a
scale-invariant percussion question (`[?]`: drum-row A8 velocity vs the source short-note table).

---

## 171.3 Issue 3 — a cleanroom simulation of the N64 engines' own reverb

`core/src/play/n64_reverb.cpp` re-implements the two engines' reverb bus in software, from behaviour
references — no source copied:

* **Both engines:** one stereo feedback delay line. Per update: tap the ring; add `tap * outputGain`
  to the dry; the stored tail is `tap * feedbackGain` plus these sends; Zelda64 leaks across channels
  with signed Q15 gains and applies an 8-tap low-pass FIR in the feedback path. The RSP
  `A_MIXER` law (`dst += (src * gain) >> 15`) is why the engine's `0x8000 + x` means ×x/32768, hence
  SM64 `reverbGain/32768` and OoT `decayRatio/32768` are per-pass multiplicands.
* **SM64 (17 session presets):** windows `0x0800`–`0x1000` at 32000/27000, gains
  `0x2FFF/0x37FF/0x3FFF/0x47FF/0x4FFF`; default preset 0 = 3,072 samples at 32 kHz, gain `0x2FFF`.
* **Zelda64 (`sReverbSettings` 13 rows, `gAudioSpecs[18]`):** default unit 3,072 samples @32 kHz,
  decay 3/8/pass, volume `0x7FFF`; 12 scene units with windows 2,048–5,120, decays up to `0x6800`,
  signed leaks including `0xD000`, low-pass rows 4/6/7/10/11. Two units are independent.
  Behaviour references: oot `src/audio/internal/synthesis.c` (`AudioSynth_DoOneAudioUpdate`,
  `_LeakReverb`, `_FilterReverb`), `heap.c`, `data.c` `gLowPassFilterData`, `session_config.c`;
  sm64 `src/audio/synthesis.c` (`synthesis_do_one_audio_update`, ring read/decay/save), `heap.c`,
  `data.c` `gAudioSessionPresets`; the HLE mixer/filter semantics were cross-checked in
  `scratch/n64/oracle`.
  Approximations are named in the header: float state instead of RSP integer saturation/rounding;
  the 4-tap resampler not reproduced (delay time and per-pass decay preserved by rate-scaling the
  ring); the OoT `downsampleRate = 2` folded into the ring length; Zelda's second-ring branches (zero
  in retail rows) and SM64's runtime gain fade (setter provided) not modelled.

**Playback integration.** `PlayerOptions` gains `useN64Reverb` / `n64ReverbSystem` /
`n64ReverbPreset`; the Player allocates one unit and its per-chunk branch feeds the **same wet-send
bus** the PSX path uses (the `0xC2`/`0xC3` EON summary) through `N64Reverb::process`, scaled by the
song's own send amount (the model's `0xEA` depth / full wet), preserving solo/bypass semantics. The
shell derives the system from the set's ABI for both the session load and the Songs-tab preview, so a
row and the opened song use the same room; non-N64 sessions are byte-identical. `psfinfo --n64-render`
selects the same unit so a WAV audition matches the app.

**Verification.** `tests/n64_playback.cpp` fixture-free section [6]: with a `0xC2`/`0xEA` send the N64
render differs from the PSX-preset render and is non-silent; SM64 vs Zelda64 tails differ; repeats are
bit-identical; with **no** send the N64 render is bit-identical to the PSX path (the send bus is the
unit's input — nothing invents wet). Module gate: `n64_reverb` 67 checks (preset pins, echo timing at
32k/48k, Q15 decay law, leak signs, filter impulse response, pinned reference vector, full-catalogue
stability/tail sweep, determinism). Real renders after the fixes: Title Theme peak −19.1 dBFS /
RMS −33.9 dBFS with the N64 reverb bus (level defect above); OoT sequence 3 and SM64 sequence 1
checksums re-pinned in `n64_playback` (116 checks PASS with fixtures).

Reverb is now a real implementation of the source console, not a PSX preset: the import no longer
needs `targetReverbType` to make an N64 send audible, and the source's own send amount drives the
source's own unit.

---

## 171.4 Verification and commits

Commits in this round (HEAD at writing: `110097ea`, all pushed):

* `eb61f7d7` — 0xA1 program-change bake (n64_import, 520/0; n64_bank 336/0 at that point).
* `dd311525` — loop-plan fallback ladder + measured SNR text (n64_bank 361/0, n64_import 520/0).
* `e3b8e23e` — cleanroom reverb module + n64_reverb target (67 checks).
* `cdea4800` — reverb into Player/Playback/shell + fixture-free section [6] + re-pinned real renders
  (n64_playback 116/0).
* `3321847f` — `psfinfo --n64-render` hears the N64 reverb.
* `2ab1d122` — N64 Songs-tab preview branch + Songs tab surfaced on open.
* `ead8ed77` — USF/miniUSF codec + app route + CMake + tests (n64_usf 37 synthetic / 75 fixture).
* `110097ea` — locale catalogue fix after removing the dead `status.usf.player` key.

Full gate at writing: `ctest --test-dir build-ui -j 4` with `AKSEQ_N64_DIR` set = 238 tests,
**237 pass, 1 fail (`streamed_samples`)** — that failure is another concurrent session's in-flight
edit to `tests/streamed_samples.cpp`, not this round's code; `loc_catalog` passes (14,426 checks).
`--ui-strings` 346/346. The shipped release has not been rebuilt at writing: repackage after the
`streamed_samples` tree settles.

## 171.5 Open items (`[?]`)

1. **Volume unity** (§171.2d): −12.04 dB globally, measured and fix identified; needs its own
   increment because it rebaselines every absolute-amplitude check.
2. **Drum velocity / attack character**: onset-jump ratio ours 7.7 vs oracle 16.2, scale-invariant;
   check drum-row A8 against the source's percussion velocity/short-note-table value.
3. **OoT Kokiri Forest USF**: 0/3,984 sequence bytes in the local sparse ROM; the bytes exist in the
   base save-state RDRAM cache (`0x1C0BD0`) per the parser's research notes — a cache-address
   resolver would reach 109/109 later.
4. **Majora's Mask**: structurally supported by the USF parser and the Zelda64 locator; no MM fixture
   exists locally, so untested.
5. **USF without a companion ROM**: sequences import; the bank degrades by name because the sparse
   ROM omits the soundfont/sample ranges (the save state's audio cache is the later source).
6. **Loop-pair emission (G6/N3)** and **model 110.3 s vs USF tag 3:41** (tempo/decode) remain from
   the earlier round's report.
7. The round's user-facing verification used the dev binary plus the shipping loader routes
   (`--n64-rom`, `--preview-song`, `--selftest-n64`); the `dist\8Cetra\8Cetra.exe` package must be
   rebuilt to carry these fixes to the user (AGENTS §5).
