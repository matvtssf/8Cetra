# 228 — N64 USF: packed sequences and the runtime ALBank (Super Smash Bros. 64)

**Status: implemented and measured.** Round 2026-11-30. Sources: `core/src/codec/n64/n64_usf.cpp`
(`locatePackedCompactSequences`, `buildLoadedAlBank`), `core/include/akseq/codec/n64/n64_set.h`
(`compactBankPointers`), `ui/n64_preview.h` (folder merge), `tests/n64_usf.cpp`, `tests/n64_dispatch.cpp`,
`tests/n64_playback.cpp` section [6].

## 1. The block, as reported

Opening `smashbrosn64/` (47 `.miniusf` + `NUS-NALE-USA.usflib`) through the shipping route listed every
song and refused every one:

```
--n64-rom: NoSequence: the USF folder carries no extractable sequence (47 song(s) refused):
  skip: 06 Peach's Castle.miniusf: USF: compact-MIDI rip names sequence id 6
  (blob ordinal 6), without a standalone extractable sequence in sparse ROM/RDRAM
```

The folder was recognised, the ids were read, and the app then had no bytes to play — not a title gate.

## 2. What the container actually holds

Measured by parsing `NUS-NALE-USA.usflib` read-only (`scratch/smash_probe.py` family, not shipped):

* ROM: 199 sparse chunks, 1,198,524 B carried of a 0xC6B970 image; sequences occupy
  0xB2792C–0xB4E250, samples from 0xB54CE0 onward (634,632 B carried in 0xB4E000–0xC00000).
* **47 sequence headers**, exactly one per song, packed head-to-tail: at each, dword 0 = 0x44 (track 0
  starts after the 68-byte header), the other 15 track offsets ascend (or are 0), division = 0x1E0 (480)
  at +0x40, and the tracks end with `FF 2F`.
* The save state's RDRAM is a partial snapshot (96,152 non-zero bytes of 4 MiB): the resident `ALCSeq`
  at 0x9A1F0 has a complete header and track 0, but tracks 1..15 are zeros. That is why the old "live
  RDRAM ALCSeq" route produced no sequence.
* The driver's **loaded libultra ALBank** is in RDRAM at 0x4D930: `instCount` 43, flags 1, sampleRate
  32000, `percussion` = 0x80049D60 (a 25-sound drum kit), `inst[]` at +12 (43 pointers, ending at
  0x8004D918). Its wave tables point into the carried ROM (first wave base 0xBD4878, len 0x5A0) and name
  an inline `ALADPCMBook` (order 2, 4 predictors) and, for looped sounds, an `ALADPCMloop`.

### The id order

The id→blob order is the run order, and the corpus proves it without the game's table: the `length` tags
match the decoded one-pass lengths for songs that do not loop (Intro 78.51 s vs 1:17.123, Continue 7.12 s
vs 0:07, Practice 286.18 s vs 4:37.561) while looping stage songs decode to one pass (Peach's Castle
84.36 s vs the tag's 2:44.882, ~2 passes). The short-blob pattern agrees: ids 11–25 are the 0.5–1.6 KB
fanfares, ids 0–9 the 5–9 KB stage songs.

### The bank layout that was wrong first

libultra's `ALBank` is `{s16 instCount; u8 flags; u8 pad; s32 sampleRate; ALInstrument *percussion;
ALInstrument *inst[instCount]}` — the **percussion pointer sits between sampleRate and inst[]**. The first
reconstruction read `inst[]` from +8, so:

* the drum kit (0x49D60) became instrument 0;
* the nested-bank record at 0x472D0 became instrument 1 and was unparseable (soundCount 2304);
* every program played the next instrument's sample.

The first import therefore reported 37 articulations, 0.00 dB worst SNR, and a sparse render (loud 0–0.5 s,
silent 0.5–2.5 s). Reading percussion at +8 and `inst[]` from +12 gives 81 articulations, 19.73 dB worst
SNR, 81 non-silent native samples, and a continuous render.

## 3. The oracle A/B (the measurement that closed it)

The USF oracle (`scratch/n64/oracle/usf_oracle.py`, lazyusf with full RSP comparison) renders this set:
`01 Intro` at 32006 Hz, 3 s, peak 3628, RMS 478.5. Rendering the same song through our importer at the same
rate (`tests/n64_playback.cpp` section [6], `AKSEQ_SMASH_WAV` dumps the WAV) and comparing the two:

| measurement | before the layout fix | after |
|---|---|---|
| 20 ms envelope correlation (best lag) | 0.13 | **0.94** (-0.05 s) |
| chroma cosine (pitch content) | — | **0.998** |
| band-energy cosine (0–16 kHz) | 0.91 | **0.992** |
| our output RMS | 446 (with 1–2 s silent) | 1300 (continuous, ~2.7× the oracle) |
| worst bank SNR | 0.00 dB | 19.73 dB |

The residual is level, not assignment: our mix is ~8.7 dB louder than the oracle's at the same rate; the
family headroom for this rebuilt bank is 1.0 because no measured profile sets it. That is the one open
number, and it is a mix gain, not a sample choice.

## 4. What the implementation does

1. `locatePackedCompactSequences(rom)` finds the longest contiguous run of bare compact-MIDI headers
   (≥4 members; header shape, ascending offsets, plausible division, reachable `FF 2F`), sizes each blob
   by the next header (the last by its terminator), and returns them in ROM order.
2. In `resolveCompactOrGenericSelection`, the pinned selector id indexes that run; `sequenceOffset` /
   `expectedSize` are set, so `planSongImpl` reads the bytes from the sparse ROM and validates them through
   `decodeConkerSequence(..., Standard16)`.
3. `buildLoadedAlBank(rdram, rom)` locates the loaded ALBank (instCount/flags/pad/sampleRate/pointer table),
   walks instruments → sounds → envelope/keymap/wave → book/loop, and serializes a `'B1'` control blob with
   plain file offsets plus a 16-byte-aligned VADPCM sample blob copied from the ROM ranges each wave's
   `base` names. Percussion is serialized as its own record and its offset goes at bank +8.
4. `buildImageFromPlan` attaches the control as `N64BlobKind::ConkerControl` and the samples as
   `SampleBank`, and marks the image `compactBankPointers = 2` (PlainOffsetsDirect). `buildSetImage` and
   `parseSetImage` derive the same hint from the blob shape (Conker ABI + control + samples, no external
   `Soundfont`), so it survives the driver's re-parse of the image bytes.
5. `loadUsfSource` carries both blobs and the hint into the merged folder set (they were dropped there at
   first, which is why the folder still played bank-less after the single-song path worked).

## 5. Reproduce

```
# oracle reference (dev tool, never shipped)
python scratch\n64\oracle\usf_oracle.py render "smashbrosn64\NUS-NALE-USA.usflib" ^
  "smashbrosn64\01 Intro.miniusf" --seconds 3 --wav scratch\smash_oracle_intro.wav

# our render of the same song, same rate
$env:AKSEQ_N64_DIR = (Get-Location).Path
$env:AKSEQ_SMASH_WAV = (Join-Path (Get-Location) 'scratch\smash_ours_intro.wav')
build-ui\tests\n64_playback.exe

# gates
build-ui\tests\n64_usf.exe        # 47/47 extract, 81 articulations, Intro length
build-ui\tests\n64_dispatch.exe   # folder opens 47 rows, Peach's Castle imports with PCM
build-ui\tests\n64_playback.exe   # [6] audible + every native sample non-silent
```

## 6. Honest gaps

* `inst[0]` (RAM 0x472D0) is a nested `'B1'` bank record, not an ALInstrument; it is left null, so the
  program-0 uses are the unresolved remainder. Program 0 appears 17 times in Intro.
* Our mix is ~2.7× the oracle's RMS at the same rate; no headroom is applied to the rebuilt bank.
* The looping songs' USF `length` tags count several passes; the model keeps one pass plus loop markers.
* `scratch/smash_*.py` are read-only probes written this round; they are diagnostics, not product tools.
