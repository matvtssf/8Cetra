# 94 — PSX input: Final Fantasy V PSX as Sony PSY-Q SEQ + VAB (`pQES` / `pBAV`)

**Status of this document.** Research only; nothing in `core/`, `ui/`, `tests/`, `app/` was changed. Every
number below was measured by a probe under `scratch/psxresearch/sonyseq/`, or is quoted from the Sony
PSY-Q 4.7 manuals or from VGMTrans' PS1 format code (zlib). The FF5 PSX corpus is **not AKAO**: it is Sony's
official `SEQ` sequence format plus `VAB` sound-bank format, played by a retail PSY-Q `libsnd` image.

Fixture: `FFAPSX/FF5` — 56 `.psf` song files plus `ff5.psflib` (untracked; see AGENTS.md `.gitignore`).
The same Sony SEQ+VAB format is used by **FF1 Origins** with a different packaging (self-contained game
image, sparse program slots); that corpus is measured in **docs/101**.

Quick verdict:

| Question | Answer | Evidence |
|---|---|---|
| Is FF5 PSX AKAO? | **No.** `pQES` (SEQ v1) + `pBAV` (VAB v7) in every overlay. | §1.3, all 56 songs |
| Is it the same engine as FF6 PSX / Chrono Trigger PSX? | **No.** FF6/CT use the TOSE `SNTp` engine (docs/102). | §1.3, §1.6 |
| Is the format publicly documented? | **Yes** — Sony PSY-Q 4.7: `FileFormat47` ch. 4, `LibOver47` ch. 15, `LibRef47` ch. 14. | §2.1 |
| Can the songs be decoded losslessly from the PSF set? | **Yes at the model level**: 56/56 songs, 150,951 events, 63,795 notes decode without desync. | §2.6 |
| What is not in the files? | The *retail game code as shipped* — the psflib is a retail executable image **patched with a PSF host stub**. Effects the retail driver can do but no song uses (expression, damper, NRPN) cannot be measured from this corpus. | §1.6, §4 |

---

## 1. Container — what an FF5 PSX PSF actually contains

### 1.1 PSF1 header and the `.psflib` mechanism

All 56 files are PSF1 (`PSF` + version byte `0x01`). Every one carries `_lib=ff5.psflib` and the same tag
set (measured by `probe_container.py`, `psxlib.py`):

```
utf8=1
_lib=ff5.psflib
game=Final Fantasy V
artist=Nobuo Uematsu
psfby=CaitSith2
year=1998-03-19
copyright=Tose, Square
volume=1.4622          (per-song value)
length=… fade=…        (per-song)
replaygain_*           (non-standard tags, ignored by playback)
```

The PSF program section is a **PS-X EXE** (`PS-X EXE` header + text). Per the PSF spec the overlay is
superimposed on the library image at the overlay's own text VMA (`docs/02` §2.4). For FF5 every overlay
declares:

| Field | Value (all 56) |
|---|---|
| Initial PC | `0x8004CD98` |
| GP | 0 |
| Text VMA | `0x80100000` |
| Text size | `0xD00C` (54 songs), `0xCFDD` (901 Unknown 1), `0x20000` (220 A New Origin) |
| Region string | `Sony Computer Entertainment Inc. for North America area` |

The overlay **text is a song pack**, and its layout is identical in all 56 files:

```
+0x0000  u32 2            descriptor word 0          } the whole 12-byte descriptor is the same
+0x0004  u32 0x0C         descriptor word 1            value {2, 0x0C, 0x502C} in every file
+0x0008  u32 0x502C       descriptor word 2 (SEQ off)
+0x000C  pBAV             VAB v7 header + program table + tone table + VAG size table  (0x5020 bytes)
+0x502C  pQES             SEQ v1 header + event stream
...
```

Measured by `probe_container.py`:

* `pBAV` at text-relative `+0x00C` in **56/56** files, `pQES` at `+0x502C` in **56/56**.
* The VAB header+tables are exactly `0x5020` bytes for every song, so the SEQ always starts at `+0x502C`.
  Derivation: `0x20` header + `128*16` program table (fixed 128 slots) + `35*512` tone/filter table
  (35 programs × 16 slots × 32 bytes) + `512` VAG size table = `0x5020`, ending exactly on the `pQES`.
* `probe_vab.py`'s check `tables_end == seq` is 0/56 because the VAB *base* is +0x0C, not 0: the table
  end is text-relative `0x502C`, which is exactly the `pQES` offset (off-by-12 in the first draft).
* The descriptor's first word is `2` in all 56 files. Its meaning is not established (it is always 2 and
  never used by the driver path we traced) — **open**.

The two exceptions in text size are real and useful:

* `901 Unknown 1.psf`: text `0xCFDD` = `0x502C + 0x7FD1`; the text ends exactly where its SEQ ends.
* `220 A New Origin.psf`: text `0x20000` = `0x502C + 0x1AFD4`; again the text ends exactly at the end of its
  (much longer, 110,548-byte) SEQ.
* The other 54 files declare `0xD00C` = `0xD000 + 12`, even though their SEQ ends well before that
  (e.g. 101's FF 2F is at text `+0x88A9`). Their last 12 bytes are an **identical copy of the pack
  descriptor** `02 00 00 00 0C 00 00 00 2C 50 00 00`, at text `+0xD000`.

**Measured: the trailing 12-byte descriptor copy is not read.** `probe_trailer_unused.py` rebuilds
song 101's PSF with those 12 bytes zeroed (`player/ff5/trailer0.psf`) and runs it through the oracle:
the key-on sequence over 8 s is **identical (47/47 events, same times)**. Treat the trailer as a ripping
artefact (most plausible: a 0xD000-byte copy of a retail song-bank block plus the next block's 12-byte
header), not as format semantics. **Inferred, not proven**: the provenance of the 12 bytes.

### 1.2 The `ff5.psflib` — retail image + PSF host + shared sample bank

`ff5.psflib` decompresses to **1,574,912 bytes** = PS-X EXE header `0x800` + text `0x80010000..0x80190000`
(1.5 MiB text). `probe_driver.py` / `probe_driver3.py` found, in the first 0x100 bytes of text:

```
0x80010000  'rdepth'                        } names for the three PSF-driver config bytes
0x80010008  'rtype'
0x80010010  'seqvol'
0x80010018  'SLUS_008.79'                   } the retail North-American FFV boot ID
0x80010024  'Final Fantasy 5 psf driver v1.1'
0x8001028b  "'PSF_DRIVER_INFO:"             } marker string for the player-side patch protocol
```

and code from `0x80010044` (entry PC `0x8004CD98` is C-runtime startup which jumps there). The stub at
`0x80010044` is a compact PSF host; `probe_driver3.py` disassembles it end to end:

| Call site | Argument(s) | Reading |
|---|---|---|
| loop over `0x80010000..0x80020000` | — | checksum of the host/config area |
| `lbu` at `0x80020000/1/2` | — | three config bytes named rdepth / rtype / seqvol, zero → defaults 127 / 4 / 42 |
| `0x800534B8` | — | library init |
| `0x8005C2E8` | — | library init |
| `0x80060A08` | `0x801F0000, 2, 1` | event/VBlank setup |
| `0x80060D68` | `1` | **`SsSetTickMode(1)`** — its dispatch table writes tick rate 50/60/120/240; mode 1 → **60 Hz** (see §2.7) |
| `0x8005F398` | `127, 127` | master volume L/R |
| `0x80062E48` | `rtype` | reverb type (file value 1 = Room) |
| `0x80062DB8` | `seqvol, seqvol` | sequence volume |
| `0x80063028`, `0x8005F728` | — | library init |
| `0x800678F8` | `0x8010000C, -1, 0x1010` | **open the VAB at 0x8010000C, upload samples to SPU base 0x1010** |
| `0x80067D48` | `0x80120000, handle` | sample-bank base / handle check |
| `0x80067E38` | `1` | — |
| `0x8005C688` | `0x8010502C, vab_handle` | **open the SEQ at 0x8010502C** |
| `0x8005EC18` | `seq, 1, 0` | start playback |
| `0x80060F48` | `seq, 127, 127` | sequence volume/balance |
| then `jal 0x800102FC` | — | idle loop — the driver runs forever under the player's VBlank/IRQ |

`0x8005C688` is `SsSeqOpen`-family code. `probe_seqopen2.py` disassembles the actual header parser
(called from it at `0x8005E7A8`):

* accepts a first byte of `'S'` (0x53) or `'p'` (0x70) — i.e. `"SEQp"` stored big-endian, or the same
  32-bit tag stored little-endian as `"pQES"`;
* requires byte `+7 == 1` (the version);
* reads resolution as big-endian u16 at `+8`, tempo as big-endian 24-bit at `+0xA`, rhythm bytes at
  `+0xD`/`+0xE`, and sets the event pointer to `+0xF`;
* computes **BPM = 60,000,000 / tempo24** with `div`, using the constant `0x03938700` (= 60,000,000), then
  rounds to the nearest integer using the division remainder. This is direct, measured proof that the
  3-byte tempo field is **microseconds per quarter note** and that the driver's playback tempo is an
  **integer BPM**.

Two consequences worth stating in the container section:

1. **The `.psflib` is the retail executable's RAM image** (`SLUS_008.79`, `Final Fantasy 5 psf driver v1.1`)
   with the game's `main` replaced by this PSF host. The SEQ/VAB semantics below are therefore the *retail
   PSY-Q libsnd* semantics, and the code we disassemble is the retail-linked library code — but the code
   path that reaches the sequencer is the ripper's host, not the game's own sound scheduler. This is the
   fidelity caveat for the whole corpus (§1.6).
2. **`PSF_DRIVER_INFO:` is a player-patch protocol.** The three bytes at `0x80020000..2` (rdepth/rtype/
   seqvol) let a PSF player override reverb depth, reverb type and sequence volume at load time. The file
   in this set already has `00 01 00`: `rtype=1` (Room), `rdepth`/`seqvol` left at the code defaults
   (127 / 42). No per-song reverb setting exists in the SEQ data, so **the reverb the songs were mastered
   with is a property of the rip, not of the song data** (open whether the retail game used the same
   values).
3. The lib also embeds a **default song pack** at `0x80100000`: descriptor + VAB tables + `pQES` at
   `0x8010502C`, i.e. exactly the layout every overlay has. Every minipsf overlay overwrites it. Nothing
   in the playback depends on it, but it explains why the sample bank is not at `0x80100000`.

### 1.3 Sample bank — measured layout and verified pairing

The per-song VAB header is only *tables*: `total_size` is 236,224 and the payload implied by the VAG size
table is 215,712 bytes, but the overlay text (max 0x20000) cannot hold it. The sample bodies live in
`ff5.psflib` at:

```
0x80120000 .. 0x80154AA0   215,712 bytes = sum of the 39 VAG sizes
```

Measured by `probe_bank_link.py`:

* first nonzero byte in `[0x80120000, 0x80154AA0)` is at `+0x10` (sample 1's first ADPCM block is silent);
* last nonzero byte before `0x80158000` is at VMA `0x80154A9F` = `bank_start + 0x34A9F`, i.e. the data
  ends exactly at `bank_start + sum(sizes) = 0x80154AA0`;
* **no `VAGp` headers** anywhere (0 occurrences) — the bank stores raw PSX-ADPCM bodies, sizes come from
  each song's VAB size table;
* the driver opens the VAB with SPU base `0x1010` (`0x800678F8(0x8010000C, -1, 0x1010)`), and the oracle
  confirms it: in the SPU trace, sample start addresses (SSA register) × 8 land exactly on
  `0x1010 + cumulative_size_of_earlier_VAGs`. Mapping the oracle's SSA values to VAG ids for songs 101,
  104, 109 and 219 reproduces **exactly** the VAG set our VAB+program decode predicts
  (`probe_validate2.py`, see §4.5). Copy:

| Song | VAGs our decode predicts in the window | VAGs the oracle actually starts |
|---|---|---|
| 101 Ahead on Our Way | 1, 4, 6, 11, 13, 14, 15, 20 | 1, 4, 6, 11, 13, 14, 15, 20 |
| 104 Hurry! Hurry! | 1, 2, 4, 6, 9, 11, 20, 27, 31 | 1, 2, 4, 6, 9, 11, 20, 27, 31 |
| 109 Requiem | 11, 16 | 11, 16 |
| 219 Dear Friends | 29 | 29 |

So: **the per-song VAB header + tables select programs/tones/VAGs, and the sample bodies are the shared
39-sample bank in the psflib.** The pairing is at the "VAG number" level only; the bank is not a standard
VAB file (no VAGp headers), and a converter must reconstruct sample bodies from the size table order.

### 1.4 Corpus-wide VAB table geometry (all 56 songs)

`probe_vab.py`:

* header: `pBAV`, version **7**, VAB id 0, total size 236,224, reserved `0xEEEE`, **35 programs**,
  **43 tones declared**, **39 VAGs**, master volume 127, master pan 64, bank attributes 0/0 — identical in
  all 56 packs.
* program table: fixed **128 × 16 bytes**, 35 used. Programs with ≥1 tone per song:
  `1:2, 2:1, 5:1, 6:2, 7:3, 8:11, 9:13, 10:22, 21:1` songs (i.e. most songs define 8–10 programs;
  220 defines 21; 901 only 2).
* tone table: **16 slots × 32 bytes per program**; slot count per program 1–16; the number of *used* tone
  records per song is 1–57 (220: 52, 222: 57, 101: 16). The header's `ts = 43` does **not** match the
  per-song sum (e.g. 101: 16) — the header field is stale from the shared retail bank. The driver uses
  the per-program `tones` counts, not `ts` (verified: the layout formula that lands `pQES` exactly at
  `+0x502C` uses `nprog=35`, not `ts`). **Measured inconsistency; consequence: do not use `ts` in a
  converter.**
* VAG size table: 256 little-endian u16 at VAB+0x4E20, entry 0 unused, value × 8 = body size (manual
  FileFormat47 p. 4-5: "3-bit right-shifted VAG data size stored in short"). Sizes:
  `2112, 4160, 4032, 11680, 3424, 2416, 11200, 8576, 3904, 1120, 8656, 11104, 6432, 4864, 2144, 3904,
  1264, 9152, 8864, 4080, 6512, 9920, 7056, 2752, 6176, 6688, 2304, 7744, 3520, 4208, 4704, 3600, 3632,
  4640, 3312, 784, 3648, 7248, 14176` (sum 215,712).
* tone attribute fields (936 used records across all 56 packs) — measured distributions:
  * `prior` = 0 for **all 936** (VAB tone priority unused in this corpus).
  * `mode` = 0 (275) or **4** (661); per manual mode 4 = "reverb applied" (per-tone reverb flag).
  * `vol` 0–127, `pan` 0–127, `center` mostly 84/73/61/72/68/48/50/60, `shift` 0 (606) or 127 (137) etc.
  * `min`/`max`: full range `0..120` is common (`0:489`, `max=120:485`), but there are real key splits
    (`min=36..`: several; e.g. song 101 program 5 has four tones with 0–50, 51–60, 61–71, 71–120).
  * `vibW`, `vibT`, `porW`, `porT` = **0 in all 936** → no VAB-level vibrato/portamento is set anywhere.
  * `pbmin`/`pbmax` (pitch-bend range): `(0,0): 615`, `(2,2): 238`, `(12,12): 36`, `(6,6): 12`,
    `(31,31): 10`, `(1,1): 8`, plus a few odd pairs. **Measured semantics: units are semitones**
    (see §4.4): a tone with `pbmax = 12` bends a full octave.
  * `adsr1` top values: `0x80FF` (312), `0x80DC` (49), `0x80B6` (40), `0x80A5` (28), `0x80B3` (27)…
  * `adsr2` top values: `0x5FC7` (307), `0x5147` (65), `0x4F07` (55), `0x5FCF` (51), `0x50C7` (42)…
  * `prog` parent program: 0 in every used record (no parent-program layering), `vag` 1..39.
  * the last 8 bytes (`reserved[4]`) are filled with the repeating pattern `0x00C0,0x00C1,0x00C2,0x00C3`
    in the used records; the driver does not appear to read them (open whether they are loader fill).
* per-song programs/tone records/VAGs used: see the per-song table in §2.9.

### 1.5 File inventory and the "pack" model

* 56 minipsfs, 283,910-byte psflib. Smallest song 901 (824 bytes compressed PSF); largest 220 (10,312).
* Every minipsf is one pack: descriptor + one VAB table set + one SEQ. There is **no per-song sample data**
  in the overlays — the sample bank is shared, so two songs with the same instrument number do not
  necessarily mean the same sound: the per-song VAB tables choose toneparams, but the VAG is shared.
* The pack is RAM-resident at fixed VMAs (`0x80100000` etc.). There is no relocation information
  anywhere; the driver host hardcodes `0x8010000C`, `0x8010502C` and the sample base `0x80120000`.
* A converter therefore needs three artifacts: (a) the 56 per-song VAB tables + SEQ, all recoverable from
  the minipsfs; (b) the shared 39-sample bank, recoverable from the psflib; (c) the mapping VAG n →
  byte offset = cumulative size-table sum (+SPU base for playback, irrelevant for conversion).

### 1.6 Fidelity caveat (what the PSF set is not)

* The psflib is the **retail executable image** (`SLUS_008.79`) patched with a PSF host at
  `0x80010044..0x80010288`; the game's original sound scheduler is not the thing that runs. The library
  functions it calls are the retail-linked libsnd code, so the *format semantics* are retail, but:
  * playback reverb type/depth/volume come from the host config bytes (§1.2), not from any per-song data;
  * the host restarts the sequence when it reaches `FF 2F` (measured: a synthetic 7-note sequence produced
    14 key-ons over 13 s ≈ 2 passes); for songs with in-sequence loop marks the loop is taken first
    (§4.6);
  * anything the retail game did around the library (loading, transitions, per-scene VAB switching) is not
    present.
* The overlay VAB tables are **rebuilt per song**: only the used programs have tone records; the header's
  `ts=43` is stale. The 56 packs are consistent with each other and with the shared bank, which is what
  matters for conversion, but they are not byte-identical to whatever the retail game streamed.
* The sample bank is **raw ADPCM bodies without VAG headers**. A converter must use the size table; there
  is no per-sample rate/name/loop information in the bank other than the VAB tone records (centre, shift)
  and the ADPCM block flags themselves.

---

## 2. The Sony PS1 SEQ format as it occurs in FF5 PSX

### 2.1 Sources

* **Sony PSY-Q 4.7 manuals** (public mirror `https://psx.arthus.net/sdk/Psy-Q/DOCS/`, extracted text in
  `scratch/psxresearch/externals/sdkdocs_txt/`):
  * `FileFormat47.pdf` ch. 4 pp. 4-1..4-5 — `SEQ: PS Sequence Data`, `VAB: PS Sound Source Data`,
    `VAG` formats and tables.
  * `LibOver47.pdf` ch. 15 pp. 15-3..15-11 — libsnd overview: "SEQ is a format 1 Standard Midi File
    (SMF) converted for use with the PlayStation", running status, note-on-velocity-0 note-offs, the
    supported status/control list, NRPN VAB attribute table, loop/mark controls, VAB switching via CC0,
    `SsSetTickMode` tick modes.
  * `LibRef47.pdf` ch. 14 — `SsSeqOpen`, `SsSetTempo`, `SsSetTickMode`; pp. 14-10/11/15/83 for
    `VabHdr`/`ProgAtr`/`VagAtr` structs.
* **VGMTrans** `src/main/formats/PS1/PS1Seq.cpp` and `Vab.cpp` (zlib; reading reference only, no code
  copied) — the same event grammar from the community side.
* **Our measurements** — the corpus census in §2.6; the driver parser disassembly in §1.2; synthetic-PSF
  experiments in §4.

The magic in the data is stored little-endian: Sony's tag is `SEQp` / `VABp`, and a PS1 RAM image stores
the 32-bit tag little-endian, so the bytes read `pQES` / `pBAV`. The driver's own parser accepts both
`'S'` and `'p'` as the first byte (`probe_seqopen2.py`), which is exactly this endianness allowance.

### 2.2 Header (all 56 songs)

| Offset | Size | Field | Measured |
|---|---|---|---|
| 0x00 | 4 | `pQES` (LE of `SEQp`) | all 56 |
| 0x04 | 4 | version, big-endian u32 | **1** in all 56 |
| 0x08 | 2 | resolution (quarter-note ticks), big-endian u16 | **480** in all 56 |
| 0x0A | 3 | tempo, big-endian 24-bit, microseconds per quarter note | 55–182 BPM after `/60,000,000` (§2.5) |
| 0x0D | 1 | rhythm numerator | bytes measured (§2.8) |
| 0x0E | 1 | rhythm denominator | bytes measured (§2.8) |
| 0x0F | — | event stream (delta/status/data) until `FF 2F` | — |

No song in the corpus uses the "jump into a second sequence header" form that VGMTrans' parser also
supports (`PS1Seq.cpp:parseHeader()`: bytes `+0xF/+0x10 == 0` ⇒ relative jump); `probe_seq_header.py`
confirmed the simple form for all 56 (`jump: None` 56/56).

### 2.3 Event encoding (measured)

* `delta` = SMF-style variable-length quantity, big-endian 7-bit groups, max 4 bytes (manual 15-3:
  "delta time (variable length expression, max 4 Bytes)").
* `status` = one byte. If `status < 0x80`, the previous status byte is reused (**running status**).
* **Running status also covers `0xFF`** — i.e. a repeated meta event can be written as `delta, 0x51, t0,
  t1, t2` with the previous `FF 51` status still in effect. This is not SMF-legal but it is what the
  driver does, and the corpus needs it: songs 219/220 write dense tempo ramps that way. VGMTrans' parser
  also stores any `status >= 0x80` (including `0xFF`) as the running status (`PS1Seq.cpp:readEvent()`).
  Our first parser only tracked running status for statuses `< 0xF0` and *desynced* on both songs;
  fixing it changed 219 from "10,127 garbage events with no end" to "2,792 clean events" and 220 from
  "status 0xFC error" to "23,350 clean events". This is one of the two parser traps in this format.
* **All note-offs are note-on velocity 0.** The corpus contains **no `0x8x` status at all** (status census
  §2.6); manual 15-4 says explicitly "all note off messages should be note on messages with velocity 0".
* Status `0xF0` (sysex) does not occur in the corpus. The driver parser's event dispatch table
  (37 handler pointers copied in `SsSeqOpen` at `0x800798A4`) is what would handle it.

### 2.4 Event vocabulary: what is reachable vs what FF5 uses

Manual 15-4 lists the statuses a SEQ is supposed to use: note on, note off, program change, pitch bend;
and control changes `0, 6, 7, 10, 11, 64, 91, 98, 99, 100, 101, 121`. The FF5 corpus uses a strict subset.
Bracketed counts are over all 56 songs (`probe_census_final.py`).

| Status / event | Operands | Count | First example (song, tick) | Measured / driver meaning |
|---|---|---|---|---|
| `9n key vel` (vel > 0) | 2 | **63,795** | 101, tick 0 (ch10) | note on; 16 channels |
| `9n key 00` (vel = 0) | 2 | **63,795** | 101, tick 230 (ch2) | note off (manual convention) |
| `Bn 07 v` | 2 | 5,316 | 105, tick 0 | channel volume; measured voice-volume law ≈ (v/127)² (§4.2) |
| `Bn 0A v` | 2 | 1,048 | 101, tick 0 | pan; measured L/R law (§4.3) |
| `Bn 63 v` (CC99) | 2 | 108 | 101, tick 7790 | 54× value 20 (loop start), 54× value 30 (loop end) |
| `Bn 06 v` (CC6) | 2 | 54 | 101, tick 7795 | **loop count**, always 127 = "continuous looping" (manual Table 15-4) |
| `Bn 00 v` (CC0) | 2 | **2** | 209, tick 5875, value 0 | VAB bank switch (manual 15-8); value 0 = current bank; only 2 events in the corpus |
| `Cn p` | 1 | 492 | 101, tick 0 | program change → VAB program index (0–20 used) |
| `En ll hh` | 2 | **16,117** | 101, tick 2040 | pitch bend: 14-bit, **LSB first**, centre `0x2000` (§4.4) |
| `FF 51 t0 t1 t2` | 3 | **168** | 103, tick 1920 | tempo, µs/quarter; 3 raw bytes (no SMF length byte); usable under running status |
| `FF 2F` | 0 | **56** | 101, tick 84600 | end of sequence (one per song) |
| `8x`, `Ax`, `Dx`, `B0..` other CCs, `F0`, NRPN, sysex | — | **0** | — | not used by this corpus |

The `FF 2F` end is the manual's "File end (3 bytes)" (the event is `delta 00` + `FF 2F` in the common
case). After `FF 2F` the remaining bytes to the end of the overlay are zero padding (verified per song;
54/56 have a huge zero tail).

**Two parser traps, both measured:**
1. running status applies to `0xFF` (§2.3);
2. the CC loop marker encoding is *not* NRPN as in SMF: it is `CC99=20`, then `CC6=<count>`, later
   `CC99=30` (manual Table 15-4; VGMTrans hardcodes the same convention). FF5 uses one loop per song,
   count 127 (continuous).

### 2.5 Tempo model

* Header tempo is µs/quarter (`SsSeqOpen` divides `60,000,000 / tempo24` → integer BPM; §1.2).
* 47/56 songs have **no `FF 51` event at all** and play at the header tempo. 9 songs contain tempo
  events: 103, 104, 109, 110, 111, 201, 218, 219, 220 — including dense tempo ramps (109's Requiem
  slows 55 → 52.8 → 50.6 → 48.4 BPM; 220's A New Origin has 100+ tempo events forming accelerando/
  ritardando ramps; song 218's Silent Beyond has similar ramps). Header BPM distribution:
  55.0, 69.0, 77.5, 81, 86.1/86.3/86.5, 87, 92/92.5, 98.5/99, 102, 114, 118, 120, 122, 124, 125, 126,
  130, 131, 134, 135.5/135.56, 140.5/141/141.2, 142, 143/143.5, 145/145.5, 147, 152, 153, 162/162.5,
  163, 164, 167, 168, 177, 178, 182 — most are integers or halves, three songs carry the placeholder
  `0x00927C` (37500 → 1600 BPM) that is immediately overridden by an `FF 51` event at tick 1920
  (103, 110, 111) — clearly a converter default.
* The driver converts BPM to an **integer** (round-to-nearest of 60,000,000/tempo): for a tempo value that
  is not exactly 60M/BPM this loses up to 0.5 BPM (e.g. 101 header 424929 → 141.22 → driver 141).
* **Tick mode (measured from the driver code).** `SsSetTickMode` is at `0x80060D68`; its jump table at
  `0x80039120` dispatches on the mode argument. The host stub calls it with mode **1**, and that dispatch
  path (target `0x80060E10`) writes the constant `0x3C` = **60** into the global tick-rate at
  `0x800C26AC`; the other paths write `0x32` = 50, `0x78` = 120 and `0xF0` = 240, matching the manual's
  `SS_TICK50/60/120/240` table (LibRef47 14-83). So the sound system's internal tick is 60 Hz; a SEQ tick
  is then advanced by tempo-derived integer steps inside the library, which is where the ~4% wall-clock
  deviation below must live.
* **Measured wall-clock caveat: the PSF-SPU-Player oracle plays this driver ~4% faster than the nominal
  SMF tempo.** Synthetic packs at 60/120/240 BPM gave quarter durations 0.9608 × header tempo, exactly
  proportionally at all three tempos and independent of header resolution (res 240/500/960) and rhythm
  bytes; real songs: 101 fits at scale 0.960 with 95.2% of oracle key-ons matched at a median residual of
  10.2 ms, 104 at 0.966 with 100% match (12.3 ms). Cause not established — it can only be in libsnd's
  60 Hz tick-mode phase accumulator or in the oracle's timer HLE. **It does not affect the musical model
  (480 ticks/quarter throughout); it only means that any future A/B against this oracle must allow the
  factor. Open.**
* Tick model: 480 ticks per quarter in every song; tempo events take effect at their tick; delta times
  are exact.

### 2.6 Corpus census

56 songs, one pass each (`probe_census_final.py`, JSON in `out/ff5_census_final.json`):

| Measure | Value |
|---|---|
| total events decoded | **150,951** |
| note-ons | **63,795** (and 63,795 note-offs, all `9x` vel 0) |
| notes per song | min 1 (901 Unknown 1), max 10,226 (220 A New Origin); max event count is 23,350 (same song) |
| sum of last-event ticks over the 56 one-pass songs | 3,940,805 |
| songs with desync / unknown status | **0** |
| desync-free end (`FF 2F`) | 56/56 |
| running-status events | 26,153 / 150,951 = **17.3%** |
| control changes | 6,528 (CC7 5,316; CC10 1,048; CC99 108; CC6 54; CC0 2) |
| program changes | 492 |
| pitch bends | 16,117 |
| meta events | 224 (`FF 51` 168, `FF 2F` 56) |
| polyphony, max simultaneous notes | **10** (libsnd has 24 voices) |
| note-on while another note already sounding on the same channel | 6,590 = **10.33%** of notes |
| same-key retrigger without a note-off | 278 (and exactly 278 note-offs with no matching on) |
| key range | 21..119 (89 distinct keys) |
| velocity range | 1..127; distribution strongly weighted to 100 (13,244), 120 (7,566), 127 (3,654), 90 (2,454), 75 (4,802), 80 (2,239), 110 (2,857), 125 (3,153) — i.e. "velocity levels" with 100 dominant |
| note lengths (ticks, duration from on to vel-0-off) | 120 (17,036), 240 (11,631), 480 (7,128), 160 (6,916), 110 (3,527), 960 (2,942), 80 (2,615), 60 (1,717), 320 (1,552)… |
| max simultaneous note-ons at one tick | 8 (e.g. 101 at tick 7800) |
| programs used | 0–10 in 55 songs; 220 uses up to 20 |
| channels used | all 16 in the aggregate; per-song 1–16 (101: 12; 111: 15; 220: 16) |

Event-status census (`status` byte → count) is dominated by `0x9x` (14340+12600+14248+13152+15690+
10314+11784+10594+9178+5766+1716+2304+5462+50+248+144 = 127,590 for all 16 channels), `0xBx` 6,528,
`0xCx` 492, `0xEx` 16,117, `0xFF` 224.

### 2.7 Note decoding checks (two independent assertions)

1. **Tone-selection check.** For every note, look up the channel's current program in that song's VAB
   table and find a tone whose `min ≤ key ≤ max`. **63,465 / 63,795 notes (99.48%) find a tone.** The 330
   misses are: 95 notes before any program change (song 131 My Home, Sweet Home), 14 notes on programs
   that have zero tones (songs 103, 904), 221 notes outside every tone range of their program (mostly
   song 103 — a known FF5 PSX oddity; `docs/02` records VGMTrans "Low Key higher than High Key" errors on
   FF Origins data too). These are real data conditions, not decode errors: the notes exist in the
   stream and the oracle keys the *right* samples where a tone does exist (§4.5).
2. **Oracle timing check.** For songs 101 and 104, 95–100% of the oracle's key-on transitions match our
   decoded note-on tick × seconds-per-tick within a 50 ms window (residual median 10–12 ms; the oracle
   samples voice state in 735-sample grid, so ~11 ms is the floor). 109 and 219 match fewer
   (40% / 64%) because the oracle reports 1.6× more active-voice transitions than our note count in the
   window; the extra transitions are not explained yet (**open**; candidates: voice re-keying on
   ADSR/ENDX activity, or the driver stacking voices for reverb tones).

### 2.8 Rhythm/time-signature bytes

Measured pairs `(byte@0xD, byte@0xE)`: `(1,4)` ×44, `(4,2)` ×10, `(3,3)` ×1, `(1,2)` ×1.
Both VGMTrans (`PS1Seq.cpp`: `numer = +0xD`, `denom = +0xE`, emits `1 << denom`) and the oracle's passive
Sony-SEQ monitor read the second byte as a *power* (2^n), which would give 1/16 for 44 songs — musically
implausible. Human-correct reading of `(1,4)` as 1/4 and `(4,2)` as 4/2 is also odd. **The field does not
look like a reliable time signature in this rip; open.** It has no effect on playback timing (measured:
changing the rhythm bytes in a synthetic pack leaves note timing unchanged to the sample).

### 2.9 Per-song table

`seq` = bytes of SEQ data; `ev`/`notes` = decoded events/note-ons; `ticks` = last event tick; `loop` =
CC99-20→CC99-30 tick span (both inclusive as written); `progs/tones` = per-song VAB programs with tones /
used tone records; `VAGs` = VAG ids referenced by those records. From `probe_census_final.py` and
`probe_vab.py`.

| Song file | seq | ev | notes | ticks | loop (start–end) | progs/tones | VAGs |
|---|---|---|---|---|---|---|---|
| 101 Ahead on Our Way | 32736 | 3672 | 1600 | 84600 | 7790–84595 | 10/16 | 1 2 3 4 6 7 11 13 14 15 20 |
| 103 Four Valiant Hearts | 32736 | 1799 | 766 | 49915 | 3830–49915 | 10/20 | 1 2 3 8 11 13 16 28 |
| 104 Hurry! Hurry! | 32736 | 1818 | 890 | 24115 | 1070–24115 | 8/14 | 1 2 3 4 6 7 9 11 20 27 31 |
| 105 Lenna's Theme | 32736 | 1640 | 655 | 42235 | 19190–42235 | 9/12 | 9 11 16 17 20 22 |
| 106 Fate in Haze | 32736 | 5586 | 2312 | 123000 | 7790–122995 | 10/18 | 4 5 11 13 16 20 31 32 |
| 107 The Battle | 32736 | 1929 | 872 | 43315 | 4910–43315 | 10/18 | 1 2 3 4 6 7 9 11 14 19 20 27 36 |
| 108 Victory's Fanfare | 32736 | 900 | 440 | 19915 | 4550–19915 | 8/14 | 1 2 3 14 17 20 |
| 109 Requiem | 32736 | 166 | 75 | 10200 | none | 6/6 | 11 16 |
| 110 Pirates Ahoy! | 32736 | 2461 | 1130 | 42470 | 5750–42235 | 9/9 | 8 14 15 16 20 29 |
| 111 Tenderness in the Air | 32736 | 1795 | 568 | 59515 | 21110–59515 | 10/12 | 11 13 15 28 29 |
| 113 Sealed Away | 32736 | 2405 | 1088 | 48000 | 3830–47995 | 10/14 | 8 11 13 15 20 27 33 |
| 114 Cursed Earths | 32736 | 2348 | 1162 | 50070 | 110–50035 | 10/29 | 5 8 11 15 17 21 24 |
| 115 Deception | 32736 | 457 | 194 | 17195 | 110–17195 | 8/8 | 11 16 36 |
| 116 Harvest | 32736 | 2704 | 1158 | 53870 | 7630–53715 | 9/21 | 5 15 16 17 19 29 35 |
| 117 Walking the Snowy Mountains | 32736 | 2388 | 1157 | 57720 | 3950–57715 | 10/29 | 1 2 3 4 6 7 14 17 20 25 26 29 |
| 118 Danger! | 32736 | 1720 | 850 | 46220 | 105–46195 | 8/11 | 1 2 3 4 11 20 |
| 119 The Fierce Battle | 32736 | 2832 | 1279 | 91315 | 110–91315 | 8/19 | 1 2 3 4 8 11 14 20 |
| 120 The Dragon Spreads it's Wings | 32736 | 2886 | 1249 | 53880 | 110–53875 | 8/13 | 1 2 3 6 7 11 13 14 20 |
| 121 Royal Palace | 32736 | 1624 | 800 | 37555 | 4910–37555 | 10/16 | 1 2 3 8 9 11 13 14 15 20 |
| 122 The Fire Powered Ship | 32736 | 1466 | 620 | 48120 | 3950–48115 | 8/10 | 1 2 3 4 11 14 20 |
| 123 Run! | 32736 | 1572 | 774 | 27715 | 7790–27715 | 10/12 | 2 4 8 10 11 14 16 28 |
| 124 Nostalgia | 32736 | 470 | 226 | 54960 | 5870–51950 | 7/15 | 12 18 22 |
| 125 The Ancient Library | 32736 | 1750 | 867 | 88435 | 3950–88435 | 6/11 | 2 5 7 11 20 33 34 36 |
| 126 Reminiscence | 32736 | 293 | 144 | 57595 | 1910–57595 | 1/1 | 36 |
| 127 Musica Machina | 32736 | 3268 | 799 | 28915 | 3950–28915 | 10/38 | 4 6 8 11 14 20 26 32 36 37 |
| 128 The Day Will Come | 32736 | 1055 | 339 | 46200 | 110–46195 | 8/8 | 11 12 13 15 20 |
| 129 What | 32736 | 1050 | 504 | 20640 | 3830–19195 | 9/56 | 5 9 20 23 31 32 |
| 130 Mambo de Chocobo! | 32736 | 1746 | 862 | 38520 | 7790–38515 | 9/12 | 14 20 23 30 31 32 33 34 |
| 131 My Home, Sweet Home | 32736 | 1635 | 620 | 69235 | 110–69235 | 9/12 | 11 16 18 29 |
| 133 The Airship | 32736 | 2975 | 1343 | 65395 | 3950–65395 | 9/14 | 1 2 3 4 6 7 8 11 14 16 20 |
| 134 The Evil Lord Exdeath | 32736 | 1430 | 651 | 78835 | 3950–78835 | 9/12 | 1 2 3 4 11 12 20 26 |
| 201 Exdeath's Castle | 32736 | 1713 | 844 | 65395 | 3950–65395 | 10/18 | 4 8 11 14 17 20 |
| 202 The Four Warriors of Dawn | 32736 | 2190 | 1085 | 65395 | 3950–65395 | 8/12 | 1 2 3 4 8 11 14 20 |
| 203 Battle with Gilgamesh | 32736 | 5654 | 2766 | 119635 | 46670–119635 | 9/24 | 1 3 4 5 6 7 14 17 20 26 |
| 204 Unknown Lands | 32736 | 3133 | 1377 | 69240 | 3950–69235 | 8/12 | 1 2 3 6 7 11 13 16 20 |
| 205 Critter Tripper Fritter! | 32736 | 1518 | 750 | 28920 | 2030–28915 | 7/7 | 8 10 15 16 20 |
| 206 The Castle of Dawn | 32736 | 1936 | 856 | 58075 | 4310–58075 | 10/12 | 1 2 3 4 11 14 20 28 |
| 207 Beyond the Deep Blue Sea | 32736 | 3708 | 1666 | 46200 | 110–46195 | 9/10 | 11 13 16 |
| 208 As I Feel, You Feel | 32736 | 2788 | 486 | 92760 | 110–92275 | 8/9 | 11 13 15 16 17 |
| 209 Waltz Suomi | 32736 | 1585 | 781 | 82200 | 5870–82195 | 9/12 | 1 2 3 8 11 16 28 36 |
| 210 Go Go Boco! | 32736 | 1647 | 765 | 38515 | 7790–38515 | 9/17 | 1 2 5 6 7 10 14 15 20 |
| 211 The Land Unknown | 32736 | 1354 | 606 | 50035 | 3950–50035 | 10/16 | 1 2 3 9 11 12 13 16 20 29 32 33 |
| 212 The Book of Sealings | 32736 | 1112 | 502 | 30830 | 95–30830 | 10/19 | 4 9 11 12 13 24 29 31 |
| 213 Intension of the Earth | 32736 | 1922 | 542 | 46200 | 110–46195 | 9/18 | 4 11 13 15 19 20 33 |
| 214 The Prelude of Empty Skies | 32736 | 3946 | 1531 | 73080 | 7790–73075 | 10/17 | 1 4 11 14 16 20 33 35 36 37 |
| 215 Searching the Light | 32736 | 1970 | 870 | 48115 | 2030–48115 | 10/14 | 1 2 3 4 8 11 14 20 |
| 216 The Decisive Battle | 32736 | 8783 | 4282 | 207475 | 84590–207475 | 10/34 | 1 2 3 4 5 6 7 11 14 15 20 26 27 36 |
| 217 The Last Battle | 32736 | 4823 | 2391 | 158520 | 30830–156595 | 10/17 | 1 2 3 4 6 7 11 14 16 17 20 |
| 218 The Silent Beyond | 32736 | 5091 | 2176 | 228595 | 213230–228595 | 10/11 | 11 13 15 16 20 |
| 219 Dear Friends | 32736 | 2792 | 1109 | 146040 | 73070–146035 | 7/7 | 16 29 |
| 220 A New Origin | 110548 | 23350 | 10226 | 537720 | none | 21/52 | 1 2 3 4 8 11 13 14 16 28 |
| 222 The Prelude | 32736 | 3884 | 1929 | 61435 | 30710–61435 | 10/57 | 11 13 15 28 |
| 901 Unknown 1 | 32721 | 12 | 1 | 3955 | 110–3955 | 2/3 | 37 |
| 902 unknown 2 | 32736 | 5908 | 124 | 39000 | 20868–33715 | 10/20 | 37 |
| 903 Unknown 3 | 32736 | 102 | 48 | 27325 | 110–27325 | 1/6 | 38 |
| 904 Unknown 4 | 32736 | 190 | 88 | 36475 | 1910–36475 | 5/12 | 39 |

(All counts in this table are from the fixed parser. 219 and 220 only decode cleanly under the
`0xFF` running-status rule of §2.3; the first parser produced 10,127 garbage events for 219 and a
`status 0xFC` error for 220.)

### 2.10 Note lengths and legato/overlap

* Duration is **explicit**: a note ends at its `9n key 00`; there is no implicit "length byte". The
  distribution of explicit durations is in §2.6; 120/240/480-tick notes dominate (1/4, 1/2, full
  quarter-note values at 480 tpq).
* **10.33% of note-ons start while a note is already sounding on the same channel** (6,590/63,795), and
  278 same-key retriggers occur without an intervening note-off. There is no legato/slur command in this
  corpus: overlap is simply polyphony on a channel, and release comes from the VAB tone's ADSR2.
* Each note allocates an SPU voice (libsnd rounds-robin/priority allocates among 24 voices); max
  simultaneous notes observed = 10. There is no per-song channel limit (up to 16 MIDI channels used).

---

## 3. VAB v7 as it occurs in FF5 PSX

### 3.1 Layout and struct definitions (manual + measured)

Manual references: `FileFormat47` p. 4-4 (VAB format figure), `LibOver47` p. 15-8/15-9 (VabHdr/ProgAtr/
VagAtr structs), `LibRef47` ch. 14 pp. 14-10/11/15 (same structs, function set). The file integers are
**little-endian** in this corpus (measured: version bytes `07 00 00 00`, counts like `23 00` = 35; the
tag bytes are the little-endian form of `VABp` = `pBAV`).

| Offset | Size | Field | Measured (all 56 packs) |
|---|---|---|---|
| 0x00 | 4 | `pBAV` | yes |
| 0x04 | 4 | version | **7** |
| 0x08 | 4 | VAB id | 0 |
| 0x0C | 4 | total size | 236,224 (declared full bank incl. shared samples) |
| 0x10 | 2 | system reserved | 0xEEEE |
| 0x12 | 2 | program count `ps` | **35** |
| 0x14 | 2 | tone count `ts` | **43** (stale; see §1.4) |
| 0x16 | 2 | VAG count `vs` | **39** |
| 0x18 | 1 | master volume | 127 |
| 0x19 | 1 | master pan | 64 |
| 0x1A | 1 | bank attribute 1 | 0 |
| 0x1B | 1 | bank attribute 2 | 0 |
| 0x1C | 4 | system reserved | 0xFFFFFFFF |
| 0x20 | 128×16 | **ProgAtr** table, fixed 128 slots | 35 used; rest zero/0xFF filler |
| 0x820 | 35×16×32 | **VagAtr** tone table, 16 slots × 32 B per program | first `prog.tones` slots used |
| 0x4E20 | 256×2 | VAG size table (entry 0 unused; value ×8 = bytes) | 39 entries |
| 0x5020 | any | VAG bodies — **not present in the overlay**; they are in `ff5.psflib` at `0x80120000` | §1.3 |

`ProgAtr`: `tones, mvol, prior, mode, mpan, reserved0, attr(u16), reserved1(u32), reserved2(u32)`.
Measured program mvol values include 60, 70, 80, 85, 90, 127; `prior` 0xFF in several records (unused),
`mpan` mostly 64; per-song program tables differ (that is where per-song instrumentation lives).

`VagAtr` fields (32 bytes): `prior, mode, vol, pan, center, shift, min, max, vibW, vibT, porW, porT,
pbmin, pbmax, res1, res2, adsr1(u16), adsr2(u16), prog(s16), vag(s16), reserved[4]`.
Measured distributions are in §1.4.

Two notes from the manual that matter for conversion:
* A VAB holds **up to 128 programs, 16 tones/program, up to 254 VAGs**; multiple tone lists may reference
  the same VAG (manual FileFormat47 p. 4-4 and LibOver47 p. 15-8) — exactly what this corpus does
  (e.g. song 101 program 5 = four key-split tones all pointing at VAG 13).
* `pbmin/pbmax` are documented in the manual (`VagAtr`: "pitch bend (-0~127, 127 = 1 octave)") but the
  measured driver behaviour is **semitones** (§4.4): `pbmax=12` gives a full octave. The manual comment
  and the measured law disagree; the measurement wins for conversion, and the manual wording is flagged.

### 3.2 Key splits

Programs with >1 tone are real key splits: the tone whose `min ≤ key ≤ max` is used, and a note outside
all ranges selects nothing (silent/none — 221 such notes, §2.7). Example: song 101 program 5:

| tone slot | center | min | max | vol | vag |
|---|---|---|---|---|---|
| 0 | 84 | 0 | 50 | 127 | 13 |
| 1 | 84 | 51 | 60 | 127 | 13 |
| 2 | 84 | 61 | 71 | 115 | 13 |
| 3 | 84 | 71 | 120 | 100 | 13 |

A converter cannot dump one "program" per program number: it must keep the (min,max,centre,shift,vol,pan,
ADSR,vag) list.

### 3.3 ADSR

`adsr1/adsr2` are raw SPU envelope registers (not the editor's AR/DR/SL/SR/RR fields); top values are
`0x80FF/0x5FC7` (a fast attack, long-ish decay, etc.). They must be copied verbatim (or decoded with the
SPU ADSR bitfields) — no FF5 song overrides them from the SEQ stream (the corpus contains **no** ADSR
CC/NRPN events; §2.4).

### 3.4 Bank sharing

All 56 songs reference the same 39-VAG bank but different subsets: 1–14 VAGs per song are actually
reachable from that song's tone tables (§1.4, per-song table §2.9). This means the shared sample bank is
the correct sample source for every song, and 56 conversions can share one sample collection.

---

## 4. Driver capabilities and effects actually used (measured with synthetic packs)

To separate "the format can express it" from "FF5 uses it", I rebuilt FF5 minipsfs whose overlay text is
song 101's pack with a hand-built SEQ (`make_probe.py`; the VAB tables and the trailing descriptor copy
are preserved, the PSF container is recompressed with a correct CRC). The unchanged `ff5.psflib` driver
plays them, so these are measurements of the *actual* FF5 PSF driver.

### 4.1 Note on/off

* `9n key vel` starts a voice; `9n key 00` releases it. Note-on velocity is applied (see 4.2).
* The 0x8x note-off status is **absent from the corpus**; the manual instructs `9x` vel-0. Our synthetic
  test with an `0x8x` event produced an unexpected key-on/key-off pattern (the note did not release as
  expected), so 0x8x support is **open/unsupported** — no conversion need anyway.

### 4.2 Volume: velocity² × CC7²

Same VAB tone, same note, measured SPU voice VOL registers at key-on (`probe_mixer`, `trace_probe_mixer`):

| Control | Value | Voice VOL (L=R) | Ratio to full |
|---|---|---|---|
| velocity | 127 | 4,977 | 1.000 |
| velocity | 100 | 3,085 | 0.620 ≈ (100/127)² = 0.620 |
| velocity | 64 | 1,263 | 0.254 ≈ (64/127)² = 0.254 |
| velocity | 32 | 315 | 0.063 ≈ (32/127)² = 0.063 |
| CC7 | 127 | 3,085 | 1.000 |
| CC7 | 96 | 1,735 | 0.562 (≈ (96/127)² = 0.571) |
| CC7 | 64 | 771 | 0.250 (≈ 0.254) |
| CC7 | 32 | 192 | 0.062 (≈ 0.064) |
| CC7 | 16 | 44 | 0.014 (≈ 0.016) |

So both velocity and channel volume are applied as **squared** (`(v/127)²`) before combining with tone
volume, program volume and master volume. The small deviations are integer/rounding effects in the
driver's fixed-point mix.

### 4.3 Pan: split law, centre = both full

Same note/volume, varying CC10 (`probe_mixer`):

| CC10 | VOL L | VOL R |
|---|---|---|
| 0 | 3085 | 0 |
| 16 | 3085 | 198 |
| 32 | 3085 | 795 |
| 48 | 3085 | 1791 |
| 64 | 3085 | 3085 |
| 80 | 1717 | 3085 |

L stays full for pan ≤ 64 and R ≈ 3085·(pan/64)²; for pan > 64 the roles mirror with
`3085·((127-pan)/63)²`. So pan is a **squared left/right split with hard centre "both full"**, not a
constant-power pan.

### 4.4 Pitch bend: 14-bit LSB-first, range = VAB tone pbmin/pbmax semitones

Measured with three VAB programs whose tone records have `pbmax = 2`, `6`, `12` (`probe_bend_after_note`;
first note starts at centre bend, then bends are sent while the voice sounds; the trace records the SPU
PITCH register directly):

| Tone `pbmax` | Base pitch reg | +full bend (16383) | −full bend (0) | half bend (12288) |
|---|---|---|---|---|
| 2 (song 101 prog 0) | 0x07FF (2047) | 0x08FA (2298) ≈ +2.0 semitones | 0x071F (1823) ≈ −2.0 | 0x087B (2171) ≈ +1.0 |
| 6 (song 127 prog 4) | 0x0FF1 (4081) | 0x168C (5772) ≈ +6.0 | 0x0B45 (2885) ≈ −6.0 | — |
| 12 (song 104 prog 7) | 0x0FFE (4094) | 0x1FFC (8188) = ×2.0 → **+12.0** | 0x07FE (2046) = ×0.5 → **−12.0** | 0x16BD (5821) ≈ +6.0 |

Conclusions (measured):
* pitch-bend data bytes are **LSB first**, 14-bit, centre **8192 (0x2000)**;
* full-scale bend = `pbmin` (down) / `pbmax` (up) **semitones**; linear in semitones (half value = half
  range);
* a tone with `pbmax = 0` produces **no** bend: `probe_bend_p1b` uses song 101's program 1
  (`pbmin=pbmax=0`) with the same note-first-then-bend sequence; the PITCH register stays at `0x0800`
  (one LSB wobble) across full-up/full-down bends, versus the ±2 semitones the `pbmax=2` program gives.
  615/936 tones in the corpus have zero pitch-bend range, so most FF5 bend events are no-ops for those
  tones;
* bend applied **while a voice sounds**: in the probe where the bend was set before note-on, the new
  note's PITCH register did not change (all values 0x07FF). So the driver updates sounding voices on the
  bend event; whether it also stores the bend for the next key-on is not established (**open**, likely
  "no" — no corpus example needed to distinguish).
* The corpus uses the full 14-bit range (258 distinct values, 1..16383, 3,141 at centre, 5,581 below,
  7,395 above).

**MEASURED 2026-10-20 (docs/110 §3.3, closes the OPEN item above):** there is **NO persistence into a
key-on** — a note keyed after any bend starts at centre; the driver updates sounding voices only. The step
is **instantaneous at the event tick** (a register staircase, never a glide), the unit is the **program**
of the sending channel (two channels sharing a program both move; voices on another program never move; a
key-split program's tones each move by their own range), and a voice keyed on mid-bend is repositioned by
the next bend event of that program. **RPN 0 (pitch-bend sensitivity) is live** (CC101=0, CC100=0, CC6=n
sets ±n semitones until a program change). **CC11 expression is live and SQUARED** (measured
(cc11/127)²). Every other controller and NRPN path — CC1/2/4/5/64/65/76/77/84/91..95/121 and the NRPN
vibrato/portamento attributes — measured **inert, including with VAB `vibW/vibT/porW/porT` patched
non-zero**; in particular CC64 does not hold notes (no sustain path). So the driver has **no LFO, no
portamento and no slur**: the bend wheel is its only pitch modulation and ADSR release + overlap its only
legato (docs/110 §3.4).

### 4.5 Sample/voice allocation, and validation of the bank mapping

* libsnd allocates among 24 SPU voices by tone/program priority (manual LibOver47 ch. 15; `VagAtr.prior`
  is the priority field). In this corpus the maximum simultaneous notes is 10, so voice stealing never
  happens in the music.
* The oracle validation (`probe_validate2.py`) maps each SPU start-address in the trace to a VAG id via
  the VAB size table and cumulative offsets from SPU base `0x1010`; the resulting VAG sets equal the sets
  predicted by program+tone selection for every song tested (101, 104, 109, 219 — see §1.3). That is
  independent confirmation of the VAB tone→VAG→sample mapping and the shared-bank layout.

### 4.6 Loops: in-sequence loop marks; host restart at end

* 54/56 songs have exactly one loop: `CC99=20` at tick A, `CC6=127` (continuous), `CC99=30` at tick B.
  Measured loop spans are in §2.9. In the synthetic loop probe the loop body repeats indefinitely and the
  intro before `CC99=20` plays once — i.e. the driver implements the manual's Loop1/Loop2 marks.
* 109 Requiem and 220 A New Origin have **no loop marks**; in the synthetic tempo probe (also no loop
  marks) the driver/host **restarts the sequence at `FF 2F`** (7 notes per pass over 13 s → 14 key-ons).
  So loop-less songs still loop by whole-sequence restart. (The host restart is measured; the manual does
  not describe it — this is the PSF host's behaviour.)
* No song uses nested loops (manual says nesting is not allowed anyway) and no song uses the CC99=40 mark
  callback.

### 4.7 What the FF5 corpus does NOT use

Measured absent from all 56 songs (status/CC census §2.4):
* CC11 expression, CC64 damper, CC91 external-effect depth/reverb, CC98 NRPN, CC100/101 RPN,
  CC121 reset-all-controllers (the manual lists all of them as supported by libsnd);
* the NRPN "VAB attribute setting" table (manual 15-5/15-6: ADSR override, tone priority/mode, reverb
  type/depth, vibrato/portamento) — **no CC98 events at all**, so no song modifies VAB attributes at
  runtime;
* sysex, poly/channel aftertouch, 0x8x note-off, pitch-bend `0xEF`;
* VAB-level vibrato/portamento (`vibW/vibT/porW/porT` are 0 everywhere) and program/tone priority
  (`prior=0` everywhere).
* Noise generation (the SPU noise channel), pitch LFO, tremolo, alternate/overlay voices: none of these
  have any event path in this corpus.

So the *audible* effect set of the FF5 soundtrack is: notes with velocity, program/instrument selection
with key splists, per-channel volume (CC7), per-channel pan (CC10), pitch bend (per-tone range in
semitones), per-tone ADSR + per-tone reverb flag, VAB master volume/pan, and the driver's reverb type/
depth from the PSF host config. That is much narrower than libsnd's capability set — which makes the
conversion target easier, but also means this corpus cannot validate the unused effects.

### 4.8 Loop/voice summary for the conversion model

The minimal state needed per song: 16 channel states (program, volume, pan, current bend, sounding
notes), a global tick clock (480 ticks/quarter, tempo map from µs/quarter events), the per-song VAB
program/tone tables, the shared sample bank, and the loop marks. There is no channel LFO, no
expression/fade automation, no ADSR automation, and no per-note volume other than velocity.

---

## 5. Input implications: what a lossless model must hold

A model that can represent these 56 songs without dropping anything needs:

1. **Timing**: 480 ticks/quarter; absolute tick per event; a tempo map (µs/quarter, converted to BPM);
   explicit note-off at a tick (not a duration byte).
2. **Notes**: channel (0–15), key (0–127), velocity (1–127), on tick, off tick, and the *resolved*
   instrument: program + tone (key split) + VAG + per-tone ADSR + per-tone vol/pan/centre/shift/reverb
   flag.
3. **Channel state**: program changes (492), volume CC7 (5,316), pan CC10 (1,048), pitch bend
   (16,117 events; 14-bit; per-tone semitone range; **needs 14-bit and a range per instrument**, not a
   fixed ±2 semitone MIDI bend).
4. **Loop model**: one loop start/end per song plus the "restart at FF 2F" fallback.
5. **Sample bank**: 39 shared VAG bodies (215,712 bytes of raw PSX ADPCM, no VAGp headers) and the
   256-entry size table; per-song instrument tables reference them by 1-based VAG index.
6. **Running status is not needed** in the model (it is a byte-level compression; 17.3% of events use
   it), but a byte-exact round-trip back to SEQ would have to reproduce it.

Things an FF7-shaped model (`docs/02` §2.16) does **not** have, and therefore must be extended for this
family:

| FF5 feature | Why the FF7 model cannot hold it |
|---|---|
| per-channel **volume** (CC7) distinct from expression | FF7 has `Volume` (A3) and `Expression` (A8); PSX SEQ has CC7 only and no CC11 in this corpus — a channel volume lane is needed |
| **squared** velocity and volume law | FF7's velocity/volume scaling is its own; conversion must map the law, not just the value |
| per-tone **key splits** and per-tone volume/pan/centre/shift | FF7 instruments are per-region samples, but the FF5 tone-list has 16 overlapping regions per program with their own ADSR — needs a region model, not a single program |
| **pitch bend range in semitones per tone** (2/6/12/…) | FF7/FF8/FF9 model has a fixed bend range; a per-instrument range must be carried |
| **loop marks are events inside the stream** | FF7 loop points are track-level model state derived from loop opcodes; the sequence here has CC99/CC6 marks, so the importer must convert them to loop state |
| **reverb is a per-tone flag + host config**, not a CC | FF5 has no reverb CC; reverb comes from `VagAtr.mode` bit 2 (0 vs 4) and the host's rtype/rdepth — a conversion must decide the target reverb per instrument |
| 39-sample shared bank with raw ADPCM bodies | the target needs the samples transcoded (no VAGp metadata: no rate/loop info) and shared across 56 songs |
| program changes as VAB program indices | target instrument mapping is by program+tone, not by a linear program list |

Status: the model is **sufficient for lossless import of the stream and data**; whether the target
driver can express the *effective* sample playback (PSX ADPCM pitch/ADSR) is docs/104's problem.

---

## 6. Reproduction

All probe scripts are under `scratch/psxresearch/sonyseq/`; Python is
`C:\Users\I'm Mat Man\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe`; run from that
directory. Fixtures are `FFAPSX/FF5/*.psf` and `FFAPSX/FF5/ff5.psflib` (untracked).

| Command | What it produces | Expected numbers |
|---|---|---|
| `python probe_container.py` | overlay descriptor/VAB/SEQ census + one song detail + psflib strings | 56 songs; descriptor `(2,0xC,0x502C)` 56×; text 0xD00C ×54, 0xCFDD ×1, 0x20000 ×1; psflib text 1,574,912 bytes |
| `python probe_seq_header.py` | header fields per song | res=480 56×; version=1 56× |
| `python probe_seq_census.py` | first census (kept for the pre-fix numbers; superseded) | — |
| `python probe_census_final.py` → `out/ff5_census_final.json` | **the census used in §2** | 150,951 events, 63,795 notes, 3,940,805 ticks |
| `python probe_vab.py` → `out/ff5_vab_census.json` | VAB tables/fields census | 35 programs / 43 declared tones / 39 VAGs all 56 |
| `python probe_bank_link.py` | bank at 0x80120000, SSA→VAG mapping | 215,712 bytes; 8 observed SSA = VAGs 1,4,6,11,13,14,15,20 in 101 |
| `python probe_driver.py` / `probe_driver3.py` | ff5.psflib strings + host stub disassembly | SLUS_008.79, driver v1.1, calls listed in §1.2 |
| `python probe_seqopen2.py` | SsSeqOpen header parser + tempo constant | BPM = 60,000,000/tempo24; 3-byte tempo confirmed |
| `python probe_trailer_unused.py` | trailer-zeroed 101 vs original through the oracle | identical 47 key-ons / 8 s |
| `python make_probe.py` | build synthetic packs into `player/ff5/probe_*.psf` for the experiments in `EXPERIMENTS` (tempo/resolution/rhythm, bend, loop, volume/pan) | §4 |
| `python probe_validate2.py` | oracle validation on 101/104/109/219 | 101: 95.2% @10.2 ms, scale 0.960; 104: 100% @12.3 ms, scale 0.966; VAG sets exact |
| `python probe_mixer.py` (via `make_probe.py mixer` + oracle) | velocity/CC7/CC10 laws | §4.2-4.3 |
| `python keyon_times.py <trace>` | key-on timeline from a trace | — |

Oracle (headless, no MOTW; never launch the GUI):
`psf_spu_trace.exe <song.psf> <out.jsonl> <seconds>` from
`C:\AI_Work\PSF-SPU-Player\source\build\mingw32-release\`; copy the songs + `ff5.psflib` into
`scratch/psxresearch/sonyseq/player/ff5/` (done; the `.psflib` is needed next to the songs).

---

## 7. Status against the request

**Measured (probe + command in §6):**
* container layout for 56/56 songs (descriptor, VAB at +0xC, SEQ at +0x502C, text sizes, PC, region);
* `ff5.psflib` identity (retail `SLUS_008.79` image + PSF host stub, `Final Fantasy 5 psf driver v1.1`),
  the three config bytes and `PSF_DRIVER_INFO`, the VAB-open call with SPU base 0x1010, SEQ-open at
  0x8010502C, SsSetTickMode 60 Hz;
* shared sample bank location/size/order (`0x80120000..0x80154AA0`, 39 raw VAG bodies, no VAGp) and its
  pairing with the per-song VAB tables (oracle SSA validation on 4 songs);
* full SEQ event census (150,951 events / 63,795 notes / 56 songs, 0 desyncs), status/CC/meta tables,
  running-status rule including `0xFF`, note-off convention, tempo model (µs/quarter, driver integer
  BPM), tempo events/ramps, loop marks (54 songs), loop-less songs, channels/programs/keys/velocity/
  duration distributions, overlap/legato statistics, polyphony max 10, key-split selection and 330
  unmatched notes broken down by cause;
* VAB v7 structure and field distributions (936 tone records), sample sizes, key splits, ADSR values,
  pb range distribution, unused VAB features;
* driver effect laws: velocity², CC7², pan squared split, pitch bend 14-bit LSB-first + semitone range
  per tone (2/6/12 measured), loop-body behaviour, host restart at FF 2F;
* oracle timing: 101/104 note-onset match 95–100% at 10–12 ms median residual; the oracle plays ~4%
  faster than the nominal tempo (0.9608 measured on synthetic 60/120/240 BPM packs, resolution- and
  rhythm-independent).

**Inferred (stated as such):**
* the trailing 12-byte descriptor copy is a rip artefact (proven unused, provenance inferred);
* the "pack" is a rebuilt per-song VAB table set with the retail header's `ts` left stale;
* the rhythm bytes are not a trustworthy time signature in this rip;
* the retail game's reverb settings are not in the files (host config bytes instead).

**Open (not determinable from this PSF set, or not chased further):**
* why the oracle/driver runs ~4% fast (libsnd tick-mode integer accumulator vs oracle timer HLE) — this
  is the one number that would change any absolute-timing validation;
* descriptor word 0 = 2;
* the 12-byte trailer provenance;
* why 109/219 show ~1.6× more oracle active-voice transitions than decoded notes in the same window;
* whether pitch bend is stored for the next key-on or only updates sounding voices;
* the exact retail FF5 driver's reverb type/depth and whether the PSF host config (rtype=1, rdepth=127,
  seqvol=42) matches it — the retail game code is present in the image but the music scheduler that ran
  in-game is not; no retail capture was available.
* the `reserved[4]` tail of `VagAtr` (filled `0xC0..0xC3` patterns) and the stale `ts=43` field are not
  used by the measured driver path, but their upstream meaning is unknown.
