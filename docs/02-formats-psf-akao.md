# 02 — Formats: PSF and AKAO

This is the knowledge base for the project. The PSF container is **documented and verified**. The
AKAO format is **not published** and must be derived. This asymmetry is the central fact of the
project: the easy part is already solved, and all of the risk is in AKAO.

---

## Part A — The PSF container (verified)

Source: *PSF (Playstation Sound Format) specification v1.4*, Neill Corlett —
<https://gist.github.com/SaxxonPike/11618bd321a45a70c01febae43ff564e>

### 2.1 General structure

A PSF is a zlib-compressed program plus optional tag text. The spec's own framing is the most
useful thing to hold onto:

> "A PSF file contains a zlib-compressed program which, if executed on the real console, would
> simply play the music." **[V]**

Note also, from the same spec: **alignment to any data type larger than a byte is not
guaranteed**, and the reserved area must be left intact. **[V]**

### 2.2 Header layout

All multi-byte values are little-endian.

| Offset | Size | Field |
|---|---|---|
| 0x00 | 3 | ASCII signature `PSF` (case sensitive) |
| 0x03 | 1 | Version byte — `0x01` PSF1, `0x02` PSF2, `0x11` SSF, `0x12` DSF |
| 0x04 | 4 | Reserved area size `R` |
| 0x08 | 4 | Compressed program length `N` |
| 0x0C | 4 | CRC-32 of the program data |
| 0x10 | `R` | Reserved area |
| ... | `N` | Compressed program, in zlib `compress()` format |

Then, optionally, the 5 bytes `[TAG]` followed by uncompressed ASCII tag data. If those 5 bytes
do not match, the remainder of the file may be regarded as invalid and discarded. **[V]**

> **Resolved — the CRC covers the compressed program data. [V]** The spec's wording ("the program
> data *after* compression") is confirmed by a reference implementation. VGMTrans
> `src/main/components/PSFFile.cpp` computes `crc32(..., exe_begin, exe_size)` over the bytes at
> `16 + reserved_size` **before** calling its zlib decompress, and throws
> `"CRC32 mismatch, data is corrupt"` on disagreement. U-1 is closed and risk R-2 is discharged.
>
> **Confirmed independently on the user's own files (M1):** all 91 fixtures — 90 MiniPSF and the
> `.psflib` — store a CRC-32 that matches the CRC computed over their compressed program bytes.
>
> **Consequence for the exporter.** Because the checksum covers the *compressed* stream, any
> re-compression invalidates it, so the CRC must always be recomputed over the newly compressed
> bytes. Preserve-original-stream mode (§3.3) therefore copies the original compressed bytes
> **and** the original CRC together — never one without the other.

Version byte `0x02` means PSF2, which shares the outer header but has a **completely different**
program/reserved interpretation (a virtual filesystem, IOP modules). We must detect and reject
non-`0x01` versions rather than misinterpret them. **[V]**

### 2.3 PSF1 program section: a PS-X EXE

The program section is a complete PlayStation consumer-format executable **including its own
header**. **[V]**

| Offset | Size | Field |
|---|---|---|
| 0x000 | 8 | ASCII `PS-X EXE` |
| 0x010 | 4 | Initial PC |
| 0x018 | 4 | Text section start address (the load VMA) |
| 0x01C | 4 | Text section size |
| 0x030 | 4 | Initial SP (`$29`) |
| 0x04C | — | ASCII region marker, e.g. `Sony Computer Entertainment Inc. for North America area` |
| 0x800 | — | Start of the text section |

Constraints and consequences: **[V]**

- Header is `0x800` bytes; the text section follows.
- The text section should be a multiple of 2048 bytes.
- Uncompressed size of the executable must not exceed **2,033,664 bytes**.
- Everything else in the header is zero.
- The region marker determines the **refresh rate** — North America 60Hz, Japan 60Hz, Europe 50Hz.
  This matters because VBlank drives the sequencer's timing. A 50Hz/60Hz misdetection changes
  playback speed.
- The `_refresh` tag overrides the region marker entirely (`_refresh=50` or `_refresh=60`).

### 2.4 MiniPSF and PSFLib — the mechanism that matters most

FF7's songs are MiniPSFs: small files that import a shared driver and sample bank from one or
more `.psflib` files in the same directory, via `_lib`, `_lib2`, `_lib3`, … **[V]**

The spec prescribes the loading algorithm exactly:

1. Load the MiniPSF's EXE data — this becomes the current EXE.
2. If a `_lib` tag is present:
   - recursively load that library's EXE (limit recursion to ~10 levels),
   - make the **library's** EXE the current one — **we inherit the library's initial PC and SP**,
   - **superimpose** the originally loaded PSF's EXE on top of it, using its text start address
     and text size.
3. For each `_libN`, N = 2, 3, … (stop at the first tag name that does not exist): recursively
   load and superimpose onto the current EXE. **Do not modify the current PC/SP.**
4. When superimposing, grow the target start/end as necessary and **fill unused space with
   zeroes**. EXEs must always be contiguous.

Filenames in `_lib*` are relative to the PSF's own directory, and **both forward and backward
slashes are path separators**. Region info in library headers is ignored — only the original
EXE's region counts.

> **This is the single most important fact in the project.** "Building a PSF" is
> *placing bytes at a fixed virtual address*. There is no linker and no compiler in the loop. An
> edited song is produced by patching bytes in the overlay image. The closest thing to a build
> step is the **sample bank linker**, which Phase 1 does not need (D2).

### 2.5 Tag format

Lines of `variable=value`. **[V]**

- Characters `0x01`–`0x20` are **whitespace**; `0x0A` is the newline.
- **Null bytes are forbidden** — behaviour is undefined if one is present.
- Variable names are case-insensitive and must be valid C identifiers.
- Whitespace around the line and around `=` is ignored; blank lines are ignored.
- Multi-line values repeat the variable name on consecutive lines.
- **Tag text is encoded or decoded using the default system code page** — *not* UTF-8.
- Tag data over ~50,000 bytes may be truncated by design.

Predefined variables: `title`, `artist`, `game`, `year`, `genre`, `comment`, `copyright`
(self-explanatory); `psfby` (creator of the PSF, not the driver author); `volume` (scale
coefficient, default 1.0, may be negative); `length` and `fade` (accepting `seconds.decimal`,
`minutes:seconds.decimal`, or `hours:minutes:seconds.decimal`, and commas as decimal separators).

**Anything beginning with `_` is reserved** for information crucial to playing — notably `_lib*`.
`filedir`, `filename`, and `fileext` have special meanings in Highly Experimental. **[V]**

> **Gotcha — code page.** The spec says "default system code page," which means Japanese PSF tags
> were historically written in Shift-JIS/CP932. If we write UTF-8 tags, Japanese players may
> render mojibake and round-tripping a Japanese tag will corrupt it. This is both a format issue
> and a localization requirement (L-8). Tracked as risk R-3.

**Verified on the real fixture set: the encoding is signalled, not guessed.** All 90 FF7 MiniPSFs
carry a non-standard `utf8=1` tag, and their tag text is UTF-8. So the detection policy in
07-localization §7.8 does not have to guess — check `utf8=1` first, then strict UTF-8 validation,
then CP932. A representative tag block, from `101 The Prelude.minipsf`:

```
utf8=1
_lib=Final Fantasy 7.psflib
game=Final Fantasy 7
artist=Nobuo Uematsu
psfby=Neill Corlett
year=1997
copyright=Squaresoft
volume=1
title=The Prelude
length=4:19
fade=9
genre=RPG
comment=Opening Credits
```

`utf8` does not begin with an underscore, so the spec does not reserve it — it is a de-facto
convention. Treat it as a hint, and preserve it verbatim on export. **[V]**

### 2.6 PSF1 emulation notes (what a reference emulator must provide)

The spec describes the intended emulation surface (`PSXCore0008`) — useful because it defines a
**bounded, documented target** rather than "emulate a PlayStation": **[V]**

- **Available:** R3000 CPU; interrupts and syscalls; 2MB RAM (mirrored throughout the first 8MB);
  1KB scratchpad; SPU; DMA channel 4 (SPU); root counters 0, 1, 2; VBlank IRQs; all kernel
  functions.
- **Not available, must not be used or accessed:** overflow exceptions, breakpoints, GTE
  instructions, GPU, CDROM, SIO and other hardware unrelated to sound, and DMA channels other
  than 4.
- **Documented idle pattern** we may detect to conserve host CPU: a jump or branch to the current
  line, followed by `nop`.

That the spec names an HLE (high-level emulated) kernel-function surface is why PSF playback is
tractable at all: the driver believes it is running under the real BIOS, while we supply the
kernel calls it makes.

### 2.7 Reference implementations and their licences

| Project | Role | Licence |
|---|---|---|
| [VGMTrans](https://github.com/vgmtrans/vgmtrans) | **Primary reference.** Decodes AKAO sequences and instruments; C++ | **zlib** — verified |
| [**kode54/psflib**](https://github.com/kode54/psflib) | **The `_lib` chain.** Small C library for reading PSF files | **MIT** — verified; see §2.7.1 |
| [myst6re/openpsf](https://github.com/myst6re/openpsf) | Tiny C++ PSF streaming lib with a C API and a PSX filter | **MIT** — verified (GitHub-reported) |
| [vgmstream](https://vgmstream.org/) | Independent parser/player; second opinion for G3/G4 | **ISC-style permissive** — verified from `COPYING` |
| Highly Experimental (Corlett) | PSF1/PSF2 player; the historical reference for playback behaviour | licence **unchecked [?]** — legacy Winamp/XMPlay plugin, awkward as an automated oracle |
| [psx-spx](https://problemkaputt.de/psx-spx.htm) (Nocash) | Authoritative PS1 hardware/SPU/CPU documentation | reference only |

**Verified inventory of the relevant VGMTrans paths.** Read from the repository tree at commit
`33673176917c122627d4c317b69130c4ffbdffcc`. Every path below was observed, not recalled. **[V]**

| Path | Relevance |
|---|---|
| `src/main/formats/Akao/AkaoFormatVersion.h` | The AKAO **version enumeration** — arguably the single most useful file in the repository for us (§2.12) |
| `src/main/formats/Akao/AkaoSeq.{h,cpp}` | PS1 sequence decoding — the opcode table |
| `src/main/formats/Akao/AkaoInstr.{h,cpp}` | Instrument and sample-collection decoding |
| `src/main/formats/Akao/AkaoFormat.{h,cpp}` | Declares `AkaoFormat` and the `AkaoColl` **class**; references `AkaoSampColl` and `AkaoArt` |
| `src/main/formats/Akao/AkaoScanner.{h,cpp}`, `AkaoMatcher.{h,cpp}` | Locating AKAO data inside a binary |
| `src/main/components/PSFFile.{h,cpp}` | **PSF container** loading — read the scope caveat below before relying on it |
| `src/main/components/SPCFile.{h,cpp}` | **SPC container** loading (future phase) |
| `src/main/components/seq/VGMSeq.{h,cpp}`, `SeqTrack`, `SeqEvent`, `SeqEventTimeIndex` | A **platform-neutral sequence model** — direct precedent for 03-architecture §3.3 |
| `src/main/components/seq/automation/` (`SeqTrackAutomation`, `SeqMidiAutomation`, `SeqMotion`) | A worked design for parameter curves (pitch, volume) — directly relevant to piano-roll automation lanes |
| `src/main/components/VGMSampColl.{h,cpp}`, `components/instr/VGMSamp.{h,cpp}` | Sample collection and sample model |
| `src/main/conversion/SF2Conversion.{h,cpp}` | SoundFont export — relevant only to a much later, unplanned feature |

> **Correction recorded.** An earlier revision of this dossier listed `AkaoColl` as a *file*. It is
> a **class** defined in `AkaoFormat.h`, not a file of its own. `AkaoFormatVersion.h`, `PSFFile.h`
> and the generic sequence model were not mentioned at all, and each matters more than the name
> that was wrong. This is §2.11's rule applied to our own writing: recalled detail is not verified
> detail.

**Scope caveat: `PSFFile` is not a complete reference for MiniPSF.** Verified by reading it: it
checks the signature, reads the reserved area, CRC-validates the compressed program, decompresses
it, and parses tags — exposing only `primaryLibName()`, which looks for `_lib` and `_Lib`. It does
**not** implement the `_lib2`/`_libN` chain, and it does **not** perform the overlay
superimposition algorithm of §2.4. **[V]** But see §2.7.1: the `_lib` chain *does* have a dedicated
MIT-licensed implementation, which **corrects this dossier's earlier conclusion** that all of
MiniPSF loading was ours to write. Chain resolution is solved and permissively licensed; the PS-X
EXE header parse and the overlay superimposition remain ours.

**VGMTrans is zlib-licensed.** Verified from the repository's `LICENSE`: *Copyright (c) 2002-2025
The VGMTrans Team*, with the three standard zlib restrictions — do not misrepresent origin, mark
altered source versions as altered, and do not remove the notice. Commercial and closed-source
use is permitted and attribution is not even required. **[V]**

The same terms are asserted **inside the source files** — the AKAO headers carry *"VGMTrans (c) -
2002-2021 / Licensed under the zlib license / See the included LICENSE for more information"* —
which is stronger evidence than the top-level `LICENSE` alone. **[V]**

This is significant: we may port `AkaoSeq` / `AkaoInstr` / PSX SPU logic into our core rather
than re-deriving everything. Two obligations follow, and they are cheap: keep the notice, and
**plainly mark any file we derive from it as altered** (risk R-6).

> **Caveat [?]** The repository's top-level licence governs the repository, but vendored or
> bundled third-party components can carry their own terms. Audit before copying anything.

#### 2.7.1 Verified: `psflib` implements the `_lib` chain, under MIT

The most consequential find of Phase 0 for milestone M1. Verified by reading
[`psflib.h`](https://github.com/kode54/psflib) at commit `95509e0c`. **[V]**

**Licence: MIT.** `LICENSE` reads *"PSFLIB - The MIT License (MIT), Copyright (c) 2012-2015
Christopher Snowhill"*. GitHub's API reports `NOASSERTION` for this repository only because the
`PSFLIB - ` prefix defeats its licence detector — the terms are plain MIT and fully permissive.

**It does the `_lib` work.** `psf_load()` is documented as receiving "exe and reserved bodies, with
deepest `_lib`→`_lib`→`_lib` etc head first, followed by the specified file itself, then followed by
numbered library chains", with a worked example: for `a.psf` having `_lib=b.psf` and `_lib2=c.psf`,
where `b.psf` has `_lib=d.psf`, the callback is passed **`d.psf`, then `b.psf`, then `a.psf`, then
`c.psf`**. That is §2.4's algorithm — recursion, both chain kinds, correct priority order — already
implemented in ~19KB of C, and actively maintained.

**It does not do everything.** `psf_load` hands the caller each chain member's `exe` and `reserved`
bodies; the **PS-X EXE header parse and the overlay superimposition remain the consumer's job**.
`psf_load` also accepts an `allowed_version`, matching our need to probe for and reject non-`0x01`
versions (§2.2). So M1 is smaller than "write the container from scratch" and larger than "call one
function" — and this time the boundary is taken from the library's own documentation rather than
inferred, which is the mistake this dossier has already made twice.

**Its file abstraction matters for localization.** `psf_file_callbacks` lets the caller supply
`fopen`/`fread`/`fseek`/`fclose`/`ftell`, declares the path-separator set explicitly (covering the
spec's forward/backward-slash rule), and its `fopen` callback is documented as **accepting UTF-8
paths** — precisely the Japanese-`_lib`-filename case in 07-localization §7.8.

---

## Part B — AKAO (must be derived)

### 2.8 What AKAO is

AKAO is Square's PlayStation sound driver and sequence format family, named for the composer and
sound programmer Minoru Akao. It is the format FF7's music actually uses — it is **not** MIDI,
and the common statement that "FF7 had to be translated" out of it reflects that. **[C]** —
Reddit discussion: <https://www.reddit.com/r/FFVIIRemake/comments/t54cw6/ff7_sound_chip/>

VGMTrans' own README lists *"SquareSoft's format known as AKAO – sequences and instruments"*
under PlayStation support, which confirms both that sequences and instrument definitions are
distinct structures and that they are the two things we must decode. **[V]**

### 2.9 The three layers

| Layer | Lives in | What it is |
|---|---|---|
| **Driver code** | `.psflib` (and/or the overlay) | The AKAO playback engine: a PlayStation program that reads sequences, drives voices, and services VBlank |
| **Sequence data** | The MiniPSF overlay | Per-channel byte-opcode streams plus control structures. Community reports describe music as using many channels, each with a separate sequence **[C]** |
| **Instrument definitions** | Driver/bank data | Per-instrument parameters referencing sample data at absolute **SPU RAM addresses**, plus envelope, pitch, and volume information |

The third layer is why D2 (reuse the existing bank) is the right Phase 1 call: instrument
definitions point into SPU RAM by absolute address, so introducing new samples means re-laying-out
the bank and rewriting those pointers. That is a linker. It is deferred.

### 2.10 What must be reverse-engineered

1. **The opcode table** — every opcode, its operand width, and its exact semantics.
2. **Timing** — how delay/duration fields map to ticks, what sets the tick rate, and how the
   refresh rate (50/60Hz) participates.
3. **Channel/track structure** — how sequences are enumerated, how they are started and stopped.
4. **Note semantics** — key-on, duration, key-off, velocity/volume, pitch and pitch-bend, pan.
5. **Loop and jump control flow** — where a song loops, and how a "song end" is expressed.
6. **Instrument → SPU RAM mapping** — how an instrument identifier resolves to a sample address
   and playback parameters.
7. **Version dispatch** — FF7's AKAO is not FF8's or FF9's, and the gap is wider than it sounds.
   The verified enumeration is in §2.12. Whether every song *within* FF7 shares one version
   remains open (U-4).

### 2.11 Sources for the derivation

| Source | Use |
|---|---|
| **VGMTrans source** (`AkaoSeq`, `AkaoInstr`, `AkaoColl`, PSX SPU) | The machine-readable opcode reference. This is our primary source and it is permissively licensed **[V]** |
| Qhimm forums | Long-running FF7 modding community; AKAO opcode threads and archived opcode listings **[C]** |
| HCS forum (hcs64.com) | Sample-bank and PSF research; reportedly used PSF rips plus scripts to map instruments **[C]** |
| Our own trace + register-tap diff (M4) | The authority. Sources disagree; the real driver does not. See 04-verification §4.4 |

> **Discipline:** we do **not** invent opcode semantics. Every opcode is entered into the table
> with a source citation and a test that exercises it. Where sources conflict, the emulated real
> driver is the tiebreaker.

### 2.12 Verified: AKAO version enumeration and game coverage

Read from VGMTrans `master` at commit `33673176917c122627d4c317b69130c4ffbdffcc`,
`src/main/formats/Akao/AkaoFormatVersion.h`. This converts "version dispatch is probably needed"
from speculation into a table. **[V]**

> **Provenance of the names (2026-10-14).** The version numbers and enum names here — and the SNES
> `V1`–`V4` classification in docs/44 §1, which is VGMTrans's separate `AkaoSnesVersion` range — are
> **VGMTrans's own taxonomy, not Square's**. Square has never published a name or version for these
> drivers. What *is* official: the four-byte signature `AKAO` at the start of every PlayStation
> sequence (§2.16, verified in all 90 FF7 songs) — the format is literally named by its own magic —
> and the staff credits in the ROMs, which name people (Uematsu, Hoshino, Nakamura as program assist
> on FF2, `Music Program: Hiroshi Nakamura` on FF3, Minoru Akao as sound programmer from FFV onward)
> but never a driver version. Our app displays these enum names (e.g. `SNES AKAO V3`,
> `AKAO VERSION_1_0`) because something has to identify a generation, not because Square does.

| Enum | Games named in the source | Structural note |
|---|---|---|
| `VERSION_1_0` | **Final Fantasy 7** | The family baseline |
| `VERSION_1_1` | SaGa Frontier | Headered AKAO samples; `0xFC` opcode specifies articulation zones |
| `VERSION_1_2` | Front Mission 2, Chocobo's Mysterious Dungeon | `0xFC xx` meta event introduced |
| `VERSION_2` | Parasite Eve | **Header size increased to 0x20 bytes** |
| `VERSION_3_0` | Another Mind | **Header size 0x40**; sample file header layout changed |
| `VERSION_3_1` | Chocobo Dungeon 2, **Final Fantasy 8**, Chocobo Racing, SaGa Frontier 2, Racing Lagoon | Sample attribute data layout changed |
| `VERSION_3_2` | Legend of Mana, Front Mission 3, Chrono Cross, Vagrant Story, **Final Fantasy 9**, Final Fantasy Origins – FF2 | Slight breaking changes to opcode mapping |

Three consequences that matter to this project:

1. **FF7 is `VERSION_1_0`, the earliest version in the family.** We are starting at the simplest
   end, which is fortunate.
2. **FF8 (`VERSION_3_1`) and FF9 (`VERSION_3_2`) are not near neighbours of FF7.** Five versions
   separate them, along with two header sizes and at least two sample-layout changes. Phase 2 is
   therefore **not** the small increment an earlier revision of the roadmap assumed — see
   05-roadmap §5.6, revised after this find.
3. **Version is not a sequence-only concern.** The version governs the sample and instrument
   header layout too, so `codec/akao` must dispatch on version in *both* the sequence and the
   instrument layers. D5's versioning seam was the right call.

**A sibling exists: Square's SNES AKAO.** VGMTrans also implements it
(`src/main/formats/AkaoSnes/`), and its version enumeration names exactly the games in our future
scope — Final Fantasy 4 (`AKAOSNES_V1`), Final Fantasy 5 (`AKAOSNES_V3`), Final Fantasy 6
(`AKAOSNES_V4`) — plus a second "minor version" axis for per-game differences. That is directly
relevant to the FF4/FF5/FF6 goal; see 05-roadmap §5.6, where it lowered the Phase 3 estimate. It
is out of scope for Phase 1.

### 2.13 Verified: AKAO sequence structure and event vocabulary

Read from VGMTrans `src/main/formats/Akao/AkaoSeq.h` at commit
`33673176917c122627d4c317b69130c4ffbdffcc` (zlib-licensed; see §2.7). This is the **semantic
vocabulary** of AKAO — what the format can express. It is not yet the byte→event mapping, which
lives in `AkaoSeq.cpp`'s `LoadEventMap()`. Everything here is a source-level fact; the byte table
remains M2 work. **[V]**

#### Sequence structure

| Fact | Detail |
|---|---|
| Header, then track pointers | `AkaoSeq` implements `parseHeader()` then `parseTrackPointers()` — there is a **track pointer table** |
| Track-allocation bits offset | Versions `1_0/1_1/1_2` and `2` → `0x10`; versions `3_x` → `0x20`. **FF7 reads this at `0x10`** |
| Sequence identity | `seq_id` (u16) |
| Referenced collections | `instrument_set_offset` **and** `drum_set_offset` — a sequence points at both an instrument set and a drum set |
| Per-song instruments | `bUsesIndividualArts` — some sequences carry per-song ("individual") instrument definitions |
| Locating AKAO in a binary | Static helpers `isPossibleAkaoSeq(file, offset)` and `guessVersion(file, offset)` exist — directly relevant to finding the sequence inside the PSF program image (M2) |
| Tempo | `getTempoInBPM(u16 tempo)` — tempo is a **16-bit** value with a BPM conversion; `EVENT_TEMPO` and `EVENT_TEMPO_FADE` exist |
| Bar structure | `EVENT_TIME_SIGNATURE` and `EVENT_MEASURE` exist — the format carries meter and bar lines, so a piano roll can display musical bars natively rather than inventing them |

#### Timing model — informs U-3

`AkaoTrack` carries `last_delta_time`, `delta_time_overwrite`, `use_one_time_delta_time` and
`one_time_delta_time`. Duration is therefore **stateful**: a track can reuse the previous delta,
override the delta exactly once, or overwrite the running delta.

This is what makes AKAO compact, and it is the central trap for round-tripping: an edit changes
`last_delta_time` for every subsequent event unless the encoder reproduces the state machine
exactly. Any edit model that stores an absolute tick per note must still lower back into this
stateful form. This is the concrete meaning of constraint R-7 and roadmap §5.5.

#### Control flow

- Loops: `EVENT_LOOP_START`, `EVENT_LOOP_UNTIL`, `EVENT_LOOP_AGAIN`, `EVENT_LOOP_BRANCH`, `EVENT_LOOP_BREAK`
- Jumps: `EVENT_UNCONDITIONAL_JUMP`, `EVENT_CPU_CONDITIONAL_JUMP`, with a `condition` byte on the sequence
- Patterns: `EVENT_PATTERN` / `EVENT_END_PATTERN`, with `pattern_return_offset` on the track
- `AkaoTrack` holds `loop_begin_loc[4]`, `loop_counter[4]` and `loop_layer` — **nested loops, four deep**

#### Event vocabulary

Roughly 110 event types. Grouped by what they mean to an editor:

| Domain | Events |
|---|---|
| Note duration | `ONE_TIME_DURATION`, `FIXED_DURATION`, `SLUR_ON/OFF`, `LEGATO_ON/OFF`, `PORTAMENTO_ON/OFF` |
| Program | `PROGCHANGE`, `PROGCHANGE_NO_ATTACK`, `PROGCHANGE_KEY_SPLIT_V1/V2` |
| Volume | `VOLUME`, `VOLUME_FADE`, `EXPRESSION`, `EXPRESSION_FADE`, `EXPRESSION_FADE_PER_NOTE` |
| Pan | `PAN`, `PAN_FADE` |
| Pitch | `PITCH_SLIDE`, `OCTAVE`, `INCREMENT_OCTAVE`, `DECREMENT_OCTAVE`, `TRANSPOSE_ABS/REL`, `TUNING_ABS/REL`, `PITCH_MOD_ON/OFF`, `PITCH_SIDE_CHAIN_ON/OFF`, `PITCH_TO_VOLUME_SIDE_CHAIN_ON/OFF` |
| Envelope | `ADSR_ATTACK_RATE`, `ADSR_DECAY_RATE`, `ADSR_SUSTAIN_LEVEL`, `ADSR_DECAY_RATE_AND_SUSTAIN_LEVEL`, `ADSR_SUSTAIN_RATE`, `ADSR_RELEASE_RATE`, `RESET_ADSR`, plus `ADSR_ATTACK/SUSTAIN/RELEASE_MODE` |
| Modulation | `VIBRATO` and its `_DEPTH` / `_OFF` / `_DEPTH_FADE` / `_RATE_FADE` variants; the same family for `TREMOLO` and `PAN_LFO` |
| Noise | `NOISE_CLOCK`, `NOISE_ON/OFF`, `NOISE_ON_DELAY_TOGGLE`, `NOISE_DELAY_TOGGLE` |
| Reverb | `REVERB_ON/OFF`, `REVERB_DEPTH`, `REVERB_DEPTH_FADE` |
| Tempo and meter | `TEMPO`, `TEMPO_FADE`, `TIME_SIGNATURE`, `MEASURE` |
| Percussion | `DRUM_ON_V1`, `DRUM_ON_V2`, `DRUM_OFF` |
| Voice allocation | `ALLOC_RESERVED_VOICES`, `FREE_RESERVED_VOICES`, `USE_RESERVED_VOICES`, `USE_NO_RESERVED_VOICES` |
| Voice layering | `OVERLAY_VOICE_ON/OFF`, `OVERLAY_VOLUME_BALANCE(+_FADE)`, `ALTERNATE_VOICE_ON/OFF` |
| Unresolved upstream | `F3_FF7`, `F3_SAGAFRO`, `FE_*_CHRONO_CROSS`, `FE_*_VAGRANT_STORY`, `FC_0B`–`FC_18` (several), `E0`–`E2`, `UNIMPLEMENTED`, `END` |

Two observations that shape the work.

**`EVENT_F3_FF7` exists alongside `EVENT_F3_SAGAFRO`.** Version `1_x` still contains per-game opcode
quirks, so FF7 is not interchangeable with its version siblings even inside the same major version.
This is `U-4` refined rather than closed.

**The unresolved rows are the honest frontier.** The `FC_*`, `FE_*`, `E0`–`E2` and `UNIMPLEMENTED`
entries are events that VGMTrans itself has not fully identified. That is the boundary of public
knowledge, and it is precisely where our own trace-and-diff oracle (M4, §4.4) has to do original
work rather than port existing understanding.

#### What this means for the editor (R-7)

The vocabulary is richer than a piano roll naively assumes: it carries real bar structure and time
signature, fades with durations, LFO and envelope parameter lanes, and voice-layering controls. So
the edit model should be layered — **notes and timing first**, with parameter lanes (volume, pan,
pitch, ADSR, LFO, reverb) as a second tier. And the per-opcode "legal to write back" analysis
required by R-7 is bounded precisely by this table.

### 2.14 Known unknowns

Recorded explicitly so they are not assumed away.

| # | Unknown | Resolved by |
|---|---|---|
| ~~U-1~~ | ~~CRC-32 is over compressed or decompressed program data~~ | **Resolved in Phase 0** — it covers the compressed data (§2.2) |
| ~~U-2~~ | ~~The byte→event opcode table and operand widths~~ | **Resolved in M2** — the full table is in §2.16, and all 90 songs decode against it |
| ~~U-3~~ | ~~The tick and tempo model~~ | **Resolved in M2** — PPQN 48, an eleven-entry delta table, stateful duration, BCD timestamp (§2.16) |
| ~~U-4~~ | ~~Whether every FF7 song is `VERSION_1_0`~~ | **Resolved in M2** — all 90 songs accept the `VERSION_1_0` header and decode; no other version occurs in the set |
| U-5 | How instrument definitions map to SPU RAM, and whether the bank is relocated at load | M3 |
| U-6 | Whether any FF7 MiniPSF contains additional data beyond the overlay | M1, over the full set |
| U-7 | Whether the driver validates sequence size or checksums (affects patching) | M3 |
| U-8 | Which reference player is authoritative for export validation | M8 gate G4 |

### 2.15 Method: how the opcode table will be derived (M2)

This section describes **procedure only**. The byte table itself is M2 work and sits behind the
approval gate — §2.13 recorded the event *vocabulary* from source headers, and deliberately stopped
short of the encoding.

The method, in dependency order:

1. **Locate the sequence in the program image.** VGMTrans exposes `isPossibleAkaoSeq(file, offset)`
   and `guessVersion(file, offset)` (§2.13), which gives a starting heuristic. We then confirm
   addresses against the **real driver**: under emulation, watch the driver read its own sequence
   data, which yields the true base address rather than a guess.
2. **Declare the table from source, not from memory.** Read VGMTrans' `LoadEventMap()` and
   `sub_event_map` (`AkaoSeq.cpp`) and record every opcode as: byte value, event name, operand
   width, operand meaning, and version applicability. Each row gets a source citation — the rule in
   §2.11 applied literally.
3. **Walk with a stateful tracing disassembler.** The walk must model what the format actually does,
   not a simplified view: the stateful delta time (`last_delta_time`, `delta_time_overwrite`,
   `use_one_time_delta_time`, `one_time_delta_time`), the four-deep loop stack, the pattern stack,
   and conditional-jump destinations. **Desync is the primary detector** — a correct walk terminates
   exactly at `EVENT_END` with empty stacks and no bytes consumed past the end. Anything else means
   an operand width is wrong.
4. **Diff against the real driver.** Run the PSF under the reference emulator (M3) and log SPU
   key-on/key-off, volume and pitch writes per tick. Diff that against our decoded event stream
   (M4, §4.4). Disagreements are resolved in favour of the driver — it cannot be wrong about itself.
5. **Require byte-exact re-encoding.** Encode and compare (gate G2). Any opcode that cannot be
   re-encoded exactly is recorded as such rather than silently approximated.
6. **Record encodability per opcode, not just meaning.** For each opcode, note what is *legal to
   write back*: valid operand ranges and the constraint that changing a duration mutates
   `last_delta_time` for all following events (R-7, roadmap §5.5).
7. **Treat the unresolved frontier as opaque.** For the events VGMTrans marks unidentified —
   `FC_0B`–`FC_18`, the `FE_*` families, `E0`–`E2` — preserve the byte ranges **verbatim** through
   the source blob and surgical-patch export. Decode only what the oracle confirms. Never invent
   semantics to make a walk complete.
8. **Fail loudly on unknown bytes.** An unrecognised opcode aborts with offset and context as a
   structured, localized error (§4.8, L-9). It must never produce plausible-looking wrong notes —
   that failure mode is the one this whole method exists to prevent.

### 2.16 Verified: the FF7 sequence format and opcode table (VERSION_1_0)

Reconstructed from VGMTrans `Akao/AkaoSeq.cpp` — `AkaoSeq::LoadEventMap()` for the mnemonics (the
`VERSION_1_0` branch) and `AkaoTrack::readEvent()` for every operand width — then verified by
decoding all 90 songs to a resolution. **[V]**

#### Locating a sequence

A sequence begins with the ASCII signature **`AKAO`**; VGMTrans tests it as the big-endian word
`0x414B414F`. In the FF7 set it sits at the very start of the overlay (89 of 90 files), or at
`+0x10000` in the one file whose overlay is three times larger.

#### Header — `VERSION_1_0`, 0x14 bytes

| Offset | Size | Field |
|---|---|---|
| 0x00 | 4 | `AKAO` |
| 0x04 | 2 | Sequence ID |
| 0x06 | 2 | Size, excluding the first 16 bytes |
| 0x08 | 2 | Reverb type |
| 0x0A | 6 | Timestamp, BCD: year, month, day, hour, minute, second |
| 0x10 | 4 | Track allocation bits, one per track; only the low 24 bits are meaningful |

- **Sequence length = `0x10 + size`.**
- **PPQN = 48** (`setPPQN(0x30)`).
- Track count = popcount of the allocation bits; maximum 24.
- Track pointer table at **0x14**, one 16-bit relative pointer per track:
  **track data offset = `0x14 + i*2 + 2 + relative`.**

#### Notes, ties and rests — bytes 0x00–0x99

Every byte from 0x00 to 0x99 is a note, a tie or a rest, and carries no operands.

| Range | Meaning |
|---|---|
| 0x00–0x82 | Note: `relative key = byte / 11`, delta index = `byte % 11` |
| 0x83–0x8E | Tie, extending the previous note |
| 0x8F–0x99 | Rest |
| 0x9A–0x9F | **Undefined by the format** — VGMTrans aborts the track here, and so do we |

Delta time comes from an eleven-entry table indexed by `byte % 11`:
**`{192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4}`**

Absolute key = `octave * 12 + byte / 11`. The octave starts at 0 and is set by an `Octave` event;
every FF7 track that plays notes sets it explicitly before its first note.

Duration is stateful: it defaults to the delta, reduced by 2 unless *slur* or *legato* is active;
`NextNoteLength` overrides the next note only; `FixedDuration` overwrites the running delta. This
is the round-trip trap described in §2.13.

#### Opcodes — 0xA0–0xFF

**No operands:** `A0` End · `A6` OctaveUp · `A7` OctaveDown · `B3` ResetAdsr · `B6` VibratoOff ·
`BA` TremoloOff · `BE` PanLfoOff · `C2` ReverbOn · `C3` ReverbOff · `C4` NoiseOn · `C5` NoiseOff ·
`C6` PitchModOn · `C7` PitchModOff · `C8` LoopStart · `CA` LoopAgain · `CB` ResetVoiceEffects ·
`CC` SlurOn · `CD` SlurOff · `D0` LegatoOn · `D1` LegatoOff · `D4` PitchSideChainOn ·
`D5` PitchSideChainOff · `D6` PitchToVolumeOn · `D7` PitchToVolumeOff · `DB` PortamentoOff ·
`ED` DrumOff · `F3` F3 (unknown meaning, but harmless) · `F5` OverlayVoiceOff ·
`F9` AlternateVoiceOff

**One operand byte:** `A1` ProgramChange · `A2` NextNoteLength · `A3` Volume · `A5` Octave ·
`A8` Expression · `AA` Pan · `AC` NoiseClock · `AD` AdsrAttackRate · `AE` AdsrDecayRate ·
`AF` AdsrSustainLevel · `B1` AdsrSustainRate · `B2` AdsrReleaseRate · `B5` VibratoDepth ·
`B7` AdsrAttackMode · `B9` TremoloDepth · `BB` AdsrSustainMode · `BD` PanLfoDepth ·
`BF` AdsrReleaseMode · `C0` Transpose · `C1` TransposeRel · `C9` LoopUntil · `CE` NoiseOnDelay ·
`CF` NoiseDelayToggle · `D2` PitchModOnDelay · `D3` PitchModDelayToggle · `D8` Tuning ·
`D9` TuningRel · `DA` PortamentoOn · `DC` FixedDuration · `F2` ProgramChangeNoAttack ·
`F6` OverlayVolumeBalance · `F8` AlternateVoiceOn

**Two operand bytes:** `A4` PitchSlide *(length, signed semitones)* · `A9` ExpressionFade ·
`AB` PanFade · `B0` AdsrDecaySustain · `BC` PanLfo *(rate, type)* · `DD` VibratoDepthFade ·
`DE` TremoloDepthFade · `DF` PanLfoFade · `E8` Tempo *(u16)* · `EA` ReverbDepth *(s16)* ·
`EC` DrumOn *(s16 relative)* · `EE` Jump *(s16 relative)* · `F4` OverlayVoiceOn ·
`FD` TimeSignature *(ticks per beat, beats per measure)* · `FE` Measure *(u16)* ·
`F7` OverlayVolumeBalanceFade

**Three operand bytes:** `B4` Vibrato *(delay, rate, type)* · `B8` Tremolo *(delay, rate, type)* ·
`E9` TempoFade *(length, u16 tempo)* · `EB` ReverbDepthFade *(length, s16 depth)* ·
`EF` CpuConditionalJump *(value, s16 relative)* · `F0` LoopBranch *(count, s16 relative)* ·
`F1` LoopBreak *(count, s16 relative)*

**No established meaning — VGMTrans maps these to `EVENT_UNIMPLEMENTED` and stops parsing:**
`E0`–`E7`, `FA`, `FB`, `FC`, `FF`. We treat them as hard errors rather than skipping, because
guessing an operand width would silently corrupt the rest of the walk. None of them occur
anywhere in the FF7 set, which is why every song decodes.

> **Two u8 fields are not a u16.** `Vibrato`, `Tremolo`, `PanLfo`, `TimeSignature` and several
> fades pack *independent* single-byte fields. Reading the pair as a little-endian word — the
> obvious shortcut — produces plausible but wrong values. The decoder therefore hands consumers
> the **raw operand bytes** and interpretation is done per opcode.

#### Gate result

The decoder is a **tracing disassembler**, so correctness is termination: a correct walk ends at
`End`, or returns to an address it has already decoded (which is what a song's infinite loop *is*).

**Gate M2: all 90 songs decode — 1244 tracks, 193,608 events, 75,923 notes; 119 tracks terminate
at `End` and 1125 at a loop point; zero unknown opcodes, zero desyncs.** **[V]**

Two things fall out of that for free. Loop points are now known for 1125 tracks — useful for the
piano roll and for export. And jingles behave as expected: `203 Good Night, Until Tomorrow!` ends
all 14 tracks with no loop at all.

#### A sanity check worth keeping

`101 The Prelude` decodes its `TimeSignature` as **`ticksPerBeat 48, beatsPerMeasure 4`**. 48 is
exactly the PPQN, giving 4/4. A wrong operand interpretation would not yield a meaningful time
signature, so this doubles as independent confirmation that the operand layout is right — the
kind of self-consistency check the format sometimes offers and that §4.11 asks us to look for.

### 2.17 Verified: the driver is a Psy-Q program, and its kernel surface is bounded

M3 groundwork. The PSF program is not a bare music driver — it is a **complete Psy-Q C runtime
plus linked libraries**, and knowing that changes how we build the reference emulator.

#### The entry point is C runtime startup

Disassembling from the entry PC (`0x800110C0`, page `0x800110C0`):

```
0x800110C0  lui   $v0, 0x8006        ; BSS start
0x800110C4  addiu $v0, $v0, 11788
0x800110C8  lui   $v1, 0x800A        ; BSS end
0x800110CC  addiu $v1, $v1, -364
0x800110D0  sw    $zero, 0($v0)      ; zero-fill loop
0x800110D4  addiu $v0, $v0, 4
0x800110D8  sltu  $at, $v0, $v1
0x800110DC  bne   $at, $zero, -4
0x800110E0  nop
...
0x80011140  lui   $gp, 0x8006        ; global pointer setup
0x80011144  addiu $gp, $gp, 11588
0x80011148  addu  $fp, $sp, $zero    ; frame pointer = stack pointer
0x8001114C  jal   0x80042990         ; call into the library stubs
0x80011150  addi  $a0, $a0, 4        ; delay slot
```

BSS zeroing, `gp` initialisation, `fp = sp`, then a call. That is textbook `__start`, which means
the driver expects a working heap, a stack it computed itself, and a functioning kernel.

#### The `jal` target is the BIOS syscall stub table

```
0x80042990  addiu $t2, $zero, 160    ; $t2 = 0xA0 — the kernel's A0 entry vector
0x80042994  jr    $t2                ; transfer to the kernel
0x80042998  addiu $t1, $zero, 57     ; delay slot: function number 0x39
0x8004299C  nop
```

The C runtime emits one such thunk per kernel function. This is exactly how the HLE BIOS must
work: **intercept PC at `0xA0`/`0xB0`/`0xC0` and dispatch on `$t1` (R9)**, returning in `$v0` (R2).

#### What we found in the image

| Check | Result |
|---|---|
| Linear disassembly from the entry point | **400 consecutive instructions, zero unexpected** — a wrong decode would derail almost immediately |
| Idle self-branch (`beq $zero,$zero,-1` + `nop`) — the pattern the spec documents | **Exactly one**, at `0x801B81C8`, in the whole 1.9 MB image |

#### The kernel surface, enumerated

Scanning for the stub pattern yields **54 distinct kernel functions**: 21 on the `A0` vector, 32 on
`B0`, 1 on `C0`. Function names below are from Nocash's
[PSXSPX BIOS Function Summary](https://www.problemkaputt.de/psxspx-bios-function-summary.htm). **[V]**

| Vector | Functions the driver links |
|---|---|
| **A0** (21) | `13` SaveState · `17` strcmp · `18` strncmp · `1B` strlen · `27` bcopy · `2A` memcpy · `2B` memset · `2E` memchr · `2F` rand · `30` srand · `39` **InitHeap** · `3F` printf · `44` FlushCache · `49` GPU_cw · `70` _bu_init · `72` CdRemove · `9F` SetMemSize · `A1` SystemErrorBootOrDiskFailure · `AB` _card_info · `AC` _card_async_load_directory · `AD` set_card_auto_format |
| **B0** (32) | `07` DeliverEvent · `08` OpenEvent · `09` CloseEvent · `0A` WaitEvent · `0B` TestEvent · `0C` EnableEvent · `0D` DisableEvent · `12` InitPad · `13` StartPad · `14` StopPad · `15` OutdatedPadInitAndStart · `16` OutdatedPadGetButtons · `17` ReturnFromException · `18` SetDefaultExitFromException · `19` SetCustomExitFromException · `20` UnDeliverEvent · `32` FileOpen · `34` FileRead · `35` FileWrite · `36` FileClose · `38` exit · `3F` std_out_puts · `41` FormatDevice · `42` firstfile · `43` nextfile · `45` FileDelete · `4A` InitCard · `4B` StartCard · `4C` StopCard · `4E` write_card_sector · `50` allow_new_card · `5B` ChangeClearPad |
| **C0** (1) | `0A` ChangeClearRCnt |

**Read this as an upper bound, not a to-do list.** Pad, memory-card, CD-ROM, file and GPU
functions are present because the *linker* pulled in whole libraries — their presence does not mean
the music path calls them. Which ones are actually reached is something only running the code can
tell us, and that is precisely what M3 is for. **[C]**

Two consequences for M3:

1. **The HLE BIOS surface is bounded and known.** We are not emulating a PlayStation; we are
   providing a specific, finite set of kernel calls, which is what risk R-12 asked for.
2. **Some of those functions must be harmless no-ops, not faithful implementations.** The PSF spec
   forbids the driver from touching the GPU, CD-ROM and SIO (§2.6). If a linked-in stub is reached
   anyway, the HLE must return a safe value rather than attempt real hardware.

The event functions (`OpenEvent`, `WaitEvent`, …) and `ChangeClearRCnt` are the ones that matter
most: they are how a PS1 program waits for VBlank and root-counter interrupts, which is the clock
the sequencer runs on.

### 2.18 Verified: the driver executes on the reference machine

M3 progress. The R3000 core, the memory map and the HLE kernel now run the real driver, within the
surface the PSF spec documents (§2.6): CPU, 2 MB RAM, scratchpad, kernel vectors, SPU observation.

| Check | Result |
|---|---|
| Instructions executed | **5,000,000** with **0 unmapped reads, 0 unmapped writes, 0 unknown opcodes** |
| Determinism | two identical runs produce identical output (NFR-2) |
| Kernel calls reached | **8** — out of the 54 the driver links against |

Those 8 are the initialisation sequence, and they confirm §2.17's framing that the enumeration was
an upper bound rather than a to-do list: **46 of the 54 linked-in kernel functions are never
called at all.**

| Vector | Function | Call |
|---|---|---|
| A0 | `13` | SaveState |
| A0 | `39` | **InitHeap** |
| A0 | `72` | CdRemove |
| B0 | `08` | **OpenEvent** |
| B0 | `0C` | **EnableEvent** |
| B0 | `19` | SetCustomExitFromException |
| B0 | `5B` | ChangeClearPad |
| C0 | `0A` | **ChangeClearRCnt** |

It also issued **182 SPU register writes across 167 distinct registers** — voice parameter
initialisation, not yet note activity.

#### Where it stops, and why that is the expected answer

The driver settles into a spin-wait and never leaves it:

```
0x800294A4  lhu   $v0, 196($gp)     ; load a flag
0x800294AC  bne   $v0, $zero, -3    ; loop until it becomes non-zero
0x800294B0  nop                     ; <- where it sits
0x800294B4  jr    $ra
```

`ChangeClearRCnt`, `OpenEvent` and `EnableEvent` were all called, so the driver registered for an
interrupt and is now polling a flag that **the interrupt handler we have not written yet** would
set. Interrupt and event delivery is the next piece of M3, and this loop is the concrete reason
for it rather than a guess.

Worth noting for later: this polling loop is *not* the idle self-branch of §2.13 — that pattern is
`beq $zero,$zero,-1`, a single-instruction spin. The driver uses both kinds of wait, so host-time
conservation should eventually recognise tight polling loops generally and not only the documented
literal pattern.

### 2.19 The driver's transfer architecture, and why the HLE must deliver interrupts

Continuing M3. The spin-wait of §2.18 turned out to be the end of a chain worth documenting,
because it names precisely what the emulator is missing.

#### The wait is for an asynchronous transfer callback

| Address | What it does |
|---|---|
| `0x80062E08` | The busy flag, `196($gp)` with `$gp = 0x80062D44` |
| `0x800293F4` | Sets the flag to **1**, stores a callback, then calls `0x80038FEC(0x800293D0)` |
| `0x800293D0` | The callback: **clears** the flag to 0 |
| `0x80038FEC` | Callback setter — stores its argument at `0x8005AB2C` |
| `0x80038F04` | Transfer entry: clamps the length to `0x7EFF0`, calls `0x80036CA8` |
| `0x80036CA8` | Dispatch wrapper issuing commands 1, 2 and 3 to `0x80036A18` |
| `0x800294A4` | The waiting loop: `lhu $v0,196($gp)` / `bne $v0,$zero,-3` |

Note the branch polarity: `bne` means it loops **while the flag is non-zero**, so it is waiting for
the flag to *clear*. Measured during the stall, the flag reads **1**. So: an asynchronous transfer
was submitted, a completion callback was registered, and the driver is waiting for that callback to
run. It never does, because nothing in our machine completes the transfer.

#### The kernel's interrupt mechanism, from the source of record

From Nocash's PSXSPX pages — [Event Functions](https://problemkaputt.de/psxspx-bios-event-functions.htm),
[Control Blocks](https://problemkaputt.de/psxspx-bios-control-blocks.htm) and
[Interrupt/Exception Handling](https://problemkaputt.de/psxspx-bios-interrupt-exception-handling.htm) — **[V]**

**EvCB layout** (0x1C bytes):

| Offset | Field |
|---|---|
| 0x00 | class |
| 0x04 | status — `0` free, `0x1000` disabled, `0x2000` enabled/busy, `0x4000` enabled/ready |
| 0x08 | spec |
| 0x0C | mode — `0x1000` run the callback and stay busy; `0x2000` no callback, mark ready |
| 0x10 | callback function pointer |

**Event classes that matter here:** `F0000001` IRQ0 VBLANK · `F0000004` IRQ3 DMA · `F0000005`
IRQ4 RCnt0 · `F0000006` IRQ5/6 RCnt1 · `F0000008` IRQ7 controller · **`F0000009` IRQ9 SPU** ·
`F0000010` exception · `F2000000/1/2/3` root counters 0–3.

**Specs:** `0001` counter reached zero · `0002` interrupted · `0020` command completed · `1000`
general interrupt · `4000` syscall instruction.

`DeliverEvent(class, spec)` triggers every enabled event whose class and spec match: mode `0x1000`
runs the callback, mode `0x2000` marks the event ready.

#### What the driver registered for

Its single `OpenEvent` call is:

```
class = 0xF0000009   IRQ9, the SPU interrupt
spec  = 0x00000020   "command completed"
mode  = 0x00002000   ready-flag mode, no callback
func  = 0
```

So this is **not** a VBlank callback. The driver waits on SPU completion.

#### The finding that decides the design

**The exception vector region at `0x80000080` is empty** — the driver installs no handler and
relies entirely on the kernel's, which is the part we HLE. Confirmed by inspecting
`0x80000000`–`0x8000007F` after the run: every word is zero.

Therefore interrupt delivery **cannot** work by vectoring the CPU into the kernel's exception
entry — there is no code there. The HLE must perform the kernel's interrupt-to-event delivery
itself: raise the IRQ, and call `DeliverEvent` with the matching class and spec.

That is the next piece of M3, and it is now a precisely specified task rather than a guess:

1. `OpenEvent`/`CloseEvent`/`EnableEvent`/`DisableEvent`/`TestEvent`/`WaitEvent`/`DeliverEvent`/
   `UnDeliverEvent` against real `EvCB` structures in guest RAM.
2. An interrupt controller: `I_STAT`/`I_MASK` gating, `SYS(01)`/`SYS(02)` critical sections via
   COP0 `SR` bits 2 and 10.
3. SPU transfer completion raising IRQ9 and delivering `(F0000009, 0020)`, which should let the
   driver's registered callback run and clear the busy flag.

The current stub returns 0 from `OpenEvent`, so the driver then called `EnableEvent(0)` with a
bogus handle — meaning its event path has never actually worked in our machine. Fixing the event
functions may change behaviour well beyond this one stall.

#### Progress: the event path now works

The kernel event functions are implemented against real `EvCB` structures in guest RAM, and the
change is visible immediately in the trace:

| | Before | After |
|---|---|---|
| `OpenEvent(0xF0000009, 0x20, 0x2000, 0)` returns | `0` (stub) | **`0x80000100`** — a live `EvCB` |
| `EnableEvent` receives | `0` — a bogus handle | **`0x80000100`** — the real one |
| Event status after the SPU IRQ | — | **`0x4000`, enabled/ready** |

Three implementation points that mattered, each found by measurement rather than reasoning:

1. **Invalid handles must be ignored, not acted on.** The kernel documents `CloseEvent`,
   `EnableEvent` and `DisableEvent` as returning 1 even for a stale handle. Writing a status word
   through a handle of `0` would have silently corrupted low RAM.
2. **An IRQ must not be consumed just because nobody was listening yet.** The SPU interrupt is
   raised during transfer setup, *before* `OpenEvent` runs. Acknowledging it at that point threw
   it away permanently. The pending flag is now left in `I_STAT` so a later `EnableEvent` still
   picks it up.
3. **Event delivery is not gated by `I_MASK`.** The driver registers for the SPU interrupt (IRQ9)
   but enables only VBLANK and DMA in `I_MASK` (final value `0x00000009`). Gating on `I_MASK`
   would mean its event can never fire. This is consistent with the documented behaviour of the
   kernel's `DefaultInterruptHandler`, which is described as "totally bugged" and as randomly
   triggering events.

#### Remaining blocker: the transfer routine polls SPUSTAT

The stall itself is unchanged, because marking the event ready is not what clears the driver's
busy flag. Disassembling the transfer path shows what it is waiting on:

```
0x800366C0  lui   $v0, 0x8005
0x800366C4  lw    $v0, 0xAAF4($v0)     ; SPU base (0x1F801C00) held in a global
0x800366CC  lhu   $v1, 0xAB0C($v1)
0x800366EC  lhu   $a1, 0x01AE($v0)     ; read SPUSTAT  (0x1F801DAE)
0x800366F4  sh    $v1, 0x01A6($v0)     ; write transfer start address (0x1F801DA6)
0x800366FC  andi  $s3, $a1, 0x07FF     ; keep SPUSTAT bits 0..10
```

So the transfer routine reads **SPUSTAT and inspects its low eleven bits**. Our machine returns 0
for that register unconditionally, which is almost certainly why the transfer never reports
completion and the callback that clears the busy flag never runs.

Next step is therefore concrete: model the SPU transfer handshake — what SPUSTAT reports while a
transfer is pending and when it completes — rather than treating the SPU as a write-only log.

#### Progress: the SPU register file, and the driver's own diagnostics

The SPU is now a real register file rather than a write-only log, and the driver's behaviour
changed immediately. The reason a log was not enough is visible in its code:

```
0x80036AB8  lhu   $v0, 0x1A6($a1)   ; read the transfer start address back
0x80036AC8  beq   $v0, $a0, +9      ; wait until it matches what was written
0x80036AD4  sltiu $v0, $v1, 3841    ; with a 3841-iteration timeout
```

The driver **polls registers back** instead of assuming its writes took effect. A write-only log
returned 0 forever, so the poll ran to its timeout on every transfer.

Two register facts fell out of the same disassembly:

| Register | Finding |
|---|---|
| `0x1F801DAA` | **SPUCNT**, not `0x1F801D80` as assumed. Its **bits 4 and 5 (`0x30`) are the transfer busy flags** — set to start a transfer, cleared when it completes |
| `0x1F801DAE` | SPUSTAT: bits 0–5 transfer address, bit 6 IRQ flag, **bit 10 data-transfer busy**, bits 11–15 mirror SPUCNT |

**The driver also prints exactly what it is waiting for.** Its timeout helper emits
`SPU:T/O [%s]`, and the format arguments in the image enumerate its wait conditions:

```
wait (reset)          wait (wrdy H -> L)
wait (dmaf clear/W)   wait (IRQ/ON)        wait (IRQ/OFF)
```

Observed during the stall: **`SPU:T/O [wait (dmaf clear/W)]`**.

#### The remaining blocker: DMA channel 4

With the register file in place, the driver now reaches a stage it never reached before — it
starts a real DMA transfer:

| Address | Register |
|---|---|
| `0x1F8010C0` | DMA channel 4 MADR (source address) |
| `0x1F8010C4` | DMA channel 4 BCR (block control) |
| `0x1F8010C8` | DMA channel 4 CHCR (channel control — transfer start) |
| `0x1F801014` | SPU delay / transfer trigger |

It then waits for that transfer to complete and **times out**, because we do not perform channel-4
DMA at all. So the sequence is fully mapped: SPU register init → transfer address and data setup →
**DMA channel 4 transfer**, which is where it stops.

This closes the loop with §2.6: the PSF specification explicitly lists **"DMA channel 4 (SPU)"** as
part of the emulation surface, and it turns out to be exactly the missing piece. The scope note
written in Phase 0 was right — the omission was ours, not the spec's.

Also consistent: the driver enables `I_MASK = 0x00000009`, i.e. **VBLANK (bit 0) and DMA (bit 3)**.
The DMA interrupt being enabled now makes sense — it is waiting on a DMA completion.

#### Progress: channel-4 DMA, readable I/O, VBlank, and an instrumented way to find blockers

Four pieces landed, and the last one changes how we debug this.

| Piece | Evidence it works |
|---|---|
| **DMA channel 4 (SPU)** | On a CHCR start bit, the block is copied into the SPU transfer data register, the busy bit clears and IRQ3 is raised. Observed: **1 transfer, 32 halfwords into SPU RAM** |
| **Readable I/O registers** | Ordinary I/O is now stored, not just counted — because the driver polls registers back rather than trusting writes |
| **VBlank (IRQ0)** | **26 VBlanks over 14.97 M cycles** — 14.97 M / 33.8688 MHz × 60 Hz = 26.5, so the rate is right. The refresh rate comes from the region marker (§2.3) |
| **Hot-PC sampling** | Answers "where is it actually spinning?" directly |

That last one is the most useful addition. Sampling the PC every 64 instructions shows:

```
0x800294AC  180166 sample(s)      <- the stall
0x800110E0     977 sample(s)
0x800110D0     977 sample(s)
```

**99% of all execution is one instruction.** That turns "the driver is stuck somewhere" into a
single address, and it is the method to reach for whenever a wait is suspected.

It also settles a misreading of mine: the flag at `0x80062E08` is set by

```
0x800293F8  ori   $v0, $zero, 0x0001
0x80029408  sh    $v0, 196($gp)      ; writes 1 — "sh $2" is $v0, which is 1
```

so the value is consistent with only two writers (1 to set, 0 to clear). The stall is genuinely
"the completion callback never runs".

#### A bug of ours, found by reading the wait condition

The transfer path waits for a *specific* SPUCNT value, not for a flag to clear:

```
0x80036BA8  lhu   $v0, 426($a1)     ; read SPUCNT
0x80036BB0  andi  $v0, $v0, 0x0030  ; mask bits 4/5
0x80036BB4  beq   $v0, $a0, +9      ; wait until they EQUAL 0x20 or 0x30
0x80036BD4  bne   $v0, $a0, -7      ; loop while they differ
```

Our first SPUCNT model *cleared* bits 4/5 when a transfer "completed", which made that comparison
unsatisfiable — a self-inflicted timeout. That is fixed, but the driver still times out, so at
least one more expectation is unmet.

#### Status

Channel-4 DMA, readable I/O registers, VBlank and the sampling instrumentation are all in and
verified individually. The driver still stalls at `0x800294AC`, with its `SPU:T/O [wait (dmaf
clear/W)]` message still firing, so the transfer completion path is still not satisfied.

Next: trace the `dmaf` wait specifically. It is not a poll of any I/O address (only 3 distinct I/O
reads occur, each once) and it is not SPUSTAT (never read), so it is polling memory — and the
hot-PC method above is how to find which address.

#### The interrupt architecture, fully traced — and the cause of the stall

This is the answer to the M3 stall, and it was visible in our own kernel-call log the whole time.

The driver runs its own interrupt subsystem. Registration is `0x8003D51C(irq, handler)`, which
saves `I_MASK`, clears it, stores the handler, and re-enables the IRQ:

```
0x8003D534  addiu $a1, $a1, 1200     ; per-IRQ handler table base = 0x800504B0
0x8003D53C  addu  $a0, $v0, $a1      ; &table[irq]
0x8003D57C  lhu   $v1, 0($v0)        ; read I_MASK (cached at 0x8005153C = 0x1F801074)
0x8003D580  sh    $zero, 0($v0)      ; *I_MASK = 0    (critical section)
0x8003D594  sw    $s2, 0($a0)        ; table[irq] = handler
0x8003D5A4  sh    $v0, 44($a1)       ; I_MASK |= 1 << irq
```

The layout it uses, confirmed by reading guest RAM after a run:

| Address | Contents |
|---|---|
| `0x800504AC` | `0x00000001` |
| `0x800504B0` | handler[0] = `0x8003D828` (VBlank) |
| `0x800504BC` | **handler[3] = `0x8003D948` (DMA)** — the one we are waiting for |
| `0x800504DC` | `I_MASK` shadow (11 entries × 4 bytes from `0x800504B0`) |
| `0x800504E4` | the `HookEntryInt` structure |
| `0x800504E8` | **`0x800514C4`** — the driver's own exception dispatcher |

That dispatcher is installed with a kernel call. From our kernel-call log:

```
0xB0  0x5B  1   0x00000000  0x800504B0
0xB0  0x19  1   0x800504E4  0x0000041A
```

`B0:0x19` is **`HookEntryInt`**, and the argument is the structure at `0x800504E4` — which sits
exactly where it should, immediately after the eleven-entry handler table. Our HLE does not
implement it; it falls through the `default` arm, is recorded as an unknown call, and returns 0.
The hook is therefore never installed.

**Two independent defects, either of which alone would explain the stall:**

1. `HookEntryInt` (B0:0x19) is not implemented, so the driver's dispatcher is never registered.
2. More fundamentally, the HLE never transfers control into guest code on an interrupt. It only
   marks kernel events ready. So even a correctly registered handler could never run.

The driver's flow is now fully understood: register a DMA-completion handler
(`table[3] = 0x8003D948`), enable IRQ3 in `I_MASK`, start the transfer, and wait for the handler to
clear its busy flag. We complete the DMA and raise IRQ3, but nothing ever dispatches it, so the
handler never runs and the wait never ends.

**The fix is concrete and bounded**: implement `HookEntryInt`, and dispatch interrupts into guest
code — on a pending, enabled IRQ, invoke the hooked handler with a valid return path, let it run to
completion, then acknowledge `I_STAT`. The dispatched handler will walk the driver's table, call
`0x8003D948`, and clear the flag.

Why this was missed for so long: the two calls look like noise in a list of nine kernel calls, and
`0x800504B0` appears **only** in its own registrar, so static searching for its reader finds
nothing — precisely because its reader is reached through the kernel hook we failed to install.

### Correction: `B0:0x19` is not an interrupt hook

The paragraph above is superseded. Chasing it one step further, with the documented kernel
function table, showed the identification was wrong:

* `B(0x19)` is **`SetCustomExitFromException(addr)`**, not an entry-point hook. It sets the "Exit"
  structure the kernel applies once its exception handler finishes. The structure is a
  SaveState-format register block: `+00 r31/ra`, **`+04 r28/sp` (exception stacktop − 4)**,
  `+08 r30/fp`, `+0C r16..r23`, `+2C gp`.
* So the `0x800514C4` at `+04` is a **stack pointer, not code**. Jumping to it — which an earlier
  attempt here did — executed a zero-filled region and ran off the end into data, faulting with
  `unknown opcode 0x00000001 at 0x800515B4`.
* `B(0x5B)` is `ChangeClearPAD`, so the second suspicious call is unrelated to interrupts; its
  `0x800504B0` in `$a1` is leftover register content, not an argument.

The attempted fix was reverted in full, including the guest-interrupt-dispatch machinery that the
misreading had motivated, because it would have been dead code. **The mechanism by which the
driver's own per-IRQ handler table (`0x800504B0`) is walked therefore remains unidentified** —
nothing in the psflib reads it, and nothing in any of the 90 song overlays does either.

### Limitation found by the M5 encoder: the decoder's walk is a single path

Gate G2 (M5) surfaced a real limitation in M2's completeness, and it is recorded here rather than
left in a gate's output.

The decoder walks **one arm of each conditional branch** and stops at the first address it has
already visited. Measured over the full fixture set, that walk accounts for roughly **78% of the
event region**. A further **~21%** is code the format's own control-flow rules reach — computed
branch destinations (`EE`/`EF`/`F0`/`F1`) and their fall-through — but which the traced path never
visits, sitting in alternate paths and repeated loop bodies. The residue is structural: the
per-track index table in `[0x18, first track start)`.

**This qualifies M2's green result.** The M2 gate proves that every byte the walk reaches decodes
with a known opcode, that no track desynchronises, and that the event stream terminates — it does
**not** prove that the walk reaches every event in the image. Events living only on untaken
branches are not in the decoded model, and therefore are not in the 193,608-event / 75,923-note
figures.

Closing the gap is **decoder work, not encoder work**: follow every control-flow transfer rather
than one path. Until that is done, no encoder can reproduce those bytes from the model alone, and
the honest options are to extend the model or to declare the gap — which is what the M5 encoder
does, with an explicit `SourceOverlay` that copies only byte ranges no decoded event claims. An
overlay range that overlaps an event-determined byte is rejected, so a decoding regression cannot
hide behind the copy.

#### The gap, measured

`akao_seq.h` now exposes `measureCoverage()`, which walks the sequence twice — once from the
decoded model, once following **both** arms of every conditional branch — and reports the
difference. `psfinfo --coverage` prints it per song and `--coverage-gate` asserts it.

Over all 90 songs:

| Measure | Bytes |
|---|---|
| Determined by the decoded model | 230,618 |
| Reachable through the format's control flow | 292,788 |
| **Unmodelled gap** | **62,170 (21.2% of reachable)** |
| Structural (per-track index table) | 2,488 |
| **Reachable bytes with no established opcode** | **0** |

28 of 90 songs are fully modelled. The distribution is very uneven:

| Song | Modelled | Reachable | Coverage |
|---|---|---|---|
| 417 World Crisis | 17,013 | 17,547 | 97.0% |
| 901 The Special Pose! | 181 | 211 | 85.8% |
| 415 The Birth of God | 5,847 | 7,812 | 74.8% |
| 418 Staff Roll | 5,070 | 13,460 | 37.7% |
| **416 One-Winged Angel** | **3,284** | **12,031** | **27.3%** |

The `unknown reachable = 0` result is itself a strong check on the opcode table: **every one of the
292,788 reachable bytes decodes to an opcode with an established meaning**, including all the code
the traced walk never visits. A single wrong operand width anywhere in the table would desynchronise
the walk and produce unknown opcodes.

**The practical consequence is larger than a re-encoding inconvenience.** One-Winged Angel's model
covers only 27% of its reachable code, so the transcription for that song — and, less severely, for
the 62 songs with any gap — is missing events. The note counts in §2.19 (193,608 events, 75,923
notes) are therefore a floor, not a total, and per-song figures are unreliable for the badly
covered songs.

**Gate**: `gate_decoder_coverage` asserts that every reachable byte decodes and that coverage stays
at or above 78%. It asserts a floor rather than zero on purpose — the gap is known and real, and
raising the floor is how closing it gets locked in. See docs/04.
