# 125 — FF7 on a PlayStation disc image: the reader, the music, the sound effects

**Status: implemented and verified this round (2026-10-22), against synthetic discs built from the
gitignored `FF7PSF/` fixture. No retail ISO exists in this workspace; §125.7 states exactly what a real
disc would add and §125.8 what is not proved yet.**

This document is the evidence and method for the FF7 half of `docs/124` (W4, `codec::psx::ff7_iso`).
It exists because the round's claims are of a kind that is easy to state and hard to prove: "the disc is
identified", "the music is found", "the sound effects are found", "the playback is the same". Each of
those is pinned by a test, and this page records what was measured and where.

## 125.1 The contract

`core/include/akseq/codec/psx/ff7_iso.h` — `probeFf7Disc`, `scanFf7Disc`, `decodeFf7DiscSong`,
`ff7MusicTitles`. The shell's ISO route already calls exactly these three functions
(`ui/shell.cpp`, `openIsoDisc`/`openIsoSong`/`openIsoRowForCheck`), and the ISO rows are ordinary
`collection::CatalogSong` rows for the two-tab Song List (`docs/124` D2/D3).

The implementation is one translation unit, `core/src/codec/psx/ff7_iso.cpp` (~1,650 lines). It added no
new source file, so `core/CMakeLists.txt` (owned by the Lead this round) needed no entry beyond the
`src/codec/psx/ff7_iso.cpp` line it already had.

## 125.2 The disc image reader

Three input forms, resolved by the file's own content rather than its extension:

* `.iso` — 2048-byte user-data sectors; the primary volume descriptor is checked at LBA 16.
* raw `.bin`/`.img` — 2352-byte sectors, Mode 1 (`user data at +16`) and Mode 2 Form 1 (`+24` after the
  8-byte subheader). Both are detected by looking for `CD001` at LBA 16 in each form, so a mislabelled
  file still reads and a non-image is refused.
* `.cue` — the first **data** track, skipping earlier audio tracks: `MODE1/2352`, `MODE2/2352`,
  `MODE1/2048`, `MODE2/2048`, its `FILE` (quoted or bare, resolved relative to the cue) and `INDEX 01`
  MSF, which becomes the track base offset. Other track types are a named refusal.

The ISO9660 walk reads the PVD's root directory record and recurses by directory-record extents. Records
are decoded to both-endian extents and sizes, the `;1` version suffix and a trailing `.` are stripped, and
paths are upper-cased, so a lookup by the game's own path is stable across mastering tools. Bounds exist
because a crafted image must not be expensive: max 20 000 files, depth 8, 16 MB per directory, no
multi-extent guessing. Raw-sector reads resolve the sector header every time (a raw file's data is not
contiguous), so the same extent arithmetic is used for every form.

`SYSTEM.CNF`'s `BOOT=cdrom:\SCUS_941.63;1` is read as cheap identification evidence (reported as
`bootExecutable`). FF7 does not store a disc number in `SYSTEM.CNF`, so the scan reports the volume label
and the boot program and does not invent a disc number.

## 125.3 FF7 identification, from the disc's own content

A disc is FF7 when its **`SOUND/` data agrees with itself**, not when it is named "FF7":

* `SOUND/INSTR.ALL` starts with the AKAO sample-collection header (`u32 SPU destination`,
  `u32 sample bytes`, 8 unknown bytes) and its body fits the file; the measured retail values are
  destination `0x1010`, 483 216 sample bytes, in a 483 328-byte file.
* `SOUND/INSTR.DAT` carries 93 64-byte articulation records, and its FIRST record's SPU start address
  equals the collection's SPU destination (`0x1010`). That agreement is the identification: two
  independently-located halves of the format naming the same address.
* `SOUND/INSTR2.ALL`/`INSTR2.DAT` are the second collection (One-Winged Angel's choir), optional for
  identification, validated the same way when present (destination `0x38560`).
* `SOUND/EFFECT.ALL` (the sound effects, §125.6) is read when present.

A disc with a valid ISO9660 volume but missing/inconsistent SOUND data is a structured
`Code::BadSignature` refusal whose detail names the missing evidence (`SOUND/INSTR.ALL`,
`SOUND/INSTR.DAT`, or the address disagreement). A file that is not an ISO9660 image gets its own
refusal naming the missing volume descriptor, and an absent file is `Code::Io`. There is no silent empty
list.

`probeFf7Disc` does all of that without walking module files: a probe of the synthetic disc reports the
volume label, boot program, all four INSTR sizes and `EFFECT.ALL`'s size, and **zero songs**.

## 125.4 Music discovery: the carriers, and why scanning the files is not enough

FF7's AKAO sequences are embedded in the game's modules (ff7-flat-wiki, `FF7/PSX/Sound/AKAO_sequence`:
"the sequence data can be found in all FF7 game modules: Field, Battle, Worldmap and in minigames"; the
five `*.SND` files are raw AKAO). On a retail disc the big modules are **not** raw bytes:

* `FIELD/FIELD.BIN`, `BATTLE/BATTLE.X`, `WORLD/WORLD.BIN`, `MINI/*.BIN`, ... are an **8-byte header
  followed by a gzip stream**. The ff7-decomp project's own disc extraction is exactly
  `tail --bytes=+9 "$<" | gzip -cd` for those files (`Makefile`, `DEC_FILES`/`OVL_US`), which is the
  evidence for the 8-byte prefix and the compression.
* The per-field `.DAT` files use FF7's **LZSS** (ffrtt wiki, "FF7/LZSS format"): `u32 uncompressed size`,
  then control bytes (LSB-first, 1 = literal, 0 = 12-bit ring reference, length = low nibble + 3, 4 KiB
  ring pre-positioned at 0xFEE), including the format's two documented edge cases (references before the
  output start read zeros; overlapping runs repeat).

So the scan does not scan "the files" only: it scans each file's own bytes and, when the file is a
compressed carrier, the decompressed payload — an 8-byte-header gzip stream, a bare gzip stream, or an
LZSS payload. `Ff7SequenceSource` records which carrier a row came from, so `decodeFf7DiscSong` can
re-derive the same payload and read the same bytes again.

Two heuristic guards keep a random header from buying work: the LZSS declared size must be at least
0x800 bytes, at most 9× the compressed body + 0x1000 (the format's own expansion ceiling), and the decode
must consume at least 90 % of the file (a real LZSS stream is the whole file; a short random decode is
not). On the synthetic disc a real sample-collection file whose first word (`0x1010`) looks like an LZSS
size is correctly *not* treated as a carrier.

Validation is `akao::findSequences` (the existing structural scan: `AKAO` magic, 16+size inside the
payload, 24-bit track mask, every u16 track pointer inside the sequence) followed by
`akao::decodeAt` on the same bytes. A structurally valid header whose decode fails is counted
(`invalidSequences`) and **never listed**. A truncated header is not even a candidate.

Dedupe is by the header's own song id. FF7 repeats a song across modules; the list shows each music
number once, keeping the first carrier in path order (deterministic across discs), and counts the rest
(`duplicateSequences`).

## 125.5 The playback image, and the 0x1C0000 correction

Decoding a disc row does not use a second decoder: it assembles the **same flattened program image the
FF7 PSF fixture plays from** and calls `akao::decodeAt` on it.

Measured this round from `FF7PSF/Final Fantasy 7.psflib` (decompressed PS-X EXE: text VMA `0x80010000`,
text `0x1e0000` bytes) and the 90 `*.minipsf` programs (text VMA `0x801d0000`; One-Winged Angel's text
starts at `0x801c0000` with the sequence `0x10000` bytes in):

| Region | Image offset | Evidence |
|---|---|---|
| load VMA | — | psflib PS-X EXE `textVma` = `0x80010000` |
| image size | `0x1e0000` | psflib `textSize` |
| `INSTR.ALL` | `+0xe0000` | VGMTrans hard-coded FF7 location; agrees with the collection header (`0x1010`, `0x75F90`) |
| `INSTR.DAT` | `+0x156000` | same |
| `INSTR2.ALL` | `+0x158000` | same (`0x38560`, `0x3D4E0`) |
| `INSTR2.DAT` | `+0x196000` | same, first record `0x38560` |
| the song slot | **`+0x1c0000`** (VMA `0x801d0000`) | every minipsf program's `textVma` is `0x801d0000`; `0x801d0000 - 0x80010000 = 0x1c0000` |

The round's brief said "+0x1d0000 slot (VMA 0x801d0000)"; those two numbers cannot both hold with load
VMA `0x80010000`, and the fixture settles it as `0x1c0000`. The header now exposes BOTH numbers
(`kFf7DiscSequenceVma` = `0x801d0000`, `kFf7DiscSequenceOffset` = `0x1c0000`) so a caller cannot mix the
coordinate systems again; `tests/ff7_export.cpp`'s own `kHostTextBytes` comment had already measured the
same offset.

The assembled image is zero-filled, the four disc `SOUND/INSTR*` files are copied at the offsets above
(capped at the next region), and the row's sequence bytes are copied into the `0x801d0000` slot. The
result is `psf::Program{loadVma = 0x80010000, image = 0x1e0000}`, which is what `AkaoBank::find`, the
Player (`PlayerOptions::image`), and the hex view read. `initialPc`/`initialSp` stay 0: nothing in the
sequencer's playback path runs the MIPS core.

`Ff7DecodedSong` carries that image, the decoded `Sequence`, and a one-line `detail` naming the carrier,
the file, the offset and the decode counts.

## 125.6 Sound effects: where FF7 keeps them, and how a one-shot becomes a sequence

The representation is **`SOUND/EFFECT.ALL`**, a ~50 KB bank of one-shot command streams. This was
established from the game's own driver code, not guessed:

* Akari1982's reversal of `SCUS_941.63` (`q-gears_reverse`, `ffvii/DISC/SCUS_941_akao.cpp`):
  * `system_akao_init` sets `g_akao_effects_all = 0x80089580` and
    `g_akao_effects_all_seq = g_akao_effects_all + 0x1000`.
  * `system_akao_load_effect` copies `0x3200` words = **`0xC800` bytes** of the file (25 CD sectors).
  * `system_akao_sound_get_sequence` reads `u16 table[(sound_id & 0x3ff) * 2 + layer]` as a BYTE offset
    from `+0x1000`; `0xFFFF` means that layer is absent; `layer` 0 and 1 are read back to back, so a
    sound has **two streams** — the two-layer shape the menu beep shows in Phanoo's 2018 research
    thread (`forums.qhimm.com`, "FF7 PSX sound effects format").
  * The opcodes are the **same dispatch table as music** ("Opcodes in sounds and in music are the same
    and do same things", Akari in that thread), and the same thread measured the stream terminators
    (`0xA0` Finish Channel; `0xCA` infinite loop) and the instrument ids (`0xA1 00`..`0xA1 19` are
    ordinary INSTR.ALL articulations, including the short "synthetic" waveforms).
* The SOUND folder's four INSTR files are the same bank a music sequence uses, so an effect needs no
  separate sample path.

Implementation:

1. `SOUND/EFFECT.ALL` must be at least `0xC800` bytes; a shorter file is refused (no guessing). The table
   is 1024 slots × two u16 offsets; offsets `0xFFFF`/out-of-range are absent. Stream boundaries come from
   the table's own sorted offsets (the next distinct offset, or the end of the stream area) — the layout
   the published extractor used.
2. Each sound becomes a `CatalogSong{kind = SoundEffect, title = "Sound Effect N", verified}` row whose
   `Ff7DiscSong` carries the stream offsets/lengths. The row count is the game's own (every slot with at
   least one stream), not a hand-written list.
3. `decodeFf7DiscSong` wraps the disc's own stream bytes in a **minimal AKAO sequence**: a 16-byte header
   (id = effect number, reverb 0, zero timestamp), the channel mask with one bit per stream, the relative
   track pointers the AKAO format requires, then the untouched streams. **Only that header is
   synthesised; every track byte is the disc's.** `akao::decodeAt` then decodes the game's own commands
   with the game's own semantics, and the result is the same `Ff7DecodedSong` a music row returns, with
   the same assembled INSTR bank. A row whose wrapper does not decode is still listed, with
   `verified = false`; it is not silently dropped.
4. A one-shot therefore opens, plays, edits and previews through the ordinary path. In the shipping app
   (`build-smd\ui\akseq-qt.exe --iso scratch\lead\ff7-synthetic.iso --iso-sfx 0`) the effect row opens as
   a 2-track, 0.25-second song; the status line reports `song 2 track(s)`.

**What is proven, and what is not.** The table layout, the `0xC800` load, the two-stream shape and the
opcode sharing are from the game's driver and the public reversal. The wrapper's structure is proven by
the test on a synthetic bank built to that layout (with streams composed for the test, not copied from
the retail file), at 1- and 2-stream sounds, and the short-bank refusal. A **retail `EFFECT.ALL` has not
been read in this workspace**; §125.7 lists what it would confirm (sound count and the real stream
boundaries).

## 125.7 Verification

Build: `. .\tools\devshell.ps1; cmake --build build-smd --parallel 8` (the full tree builds; the only
failure in the tree this round was another workstream's in-flight `tests/nes_sfx.cpp`, not this one).
`cmake --build build-smd --target akseq-qt` links the shell against the new header.

`ctest --test-dir build-smd -R 'ff7_iso|psf_' --output-on-failure`:

```
1/6 gate_g1_psf_container ...... Passed
2/6 gate_psf_robustness ........ Passed
3/6 psf_library_optional ....... Passed
4/6 psf_2sf .................... Passed
5/6 psf_writer ................. Passed
6/6 ff7_iso .................... Passed
100% tests passed, 0 tests failed out of 6
```

`tests/ff7_iso.cpp` builds its own synthetic ISO9660 image (PVD at sector 16, terminator, both path
tables, directory records, extents; 2048-byte sectors) from the fixture, then from that one image builds
a raw 2352 Mode 2 Form 1 `.bin`, a raw Mode 1 `.bin` and a `.cue`. It ran **157 checks, 0 failures**.
What it pins:

* `ff7MusicTitles()` is exactly the fixture's **90 measured (id, title) pairs**: for each
  `FF7PSF/*.minipsf`, the AKAO header at VMA `0x801d0000` gives the id and the PSF `title` tag the title
  (ids 2..99 with the game's gaps; 90 unique ids, 90 unique titles). A changed table or a changed
  fixture fails.
* Probe identifies the disc from SOUND content alone, reports volume label + SYSTEM.CNF boot, reads the
  four INSTR files and `EFFECT.ALL` byte-identically to the fixture image's own regions, and lists no
  songs before the scan.
* Scan: 14 seeded files, 8 decodable sequences before dedupe, 3 duplicate ids dropped, 1 structurally
  valid but undecodable sequence rejected, and rows found through **raw**, **gzip** (8-byte
  prefix + gzip) and **LZSS** carriers; exactly one music row per seeded id, sorted by id
  (`2, 3, 7, 10, 96`), each title from the table, each `sourceIndex` the row's own index.
* Decode parity: the assembled image is `0x1e0000` bytes at load VMA `0x80010000`; the sequence decodes
  at VMA `0x801d0000` / offset `0x1c0000`; the four INSTR regions are byte-identical to the fixture
  image's; the sequence region is the fixture overlay's own bytes; and the decoded model has the same
  track count (13), note count, id and stable `toText(seq, false)` as `decodeAt` on the fixture's
  flattened program directly.
* `play::AkaoBank::find` succeeds on the assembled image, finds the same two collections and the same
  primary articulation count and sample size as on the fixture's own image (the bank is the disc's
  data).
* Raw-2352 parity: Mode 2 Form 1 and Mode 1 both probe as `Raw2352`, scan the same ids and decode the
  same model as the 2048-byte form; a `.cue` naming the first data track does too.
* Named refusals: non-FF7 ISO (names the missing `SOUND/INSTR.ALL`), FF7 ISO missing
  `SOUND/INSTR.DAT` (names it), a file with no volume descriptor (names it), an absent file (`Io`), an
  out-of-range song index (`NoSequence`).
* Sound effects: 4 rows from the synthetic `0xC800` bank, each with its stable title, its source and its
  stream count; each decodes through `Ff7DecodedSong` to the expected number of tracks and notes (the
  two-layer sound decodes to 2 tracks); `AkaoBank::find` succeeds on each effect's image too.

Ship-path evidence (the app's own `--iso` route; synthetic disc written by
`tools/make_ff7_test_iso.py scratch/lead/ff7-synthetic.iso --raw-bin`, §125.9):

```
iso: ...ff7-synthetic.iso -> driver ff7, 6 music, 4 sound effects; FF7 disc: volume "FINAL FANTASY VII",
     boot SCUS_941.63; SOUND/INSTR.ALL 483328 B (samples 483216 at SPU 0x1010), ... 6 music rows,
     4 sound-effect rows
iso: opened music row 0          (16 tracks, 1893 notes; AkaoBank found 2 collections)
iso: opened sound effect row 0   (2 tracks, 0.25 s - the one-shot in the ordinary editor)
```

The same lines appear for the raw `.bin` and for the `.cue`, so both forms reach the shipped path.

The app's `--report`/`--exit-after` exit path currently terminates with `0xC0000409` **without any ISO
involved** (`--report --exit-after 2500` reproduces it), so the crash is not this workstream's; the ISO
lines are printed before it.

## 125.8 What a real retail ISO would add, and the remaining risks

The synthetic discs prove the reader, the identification, the scan/decode parity, the bank path and the
effect wrapper against the formats. They cannot prove the **distribution of the retail disc's own data**.
A real ISO would confirm, in this order of importance:

1. **Where the 90 music sequences are visible.** The scan finds sequences in raw files, in gzip payloads
   and in LZSS payloads. A retail run says which of the disc's modules actually carry them, whether the
   gzip/form prefixes are exactly as ff7-decomp documents for every module, and whether some sequences
   sit in a container the scan does not open (e.g. sequences split across a compressed stream, or a
   carrier with a different header). This is the risk that most affects the feature's completeness: the
   mechanism is proved, the retail file map is not.
2. **The retail `EFFECT.ALL`.** Its size (the driver copies `0xC800`; the file is reported as ~50 KB),
   how many of the 1024 slots are occupied (published estimates 888/936, or 731 for the PC version's
   different set), and whether the table's sorted offsets give clean stream boundaries for every entry.
   If a retail file has a stream whose data is not packed between its bracketing offsets, the boundaries
   would need the stream's own `0xA0`/`0xCA` terminator instead; the test's synthetic bank cannot
   distinguish the two.
3. **The real file sizes of `INSTR2.DAT`** (the assembly caps every region at the next one, so a size
   difference cannot corrupt the image, but the docs' 0x2000 figure is from the driver, not from a
   retail file).
4. **Regional and revision differences** the tests cannot see: EU/JP volume labels and boot program
   names, the EU disc, and the `FF7` demo discs. The identification is structural on purpose so these
   should pass, but none has been run.
5. **Performance on a ~650 MB image.** The scan reads every file once and decompresses the compressed
   carriers; the synthetic image is under 1 MB. A retail scan has not been timed here.

Nothing in the rows is fabricated to cover these gaps: an effect whose wrapper does not decode is
`verified=false`, a music sequence the scan cannot validate is counted (`invalidSequences`) and not
listed, and the scan's `detail` states what it walked/decompressed/skipped/dropped rather than only the
survivors.

## 125.9 Reproduction commands

```
# 1. Build (the ISO source and its test are already registered):
. .\tools\devshell.ps1
cmake --build build-smd --parallel 8

# 2. The FF7 disc-image check (exit 3 if the gitignored FF7PSF/ fixture is absent):
ctest --test-dir build-smd -R 'ff7_iso|psf_' --output-on-failure

# 3. Point the reader at any image without the app (probe + scan + decode every row):
build-smd\tests\ff7_iso.exe --iso <path>

# 4. Build a synthetic FF7 disc from FF7PSF/ and exercise the SHIPPING app on it:
python tools/make_ff7_test_iso.py scratch/lead/ff7-synthetic.iso --raw-bin
build-smd\ui\akseq-qt.exe --iso scratch\lead\ff7-synthetic.iso --exit-after 2500
build-smd\ui\akseq-qt.exe --iso scratch\lead\ff7-synthetic.iso --iso-sfx 0 --exit-after 2500
```

`tools/make_ff7_test_iso.py` is **test-only** and documented as such: it writes exactly the output path
it is given (plus the optional raw `.bin`/`.cue`), never copies fixture data anywhere else, and writes
nothing that is committed (`FF7PSF/` is gitignored and `.iso`/`.bin` are file rules in `.gitignore`).
It seeds the disc with: the four INSTR files sliced from the psflib's decompressed image at the measured
offsets; a synthetic `EFFECT.ALL` in the driver's layout (streams composed by the script, not the retail
bank); real minipsf AKAO sequences in `FIELD/FLEVEL.DAT`, a raw `.SND`, a duplicate id in a second file
and an 8-byte-prefix gzip module in `BATTLE/BATTLE.X`; and `SYSTEM.CNF`.

## 125.10 References

* Local copies of the FF7 flat wiki pages: `scratch/lead/ff7wiki/` (`AKAO_sequence.md`, `INSTRx_ALL.md`,
  `INSTRx_DAT.md`, `Sound_Code_Map.md`, `Sound_Overview.md`, `Sound_Effect_Id_List.md`), from
  <https://wiki.ffrtt.ru/index.php/FF7/PSX/Sound/Overview> and the ff7-flat-wiki mirror.
* FF7 LZSS format: <https://wiki.ffrtt.ru/index.php/FF7/LZSS_format>.
* The driver reversal and the effect layout: <https://github.com/Akari1982/q-gears_reverse>
  (`ffvii/DISC/SCUS_941_akao.cpp`, `SCUS_941_akao_opcodes.cpp`, `SCUS_941_akao_commands.cpp`,
  `ffvii/documents/akao/AKAO.txt`), and <https://github.com/Akari1982/q-gears>
  (`utilities/ffvii_sound_dumper/src/AkaoParser.cpp`).
* The 2018 empirical sound-effect thread (offset table at `+0x1000`, 0xA0/CA terminators, two-layer
  sounds, opcode observations): <https://forums.qhimm.com/index.php?topic=18201.0>.
* FF7's disc module compression (`tail --bytes=+9 | gzip -cd`): the ff7-decomp project's `Makefile`,
  <https://github.com/Xeeynamo/ff7-decomp>.
* The 2007 thread that confirms `EFFECT.ALL` exists on the disc and holds no ADPCM PSound can find:
  <https://forums.qhimm.com/index.php?topic=6817.0>.
* The measured PSF image layout: `akseq/play/akao_bank.h`'s header comment and `tests/ff7_iso.cpp`.
