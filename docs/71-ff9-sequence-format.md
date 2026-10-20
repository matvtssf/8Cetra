# 71 — The FF9 sequence language (AKAO VERSION_3_2) and the corpus census

**Status:** measured over all **108** documents. The decode below walks **1,696/1,696 tracks to a proper
terminator** with zero unknown opcodes and zero overruns; the census numbers are the corpus's own.

Sources of truth, in order: the FF9 driver's own scanner (`docs/70` §2), the reconstructed length table
(§3), and the observed streams. Where FF9 reuses the FF8/FF7 language the shared tables are cited from
`docs/63`; where V3_2 differs, the difference is called out and counted.

---

## 1. The sequence block

The sequence block at VMA `0x80100000` (`docs/69` §2) is a `0x40`-byte header, then per-track streams,
then an optional 16-slot instrument set and an optional drum kit. `blockSize` at `+0x06` bounds it:
`seq + 4 + blockSize` is the end (the `+4` covers the magic; measured against the drum/instrument data in
all 108 documents).

### 1.1 Header layout (verified for all 108)

| Offset | Size | Meaning | Measured range |
|---|---|---|---|
| `+0x00` | 4 | `AKAO` magic | all 108 |
| `+0x04` | u16 | sequence id | 1 … 123 |
| `+0x06` | u16 | block size | 736 … 23,568 |
| `+0x08` | u16 | reverb type | **4 on all 108** |
| `+0x20` | u32 | track mask (one bit per hardware track) | 2 … 32 bits set |
| `+0x30` | u32 | instrument-set offset, relative to `seq+0x30` | always non-zero |
| `+0x34` | u32 | drum-kit offset, relative to `seq+0x34` | 0 in 35 songs, non-zero in 73 |
| `+0x40` | u16 × n | track pointer table, one entry per set mask bit, bit order; **target = slot + value** | — |

The preliminary probe's offsets were correct. Two corrections to the preliminary notes:
**`+0x04`'s range is 1..123** (not 1..102), and **`+0x34` is zero in 35 documents** (73 carry a kit —
same count as the drum-pointer census in `docs/72`).

### 1.2 Track counts

| Tracks | Songs |
|---|---|
| 2 | 2 |
| 4–8 | 22 |
| 9–16 | 42 |
| 17–24 | 19 |
| 25–32 | 23 |

**14 songs exceed 24 tracks** (one mask is `0xFFFFFFFF`, 32 tracks). The PS1 has 24 voices and FF9
allocates dynamically; the static FF7-shaped conversion has one voice per track, so these 14 songs need
the merge-with-handoff-resets algorithm the FF8 round built (`docs/68` §4). This is expected, not a
defect: getting the music to sound is the round's goal, and dynamic allocation is a separate design round
(`docs/75` §9).

## 2. Note and rest encoding (inherited from FF7/FF8; no V3_2 change observed)

| Range | Meaning | Length |
|---|---|---|
| `0x00..0x83` | note: `pitchClass = op / 11`, `durationIndex = op % 11` | 1 |
| `0x84..0x8E` | tie: `durationIndex = (op-0x84) % 11` | 1 |
| `0x8F..0x99` | rest: `durationIndex = (op-0x8F) % 11` | 1 |
| `0x9A..0x9F` | **invalid** — never appears in a correctly-aligned corpus stream | 1 |
| `0xF0..0xFB` | note with explicit length byte: `pitchClass = op-0xF0`, next byte is the tick count (`0` = 256) | 2 |
| `0xFC` | tie with explicit length | 2 |
| `0xFD` | rest with explicit length | 2 |

The delta table is FF7/FF8's 11-entry `u16` table, byte-identical in the FF8 image and in the FF9
snapshot union: `{192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4}` ticks, 48 ticks per beat (`docs/63` §4.1).
A written span longer than the explicit form's 256 ticks — or a tie/rest — is encoded as the normal
target form: a note/rest byte (or the largest delta-table value when that costs no extra event) followed
by **chained `0xFC` / `0xFD` explicit-length events** whose tick bytes sum to the span exactly. That is
how a long held note travels; it is not a format limit (measured on the corpus's explicit forms below),
and since 2026-10-20 the FF7→V3 mapper expands long spans this way instead of dropping them (docs/107
§6.2).
Measured corpus counts (track streams, forward jumps followed, each track walked to its end): **81,570
note events**, **54,936 tie events**, **64,339 rest events** (the explicit-length forms `0xF0..0xFD` are a
large share of those: the corpus relies on them heavily), 97,878 command events, 4,643 `FE` events,
5,345 `C8` loop starts, 1,588 backward jumps.

## 3. The length table (reconstruction, and why)

`docs/69` §5 and `docs/70` §2.1: the per-document bytes at `0x8006F374` are the *live* table pruned to
the song's own opcodes. The union of all 108 copies equals the FF8 static table for `0xA0..0xE0`, and
V3_2 adds five entries. The importer carries exactly this:

| Opcode | Length (bytes incl. opcode) |
|---|---|
| `0xA0` | **1 — end of track** (not a length-table entry: 0 in the table, and the FF8 walker treats it as `End`; FF9 tracks use it 102 times as their terminator) |
| `0xA1` | 2 (one art id) |
| `0xA2` | 2 |
| `0xA3` | 2 |
| `0xA4` | 3 |
| `0xA5` | 2 (`octave` absolute) |
| `0xA6` | 1 (octave +1) |
| `0xA7` | 1 (octave −1) |
| `0xA8` | 2 |
| `0xA9` | 3 |
| `0xAA` | 2 |
| `0xAB` | 3 |
| `0xAC..0xAF` | 2 |
| `0xB0` | 3 |
| `0xB1..0xB3` | 2, 2, 1 |
| `0xB4` | 4 |
| `0xB5..0xB7` | 2, 1, 2 |
| `0xB8` | 4 |
| `0xB9..0xBB` | 2, 1, 2 |
| `0xBC` | 3 |
| `0xBD..0xBF` | 2, 1, 2 |
| `0xC0`, `0xC1` | 2 (transpose / transpose-relative, signed byte) |
| `0xC2..0xC7` | 1 |
| `0xC8` | 1 (loop start) |
| `0xC9` | **2 (loop count byte)** — dispatch entry, width from the handler (`0xC9 <count>`) |
| `0xCA` | **1** (loop again) |
| `0xCB` | **1** (reset voice effects) |
| `0xCC` | 1 (slur on) |
| `0xCD` | **1** (slur off; a no-op in FF8's driver, present in FF9's table as a dispatch entry) |
| `0xCE`, `0xCF` | 2 |
| `0xD0`, `0xD1` | 1 |
| `0xD2`, `0xD3` | 2 |
| `0xD4..0xD7` | 1 |
| `0xD8`, `0xD9`, `0xDA` | 2 |
| `0xDB` | **1** (dispatch entry) |
| `0xDC..0xDF` | 3 |
| `0xE0` | 1 |
| `0xE1` | **2 (V3_2 addition)** |
| `0xE2` | **1 (V3_2 addition)** |
| `0xE3` | dispatch, unused in the corpus |
| `0xE4`, `0xE5`, `0xE6` | **3 each (V3_2 additions: rate fades)** |
| `0xE7..0xEF` | dispatch, unused in the corpus |
| `0xFF` | **1 — end of track** (the driver rewrites it to an end handler; the corpus uses no `0xFF` inside streams) |

Bold entries are the ones a copy of FF8's table would get wrong. The corpus exercises `0xE6` (9 events,
all in `127 Frontier Village Dali`, bytes `E6 BC 50 B4 30 18 04 B5`, i.e. 3 bytes each) and nothing else
in the `0xE1..0xEF` block; `0xE4`/`0xE5` are proven only by the snapshot table (a song that carries them
has 3) and by the V3_2 map in `docs/66` §8.2.

## 4. The `FE` sub-opcode space

The `0xFE` prefix is FF8's global-command space with a V3_2 remap (`docs/66` §8.2). The widths below come
from the shared 32-byte table; the counts are the FF9 corpus's own (events reached by the reconstructed
walk). The widths are **bytes after the `FE` byte** in the table, so `FE 00` is 3 → `FE 00 lo hi`.

| Sub | Name (V3_2) | Width after FE | Count in corpus | Handling in the converter |
|---|---|---|---|---|
| `00` | Tempo | 3 (`lo hi`) | **258** | rescaled to FF7's tempo (`docs/70` §4) |
| `01` | TempoFade | 4 | 0 | counted, not mapped |
| `02` | ReverbDepth | 3 (`u16`) | **130** | → FF7 `0xEA` |
| `03` | ReverbDepthFade | 4 | 0 | counted |
| `04` | DrumOn | 1 | **285** | sets drum mode; notes baked as programs |
| `05` | DrumOff | 1 | 0 | clears drum mode |
| `06` | Jump | 4 | **1,588** | scanner handles it: base = operand address (`pc+2`), backward = loop end |
| `07` | CPU conditional jump | 5 (`cond`, `s16 rel`) | **34** | consumed, **fall-through** (see §5) |
| `08` | Loop branch | 5 | 0 | loop frame (forward jump + count) |
| `09` | Loop break | 5 | 0 | loop frame |
| `0A` | ProgramChangeNoAttack | 2 | 0 | counted |
| `0B..0D` | (V3_2 unidentified/pattern-adjacent) | 5, 3, 1 | 0 | counted |
| `0E` | **PATTERN (V3_2)** | 3 (inherited) | **0** | counted; width [UNVERIFIED] for FF9 |
| `0F` | **END_PATTERN (V3_2)** | 4 (inherited) | **0** | counted; width [UNVERIFIED] for FF9 |
| `10` | AllocReservedVoices | 2 | **10** | counted |
| `11` | FreeReservedVoices | 1 | 0 | counted |
| `12` | VolumeFade | 4 (scanner-special) | 0 | counted |
| `14` | **ProgramChangeKeySplit** | 2 (slot byte) | **1,804** | selects instrument slot; notes bake region programs |
| `15` | TimeSignature | 3 | **230** | → FF7 `0xFD` |
| `16` | Measure | 3 | **280** | → FF7 `0xFE` |
| `17`,`18` | end aliases | 1 each | 0 | counted |
| `19` | ExpressionFadePerNote | 4 | 0 | counted |
| `1A`,`1B` | legato on/off (FF8 meaning) | 1 each | 0 | counted |
| `1C` | key-adjust window (FF8 meaning) | 2 | 0 | counted |
| `1D` | UseReservedVoices | 1 | **22** | counted |
| `1E` | UseNoReservedVoices | 1 | **2** | counted |

`FE 14` dominates the program path (1,804 events) exactly as in FF8 (889); `A1` (direct art) is rare
(28 events, operands 40–44). The corpus does **not** use `FE 0A`, `FE 12`, `FE 19`, `FE 1A`–`FE 1C`, or
any pattern event.

## 5. Control flow: loops, jumps and the conditional jump

The FF9 corpus builds its song structure from four things:

1. **`C8 .. C9 count`** counted loops — 5,345 loop starts and 5,340 loop ends in the corpus. The count is
   the `C9` operand (`0` = 256, as in FF8).
2. **`FE 06`** unconditional jumps — 1,588 events. Base is the operand address: `target = pc+2 + s16`.
   A backward target below the track's start is either the song loop (most tracks) or an alias jump into
   another track's stream (the FF8 round's alias rule); the converter unrolls the loop to intro + two
   passes exactly as `docs/68` §5 does.
3. **`FE 07`** CPU conditional jumps — 34 events, **all the same bytes** `FE 07 02 07 00`, always placed
   immediately before an `FE 06` loop-back. The handler reads operand byte 1 as the condition and bytes
   2–3 as a little-endian displacement (`docs/70` §2), i.e. the layout is `FE 07 <cond> <s16>`. The base
   is not provable from the corpus alone: all four candidate bases (operand address, `pc+2`, `pc+5`,
   fall-through) walk every track to a terminator (`scratch/ff9/probe_fe07.py`). The converter therefore
   **consumes the five bytes and falls through** — the conservative choice, which keeps the loop-back the
   stream expects and counts the event as `conditionalJumps` rather than inventing a branch the driver
   may not take. If a future trace shows the condition true in PSF playback, the target is a one-line
   change; no document currently distinguishes it by more than a few ticks of the one song that uses it.
4. **`0xA0` / `0xFF` end of track** — 102 tracks end with `0xA0`; the rest end by a backward jump (the
   song loop). Both are terminator kinds; the converter treats either as "this track has no more
   content".

Tracks that are *pure aliases* (a 5–20 byte setup that jumps backward into another track's stream) are
inlined by the FF8 algorithm, which was carried over unchanged and re-verified on the FF9 corpus (no
song needs the fallback).

## 6. Corpus census (the numbers the importer reports)

| Quantity | Value |
|---|---|
| Documents | 108 |
| Track streams | **1,696** |
| Note events (walked, jump-followed) | **81,570** |
| Tie events | **54,936** |
| Rest events | **64,339** |
| Command events | **97,878** |
| `FE` events | **4,643** |
| Loop starts `C8` | 5,345 |
| Backward jumps (`FE 06`) | 1,588 |
| Tempo events `FE 00` | 258 |
| `FE 14` slot selections | 1,804 |
| `A1` direct-art selections | 28 |
| Drum-mode songs / `FE 04` events | 73 / 285 |
| Songs with >24 tracks | **14** |
| Songs with no backward jump (one-shot) | 7: `113 Tonight`, `114 Your Warmth`, `224 Eternal Harvest`, `417 Bittersweet Romance`, `418 Hidden Lips`, … |
| Longest track in ticks | 84,452 (song-level max) |
| Opcodes **never used** by the corpus | `A0` (terminator only), `AB`, `AC`, `AE`, `AF`, `B0`, `B7`, `BB`, `BF`, `C1`, `C4`–`C7`, `CA`, `CB`, `CE`, `CF`, `D1`–`D7`, `D9`, `DB`, `DC`, `DE`, `E0`–`E5`, `E7`–`EF` |

The top opcodes are the same family as FF8's: `0xA8` (38,830 — the note-length/duration controller),
`0xA3` (19,145 — volume), `0xA6`/`0xA7` (8,487/8,379 octave up/down), `0xC8`/`0xC9` (5,345/5,340 loops),
`0xA5` (4,682 absolute octave), `0xAA` (2,457 pan), `0xC2` (1,456 reverb on). The FF9 sequences are
**sequence data written for a 24-voice dynamic driver**; nothing about the encoding assumes static
channels.

## 7. Verification: 1,696/1,696 track streams

With the reconstructed table (§3), the FE table above, `0xA0`/`0xFF` as terminators and the
`pc+2`/`pc+3` jump bases, every track walks to a terminator:

```
track outcomes: {'ok': 1696}
```

That figure is the gate that makes the table trustworthy: a wrong width anywhere desynchronises a stream
within a few events and the token `0x9A..0x9F` (invalid) or a run-off appears. It is also why `docs/70`
insists the tables come from the FF8 static image plus the V3_2 additions rather than from each FF9
document's own pruned copy — that walk leaves whole songs unfinished.

## 8. What the converter does with the language

Reuse map and conversion rules are in `docs/74`. In one line: play the language on the FF7-shaped model —
`A1`/`FE 14` resolved to baked programs, loops unrolled, jumps followed, `FE 00`/`FE 02`/`FE 15`/`FE 16`
mapped to FF7's equivalents, everything else counted and skipped (`docs/68` §3 is the FF8 twin, and the
converter is a copy of it with FF9's geometry).

## 9. Reproduction

```powershell
python scratch\ff9\probe_walk_static.py   # 1696/1696, the opcode/FE census
python scratch\ff9\probe_census.py        # the table in section 6
python scratch\ff9\probe_e_widths.py      # E-opcode widths (E6 is the only one used)
python scratch\ff9\probe_fe07.py          # the FE 07 candidate bases
```

## 10. Open items

1. `FE 0E`/`FE 0F` (PATTERN/END_PATTERN) and `FE 0B`/`FE 0C` widths are inherited from the shared table
   because the corpus never uses them; if a future FF9 document uses a pattern, the width is the first
   thing to re-measure.
2. `FE 07`'s condition is not evaluated (see §5); the event is counted and the fall-through path is taken.
3. `0xE1`/`0xE2` semantics are unknown (no corpus event uses them); widths come from the snapshot table
   union (2/1).
4. The dynamic voice allocator is not decoded (`docs/70` §6); >24-track songs are handled statically by
   merging, which is the FF8 round's proven approach and the user's requested workaround.
