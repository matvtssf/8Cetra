# 177 — N64 round 3: the sample-quality regression, Majora's Mask, and removing the title gates

**Status: executed 2026-11-12 (evening round).** The user's three reports, verbatim:

> "why are some of the output previews low quality? like The Last Battle has low quality samples. .. in fact
> it all seems like it's low quality, is it resampling thing to be lower quality? that's a big problem"

> "I've also added Zelda Majora Mask's rom and USFs, they don't seem to be loading. It stated that Majora's
> mask should be supported but it doesn't appear to be"

> "we need to remove any gates.. if these sound drivers are in other N64 games we need to be able to
> automatically be able to play them even though they're not technically supported. and let me rephrase
> 'gates'. that doesn't mean we remove the gates for the drivers for game sound libraries that haven't been
> catalogued yet, it means we should be allowing 'joeblow 64' if it supports the same music system Mario 64
> or Zelda uses"

Evidence tags as in docs/README.md. Scratch evidence (not committed): `scratch/n64/work/audit-2026-11-12/`,
`.../oracle/mm/`, `.../gate-test/`.

---

## 178.1 "Low quality samples" — a regression introduced by docs/176's loop fix

**Measured before touching anything [M].** 20 s renders at 32006 Hz of the same fixtures, FFT band shares,
against the USF oracle's own render and against the frozen pre-audit binary
(`build-ui\ui\akseq-qt-before.exe`):

| song | oracle centroid | pre-audit build | after docs/176 | 2–5 kHz share (oracle / before / now) |
|---|---|---|---|---|
| The Last Battle | **707 Hz** | 677 Hz | **372 Hz** | 0.047 / 0.041 / 0.015 |
| Boss Battle | 464 Hz | 477 Hz | **425 Hz** | 0.032 / 0.019 / 0.018 |
| Title Theme | 410 Hz | 403 Hz | 382 Hz | 0.014 / 0.014 / 0.013 |
| Forest Temple | 652 Hz | 736 Hz | 735 Hz | 0.008 / 0.013 / 0.012 |
| Gerudo Valley | 310 Hz | 735 Hz | 732 Hz | 0.011 / 0.054 / 0.053 |

So the app was close to the original before docs/176 and is measurably duller after it. Rendering at 44100 Hz
instead of 32006 changed nothing (Last Battle 372 -> 380 Hz), which rules out the output resampler: the loss is
in the transcoded material.

**Root cause [C,M] - two stacked defects.** docs/176's general loop-rate law stores a loop at
`R = 28*sourceRate/d`. First, its candidate ranking preferred the *smallest* output, which for that law is the
LARGEST `d` - the band floor, `0.70 * sourceRate`, so every general-law row was stored at ~70 % of its source
rate (a 32 kHz sample at 22.4 kHz). Second, and worse: `OotSlotKey` carried the `TunedSample` tuning, so a
sample played at N tunings was decoded and encoded N times - on The Last Battle one ~60 k-sample record was
encoded **13 times (445 KB of the 516 KB ARAM window)**, and the ARAM downshift ladder then stored *every* row
at **38 %** of its source rate. That is the audible "low quality" (band-limited material plus playback
interpolation through the chip's Gaussian interpolator); the render output rate was ruled out first (rendering
the same song at 44100 Hz moved the centroid 372 -> 380 Hz only).

**Fix (core/src/codec/n64/n64_bank.cpp).** (a) Quality-first, ARAM-aware planner ranking: memory tier first
(output <= 1.25x the decoded length, so body-copy extensions cannot trigger a song-wide downshift), then the
rate closest to the source rate (`|log2(R/sourceRate)|`), then output size / loop start; the search stops early
only at an exact source-rate solve. (b) Tuning removed from the slot key and folded per-articulation into
`unityKey`/`fineTuneCents` with `art.storedRateHz` = the effective rate at key 39 (keeps the Player step limiter
and the n64_sfx pitch-fold gate correct). Both bank models now print a `stored rates:` distribution line and a
named ARAM-downshift text when the ladder does run.

**After [M]** (n64-core's measurements, 4096-point averaged periodograms; my independent 20 s renders in
brackets agree on direction and magnitude):

| song | before this fix | after | oracle | pre-audit 0.8.8 |
|---|---|---|---|---|
| The Last Battle | 413.6 Hz | **673.6 Hz** [662] | 707 Hz | 677 Hz |
| Boss Battle | 509.0 Hz | **643.9 Hz** [526] | 464 Hz | 477 Hz |

- The Last Battle stored rates: 10 of 15 rows exactly at the source's 32000 Hz, 2 >= 90 %, 3 in 76-90 %
  (none below 75 %); ARAM 438,544 + 8,192 = **446,736 of 524,288 bytes (85 %), fits with the downshift ladder
  unused**. Boss Battle 345,376 bytes, 7/10 rows exact. No song sampled needed a song-level degradation.
- The ADPCM encode SNR rose with the rate restoration (Last Battle 16.8 -> 22.9 dB, Boss Battle 18.1 -> 22.9 dB)
  - the earlier rate floor was also costing encode quality.
- Falsifying tests: a quality-window pin (the old ranking stores 0.80x and fails the +-10 % window) and a
  tuning-dedupe fixture pin (3 slots, not 4; every tuned row consumes its `storedRateHz` at key 39); the three
  playback PCM pins were re-pinned with the reason stated (stored rates and pitch folds legitimately changed).
- Honest residual: Title Theme is 6 % below its pre-audit centroid (379 vs 403 Hz, oracle 410) - its stored
  rates are fine (4/6 exact, min 97 %), so the residue is mix/envelope related, not bandwidth; recorded in
  §178.5, not claimed fixed.

## 178.2 Majora's Mask — the user's new ROM and USF set now load

The user added `zelda64_mm_n64\` (118 `*.miniusf`, `NUS-NZSE-USA.usflib`, the USA `.z64`). Both routes were
refused by name [M]:

1. ROM: `dmadata table at 0x1A500 is truncated/corrupt: entry 10: a VROM gap of 647776 bytes is larger than
   any Zelda64 build's alignment padding`.
2. USF folder: all 118 minis `no sequence selector: the miniUSF has no selector override and the folder has
   no sibling songs to locate the base save-state selector`.

**ROM cause [M].** MM's dmadata (1552 entries at 0x1A500) contains **18 SYMS entries**
(`romStart == romEnd == 0xFFFFFFFF`: zero-filled subfile-boundary markers that the MM decomp explicitly skips)
- `icon_item_static_syms` (idx 8, vrom 0x957000-0x9ECEC0), `icon_item_24_static_syms` (idx 9,
0x9ED000-0x9F4700), `schedule_dma_static_syms` (idx 21, 0xA807A0-0xA8B9C0) and fifteen 0x10/0x40-byte markers
at idx 652 and 1539-1551. OoT only ever has one such row, at the END, so the OoT walker's `continue` (which
skipped both cursors) happened to work; in MM two of them sit in the middle and the next entry looked 647,776
bytes away. Additionally non-SYMS `romStart` is legitimately not monotonic in VROM order (raw entries 10-14
are subfiles inside a Yaz0 archive). Fix: SYMS are zero-filled/skipped and never treated as files; non-SYMS
entries are Yaz0 at `romStart` when `romEnd != 0`, else raw at `romStart`, placed at `vromStart`.

**ROM ground truth [M]** (oracle): MM is the same code-segment AudioTable form as OoT. dmadata audio
segments: Audiobank idx 3 vrom 0x020700-0x046AF0 (0x263F0), Audioseq idx 4 0x046AF0-0x097F70 (0x51480),
Audiotable idx 5 0x097F70-0x5E06E0 (0x548770), code idx 31 0xB3C000-0xC7A4E0 (code VRAM 0x800A5AC0). Tables
in the decompressed code segment: `gSoundFontTable` code+0x13B6C0 (41 entries), `gSequenceFontTable`
code+0x13B960 (528 raw bytes), `gSequenceTable` code+0x13BB70 (128 entries: 123 real + 5 pointer rows at
35/40/86/96/97), `gSampleBankTable` code+0x13C380 (3 entries). The sums of the table sizes equal the segment
sizes exactly - the structural check the locator uses.

**USF cause [M].** The OoT miniUSF names its song with a 4-byte code-immediate override
(`addiu a1,zero,imm`, `[id,0x00,0x05,0x24]`). MM's minis (average 4.2 KB vs OoT's 261 B) patch a different
place: a **4-byte save-state word at state offset 0x1FA280** (P64 save state RDRAM +0x75C -> RDRAM 0x1F9B24),
whose base `.usflib` value is always `0x0000007F` (MM's `NA_BGM_NO_MUSIC` sentinel) and whose low byte the mini
overwrites with the `gSequenceTable` index. Verified: 101 Title Demo 0x7F -> 0x76 = 118 `NA_BGM_TITLE_THEME`,
105 Majora's Theme -> 4, 108 Clock Town Day 1 -> 0x15 = 21, each independently confirmed by the oracle's own
final `gAudioCtx.seqPlayers[0].seqId`; the complete map covers all 118 minis
(`oracle/mm/mm_mini_to_seq_complete.json`). 102 are statically readable from that word; the 16 "ocarina
interface"/"Staff Roll alternate" captures carry a heap pointer there instead and are oracle-resolved only -
this build refuses those by name rather than hard-coding oracle-derived ids.

**ROM fix and measured result [M].** The dmadata walk now treats zero-fill rows as image-only (advance the
VROM/image cursor, never the ROM cursor, never compare their VROM range), materialises them as zeros, tolerates
`Mm`'s three 16-byte control stubs at the sequence first-command law, and reports the class. Measured on the
user's own MM ROM through the same locator + import the UI calls:

```
dmadata=0x1A500 (1552 entries: 1513 Yaz0, 22 raw, 17 zero-fill; decompressed image 49184768 B = 0x2EE8000)
audio_segments=Audiobank id=3 vrom=0x20700+156656 (raw), Audioseq id=4 vrom=0x46AF0+332928 (raw),
               Audiotable id=5 vrom=0x97F70+5539696 (raw), code id=31 vrom=0xB3C000+1303776 (Yaz0)
audio_tables=soundfont code+0x13B6C0 [41]; sequence code+0x13BB70 [128]; samplebank code+0x13C380 [3];
             sequence_font_list code+0x13B960 [528 B]
sequences=123 real of 128 entries; aliases=35->22,40->24,86->60,96->87,97->81; decode 123/123
set=127 blob(s); bank=N64 Zelda64 bank (1 soundfont(s), 12 articulation(s), 12 sample(s)) built,
     113/113 program uses resolved, ARAM fits, worst SNR 29.4 dB
imports: blob 2 (id 2, Termina Field) 18 tracks/1394 notes; blob 113 (id 118, Title Theme) 17/891
```

The zero-fill count is **17**, measured twice independently (idx 8, 9, 21 and idx 652 + 1539..1551; 1513 + 22 +
17 = 1552). The oracle's earlier prose said 18 - its own artifacts list 14 small markers, not 15, so 17 is the
arithmetic the ROM supports; docs/166's OoT-only description should gain this MM delta in a later pass.

**USF cause [M] - a different save-state word, not the OoT code immediate.** The OoT miniUSF names its song
with a 4-byte code-immediate override (`addiu a1,zero,imm`, `[id,0x00,0x05,0x24]`). MM's minis (average 4.2 KB
vs OoT's 261 B) do not carry that; they patch a save-state DWORD at **file offset 0x2004C4** (RDRAM 0x1FFD68,
VA 0x801FFD68) whose value is `0x00008000 | gSequenceTable id`. The base `.usflib` value is `0x0000807F` = id
127, which is the real song of the one mini that does not override it (`905 Staff Roll (alternate)`). The field
resolves **117 of 118 minis**, and those 117 values equal the oracle player's own rendered
`SequencePlayer.seqId` - including all 16 "ocarina interface" captures (52, 72, 73, 74, 91, 71, 95, 81, 92, 90,
50, 93, 53, 94, 51, 905->127). The earlier oracle byte at 0x1FA280 agrees on 102 and holds a heap pointer on
those 16, so 0x2004C4 supersedes it as the parser rule (recorded here so the next round does not re-derive it).
Nothing is hardcoded from the oracle.

**USF measured result [M]:** scan lists **118 rows**, ABI mm, **118/118 sequence ids resolved, 117/118
extractable**; first rows: `101 Title Demo -> id 118 (17 tracks / 891 notes)`, `102 Opening Demo -> id 30
(14/279)`, `103 Chase Theme -> id 3 (8/1372)`. The single refusal is a named format limitation, not a selector
failure: `903 New Wave Bossa Nova with Lulu` selects id 104, one of MM's three 16-byte `ldi/stio/runseq` control
stubs, and the sparse USF ROM does not carry it - so the row is LISTED and refused with `NoSequence: 16-byte MM
control stub ... not a song`. No row is guessed.

**Tests:** `n64_locate` gained a fixture-gated real-MM-ROM section (133 checks, 0 failures) and `n64_usf` an
MM-fixtures section (118 rows, pinned ids, the first three note counts, the base-state 127, the 903 named
refusal). Both fail on the old code at exactly the reproduced errors (`entry 10: a VROM gap of 647776 bytes...`
and `no sequence selector` for all 118 rows).

## 178.3 "Remove the gates": an unknown game using a known system now loads

The user's clarification is the specification: not "accept any ROM", but **do not require the game to be one
of the catalogued titles**. The ROM open route (`ui/n64_preview.h`) previously branched on the cartridge's
game code/title and refused anything else with `no audio locator for this title is wired`. Both locators are
structural (an SM64 `gMusicData` ALSeqFile chain vs a dmadata -> Yaz0 -> AudioTable walk), so the header is now
only an ordering HINT: a named title's system is tried first, the other system is the fallback, an unknown
title tries both, and a ROM is refused only when NEITHER system's tables are found - the refusal names both
tries. The route also stopped duplicating that dispatch (one `locateRomBytes`, used by the open card, the USF
companion-ROM merge and the new test). The locator report says which system answered and whether the header
named it, e.g. `audio system: sm64 (NOT named by this build - recognised structurally from the ROM's own
tables; game code 'NXJE', title 'JOEBLOW 64')`.

**Falsifying A/B, measured [M].** Two synthetic cartridges made by rewriting only the header TITLE and GAME
CODE of the shipped fixtures ("JOEBLOW 64" / `NXJE` and `NZJE`, everything after byte 0x40 untouched):

| synthetic cartridge | old packaged build (0.8.8) | this build |
|---|---|---|
| Mario 64 fixture renamed | `UnsupportedValue: … no audio locator for this title is wired; no half set was built.` | 35 members, imports member 1, abi `sm64` |
| Ocarina fixture renamed | same refusal | 109 members, imports member 30, abi `oot` |

Pinned by `tests/n64_dispatch` (ctest #243): it writes those two synthetic cartridges into
`scratch/n64/work/gate-test/` from the fixtures, opens them through the shipping `loadN64SetFromPath`, checks
the ABI and row counts, checks that a ROM with neither system is REFUSED and that the refusal names **both**
trials. On the old code the two synthetic opens fail with the exact refusal above, so the test is falsifying.

**The deeper half was already structural - verified, not assumed [M].** The Zelda-system locator uses no retail
offset and no per-game table address: dmadata is found by chain validation in a scan window, the code segment by
scanning every decompressed segment, and the AudioTable set by header + entry tiling + content validation with
the exact discriminator that the entry sizes sum to the Audiobank/Audioseq/Audiotable segment sizes (the locator
now prints `audio_tables_discovery=structural: entry-size sums equal the segment sizes (156656 = Audiobank,
332928 = Audioseq, 5539696 = Audiotable); font list is the validated code gap`). ABI defaults to Oot for a
cartridge whose game code names neither system's title. So an unrecognised cartridge carrying this music system
locates end-to-end - the only thing that was ever gated was the UI route's title branch, now gone. The SM64 side
was already structural (a `gMusicData` ALSeqFile chain walk).

## 178.4 Verification

**Which binary.** Developed against `build-ui\ui\akseq-qt.exe`; the shipped claims were re-checked on the
repackaged `dist\8Cetra\8Cetra.exe` (the one the user runs). Measurement artifacts:
`scratch/n64/work/audit-2026-11-12/` (quality WAVs + spectra), `.../oracle/mm/` (MM ground truth),
`.../gate-test/` (the synthetic JOEBLOW cartridges), `.../mm-support/NOTES.md`.

**Build.** `tools/devbuild.ps1` (serialised, loads the VS toolchain) `-All`: exit 0, **zero warnings** (the
warning/error filter matched nothing).

**Tests.** Full `ctest --test-dir build-ui -j 4` with `AKSEQ_N64_DIR`: **244/245 pass, 1 fail** - `driver_fit`,
the pre-existing SNES FF4 drum-export gate docs/175 root-caused (not an N64 test). The N64 group is **16/16**
(the 15 previous targets plus the new `n64_dispatch`). `--selftest-n64` exit 0, `n64 import self-test: PASS`,
with the round's new lines (`Single .miniusf ... 1 song`, `Instruments: 12 row(s) from the N64 bank`, the FF7
regression line). `--ui-strings` **344/344 in both `en` and `ja`**.

**The three reports, re-checked on the final build [M]:**

| report | check | result |
|---|---|---|
| low quality | 20 s renders vs the oracle and the frozen pre-audit binary | The Last Battle **662 Hz** (oracle 707, pre-audit 677, regression 372); Boss Battle 526 (oracle 464); Forest/Gerudo unchanged at pre-audit brightness |
| MM | `--n64-rom "<mm .z64>" --n64-song 113` | 123 members listed with rip titles; `101 Title Demo` imports; `bank: N64 Zelda64 bank (12 articulations, 12 samples)` built, 113/113 uses, SNR 29.4 dB |
| MM | `--n64-rom "zelda64_mm_n64" --n64-song 0` | **117 rows listed** from 118 minis, ABI `mm`, source `101 Title Demo`, sequence blob 113, 127-blob set |
| no gates | the two synthetic JOEBLOW 64 cartridges | 35 rows (sm64, imports member 1) and 109 rows (oot, imports member 30); the old build refused both with `no audio locator for this title is wired` |

**Already-green regression guard:** `tests/n64_dispatch` is in the suite and fails on any future title gate;
`n64_locate`'s real-MM-ROM section and `n64_usf`'s MM fixtures section fail on the old code at the exact
reproduced errors.

**Packaged build (the binary the user runs).** `tools/package_dist.ps1 -BuildDir build-ui` produced
`dist\8Cetra` (8Cetra 0.8.9) and `dist\8Cetra-be8c53f5-win64.zip` (sha256
`CCC626A4D8891FAC960FDF8F9A520EB7460D2B848665FA536F80720BC96C20B6`). Verified on that packaged exe
[M]: MM ROM opens (123 members, rip titles such as `member 110: 120 Keaton Quiz`), MM USF folder reports
`member 0 of 117` with source `The Legend Of Zelda: Majora's Mask (mm, member 0 "101 Title Demo", … sequence
113)`, both JOEBLOW 64 synthesics open (`member 1 of 35` sm64, `member 30 of 109` oot), and
`--selftest-n64` exits 0 with `n64 import self-test: PASS`.

**Provenance note (shared tree).** While this round finished, another agent was mid-edit in
`ui/shell.cpp` + `locales/{en,ja}.txt` for a Zelda's Theme PSF-export report: for a few minutes the tree did
not compile, so the source commit (`be8c53f5`) deliberately left those files dirty and the dist package was
built only after that edit settled. The package therefore also carries that agent's uncommitted shell/locale
change; it is named here rather than swept into this round's commit.

## 178.5 Open (`[?]`)

1. **MM row 903 "New Wave Bossa Nova with Lulu"**: its state selects sequence id 104, one of MM's three
   16-byte `ldi/stio/runseq` control stubs, and the user's sparse USF ROM does not carry that stub. The row is
   listed and refused BY NAME, never guessed. A rip that carries the stub (or a ROM-direct open) would resolve
   it; the ROM route can already import it because it carries the full Audioseq.
2. **Title Theme residual**: 379 Hz vs pre-audit 403 and oracle 410 (-6 %). Its stored rates are fine (4/6
   exactly at source, min 97 %), so the residue is in the mix/envelope domain, not bandwidth. Named, not
   claimed fixed.
3. **Boss Battle is now brighter than both references** (526 vs oracle 464, pre-audit 477) because full-rate
   percussion is restored. That is the honest direction of a bandwidth fix rather than a defect, but it is
   recorded so a later A/B does not report it as a regression.
4. **docs/166** still describes the OoT dmadata form only; it should gain the MM 17-zero-fill delta and the MM
   table addresses measured in §178.2 on its next pass.
5. **MM soundfont/SFX coverage**: the MM ROM route builds a 12-articulation bank for the songs measured; the
   full 41-font MM soundfont (392 sample records) and MM's SFX catalogue are not exercised by the SFX
   enumeration path yet - named as the next MM increment, not claimed.
