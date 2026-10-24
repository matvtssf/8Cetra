# 139 — Impulse Tracker (.it): the container reader, decoded fields and the corpus census

**Status:** implementation record for the CONTAINER READER workstream of the Impulse Tracker round,
2026-10-24. The product code described here is `core/src/codec/it/it_module.cpp` against the frozen
interface `core/include/akseq/codec/it/it_module.h` (docs/83 §2: a driver is a pure function of its
bytes). Mapping the decoded container onto the canonical song model is `it_import` (docs/140) and writing
a module back out is `it_write` (docs/141); neither is this document. This is the whole parser — not a
stage — and §8 records the verification.

**Scope.** Any Impulse Tracker module in the user's corpus under `I:\music work`: IT 2.00–2.15 files,
files from OpenMPT/Schism/pyIT/spc2it that write the IT format, sample-mode and instrument-mode modules,
8/16-bit, mono/stereo, uncompressed and compressed samples, modern and pre-2.04 instrument headers. The
format authority is ITTECH.TXT; effect *semantics* (what `Hxy` does per tick) deliberately are not decoded
here and belong to the importer.

**Fixtures are never committed** (dossier D9). The corpus lives on the user's music drive and is read
in place, read-only, by the test; the specification tests build their bytes by hand in `tests/it_module.cpp`.

## 0. Sources of truth

| source | what it establishes |
|---|---|
| ITTECH.TXT, Jeffrey Lim (IT 2.14/2.15) — read via the [Schism Tracker wiki copy](https://github.com/schismtracker/schismtracker/wiki/ITTECH.TXT) and the [IT 2.04 format documentation](https://ftp.modland.com/pub/documents/format_documentation/Impulse%20Tracker%20v2.04%20%28.it%29.html) | every offset, the pattern cell packing, the sample flags/conversions, the envelope layout |
| OpenMPT `soundlib/Load_it.cpp`, `soundlib/ITTools.cpp/h`, `soundlib/ITCompression.cpp` (the modern continuation of ModPlug's loader; fetched from the OpenMPT repository and read, **not copied**) | the exact struct layouts (554-byte instrument, 82-byte envelope, 80-byte sample), envelope carry/filter bits, the pre-2.04 instrument layout, the two decompressors, the pre-2.14 bogus-stereo workaround |
| ITTECH/schismtracker `pm/itsex.c` (Tammo Hinrichs/KB, derived from Cubic Player) | the compressed-sample block framing and the three bit-width methods |
| user's `I:\music work\spc\it2amk\pyIT.py` + `pyitcompress.py` (read-only, independent code) | a second reading of the header/tables and the byte-level compression stream |
| the corpus itself (150-file census, §5) | which of the format's optional paths actually occur, and what "supported" has to mean |

## 1. File layout (ITTECH "Impulse Header Layout")

```
0x000  "IMPM"
0x004  song name, 26 bytes (NUL padded; may contain embedded NULs)
0x01E  highlight minor (rows per beat)     0x01F highlight major (rows per measure)
0x020  u16 OrdNum    0x022 u16 InsNum    0x024 u16 SmpNum    0x026 u16 PatNum
0x028  u16 Cwtv (created with: 0yxx = IT y.xx, 0x4xyy = pyIT, 0x5xyy = OpenMPT, ...)
0x02A  u16 Cmwt (compatible with: the format generation the file uses; < 0x200 = old instruments)
0x02C  u16 Flags     0x02E u16 Special
0x030  u8 GV, MV, IS, IT, Sep, PWD
0x036  u16 message length       0x038 u32 message offset      0x03C u32 reserved
0x040  64 x u8 channel panning (bit 7 = disabled; 100 = surround; 0xFF = not configured)
0x080  64 x u8 channel volume
0x0C0  OrdNum x u8 order entries (0..199 pattern, 200..253 invalid, 254 "+++", 255 "---" end)
       InsNum x u32 instrument-header offsets       (0 = empty slot)
       SmpNum x u32 sample-header offsets           (0 = empty slot)
       PatNum x u32 pattern offsets                 (0 = absent 64-row pattern slot)
       then, at their own offsets: song message, patterns, instrument headers, sample headers, sample data
```

The reader validates the header tables before touching anything else: an IT file whose order list and
three offset tables do not fit in the buffer is `Code::CorruptHeader`; counts above IT's ceilings
(256 orders / 256 instruments / 256 samples / 240 patterns, the values in `it_module.h`) are
`CorruptHeader` too. Everything after that point is recoverable and diagnosed.

**Order list.** Entries are kept RAW in `Module::orders`. An entry that is a valid pattern number but
`>= PatNum` (the 150-file census sample has 16 such entries across 12 files; e.g. `16bitsongtest.it` has
`OrdNum` 6 with `PatNum` 5 so order 5 = pattern 5 does not exist) is kept and diagnosed; the pattern list
is never resized. Entries 200..253 are not pattern numbers under ITTECH and are diagnosed separately.

## 2. Patterns (ITTECH "Impulse Pattern Format")

Each pattern is `{u16 packed length, u16 rows, u32 reserved}` followed by the S3M-style channel stream:

```
channel byte b:
  b == 0                        end of row
  channel = (b - 1) & 63
  b & 0x80                      a new u8 mask byte follows for this channel
mask bits:
  1 note, 2 instrument, 4 volume/pan column, 8 effect + parameter
  16 note, 32 instrument, 64 volume, 128 effect  = repeat the last value written on this channel
```

The mask is per channel and persists until a channel byte with bit 7 replaces it; the "last value"
memory is per channel and persists across rows (ITTECH). The parser resolves the repeats into the
effective values in each `Cell`, so a consumer never sees a repeat bit:

* Explicit note bytes: 0..127 are pitches. IT's player accepts 120..127 although the editor stops at
  B-9 (`kNoteMax` = 119); one corpus module (`eb_alth.it`, 136 cells) uses them, so they are preserved
  and a consumer must range-check. 254 = note cut, 255 = key-off, and every other byte >= 128 is IT's
  note fade (normalised to `kNoteFade` = 253).
* Instrument 0 with the mask bit set is stored as `kNone` (the file's own "no instrument"); a repeat
  with no history stays `kNone` (the file is malformed there, not the parser).
* The volume column is kept RAW: 0..64 is a volume, 65..124 volume-slide commands, 128..192 panning,
  193..202 tone portamento, 203..212 vibrato depth. The effect column is kept RAW too: 1..26 = A..Z,
  0 = the column is present but carries no effect. Effect *memory* is already applied by the file's own
  repeat bits; interpreting the values is the importer's job (it needs `oldEffects`, `linearSlides` etc).
* `Pattern::channels` is the highest channel addressed anywhere in the pattern, +1; a present pattern
  always has `rows` rows, each `channels` cells wide, and `Pattern::cell(row, channel)` answers an empty
  cell for anything outside that rectangle. A pattern offset of 0 is `present == false`, `rows == 64`,
  no cells — IT's "empty slot" is a real pattern number, so the index space is preserved.
* Defensive ceilings: rows are clamped to 1024 (IT's editor range is 32..200; a corrupted u16 is
  diagnosed), and a packed length past EOF is clamped to the available bytes and diagnosed. A stream
  that runs out mid-cell diagnoses the last complete row.

## 3. Instruments (ITTECH "Impulse Instrument Format")

Modern header (Cmwt >= 0x200, 554 bytes):

```
0x000 "IMPI"      0x004 filename[13]   0x011 NNA   0x012 DCT   0x013 DCA   0x014 u16 FadeOut
0x016 PPS (i8)    0x017 PPC           0x018 GbV   0x019 DfP   0x01A RV    0x01B RP
0x01C u16 TrkVers 0x01E u16 NoS       0x020 name[26]
0x03A IFC  0x03B IFR  0x03C MCh  0x03D MPr  0x03E u16 MIDIBank
0x040 keyboard[120 x {u8 note, u8 sample}]
0x130 volume envelope (82)   0x182 panning envelope (82)   0x1D4 pitch envelope (82)
0x226 four padding bytes (OpenMPT: "dummy", used as its "XTPM" extended-instrument marker)
```

Envelope (82 bytes): `{u8 flags, u8 nodeCount, u8 loopBegin, u8 loopEnd, u8 sustainBegin,
u8 sustainEnd, 25 x {i8 value, u16 tick}, u8 reserved}`. Flags: 1 enabled, 2 loop, 4 sustain,
8 carry; on the PITCH envelope only, 0x80 marks a filter envelope. The fields map to `Envelope`:
`enabled/loopEnabled/sustainEnabled/carry/filter`, loop and sustain node indices, `pointCount`,
`points[]`.

**Carry (bit 3).** IT 2.14+ stores node values as signed differences from the previous node when bit 3 is
set. The parser accumulates them into absolute values (on the raw signed value, before the per-kind
normalisation) and records the flag so a writer can reproduce the file. Verified against OpenMPT
(`ITEnvelope::envCarry = 0x08`) and against the corpus (3 panning envelopes and 1 volume envelope carry).
**Bit 7 is not carry:** on a pitch envelope it declares a filter envelope (`Envelope::filter`).

**Per-kind node values.** ITTECH gives the stored ranges; the interface documents the output ranges:
volume 0..64 (clamped), panning 0..64 (the file's signed value + 32, so 32 = centre), pitch -32..+32
(stored signed, kept signed). Node ticks are the file's u16.

**Keyboard map.** 120 `{note, sample}` pairs: `keyboardNote` is the transposition (0..119; a byte above
B-9 is invalid and falls back to the written key, as OpenMPT does), `keyboardSample` is the 1-based
sample number with 0 = no sample.

**The four trailing bytes at 0x226 are not IT auto-vibrato.** In an IT module auto-vibrato is a SAMPLE
property. IT writes padding there and OpenMPT stores its extended-sample-map marker in them; the fields
`Instrument::vibrato*` are still filled RAW from those bytes for the writer's benefit, with a diagnostic
when the "XTPM"/"MPTX" marker is found (the extended map's high sample-number bytes are then ignored —
IT cannot address more than 256 samples anyway).

**Pre-2.04 header (Cmwt < 0x200).** Same 554-byte size but a different layout (ITTECH "Old Impulse
Instrument Format"): envelope flags at 0x11, loop/sustain node numbers at 0x12..0x15, u16 FadeOut at
0x18, NNA 0x1A, DNC 0x1B, name 0x20, keyboard 0x40, a 200-byte pre-computed envelope image at 0x130
(not decoded — it is an interpolation cache), and the real volume-envelope nodes as 25 `{u8 tick,
u8 value}` pairs at 0x1F8 terminated by tick 0xFF. The reader decodes the name, filename, keyboard,
NNA/DNC, fade-out, flags/loop numbers and those nodes; it sets global volume to full scale and the pan to
"derive", and diagnoses that the instrument is in the old format. The corpus contains **no** old-format
module (measured §5); the path is tested synthetically. IT 1.xx instruments have no NNA action beyond
NNA/DNC and no panning model, so `dca`, PPS/PPC and the filter fields are left at their IT defaults.

## 4. Samples (ITTECH "Impulse Sample Format")

80-byte header:

```
0x00 "IMPS"   0x04 filename[13]   0x11 GvL   0x12 flags   0x13 Vol   0x14 name[26]
0x2E Convert  0x2F DfP            0x30 u32 Length(frames)   0x34 loopBegin   0x38 loopEnd
0x3C u32 C5Speed   0x40 u32 sustainBegin   0x44 u32 sustainEnd   0x48 u32 data pointer
0x4C ViS   0x4D ViD   0x4E ViR   0x4F ViT
```

Flags: 1 sample associated, 2 16-bit, 4 stereo, 8 compressed, 16 loop, 32 sustain loop, 64 ping-pong
loop, 128 ping-pong sustain loop. Convert: 1 signed (IT 2.02+), 2 big-endian 16-bit, 4 delta PCM for an
uncompressed sample / **IT 2.15 decompressor** for a compressed one, 8 PTM 8-bit-to-16-bit delta,
16 TX-Wave 12-bit (diagnosed, not decoded), 32 stereo prompt (ignored). Length and loop points are in
FRAMES; `loopEnd` is the frame after the loop.

**Decoded PCM** is canonical signed 16-bit, interleaved when `channels == 2`, at the sample's own
`c5Speed` (0 is replaced by IT's default 8363 and diagnosed by ITTECH convention, not by a message).
The conversion pipeline is: stored codes (channel-planar) -> delta integration modulo the sample width
(only for uncompressed converts) -> signed/unsigned -> 16-bit. 8-bit signed values become `value << 8`,
8-bit unsigned `(value - 128) << 8`, 16-bit unsigned `value - 32768`, 16-bit signed as stored;
big-endian 16-bit is byte-swapped. Stereo files are channel-PLANAR (ITTECH/duet/OpenMPT: all left frames,
then all right); the reader interleaves. `Sample::rawBytes` keeps the stored bytes for a writer (the
compressed block stream including its block headers for a compressed sample).

**Pre-2.14 bogus stereo.** Stereo samples only exist from IT 2.14 on; older IT versions failed to clear
the stereo flag when importing samples. For a file with Cwtv < 0x214 a set stereo flag is a known-bogus
flag: the sample is decoded as MONO, `Sample::stereo` is cleared to match the PCM, and a diagnostic is
emitted (same workaround as OpenMPT's `ITSample::GetSampleFormat`). The corpus has exactly one such file
(`YS2BOSS.IT`, and its header has no sample data).

**Loops.** Loop/sustain fields are kept as stored, including an end past the sample length (diagnosed,
not clamped) — a player can still use the data, and a writer must be able to reproduce the file.

**Compressed samples (IT 2.14 and IT 2.15).** The data is a sequence of `{u16 blockByteLength,
blockByteLength bytes}` blocks of LSB-first bits. Each block decodes up to 0x8000 8-bit samples
(0x4000 for 16-bit); the width starts at 9 (17 for 16-bit) and changes through three encodings
(ITTECH 2.14/2.15, schismtracker `itsex.c`):

* width 1..6: a value equal to `1 << (width-1)` is a width-change marker; the next 3 bits + 1 give the
  new width (expanded by one if it would not change the width, so the range is 1..9);
* width 7..8 (7..16 for 16-bit): a value in a small window around the sign bit encodes the change
  (`border = (0xFF >> (9-width)) - 4`, window `border+1 .. border+8`; `0xFFFF`/`-8` variants for 16-bit);
* width 9 (17 for 16-bit): bit 8 (16) set means the low 8 bits + 1 are the new width.

Each decoded value is sign-extended from `width` bits and integrated: `d1 += v`, `d2 += d1`; IT 2.14
stores `d1`, IT 2.15 stores `d2` (the convert bit 4 = "delta" selects 2.15 for compressed data). The
corpus contains **829 compressed samples, all IT 2.14** (§5); IT 2.15 is exercised by the synthetic spec
stream. Stereo compressed samples are two independent streams, left channel first (XMPlay's de-facto
reading); the corpus contains none, the synthetic tests cover it. A malformed block (impossible width),
a truncated block, or a lying length stops that sample's decode with a diagnostic; the frames decoded so
far are kept and the rest is silent. Two resource guards matter for robustness: a block can never yield
more than 8 samples per stored byte (the width-1 minimum), and a sample's total output is capped by
`8 x available bytes`, so a 4 GiB `length` in a small file cannot allocate gigabytes.

**Samples with `present == false`** (the association flag clear) are kept as headers with no PCM. Some
very old IT versions left bogus data behind deleted samples; OpenMPT's "mute buggy samples" policy is a
player decision and is deliberately not taken here — the container reports what the file says.

## 5. Header, message, channels

`Header` mirrors the file: song name, counts, Cwtv/Cmwt, the flags word as six named bools plus the raw
word, the special word with `hasMessage`/`hasMidiConfig`, GV/MV/IS/IT/Sep/PWD, and the two highlight
bytes. Flag bits are: 0 stereo, 1 vol-0 optimisation, 2 use instruments, 3 linear slides, 4 old effects,
5 link Gxx to E/F memory, 6 MIDI pitch controller, 7 request embedded MIDI config (bits 8+ are not IT's
and are preserved only in `Header::flags`). Special bits: 0 song message, 1 edit history, 2 row
highlights, 3 MIDI macro configuration; only the message is decoded.

* **Message**: read only when special bit 0 is set, CR (0Dh) normalised to LF and trailing NULs dropped;
  ChibiTracker-style LF messages are left as they are. Invalid offset/length is diagnosed, `hasMessage`
  still reports the flag.
* **Channel pan**: the raw byte's bit 7 is the DISABLED flag and is stripped into
  `Header::channelMuted[]`; the panning value is `raw & 0x7F` (0..64, 100 = surround). A raw 0xFF is
  OpenMPT's "channel not configured" and becomes IT's centre (32), unmuted. Values 65..127 (other than
  100) are diagnosed and stored as centre. Channel volumes are clamped to 0..64 with a count diagnostic.
* **Sample mode** (`Flags` bit 2 clear): the pattern instrument column addresses SAMPLE numbers, not
  instrument numbers. The reader still decodes any instrument headers the file happens to have, but
  diagnoses that the file is in sample mode.

## 6. Decoded, diagnosed, and deliberately not decoded

| item | disposition |
|---|---|
| header, counts, Cwtv/Cmwt/flags/special, highlights, GV/MV/IS/IT/Sep/PWD | decoded (`Header`) |
| order list incl. skip/end entries | decoded raw (`Module::orders`), invalid entries diagnosed |
| patterns, cells, last-value reuse, note/cut/off/fade, raw volume/effect bytes | decoded (`Pattern`) |
| modern instruments: NNA/DCT/DCA/fade-out/PPS/PPC/volume/pan/random/filter/MIDI/keyboard | decoded (`Instrument`) |
| envelopes: flags, node counts, loop/sustain indices, 25 nodes, carry normalisation | decoded (`Envelope`) |
| pre-2.04 instruments | decoded best-effort (name, keyboard, NNA/DNC, volume envelope) + diagnostic |
| samples: flags, volumes, pan, loops, C5Speed, vibrato, PCM (8/16, unsigned/signed/delta/BE, mono/stereo) | decoded (`Sample`) |
| IT 2.14 + IT 2.15 compression | decoded |
| song message | decoded, CR->LF; bytes kept as a byte string (CP437 not transcoded) |
| order entries past the pattern list, invalid panning bytes, truncated/overlong loops, absurd counts/lengths | diagnosed (`Module::diagnostics`), parse continues |
| edit history, MIDI macro configuration, ModPlug/tracker extension chunks, pattern names | not decoded (not needed by any consumer here) |
| OpenMPT extended instrument sample-map high bytes | diagnosed and ignored (IT cannot address > 256 samples) |
| instrument filter enable bits (IFC/IFR bit 7) | masked off (the interface keeps 0..127 values) |
| TX-Wave 12-bit convert, ADPCM/OPL instrument samples | not decoded (diagnosed) |
| effect semantics (A..Z, volume-column commands, NNA behaviour, per-tick vibrato) | importer's job, by design |

## 7. API surface

`looksLikeItFile(span) noexcept`: "IMPM" at 0, >= 192 bytes, counts within the IT ceilings, and
order+offset tables inside the buffer. It is cheap (no pattern/sample work) and total; exactly the
buffers `readItFile` refuses as `TooSmall`/`BadSignature`/`CorruptHeader` are rejected, and any buffer
`readItFile` parses passes. Invalid *individual* pattern/instrument/sample/message offsets do NOT make
detection fail — those are diagnosed by the parse.

`readItFile(span) -> Result<Module>`: fails only with `TooSmall` (buffer < 192), `BadSignature` (no
IMPM), or `CorruptHeader` (count ceilings / tables outside the buffer). Everything else is a diagnostic.

`itVersionText(module)`: "IT 2.15" (Cmwt > 0x0214), "IT 2.14p1-2"/"2.14p3"/"2.14p4-5" (Cwtv
0x0215..0x0217 with Cmwt 0x0214), "IT y.xx" for the rest of the 0yxx family, and name plus version for
the known foreign ids (Schism Tracker, pyIT, OpenMPT, BeRoTracker, ITMCK/munch.py, Tralala, ChickDune,
spc2it, itwriter, Rosetracker); unknown ids render as "IT-compatible tracker 0xNNNN". Untranslated.

`toText(module)`: deterministic compact report — song name, tracker/version words, header counts and
tempo, flags, the order list, pattern/sample/instrument summaries, PCM byte count and the diagnostics
list. No PCM and no full pattern dump; the test asserts it is stable across calls.

`Pattern::cell(row, channel)`: inline, noexcept, returns a shared empty cell outside the pattern
rectangle. Defined in the header because it is a hot consumer accessor.

**Interface additions made while implementing** (additive only, reported to the Lead and the import/bank
workstreams): `Header::channelMuted[64]` (the file's disabled-channel bit, kept out of `channelPan`) and
`Envelope::filter` (pitch-envelope-as-filter flag). Comments were corrected for the envelope carry bit
(3, not 7), for `Cell::note` (120..127 preserved) and for the instrument trailing bytes (padding, not
auto-vibrato). No field was removed or renamed.

## 8. Corpus census (measured)

The sweep is PARAMETERISED by the user's drive: `AKSEQ_IT_DIR` (compile definition, `"I:/music work"`);
the test exits 3 (CTest SKIP) when the directory is absent, after running every fixture-free check.
Five directories are sampled round-robin so all are represented inside a 150-file cap
(root `*.it` 80 files, `DOS` 12, `Source` 70, `snesmod` 46, `DOS\it_files` 31 = 239 candidates).
Files are read in place; nothing is copied or committed.

Measured 2026-10-24, 150 files (all readable, all parsed, **0 structural failures**, 0.2 s):

| metric | value |
|---|---|
| files | 150 tried / 150 read / 150 parsed / 0 refused |
| Cmwt | 0x0200: 14, 0x0214: 136 (no old-format modules) |
| Cwtv | 0x0202: 2, 0x0214: 1, 0x0215: 1, 0x0216: 1, 0x0217: 45, 0x1050: 3, 0x11FB: 18, 0x136C: 13, 0x1775: 30, 0x1C1F: 5, 0x1CD5: 1, 0x1D5C: 11, 0x1FFF: 1, 0x5124: 7, 0x5126: 5, 0x5128: 3, 0x5129: 3 |
| order entries | 3,038 |
| patterns | 2,640 present; 224,864 rows; widest pattern 62 channels |
| instruments | 3,047 present |
| samples | 2,565 present (145 8-bit, 2,420 16-bit); 1,423 looped; 34 stereo |
| compressed samples | 829 — IT 2.14: 829, IT 2.15: 0; 8-bit: 31, 16-bit: 798; compressed stereo: 0 |
| PCM | 35,920,970 frames decoded = 76,144,052 canonical PCM bytes (65,041,777 stored raw bytes) |
| messages | 45 modules |
| diagnostics | 15 in 14 files (order entry past the pattern list: 16 entries in 12 files; 6 invalid channel-panning bytes in `CTTHEME.IT`; a pre-2.14 bogus stereo flag in `YS2BOSS.IT`; 136 note bytes 120..127 in `eb_alth.it`) |

Reading of the census (numbers, not adjectives):

* The corpus is modern-format: every module has Cmwt >= 0x200, so the pre-2.04 instrument path is
  exercised only synthetically (one corpus module has Cwtv 0x0202/Cmwt 0x0200 but no instruments).
* Compressed samples are 32 % of all samples by count (829/2565) and all are the ORIGINAL IT 2.14
  scheme; IT 2.15 never appears in the corpus, so its decompressor is pinned by the synthetic spec test
  (the same bit stream decoded with the two integrator chains).
* Stereo samples exist (34, all in `The Goblin Returns - final.it`) but no compressed stereo sample does;
  the two-stream planar reading is pinned synthetically.
* The 16 order entries past a pattern list (16 entries in 12 files in this sample) are the dominant
  real-world defect; the reader keeps the raw order list and continues, which is what makes all 150
  modules parse.
* The total decoded PCM (76 MB) is the honest measure of what "the reader decodes the samples" means for
  this corpus; the 0.3 s runtime includes both decompression schemes and all PCM conversion.

## 9. Verification record

Exact command (the shared, serialised build wrapper; never bare ninja/cmake, never `akseq-qt`):

```
pwsh -File tools\devbuild.ps1 -Target it_module -Test "^it_module$"
```

Result, 2026-10-24, on the shared `build-ui` tree (MSVC 14.51, C++20, `/W4 /permissive-`):

```
devbuild: cmake --build build-ui --target it_module
devbuild: build finished in 0.3s, exit 0
devbuild: ctest --test-dir build-ui -R '^it_module$' --output-on-failure
1/1 Test #164: it_module ........................   Passed    0.29 sec
100% tests passed, 0 tests failed out of 1
devbuild: ctest finished in 0.4s, exit 0
```

Zero compiler warnings (the build log contains no `warning` line). The test itself reports:

```
RESULT: 326 passed, 0 failed
  files: 150 tried, 150 read, 150 parsed, 0 structural failures (0.2s)
  diagnostics: 15 in 14 files
```

The 326 checks are the fixture-free spec tests (§2–§5), the rejection/robustness suite and the mutation
sweeps, plus the corpus sweep's aggregate invariants (whole-frame PCM, no sample longer than its header
claims, every short sample accompanied by a diagnostic, no structural failure, runtime < 60 s).
Running the same built binary directly reproduces the §8 census exactly; the corpus is read-only and the
cwd does not matter (`AKSEQ_IT_DIR` is a compile definition).

The reader was also built and run in isolation (same sources and flags, only `it_module.cpp` +
`tests/it_module.cpp`) while the shared tree's other workstreams temporarily broke the `akseq_core`
library; that run produced the same 326 checks and the same census, which is why the numbers above are
not a one-off.

## 10. Open items and hand-off notes

1. **Corpus coverage gaps** (pinned synthetically, no corpus instance): IT 2.15 compression, compressed
   stereo, pre-2.04 instruments. If a real 2.15-compressed module appears, add it to the sweep list only
   as a read-only probe — never commit it.
2. **Old-format instruments** are decoded best-effort. Their 200-byte pre-computed envelope image is
   ignored; the node list at 0x1F8 is authoritative. NNA/DNC are decoded but the old format's NNA
   semantics differ (no DCA); the importer should treat them as IT defaults.
3. **Instrument trailing bytes** (0x226) are padding in IT modules. The interface fields exist for a
   writer that wants byte fidelity; consumers must not treat them as auto-vibrato. Auto-vibrato is the
   sample header's ViS/ViD/ViR/ViT.
4. **Filter enable bits** (IFC/IFR bit 7) are masked off by the interface's 0..127 fields; the importer
   currently cannot tell "cutoff 0, disabled" from "cutoff 0, enabled". A future interface addition can
   carry them if the model grows filters.
5. **CP437**: names/messages/filenames are kept as bytes (the format is a DOS byte string), not
   transcoded to UTF-8. The UI layer decides how to present them.
6. **Not decoded by design**: edit history, MIDI macro configuration, ModPlug/tracker extension chunks,
   pattern names. None is needed to play, import or write the music.
7. **Sample `rawBytes` on a truncated file** is shorter than the header describes, and `pcm` may then be
   shorter than `lengthFrames * channels`; the accompanying diagnostic is the contract. A writer must
   re-emit complete data (it will synthesise it), not trust a truncated `rawBytes`.
8. **The 150-file cap** keeps the suite fast (0.2 s); the full 239-candidate set would also run in about
   half a second if a future round wants an exhaustive census. The cap is round-robin, not "first 150",
   so every directory is represented.
