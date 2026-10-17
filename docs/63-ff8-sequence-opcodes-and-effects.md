# 63. FF8 (VERSION_3_1) sequence opcodes, note encoding, effects census, timing and channel allocation

**Status: research document, 2026-10-17.** This is the sequence-language half of the FF8 work. Its
siblings are docs/61 (driver reference + container/bank overview), docs/62 (bank/sample format census),
docs/64 (driver code map), docs/65 (implementation plan) and docs/66 (external references). This document
covers only the **sequence stream**: what the bytes mean, how a decoder is built that reaches zero
unknowns, what the retail soundtrack actually uses, how time is derived, how voices are allocated, how
loops and jumps behave, and how the language compares with FF7.

Tags used throughout:

| Tag | Meaning |
|---|---|
| **[MEASURED]** | measured in this repository, on the real fixtures/traces, with a re-runnable script named in the text |
| **[READ-FROM-DATA]** | read directly out of the fixture bytes or the driver image (address cited), not inferred |
| **[INFERRED]** | the best reading of the evidence; not proven |
| **[UNVERIFIED]** | stated as a hypothesis only; contradicts or is not covered by the evidence yet |

Everything here is backed by code in `scratch/ff8/seq/` (index in §13).

---

## 63.1 Corpus baseline

**[MEASURED]** `FF8PSF/` contains 86 PSF image files: 82 regular song overlays (PS-X EXE text VMA
`0x80100000`, text size `0x70800`, `_lib=ff8.psflib`) and 4 merged self-contained images
(`902 Celebration (Irish Jig)`, `903 Celebration (Rinoa's Theme)`, `FF8 917a Celebration Jig`,
`FF8 917b Celebration Jig`; text VMA `0x80010000`, 1,904,640 bytes, no `_lib`).

**[MEASURED]** The 4 merged images are **byte-identical** in both the sequence block and the sample
collection. `scratch/ff8/seq/analyze2.py` hashes `seq..data_end` and the sample collection for every
image: 86 images produce **83 distinct sequence payloads**; the one duplicate group is
{902, 903, 917a, 917b} (same music, different PSF tags). All census figures below therefore count
**83 distinct songs**, not 86, and quote the 86-file figure only where it matters.

| Baseline | Value |
|---|---|
| image files / distinct sequence payloads | 86 / **83** |
| track streams | **1,399** |
| distinct track-stream bytes decoded | **262,946** (394 bytes of trailing `0xFF`/`0x00` padding) |
| static events (every byte of every track parsed exactly once) | **198,564** |
| notes (`Note` 64,156 + `NoteLen` 3,391) | **67,547** |
| ties (`Tie` 14,955 + `TieLen` 2,198) | **17,153** |
| rests (`Rest` 44,792 + `RestLen` 5,748) | **50,540** |
| tracks with a structural issue | **0** |
| unknown opcodes | **0** |
| tracks per song | 1..**32** (histogram in §6); **14 songs exceed 24 tracks** |
| reverb type in the sequence header | **4 (Hall) in all 83** |
| tempo events | 240, 74 distinct raw values |
| time-signature events / measure markers | 168 / 161 (every song sets both at start) |

**[READ-FROM-DATA]** The FF8 PSF set is therefore FF7's size class but with a different internal
balance: fewer notes than FF7 (FF7: 96,430 notes / 245,107 events over 90 songs) and far more
controller traffic per note. Expression alone is 29,383 events — 15 % of all events, versus a
program/ADSR skeleton of only 1,354 program changes and 180 ADSR commands.

---

## 63.2 The decoder and how it was validated

### 63.2.1 Method

The decoder (`scratch/ff8/seq/ff8seq.py`) is an independent implementation written from the data plus
the driver's own dispatch/length tables. It does not call VGMTrans, 8Cetra or the emulator. It has two
passes:

* **structural** — a linear parse of every track's own byte range (`track_start .. next_track_start`,
  last track .. instrument-bank pointer). Every byte must be consumed by a parsed event or by trailing
  `0xFF`/`0x00` padding. This is the pass that proves the opcode/operand map.
* **execution** — a simulated play order: forward jumps taken, `0xC8/0xC9` repeats expanded, the walk
  stopped after the second backward jump (one intro pass + one loop pass). This is the pass that gives
  ticks, loop structure and the play-order event census.

The driver tables were read straight out of the base image (`scratch/ff8/seq/driver_tables.py`):

| Table | VMA | Contents | Use |
|---|---|---|---|
| command total length | `0x800516F8` | 96 bytes, indexed `opcode-0xA0`, total event bytes, `0` = scanner-special | cross-check every `0xA0..0xEF` event size |
| `0xFE` scan length | `0x80051758` | 32 bytes, sub-opcode + its operands | cross-check every `0xFE` event size |
| note duration table | `0x800517D8` | 11 × u16: `192,96,48,24,12,6,3,32,16,8,4` | note/rest/tie tick lengths |
| command handler table | `0x80052698` | 96 × u32 | names/behaviour (docs/64) |
| `0xFE` handler table | `0x80052818` | 32 × u32 | names/behaviour (docs/64) |

### 63.2.2 Result: zero unknowns, zero overruns, exact byte coverage

**[MEASURED]** `python scratch/ff8/seq/ff8seq.py census` over all 86 images:

```
songs 86 tracks 1468 events 224217 notes 86719 tracks-with-issues 0
```

and over the 83 distinct payloads (`analyze2.py`):

```
distinct sequences 83 (86 image files)
tracks 1399  static events 198564  notes 67547  ties 17153  rests 50540  tracks-with-issues 0
```

* Every one of the 1,399 track streams is parsed to its exact end boundary. The only bytes not
  consumed by events are 394 bytes of trailing filler, distributed over 100-odd track ends; they are
  runs of `0xFF` (and four `0x00` bytes at the end of one sequence block), always after the track's
  final `End` or unconditional jump.
* **Zero unknown opcodes**: the 0x9A..0x9F range, 0xE1..0xEF, 0xFF and all undefined `0xFE`
  sub-opcodes contribute **no reachable event** anywhere in the corpus (see the "never seen" lists in
  §4.6).
* Cross-check against the driver's own length tables: for every `0xA0..0xDF` and every `0xFE`
  sub-opcode the decoder's event size equals the driver's table value; the only "0" (special) entries
  are `End`, `LoopUntil`, `LoopAgain`, `ResetVoiceEffects`, `SlurOff`, `LegatoOff`, `PortamentoOff`
  and the jump family, whose operand handling is the scanner's (see §4.4 and §7). No mismatches.
* Anomalies found and resolved while building it are listed in §13.1; the only remaining peculiarity is
  the one `LoopStart` without a `LoopUntil` (901 The Landing, track 20), which ends by falling into the
  track's final jump — the driver tolerates an unclosed loop because loop state is per-track and the
  jump restarts the stream.

### 63.2.3 Per-song pass table

`scratch/ff8/seq/ff8_song_pass.csv` has one row per distinct song: seq id, track count, track mask,
sequence size, track bytes, padding, static/exec events and notes, structural issues, jump-destination
counts and a PASS/FAIL. **All 83 rows are PASS.** The jump-destination analysis in the same file counts
1,255 jump-family events (1,253 `Jump` + 2 `LoopBreak`): **1,255 land exactly on another event's start
address, 0 land anywhere else** (66 forward, 1,189 backward; the backward ones include the 26
cross-track "alias" jumps of §63.7.4 and the forward ones include the intro-skip jumps of §63.7.5, all
boundary-exact).

---

## 63.3 Note encoding — FF7's, unchanged, plus an explicit-length escape

**[READ-FROM-DATA] + [MEASURED]** FF8 uses **exactly FF7's note encoding** for the compact form, and
the driver contains FF7's 11-entry duration table verbatim (`0x800517D8`, §63.2.1). One event is one
byte:

```
note byte b in 0x00..0x83:
    pitchClass   = b / 11          (0..11)
    durationIdx  = b % 11
    duration     = kDeltaTimeTable[durationIdx]   {192,96,48,24,12,6,3,32,16,8,4} ticks
    key          = octave*12 + pitchClass
```

Category split, verified against the driver's own scanner (`0x8001BC40` compares the lookahead
classification against `0x84`; `0x8001BC38` against `0x8F`):

| range | meaning | count in corpus |
|---|---|---|
| `0x00..0x82` | note (C .. B at duration indices) | 64,156 incl. `0x83` |
| `0x83` | **note** (B, duration index 10 = 4 ticks) — the last note value, because `131/11 = 11` | 169 events |
| `0x84..0x8E` | tie: extends the previous note by the duration index | 14,955 |
| `0x8F..0x99` | rest | 44,792 |
| `0x9A..0x9F` | undefined, never used | 0 |

`0x83` is a note, not a tie. This is the same correction docs/10 §10.2 records for FF7: the note space
is `pitchClass*11 + durationIdx`, so the last valid note byte is `11*11+10 = 131 = 0x83`; ties must
therefore start at `0x84`. VGMTrans's `note_byte >= 0x83` test is that known off-by-one, and it does not
change operand counts, only the note/tie label of the 169 `0x83` events.

### 63.3.1 The explicit-length escape `0xF0..0xFD`

**[READ-FROM-DATA]** `0xF0..0xFD` are two-byte notes. The driver's executor (`0x8001BB00..0x8001BB54`)
computes

```
noteByte = (opcode - 0xF0) * 11        ; multiply by 11 via 12*q - q
length   = stream[+1]                  ; stored at track+0x62
```

and then classifies the resulting `noteByte` with the same scanner as the compact form:

| opcode | `noteByte` | class | operand | count |
|---|---|---|---|---|
| `0xF0..0xFB` | 0, 11, ... 121 | note, pitch class `opcode-0xF0` | explicit length byte (ticks) | 3,391 |
| `0xFC` | 132 (`>= 0x84`) | **tie** with explicit length | explicit length byte | 2,198 |
| `0xFD` | 143 (`>= 0x8F`) | **rest** with explicit length | explicit length byte | 5,748 |

A length byte of `0` falls back to the table value for `noteByte % 11 = 0`, i.e. 192 ticks
(`0x8001BC14..0x8001BC30` before the 0-length branch). This extension is how FF8 writes durations the
11-entry table cannot express; **[MEASURED]** the values used are `36` (3,508×), `144` (3,115×), `72`
(1,863×), `2` (1,454×), `1` (654×), `18` (612×), `9` (82×), `64` (41×), plus a handful of `3`/`4`. The
long forms are for held notes; `1`, `2`, `9`, `18` are the short values the table lacks.

**[INFERRED]** The naming consequence is important and was a real trap: `0xFC`/`0xFD` are *not*
pitches 12/13. Reading them as two extra chromatic notes produces a decoder that sees 10,124 "high C/C#"
notes; reading them per the driver gives 2,198 ties and 5,748 rests, and the byte-coverage proof holds.
`scratch/ff8/seq/walk_v1.py` preserves the wrong reading for the record.

### 63.3.2 Tick advance and the note cut

**[READ-FROM-DATA]** The tick advance for a note-like event is the **full** encoded duration
(`track+0x62` = duration; the next event is scheduled that many ticks later). The **sounding** length is
a separate field (`track+0x64`) computed by `0x8001BC2C..0x8001BCE0`:

```
sounding = duration - 2                 unless the lookahead says the NEXT note-like event is a tie
                                        or track+0x9A flags bits 0/2 are set
```

So FF8 keeps FF7's "cut the note 2 ticks before the next event" rule (`docs/10 §10.2/§10.5`), and keeps
FF7's exemption for ties and for the slur flag. **[MEASURED]** this is why the timing model in §8.3 is
insensitive to the cut: onsets use the full duration; only the sounding length uses `duration-2`.

---

## 63.4 The opcode catalogue

Two independent facts make the catalogue below trustworthy: the byte-coverage proof (§63.2.2) fixes the
**operand count** of every event, and the driver's handler table (`0x80052698`/`0x80052818`) plus its
length tables fix the **size**. The 0xA0..0xCF block is FF7's table unchanged — the same names, the same
operand widths, the same semantics — which confirms the user's working hypothesis at the instruction
level, not just the file level.

### 63.4.1 `0xA0..0xDF` — FF7's command block, then FF8's extensions

Counts are static (distinct bytes) over the 83 distinct songs. "Exec" counts include loop expansion.
Full machine-readable rows: `scratch/ff8/seq/ff8_opcode_catalogue.csv` and
`scratch/ff8/seq/ff8_opcode_table.json`.

| Opcode | Name | Operands | FF7 | Static | Songs | Notes |
|---|---|---|---|---|---|---|
| `0xA0` | End | 0 | same | 625 | 83 | ends the track (execution); trailing filler after it is dead |
| `0xA1` | ProgramChange | 1 | same | 465 | 60 | **operand is an articulation id, not a bank slot** — see §63.4.3 |
| `0xA2` | NextNoteLength | 1 | same | 229 | 15 | overrides the next note's duration |
| `0xA3` | Volume | 1 | same | 1,720 | 79 | 0..127 (observed 0..127) |
| `0xA4` | PitchSlide | 2 (len, s8 semitones) | same | 12 | 1 | **only 208 Unrest** |
| `0xA5` | Octave | 1 | same | 3,674 | 83 | observed 1..9 |
| `0xA6` | OctaveUp | 0 | same | 5,406 | 82 | |
| `0xA7` | OctaveDown | 0 | same | 5,275 | 82 | |
| `0xA8` | Expression | 1 | same | 29,383 | 83 | the dominant controller |
| `0xA9` | ExpressionFade | 2 (len, target) | same | 1,104 | 43 | |
| `0xAA` | Pan | 1 | same | 1,551 | 76 | |
| `0xAB` | PanFade | 2 (len, target) | same | 92 | 5 | |
| `0xAC` | NoiseClock | 1 | same | 0 | 0 | never used |
| `0xAD` | AdsrAttackRate | 1 | same | 23 | 10 | |
| `0xAE` | AdsrDecayRate | 1 | same | 1 | 1 | |
| `0xAF` | AdsrSustainLevel | 1 | same | 16 | 9 | |
| `0xB0` | AdsrDecaySustain | 2 | same | 0 | 0 | never used |
| `0xB1` | AdsrSustainRate | 1 | same | 135 | 14 | |
| `0xB2` | AdsrReleaseRate | 1 | same | 5 | 4 | |
| `0xB3` | ResetAdsr | 0 | same | 2 | 2 | 105 The Winner, 901 The Landing |
| `0xB4` | Vibrato | 3 (delay, rate, shape) | same | 198 | 39 | shape 6 ×146, 0 ×45 |
| `0xB5` | VibratoDepth | 1 | same | 198 | 39 | depth 15 ×162; **no VibratoOff anywhere** |
| `0xB6` | VibratoOff | 0 | same | 0 | 0 | never used — vibrato is track state that persists (§63.4.4) |
| `0xB7` | AdsrAttackMode | 1 | same | 0 | 0 | |
| `0xB8` | Tremolo | 3 (delay, rate, shape) | same | 5 | 1 | **only 213 Intruders**, `(24,24,14)` |
| `0xB9` | TremoloDepth | 1 | same | 5 | 1 | depth 64 |
| `0xBA` | TremoloOff | 0 | same | 0 | 0 | |
| `0xBB` | AdsrSustainMode | 1 | same | 0 | 0 | |
| `0xBC` | PanLfo | 2 (rate, shape) | same | 3 | 1 | **only 301 The Spy**, `(48,0)` |
| `0xBD` | PanLfoDepth | 1 | same | 3 | 1 | depth 24 |
| `0xBE` | PanLfoOff | 0 | same | 0 | 0 | |
| `0xBF` | AdsrReleaseMode | 1 | same | 0 | 0 | |
| `0xC0` | Transpose | 1 (s8) | same | 0 | 0 | |
| `0xC1` | TransposeRel | 1 (s8) | same | 0 | 0 | |
| `0xC2` | ReverbOn | 0 | same | 1,278 | 83 | every song, usually at tick 0 |
| `0xC3` | ReverbOff | 0 | same | 6 | 3 | |
| `0xC4` | NoiseOn | 0 | same | 0 | 0 | driver supports it; retail set never uses it |
| `0xC5` | NoiseOff | 0 | same | 0 | 0 | |
| `0xC6` | PitchModOn | 0 | same | 0 | 0 | |
| `0xC7` | PitchModOff | 0 | same | 0 | 0 | |
| `0xC8` | LoopStart | 0 | same | 4,158 | 66 | |
| `0xC9` | LoopUntil | 1 (count, 0 => 256) | same | 4,157 | 66 | |
| `0xCA` | LoopAgain | 0 | same | 0 | 0 | never used; the final song loop is a `FE 06` jump |
| `0xCB` | ResetVoiceEffects | 0 | same | 0 | 0 | |
| `0xCC` | **SlurOn** | 0 | same | **136** | **16** | the only working slur command; sets `track+0x9A=1` |
| `0xCD` | *SlurOff* | 0 | same | **135** | 16 | **a literal `jr $ra` no-op in FF8** — reserved slot |
| `0xCE` | NoiseOnDelay | 1 | same | 0 | 0 | |
| `0xCF` | NoiseDelayToggle | 1 | same | 0 | 0 | |

### 63.4.2 `0xD0..0xDF` — FF8's extension block (driver handlers read out of the image)

| Opcode | Len | Driver handler | Behaviour | Static | Songs |
|---|---|---|---|---|---|
| `0xD0` | 1 | `0x8001D4F8` = `jr $ra` | **no-op**, reserved (FF7's LegatoOn slot) | 39 | 5 |
| `0xD1` | 1 | `0x8001D500` = `jr $ra` | **no-op**, reserved (FF7's LegatoOff slot) | 40 | 5 |
| `0xD2` | 2 | `0x8001DBF0` | reads one byte, interacts with player state | 0 | 0 |
| `0xD3` | 2 | `0x8001DC34` | reads one byte, compares with a state field | 0 | 0 |
| `0xD4` | 1 | `0x8001DCCC` | sets track flag `0x10` (pitch side-chain on) | 0 | 0 |
| `0xD5` | 1 | `0x8001DCE0` | clears track flag `0x10` | 0 | 0 |
| `0xD6` | 1 | `0x8001DCF4` | sets track flag `0x20` (pitch-to-volume on) | 0 | 0 |
| `0xD7` | 1 | `0x8001DD08` | clears track flag `0x20` | 0 | 0 |
| `0xD8` | 2 | `0x8001CD50` | tuning: signed byte → `track+0xE6`, pitch multiplier | 213 | 10 |
| `0xD9` | 2 | `0x8001CDB0` | tuning relative (adds to `track+0xE6`) | 0 | 0 |
| `0xDA` | 2 | `0x8001CD10` | **portamento on**: byte → `track+0x98` (0 => 0x100), sets `track+0x9A=1` | 0 | 0 |
| `0xDB` | special | `0x8001CD48` | **portamento off**: `track+0x98 = 0` | 0 | 0 |
| `0xDC` | 2 | `0x8001DA34` | signed byte → `track+0xD6` | 0 | 0 |
| `0xDD` | 3 | `0x8001CF6C` | length byte (0=>256) + operand; sits beside the vibrato handler | 0 | 0 |
| `0xDE` | 3 | `0x8001D0D0` | same shape, beside the tremolo handler | 0 | 0 |
| `0xDF` | 3 | `0x8001D1F0` | same shape, beside the pan-LFO handler | 0 | 0 |

**[READ-FROM-DATA]** The `D0`/`D1`/`CD` no-op handlers were disassembled directly
(`scratch/ff8/seq/mdis.py 8001D4F0 8001D500`): each is `jr $ra; nop`. Their FF7 names are inherited
family labels, not FF8 behaviour, and this document labels them **reserved no-ops** whenever it counts
them. Their presence in real streams is still meaningful for an *encoder* compatibility question: the
FF8 sequences were compiled by the same tool family and emit them harmlessly, so an FF8 writer may emit
them and an FF8 reader must skip them.

### 63.4.3 `0xA1` versus `0xFE 14` — two different program paths

**[READ-FROM-DATA]** This distinction matters for the bank/import work and was established by the
driver-code track:

* `0xA1 ProgramChange` and `0xFE 0A ProgramChangeNoAttack` resolve their operand as an **articulation
  id** and index the 128-entry articulation RAM table (`0x80073E68`) directly, bypassing the 16-slot
  instrument bank. `FE 0A` never appears in the retail set (0 events); `A1` appears **465× in 60
  songs**.
* `0xFE 14 ProgramChangeKeySplit` indexes the **instrument bank** (16 u16 pointers at the instrument
  set, docs/61 §61.3): operand → instrument region list → articulation by key range. **889 events in 56
  songs**.
* Consequence: a song's sample set is the union of (a) articulation ids named by `A1`/`FE 0A`, (b) arts
  referenced by instrument regions reached through `FE 14`, and (c) arts referenced by the 128-record
  drum kit. `scratch/ff8/seq/art_refs.py` computes exactly this and writes
  `ff8_articulation_usage.csv`.
* **[MEASURED] 59 of 83 distinct songs name articulation ids via `A1` that their own instrument bank
  does not reference** (255 direct-only art instances by this document's "all 16 slots" bank model;
  docs/62 §9.6.1 counts 266 over 86 documents with the FE14-selected-slot restriction — the two agree
  on the 59-payload headline and the reconciliation is recorded in docs/62). Example: `106 Find Your
  Way` uses `A1` operands `0x40..0x49` while its bank references only `0x20..0x2B`. Example: `102
  Balamb Garden` uses `A1` operands `0x50` and `0x51` (arts 80, 81), neither referenced by its bank —
  which is exactly the "art 80 sounds with nothing referencing it" observation from the trace. An
  importer that follows only the instrument bank will miss samples; the union rule above is required.

### 63.4.4 `0xE0` and the `0xFE` sub-opcode space

**[READ-FROM-DATA]** `0xE0` is a real one-byte command (handler `0x8001DECC`: sets track flag
`0x10000`); it never appears in the retail set. `0xE1..0xEF` and `0xFF` map to the generic handler
`0x8001DF50`; the corpus never uses them as events (all `0xFF` bytes in the set are trailing filler after
a track's last real event). **[READ-FROM-DATA]** `0xFF` is remapped inside the executor before
dispatch (`0x8001BB58`: it is rewritten to a handler index that ends the track), so an `0xFF` reached as
an event would behave as an end, not as data.

`0xFE` extended opcodes (operand counts from the driver's `0x80051758` table and its handlers):

| Sub | Name | Operands | Static | Songs | Notes |
|---|---|---|---|---|---|
| `00` | Tempo | 2 (LE u16) | 240 | 83 | every song; PSF-SPU-Player's "LATE" detector keys on this |
| `01` | TempoFade | 3 (len, u16 target) | 0 | 0 | supported, unused |
| `02` | ReverbDepth | 2 (u16) | 134 | 24 | depth values 0x1E00..0x7800 observed |
| `03` | ReverbDepthFade | 3 | 0 | 0 | supported, unused |
| `04` | DrumOn | 0 | 182 | 58 | drum-kit path; sets track flags |
| `05` | DrumOff | 0 | 0 | 0 | |
| `06` | Jump | 2 (s16 LE, base = operand address) | 1,253 | 70 | loop-back and intro-skip (§7) |
| `07` | CpuConditionalJump | 3 | 0 | 0 | |
| `08` | LoopBranch | 3 | 0 | 0 | |
| `09` | LoopBreak | 3 | 2 | 1 | 401 Mods de Chocobo only |
| `0A` | ProgramChangeNoAttack | 1 | 0 | 0 | supported, unused (see §63.4.3) |
| `0B` | (unknown, 4 operands) | 4 | 0 | 0 | never used |
| `0C` | (unknown, 2 operands) | 2 | 0 | 0 | never used |
| `0D` | (unknown, 0 operands) | 0 | 0 | 0 | never used |
| `0E` | (unknown, 1 operand) | 1 | 0 | 0 | never used |
| `0F` | (unknown, 2 operands) | 2 | 0 | 0 | never used |
| `10` | AllocReservedVoices | 1 | 0 | 0 | allocator feature, unused here |
| `11` | FreeReservedVoices | 0 | 0 | 0 | |
| `12` | VolumeFade | 0 per table (scanner-special) | 0 | 0 | unused; operand count [UNVERIFIED] |
| `13` | (generic end) | 0 | 0 | 0 | never used |
| `14` | ProgramChangeKeySplit | 1 | 889 | 56 | instrument-bank selection (§63.4.3) |
| `15` | TimeSignature | 2 (ticks/beat, beats/measure) | 168 | 83 | `48,4` ×114, `48,6` ×13, `48,3` ×13, ... `0,0` ×3 |
| `16` | Measure | 2 (u16) | 161 | 83 | bar markers |
| `17` | (generic end) | 0 | 0 | 0 | never used |
| `18` | (generic end) | 0 | 0 | 0 | never used |
| `19` | ExpressionFadePerNote | 3 | 0 | 0 | supported, unused |
| `1A` | (unknown, 0) | 0 | 0 | 0 | never used |
| `1B` | (unknown, 0) | 0 | 0 | 0 | never used |
| `1C` | (unknown, 1) | 1 | 3 | 2 | 117 Tell Me ×2 (operands 11, 9), 313 Love Grows ×1 (operand 2) |
| `1D` | UseReservedVoices | 0 | 0 | 0 | |
| `1E` | UseNoReservedVoices | 0 | 0 | 0 | |
| `1F` | (generic end) | 0 | 0 | 0 | never used |

### 63.4.5 Opcodes and sub-opcodes never seen

Top-level bytes never used as an event start anywhere in the 262,946 decoded track bytes:
`0x9A..0x9F`, `0xAC`, `0xB0`, `0xB6`, `0xB7`, `0xBA`, `0xBB`, `0xBE`, `0xBF`, `0xC0`, `0xC1`,
`0xC4..0xC7`, `0xCA`, `0xCB`, `0xCE`, `0xCF`, `0xD2..0xD7`, `0xD9..0xDF`, `0xE0..0xEF`, `0xFF`.

`0xFE` sub-opcodes never used: `01, 03, 05, 07, 08, 0A, 0B, 0C, 0D, 0E, 0F, 10, 11, 12, 13, 17, 18,
19, 1A, 1B, 1D, 1E, 1F`.

**[MEASURED]** "Never seen" is a corpus statement, not a decoder limitation: the decoder implements all
of them with the driver's operand widths, so an encoder may emit them and a reader will consume them.

### 63.4.6 Which driver tables are byte-identical to FF7 (U-15)

`scratch/ff8/driver/lfo_compare.py` and `ff7_compare.py` (driver-code track) were re-run for this
document; results:

| table | FF8 location | result |
|---|---|---|
| note duration table (11 u16) | `0x800517D8` | values exactly FF7's `{192,96,48,24,12,6,3,32,16,8,4}` **[MEASURED]** |
| pitch table (12 u32) | `0x800517F4` | `{0x1000,0x10F3,0x11F5,0x1306,0x1428,0x155B,0x16A0,0x17F9,0x1966,0x1AE8,0x1C82,0x1E34}` — the standard semitone table, also present in the FF7 image |
| command length table (96 u8) | `0x800516F8` | matches FF7's operand widths for `0xA0..0xCF` entry by entry; the `0` entries are the scanner-special loop/jump ops (§63.2.1) |
| LFO wave tables (16 pointers) | `0x80052258` | shapes **1..12 are byte-identical to the project's FF7 `FORM_01..FORM_0C`** (`core/include/akseq/play/lfo_forms.h`) as exact prefixes (FF8 tables carry one extra terminal value). Shapes **0, 13, 14, 15 differ**: shape 0 is a 12-entry alternating `±8191/±16383/...` ramp, shape 13 is a 260-value waveform starting `-4791,-13878,-15687,-3608`, shape 14 a 44-value wave starting `0,4813,7789,7793,4823,13`, shape 15 a 400-value wave starting `0,19252,31157,31173,19294,52`. |
| volume/pan tables | — | no evidence of an FF7-identical table beyond the LFO forms; the FF8 volume path is `vol<<8` with linear scaling (docs/61) |

**Reuse verdict**: the player can reuse FF7's measured laws **verbatim** for the duration table, the
pitch table and LFO forms 1..12. FF8-only forms 0/13/14/15 must be carried as FF8 tables; the retail set
uses shape 6 (×146), shape 0 (×45), shape 1 (×5), shape 8 (×3) and shape 14 (×2) — so shape 0 and shape
14 are actually audible and are the two "different" forms that matter, while 13/15 are unused.

---

## 63.5 Effect census and the effect matrix

Machine-readable: `scratch/ff8/seq/ff8_effect_matrix.csv` (one row per song, one column per effect),
`ff8_effect_top.csv` (totals, song counts, top songs), `ff8_effect_totals.csv`,
`ff8_slur_legato_raw.csv`, `ff8_slur_spans_corrected.csv`, `ff8_pitch_slides.csv`.
Counting rule: static census over distinct bytes, one count per encoded event (loops not expanded).

### 63.5.1 The headline answers, in the user's terms

| User's hypothesis | Census result | Evidence |
|---|---|---|
| "Slurs are audible in probably one song" | **16 songs use CC SlurOn** (136 events). The audible one is likely **212a/212b Fithos Lusec** (38 spans each, 407 notes), but 104a/b Don't Be Afraid (10 spans/169 notes), 105 The Winner (8/122), 110 Force Your Way (2/87), 901 The Landing (2/57) also slur. | `ff8_slur_spans_corrected.csv` |
| "Pitch slides in a few" | **ONE song only: 208 Unrest**, 12 events, lengths 4-6 ticks, -1..+1 and -3..-5 semitones. | `ff8_pitch_slides.csv` |
| "Vibrato as an effect" | **Vibrato is common: 39 songs**, 198 setups + 198 depths. Delay 48 & rate 1 & shape 6 dominates (146), depth 15 dominates (162). **No VibratoOff anywhere.** | `ff8_effect_top.csv`, §63.5.4 |
| "Tremolo / pitch mod not obviously audible but assumed present" | Tremolo: **5 events in ONE song (213 Intruders)**. Pitch modulation: **0 events**. Noise: **0 events**. Portamento: **0 events**. The driver supports all of them (handlers exist), the retail arrangements do not use them. | §63.4 |
| (the user's point 3, allocation) | 1,399 track streams but at most 32 per song, and **14 songs have more tracks than the 24 SPU voices** — allocation is mandatory, and the trace shows all 24 voices in use. | §6 |

Also worth stating in the user's terms: **legato is never used in the retail FF8 set, but the driver does
have a working legato switch.** The 79 events a naive FF7-name mapping calls "legato on/off" are
`0xD0`/`0xD1`, and the driver's handlers for both are literal `jr $ra` no-ops (§63.4.2) — reserved opcodes
the compiler still emits, not articulation switches. **The real switch is `FE 1A`/`FE 1B` (legato on/off):**
the driver sets/clears `track+0x30` bit `0x40`, tested at `0x8001BCFC` before the `delta-2` cut is applied
(driver closeout 2026-10-17, docs/64 §6.11). No retail sequence emits it, which is why it reads as "unused"
in this census. Consequence for conversions: do not emit `D0`/`D1`; emit `FE 1A`/`FE 1B` when legato is
needed, and map FF8 `FE 1A`/`1B` back to FF7's `D0`/`D1` on the way out.

### 63.5.2 Effect totals

```
effect                     static  songs   exec     top songs
pitch_slide                    12      1       36    208 Unrest (12)
vibrato                       396     39      440    303 Movin' (32), 412 Overture (30), 214 Premonition (28)
tremolo                        10      1       12    213 Intruders (10)
pan_lfo                         6      1        6    301 The Spy (6)
portamento_DA/DB                0      0        0    -
slur_on_CC                    136     16      469    212a/212b Fithos (38 each), 104a/b (20), 105 (17)
slur_off_CD_noop              135     16        -    (driver ignores it; see §63.5.3)
reserved_D0_noop               39      5        -    901 The Landing (17), 212a/212b (10 each)
reserved_D1_noop               40      5        -    same songs
tuning                        213     10      542    110 Force Your Way (124), 902 Celebration (68)
transpose                       0      0        0    -
volume                      1,720     79    2,156
volume_fade                     0      0        0    -
expression                 29,383     83  100,960    317 Dance with the Balamb-Fish (2,800)
expression_fade             1,104     43    1,869    212a Fithos (101), 103 Blue Fields (99)
expression_fade_per_note        0      0        0
pan                         1,551     76    2,338
pan_fade                       92      5      183    112 Never Look Back (48), 111 The Loser (24)
adsr (rate/level changes)     180     25      201
adsr_reset                      2      2        3    105 The Winner, 901 The Landing
adsr_mode                       0      0        0
reverb                      1,418     83    1,521    (ReverbOn 1,278 + ReverbOff 6 + ReverbDepth 134)
noise                           0      0        0
pitch_mod                       0      0        0
pitch_sidechain                 0      0        0
drum (DrumOn)                 182     58      188
loop (C8+C9)                8,315     66   85,093
loop_branch                     0      0        0
loop_break                      2      1        4    401 Mods de Chocobo
tempo                         240     83      346
tempo_fade                      0      0        0
time_sig / measure        168 / 161     83  255 / 248
program (A1 + FE14)         1,354     78    1,410
program_no_attack               0      0        0
jump                        1,253     70    2,413
jump_cond                       0      0        0
reserved_voices                 0      0        0
next_note_length              229     15      896
fixed_duration                  0      0        0
reset_voice_effects             0      0        0
```

### 63.5.3 Slur semantics: how a slur span actually ends

This is the subtle part, and it changed the count. **[READ-FROM-DATA]** two driver facts:

1. `0xCC` sets `track+0x9A` bit 0 (handler `0x8001D4E4`: `track+0x9A = 1`). `0xCD` is a no-op.
2. The lookahead helper `0x8001B1F4` scans forward to classify the next note-like event. When it finds
   a **rest**, it clears bits 0 and 2 of `track+0x9A` (`0x8001B238..0x8001B244`: `andi 0xFFFA`,
   `sh`). When it finds a note or tie it returns without clearing.

So the audible slur span is **CC .. the next rest**, not CC .. CD. **[MEASURED]** on the corpus:

| span definition | spans | notes covered |
|---|---|---|
| encoded markers `CC .. CD` | 136 | **629** |
| driver behaviour `CC .. next rest` | 136 | **1,572** |

The encoder places CD near the phrase end in most cases (`CD` is followed within 3 bytes by a rest in
most spans), but in **101 of 136 spans the driver slur runs past CD** — sometimes by dozens of bytes.
A player or importer that models slur as a bracket must therefore either parse the driver's rule (slur
ends at the next rest) or it will under-slur by 2.5× in note count. `scratch/ff8/seq/slur_census.py`
produces both numbers and the per-span table.

`0xDA` (portamento on) sets the same bit 0 in addition to `track+0x98`, so FF8's glide and slur share
the no-cut/no-retrigger mechanism; no retail song uses DA/DB (0 events), but an FF8 output driver can
use the same flag for slur-off-note behaviour.

### 63.5.4 Modulator operand values

**[MEASURED]** `Vibrato` (`0xB4`) is (delay, rate, shape) — the same split as FF7 (docs/10 §10.4),
where depth is a separate `0xB5`:

```
setup  (48, 1, 6)   ×146      depth 15  ×162
setup  (48,24, 0)   ×19       depth 20  ×11
setup  (24,24, 0)   ×7        depth 10   ×6
setup  (32,32, 0)   ×5        depth 16   ×5
setup  (48,24, 1)   ×5        depth 0    ×3   (three songs set depth 0 — a deliberate off)
setup  (12,12, 0)   ×3        depth 64/80 ×3 each
setup  (0, 1, 8)    ×3        depth 30   ×3
... plus 72/96 delays and shapes 1, 8, 14
```

Note that `0xB6 VibratoOff` never appears; three songs write depth 0 instead, and for the rest the
vibrato is simply left running for the rest of the track. **[INFERRED]** The FF8 vibrato is track state
that persists across notes (the FF7 model) and is never explicitly turned off in this soundtrack; a
player must decide whether to reset it at note boundaries — the driver does not. 

Tremolo: 5 × `(delay 24, rate 24, shape 14)` + 5 × depth 64 (213 Intruders only).
Pan LFO: 3 × `(rate 48, shape 0)` + 3 × depth 24 (301 The Spy only).
Tuning (`0xD8`): signed byte, values 0/1/14 dominate; range observed -49..+26. 110 Force Your Way uses
124 of the 213 tuning events.

### 63.5.6 ADSR commands and their operand values (runtime envelope)

The bank document (docs/62 §9.6) establishes that a voice's envelope is the articulation's ADSR1/ADSR2
base, composed with instrument-region override bytes, and that the **ADSR commands override the bytes
and set the track's ADSR-gate bits**. So the ADSR command operands are the missing half of "which
envelope does a voice actually get", and they are census-ed in `ff8_adsr_commands.csv` /
`ff8_adsr_commands.json` (`scratch/ff8/seq/adsr_census.py`).

**[MEASURED]** 182 ADSR-family events in 25 songs (plus the 2 `ResetAdsr` events in 2 songs):

| command | operand values (events) |
|---|---|
| `0xB1` AdsrSustainRate | 64 ×56, 65 ×25, 57 ×18, 63 ×17, 66 ×12, 68 ×5, 67 ×2 |
| `0xAD` AdsrAttackRate | 32 ×14, 48 ×3, 31 ×3, 0 ×2, 37 ×1 |
| `0xAF` AdsrSustainLevel | 11 ×7, 0 ×5, 13 ×4 |
| `0xB2` AdsrReleaseRate | 14 ×3, 11 ×2, 12 ×1 |
| `0xAE` AdsrDecayRate | 4 ×1 |
| `0xB0` AdsrDecaySustain / `0xB7`/`0xBB`/`0xBF` modes | **0** |

The largest user is `102 Balamb Garden`: `AdsrSustainRate 63` ×17 tracks and `AdsrAttackRate 32` ×5
tracks — which the bank trace sees exactly as SPU ADSR2 sustain field `0x3F` and ADSR1 attack field
`0x20`. That confirms the composition order from the sequence side: **the sequence's ADSR operands are
what you hear, and they override the per-sample base**. Per-song detail is in the CSV/JSON (one row per
event with track and operands).

### 63.5.7 Per-song effects (extract)

The full 83 × 42 matrix is `ff8_effect_matrix.csv`. Songs that carry the "exotic" effects:

| Song | distinctive effects |
|---|---|
| 208 Unrest | **pitch slide (12)**, slur 8, vibrato 4, tuning 2, alias track |
| 213 Intruders | **tremolo (5+5)**, vibrato 16, slur 2, tuning 2 |
| 301 The Spy | **pan LFO (3+3)**, vibrato 8, drum 6 |
| 212a/212b Fithos | slur 76 events / 38 spans, D0/D1 reserved 20, pan_fade 1, tuning 1 |
| 104a/b Don't Be Afraid | slur 20, next-note-length 32, drum, program 26 |
| 105 The Winner | slur 17, ADSR reset 1, D0/D1 2 |
| 110 Force Your Way | tuning 124, slur 4, 27 tracks, vibrato 0 |
| 901 The Landing (Demo) | D0/D1 reserved 35, slur 4, ADSR reset 1, expression 72 |
| 401 Mods de Chocobo | **LoopBreak 2**, no slur/vibrato |

---

## 63.6 Channel allocation — evidence from the emulator

### 63.6.1 The allocation rule (from the driver code — docs/64)

**[READ-FROM-DATA]** The allocator was located by the driver-code track: priority is the **voice's live
ENVX** (the quietest voice wins), the **free list is lowest index first**, and **a track holds its voice
across notes until that voice is stolen**. Stealing picks the quietest voice, which is why release tails
matter. The trace work below was done to test what is observable of that rule, not to re-derive it.

### 63.6.2 The pressure that makes allocation mandatory

**[MEASURED]** `ff8_song_pass.csv` / `alloc_report.py`:

* Track counts per song: 1..32. **14 songs exceed 24 tracks**: 102 (26), 108 (30), 110 (27), 203 (32),
  206 (25), 214 (26), 303 (31), 313 (26), 317 (28), 402 (27), 406 (28), 407 (32), 409 (28), 412 (27).
  The SPU has 24 voices. So at least 14 songs *cannot* give every track a private voice.
* The traces show the consequence: songs use all 24 voices and up to 23-24 simultaneous active voices
  (ENVX > 0 or the core's `active` flag, 60 Hz snapshots):

| trace | tempo | key-on groups | voice activations | distinct voices | max simultaneous | alias copies |
|---|---|---|---|---|---|---|
| 203 Martial Law (32 tracks) | 26214 | 288 | 643 | **24** | **23** | - |
| 407 The Legendary Beast (32) | 22938 | 464 | 1,475 | **24** | **24** | - |
| 212a Fithos (25) | 24030 | 884 | 1,776 | 23 | 23 | 1 |
| 409 The Extreme (28) | 26214 | 250 | 584 | 17 | 13 | - |
| 110 Force Your Way (27) | 38229 | 551 | 1,816 | 20 | 19 | - |
| 102 Balamb Garden (26) | 18569 | 182 | 334 | **24** | 22 | - |
| 215 Wounded (17) | 17476 | 44 | 346 | **24** | 24 | **8** |
| 318b Tears of the Moon (Descent) (18) | 15729 | 227 | 374 | **24** | 24 | - |
| 301 The Spy (14) | 18569 | 354 | 573 | 10 | 10 | - |
| 905/906/907 chant (1 track each) | 18569 | 4-5 | 4-5 | **1** | **1** | - |
| 904 Bass Chant (2 tracks) | 18569 | 8 | 16 | **2** | **2** | - |

The two ends of that table are the strongest statements available:

* **[MEASURED]** In the four **one-track chant songs** (905 Male/Alto/Female Chant, 908 Choir Chant)
  every single note of the whole song keys on **voice 0**, and the 2-track 904 Bass Chant uses exactly
  voices **0 and 1** for all 8 notes. With no competition, a track keeps its voice for the whole song —
  the "track holds its voice" half of the rule.
* **[MEASURED]** At the other end, 32-track songs use all 24 voices and reach 23-24 simultaneously
  active voices; a voice's key-on counts in 203 range 6..85, and every voice is reused many times
  (per-voice tenure table in `ff8_alloc_report` output, voices 0..23 all active from ~0.1 s to the end).
  Equal voice *tenure* with sharply unequal key-on counts is what "assigned per note, not per part"
  looks like from the trace side.

### 63.6.3 Voice-per-part drift, steals, and what is only consistent

**[MEASURED]** Pan-signature experiment (`alloc_experiments.py a 102-balamb-60`): the driver writes
`VOLL`/`VOLR` at key-on from the track's volume and pan. Grouping key-ons by their L/R ratio and
following which voice serves each signature over time shows most signatures migrating across many
voices: e.g. 102's mid-pan signature is served by 149 key-ons spread over **16 different voices**,
while the extreme-left signature clusters on voices 0/1 (two parts that hold their voices because the
song has voice headroom). This is consistent with priority stealing but cannot be turned into a
track-id map without the articulation→pitch mapping.

**[MEASURED]** Steal candidates (`alloc_experiments.py c`): key-ons that land on a voice whose ENVX was
still nonzero in the previous 60 Hz snapshot: 12 in 203, 67 in 407, 1 in 409. These are the moments the
allocator took a voice that was still releasing — i.e. the quietest-ENVX rule in action. Examples in
407 at 45.1 s (voice 9, ENVX 5878), 47.6 s (voices 14/20/22/23), 48.1 s (voice 22).

**What is proven vs hypothesised.** Proven by trace: (a) all 24 voices are used; (b) more tracks than
voices exist and the hardware still sounds them; (c) unpressured tracks stay on one voice; (d) key-ons
land on releasing voices under pressure. Hypothesised (from code, not trace): the exact tie-break and
the release-tail window. The trace resolution (60 Hz, 16.7 ms) is too coarse to distinguish "quietest
ENVX" from "lowest index among quiet-enough"; the code reading in docs/64 is the authority for that.

### 63.6.4 Alias tracks sound twice (this is FF8's static layering)

**[MEASURED]** 11 songs contain tracks whose stream is a short program/pan setup followed by a backward
`FE 06` jump into an earlier track's stream (§63.7.4). Those tracks execute the target's notes as an
independent voice. The trace test: 215 Wounded has 17 tracks made of 9 unique streams + 8 alias copies,
and its unique-stream notes are 177. If the aliases are real voices, the trace must show about
177 × 17/9 = 334 activations: **[MEASURED] 346**. The 3.5 % excess is the initial group and frame
quantisation. So an alias track is a genuine second voice playing the same part, with its own program
and pan — FF8's replacement for FF7's `0xF4` overlay-voice opcode, implemented in the note stream
(not as a command).

---

## 63.7 Loops, jumps and the track graph

### 63.7.1 Loop opcodes

**[READ-FROM-DATA]** `0xC8 LoopStart` handler `0x8001D7EC`: pushes the stream pointer into
`track+0x04+layer*4`, clears the counter `track+0x70+layer*2`, saves the event counter, advances the loop
layer (4 deep). `0xC9 LoopUntil` handler `0x8001D83C`: reads count (0 => 256), increments the counter,
and on the final pass falls through (exit) instead of jumping back. `0xCA LoopAgain` exists
(handler `0x8001D9B8`) but is **never used in the retail set**; the song loop is always a backward
`FE 06` jump.

**[MEASURED]** 4,158 `LoopStart` / 4,157 `LoopUntil` events in 66 songs: every loop is closed except one
(901 The Landing track 20 starts a loop that runs into the track's final jump — legal for the driver
because loop state is per-track and the jump restarts the stream). Nested loops occur and are handled by
the execution walk (layer stack).

### 63.7.2 Jump encoding

**[READ-FROM-DATA] + [MEASURED]** `FE 06 Jump` is a signed 16-bit **little-endian** offset relative to
the address of the first operand byte (`0x8001C5D8`):

```
dest = (address_of_opcode + 2) + s16le(operand)
```

The decoder tested candidate encodings — {LE, BE} × {opcode address, opcode+2 (operand), after the
operands} — against every jump destination, testing each destination for membership in the song's set of
parsed event-start addresses (`scratch/ff8/seq/jump_verify.py`):

| op | endian | base | lands on a boundary | total |
|---|---|---|---|---|
| Jump | **LE** | **operand address (opcode+2)** | **1,253 / 1,253** | 1,253 |
| Jump | LE | after the operands | 1,019 | 1,253 |
| Jump | LE | opcode address | 1,005 | 1,253 |
| Jump | BE | any | 86-89 | 1,253 |
| LoopBreak | LE | any of the three | 2 / 2 | 2 |

So the convention is exact: **every one of the 1,255 jump-family destinations is the start address of a
parsed event**; forward jumps 66, backward jumps 1,189. `LoopBranch`/`LoopBreak` are the same shape with
a count byte first (base = opcode+3). The decoder's own `jump_report()` agrees: 1,255 boundary, 0 bad.

### 63.7.3 Song loop and length

**[MEASURED]** For the 62 songs whose tag declares a length and whose track 0 ends in a backward jump,
the song's natural length is `intro_ticks + n × loop_pass_ticks` integrated through the tempo map. With
`BPM = tempo / 218.4533` the predicted length agrees with the PSF `length` tag to:

* **median 0.18 %**, p90 4.6 %;
* 102 Balamb Garden: intro 98.82 s + 1×98.82 s = 197.6 s vs tag 198 s;
* 203 Martial Law: 104.0 + 104.0 = 208.0 vs 208; 213 Intruders 69.6+69.6 = 139.2 vs 139;
* 208 Unrest 68.6+68.6 = 137.1 vs 137.

This validates the delta table, the loop model, the tick→second conversion and the 48-PPQN assumption
together, on 62 songs. The outliers (p90 4.6 %, max larger on short songs like 904 Bass Chant where the
tag is shorter than one pass) are listed in `ff8_loops.csv`; they are tag-selection choices, not decode
failures.

**[MEASURED]** Loop structure is identical across the tracks of a song: in 102 all 26 tracks report the
same loop-jump tick (6,720) and the same target (tick 0); in 103 Blue Fields all tracks jump at tick
5,472 to tick 576. So the sequence is one musical timeline; per-track loops are only compilation
artifacts, and the song-level loop can be read off any track (track 0 is used by the tooling).

### 63.7.4 Alias tracks (cross-track stream sharing) — a new format feature

**[MEASURED]** 11 songs contain **26 alias tracks**: a tiny trailing track that sets a program and a pan
and then jumps backward into an earlier track's stream. Detection rule used (and re-runnable:
`ff8_alias_groups.csv`):

1. the track's total length is tiny (5-20 bytes) and every event in it is setup
   (`A1`/`FE 14`, `A3` Volume, `AA` Pan, occasionally one more), and
2. its last event is `FE 06` with a target address **before the track's own start**, and
3. that target is the start address of an event in an earlier track.

| Song | tracks | aliases | alias track → target track (target byte offset in sequence) |
|---|---|---|---|
| 215 Wounded | 17 | **8** | 9→0 (0x7A), 10→1 (0x94), 11→2 (0xC8), 12→3 (0xF5), 13→4 (0x124), 14→5 (0x164), 15→6 (0x198), 16→7 (0x1C5) — targets are the first Rest/Expression of each part |
| 307 Fisherman's Horizon | 17 | **7** | 10→0 (0x79), 11→1 (0xE8), 12→2 (0x133), 13→3 (0x172), 14→4 (0x219), 15→5 (0x2AC), 16→6 (0x37C) — targets are the target's ReverbOn |
| 406 The Castle | 28 | **5** | 23→0 (0x7A), 24→1 (0x17E), 25→2 (0x1E6), 26→3 (0x212), 27→4 (0x2C4) — targets are the target's FE 14 |
| 116 Waltz For the Moon | 23 | 3 | 20→3 (0x584), 21→4 (0x78B), 22→5 (0x9C2) |
| 902/903/917a/917b Celebration | 23 | 3 | 16→13, 17→14, 18→15 (part doubling of the last three parts; same payload in all four images) |
| 208 Unrest | 18 | 1 | 17→16 (0x71B) |
| 212a Fithos Lusec Wecos Vinosec | 23 | 1 | 22→21 (0x1CAB) |
| 212b Fithos Lusec Wecos Vinosec (Variation) | 23 | 1 | 22→21 (0x1D4E) |

The detection rule is mechanical and was applied to all 83 payloads: the alias track is short (5-20
bytes), all of its events are setup (`A1`/`FE 14`, `A3` Volume, `AA` Pan), its last event is `FE 06`
with a target *before* the track's own start, and that target is the start address of an event in an
earlier track. `ff8_alias_groups.csv` also contains the complementary forward-jump rows.

Interpretation: the alias track is a second, independently-programmed voice playing the same part —
a static doubling/layering. It is FF8's functional equivalent of FF7's `0xF4` overlay voice
(docs/10 §10.15), but expressed as track structure, not as an opcode. The trace confirms the doubling
(§63.6.4). Consequences for the plan: an FF8→FF7 conversion must materialise the aliased stream as a
separate FF7 track (or use `0xF4`); an FF7→FF8 conversion of an overlay-voice song can emit an alias
track instead of an opcode. The census counts alias targets once, so the per-song note counts in this
document are per *encoded* stream, not per audible note (215 Wounded sounds about 1.9× its 177 encoded
notes).

### 63.7.5 Forward jumps — the "no intro / variation / descent" variants

**[MEASURED]** Four songs contain forward jumps inside the tracks (207b 24, 212b 22, 318b 18, 401 2).
In 207b Galbadia Garden (No Intro), 212b Fithos (Variation) and 318b Tears of the Moon (Descent) the
pattern is the same in every track: a few setup events, then `FE 06` forward over the intro section to
the start of the loop body, while the old intro bytes remain as dead code before the target. These are
edits of the parent song (`207a`, `212a`, `318a`) made by the game's own tooling: the sequence data is
byte-identical up to the jump and the target lands exactly on an event boundary. The decoder's execution
pass takes the forward jump, which is why the per-song counts for these variants are lower than their
parents. 401 Mods de Chocobo's 2 forward jumps are `LoopBreak` targets, not intro skips.

---

## 63.8 Timing and tempo

### 63.8.1 The model

**[MEASURED] + [READ-FROM-DATA]**

* **PPQN = 48**. The driver's note-length arithmetic and PSF-SPU-Player's reported `ticksPerBeat=48`
  agree; the 62-song length check (§63.7.3) would not close to 0.18 % with any other value.
* **Delta table** at `0x800517D8`, 11 u16, identical to FF7:
  `192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4` ticks. Explicit-length notes (`0xF0..0xFD`) use their
  operand instead.
* **Tempo opcode** `FE 00` writes a LE u16 into the high half of the player's tempo word; the low half
  is the fractional accumulator. `BPM = tempo / 218.453333…` (FF7 uses `/ 214.998204…` — the "late"
  family constant, matching VGMTrans `getTempoInBPM` and PSF-SPU-Player's `psf1_tempo_bpm`).
  Equivalently `tickRate = tempo × 240 / 65536` Hz.
* **Corpus evidence for the 240 constant**: the retail tempo values are the exact fixed-point encodings
  of round BPMs under this formula — `0x4000`=16384 → 75 BPM (21 songs), `0x3BBC`=15292 → 70 BPM (21),
  `0x5555`=21845 → 100 BPM (16), `0x4444`=17476 → 80 (14), `0x3D71`=15729 → 72 (14), `0x4CCD`=19661 →
  90 (14), `0x3F26`=16166 → 74 (13), `0x5B05`=32331 → 148 (11), ... (74 distinct values, full list in
  `ff8_summary.json`). Sixteen values are round hex constants; under the 240 constant they are round
  BPMs. **[INFERRED]** the compiler computed tempo from musical BPM with this formula.
* **[MEASURED]** Two modulation rates in the driver are fixed and independent of song tempo: expression
  and volume fades write `VOLL/VOLR` at **80.0 Hz** (interval 551.25 frames = 44100/80, measured in 213
  and 212a, both different tempos), and vibrato pitch writes at **240.0 Hz** (interval 184 frames,
  measured in 102). 240 = 3×80. These are *effects-clock* measurements; the sequencer clock is a
  different, faster clock in the oracle (§63.8.2), so they are not evidence for the sequencer constant.
* **Time signature** `FE 15` two bytes (ticks/beat, beats/measure): `48,4` in 114 events, `48,6` ×13,
  `48,3` ×13, `48,1` ×8, ... `0,0` ×3. **Measure** `FE 16` u16.
* **Tempo fades** (`FE 01`) and volume fades (`FE 12`) are never used in the retail set; 243 tempo
  events across 83 songs are all instant `FE 00`. Tempo *changes* mid-song are common (240 events over
  83 songs; 410 The Successor has 29, 309 Where I Belong 24, 219 Ami 20) and the tick↔second conversion
  must be piecewise (the length check above integrates them).

### 63.8.2 Cross-check against the emulator — RESOLVED as a calibration factor

The apparent "240 vs 250" conflict is **settled as a property of the reference emulator's sequence
clock, not of the file's timing**. Three independent measurements, all re-runnable:

**(a) The oracle's absolute sequence clock is the 250-family.** A clean periodic song gives the
per-note period directly: 908 Choir Chant is a one-track drum pattern of adjacent 192-tick notes at
tempo 18569. `scratch/ff8/seq/tick_calibration.py` over all traced fixed-interval songs:

| trace | tempo | encoded tick delta | measured period | implied tick rate | 240-model | 250-model | err vs 240 | err vs 250 |
|---|---|---|---|---|---|---|---|---|
| 908 Choir Chant | 18569 | 192 | 2.7105 s (119,511 fr) | 70.68 Hz | 68.00 | 70.84 | +3.9 % | −0.2 % |
| 905 Male Chant | 18569 | 192 | 2.7023 s | 70.99 | 68.00 | 70.84 | +4.4 % | +0.2 % |
| 906 Alto Chant | 18569 | 192 | 2.7023 s | 70.99 | 68.00 | 70.84 | +4.4 % | +0.2 % |
| 907 Female Chant | 18569 | 192 | 2.7023 s | 70.99 | 68.00 | 70.84 | +4.4 % | +0.2 % |
| 904 Bass Chant | 18569 | 288 | 4.0715 s | 70.70 | 68.00 | 70.84 | +4.0 % | −0.2 % |
| 305 Drifting | 10923 | 48 | 1.1594 s | 41.39 | 40.00 | 41.67 | +3.5 % | −0.7 % |

Fixed-interval mean |error|: **240 = 4.10 %, 250 = 0.29 %** over 6 songs and 2 tempos.

**(b) The decisive direct measurement — where the song ends.** A fresh 55 s trace of 908
(`scratch/ff8/traces/908-long.jsonl`) contains the whole song, which ends at tick 3072 (last note onset
at tick 2880). Measured in the oracle:

| event | oracle (measured) | predicted @240 | predicted @250 |
|---|---|---|---|
| last key-on | **40.775 s** | 42.35 s | 40.65 s |
| last key-off | **43.496 s** | 45.18 s | 43.37 s |

The oracle reaches the end 0.3 % later than the 250 model and 3.8 % earlier than the 240 model. So the
oracle's *sequence* clock is the 250-family, i.e. it advances the driver ~4.17 % (= 250/240) faster than
the documented formula.

**(c) The PSF `length` tags are the 240-family, corpus-wide.** `scratch/ff8/seq/tag_compare.py` predicts
every song's length (`intro + n × loop-pass`, tempo-map integrated) under both constants and compares
with the tag:

| model | songs | median abs error | p90 |
|---|---|---|---|
| 240-family (`tempo×240/65536`) | 62 | **0.182 %** | 4.60 % |
| 250-family (`tempo×250/65536`) | 62 | **3.884 %** | 4.18 % |

Named checks: 908 predicts 45.18 s @240 / 43.37 s @250 vs tag **0:45**; 102 predicts 197.6 / 189.7 vs
tag **3:18** (198); 203 predicts 208.0 / 199.7 vs tag **3:28** (208). Under the 250-family every song is
uniformly ~4 % short, which is the signature of a *constant factor*, not of independent noise.

**(d) The calibration, verified.** The two families differ by exactly 250/240. Multiplying oracle
timestamps by 250/240 reproduces the 240-family predictions:

| check | oracle | ×250/240 | 240-model prediction | error |
|---|---|---|---|---|
| 908 last key-off | 43.496 s | 45.31 s | 45.18 s | +0.3 % |
| 102 loop period | 94.98 s | 98.94 s | 98.82 s | +0.1 % |
| 208 loop period | 65.91 s | 68.66 s | 68.57 s | +0.1 % |
| 213 loop period | 66.61 s | 69.39 s | 69.60 s | −0.3 % |

(The 110 and 203 loop-period autocorrelations were ambiguous — several strong peaks bracketing both
models — so they are excluded from the calibration fit, not from the census.)

**(e) The hardware timer itself is programmed at 240.000 Hz — the "which clock" half is settled
(2026-10-17, external pass, docs/66 §13).** The FF8 driver in the psflib sets up its own Root Counter 2:
`SetRCnt(RCntCNT2 = 0xF2000002, reload = 0x44E8 = 17640, flags = 0x1000)` at `0x80014CA0`, then
`StartRCnt`, `OpenEvent(0xF2000002, spec 2, mode 0x1000, handler 0x8001AD60)` and `EnableEvent`. The SDK
wrapper at `0x800473C4` writes through the image's hardware base pointers (`0x8005E960` = `0x1F801100`,
`0x8005E95C` = `0x1F801070`) and builds timer-2 `MODE = 0x258` = REPT | ZRET | **PSCL /8** | CMP-IRQ. The
handler measures `GetRCnt` deltas and corrects a wrap with `+0x44E8` (`0x8001B180`). Arithmetic:
`33,868,800 / 8 = 4,233,600 Hz; 4,233,600 / 17,640 = 240.000 Hz exactly`, so `BPM = tempo/218.4533333`
and `tickRate = tempo × 240 / 65536`. psx-spx independently documents timer 2 as the system clock with an
optional /8 prescaler and event class `F2000002h` as "root counter 2". **250 Hz is not even programmable
on this timer:** `4,233,600 / 250 = 16,934.4` (non-integer) and the /1 source would need 135,475.2
(> 0xFFFF); the image contains exactly two `0x44E8` constants (the reload and the wrap) and no timer setup
near 250. The 250-clock hypothesis is therefore **refuted**.

**What this means, and what it does not.** The file's intended timing is the 240-family model: the
retail tempo values are the exact fixed-point encodings of round BPMs under it (`0x4000` = 75 BPM,
`0x5555` = 100, `0x4444` = 80, `0x4CCD` = 90, ...), the PSF tags agree to 0.18 %, and the hardware timer
is now measured at exactly 240 Hz. **Relative** trace timing is valid; **absolute** trace timestamps need
the 250/240 factor. The one thing still open is *where the factor comes from* — it is no longer "which
clock":

1. ~~**The last 4.17 % (25/24)**~~ — **CLOSED (docs/64 §7.5):** the driver is exact-240 and the factor is
   the emulator shell. Argument trace of 102: raw tempo `18,569` added once per RCnt2 overflow, carry at
   exactly `0x10000`, scale byte `*(u8)0x8007286` = 0, driver tick rate **68.0004/s = 62,258 timer
   counts/tick** (the 240-model exactly). Emulator side: RCnt2 IRQs == timer callbacks exactly (no
   double dispatch), but the shell executes **1.040–1.042 CPU slices per emitted audio sample** (25/24 =
   1.04167) because of a render-block/frame accounting effect (735 slices/frame vs `SPUasync`'s 384-cycle
   accumulator; 4096 = 5·735+421), so the emulated CPU advances 25/24 per rendered audio second. The
   reference player's 70.85 ticks/s and 59,754 counts/tick are reproduced in the same harness once startup
   is excluded. **Consequence: never rescale FF8 tempo by 24/25; the raw tempo and the 240 Hz timer are the
   truth.** Residual ambiguity (not FF8-related): the exact 24-vs-25 spill arithmetic inside `SPUasync` was
   not decoded, only the net ratio.
2. **An internal inconsistency in the oracle** — explained by (1): the sequencer clock is sampled on the
   25/24-fast slice clock while the effect clocks are driven by the audio/SPU side, hence the 4.17 %
   difference within one trace. Not an FF8 property.
3. **Tag provenance is [UNVERIFIED]** (docs/66 §13.4): `FF8PSF/info.txt` credits Corlett/CathSith2 but
   no method statement exists, so the tags corroborate 240 and rule out a 250-based authoring clock
   without being independent proof. This no longer matters for the product rule: the hardware timer is
   read directly from the driver (240.000 Hz) and the driver's own conversion was measured exact-240.

**Product rule (recommended).** Decode, display and play using the 240-family model
(`BPM = tempo/218.453333`, `tickRate = tempo×240/65536`), because it is the file's intent, it matches
FF7's own model family, and it matches the tags. When comparing against PSF-SPU-Player traces, scale
oracle timestamps by **250/240**. If the player's audio ever has to match the oracle sample-for-sample,
make the constant a setting rather than hard-coding either value.

**[UNVERIFIED]** remaining timing details: the physical tick source (no timer/IRQ setup in the driver
image), how tempo changes interact with an in-flight tick, and whether `FE 15`/`FE 16` reset the tick
phase.

---

## 63.9 FF7 versus FF8 at the sequence level

This is the table the sequencer's conversion rules need. "Carries over" means byte-identical semantics.

### 63.9.1 Carries over unchanged

* The **note encoding** `0x00..0x83` = `pitch*11 + durationIdx`, ties `0x84..0x8E`, rests `0x8F..0x99`
  (§63.3).
* The **11-entry duration table** `192,96,48,24,12,6,3,32,16,8,4` — identical values (§63.8.1).
* The **`-2` note cut** and the tie/slur exemption (§63.3.2).
* **`0xA0..0xCF`**: End, ProgramChange, NextNoteLength, Volume, PitchSlide, Octave, OctaveUp/Down,
  Expression, ExpressionFade, Pan, PanFade, NoiseClock, the five ADSR rate/level commands, ResetAdsr,
  Vibrato, VibratoDepth, VibratoOff, AdsrAttackMode, Tremolo, TremoloDepth, TremoloOff, AdsrSustainMode,
  PanLfo, PanLfoDepth, PanLfoOff, AdsrReleaseMode, Transpose, TransposeRel, ReverbOn/Off, NoiseOn/Off,
  PitchModOn/Off, LoopStart, LoopUntil, LoopAgain, ResetVoiceEffects, SlurOn, SlurOff, NoiseOnDelay,
  NoiseDelayToggle — same opcode, same operands, same meaning. **This is the user's "FF8 is FF7 plus
  extras" hypothesis, confirmed at the opcode-table level** (the driver's length table at `0x800516F8`
  agrees with FF7's operand widths entry by entry).
* **Ties/rests/slur as separate mechanisms**, `LoopStart/LoopUntil` with count (0 => 256), the song
  loop as a backward jump, 48 PPQN, and the general "commands execute until a timed event" model.

### 63.9.2 Differs

| Dimension | FF7 (`VERSION_1_0`) | FF8 (`VERSION_3_1`) |
|---|---|---|
| sequence header | `0x14` bytes | `0x40` bytes (id, size, reverb type, sample-set id, track mask, instrument/drum pointers) |
| track pointer table | at `+0x14`, `+2` bias | at `+0x40`, no bias |
| note lengths | table only | table **plus `0xF0..0xFD` explicit-length notes/ties/rests** |
| global commands | top-level `0xE8..0xFF` | moved into the **`0xFE` sub-opcode space** (`FE 00` Tempo, `FE 06` Jump, `FE 14` program, `FE 15/16` meter) |
| command block | `0xA0..0xFF` | `0xA0..0xDF` only; `0xE0` one extra flag command; `0xE1..0xFF` generic end |
| instrument model | one articulation per program | 16-slot bank of key-split region lists (`FE 14`) **plus** direct articulation selection (`A1`, §63.4.3) |
| track count | max 24 (one voice per track) | **up to 32**, dynamic allocation over 24 voices |
| voice layering | `0xF4 OverlayVoiceOn` opcode | **alias tracks** (§63.7.4) and layered programs |
| drum kit | program 127 region list | 128-record kit pointed to by `seq+0x34`, `FE 04/05` |
| tempo constant | `/214.998204` | `/218.453333` |
| text/length model | note+nothing else | plus per-note expression fades and tuning |

### 63.9.3 New in FF8 (no FF7 equivalent)

`0xD0..0xE0` (all of it: four no-op/reserved slots, pitch side-chain on/off `D4..D7`, tuning `D8/D9`,
portamento `DA/DB`, `DC`, the three length-byte fades `DD/DE/DF`, `E0`), and `0xFE` sub-opcodes
`00..03, 06..19, 1C` (tempo, tempo/reverb/meter commands, jumps, loop branch/break, program-no-attack,
key-split program change, reserved-voice allocation, per-note expression fade).

### 63.9.4 Removed in FF8 (FF7 opcodes with no FF8 meaning)

`0xE8..0xFF` as *top-level* bytes do not exist (they are the `0xFE` space / notes-with-length / end);
`0xF4` overlay-voice is replaced by alias tracks. Everything in `0xA0..0xDF` survives.

### 63.9.5 Conversion rule sheet (sequence level)

1. FF7→FF8 is **mostly a re-address**: remap header and track pointers, translate `0xE8..0xFF` commands
   to their `FE` sub-opcodes, translate `0xF0..0xFD`-style notes never occur in FF7, use `0xFE 14` or
   `A1` for programs, and translate `0xF4` overlay voices into alias tracks (or keep two tracks).
2. FF8→FF7 must: drop `D0/D1/CD` no-ops and `E0`; drop `DD/DE/DF` (unused anyway); drop `0xFE 1C`;
   expand explicit-length notes (`0xF0..0xFB` → compact notes if the length is one of the 11 table
   values, otherwise `0xA2 NextNoteLength` + note, or split with ties) and `0xFC/0xFD` → ties/rests with
   tie/rest chains; materialise alias tracks as extra tracks or as `0xF4`; because track count can be
   32 > 24 and FF7 has one voice per track, **a >24-track FF8 song cannot be represented faithfully in
   FF7** and the conversion must merge/prioritise tracks (this is the user's point 5).
3. The **effect mapping** is nearly free: `A3/A8/AA/A9/AB/A4/B4/B5/B8/B9/BC/BD/C2/C3/D8..` all have FF7
   counterparts (`0xA3,0xA8,0xAA,0xA9,0xAB,0xA4,0xB4,0xB5,0xB8,0xB9,0xBC,0xBD,0xC2,0xC3,0xD8`);
   only `D0/D1/CD/DA/DB/DC/DD/DE/DF/E0/FE-space` need decisions, and almost all of those are unused in
   the retail set.

---

## 63.10 Dynamic verification of the opcode readings

Each trace is PSF-SPU-Player's own core (`tools/psf_trace.ps1`, JSONL: `w` register writes, `v` 60 Hz
voice snapshots). Analysis: `scratch/ff8/seq/analyze_trace.py`, `alloc_report.py`,
`alloc_experiments.py`. Traces in `scratch/ff8/traces/`.

### 63.10.1 Pitch slide (`0xA4`) — confirmed, 208 Unrest

**[MEASURED]** `2f` slides in the sequence at 12 events. In the trace, voice 0 at 49.90-50.03 s shows a
monotonic descending pitch ramp: `3996, 4000, 3893, 3787, 3681, 3574, 3468, 3461, 3355` — steps of
about 106 pitch units at 735-frame (16.7 ms) intervals. Voice 1 shows the same shape in parallel; voice
3 shows an ascending ramp at 44.5 s (`4043, 4102, 4162, 4221, 4281`). The A4 operand pairs in that song
are (length 4-6 ticks, −1..−5 semitones) and the direction/step size match what the opcode says.
**Verdict: opcode reading confirmed.** (The singer of the effect is the pitch register, not volume.)

### 63.10.2 Tremolo (`0xB8`/`0xB9`) — confirmed, 213 Intruders

**[MEASURED]** 213 has 5 `(delay 24, rate 24, shape 14)` + 5 depth-64 events and nothing else unusual.
The trace's `VOLL` writes on voices 1..6 number 286..609 in 60 s at a dominant **551-frame = 80 Hz**
interval with alternating values (the volume LFO), plus 3,989/4,517-frame clusters (the tremolo delay
and re-scheduling). 213's tempo is 21845 → 80.0 ticks/s under the model, so the tremolo is updating once
per tick. `VID` no other song shows this volume-LFO signature. **Verdict: opcode pair confirmed as a
per-tick volume LFO; one song only.**

### 63.10.3 Pan LFO (`0xBC`/`0xBD`) — confirmed, 301 The Spy

**[MEASURED]** 301 has 3 `(rate 48, shape 0)` + 3 depth-24 events. Its trace is the only one with
`VOLL` and `VOLR` writing **at different rates per voice** (voice 0: 265 writes at 7403/7404-frame
intervals; voice 2: 735/551-frame intervals), i.e. the left/right balance is being modulated rather
than the level. No other trace in the set shows this. **Verdict: opcode pair confirmed as a pan
modulator; one song only.**

### 63.10.4 Vibrato (`0xB4`/`0xB5`) — confirmed as pitch modulation, update rate measured

**[MEASURED]** 102 voice 1: 2,785 `PITCH` writes over 60 s, dominant interval **184 frames (240 Hz)**,
values slowly oscillating (e.g. voice 3 in 208: 2000/2013 alternating every ~4,000 frames). The
formula: vibrato depth 15 with shape 6 on a 240 Hz-updated LFO. **Verdict: vibrato is a real
pitch-register LFO; the driver updates it from the effects clock (240 Hz), not from the sequencer tick.
The rate operand's unit is not yet established [UNVERIFIED].**

### 63.10.5 Slur (`0xCC`) — confirmed by the note-cut mechanism, not by simple counting

**[MEASURED]** FF8's slur cannot be tested by A/B-patching `CD` (it is a no-op) and counting key-ons the
way docs/10 §10.5.3 did for FF7. What the trace shows for 212a Fithos (407 notes in driver-effective
slur spans): voice 7 has 1,132 `VOLL` writes (the fade engine) and voices 4/5/7/8 have much more pitch
traffic than their note counts, consistent with notes being bent/held rather than re-attacked. A
dedicated slur A/B for FF8 would have to rewrite a *stream region* (replace `CC` with a no-op and keep
byte offsets), which is not safe — the opcode has no operand, but inserting a rest changes timing. What
**is** proven is the mechanism: the cut is suppressed while `track+0x9A` bit 0 is set, and the flag is
cleared at the next rest (§63.5.3). **Verdict: slur reading confirmed by code + span statistics; the
audible A/B is [UNVERIFIED] for FF8** (and unnecessary for the importer, which only needs the length
rule).

### 63.10.6 Note cut (`duration-2`) — not directly measurable at 60 Hz

**[MEASURED]** The trace's voice snapshots are 60 Hz; a 2-tick cut at 70-140 ticks/s is 14-28 ms
(0.8-1.7 snapshots), below the resolution of key-on/key-off pairing through group key-off masks. The cut
therefore rests on the driver code (§63.3.2, `0x8001BC60: addiu v0,v0,-2`) and on the FF7 precedent,
not on this trace. **[UNVERIFIED]** at the audio level for FF8.

### 63.10.7 Reverb — header type Hall everywhere, commands present, DSP not verified

**[MEASURED]** Every song's sequence header says reverb type 4 (Hall), and every song issues `C2
ReverbOn` (1,278 events), with 134 `FE 02 ReverbDepth` and 6 `C3 ReverbOff`. The trace shows the
driver's global writes to the reverb area (work-area base, SPU control) but the preset/coefficient
programming was not captured (the same limitation docs/10 §10.6 records for FF7). **Verdict: command
usage confirmed; wet/dry mapping remains [UNVERIFIED].**

---

## 63.11 Closed/open ledger

### 63.11.1 Closed by this document (with the evidence)

| # | Question | Resolution | Evidence |
|---|---|---|---|
| C-01 | Is FF8's note encoding FF7's? | **Yes**, `0x00..0x83` notes (0x83 = B/idx 10), `0x84..0x8E` ties, `0x8F..0x99` rests; plus FF8's explicit-length `0xF0..0xFD` (notes / tie / rest) | §63.3, zero-unknown byte-coverage census |
| C-02 | Operand map and event sizes for every opcode | **Fully mapped**: 898,564-byte corpus parses with 0 unknowns; decoder sizes equal the driver's own length tables for every non-special opcode | §63.2, `driver_tables.py` |
| C-03 | Jump offset convention | **LE s16 relative to the operand address**; all 1,255 jump-family destinations land on parsed event starts | §63.7.2, `jump_verify.py` |
| C-04 | U-13 alias census | **26 alias tracks in 11 songs**, exact groups and target offsets tabulated; detection rule stated; forward-jump variants catalogued | §63.7.4/§63.7.5, `ff8_alias_groups.csv` |
| C-05 | U-21 slur closure | **Not CC..CD**: `CD` is a `jr $ra` no-op; the lookahead helper clears `track+0x9A` bits 0/2 when the next note-like event is a REST, so the audible span is CC .. next rest (1,572 notes vs 629 for encoded markers) | §63.5.3, `slur_census.py` |
| C-06 | U-22 direct-art threshold | **No value threshold exists**: A1/FE 0A always resolve to an art id (mappers identity in this corpus; gate flags dormant), FE 14 is the bank slot. Operand sets extracted per song | §63.4.3, `ff8_program_operands.csv`, `ff8_articulation_usage.csv` |
| C-07 | U-15 table comparison | Duration table identical to FF7; pitch table standard; LFO forms 1..12 identical to the project's FF7 `FORM_01..0C`; forms 0/13/14/15 are FF8-only (0 and 14 are used) | §63.4.6 |
| C-08 | U-23 tick calibration | **FULLY CLOSED.** Hardware timer **240.000 Hz** (driver programs RCnt2 with reload 0x44E8 and PSCL /8; psx-spx confirms; 250 is not programmable). Driver conversion exact-240 (argument trace: raw tempo added once per overflow, carry 0x10000, no scaling; 68.0004 ticks/s = 62,258 counts/tick). File intent + tags = 240-family (median tag error 0.18 %). The oracle's 4.17 % fast sequence clock is an **emulator shell artifact** (1.040–1.042 CPU slices per emitted sample = 25/24; RCnt2 IRQs == callbacks, so no HLE double dispatch). Calibration for trace comparison = oracle × 250/240; never rescale the product. | §63.8.2(e), docs/64 §7.5, docs/66 §13, `tick_calibration.py`, `tag_compare.py` |
| C-09 | Do the effect opcodes do what their names say? | Pitch slide (208 Unrest), tremolo (213), pan LFO (301), vibrato (39 songs) all confirmed in traces; noise/pitch-mod/portamento unused in the retail set; `D0/D1/CD` are no-ops but **`FE 1A/1B` is a real legato switch that no retail sequence uses** (driver closeout) | §63.5, §63.10, docs/64 §6.11 |
| C-10 | Which songs use which effects | **Per-song 83 × 42 matrix** produced; exact song lists for slide/tremolo/pan-LFO/slur/vibrato | `ff8_effect_matrix.csv`, §63.5 |
| C-11 | Is the allocator mandatory? | **Yes**: 14 songs have 25-32 tracks vs 24 voices; traces show 23-24 simultaneous active voices and all 24 voices used | §63.6.2 |
| C-12 | Alias tracks are real voices | 215 Wounded: 346 trace activations vs 334 predicted by 17 tracks / 9 unique streams | §63.6.4 |
| C-13 | ADSR command usage | 182 events / 25 songs with operand values; 102's `B1=63`/`AD=32` match the oracle's ADSR2 `0x3F`/ADSR1 `0x20` | §63.5.6, `ff8_adsr_commands.csv` |

### 63.11.2 Still open (and how to close each)

| # | Question | Why it is open | What would close it |
|---|---|---|---|
| O-01 | ~~Whether the retail PS1 hardware runs the sequence at 240 or 250~~ | **CLOSED (docs/66 §13):** the driver programs RCnt2 itself at reload 0x44E8 with PSCL /8 = **240.000 Hz exactly**; 250 is not representable on that timer. The hardware clock question is answered | docs/66 §13.2 + psx-spx S23/S24 |
| O-02b | ~~Where the remaining 25/24 tick advance lives~~ | **CLOSED (docs/64 §7.5):** driver-side exact-240 (62,258 counts/tick measured); the 25/24 is the emulator shell (1.040–1.042 CPU slices per emitted sample; RCnt2 IRQs equal callbacks, so no HLE double dispatch). The exact 24-vs-25 spill arithmetic inside `SPUasync` is the only residual, and it is emulator-side | docs/64 §7.5 |
| O-02 | Why the oracle's effect clock (240/80 Hz) is not scaled while its sequence clock is 4.17 % fast | Internal inconsistency within one trace; the tick source is host-side (no timer/IRQ programming in the driver image) | PSF-SPU-Player's AKAO/CPU scheduler source, or a stepping debugger run |
| O-03 | Modulator rate and shape units | Shape waveforms are now known (C-07) but the rate operand's unit (1, 12, 24, 30, 32) and the depth scale are not converted to Hz/cents | trace a single note with a known `B4` setup and measure the PITCH period/amplitude; or read the vibrato handler's accumulator code |
| O-04 | Vibrato persistence / reset point | No `VibratoOff`, only three depth-0 events; the driver keeps it as track state | A/B a stream with two notes after a vibrato setup and check whether the second note re-attacks with vibrato already applied |
| O-05 | ~~`0xDD/0xDE/0xDF` depth-fade vs rate-fade~~ | **CLOSED (driver closeout)**: they are **depth** fades — `DD` writes `track+0xAA` (vibrato raw depth), `DE` writes `+0xBC` (tremolo), `DF` writes `+0xCA` (pan-LFO); the rate fields `+0xA2/+0xB6/+0xC4` are untouched | docs/64 §6.4; corrects this row's earlier "rate fades" wording |
| O-06 | `FE 12 VolumeFade` operand count | Scanner-special in the driver length table and unused | a synthetic stream exercising it in the oracle |
| O-07 | ~~`FE 1C` meaning~~ | **CLOSED**: per-pitch-class key-adjust window — `player+0x38 = 0x80051824 + operand` (raw byte offset), note start adds `(s8)*(window + key%12)` to the key. Retail operands 2/9/11. `FE 07` compares a different word (`player+0x60`), not `+0x38` | docs/64 §8.5/§6.3 |
| O-08 | ~~`FE 0B/0C/0E/0F/1A/1B` semantics~~ | **CLOSED**: `0B` = SE/extra-voice trigger (two u16 relative targets, context `0x80074EE8`, `0x80017AAC`); `0C`/`0D` reserved no-ops; `0E`/`0F` set/fade secondary volume `+0xDE`; `1A`/`1B` = **legato on/off** (cut suppression, `track+0x30` bit 0x40) | docs/64 §6.5-§6.11 |
| O-09 | ~~Allocator tie-break and release-tail window~~ | **CLOSED**: free iff priority exactly 0; free scan takes the lowest index; steal takes the **strictly smallest signed priority**, lowest index on ties; `0x7FFF` (active) voices are never stolen; priority = live ENVX | docs/64 §5.7 |
| O-10 | Alias-track musical intent | Confirmed the target sounds twice; whether every alias song intends doubling vs unison-thickening is inferred | listening test / bank comparison of the alias programs |
| O-11 | `0xE0` musical purpose | Sets `track+0x10000` flag; unused; the flag's consumer is still unidentified | docs/64 §11.2 |

### 63.11.3 Post-census closeout (driver code map, 2026-10-17)

The driver-code track's final pass closed the remaining semantics rows and corrected two statements this
document made from the sequence side alone: `DD/DE/DF` are **depth** fades (not rate fades) and legato exists
as `FE 1A`/`1B` even though no retail sequence emits it. Closed here: O-05, O-07, O-08, O-09. Still genuinely
open: ~~**O-01**~~ and ~~**O-02b / O-02**~~ are both **closed** (hardware timer 240.000 Hz, docs/66 §13; the
25/24 is the emulator shell's slice rate, docs/64 §7.5). Still open and genuinely unrelated to timing:
O-03/O-04 (vibrato rate units/persistence), O-06 (`FE 12` operand count), O-10 (alias intent), O-11 (`E0`
flag consumer). None blocks the decoder, the importer, or Phase 1.

---

## 63.12 How to reproduce everything

All commands assume the repo root, and `$py` is the bundled Python
(`C:\Users\I'm Mat Man\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe`).

```powershell
# 1. decode every image and check zero unknowns / full byte coverage
& $py scratch\ff8\seq\ff8seq.py census

# 2. per-song pass table, opcode catalogue, effect matrix, loops, tempo, alias groups
& $py scratch\ff8\seq\analyze2.py

# 3. raw opcode/value survey + effect matrix with per-song columns
& $py scratch\ff8\seq\analyze.py

# 4. corrected slur spans + reserved-opcode counts
& $py scratch\ff8\seq\slur_census.py

# 4b. ADSR command operands per song
& $py scratch\ff8\seq\adsr_census.py

# 5. direct-articulation usage (A1 / FE 0A / FE 14 / drum kit union) + U-22 operand histogram
& $py scratch\ff8\seq\art_refs.py

# 5b. U-23 tick calibration: fixed-interval songs, loop periods, deadline test, tag comparison
& $py scratch\ff8\seq\tick_calibration.py
& $py scratch\ff8\seq\tag_compare.py

# 5c. jump-encoding candidates against every parsed event start
& $py scratch\ff8\seq\jump_verify.py

# 6. dynamic traces (writes + 60 Hz voice snapshots); ~1-3 s wall per song second
.\scratch\ff8\seq\run_traces.ps1

# 7. trace analyses
& $py scratch\ff8\seq\analyze_trace.py 213-intruders
& $py scratch\ff8\seq\alloc_report.py
& $py scratch\ff8\seq\alloc_experiments.py a 102-balamb-60
& $py scratch\ff8\seq\alloc_experiments.py b 203-martial-law
& $py scratch\ff8\seq\alloc_experiments.py c 407-legendary-beast
& $py scratch\ff8\seq\timing_check.py
```

## 63.13 Artifacts and script index

| File | Contents |
|---|---|
| `scratch/ff8/seq/psf8.py` | PSF/PS-X EXE loading, sequence header and track-pointer parsing |
| `scratch/ff8/seq/ff8seq.py` | **the decoder**: structural + execution passes, opcode tables, jump analysis, CLI |
| `scratch/ff8/seq/driver_tables.py` | reads the driver's own dispatch/length tables from `ff8.bin` and cross-checks the decoder |
| `scratch/ff8/seq/analyze.py` | first-cut census: opcode totals, effect matrix, value survey |
| `scratch/ff8/seq/analyze2.py` | per-song pass table, opcode catalogue, effect top list, loop/tempo/alias CSVs, summary JSON |
| `scratch/ff8/seq/slur_census.py` | corrected slur spans (CC..rest), D0/D1/CD no-op counts |
| `scratch/ff8/seq/adsr_census.py` | ADSR command operands per song (the runtime-envelope half) |
| `scratch/ff8/seq/art_refs.py` | articulation usage: A1 direct arts vs instrument-bank/drum references |
| `scratch/ff8/seq/walk_v1.py`, `census1.py`, `tails.py`, `jumpbase.py`, `jumpbase2.py` | the iteration history for the note-encoding and jump-base questions (kept for the record) |
| `scratch/ff8/seq/analyze_trace.py` | per-trace effect signatures (pitch ramps, LFO runs, volume writes) |
| `scratch/ff8/seq/alloc_report.py`, `alloc_experiments.py` | channel-allocation tables and the pan/tenure/steal experiments |
| `scratch/ff8/seq/timing_check.py` | decoder timeline vs trace key-on instants |
| `scratch/ff8/seq/tick_calibration.py` | U-23: fixed-interval and loop-period measurement against both tick models |
| `scratch/ff8/seq/tag_compare.py` | U-23: all-corpus PSF length-tag comparison under both tick models |
| `scratch/ff8/seq/jump_verify.py` | jump-encoding candidates scored against every parsed event start |
| `scratch/ff8/seq/mdis.py` | MIPS disassembler helper for the driver image |
| `scratch/ff8/seq/ff8_song_pass.csv` | per-song decode validation (all PASS) |
| `scratch/ff8/seq/ff8_opcode_catalogue.csv`, `ff8_opcode_table.json` | the machine-readable opcode catalogue |
| `scratch/ff8/seq/ff8_effect_matrix.csv`, `ff8_effect_top.csv`, `ff8_effect_totals.csv` | effect census |
| `scratch/ff8/seq/ff8_loops.csv`, `ff8_tempo.csv`, `ff8_alias_groups.csv`, `ff8_pitch_slides.csv` | structure tables |
| `scratch/ff8/seq/ff8_slur_spans_corrected.csv`, `ff8_slur_legato_raw.csv` | slur/no-op evidence |
| `scratch/ff8/seq/ff8_adsr_commands.csv`, `ff8_adsr_commands.json` | ADSR command operands per song/track |
| `scratch/ff8/seq/ff8_articulation_usage.csv`, `ff8_program_operands.csv`, `ff8_articulation_usage.json` | direct-articulation vs bank references; U-22 rule and per-song operand lists |
| `scratch/ff8/seq/ff8_tick_calibration.csv/.json`, `ff8_tag_compare.csv`, `ff8_jump_verify.json` | U-23/U-15/jump evidence tables |
| `scratch/ff8/seq/ff8_summary.json`, `ff8_value_survey.json`, `ff8_trace_alloc_summary.json` | headline numbers and operand surveys |
| `scratch/ff8/traces/*.jsonl` | PSF-SPU-Player traces (register writes + 60 Hz voice snapshots; incl. `908-long.jsonl` for the U-23 end-time test) |

### 63.13.1 Decoder iterations (what was wrong and how it was caught)

Kept because these are the traps a second implementer will hit:

1. **Jump base.** First assumption (relative to the event start) put every loop target mid-event.
   Testing all {LE,BE} × {event, event+2, operand, after-operand} against all 1,253 jump destinations
   gave a clean winner: LE relative to the operand address (§63.7.2).
2. **`0xFC/0xFD`.** Read as notes 12/13 (VGMTrans's formula taken at face value) they produced 10,124
   "high C/C#". The driver's executor classifies the resulting `noteByte` 132/143 as tie/rest; with that
   reading the byte accounting closes exactly (§63.3.1).
3. **Track limits.** Track streams are not always in file order: in 902/903/917 the last track pointer
   is after the drum-kit pointer. Track limits must come from the sorted set of all track starts, not
   from the next table entry.
4. **Sequence extent.** For songs with no instrument pointer (e.g. 308 Odeka ke Chocobo) the extent is
   `seq + size` from the header, followed by 4 zero bytes of alignment; the data end must be
   `min(instrument pointer, drum pointer, seq+size)`.
5. **Dead code after the final jump.** Every track ends with a backward jump, often followed by old
   tail bytes and `0xFF` filler. A linear (structural) parse must keep going after the jump to prove
   byte coverage; the execution pass must stop there. Counting events without that distinction gives
   slightly different totals for the variant songs — both numbers are in this document's tables.
6. **Merged images.** 902/903/917a/917b put the song descriptor at `0x80100000`, not at the PS-X EXE
   text start; the loader must find the sequence by AKAO signature and header validation rather than by
   a fixed offset.

---

## 63.14 Cross-references

* docs/10 — the FF7 AKAO driver reference; §10.2 note encoding, §10.3 opcode table, §10.4 modulators,
  §10.5 slur/legato, §10.6 reverb, §10.15 overlay voices (the FF7 counterpart of §63.7.4).
* docs/61 — FF8 container, overlay layout, instrument bank, articulation table, pitch/ADSR composition.
* docs/62 — FF8 bank/sample census (the other half of "which samples does a song use").
* docs/64 — driver code map (allocator, handlers).
* docs/65 — implementation plan (uses §63.9 conversion sheet and §63.4/§63.5 census).
* docs/66 — external references (PSF spec, VGMTrans, PeOPS, psf2).
