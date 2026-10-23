# AKAO SNES V1 (Final Fantasy IV / FF2us) — verified reference

**Status: verified, not recalled.** Every claim below was checked against a primary source on this
machine, and the section that matters most (the note stream) was checked against an *independent*
conversion that predates this work. Citations are given per claim.

This document exists because the first FF4 decoder in this repository was a guess stack and produced
sequences that could not be imported, could not be exported, and did not play. The guesses and the
evidence that kills them are listed in §7 so they are not repeated.

---

## 1. The input is an SPC, not a ROM

**Decision (the user's): read the `.spc` snapshots, not a hacked ROM.**

An SPC is a 64 KiB snapshot of the SPC700's ARAM and the DSP's 128 registers, taken by the emulator
while the song was loaded. Everything the driver needed is therefore in one file, at the addresses the
driver itself used:

| what | where in the .spc | why it matters |
|---|---|---|
| ARAM (64 KiB) | file offset `0x100` | the sequence, the loaded samples, the driver |
| DSP registers (128 B) | file offset `0x10100` | `DIR` page, echo/reverb configuration — the *actual* settings |
| title (32 B) | file offset `0x2E` | the song's own name |

A ROM, by contrast, stores the song data at a *file* offset keyed by a 24-bit pointer in a
bank-relocated form, and the driver's runtime tables (tuning, sample numbers) have to be
reconstructed. That reconstruction is where the previous implementation went wrong. Using the SPC
removes the whole class of error, and it is what VGMTrans itself does — `AkaoSnesScanner::scan`
contains the comment `// Search from ROM unimplemented`.

### 1.1 The song header is eight track pointers at ARAM `$2000` — and nothing else

Measured on `01 The Prelude.spc`, ARAM `$1FF0`–`$2030`:

```
$1FF0: FF FF FF FF FF FF FF FF FF FF FF FF FF FF FF FF
$2000: 10 20 90 21 CE 21 08 22 4B 22 7C 22 BF 22 37 24
$2010: D2 00 00 5A D4 46 D5 55 00 F2 00 00 96 DC 0B ...
```

Eight little-endian u16 track pointers, then track 0's first byte. `$2010` is both the first pointer
and the byte after the table, which is how the layout was confirmed rather than assumed. A pointer of
`0000` means the track is unused.

This matches `AkaoSnesSeq::parseHeader` exactly: for `AKAOSNES_V1` it reads eight pointers at
`offset()` with no length field, because `addrSequenceEnd = romAddressToApuAddress(0)`.

Do **not** look for a length field here. The ROM copy of the same song *does* carry a leading u16
length (`0x05B0` for the Prelude, ending exactly where the next song's header begins at ROM
`0x3C361`) — that is a ROM-side convenience, and the SPC copy does not have it.

### 1.2 The driver's own tables are in the snapshot, and they are authoritative

The FF4 driver carries its own command-length table and note-length table and indexes them at run
time. Both are in ARAM and both are located by byte pattern:

```
FF4 VCmdExec                       ARAM $0C71
  sbc a,#$d2 ; asl a ; mov y,a ; mov a,$17ee+y ; push a ; mov a,$17ed+y ; push a
  mov a,y ; lsr a ; mov y,a ; mov a,$1849+y ; beq ...
                                   ^^^^^^^^^^ handler address table
                                              ^^^^^^^^^^ command length table

note length                        ARAM $0A0D
  mov x,#$0f ; mov y,#$00 ; div ya,x ; mov x,$27 ; mov a,$18b1+y
                                                          ^^^^^^^^^^ note length table

instrument load                    ARAM $0F13
  mov $02c1+x,a ; mov y,a ; mov a,$ff00+y ; mov $0300+x,a ; ret
                                   ^^^^^^^^^^ tuning / sample-number table
```

The driver's command-length table is 48 bytes at `$1849`, indexed by `cmd - $D2`:

```
idx  0.. 7 : 03 03 01 02 03 03 03 03     cmd D2 D3 D4 D5 D6 D7 D8 D9
idx  8..14 : 01 01 01 01 01 01 01        cmd DA DB DC DD DE DF E0
idx 15..31 : 00 x17                      cmd E1 .. F1
idx 32..35 : 03 03 02 03                 cmd F2 F3 F4 F5
idx 36..45 : 00 x10                      cmd F6 .. FF
```

Note-length table at `$18B1`, 15 entries — `C0 90 60 48 40 30 24 20 18 10 0C 08 06 04 03` =
`192 144 96 72 64 48 36 32 24 16 12 8 6 4 3` ticks at PPQN 48. This is the FF4 table in
`AkaoSnesSeq::LoadEventMap` (`NOTE_DUR_TABLE_FF4`) exactly, read from the machine instead of copied
from a source file.

### 1.3 Per-song samples really are in the snapshot

The Prelude's manifest lists samples 4, 1, 7 (see §4). Searching ARAM for those samples' ROM bytes:

| sample | ROM offset | length | found in ARAM at |
|---|---|---|---|
| 4 | `0x026546` | 9009 | `0x3000` |
| 1 | `0x02498C` | 6048 | `0x5331` |
| 7 | `0x02956D` | 387 | `0x6AD1` |

The other 19 samples are **absent** — the driver uploads only what the song needs. So an SPC gives
the exact per-song sample set, which is a better basis for a bank replacement than assuming all 22.

The DSP `DIR` table (`$1E00`, page from register `$5D`) lists only the seven *resident boot* samples
at `$CA70`–`$CBE1`; it is **not** rewritten for the song's own instruments in the snapshot. Do not
use `DIR` to enumerate a song's samples.

---

## 2. Command set (AKAO SNES V1)

Opcode `0x00`–`0xD1` is a note, rest or tie. `0xD2`–`0xFF` is a command.

| op | name | operands | effect |
|---|---|---|---|
| `00`–`D1` | note / rest / tie | 0 | see §3 |
| `D2` | TempoFade | 3 (`u16` len, `u8` tempo) | len 0 ⇒ set tempo |
| `D3` | NOP1 | **3** | no effect |
| `D4` | EchoVolume | 1 | |
| `D5` | EchoFeedbackFIR | 2 | |
| `D6` | PitchSlideOn | 3 (delay, length, semitones) | |
| `D7` | TremoloOn | 3 (delay, rate, depth) | |
| `D8` | VibratoOn | 3 (delay, rate, depth) | |
| `D9` | PanLfoOnWithDelay | 3 (delay, rate, depth) | |
| `DA` | Octave | 1 | absolute |
| `DB` | ProgramChange | 1 | `0x40 + n` for instrument *n* |
| `DC` | VolumeEnvelope | 1 | envelope preset index |
| `DD` | GainRelease | 1 | release rate |
| `DE` | DurationRate | 1 | note length as a percentage |
| `DF` | NoiseFreq | 1 | |
| `E0` | LoopStart | 1 | count; 0 ⇒ infinite |
| `E1` | OctaveUp | 0 | |
| `E2` | OctaveDown | 0 | |
| `E3`–`E5` | NOP | 0 | |
| `E6` | PitchSlideOff | 0 | |
| `E7` | TremoloOff | 0 | |
| `E8` | VibratoOff | 0 | |
| `E9` | PanLfoOff | 0 | |
| `EA` | EchoOn | 0 | |
| `EB` | EchoOff | 0 | |
| `EC` | NoiseOn | 0 | |
| `ED` | NoiseOff | 0 | |
| `EE` | PitchModOn | 0 | |
| `EF` | PitchModOff | 0 | |
| `F0` | LoopEnd | 0 | |
| `F1` | End | 0 | |
| `F2` | VolumeFade | 3 (`u16` len, `u8` vol) | len 0 ⇒ set volume |
| `F3` | PanFade | 3 (`u16` len, `u8` pan) | len 0 ⇒ set pan |
| `F4` | Goto | 2 (`u16` APU address) | unconditional jump |
| `F5` | LoopBreak | 3 (`u8` count, `u16` dest) | jump once the count is reached |
| `F6` | Unknown | 0 | CPU-controlled jump |
| `F7`–`FF` | End | 0 | duplicates |

**`0xD3` takes three operand bytes, not one.** VGMTrans' `LoadEventMap` maps it to `EVENT_NOP1`
which consumes one byte; its *own* FF4 fingerprint table (`AkaoSnesScanner.cpp`,
`FF4_VCMD_LEN_TABLE`) and the driver's table at `$1849` both say three. The driver is what ran.

### 2.1 Loops

`E0 count` pushes a loop; `count == 0` means infinite (the driver stores `count + 1` if non-zero, so
0 stays 0). `F0` closes it. `F5 count,dest` increments that loop level's own counter and jumps to
`dest` when it matches — and for V1 only, it also decrements the innermost loop's remaining count.
Nesting depth is 4 (`AKAOSNES_LOOP_LEVEL_MAX`).

A song that loops forever never reaches `F1`. That is normal: the Prelude has no `End` on any of its
eight tracks and loops from `F4`/`F0` indefinitely.

---

## 3. Notes

```
noteIndex = opcode / 15        // 0..13
durIndex  = opcode % 15        // 0..14
length    = noteLengthTable[durIndex]        // ticks, PPQN 48
sounding  = length - 2  (unless slur/legato, in which case length)
key       = octave * 12 + noteIndex + transpose
octave starts at 6
```

`noteIndex` `0`–`11` is a pitch class (C…B); `12` is a **rest**; `13` is a **tie**. `14*15 = 210 =
0xD2`, which is why the note range ends exactly there.

The clock advances by `length`, always — a rest and a tie advance it too. A tie extends the previous
note by `length - 2` and emits no new onset.

**The first implementation had this inverted** (`durIndex = op / 14`, `noteIndex = op % 14`) against
a 15-entry table, which is why nothing it produced resembled the music.

---

## 4. FF4 instruments and samples

The sequence selects instruments as `0x40 + n`. The ROM holds a per-song manifest of the sample IDs
that song needs (`0x02400F`, 32 bytes per song, 16 little-endian u16). Measured across songs, the
correspondence is exact and positional:

> the **k-th** entry of a song's sample manifest is the sample used by program **`0x40 + k`**.

| song index | manifest | programs seen in the sequence |
|---|---|---|
| 1 | 1 6 11 16 10 7 | 64 65 66 67 68 69 |
| 7 | 6 1 9 16 5 14 15 | 64 … 70 |
| 8 | 6 9 13 12 | 64 … 67 |
| 21 | 4 1 7 | 64 65 66 |
| 39 | 6 1 9 16 17 12 13 | 64 … 70 |
| 44 | 6 1 9 12 10 16 | 64 … 69 |

Six songs, six exact matches, including the count. Sample ID `n` indexes the ROM BRR pointer table
at `0x024942 + n*3` (entry 0 is unused), each entry being a `u16` byte length followed by BRR blocks.

### 4.0 The three per-instrument tables, and their layouts

The sound header at `0x024000` holds 24-bit pointers (in the SNES bank-relative form
`tools/snes_sample_extract.py::_add_ptr_offset` decodes) to three parallel tables. **All three are
indexed by SAMPLE ID and all three have an unused entry 0**, but they do not have the same stride, and
reading one of them at another one's stride is a bug that shipped in this repository for a round:

| pointer field | ROM address | layout | entry for sample `n` |
|---|---|---|---|
| `sound base + 3` | `0x024942` | 23 × 3 bytes | `u16` byte length, then the BRR blocks |
| `sound base + 9` | `0x0248CF` | 23 × **4** bytes | `u16` at **+2** = loop start, in BYTES into the BRR data |
| `sound base + 12` | `0x02492B` | 22 bytes (one per instrument, no unused entry) | the tuning byte, read at `id-1` |

The tables are contiguous — the loop table's 23 four-byte entries end at `0x02492B`, exactly where the
frequency table begins — which is what fixes the loop table's extent rather than leaving it to taste.

**The loop table's values are byte offsets into the sample's BRR data**, always a whole number of
9-byte blocks, and they are what the driver programs: on The Prelude's own snapshot the driver's
`(start, loop)` record table at ARAM `0x1F00` reads `(3000,3000) (5331,534C) (6AD1,6C42) (5FC7,6582)
(72CC,72CC) (47A0,4911)` — offsets 0, 27, 369, 1467, 0, 369 for samples 4, 1, 7, 16, 10 and one more.
Across 24 snapshots the pair `(address, address + offset)` is present in ARAM for 129 of the 138
(sample, song) combinations found, and the offsets agree with the ROM's own loop bit in all 22 cases:
the ten samples whose END block carries the loop bit are exactly the ten with a non-zero offset.

**The DIR table at ARAM `0x1E00` is not an oracle for this.** As §1.3 says, it holds only the seven
resident boot samples (`0xCA70`–`0xCBE1`) and every entry from 7 on is `0xFFFF`; it is not rewritten for
a song's own instruments. Its boot entries do corroborate the *unit*, though: their loop points are 27,
36 and 54 bytes after their starts, all whole numbers of BRR blocks.

### 4.1 Which song number is which title

The ROM's song index is **not** the soundtrack number. Verified by loading each `.spc`'s ARAM `$2000`
and matching it byte-for-byte against every ROM song header (`scratch/rom-probe/spc_to_song.json`).
Notable rows, all measured:

| ROM index | title | ROM index | title |
|---|---|---|---|
| 1 | Prologue | 39 | Fight 1 |
| 7 | The Final Battle | 43 | Chocobo Forest |
| 13 | Main Theme | 44 | Red Wings |
| 18 | Melody of Lute | 21 | The Prelude |
| 19 | Theme of Love | 50 | Toroian Beauty |
| 20 | Kingdom Baron | 51 | Mystic Mysidia |

The existing `defaultTitleForFf4Song` table in this repository is wrong from index 1 onward and must
be replaced with this one.

---

## 5. Tempo

```
bpm = 60000000 / (48 * (125 * 0x24)) * (tempo / 256)  =  277.777… * tempo / 256
```

FF4 runs a hardware timer at `0x24 * 125 Hz` and advances one tick per PPQN step. FF7's driver
expresses tempo as a 16-bit period instead, and this repository's player converts it with
`bpm = period * 0.0046512` at PPQN 48 — i.e. `period = 60000000 / (bpm * 48)`.

---

## 6. How this was verified

1. **Against an independent conversion.** `I:\music work\spc\ff4_extracted\The Prelude.mid` was
   converted by unrelated tooling roughly a decade ago. All eight of its tracks match the decoder
   below note-for-note on pitch and onset, e.g. track 0 begins
   `36 38 40 43 48 50 52 55 60 62 64 67 …` and track 1 begins `60 62 60 59 62 60 64 62 60 59 …`.
2. **Against the human transcription.** `I:\music work\spc\ff4\01 The Prelude.mml` encodes the same
   arpeggio canon — three layers offset by 8 and 16 ticks, `c d e g` ascending by octave — and the
   decoder reproduces it.
3. **SPC against ROM.** A second decoder reading the ROM was written independently and the two were
   compared over every song that exists in both (`scratch/rom-probe/crosscheck.py`). The first
   comparison disagreed; the disagreement was traced to the ROM-side decoder discarding the target of
   every `F4` jump, not to the SPC one.

---

## 7. What the previous implementation got wrong

Kept because each of these is a trap that looks plausible.

| # | the guess | what is true |
|---|---|---|
| 1 | `durIndex = op/14`, `noteIndex = op%14` | inverted, and the divisor is 15 |
| 2 | `0xD3` consumes nothing | three operand bytes |
| 3 | `0xD4` is channel volume, `0xD5` is pan | echo volume, echo feedback/FIR |
| 4 | unhandled opcodes skip 1 byte | `D6`, `D9`, `F4`, `F5` desync the track |
| 5 | `F1`/`F7`–`FF` are end-of-track, `F1` maybe a break | `F1` is End; `F4` is a jump and is used constantly |
| 6 | first note is `(octave+1)*12 + n`, octave 4 | `octave*12 + n`, octave starts at 6 |
| 7 | note opcode on the FF7 side is `noteIndex*11 + min(durIndex,10)` | FF7 packs `class*11 + lengthIndex`; 15 FF4 lengths must be *converted* to the 11 FF7 lengths, never clamped |
| 8 | tempo `bpm = tempo*1.5+40` | `277.78 * tempo/256`, then to an FF7 period |
| 9 | a ROM song's script starts with a 16-bit length | that is the ROM copy; the SPC has eight pointers and no length |
| 10 | `seq.size/length/id/trackBits/offset/vma` and `track.offset` left at zero | the FF7 encoder reads all of them; every event also needs `operandBytes` set |

---

## 8. Sources

- VGMTrans `AkaoSnesSeq.cpp` / `AkaoSnesSeq.h` / `AkaoSnesScanner.cpp` / `AkaoSnesInstr.cpp`
  (zlib licence) — the command set, the note arithmetic, the loop and jump semantics.
- The FF4 driver binary inside any FF4 SPC, at ARAM `$0800` — the command-length table, the
  note-length table, and the handler address table, read directly rather than cited.
- `I:\music work\spc\ff4\*.spc` — 70 song snapshots.
- `I:\music work\spc\ff4\Final Fantasy II (USA).sfc` — the sample library and the song/sample
  manifests, and the cross-check source for §6.3.
- `scratch/rom-probe/ff4spc.py` — the reference decoder these claims come from.

---

## 9. The conversion, end to end — and what was measured

This section records the evidence for the finished feature, because a claim that a conversion
"works" is worth nothing without it. Every figure below came from a command run on a real file.

### 9.1 The artifact

`tools/ff4import` takes an FF4 song and a real Final Fantasy VII `.minipsf`, decodes the FF4
sequence, places it at the host container's own VMA, refuses to write when it would overrun the
driver, and calls `edit::exportSong`. The result is a genuine FF7 PSF whose own driver plays FF4
music — not a synthetic container, so only one thing is new.

```
ff4import --rom <FF2us.sfc> --song 21 --host "FF7PSF\101 The Prelude.minipsf" --out <converted>
    source   : song 21 (The Prelude), 873 notes across 8 tracks
    host     : 101 The Prelude.minipsf, sequence at vma 0x801D0000, 131072 bytes of room
    result   : converted sequence 1701 bytes; the host's own was 5312
```

Read back with `psfinfo --disasm`, it is genuine AKAO VERSION_1_0: `id 21`, `size 0x695`, ppqn 48,
track bits `0x0000FF` (8 tracks), 1310 events, 873 notes, and the first track opens with
`E8 Tempo(20996)` → `FD TimeSignature(48,4)` → `FE Measure(1)` → `EA ReverbDepth(70)` → `A5 Octave(3)`
→ `04 Note(key 36, dur 10)`. That is the Prelude's C2 D2 E2 G2 arpeggio on 12-tick (16th-note)
spacing at PPQN 48.

### 9.2 It plays, and the SPU driver agrees with the source

Measured by the PSF SPU Player's own emulator core over 12 seconds:

```
akaoDetected = 1   driverType = 1   renderFailed = 0
tempo = 20996   ticksPerBeat = 48   beatsPerMeasure = 4
voices with nonzero ENVX = [0, 6, 7], all peaking at 32767
PITCH writes per voice:  0 -> 82, 6 -> 81, 7 -> 80;  every other voice -> 1 (the power-on 0x3FFF)
key-ons = 242   key-offs = 972
```

Three voices with about eighty pitch writes each are the Prelude's three-layer arpeggio canon. And
the intervals the driver actually wrote to the pitch register match the FF4 source exactly:

```
measured intervals : [2, 2, 3, 5, 2, 2, 3, 5, 2, 2, 3, 5, 2, 2, 3]
expected intervals : [2, 2, 3, 5, 2, 2, 3, 5, 2, 2, 3, 5, 2, 2, 3]     identical
```

The absolute register reading is about 89 semitones above the source *note number*, and that is not
an error: the player's `MIDI` column is the voice's playback **rate**, and the sounding note also
depends on the sample's unity key (MCP-BUILD.md §5 states this). The original FF7 Prelude reports
its busiest voice at MIDI 124.2 on the same scale, so a converted file lands in the same band as a
real one. **Intervals are the meaningful comparison; absolute register values are not.**

### 9.3 It is not tuned to one song

Twenty FF4 songs were converted in one sweep — indices 1, 2, 3, 7, 8, 9, 13, 15, 18, 20, 21, 22,
26, 29, 33, 39, 43, 44, 47, 50 — and **all twenty succeeded** (1188–2068 bytes each). Six of them
were then measured through the SPU, and all six reported `akaoDetected=1` with 6 to 8 simultaneous
voices sounding:

| ROM song | writes | max voices | key-ons |
|---|---|---|---|
| 1 Prologue | 1153 | 7 | 34 |
| 3 The Porno Magazine (ends) | 998 | 6 | 35 |
| 7 The Final Battle | 2300 | 7 | 98 |
| 8 Fanfare | 2286 | 6 | 142 |
| 39 Fight 1 | 1811 | 8 | 74 |
| 44 Red Wings | 2496 | 6 | 65 |

### 9.4 Both sample methods

The same converted FF4 sequence rendered two ways, which is the pair of behaviours the request
asked to have tested:

```
A  --ff4-bank <rom> --ff4-spc <prelude.spc> --render-bank <converted>   ff4seq-ff4bank.wav
     490 notes keyed on, peak 6657 (20.3% FS), RMS 1337.8   PASS: audio produced through the supplied bank
B  --render <converted>                                                  ff4seq-ff7bank.wav
     peak 4532, RMS 869.6                                    PASS: audio produced
```

A is the **sample bank replace**: the FF4 sequence on the FF7 driver with FF4's own samples
transcoded to PSX ADPCM. B is the **accurate sample mapping**: the same sequence with the FF7 bank.
Both are produced by the same converter, and the mapping the modal chooses is what decides which of
the two a user hears.

**The two modes do not emit the same `ProgramChange` number, and that is not a detail.** Which bank
will play decides what the operand MEANS:

| mode | what the sequence carries | what resolves it |
|---|---|---|
| mapped (the FF7 bank) | the FF7 program the mapping chose, e.g. `42` | the FF7 driver's own `program % articulationCount()` |
| Replace Soundbank | the FF4 **sample id**, e.g. `1` | `AkaoBank::programMap`, filled by `buildFf4Bank` |

The first version of this feature emitted an FF7 program in BOTH modes, and against the FF4 bank
`42 % 22` is row 20 - sample 21, a one-shot timbale standing in for the looped string ensemble. The
symptom was the user's "the samples do not loop correctly": the parts that should have sustained were
the ones being replaced. The bank's articulations are indexed by **sample id**, one per ROM
instrument, in sample-id order for the full bank and in ARAM upload order for an SPC-restricted one -
which is exactly why the mapping is recorded (`AkaoBank::programMap`) instead of being computed from
the position in the list.

### 9.5 What the conversion still cannot express

Kept here rather than discovered later, and counted per song in `Sequence::diagnostics`:

- **Echo FIR index** (FF4 `D5`'s second operand) has no FF7 equivalent and is dropped.
- **Fade lengths are clamped** to 255: FF4's are 16-bit, FF7's are one byte.
- **An infinite FF4 loop is written as ONE pass plus the loop point.** FF7's `0xC9` operand is a pass
  COUNT in which 0 means 256, so it cannot express "for ever"; what it can express is where the loop
  returns TO. The converter therefore closes the loop with operand 1 and keeps the `0xC8` at the FF4
  loop point, which is what the sequencer's Loop toggle repeats. This bullet used to read "becomes 256
  passes", and that was the user-visible defect: 256 passes made The Prelude's expanded timeline
  789,504 ticks - the transport read 3h15m and the view drew the song hundreds of times over.
- **The volume-envelope preset** (FF4 `DC`) is dropped; FF4's preset table is not established
  anywhere in this project.
- **Duration rate** (FF4 `DE`, a percentage) has no FF7 counterpart.
- The **tuning table** at ARAM `$FF00` is deliberately not interpreted: it reads as one repeated
  value in every snapshot here, which is stale state rather than the song's per-song tuning.


---

## 10. Modulation audit: vibrato, tremolo, pan-LFO (panbrello), and per-channel echo

**Status: inventory done, parameter scales NOT verified.** The user asked for "a mass audit research
project for all the vibrato types", noted that FF4 "does know that there are panbrellos", and asked whether
tremolo exists. Answers, from the driver's own command table and the converter:

| FF4 | operands | FF7 emitted | player support | state |
|---|---|---|---|---|
| `D7` TremoloOn | 3 (delay, rate, depth) | `0xB8` Tremolo (delay, rate, shape=0) + `0xB9` TremoloDepth | `case 0xB8` / `0xB9` | converted; RATE and DEPTH scales unverified |
| `D8` VibratoOn | 3 (delay, rate, depth) | `0xB4` Vibrato (delay, rate, shape=0) + `0xB5` VibratoDepth | `case 0xB4` / `0xB5` | converted; **the user hears no vibrato**, so a scale is wrong |
| `D9` PanLfoOnWithDelay | 3 (delay, rate, depth) | `0xBC` PanLfo (rate) + `0xBD` PanLfoDepth | `case 0xBC` / `0xBD` | converted; the DELAY operand is dropped with a diagnostic |
| `E7` / `E8` / `E9` | 0 | `0xBA` / `0xB6` / `0xBE` (the three Offs) | yes | converted |

**So FF4 DOES support tremolo (`D7`) and a pan LFO (`D9`)** - both are in the command table above and both
are already converted. What is *not* established is whether the operands mean the same thing on the two
sides, and the user's "I'm not hearing vibrato" is the evidence that at least one does not:

* **RATE.** FF4 stores a rate byte; FF7's `0xB4` rate is its own scale, and the player turns it into a
  modulation frequency. A conversion that carries the byte across unchanged can produce a wobble far above
  or below the audible vibrato range (a 0.2 Hz drift reads as "no vibrato").
* **DEPTH.** Same question for `0xB5` / `0xB9` / `0xBD`: FF4's depth is a byte of envelope/LFO amplitude,
  FF7's is a modulation amount, and the player's zero-depth default means "no modulation has been set".
* **SHAPE.** `0xB4`/`0xB8` take a third operand the converter fills with 0. FF4's "vibrato types" - the
  user's phrase - are not in the command (the driver has one vibrato command), so any per-instrument
  vibrato *character* must live in the driver's own tables rather than in the sequence. **This is the
  first thing to look for**: a per-instrument vibrato/tremolo record, the way the tuning and loop tables
  are per-sample.
* **DELAY.** FF4's delay operand is dropped for `D9` and carried for `D7`/`D8`. **CLOSED 2026-10-16
  (section 13.12): the unit is `operand1 + 1` SEQUENCE TICKS**, not frames - the emitted `0xB4`/`0xB8`
  operand is now the source operand plus one and needs no timebase conversion at all.
  **THE FF5 SIDE IS NOT SETTLED BY THIS AND MUST NOT BE "ALIGNED" TO IT.** docs/44 section 11.17 leaves the
  FF5 fade length and vibrato delay RAISED ("the UNIT IS NOT ESTABLISHED", with an earlier revision's
  tick-rate reading withdrawn), while `akao_snes_v3_convert.cpp` `case 0xD7` still carries the same
  frames->ticks form this section removes from FF4. Two different drivers, two different measurements, no
  transfer: settling FF5 needs its own poll of `$0160`, the way section 13.12 polled `$0400` here.

**Method for the audit** (resumable): for each of the three commands, decode a song that uses it, print the
FF4 operands beside the emitted FF7 operands and the player's derived frequency/amplitude, then measure the
modulated signal (the tests already have an autocorrelation estimator and a rendering harness:
`tests/ff4_import.cpp`, `tests/vibrato_note_delay.cpp`). The question to answer for each is one sentence:
"does the converted vibrato wobble at the same rate and depth as the original?"

### Per-channel echo

FF4's echo is not global: the S-DSP enables it **per voice** through the EON register, so a song can echo some
channels and not others. Our conversion emits FF7's global switch - `case 0xEA` (FF4 echo on) -> `0xC2
ReverbOn`, `case 0xEB` -> `0xC3 ReverbOff`, plus `0xEA` depth from the D4 volume - so every track gets the
same treatment, which is the user's "reverb is not triggering for the channels that they're set to". Two ways
to fix it, and the choice is a design decision rather than a reverse-engineering one:

1. **Player-side per-track reverb send**: the PSX SPU has no per-voice echo bit (it is global), so this
   would be our own model - a per-track reverb send scaled into the master reverb, driven by a new cue.
2. **Importer-side gating**: read EON from the snapshot and emit `0xC2` only when at least one *sounding*
   track is echo-enabled... which cannot express "some channels" at all.

**THE REGISTER ADDRESSES IN THIS PARAGRAPH WERE WRONG WHEN FIRST WRITTEN, AND THE RESEARCH CORRECTED THEM.**
EON is DSP `$4D`, not `$3D` (`$3D` is NON), and the rest of the block is DIR `$5D`, ESA `$6D`, EDL `$7D` - the
first version had the columns shifted by one. It was caught by reading the driver's own writes: its only two
`$4D` writes are "EON <- dp $7E" at ARAM `$0890` and "EON <- 0" at `$109C`, and a driver does not fill the
noise-enable register from its echo bitmap; corroborated by `$5D` holding `0x1E` in 67 of 67 snapshots with a
real sample directory at ARAM `$1E00`. **docs/31-ff4-per-channel-echo.md** has the full evidence, the rule
(EON is per CHANNEL and changes mid-song: the `0xEA`/`0xEB` handlers set and clear a per-channel bitmap that
the per-frame mixer writes out), the per-track mapping for six songs, and the two designs.

---

## 11. Modulation audit findings

**Status: the operand SEMANTICS are settled by the driver's own code, and the reason the converted vibrato
is inaudible is found. The exact Hz scale of the fix is NOT settled — it needs one measurement, and this
section says which one and why the ROM cannot supply it.**

Section 10 said the inventory was done and the parameter scales were not. This is the follow-up, so it does
not repeat the inventory. It answers four things: what the driver does with `D6`/`D7`/`D8`/`D9` operands,
whether a per-instrument vibrato record exists (it does not), what the FF7 side does with the bytes the
converter emits, and one worked example from a real song.

**Method (so it can be resumed).** A complete 256-opcode SPC700 disassembler and a recursive walk were
written for this round, because the probes in section 10's list only carry ~35 opcodes and a linear sweep
mis-decodes this driver. The walk starts at the boot routine at ARAM `$0800` and at all 46 dispatch-table
handlers from `$17ED`, follows every branch and `CALL`, and reaches **1902 instructions covering
`$0800`-`$14FF` and `$1800`-`$18FF`**; everything from `$1900` up is the driver's data (the preset table at
`$1D00`, the loop/record tables at `$1F00`, the envelope programs at `$F900+`), which is why those pages are
correctly unreached. Probes: `scratch/mod_disasm.py` (opcode table), `scratch/mod_recursive.py`,
`scratch/mod_trace.py` (the walk plus a gap audit), `scratch/mod_xref.py` (cross-references),
`scratch/mod_handlers.py`, `scratch/mod_consumers.py`, `scratch/mod_census.py`, `scratch/mod_ff7_out.py`,
`scratch/mod_table.py`, `scratch/mod_correct.py`, `scratch/mod_tick_counter.py`.

Two decode points were checked rather than assumed, because a decode that steps over one instruction makes
every later xref a lie, and section 27's first pass hit exactly that:

* `$12E9` is the two-byte `AND A,[dp+X]` (`27 FD`), not a three-byte form. `scratch/mod_correct.py`
  enumerates **every exact tiling** of `$12E0`-`$1329` and there is exactly one, so the alignment is not a
  judgement call. The byte-level check that proves it: `27` is `AND A,[dp+X]`, 2 bytes, and `2D` is
  `PUSH A`, 1 byte, so `$12EB` is a real instruction start — a three-byte reading would leave `2D` inside
  an operand and there would be no `POP Y` for the `PUSH A` to pair with.
* The obvious suspicion in the same block — that the periodic `09 8D 8B` / `09 8D 8C` sequences meant the
  walk had lost alignment — is **wrong**, and the tiling check says so: those are the three-byte
  `OR dp(d),dp(s)` and they are part of the driver's own sync/mask idiom, not evidence of a mis-step.

### 11.1 The four handlers, and what each does with its three operands

Dispatch (from `$17ED`, present bytes at `$1849`), as section 1.2 describes:

```
$ python scratch\mod_handlers.py
  D6 PitchSlideOn         idx  4 handler $0E5F present 03
  D7 TremoloOn            idx  5 handler $0E8E present 03
  D8 VibratoOn            idx  6 handler $0EC0 present 03
  D9 PanLfoOnWithDelay    idx  7 handler $0EE9 present 03
  E6 PitchSlideOff        idx 20 handler $0E8A present 00
  E7 TremoloOff           idx 21 handler $0EBC present 00
  E8 VibratoOff           idx 22 handler $0EE5 present 00
  E9 PanLfoOff            idx 23 handler $0F0F present 00
```

`D8`'s handler, disassembled (`mod_handlers.py`, and step by step in `mod_consumers.py`):

```
$0EC0: BC           INC A                 ; operand 1: the handler pre-increments it.  Why is below.
$0EC1: D5 E1 03     MOV !$03E1+X,A        ;   -> the voice's DELAY block, high byte
$0EC4: 3F 85 0C     CALL $0C85            ; read the next operand byte from the track stream
$0EC7: 5C           LSR A                 ; operand 2: HALVED
$0EC8: D5 01 04     MOV !$0401+X,A        ;   -> the voice's RATE block, high byte
$0ECB: C4 30        MOV $30,A             ;   -> also the dividend for the later divide
$0ECD: 3F 85 0C     CALL $0C85            ; read the next operand byte
$0ED0: 8F 00 31     MOV $31,#$00
$0ED3: 8F 00 32     MOV $32,#$00
$0ED6: C4 33        MOV $33,A             ; operand 3 -> the divisor
$0ED8: 3F C7 10     CALL $10C7            ; compute  pointer / operand 3   (see 11.1.1)
$0EDB: BA 32        MOVW YA,$32
$0EDD: D5 60 05     MOV !$0560+X,A        ;   -> the voice's PHASE INCREMENT, low
$0EE0: DD           MOV A,Y
$0EE1: D5 61 05     MOV !$0561+X,A        ;   -> the voice's PHASE INCREMENT, high
$0EE4: 6F           RET
```

The three Offs are single stores (`E7` -> `$03C1`, `E8` -> `$0401`, `E9` -> `$0381`), i.e. each clears one
byte of its block, which is why `E8` disables the vibrato: `$0401 == 0` is the "not armed" test at `$0BB3`.

`D7` and `D9` are the same shape with different block addresses and one difference each:

| | operand-1 block (countdown) | operand-2 block | increment block | the difference |
|---|---|---|---|---|
| `D6` PitchSlide | `$0461` | - | `$0600` | no divide; the operand is stored as-is |
| `D7` Tremolo | `$03A1` | `$03C1` | `$0500` | `$32`/`$33` are **`EOR #$FF`**-ed before the add, so the accumulator counts UP to zero from below; then `INCW $32` |
| `D8` Vibrato | `$03E1` | `$0401` | `$0560` | the accumulator is a plain 16-bit two's-complement increment |
| `D9` PanLFO | `$0361` | `$0381` | `$04A0` | operand 2 is stored raw at `$0381` — the `LSR A` at `$0EF3` is **dead**, its result is overwritten by the `CALL $0C85` at `$0EF6`, which is why `$0381` holds the full operand and not half of it |

#### 11.1.1 The arithmetic: `$10C7` is a RECIPROCAL, and the third operand is its divisor

This is the load-bearing routine, called by all four handlers:

```
$10C7: CD 00        MOV X,#$00
$10C9: D8 34        MOV $34,X            ; clear the 24-bit accumulator $34/$35/$36
$10CB: D8 35        MOV $35,X
$10CD: 0B 32        ASL $32              ; \  shift the 16-bit value at $32/$33 and the
$10CF: 2B 33        ROL $33              ; |  24-bit accumulator left, four bytes at a time
$10D1: 2B 34        ROL $34
$10D3: 2B 35        ROL $35
$10D5: BA 34        MOVW YA,$34
$10D7: 5A 30        CMPW YA,$30          ; compare against the dividend at $30/$31
$10D9: 90 06        BCC $10E1
$10DB: 02 32        SET1 $32.0
$10DD: 9A 30        SUBW YA,$30
$10DF: DA 34        MOVW $34,YA
$10E1: 3D           INC X
$10E2: C8 10        CMP X,#$10          ; 16 iterations
$10E4: D0 E7        BNE $10CD
$10E6: F8           MOV X,A
$10E7: 27 6F        AND A,[$6F+X]
$10E9: CB F2        MOV $F2,Y            ; <- the DSP-write routine docs/24 1.2 documents
$10EB: C4 F3        MOV $F3,A
$10ED: 6F           RET
```

Sixteen shift-subtract steps is restoring division: the 24-bit remainder in `$34/$35` becomes the quotient
`(dividend << 16) / divisor`, i.e. **the value the handler stores at `$0560`/`$0561` is `$10C7`'s
reciprocal output**. `$0ED6` puts **operand 3** in the divisor. Two consequences, and they are the ones that
matter:

* **operand 3 is the divisor of the LFO's increment**, so it is a rate/period-like quantity and not an
  amplitude: a larger operand 3 gives a smaller increment. That direction agrees with FF7's own
  `kAkaoVibratoRate1Hz / code` convention, which is a sanity check and not a proof.
* **operand 2's halved value at `$0400`/`$0401` is not a phase increment.** Nothing that accumulates a phase
  reads it as one: the sites naming `$0400`/`$0401` are the handler's store, the note-on clear at `$161E`,
  the `BEQ` arm test at `$0BB3`, and the gate/scale copies at `$12AE` and `$12DC`. In the `$12EC`-`$1326`
  block it is used as a **scale factor on the increment** (the `MUL YA` chain), not as a step.

**Where the converter's "rate" byte actually goes, traced to its end.** The `$12D5`-`$12E7` prologue divides
operand 3 by 8 and uses the quotient as an index (`$12E5`-`$12E9`), which is consistent with an 8-step phase
cycle; the increment itself is then accumulated into `$05A0`/`$05A1` at `$12EC`-`$1300`. What this section
establishes beyond doubt is the *connectivity*: operand 3 reaches `$0560`/`$0561` through the reciprocal
divide, and operand 2's halved value reaches `$0400`/`$0401` and is read only as an arm flag and a scale.
Which of the two dominates the audible frequency, and by how much, is what the missing constant in 11.5
decides — it is stated there as unresolved rather than asserted here.

The `CALL $0C85` at `$0EC4`/`$0ECD` is the operand fetch, and it confirms the operand order is the order in
the stream (the three bytes after `D8`):

```
$0C85: E7 02        MOV A,[$22+X]        ; read a byte from the track pointer's buffer
$0C87: C4 26        MOV $26,A
$0C89: BB 02        INC $22+X            ; advance the pointer, 16-bit
$0C8B: D0 02        BNE $0C8F
$0C8D: BB 03        INC $23+X
$0C8F: 6F           RET
```

#### 11.1.2 The per-voice state, and the tick update that consumes it

`X` is the voice index and every block is 2 bytes wide per voice, so the driver's voice state is a set of
parallel `$XX00/$XX01` arrays. For the vibrato (`mod_consumers.py`, `mod_xref.py`):

| ARAM | meaning | written by | read by |
|---|---|---|---|
| `$03E0`/`$03E1` | countdown / delay, `operand 1 + 1`, a 16-bit value | `$0EC1` | `$0BD0`-`$0BDC`, `$0BF2`, `$0BFE` |
| `$0400`/`$0401` | arm flag / LFO scale: high byte = `operand 2 >> 1` | `$0EC8`, cleared at `$161E` | `$0BB0`, `$12AE`, `$0BDC` |
| `$0480` | LFO step index, 0..7, one per voice | `$124C` (tremolo), `$1298` (pan), `$1309` (vibrato) | `$12D5` |
| `$0560`/`$0561` | **phase increment = `$10C7`(dividend / operand 3)** | `$0EDD`/`$0EE1` | `$12EC`, `$12F3` |
| `$05A0`/`$05A1` | the phase ACCUMULATOR | `$0BAA`/`$0BAD` (note-on), `$12FC`/`$1300` | `$12B8` |

So there **is** a per-voice LFO accumulator (`$05A0`/`$05A1`), **there is no rate table** — the increment is
computed by the reciprocal divide at command time. The update is **gated by a per-voice three-tick counter**,
not run every tick, and that was recovered exactly:

```
$ python scratch\mod_tick_counter.py
  $11D0: 9B 49        DEC dp+X             ; the counter is DIRECT PAGE $49 + X
  $11D2: D0 42        BNE $1216            ; not expired: skip the modulators
  $11D4: E8 02        MOV A,#$02
  $11D6: D4 49        MOV dp+X,A           ; reload to 2 -> the update runs every 3 ticks
```

The routine is entered at `$11D0` (called from `$0972` and `$09C3`, both inside the per-tick body at
`$08EF`), and `scratch/mod_tick_counter.py` cross-references direct page `$49`/`$4A` across all 1902 decoded
instructions: four sites, all in this routine (`$0C05` and `$11D6` write it, `$11D0` decrements it, `$1169`
tests it). So **the modulation update steps once every 3 driver ticks**, and a frequency in Hz is therefore
`(driver ticks per second / 3)` times the per-step phase advance, not the tick rate itself.

The vibrato updater at `$12AE` reads, in order: `$03E1` as a countdown gate (`$12AE`-`$12B6`), then the
accumulator (`$12B8`-$`12C0`), then the step index with the wrap-to-8 test (`$12C2`-$`12D3`), then builds the
increment (`$12D5`-$`12E7`), and finally accumulates it into `$05A0`/`$05A1` (`$12EC`-$`1300`). Note the
inner 8-step loop: `$0480` is incremented and reset to 0 at 8, so the phase advances in **eight steps per
cycle** and the effective oscillating frequency is `(increment / 8)` accumulations per cycle.

### 11.2 There is NO per-instrument or per-preset vibrato record

The user's phrase "all the vibrato types" turns out to name something that does not exist in this driver, and
the evidence is direct rather than an absence of searching:

1. **All three modulation handlers get every parameter from the track stream.** `$0E8E`-`$0EE9` read their
   operands through `CALL $0C85` and store them into per-voice arrays; none of them indexes a table. The only
   table reads in the whole driver are the ones section 4.0 and docs/27 document: the sample/loop/tuning
   tables (`$024942`, `$0248CF`, `$02492B`), the envelope preset pointers at `$1D00`, the envelope programs at
   `$F900+`, the release-GAIN table `$18C0`, and the DSP register mirror at `$10F0`.
2. **`$0390` — where the halved operand 2 lands — is written and never read.**
   `scratch/mod_third_operand.py` cross-references it across all 1902 decoded instructions and prints
   nothing: its check *"every instruction naming `$0390`/`$0391`"* has no rows. A per-instrument vibrato
   record would have to be read by the modulation path; nothing in the modulation path reads any table.
3. **Nothing in the ROM's sound header points at one.** Section 4.0's three tables are contiguous and all
   three are indexed by sample id; the ROM region between `$02492B` and the BRR pointer table at `$024942` is
   the only space a fourth table could occupy, and it is the frequency table section 4.0 already documents.

So "the vibrato types" are **the three operands plus the off command**: a delay, a scale, and a step size,
sent per track per event. There is no per-snapshot or per-instrument vibrato character to read.

### 11.3 What the converter emits, read out of the converted file

The converter's `D8` case (`core/src/codec/snes/akao_snes_v1.cpp:819-823`) is:

```cpp
    case 0xD8: {
      const std::array<std::uint8_t, 3> raw{args[0], args[1], 0};
      pushFf7(walk, 0xB4, Category::Control, "Vibrato", tick, raw);
      push1(0xB5, Category::Control, "VibratoDepth", args[2]);
      break;
    }
```

so `0xB4` gets `(operand1, operand2, shape 0)` and `0xB5` gets `operand3`. That is not an inference about
what it *does*; the emitted bytes were read back out of the artifact:

```
$ build-ui\tools\ff4import.exe --rom "I:\music work\spc\ff4\Final Fantasy II (USA).sfc" --song 1 ^
    --host "FF7PSF\101 The Prelude.minipsf" --out scratch\mod_out\prelude1.minipsf
ff4import: source     Final Fantasy II (USA).sfc song 1 (Prologue)
ff4import:   notes    627 across 8 track(s)
ff4import: room       converted sequence is 1289 byte(s)
ff4import: wrote      scratch\mod_out\prelude1.minipsf (1540 byte(s))

$ python scratch\mod_ff7_out.py
every 0xB4 followed by three operands, in the converted image:
  offset $00030 (vma $801D0030): B4 60 32 00   next bytes B5 14 A3 64
  offset $0011A (vma $801D011A): B4 62 32 00   next bytes B5 14 A3 5A
  offset $002F3 (vma $801D02F3): B4 48 32 00   next bytes B5 14 A3 6E
  offset $003E2 (vma $801D03E2): B4 0A 0F 00   next bytes B5 28 A5 03
every 0xB5 (VibratoDepth) with its operand:
  offset $00034: B5 14    offset $0011E: B5 14    offset $003E6: B5 28    offset $003F2: B5 1E
```

Those match the source's Prologue operands exactly (`05 Prologue`: `d=96 r=50 x=20`, `d=98 r=50 x=20`,
`d=72 r=50 x=20`, `d=10 r=15 x=40`), so `0xB4`'s middle byte really is FF4's second operand, the one that
is 50 in 192 of the corpus's 217 `D8` events.

### 11.4 The FF7 side, and the reason the vibrato is inaudible

The player turns `0xB4`'s middle operand into a frequency with a divisor, and it treats `0xBC`'s operand as
literal Hz. These two are not the same convention:

`core/include/akseq/play/player.h:141-146`:

```cpp
inline constexpr double kAkaoVibratoRate1Hz = 6.25;  // 1/6.25 s = 160.0 ms, exact measured period

[[nodiscard]] constexpr double vibratoRateHzForCode(int code) noexcept {
  const int divisor = code <= 0 ? 1 : code;
  return kAkaoVibratoRate1Hz / static_cast<double>(divisor);
}
```

`core/src/play/player.cpp:1231`: `if (cue.a > 0) m.vibratoRateHz = vibratoRateHzForCode(cue.a);`
`core/src/play/player.cpp:1267`: `if (cue.a > 0) m.panRateHz = static_cast<double>(cue.a);`
`core/src/play/player.cpp:1251`: `if (cue.a > 0) m.tremoloRateHz = static_cast<double>(cue.a);`

and the depth, `core/src/play/player.cpp:1395-1398`:

```cpp
const double raw = m.vibratoDepth;
const double centsRange = (static_cast<int>(raw) & 0x80) != 0 ? 840.0 : 65.1;
const double fraction = static_cast<double>(static_cast<int>(raw) & 0x7F) / 128.0;
semitones = (centsRange / 100.0) * fraction * scale * wave;
```

**The reason the converted vibrato is inaudible is the operand the converter calls "rate", and it is not a
matter of taste.** The census over all 67 `.spc` snapshots here, `D8` fires **217 times**, and its second
operand is **50 in 192 of them (88.5%)** — it is the one operand FF4 essentially never varies:

```
$ python scratch\mod_census.py
  D8 Vibrato  delay n= 217  range 1..150  distinct=28
  D8 Vibrato  rate  n= 217  range 15..80  distinct=9   values=[15,20,24,25,28,30,40,50,80]
  D8 Vibrato  depth n= 217  range 10..100 distinct=13  values=[10,15,20,23,24,25,30,32,35,40,50,80,100]

$ python -c "...histogram over the D8 operand-2 column..."    # scratch/mod_rate_hist.txt
D8 total events: 217
operand-2 histogram: {15: 1, 20: 5, 24: 2, 25: 3, 28: 1, 30: 11, 40: 1, 50: 192, 80: 1}
share equal to 50: 192/217 = 88.5%

  05 Prologue.spc  D8 x7 ['d=96 r=50 x=20', 'd=98 r=50 x=20', 'd=98 r=50 x=20', 'd=98 r=50 x=20']
  04 Theme of Love D8 x6 ['d=90 r=50 x=10', 'd=100 r=28 x=30', 'd=140 r=25 x=20', 'd=140 r=30 x=30']
  44 Epilogue pt1  D8 x10 ['d=100 r=50 x=50', 'd=100 r=20 x=50', 'd=100 r=80 x=50']
  36 Dancing Calcobrina D8 x4 ['d=1 r=50 x=100', 'd=1 r=20 x=100', 'd=1 r=30 x=100']
```

The player is handed `50` for 192 of those 217 events, and `vibratoRateHzForCode(50) = 6.25 / 50`:

```
$ python -c "print(6.25/50)"
0.125
```

**A 0.125 Hz LFO is an eight-second cycle.** Eight seconds is not a vibrato: over any note a listener hears
one very slow pitch drift, which is exactly "I'm not hearing vibrato". And because the byte is the same in
almost every event, **nearly every converted FF4 song gets the same 0.125 Hz**, so the vibrato cannot vary
from song to song however the songs differ — which is the other half of the complaint, that the different
FF4 vibrato characters are not coming through. The remaining 25 events take values 15..40 and 80, which map
to 0.16..0.42 Hz and 0.078 Hz: all still far below the ~4-7 Hz a vibrato lives at.

The depth is **not** the cause. `0xB5` gets operand 3, whose observed range is 10..100, and the player's own
arithmetic puts that in a musical range: depth 20 is `65.1 * (20/128)` = **10.2 cents peak-to-peak**, depth 50
is 25.4, depth 100 is 50.9. Those are plausible vibrato depths.

The tremolo and pan-LFO have the same defect (`player.cpp:1251` and `:1267` take their operands as literal
Hz, so `0xB8` rate 50 is 50 Hz); only the vibrato divides, so only the vibrato is catastrophically slow, and
that is why it is the user-visible complaint.

### 11.5 Worked example: `05 Prologue`, track 3

Original operands, read straight out of the snapshot's stream (`scratch/mod_raw_event.py` prints the address
of every `D8` and the bytes around it):

```
  01 The Prelude  track 1 @ ARAM $21A1: D8 64 32 14 E0 0F B4 F0   -> D8 100 50 20
  01 The Prelude  track 5 @ ARAM $228D: D8 50 32 23 E0 0F B4 F0   -> D8  80 50 35
```

and for the song the conversion above used, `05 Prologue`, track 3 @ ARAM `$2219`: `D8 6E 32 14` =
`operand1 = 110 ($6E)`, `operand2 = 50 ($32)`, `operand3 = 20 ($14)`.

| stage | value |
|---|---|
| FF4 `D8` operands | delay `110`, scale `50`, step divisor `20` |
| what the driver does with them | `$03E1 <- 111` (a 16-bit countdown), `$0401 <- 25` (the arm flag), `$0560/$0561 <- $10C7(dividend / 20)` (the phase increment) |
| emitted FF7 `0xB4` | `B4 6E 32 00` (delay 110, rate 50, shape 0) — confirmed by `mod_ff7_out.py` for the same song on another track: `B4 62 32 00` |
| emitted FF7 `0xB5` | `B5 14` (depth 20) |
| the player's frequency | `vibratoRateHzForCode(50) = 6.25 / 50 = 0.125 Hz` |
| the player's depth | `65.1 * (20 / 128) = 10.2` cents peak-to-peak |
| the driver's own phase law | increment `= $10C7(dividend / operand3)` — operand 3 is the reciprocal's **divisor**, so it is period-like, while operand 2's halved value at `$0400`/`$0401` is a **scale** on that increment; the block at `$12AE` advances the accumulator 8 times per cycle, and the update is gated to run once every **3** driver ticks (`$11D0`-$`11D6`) |

**What cannot be measured without an emulator, stated plainly.** The original's intended frequency in Hz
cannot be stated from this ROM alone, for one missing constant and one missing per-voice factor:

* **The driver's tick rate.** The modulation update runs every 3 ticks, but how many of those ticks happen
  per second is set by the timer the main loop polls (the driver writes the SPC700 timer target through the
  DSP-write routine at `$0836`-`$083C`, and reads `dp $FD` in its wait loop at `$0893`). The timer's period
  comes from the DSP's own clock, and this round did not reduce it to a number. The candidate is the DSP
  sample rate divided by the timer's 8-bit target, but that is a hypothesis, not a reading, and it is **not**
  used as one here.
* **The dividend.** `$10C7`'s dividend is not a constant: the arm path at `$0B9C`-`$0BA5` copies
  `$0420`/`$0421` (a per-voice, note-derived value) into `$0440`/`$0460`, and the divide's operand at `$30`
  comes from `$0460`. So the increment is also scaled by per-voice state, which means the LFO's absolute rate
  is per-voice as well as per-song.

The driver-side prediction is therefore a **form**, not a number:

> vibrato frequency = (driver ticks per second / 3) × `$10C7(dividend / operand3)` / 8, per voice,

with `operand3` in the denominator of the divide, so **a larger operand 3 is a SLOWER vibrato**. That
direction happens to agree with the player's own `kAkaoVibratoRate1Hz / code` convention, which is a useful
sanity check but is not a calibration. The two numbers that close it are the timer period (measurable from
the emulator, or by driving the same DSP registers on the bench) and the per-voice dividend; the fastest
honest check is a breakpoint on `$11D0` plus the peak-to-peak period of the pitch register on a long note.
**No measurement is invented here.**

### 11.6 The code change, REVERTED 2026-10-22 (it was applied, then the user heard the regression)

> **REVERTED THE SAME DAY.** The swap below (operand 2 = depth, operand 3 = rate) was applied in commit
> `e2a7e31` from this section's reading, but the user then reported: "the vibrato in some of the songs is bad
> now ... Rydia's theme is trilling with its vibrato." The shipped converter and FF4 SPC writer are back to the
> pre-swap order (delay, RATE, DEPTH), and the tests pin that order again. The analysis below is kept because
> its register mapping is still the best description of the handler; what it does NOT justify is treating the
> two operands as a straight rate/depth swap in the model. Do not apply it again without an A/B against songs
> as well as effects.

Original heading and text:

> **APPLIED (2026-10-22).** The operand swap below is now in `akao_snes_v1.cpp` and its inverse in
> `ff4_spc_encode.cpp`: `D7`/`D8`/`D9` read **operand 3 as the rate divisor** and **operand 2 as the
> scale/depth**. The trigger was the user's report on FF4 effect 108 (`D8 00 02 FF`): the old order made the
> app play a fast vibrato at depth 255, which they heard as "it sounds like it's enabling pitch modulation
> when FF4 didn't have pitch modulation". The fixed model carries rate code 0x7F (slowest, divisor 255) and
> depths 2/10; `tests/ff4_sfx_spc_export.cpp` pins those bytes, and `tests/ff4_import.cpp` section [5b]
> checks the whole-ROM rate code against the operand-3 law.


Two changes, and the second is deliberately left as a single tunable constant rather than a guess dressed up
as a derivation. **Neither is applied — this round wrote only this document and the `scratch/mod_*` probes.**

**(a) The operand. This one is settled by 11.1.1 and is the actual reason nothing is audible.**

In `core/src/codec/snes/akao_snes_v1.cpp`, `SongDecoder::convertCommand`, `case 0xD8` (lines 819-823), the
rate byte must be FF4's **third** operand, because that is the one the reciprocal divide at `$10C7` uses as
the divisor and the one that reaches `$0560`/`$0561`; FF4's second operand lands at `$0390` and is never read
by anything:

```cpp
    case 0xD8: {
      // FF4's THIRD operand is the LFO rate: the D8 handler puts it in the DIVISOR of the reciprocal at
      // $10C7 and stores the quotient at $0560/$0561, which the tick update then accumulates. FF4's SECOND
      // operand is halved into $0400/$0401 and read only as an arm flag and as a scale on that increment -
      // and it is a value the corpus barely varies: 50 in 192 of 217 D8 events across the 67 snapshots, so
      // using it as the rate gave every song the same 0.125 Hz. Operand 3 varies 10..100.
      // Three operands still go out, so the byte count is unchanged.
      // NOT a complete fix on its own: the player's frequency scale is still FF7's (see (b) below).
      const std::array<std::uint8_t, 3> raw{args[0], args[2], 0};
      pushFf7(walk, 0xB4, Category::Control, "Vibrato", tick, raw);
      push1(0xB5, Category::Control, "VibratoDepth", args[2]);
      break;
    }
```

with the same operand swap for `case 0xD7` (line 812) and for the pan-LFO rate in `case 0xD9` (line 826).
`D7`'s and `D9`'s second operands have the same character as `D8`'s. **One thing this change does NOT
establish:** that a byte-for-byte copy of operand 3 into `0xB4` is the right *scale*. The FF7 player's rate
operand and FF4's are different quantities, so (a) without (b) still gives 0.06-0.63 Hz; that is why (b) is
not optional.

**(b) The scale. This one needs the measurement above before it can be called correct.**

Even with the operand fixed, the player's mapping is still wrong for FF4, because
`vibratoRateHzForCode(20) = 6.25 / 20 = 0.31 Hz` and `vibratoRateHzForCode(100) = 0.0625 Hz`: the range
10..100 maps onto 0.06..0.63 Hz, i.e. a one-and-a-half to sixteen second cycle. So the conversion must not
reuse `kAkaoVibratoRate1Hz` for an FF4 rate. The minimal honest change is a second anchor next to the first,
in `core/include/akseq/play/player.h` immediately after line 141:

```cpp
// NOT APPLIED. FF4's rate operand is not FF7's: the value is the divisor of the reciprocal at ARAM $10C7
// (docs/24 section 11.1.1), it runs 10..100 in the corpus, and the player's FF7 anchor above turns that
// into 0.06..0.63 Hz. This anchor is the ONE number that must come from the emulator measurement described
// in docs/24 section 11.5: a breakpoint on the update counter at ARAM $11D0, or the pitch-register period
// on a long FF4 note. Until it is measured this constant must not be presented as derived.
inline constexpr double kFf4VibratoRate1Hz = /* measured */ 0.0;
```

and `vibratoRateHzForCode` gaining an FF4-aware sibling rather than changing FF7's own mapping, because the
FF7 set depends on the existing one (`tests/vibrato_rate.cpp` pins it).

**What this does not fix.** `0xB4`'s third operand (shape) is still written as 0 for every song. Section 10
recorded that 976 of the FF7 set's 1077 vibrato events select shape 6 and that the shapes are the driver's own
ramp tables; FF4 has no shape operand at all, so 0 (the player's `lfoWave` fallback, a sine) is the right
default and is left alone deliberately.


---

## 12. HARDWARE VERIFICATION (Mesen 2 MCP) - the measurements that settle sections 10 and 11

A third teammate ran the SNES itself through the mesen-mcp fork, headless (`--testRunner`, `MainWindowHandle`
0 in all five sessions, trusted path, no MOTW), and wrote **scratch/mesen_verify_report.md**. It corrects this
document in one place and confirms it in another.

**SECTION 11.1.1 IS REFUTED, AND THE OPERAND MAPPING STANDS.** The hardware printed the driver's own
increment `$0560/$0561` as exactly `floor(x*256/(r>>1))` (Theme of Love tracks 0-5: 102, 548, 426, 512, 819,
640) with LFO countdown reloads of 25, 14, 12, 15, 10, 12 = `operand2 >> 1` exactly. Operand 2 is the RATE and
operand 3 is the DEPTH - the opposite of section 11.1.1's divisor/dividend reading, and the same conclusion
the independent verifier (scratch/verify_mod_echo.md) reached from the bytes alone. The converter's existing
mapping (`0xB4` rate <- operand 2, `0xB5` depth <- operand 3) is the driver-supported one; the swap proposed in
section 11.6 would put a depth byte in the rate field and still be 14x too slow.

**THE VIBRATO LAW, MEASURED:** `f = 107.0 +- 0.5 / (operand2 >> 1) Hz`, equivalently `f = 214 +- 1 / r`, from
five distinct rate operands across three songs (period 14.0 emulated frames = 4.293 Hz for the corpus's common
r = 50, identical in Red Wings, Theme of Love and Fight 1). Depth measures <= 0.51-0.53 x operand3 cents
peak-to-peak; the player's model gives 1.017 x, about twice as deep. So the fix is NOT the operand mapping: it
is the player's rate constant (`player.h` has 6.25 where the measurement wants 214) and a ~0.5 depth scale.

**ECHO, CONFIRMED AND EXTENDED** (docs/31): the live EON masks match its predicted per-track sets exactly
(Red Wings 9F, Fight 1 4F, Theme of Love 3F), dp `$7E` equals EON in every sampled frame, and the live Theme of
Love mask resolves its section 7 stale-image unknown. Two of its claims are refuted: 99 Crickets reproduces
the `$82` path live (EON = dp `$7E` = dp `$82` = 0xC0 with one track and zero `0xEA`/`0xEB`), so "that path is
never taken" is wrong and "track t owns voice t" is not universal.

**THE GAIN DECAY LAW, MEASURED** (this is section 11.5's missing number): GAIN rate 3 -> **71.6 s** to -60 dB,
rate 13 -> 7.07 s, rate 17 -> **2.44 s**, rate 31 -> ~0.10 s, rate 0 -> holds. The old model in
`akao_snes_v1.cpp` ("63.97/(rate+1) ms") is wrong by ~4400x at rate 3. See docs/17 section 17.9.57 for what
that changed in the converter.

---

## 13. THE FF4 MODULATOR CHART

The deliberate twin of the FF7 census in **docs/10 section 10.4**, in that section's columns (opcode, events,
operands) plus the columns this round proved load-bearing: which operand is which with its hardware proof, the
MEASURED law, the POLARITY, the scope, the cadence, the enable/disable semantics, and what the conversion
loses. Nothing here is a model where a measurement exists.

**Read section 12 first.** It records the correction that matters: section 11.1.1 and its fix in 11.6 had the
two operands the wrong way round. The hardware printed the driver's own increment as
`floor(operand3 * 256 / (operand2 >> 1))` and the LFO countdown reload as `operand2 >> 1` exactly, which is
**operand 2 = RATE, operand 3 = DEPTH** - the assignment the *converter already uses*
(`akao_snes_v1.cpp:820`). This section is written to be consistent with section 12 and with
`scratch/verify_mod_echo.md`, not with 11.1.1.

**Evidence base, all already on disk.** The hardware report and its raw TSVs
(`scratch/mesen_verify_report.md`, `mesen_verify_{prelude,themeoflove,fight1,crickets}.tsv`), the independent
byte audit (`scratch/verify_mod_echo.md`), the ROM and the 67 snapshots, and the player/converter code. New
probes for this section: `scratch/mod_polarity*.py`, `mod_wave.py`, `mod_shapes.py`, `mod_census3.py`,
`mod_counters.py`, `mod_dispatch.py`, `mod_off_semantics.py`, `mod_delay_countdown.py`. **No emulator session
was started for this section**; every number below is reproducible from those files.

**Counting rule for the EVENTS column** (stated because two different walks give two different numbers): each
track is walked from its header pointer at ARAM `$2000` and stops at its first `F1` End or its first backward
`F4`/`F0`/`F5` jump, so a looping song is counted once through its first pass. A walk that follows `F4`
unconditionally was tried first and rejected: on `44 Epilogue` it ran past the end of the sequence into the
BRR sample region and counted 33 "tremolo" events at `$30AC/$35F5/$434C` that are byte-identical in all eight
tracks, i.e. sample data, not commands.

### 13.1 The chart

```
$ python scratch\mod_census3.py
snapshots: 67   counting rule: each track walked to its first End or backward jump

command                    events   songs   example songs
D6 PitchSlideOn            15       8       20 Fabul.spc, 25 Mystic Mysidia.sp, 34 Land of Dwarves.s ...
D7 TremoloOn               1        1       17 Cry in Sorrow (pa
D8 VibratoOn               217      50      01 The Prelude.spc, 02 Red Wings.spc, 03 Kingdom Baron.spc ...
D9 PanLfoOnWithDelay       2        1       17 Cry in Sorrow (pa
E6 PitchSlideOff           11       6       20 Fabul.spc, 25 Mystic Mysidia.sp, 34 Land of Dwarves.s ...
E7 TremoloOff              0        0
E8 VibratoOff              0        0
E9 PanLfoOff               0        0

  D8 VibratoOn           operand1 delay  n=217  range  1..150 distinct 28  top: 70 x46, 90 x42, 100 x41, 96 x20, 72 x11
  D8 VibratoOn           operand2 RATE   n=217  range 15..80  distinct 9   top: 50 x192, 30 x11, 20 x5, 25 x3, 24 x2
  D8 VibratoOn           operand3 DEPTH  n=217  range 10..100 distinct 13  top: 20 x136, 25 x27, 50 x25, 30 x9, 10 x5
```

| FF4 | operands | which is which | events | songs | FF7 emitted today |
|---|---|---|---|---|---|
| `D6` PitchSlideOn | 3 | delay, length, semitones | 15 | 8 | `0xA4` PitchSlide **per note while armed** (`:801-809`, section 13.11) |
| `D7` TremoloOn | 3 | **delay, RATE, DEPTH** | 1 | 1 | `0xB8` + `0xB9` (`:811-817`) |
| `D8` VibratoOn | 3 | **delay, RATE, DEPTH** | **217** | **50** | `0xB4` + `0xB5` (`:819-823`) |
| `D9` PanLfoOnWithDelay | 3 | **delay, RATE, DEPTH** | 2 | 1 | `0xBC` + `0xBD` (`:825-829`) |
| `E6` PitchSlideOff | 0 | - | 11 | 6 | ends the arm: the notes after it get no `0xA4` (`$0E8A`, section 13.11) |
| `E7` / `E8` / `E9` | 0 | the three Offs | **0 / 0 / 0 in a first pass** | 0 | `0xBA` / `0xB6` / `0xBE` |

For scale, the FF7 twin (docs/10 section 10.4) is `0xB4` 1077, `0xB5` 1075, `0xB6` 7, `0xB8` 9, `0xB9` 7,
`0xBA` 1, `0xBC` 14, `0xBD` 9. **The shapes of the two hierarchies are the same** - one arm opcode carrying
(delay, rate, shape) plus a separate depth opcode - and the FF4 corpus exercises vibrato heavily, tremolo
almost never (one event, in `17 Cry in Sorrow (part 2)`), and the pan LFO twice in the same song.

**Which operand is which, and the proof.** The hardware printed the driver's own per-voice increment after a
real `D8`, so this is not an interpretation of the divide:

| register | role | proof |
|---|---|---|
| `$03E1` = operand1 + 1 | the per-note onset delay | `$0EC1 INC A / MOV !$03E1+X,A` |
| `$0401` = operand2 >> 1 | **the LFO step period countdown reload** (= RATE) | `$0EC7 LSR A / MOV !$0401+X,A`; reloaded into `$0420` at `$0BDF` and `$1309`; measured reloads 25, 14, 12, 15, 10, 12 = `operand2 >> 1` exactly |
| `$0560/$0561` = `$10C7(dividend / operand3)` | the phase increment step (= DEPTH scale) | measured 102, 548, 426, 512, 819, 640 = `floor(operand3*256/(operand2>>1))` |

### 13.2 The measured law

From `scratch/mesen_verify_report.md` section 1 (period from autocorrelation of the pitch on a per-frame grid
and, independently, from the interval between resets of the driver's own accumulator; depth as the
peak-to-peak pitch excursion in cents):

| song | voice | `r` | `x` | measured period | rate | depth p-p | K = rate x (r>>1) |
|---|---|---|---|---|---|---|---|
| 02 Red Wings | v0 | 50 | 20 | 14.0 fr | **4.293 Hz** | 10.59 cents | 107.3 |
| 02 Red Wings | v2 | 50 | 20 | 14.0 fr | 4.293 Hz | 10.12 cents | 107.3 |
| 02 Red Wings | v3 | 50 | 20 | 14.0 fr | 4.293 Hz | 10.37 cents | 107.3 |
| 02 Red Wings | v4 | 50 | 20 | 14.0 fr | 4.293 Hz | 10.07 cents | 107.3 |
| 04 Theme of Love | v0 | 50 | 10 | 14.0 fr | 4.293 Hz | 4.24 cents | 107.3 |
| 04 Theme of Love | v2 | 25 | 20 | 7.0 fr | 8.586 Hz | 10.48 cents | 103.0 |
| 04 Theme of Love | v3 | 30 | 30 | 8.5 fr | ~7.07 Hz | ~16 cents | ~106 |
| 04 Theme of Love | v4 | 20 | 32 | 6.0 fr | 10.016 Hz | 17.18 cents | 100.2 |
| 04 Theme of Love | v5 | 25 | 30 | ~7 fr | ~8.6 Hz | ~24 cents | ~103 |
| 08 Fight 1 | v0 | 50 | 20 | 14.0 fr | 4.293 Hz | 7.60 cents | 107.3 |
| 08 Fight 1 | v1 | 50 | 20 | 14.0 fr | 4.293 Hz | 7.61 cents | 107.3 |
| 08 Fight 1 | v2 | 50 | 25 | 14.0 fr | 4.293 Hz | 13.80 cents | 107.3 |
| 08 Fight 1 | v3 | 50 | 25 | 14.0 fr | 4.293 Hz | 13.41 cents | 107.3 |
| **15 Rydia** | **v0** | **50** | **20** | (not used - see below) | (not used) | **10.39 cents** | - |

**15 Rydia is an independent confirmation of the DEPTH, on a song none of the earlier sessions used** (a live
run the Lead did separately; `scratch/mesen_rydia.tsv`, 6000 rows, frames 203-5525, with
`mesen_rydia_analysis.py`, `mesen_rydia_vibrato.py`, `mesen_rydia_polarity.py`). Its voice 0 carries
`scale = 25` and `inc = 204`, i.e. `r = 50, x = 20` (`$0401 = r>>1 = 25`, `inc = 20*256/25 = 204`), and its
cleanest steady segment measures **10.39 cents peak-to-peak** - inside the law's `0.51-0.53 x 20 = 10.2-10.6`.
Measured here as `python scratch\mod_acc_polarity.py`, which reports the same voice's `acc` distinct count 9,
range 0..5100, and the 315-sample segment 2159..2172. **Its RATE is deliberately not entered in the table**:
the Lead's own period estimate from threshold crossings on the quantised register gave 1.7 Hz against the
law's 4.28 Hz and is described as unreliable, so the rate law stays sourced from
`scratch/mesen_verify_report.md` and nothing is taken from the Rydia run for it.

> **`f = 107.0 +- 0.5 / (operand2 >> 1)` Hz**, equivalently `f = 214 +- 1 / operand2`.

Two caveats that belong with the citation rather than in a footnote. The report states the law with
`K = 107.0 +- 0.5`, but **its own K column spans 100.2 to 107.3** (r=20 gives 100.2, r=25 gives 103.0), which
is the "0-6% residual" it also mentions; so the law is a fit, not an identity, and the `(r>>1)` form and the
`214/r` form differ for odd `r` (r=25: 107/12 = 8.92 Hz against 214/25 = 8.56 Hz, and the measurement is
8.586 Hz, i.e. the `214/r` reading). Depth is `<= 0.51-0.53 x operand3` cents peak-to-peak **at pad pitch**:
x=10 -> 4.24 (0.42x), x=20 -> 10.1-10.6 (0.51-0.53x), x=25 -> 13.4-13.8, x=30 -> ~16-17, x=32 -> 17.2. At
Fight 1's high trumpet pitch the same x=20 measured only **7.60 cents**, so the hardware depth is an absolute
pitch-register offset, not a fixed interval, and no fixed-cents model can be exact at every pitch.

**The law falls out of the cadence**, which is the useful way to remember it (section 13.5):

```
$ python scratch\mod_delay_countdown.py
  measured step period for r=50: 14.0 frames = 0.2329 s; reload=25
  => one call every 0.0047 s = 214.6 Hz  (the driver tick)
  => f = (1/tick) / 2 / (r>>1) = 107.3 / (r>>1) Hz   [report: 107.0 +- 0.5]
```

**CORRECTED.** That derivation assumed one $0420 expiry per pitch cycle and a 214.6 Hz call rate. The
frame-by-frame measurement in 13.10 shows what actually happens: **one `$0420` expiry takes 7.1 frames and the
pitch period is TWO of them**, because the accumulator holds the step's value for one expiry and returns to 0
for the next. So `$0420` runs at ~211.6 counts/s (not 214.6), one expiry is `25/211.6 = 0.118 s`, and the
measured pitch period is `2 x 7.1 = 14.2 frames = 4.27 Hz` - the law, explained rather than fitted. The
arithmetic in the block above is still right; only the attribution of the factor of 2 changes (it is the
two-expiry cycle, not a gated call rate).

### 13.3 POLARITY - measured: UNIPOLAR, UPWARD

The user believes FF4's vibrato is unipolar and wants it translated to FF7's bipolar vibrato. **That belief is
correct, and it is settled here from the saved pitch samples rather than from memory.**

**The reference does not have to be guessed.** The driver's own LFO accumulator (ARAM `$05A0/$05A1`) resets to
zero once per step cycle, and at that instant the modulation offset is zero, so the pitch register *at
`acc == 0`* **is** the note's unmodulated value. That gives a reference straight out of the hardware state.

```
$ python scratch\mod_polarity_verdict.py
SUMMARY over every note segment in 4 saved TSVs
  note segments considered (>=8 samples)      : 313
  ... flat (span < 3 register units, no vib)  : 287
  ... with movement                           : 26
  ... acc==0 reference present                : 26
  ... segment MINIMUM equals that reference   : 26
  ... ANY sample strictly BELOW the reference : 0   <== the polarity test

  song                       v    min      max      ref(mode) n_ref    below_ref samples
  08 Fight 1                 v0   4318     4337     4318      5        0         107
  08 Fight 1                 v2   4112     4145     4112      9        0         173
  01 The Prelude             v0   4075     4100     4075      8        0         376
  01 The Prelude             v3   1831     1842     1831      8        0         376
  01 The Prelude             v4   1371     1379     1371      7        0         376
  04 Theme of Love           v0   2037     2042     2037      5        0         293
  04 Theme of Love           v4   4613     4659     4613      8        0         292
  ... (all 26 moving segments listed in scratch/mod_polarity_verdict.out.txt)
```

**26 note segments with movement, in three songs (Red Wings, Theme of Love, Fight 1). In 26 of 26 the segment's
minimum equals the pitch at the driver's own reset state, and in 26 of 26 ZERO samples lie below it.** The
modulation is therefore a **non-negative offset from the note's pitch**: the register swings from the note's
value up to +D and back, and never to the other side.

**The authoritative form of the same test is the driver's ACCUMULATOR, not the pitch waveform**, and it is
stronger because it needs no log-scaling argument at all. `$05A0/$05A1` is the quantity the pitch offset is
derived from; a unipolar modulator can only ramp it upward from 0, while a bipolar one would have to hold
two's-complement negative values (raw > 32767). Across **five songs and fourteen modulated voices** no
accumulator value is ever signed-negative, and every value is an exact multiple of that voice's increment
(the criterion is that the accumulator actually VARIES: Red Wings 4 + Theme of Love 5 + Fight 1 4 + Rydia 1,
with Crickets 0 - the two voices that hold a scale but a single frozen accumulator value are not modulates
and are excluded, which is why this is 14 and not 16):

```
$ python scratch\mod_acc_polarity.py
08 Fight 1     v0  scale=[25] inc=[204] acc distinct=7  [0, 204, 1224, 1836, 2448, 3060, ...]  signed<0? False
                   acc range: min=0 max=3672  (signed-negative values: 0)
08 Fight 1     v2  scale=[25] inc=[256] acc distinct=9  [0, 256, 1536, 2304, 3072, 3840, ...]  signed<0? False
                   acc range: min=0 max=6400  (signed-negative values: 0)
01 The Prelude v0  scale=[25] inc=[204] acc distinct=8  [0, 1224, 1836, 2448, 3060, 3672, ...]  signed<0? False
                   acc range: min=0 max=5100  (signed-negative values: 0)
04 Theme of Love v3 scale=[15] inc=[512] acc distinct=9 [0, 512, 1536, 2560, 3584, 4608, ...]  signed<0? False
                   acc range: min=0 max=7680  (signed-negative values: 0)
15 Rydia       v0  scale=[25] inc=[204] acc distinct=9  [0, 204, 1224, 1836, 2448, 3060, ...]  signed<0? False
                   acc range: min=0 max=5100  (signed-negative values: 0)
  (all 14 modulated voices in all 5 files: 0 signed-negative accumulator values; every value a multiple of inc)
```

**The independent verifier strengthened this beyond the two tests above, and that is now the strongest form
of the claim** (`scratch/verify_mod_echo.md`): taking the reference as the note's own pitch immediately before
the accumulator's first non-zero sample gives **47 of 47 segments with zero samples below it**, and a
segmentation-free pass over **26,556 `acc != 0` samples found only 79 below (0.30%), every one of them on
Theme of Love v5** - the melody voice this section already excludes as a multi-note segment rather than a
vibrato. A bipolar vibrato would put about half of the samples below. Three independent tests, three
methods, the same answer.

That same run also corroborates section 13.6 from the other direction: the voices whose scale byte is 0
(`$0401 == 0`, i.e. modulation off) hold a **constant, non-zero** accumulator and never step it - which is
exactly "an Off stops the stepping without resetting the phase".

```
$ python -c "...every voice with scale($0401)==0, over all five files..."
  mesen_verify_crickets.tsv  v0 scale=0 acc distinct=1 value=102     v1 548   v2 426   v3 512   v4 819   v5 640
  mesen_verify_crickets.tsv  v6 scale=0 acc distinct=1 value=5100    v7 65535
  mesen_verify_prelude.tsv   v5 scale=0 acc distinct=1 value=8950    v6/v7 65535
  mesen_rydia.tsv            v1/v2/v5/v6 scale=0 acc distinct=1 value=204   v4 153   v7 65535
  (every such voice: distinct == 1, i.e. the accumulator is frozen for the whole capture)
```

**The one qualification the accumulator test needs, stated because it is visible in the data.** The check
above covers the voices that actually modulate (scale != 0 and a varying accumulator). The only
signed-negative accumulator value anywhere in the five files is **65535** (`$FFFF`, i.e. -1), and it sits on
voices whose scale byte is 0 and whose accumulator never changes - an idle sentinel, not a modulation state.
So the claim is exact as written: **among the voices that modulate, zero of 15 ever hold a signed-negative
accumulator**, and the 65535 values belong to voices that are not modulating at all.

**A method warning, because it cost the Lead a false start.** Polarity must NOT be derived by comparing the
pitch samples against their own mean. The register is log-scaled and spans several notes, so that comparison
leaves a small spurious residual swing (the Lead measured +6.9 / -3.5 cents in the cleanest Rydia segment)
that looks like a bipolar wobble and is not one. The accumulator column is the authoritative signal; the
pitch waveform is what confirms the **depth**. In this section the `mean_c` / `mean/D` columns of
`mod_polarity_numbers.py` are therefore used ONLY for the size of the DC bias in 13.3's conversion
arithmetic, never as the polarity test.

The frame-by-frame trace shows the same thing directly, including the reset:

```
$ python scratch\mod_wave.py scratch\mesen_verify_fight1.tsv 0 1540 62
frame   pitch   delta   acc    count step   scale
1559    4323    +5      1224   20    2      25      <- offset rises
1565    4323    +0      0      23    2      25
1566    4318    -5      0      23    2      25      <- back to the note's pitch, never below
...
1615    4318    +0      3672   25    6      25
1616    4337    +19     3672   22    6      25      <- peak of the ramp
```

**The sampler artifact is disclosed rather than smoothed.** `mod_polarity_verdict.py` reports the reference as
the MODE of the `acc == 0` pitches, because the sampler keeps the last sample of each frame and a frame that
straddles a reset can show `acc == 0` with the previous step's pitch still latched:

```
DIAGNOSTIC - the acc==0 pitch values in 08 Fight 1 voice 0's first segment
  counts: {4318: 33, 4323: 1, 4327: 2, 4330: 2, 4333: 1}
```

33 of 39 samples at `acc == 0` give 4318 - the note's pitch - and the six stragglers are the *previous* step's
level latched for one frame. The mode is therefore the true reference, and it equals the segment minimum in
every one of the 26 segments.

**What the one-sided swing costs, in numbers.** With the reference as the minimum:

```
$ python scratch\mod_polarity_numbers.py
song                     v    base    peak    D cents  mean c    mean/D
01 The Prelude           v0   4075    4100    10.59    4.81      0.454     <- steady state: half way up
01 The Prelude           v3   1831    1842    10.37    4.68      0.451
01 The Prelude           v4   1371    1379    10.07    4.55      0.452
04 Theme of Love         v3   1221    1232    15.53    6.30      0.406
08 Fight 1               v0   4318    4337    7.60     1.46      0.192     <- note still ramping
08 Fight 1               v3   3079    3104    14.00    3.57      0.255
medians over the 26 moving segments:
  D (unipolar span, cents p-p)   median 10.37   range 3.37..398.67
  mean offset above the note     median 3.17 cents
  mean/D                         median 0.230
```

The `398.67` is **not** a vibrato span and is called out rather than averaged in silently: it is Theme of
Love voice 5, a 667-sample segment whose pitch walks 363 -> 457 through 13 distinct levels in steps smaller
than the segment splitter's 50-unit threshold. That is a melody line, not one note's modulation, so it
inflates the D range and depresses the median `mean/D`. The `mean/D` figures that describe the modulator are
the steady-state ones (0.45-0.51); the Rydia run adds `2159..2172 = 10.39 cents` with the same one-sided
character.

* A **fully developed** vibrato sits at `mean/D` = **0.45-0.51**, i.e. its average pitch is half the span
  ABOVE the note, which is what a symmetric 50 % duty between two unipolar levels looks like.
* **Shorter notes have not finished ramping** (section 13.4), so their whole-note mean is lower: Fight 1's
  107-sample segments give 0.18-0.26. That is a real property of the modulator, not noise.
* The median mean offset across the corpus's measured segments is **+3.17 cents**.

**So the answer to the conversion question is: BOTH corrections are needed, and they fix different things.**
FF7's vibrato swings symmetrically about the note's own pitch; FF4's swings entirely above it. Therefore:

1. **the ~0.5 depth scale match the PEAK-TO-PEAK.** FF4's measured p-p is `~0.52 x operand3`; the player's
   model (`player.cpp:1395-1398`) produces `1.017 x` depth in cents p-p, so the depth operand wants scaling by
   about 0.5. Polarity alone does not do this - a unipolar `0..+D` and a bipolar `-D/2..+D/2` happen to have
   the same p-p, so the 0.5 scale and the polarity are two separate corrections that coincide in size here.
2. **a static offset of about `+D/2` match the MEAN.** Without it the converted vibrato is centred on the
   note's pitch while the original is centred `D/2` **above** it, so the conversion is on the order of
   1.5-3 cents flatter on average (median `+3.17` cents of measured mean offset). This is the half the user's
   question is really about, and the direction is **positive**, not `+-`.
3. **Tremolo and pan-LFO polarity are NOT settled by these samples**, and must not be inferred from the
   vibrato. The four captured songs contain no `D7` and no `D9` at all (section 13.1: the only song in the
   corpus with them is `17 Cry in Sorrow (part 2).spc`), and the sampler records `$0401` (the vibrato scale)
   but neither `$03C1` (tremolo) nor `$0381` (pan). **What would settle them:** one more single-file session
   on `17 Cry in Sorrow (part 2).spc` with `mod_delay_countdown.py`'s watched registers extended to
   `$03C1`/`$0381` plus the volume registers, **which this round did not start**. The code does predict a
   difference and it is worth recording: `D7`'s handler negates the quotient before storing it
   (`$0EA9 EOR $32,#$FF / $0EAC EOR $33,#$FF / $0EAF INCW $32`), while `D8` stores it positive, so the
   tremolo ramp runs the opposite way from the vibrato ramp - a one-sided **downward** offset would be the
   mirror of the measured vibrato. That is a prediction from the bytes, not a measurement.

### 13.4 The waveform, and why the converter's shape 0 is the wrong shape

FF4 does **not** use a sine, and the converter's `shape 0` is not a sine either - the two are different
things, and the difference is another polarity mismatch.

```
$ python scratch\mod_shapes.py
shape -> table, count, loopStart (the player's own index table):
  shape 0 -> LFO_FORM_00  count=10 loopStart=5 loopLength=2
  shape 2 -> LFO_FORM_02  count=10 loopStart=5 loopLength=2

shape 0, first 12 steps the player produces:
    -8191 +16383 -16383 +24575 -24575 +32767 -32767 +32767 -32767 +32767 -32767 +32767
   steady-state levels: [-32767, 32767]
   min=-32767 max=+32767  -> BIPOLAR

shape 2, first 12 steps the player produces:
    +8191     +0 +16383     +0 +24575     +0 +32767     +0 +32767     +0 +32767     +0
   steady-state levels: [0, 32767]
   min=+0 max=+32767  -> UNIPOLAR
```

That was produced by reading the driver's own tables out of `core/include/akseq/play/lfo_forms.h` and applying
the player's own indexing rule (`LfoForm::value()`), so it is what will actually be played for those indices.

* **Shape 0 = `LFO_FORM_00`**: an alternating staircase that GROWS to a **full-scale BIPOLAR square**
  (`{-32767, +32767}`). `mesen_verify_report.md` calls it "the sine the converter's shape 0 asks the player
  for"; that is imprecise - the sine at `player.cpp:1374-1376` is a fallback used only when `lfoForm()`
  returns `nullptr`, and index 0 is carried (`lfo_forms.h:219`).
* **Shape 2 = `LFO_FORM_02`**: a **positive-only** staircase - `+8191, 0, +16383, 0, +24575, 0, +32767, 0`
  then a square between `0` and `+32767`. That is FF4's measured behaviour almost exactly: a rising staircase
  whose peaks grow while returning to the note's pitch between them, then an alternation between the note's
  pitch and the peak. Its 24-step mean is `+14335` of full scale (0.44) against shape 0's `+1024` (0.03),
  which is where FF4's measured `mean/D` of 0.45 sits.

So of the corrections in 13.3, **switching the emitted shape from 0 to 2 is the single change that supplies the
polarity, the `+D/2` mean AND the ~0.5 peak-to-peak factor** — leaving only the rate handling. This is a
concrete, evidence-backed recommendation and it is new to this round; it is not applied. The depth scale is
explained under 13.8: it must NOT be applied on top of the shape change.

**The measured shape, cycle by cycle** (`scratch/mod_wave_redwings_steps.out.txt`, Red Wings v0, base 4075):

```
f=1355  pitch=4075 step=2 acc=1224     f=1356  pitch=4080  (+5)
f=1369  pitch=4075 step=3 acc=1836     f=1370  pitch=4084  (+9)
f=1383  pitch=4075 step=4 acc=2448     f=1384  pitch=4086  (+11)
f=1397  pitch=4075 step=5 acc=3060     f=1398  pitch=4089  (+14)
f=1410  pitch=4075 step=6 acc=3672     f=1412  pitch=4093  (+18)
f=1424  pitch=4075 step=7 acc=4284     f=1426  pitch=4096  (+22)
f=1439  pitch=4075 step=8 acc=5100     f=1440  pitch=4100  (+25)
f=1447  pitch=4075 step=8 acc=0        ...            (and then 4075 <-> 4100 for the rest of the note)
```

The peak grows for seven cycles (~1.6 s) and the step index then **stays at 8**, so the steady state is a
square-ish alternation between the note's pitch and `+25` units (+10.59 cents) at a 14-frame step. That is the
**vibrato fade-in**, and it is why short notes barely modulate: Fight 1's notes are ~22 frames (0.37 s) apart
and several of them never leave the flat state at all.

### 13.5 Scope and cadence

| | vibrato (`D8`) | tremolo (`D7`) | pan LFO (`D9`) |
|---|---|---|---|
| **state** | per-VOICE: `$03E0/$03E1` delay, `$0401` rate, `$0560/$0561` increment, `$0480` step index, `$05A0/$05A1` accumulator | same layout at `$03A0/$03A1`, `$03C1`, `$0500`, and its own step/accumulator | same layout at `$0360/$0361`, `$0381`, `$04A0` |
| **commanded by** | the track's `D8`; voice = track (confirmed on hardware for songs, with the `99 Crickets` exception section 12 records) | the track's `D7` | the track's `D9` |
| **persists across notes?** | **yes** - `$0401` held 25 for all 42 of Fight 1 v0's note segments; nothing re-reads the command | yes (same shape) | yes |
| **re-armed per note?** | **yes** - at note-on the step index `$0480` is set to 1 (`$0BE4`), the step countdown `$0420` is reloaded from `$0401` (`$0BDF`), the delay working copy `$0400` is loaded from `$03E1` (`$0BCD`), and the accumulator is seeded from the increment (`$0BD3`/`$0BD9`) | `$161E`/`$16AD` clear the scale byte on a voice (re)allocation | same |
| **per-song?** | only in the sense that a song writes it once at the top; nothing in the driver is per-song about it | same | same |

The **cadence**, which is the same for all three modulators:

```
$ python scratch\mod_counters.py
== $0400 delay working copy lo ($0400+X)     $0BCD W   $11C7 R   $11CD W   $12B3 R
== $0401 scale / step reload ($0401+X)       $0BB0 R   $0BDC R   $0EC8 W   $12AE R   $12E1 R   $1303 R
== $0420 LFO step countdown ($0420+X)        $0BDF W   $12C2 R   $1309 W
== $0480 LFO step index ($0480+X)            $0BE4 W   $12D5 R   $12DD W

the 2-tick gate at $11D0 and its reload:
  $11D0: 9B 49        DEC dp+X
  $11D2: D0 42        BNE rel
  $11D4: E8 02        MOV A,#imm
  $11D6: D4 49        MOV dp+X,A
```

1. The delay decrements (`$11B5`-`$11CD`, including `$0400` at `$11C7`/`$11CD`) are reached only by FALLING
   THROUGH from the routine entered at `$1122` (called from `$09AF`); `$11D0` is a SEPARATE call target, from
   `$0972` and `$09C3` (`scratch/mod_entries.py` - those are the only two calls into `$1100`-`$1370`). The two
   therefore run at different rates.
2. `DEC $49+X` / `BNE $1216` gates only the **envelope stepper** (`$11D8`-`$1213`): the branch lands at
   `$1216`, which is the TREMOLO block, so the modulator blocks at `$1216`-`$1360` are reached from BOTH
   paths and run on every invocation, gated or not. An earlier version of this section said the gate halved
   the modulator rate; it does not.
3. Inside the block, `$0420` is decremented and the LFO **steps only when it reaches 0** (`$12C2`-`$1309`),
   reloading from `$0401` = `operand2 >> 1`.
4. **The audible pitch period is TWO `$0420` expiries, not one** - measured frame by frame in 13.10: the
   accumulator holds the step's value for one expiry and 0 for the next, so the pitch returns to the note
   every second expiry. With `$0420` measured at ~211.6 counts/s and a reload of 25, one expiry is 7.1 frames
   and the pitch period is 14.2 frames = 4.27 Hz, which is the measured law. The "2" in
   `f = tick/2/(operand2>>1)` is this doubling, NOT the gate.
5. **The delay** (`operand1 + 1`, `$03E1` -> `$0400`) is decremented at its own rate, and the LFO gate at
   `$12B3` skips stepping while it is non-zero. Measured in 13.10: **exactly 1.000 count per emulated frame =
   60.0988 counts/s**. The earlier "0.33 s vs 0.75 s" puzzle is therefore resolved - neither figure was
   right, because the counter is driven by the per-frame path and not by the modulator tick.

   > **CORRECTED 2026-10-16 - the rate is per SEQUENCE TICK, and Theme of Love's tick rate happens to equal
   > the frame rate.** The "1.000 count per emulated frame" reading above is real but was measured on ONE
   > song, and Theme of Love runs at 76.0 BPM, i.e. `0.8 x 76.0 = 60.8` ticks/s against 60.1 frames/s - 1%
   > apart, so that capture could not separate the two hypotheses. A second session on a song an octave of
   > tempo away separates them: in `07 The Final Battle` (175.8 BPM = **140.6** ticks/s) `$0400` falls at
   > **2.29-2.33 counts/frame = 138-140 counts/s**, the tick rate and not the frame rate. **The unit is the
   > sequence tick: the delay is `operand1 + 1` TICKS**, which is what section 13.12 records in full and what
   > docs/32's `delay_s` row already said. The converter's frames form (commit 1b64cb0) made the delay 2.3x
   > too long at 175.8 BPM; it is fixed.

### 13.6 Enable and disable

The three Offs are each a single store of **A = 0** into one scale byte:

```
$ python scratch\mod_off_semantics.py
=== the three Off handlers, with the byte that is written
  E7 -> $03C1 tremolo scale
     $0EBC: D5 C1 03     MOV !abs+X,A
     $0EBF: 6F           RET
  E8 -> $0401 vibrato scale
     $0EE5: D5 01 04     MOV !abs+X,A
  E9 -> $0381 pan scale
     $0F0F: D5 81 03     MOV !abs+X,A
```

**That A is 0 at an Off is not an assumption:** the Offs read no operands (the length table at `$1849` has 0
for indices 21/22/23), and the dispatcher pushes the handler address, then loads A from `$1849+Y` and
`F0 0A BEQ $0C8F` - so on the zero-operand path A still holds the **0 it just read from the length table** when
`RET` transfers to the handler (`scratch/mod_dispatch.py`).

| | effect |
|---|---|
| `D8` (On) | writes `$03E1` = operand1+1, `$0401` = operand2>>1, `$0560/$0561` = the increment. It does **not** touch the accumulator or the step index. |
| `E8` (Off) | writes `$0401` = 0. The step countdown then reloads to 0 and the arm test (`$0BB0`, `$12AE`) sees zero, so stepping stops. |
| does an Off reset the DEPTH? | **No.** It does not touch the increment `$0560/$0561`, so the depth survives and a later On re-enables the same depth. |
| does an Off reset the PHASE? | **No.** The accumulator `$05A0/$05A1`, the step index `$0480` and the delay `$03E1` are untouched, so an On resumes wherever the phase was; only a note-on resets the phase (section 13.5). |

**The corpus barely uses the Offs at all**: no `E7`, `E8` or `E9` occurs in any track's first pass across all
67 snapshots (section 13.1), and the FF7 set is the same shape of rarity (`0xB6` 7 events, `0xBA` 1). A wider
walk that follows `F4` reports 16 `E8` in the two `44 Epilogue` parts, but that same walk is the one that
walked into BRR data, so **the Off counts beyond a first pass are not established**; the semantics above come
from the handler code and hold regardless.

### 13.7 What the conversion loses today

| lost | where | why it matters |
|---|---|---|
| the **pan-LFO delay** (`D9` operand 1) | `akao_snes_v1.cpp:826` emits `raw{args[1], 0}` so `args[0]` is unused, and `akao_snes_v1.cpp:829` records the drop: `tally(operandDropped_, 0xD9, "the pan-LFO delay has no FF7 equivalent")` | `0xBC` PanLfo carries only (rate, shape), so there is nowhere to put it. Measured FF4 `D9` delay is 0 in both corpus events, so the loss is currently harmless - but it is a real expressiveness gap, not a no-op by design. |
| the **shape operand**, always written as **0** | `akao_snes_v1.cpp:812` (`D7`), `:820` (`D8`), `:826` (`D9`) | FF4 has no shape operand at all, so the converter must choose one. It chose 0, which is **bipolar**; FF4's vibrato is **unipolar upward** (13.3) and shape **2** is the driver's positive-only staircase (13.4). |
| the vibrato **rate** | `player.h:141` (`kAkaoVibratoRate1Hz = 6.25`) applied at `player.cpp:1231` | FF4 needs ~214 in the same `k / code` form: for the corpus's common `r = 50` the player gives `6.25/50 = 0.125 Hz` against the measured **4.29 Hz**, 34x too slow. |
| the vibrato **depth** scale | `player.cpp:1395-1398` (`centsRange = 65.1`) | the player produces `1.017 x operand3` cents p-p where the hardware measures `~0.52 x operand3`, about 2x too deep. |
| the vibrato **polarity and mean** | as above | the player's LFO is centred on the note; FF4's sits `+D/2` above it (13.3). |
| the tremolo and pan-LFO **rate units** | `player.cpp:1251` and `:1267` take the operand as literal Hz, while `:1231` divides by 6.25 | three modulators, three conventions. FF4 `D9`'s rates 50/60 would render as 50/60 Hz of flutter rather than a sweep at the vibrato's own scale. |

### 13.8 What an FF4-to-FF7 conversion therefore needs, and what is still open

| # | change | status |
|---|---|---|
| 1 | keep the operand assignment (`0xB4` rate <- operand 2, `0xB5` depth <- operand 3) | **already correct**; section 11.6's proposed swap is refuted (section 12) |
| 2 | rate anchor: `k = 214` for the existing `k / code` form, i.e. `f = 214/operand2` (or `107/(operand2>>1)`) | measured; `player.h:141` still has 6.25 |
| 3 | **nothing to do for the depth** - do NOT also scale it | the ~0.5 factor is already supplied by change 4 below; see the correction box under this table |
| 4 | polarity, mean and scale: emit shape **2** instead of 0 | from the measured polarity and the driver's own form table; **new to this round**, not applied |
| 5 | the per-note delay: keep it — already emitted for `D7`/`D8`, and since 2026-10-16 for `D6` too, by splitting the covered note at it (§13.11); only the `D9` delay is still dropped | the delay's unit is now measured (13.10), so this is a design choice, not a gap |

> **CORRECTED (task-7 verification, `scratch/verify_mod_echo.md`).** An earlier version of this table told the
> implementer to apply BOTH the ~0.5 depth scale (item 3) and the shape change (item 4). **That is wrong and
> would halve the vibrato.** Shape 2's PEAK equals shape 0's peak, so switching 0 -> 2 alone halves the
> peak-to-peak: at depth 20 it goes from `20.34` cents p-p to **`10.17`** cents p-p with a mean of **`+4.45`**,
> against the hardware's `+4.6..+5.2` at `x = 20`. **The shape switch IS the missing 0.5 factor.** Applying the
> depth scale as well would give 5.09 cents p-p, half the hardware. The shape finding itself is confirmed by
> the verifier's own replay of `LfoForm::value()` (shape 0 bipolar, shape 2 unipolar, 24-step means `+1024` and
> `+14336`), so the fix is the shape 0 -> 2 change plus the rate handling, and **the depth scale is NOT
> additionally applied**.

**Still open, and each with the file that would settle it - none of these was guessed:**

1. **The tremolo's dip DEPTH** (13.10): the direction is measured (a dip, it cannot boost), but the observed
   `$0541` window sits near the top of its range (246-255) and part of the volume swing is the S-DSP's own
   volume sweep, so the attenuation law `$0541/256` is a code reading that this capture does not calibrate.
   A longer capture that catches `$0541` across its whole range, or a controlled write, would settle it.
2. **Whether 4.29 Hz at `r = 50` is the perceived rate or the step rate.** The autocorrelation's strongest lag
   is 14 frames; 13.10 now measures the mechanism (the pitch period is TWO `$0420` expiries), so the law is
   explained rather than fitted, but no spectral comparison against the player's table was made (it is listed
   as unverifiable in the report too).
3. **The exact `K`** (13.2): `107.0 +- 0.5` as stated, against a K column spanning 100.2-107.3. A fit over more
   rate operands, or the `214/r` form, would pin it.
4. **Theme of Love v5**, the only voice that puts samples below its reference (79 of 26,556). It is excluded
   as a multi-note melody segment rather than a vibrato, but a capture of that one voice in isolation would
   confirm the exclusion rather than assert it.

### 13.9 Addendum - the independent 15 Rydia run folded in above

The polarity column of this chart was first written from the four sessions in `scratch/mesen_verify_*.tsv`.
The Lead then ran a **fifth, independent session on `15 Rydia.spc`**, a song none of the earlier sessions
used, and it is folded in rather than left beside the section, because it is the cleanest demonstration of the
decisive fact. Sources: `scratch/mesen_rydia.tsv` (6000 rows, frames 203-5525) and
`scratch/mesen_rydia_{analysis,vibrato,polarity}.py`. Re-verified here with `scratch/mod_acc_polarity.py`,
which reads the TSV directly rather than the Lead's derived scripts.

| what it adds | value | where |
|---|---|---|
| accumulator is one-sided | 9 distinct `m0_acc` values, 0..5100, every one a multiple of the increment 204, **none signed-negative** | 13.3, and confirmed across all 5 files |
| depth, independent song | 10.39 cents p-p at `r = 50, x = 20`, inside the law's 10.2-10.6 | 13.2 |
| the rate is NOT taken from this run | the Lead's crossing-based period gave 1.7 Hz against the law's 4.28 Hz and is flagged unreliable | 13.2 |
| scale byte 0 still holds a live accumulator | voices with `scale = 0` hold 204 / 153 (Rydia), 102 / 426 / 512 / 548 / 640 / 819 / 5100 (Crickets) and never step it | corroborates 13.6 |
| the accumulator is not negative | 0 signed-negative values across the **14** modulating voices; the only `> 32767` value in any file is 65535 on scale = 0, non-modulating voices | 13.3 |
| track-to-voice scope | 2 samples loaded (SRCN `0x40`, `0x41`, plus resident slot `0x05`), EON `0x7F` throughout | corroborates 13.5's per-voice mapping for songs |

**What did NOT change.** The rate law stays sourced from `scratch/mesen_verify_report.md`; the polarity
verdict keeps the pitch-waveform test as its depth confirmation and now names the accumulator as the
authoritative signal; and the method warning in 13.3 is recorded because the mean-based route produced a
spurious `+6.9 / -3.5` cents swing in the very segment that the accumulator shows to be strictly one-sided.

### 13.10 The two closed measurements (task-8)

Two headless sessions closed the two items this chart had listed as open rather than guessed. Both used
`scratch/mod_sampler2.py` (the task-4 rig extended with every modulator's full per-voice block, the delay
counters and the driver's modulation OUTPUT registers), the trusted
`F:\InfinityTester\SNES Version\mesen-mcp\bin\win-x64\Release\Mesen.exe` after a `Zone.Identifier` re-check,
`--testRunner --timeout=N --doNotSaveSettings --novideo --noaudio` with the SPC path **quoted**, and a
**single-file folder per session** (`scratch/mod_spc/rydia/`, `scratch/mod_spc/cry/`).
`MainWindowHandle` was 0 in every session and each exited on its own; no process was killed.

#### 13.10.1 ITEM A - the delay's absolute unit

`$0400` (the vibrato delay counter, loaded from `$03E1` = `operand1 + 1` at note-on) was sampled directly.
Clean monotone runs, with the counter decrementing from its reload:

```
$ python scratch\mod_runs.py scratch\mod_rydia3.tsv 0
=== $0400  vibrato DELAY (reload = operand1+1, or operand1)
  from fr    to fr      value0   value1   frames  counts/fr counts/s
  4577       4599       50       28       22      1.000     60.1
  4719       4741       50       28       22      1.000     60.1
  4743       4765       50       28       22      1.000     60.1
  4767       4789       50       27       22      1.045     62.8
  4885       4931       50       3        46      1.022     61.4
  5123       5145       49       27       22      1.000     60.1
```

(Frame-stepped capture, 1 sample per emulated frame, `scratch/mod_rydia3.tsv`, 9000 rows. The slower runs in
that output - 0.35 to 0.72 counts/frame - are runs merged across frames where the voice was not active, which
is why the repeated clean 22-frame runs are the evidence and the aggregate is not. The same 1.000 count/frame
appears in the free-running capture at 23.8 samples/frame, so it is not a sampling artifact.)

> **The delay counter decrements at exactly 1.000 count per emulated frame = 60.0988 counts/s.** So the delay
> is `operand1 + 1` **emulated frames**, i.e. `(operand1 + 1) / 60.0988` seconds.
> `operand1 = 70` -> **1.18 s**, `operand1 = 50` (Rydia) -> 0.85 s.
>
> **CORRECTED 2026-10-16 - the sentence is true of Theme of Love and false as a unit.** See section 13.12:
> the counter steps once per SEQUENCE TICK, and this song's tick rate (60.8/s at 76.0 BPM) is within 1% of
> the NTSC frame rate, so this capture could not tell the two apart. `operand1 + 1` is in **ticks**; at
> 175.8 BPM the same measurement gives 138-140 counts/s against 60.1 frames/s.

**Neither earlier figure was right, and the reason is worth recording.** `0.33 s` came from assuming the
counter is decremented once per modulator tick at 214.6 Hz. `0.75 s` was not a counter measurement at all: it
was the flat time from a note's onset to its first pitch change in the Fight 1 capture, and that capture never
sampled `$0400`, so it could not tell a fresh 70-count load from a partly-elapsed one. With the counter
itself sampled, the unit is unambiguous. The lesson is the one section 11.1.1 already taught: a proxy is not
a measurement.

#### 13.10.2 ITEM B - tremolo and pan-LFO polarity

The song is `17 Cry in Sorrow (part 2).spc`, the one snapshot in the corpus that contains `D7` and `D9` (both
at tick 0, so they arm immediately; `scratch/mod_event_tick.out.txt`). **The loaded song was fingerprinted
before any sample was trusted** (`scratch/mod_which_song.py`: 8/8 track pointers and the track bytes match the
file), because the fork's folder playlist had already served the wrong song to an earlier session in this
round.

```
$ python scratch\mod_trem_pan.py scratch\mod_cry2.tsv
voice  envx_max  srcn  trem_scale  pan_scale  vib_scale
  v0    127       [64]  [0]         [60]       [0]
  v1    127       [64]  [30]        [50]       [0]
```

So the `D7` (`r = 60` -> scale `60 >> 1 = 30`) and both `D9`s (`r = 60` -> scale **60** raw, `r = 50` ->
**50** raw) really arm, on voices 1, 0 and 1. **That also confirms 13.1's note that `D9`'s `LSR A` at `$0EF3`
is dead**: the pan scale holds the FULL operand, while the tremolo's holds half of it.

The driver's output registers were then resolved by xref (`scratch/mod_volmod.out.txt`) and sampled:

| modulator | output register | how the driver uses it |
|---|---|---|
| tremolo | `$0540`/`$0541` | `$1352 MOV A,!$0541+X / BEQ / MUL YA` - **multiplied into the volume** |
| pan LFO | `$04E0`/`$04E1` | `$1364 MOV A,!$0221+X` (base volume) then `$1368 ADC A,!$04E1+X` - **added**, then split into the two sides |

```
$ python scratch\mod_outputs.py scratch\mod_cry3.tsv 1 0
TREMOLO voice 1
  output $0540/$0541: low byte range 0..190 ; high byte range 0..255
  base volume $0221: 25600 (0x6400)
  volL 11..19 ; volR 6..13
  frame  out(signed) high  base  volL volR
  6610   -2040       248   25600 15   10
  6613   -170        255   25600 17   8      <- $0541 peaks at 255 = unity
  6617   -2550       246   25600 19   6
PAN LFO voice 0
  output $04E0/$04E1: low byte range 0..0 ; high byte range 0..254
  output as signed 16-bit: -15360..+15872 ; signed-negative samples: 5136
  volL 7..33 ; volR 21..47
  6611   15360       60     volL 8  volR 46
  6619   1536        6      volL 18 volR 36
  6620   -1024       252    volL 21 volR 33
```

> **TREMOLO: one-sided DOWNWARD - it is a DIP, and it cannot boost.** The output `$0541` is used as a
> multiplier (`MUL YA` at `$1352`), it walks 246-255 in this capture and never exceeds 255, and the volume
> tracks it (volL 15 -> 19 as `$0541` goes 248 -> 255, then back down). A multiplier of at most unity can only
> attenuate, so the note's own level is the top of the swing and every modulated value is below it.
>
> **PAN LFO: two-sided - a balance swing about the note's balance.** Its output `$04E0`/`$04E1` is a signed
> offset ADDED to the base volume (`$1368 ADC`), it takes **both signs** (-15360..+15872 over 5136 negative
> samples), and the two volume registers move in OPPOSITE directions (volL 8 -> 21 while volR 46 -> 33 as the
> offset falls), which is what a left/right sweep must do.

**One correction to the task's own wording, recorded here:** the brief said to sample "the tremolo and pan LFO
accumulators (`$03C1`/`$0381` per the chart's own notes)". `$03C1` and `$0381` are the **scale** bytes, not
the accumulators. The accumulators are `$0520`/`$0521` (tremolo) and `$04C0`/`$04C1` (pan), resolved in
`scratch/mod_addr_layout.py`; the AUDIBLE polarity, however, is not read off either of those, because both are
16-bit phase accumulators whose *high byte* is the used output and whose 16-bit sign is an artifact of that
phase. The polarity comes from the output registers above, which is why they were sampled.

**Still open, and named rather than guessed:** the tremolo's dip DEPTH. The direction is settled structurally
(a multiplier) and observationally, but the `$0541` window captured sits near the top of its range (246-255),
and part of the observed volume swing is the S-DSP's own volume sweep, so the `$0541/256` attenuation law is a
code reading this capture does not calibrate. A capture that catches `$0541` across its full range, or a
controlled write, would settle it.

#### 13.10.3 A process note, disclosed

While starting Item B the earlier Item A session was still alive, so the second launch left **two** Mesen
processes for a few minutes. The MCP endpoint was still owned by the first (Rydia), and
`scratch/mod_fingerprint.py` caught it: the live sequence fingerprinted as `15 Rydia` with 8/8 track pointers
while the capture was meant to be Cry in Sorrow. **No sample was taken from it** - the fingerprint is what
stopped a mislabelled capture, and it is now a mandatory gate before sampling. The first process exited on its
own; the second ignored its `--timeout` for some minutes and then also exited on its own. No process was
killed, and the Item B data used here is from a later, single-instance session that fingerprinted 8/8 as
Cry in Sorrow.

### 13.11 `PitchSlideOn` is an ARM, not an event: one bend per note, and `PitchSlideOff` ends it (2026-10-16)

**The user's report:** *"When importing Fabul from FF4, the first pitch slide in works, but then the pitch stays
at a high note when it should be repeating the slides on every note and then returning to 0"*, and then
*"Another Moon also has pitch bends. not sure if Another Moon's pitch bends are a driver feature or if they're
manually bent?"*

**The second question first, because the snapshot answers it: the bends are the DRIVER.** Another Moon's track 7
is `D6 PitchSlideOn (0, 240, 232)` at tick 0, then two rests, then **one** note (key 83, held by a 48-tick tie)
at tick 288 — the written note never moves, and `232` read as a signed byte is **-24 semitones**. Track 4 is
`D6 (0, 3, 2)`: a six-tick arpeggio figure (58, 70, 69, 81, 57, 69, 45, 57 …) in which every note bends +2
semitones over its first three ticks. Nothing in either track bends by writing notes.

**What the handler does with its three operands** (`$0E5F`, disassembled for this round):

```
$0E5F: BC        INC A                ; operand 1 + 1  -> the DELAY
$0E60: D5 21 04  MOV !$0421+X,A
$0E63: 3F 85 0C  CALL $0C85           ; operand 2      -> the LENGTH
$0E66: D5 41 04  MOV !$0441+X,A
$0E69: C4 30     MOV $30,A            ;   and the divide's dividend
$0E6B: 3F 85 0C  CALL $0C85           ; operand 3      -> $0461 = the ARM BYTE
$0E6E: D5 61 04  MOV !$0461+X,A       ;   the signed SEMITONE amount, and the arm test
$0E71: F0 16     BEQ $0E89            ; a zero amount arms NOTHING
...
$0E81: D5 00 06  MOV !$0600+X,A       ; the 16-bit step increment, from $10C7
```

and, crucially, **the key-on path re-loads it**: `$0B9C`-`$0BAD` copies `$0421` into the live delay `$0440`,
copies `$0441` into the live length `$0460`, and zeroes the accumulator `$0620/$0621`; `$0BF5`/`$0BF8` zero the
bend `$0660/$0661`. The per-tick consumer at `$1156` then holds off for the delay, steps the accumulator once per
tick for `length` ticks, and writes the sign-applied bend. So **every note keyed on while `$0461` is non-zero
glides from its own pitch**, and `0xE6` (`$0E8A`: `MOV !$0461+X,A` with A=0) stops that. It is the same shape as
`D8 VibratoOn`: an arm carrying (delay, length/rate, amount), re-started at every key-on.

**What the converter did instead**, and why it produced exactly the reported symptom: it emitted ONE `0xA4
PitchSlide` at the command's own tick and dropped `0xE6`. Fabul's first note bent and the rest did not (the
Player zeroes a slide at every note-on), and Another Moon's -24 dive was written at tick 0 — i.e. across the two
rests — so the note's own key-on reset the offset and the dive was inaudible. **It is now latched as state and
one `0xA4` is emitted per covered note**; the `E6` clears the latch.

**AND THE SLIDE IS WRITTEN AFTER THE KEY-ON IT BELONGS TO, which is why a covered note is SPLIT.** AKAO's clock
is advanced only by the note/tie/rest bytes, so a control event written *before* a note is read *before* the
key-on that clears the slide — and every reader of the stream applies that clear: the target driver, this repo's
Pitch Wheel lane, and the Player (whose note-on path emits the clear as a cue). The first version of the fix put
the `0xA4` before the note, and the user found both symptoms of that: *"you're not resetting the pitch back to 0
when the notes that don't bend are played. You also can't see the pitch bending in the pitch wheel tab view
(though the notes themselves are bending in the sequencer like they should)."* So the note is now written as
`note(head)`, then the `0xA4`, then ties for the rest. **FF7's own bends are written the same way** —
`FF7PSF\415 The Birth of God.minipsf` writes `A4 36 -1` then `A4 36 +1` *inside* the note being bent, and FF6's
The Fierce Battle writes `$C8 30 FA` then `$C8 30 06` — so the FF4 conversion now follows the house idiom rather
than fighting it.

**The delay operand stops being a loss.** The head is the FF7 length nearest the driver's own countdown
(`operand 1 + 1`, `$0E5F: INC A`) that leaves a remainder FF7 can write exactly (`ff4SlideHeadTicks` +
`ff7LengthParts`, a smallest-piece decomposition — greedy is wrong: 90 needs 48+24+12+6, not 48+32+8+2). Fabul's
delay 6 becomes a head of 8 ticks, so its five bends start at ticks 8, 152, 200, 296 and 392 instead of at 0;
Another Moon's delay 0 becomes the shortest length, 3.

**THE MEASUREMENTS** (`tests/ff4_import.cpp` section [10], 1206 checks; the same section fails 345 of 1032
checks against the previous converter and 64 bent note-ons against the previous player):

| song | `D6` sites (delay, length, semitones) | slides landed, before -> after | notes after the `E6` | Player: notes with a ramp in their own span |
|---|---|---|---|---|
| 20 Fabul | t0 and t1, `(6, 16, +2)`; `E6` at 768 | 2 -> **10** (5 notes x 2 tracks) | 64, none with a slide | 1 -> **5**, 80 ramp cues |
| 40 Another Moon | t4 `(0, 3, +2)`, t7 `(0, 240, -24)` | 2 -> **161** (every note of both tracks) | no `E6` in the song | t7's dive: 0 cues at/after the note -> **256**, reaching -384/16 semitones |

and the two audits that were missing:

* **the render state**, replayed from the cue stream: every note-on on Fabul's two armed tracks attacks at its
  written pitch (0 of 74 under a leftover offset; the previous player left 64 — every note the `E6` freed);
* **the Pitch Wheel lane**, `edit::effectLanes(track)`: for both armed tracks it is present, reaches +2
  semitones, and is back at 0 by the first note the `E6` freed (`... 296=0s 312=2e 384=0 392=0s 408=2e 768=0`),
  which is the curve the tab draws; the third track, with no `$D6`, reports no such lane at all.

**The whole ROM is checked, not just the two songs**: 8 songs carry a slide, 228 slides land, none sits outside
its note's span, and an `akao::encode` round trip re-decodes every slide at the same tick with the same operands.

**The two `E6` duties are now both discharged**: "repeating the slides on every note" is the per-note emission,
and "returning to 0" is the disarm — plus, for the notes inside a window, the Player's own note-on reset, which
is the same thing the driver does.

### 13.12 The vibrato delay's unit, corrected: `operand1 + 1` SEQUENCE TICKS (2026-10-16)

**The user's report:** *"Fix Final Fantasy IV's vibrato delay, it seems to be playing later than normal."*
It was, and by the song's tempo: the converter had been converting the D8 delay from video frames at
60.0988 Hz (commit `1b64cb0`, acting on 13.10.1), so a fast song got a delay more than twice the hardware's.

**Why one song was not enough.** 13.10.1 measured `$0400` at exactly 1.000 count per emulated frame on
`04 Theme of Love`, and that measurement is correct. The error was the inference: Theme of Love is 76.0 BPM,
and the FF4 tick rate is `0.8 x BPM` (the converter's own FF7 tick, `60 / (bpm x 48)` seconds), i.e. **60.8
ticks/s against 60.0988 frames/s - 1.2% apart.** A single song whose tempo lands next to the frame rate
cannot separate "one per frame" from "one per tick", and every other evidence in the round was consistent
with both.

**The measurement that separates them.** The same headless MCP rig, polling `$0400` (the delay work counter),
`$03E1` (its reload) and `$0420` (the LFO step countdown) at ~3,000 samples/s, on two songs an octave of
tempo apart (`scratch/vibfix/poll.py`, `poll8.py`, `analyze.py`, `analyze8.py`; the counters come from the
emulator's ARAM, so a socket read is the whole instrument):

| song | BPM | sequence ticks/s | `$0400` measured | frames/s |
|---|---|---|---|---|
| 04 Theme of Love | 76.0 | 60.8 | **60.6 counts/s** (1.011/frame) | 60.1 |
| 07 The Final Battle | 175.8 | 140.6 | **138-140 counts/s** (2.29-2.33/frame) | 60.1 |

**counts/s = 0.8 x BPM in both, and the ratio between them (2.31) is the BPM ratio (2.31)** where a frame
counter would hold 60.1 for both. `$0400` follows the ticks. The same capture also shows the reload cell
holding `91` for `operand1 = 90` and `97/101` in the fast song, which is the driver's own `+ 1`
(`$0EC0: BC INC A` / `$0EC1: MOV !$03E1+X,A`; the key-on path loads the live counter from it at
`$0BCA`/`$0BCD`).

**What the converter does now: nothing.** The delay needs no timebase conversion - the operand is already in
the unit the conversion speaks. `case 0xD8` writes `operand1 + 1` through as the FF7 `0xB4` delay, which also
agrees with the two things around it that were already right: the D6 pitch slide's own delay
(`walk.slideDelay = args[0] + 1`, section 13.11) and the D7 tremolo's, whose counter `$03C0` is decremented in
the same block as `$0400` (`$11B5`-`$11CD`) and which now takes the same `+ 1`. The frames form also carried a
second defect for free: it read `currentBpm_`, a decoder-wide mutable that is only populated as tracks are
walked, so a `0xB4` on a track ordered before the tempo command (song 49) used the 100.0 default. A tick count
needs no BPM.

**THE MEASUREMENTS** (`tests/ff4_import.cpp` section [5b]; 1234 checks, the whole ROM): the source D8 operands
are paired with the emitted `0xB4` operands in walk order for `04 Theme of Love` (6 D8 -> 6 `0xB4`) and
`07 The Final Battle` (4 -> 4), and each emitted delay is asserted to be `operand1 + 1`. The second half of
the check is the one the frames build cannot pass: **the same source operand gives the same delay in both
songs** - `90 -> 91` and `100 -> 101` at 76.0 BPM and at 175.8 BPM alike. Against the previous converter the
section fails 9 checks and prints `operand 100 -> 101 in one song and 234 in another`, which is the reported
symptom in one line: 234 ticks is 1.66 s where the hardware's 101 ticks is 0.72 s.

**The rate is untouched by this.** FF4's `f = 214/r` against the player's `6.25/code` is the separate loss
docs/32 carries; section 13.12 changes when the vibrato STARTS, not how fast it then moves.

## The endless loop's pass count, per track (2026-10-11)

**This section corrects the conversion, not the reference.** §2.1's rule stands — FF4 loops a track by
jumping back for ever — but the conversion to an FF7-form sequence wrote **one pass** for every endless
track, and that is wrong for any song whose tracks loop at DIFFERENT lengths.

The user heard it on Main Theme: *"the pedal hihat plays the sequence but only plays it once when it loops
throughout the entire song. you can see the note region for it stops prematurely at the top."* The imported
sequence (before the fix) said exactly that:

| track | loop window (FF7 ticks) | cycle | `0xC9` operand |
|---|---|---|---|
| 1-7 | 384 .. 8832 | 8448 | 1 |
| **8 (percussion)** | 384 .. **432** | **48** | 1 |

Track 8's pattern is 48 ticks and the song's window is 8448, so one pass left it silent for 99% of the song,
and its End at tick 432 is the "note region that stops prematurely".

**The fix is the same rule the NES import uses** (`nes_to_akao.cpp`; the two are deliberately identical and
say so in their comments, so a change to one must be made to the other). `0xC9`'s operand is the number of
times the body plays, so after every track has been converted the code takes the **least common multiple**
of the endless cycles as the song's shared window — the first tick at which every track is back where it
started, and therefore the only tick at which a single-window loop is phase-correct — and writes
`window / cycle` into each track's operand. The LCM is capped at 16x the longest cycle so two coprime
lengths cannot ask for an unusable timeline; when the cap bites, every track keeps one pass and the
diagnostic says so.

Measured after the fix, on Main Theme: **track 8 = `0xC9 count 176`** (8448 / 48), tracks 1-7 unchanged at 1,
and the export's own note reads *"the FF4 tracks loop independently, so each endless track carries the
repeats that fill the song's shared window (8448 FF7 ticks, the least common multiple of the cycle
lengths): 1 track(s) repeat inside it, which is what the transport's single loop window needs"*.

**What the model still cannot express, stated rather than hidden:** the SNES driver loops each track
independently and forever, so its tracks drift out of phase if their lengths are not multiples of one
another; the LCM encoding keeps them phase-locked instead. For a song whose cycles divide the window
exactly — Main Theme, and every FF4 song measured so far — the result is identical; a song whose cycles are
mutually prime would be capped back to one pass and would need per-track loop windows in the player.

## Which vocabulary names a track row: REPLACE uses FF4's, MAP uses FF7's (2026-10-11)

**The user's rule, verbatim:** *"it should only show FF4's manifest if you REPLACE the instruments. If you
MAP the instruments THEN it should show FF7's manifest."* That is the same rule as the import's soundbank
choice, said from the other side: a track row names the instrument that is **playing**, so a replaced FF4
sample gets FF4's word for it and a mapped FF7 program gets the FF7 catalogue's.

The two files are keyed in different spaces, which is what made the wrong one possible:

| file | keyed by | the names the user checked |
|---|---|---|
| `FF4SNES/names.json` (and `instruments.json`) | **FF4 sample id** (1..22, plus 100..106 boot SFX) | phh = **17**, hsnare = **14**, hkick = **15**, crash = **16** |
| `FF7PSF/instruments.json` | **FF7 program** (0..127) | crash = **65**; phh / hsnare / hkick are absent |

`pushTrackInstrumentNames` took the name from the bank in use only when `bankWasOverridden()`, and otherwise
from `instrumentModel_.labelForProgram(program)` — whose names come from the manifest BESIDE THE SONG, i.e.
the FF7 one for a ROM import. `FF4SNES/names.json` is now loaded once per load path
(`ff4InstrumentNames_`, in `refreshFromModel`) and consulted **only when the bank was replaced**, by the
track's **sample id**: `rememberedSnesMapping_` is inverted for a mapped import, and in Replace mode the
emitted program IS the sample id.

Measured on Main Theme, both modes, after the change:

| mode | bank in use | track rows |
|---|---|---|
| `--replace-bank` | FF4 sample bank, 22 articulations | flute, guit, piano, strings, strings, strings, **hsnare**, **phh** |
| mapped (default) | FF7 sample bank, 99 articulations | flute, Eguitar, piano, strings, strings, strings, **snare**, **Chh** |

**Not claimed:** whether the two rows sets differed before the change for this song — the FF4 bank's own
articulation names and `names.json` agree here, so the guard may be belt-and-braces for Main Theme. It is
not redundant in general: the bank's names come from the import's sample data while `names.json` is the
reconciled vocabulary (`instruments.json` records a second, descriptive vocabulary in
`FF4SNES/audition/names.json` that this file's note says the audio contradicts).

### The rule, in the user's words (2026-10-11)

Two statements, one rule, and they are what the code implements:

* *"it's like the FF1/2/3. Any time an import replaces a soundbank, it should adopt its instrument
  manifest."*
* *"any time an import MAPS to the current driver, the instrument manifest should stick with the output
  driver."*

So the manifest follows **which bank is loaded**, not which ROM the song came from: Replace hands the Player
the FF4 bank and the FF4 vocabulary is adopted (the FF1/2/3 behaviour, where the NES bank carries
pulse12 / pulse25 / triangle / noise0 / kick and `--selftest-nes-import` checks exactly that); Map leaves the
FF7 bank in place and the FF7 catalogue names the rows, because the FF7 programs are what is sounding.
`bankWasOverridden()` is that switch, and it is the only thing the FF4 manifest lookup is gated on.




---

## The pan written before a note is in force at that note (2026-10-16)

The user reported, against Zeromus (*The Final Battle*): *"It doesn't sound like the panning is taking
effect before a note starts, so later in the song when it bounces between the right and left speakers, it
bounces out of order."*

**The converter was right; the sequencer's order was not.** FF4's `0xF3` pan is written in the stream
immediately before the note it applies to, and the conversion preserves that: the disassembly of song 7's
track 1 shows `AA Pan 110`, `Note`, `AA Pan 17`, `Note`, `AA Pan 110`, `Note`, ... on consecutive ticks
(the `110`/`17` alternation is the hard-R/hard-L bounce). The Player sorted cues within a frame by
`CueKind` enumerator, and `Pan` sat **after** `NoteOn` in that order, while a note-on latches the track's
pan from `panOfTrack_`. So every note attacked with the **previous** pan and the new one was stored for
the next note: the alternation arrived one note late, which is exactly "out of order".

Two changes in `core/include/akseq/play/player.h` / `core/src/play/player.cpp`:

1. `CueKind::Volume` and `CueKind::Pan` now sit **before** `NoteOff`/`NoteOn` in the enum, which is the
   within-frame application order. Volume had the same ordering defect but was inaudible because its
   handler also rewrites the sounding voice in the same frame; Pan did not, which is why only panning
   was heard.
2. A Pan cue now **writes the voice** rather than only remembering a number, which is what the hardware
   does (the DSP's per-voice left/right volume registers are plain register writes). This also makes an
   `0xAB PanFade` move a note already sounding, and keeps the tremolo/pan-LFO modulation bases in step
   the way the Volume case already did.

Checks: `tests/ff4_import.cpp` [1b] is a fixture-free same-tick Pan+Note check — before the fix all 4
notes of the alternation were on the wrong side and had the wrong L/R ratio, after it 0/4. Section [8b]
does the same against the converted song with the Player seeked into the bounce: 18 note-ons checked,
0 on the wrong side, 0 with the wrong L/R ratio; the expected pan for each note is read from the song's
own `0xAA` events, not typed in.
