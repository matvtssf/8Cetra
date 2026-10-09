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

### 9.5 What the conversion still cannot express

Kept here rather than discovered later, and counted per song in `Sequence::diagnostics`:

- **Echo FIR index** (FF4 `D5`'s second operand) has no FF7 equivalent and is dropped.
- **Fade lengths are clamped** to 255: FF4's are 16-bit, FF7's are one byte.
- **An infinite FF4 loop becomes 256 passes**, because FF7's `0xC9` operand 0 means 256 and the
  format cannot express "forever".
- **The volume-envelope preset** (FF4 `DC`) is dropped; FF4's preset table is not established
  anywhere in this project.
- **Duration rate** (FF4 `DE`, a percentage) has no FF7 counterpart.
- The **tuning table** at ARAM `$FF00` is deliberately not interpreted: it reads as one repeated
  value in every snapshot here, which is stale state rather than the song's per-song tuning.

