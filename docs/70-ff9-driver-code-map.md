# 70 — The FF9 (AKAO VERSION_3_2) driver: boot path, decoder, tables and timer

**Status:** measured on `FF9PSF/` (108 documents) by static disassembly of the image's own MIPS code and
by corpus-wide table comparison. This document is the code half of the FF9 research set; `docs/69` is the
container, `docs/71` the sequence language, `docs/72` the bank. It is deliberately narrower than the FF8
code map (`docs/64`): this round implements an **input** driver, so the parts proven here are the ones a
converter must trust — where the two structures are, how a stream event is sized, how a track pointer is
formed, and what the tempo law is. The voice allocator, effects handlers and player state are named where
they were found and left for the future output-driver round (`docs/74` §7).

All VMAs below are the FF9 document's own text load base `0x80010000`, i.e. image offset = VMA −
`0x80010000`.

---

## 1. Boot path

The PSF is a boot patch that places two prepared structures and posts one message. The cluster sits near
`0x800123BC` (see `docs/69` §4 for the annotated disassembly):

| Address | Call | What it does |
|---|---|---|
| `0x80055DF4` | sound init | sets a driver-ready flag word (`0x80083158`), returns 0 |
| `0x80055E14` | **collection loader** | args: collection VMA, sample-data VMA (`coll+0x40+16*nArts`), `1` |
| `0x80055290` | **sequence start** | stores the sequence pointer at `0x80080AA0`, then `AkaoPostMessage(0x10)` |
| `0x8005C8BC` | `AkaoPostMessage` | the driver's message entry (message `0x10` = "load and start the prepared song") |

So the driver's own sequence loader is reached indirectly through the message handler, not by the patch.
The patch's register allocation differs between documents (`101` uses `$4/$5/$6`, `106` uses
`$16/$17`), and `0x0..0xF0000` hashes differently in all 108 documents (`docs/69` §4).

## 2. The decoder routine and its tables

The event-length scanner is at **`0x8005DB40`**. It loads four table addresses once:

```
0x8005DB40  lui   $2, 0x8007
0x8005DB44  addiu $10, $2, 0xF374   # $10 = 0x8006F374  length table, indexed by opcode-0xA0
0x8005DB48  lui   $2, 0x8001
0x8005DB4C  addiu $9,  $2, 0x20C0   # $9  = 0x800120C0  opcode jump table (0xC9..0xFE)
0x8005DB50  lui   $2, 0x8007
0x8005DB54  addiu $8,  $2, 0xF3D4   # $8  = 0x8006F3D4  FE width table (32 bytes)
0x8005DB58  lui   $2, 0x8001
0x8005DB5C  addiu $7,  $2, 0x2198   # $7  = 0x80012198  FE jump table
0x8005DB60  lw    $5, 0($4)         # $5 = stream pointer (track struct +0x00)
0x8005DB64  lhu   $6, 0xF4($4)      # $6 = note-length state (track struct +0xF4)
```

The control flow, read from the same routine:

* `op < 0x9A` → note / tie / rest, consumed by the caller (`0x8005DB70..0x8005DB94`).
* `0xA0 <= op <= 0xEF` → `length = table[op-0xA0]`; **non-zero means "consume `length` bytes"**
  (`0x8005DBB4..0x8005DBBC`); zero means "dispatch", and only opcodes `0xC9..0xFE` have a jump-table
  slot (`0x8005DBC4..0x8005DBE0`, `op-0xC9` indexes `0x800120C0`).
* `0xF0..0xFD` are the explicit-length note/tie/rest forms (handled beside `0x8005DBE8`, `0x8005DBF0`,
  `0x8005DBF8`).
* `0xFE` reads the sub-opcode and sizes it from `0x8006F3D4` (`FE_00` is a 3-byte payload entry, i.e.
  `FE 00 lo hi`; the jump family is resolved by the scanner itself, see `docs/71` §5).

### 2.1 The bytes at `0x8006F374`/`0x8006F3D4`/`0x8006F3F4` are runtime state, not the format

This is the single most important finding for the decoder, and `docs/69` §5 has the measurement: the 108
documents carry **32 / 8 / 11 distinct copies** of those three tables, each a *subset* of the real table
(0 where the song never exercised an entry). The union of all 108 copies conflicts nowhere and for
`0xA0..0xE0` is **byte-identical to the FF8 base image's static table** at `FF8PSF/ff8.psflib`
`0x800516F8` (`scratch/ff9/read_ff8_tables.py`).

So `docs/71` §4's table is the reconstruction: **FF8's static V3_1 table, plus the V3_2 opcode additions**
(`0xE1`, `0xE2`, `0xE4`, `0xE5`, `0xE6`). That is the table the importer carries. Do not read tables from
the FF9 image: a document that uses an opcode in a table hole (`103` uses `0xC2`, whose own copy is 0)
would desync under a per-image read, and with the reconstructed table **1,696/1,696 tracks terminate
cleanly** (`docs/71` §7).

## 3. Track pointers

`+0x40` of the sequence header is a `u16` table, one entry per **set bit** of the track mask at `+0x20`,
in bit order. The target is **`slot address + value`** — FF8's 3.x rule, **no `+2` bias**. Evidence: with
this rule every one of the 1,696 track streams walks to an end marker/jump (`docs/71` §7); adding a `+2`
bias desynchronises them immediately. The sequence block's own extent is `seq + 4 + blockSize`
(`blockSize` is the `u16` at `+0x06`).

## 4. Timer and tempo

`0x80056B88`:

```
0x80056B80  lui   $4, 0xF200        # RCnt2 counter register
0x80056B84  ori   $4, $4, 0x0002
0x80056B88  addiu $5, $0, 0x44E8    # 17,640
0x80056B8C  jal   SetRCnt           # flags 0x1000 (0x2400 in $6); PSCL /8 follows
```

`0x44E8` is the **same reload value FF8 uses** (`docs/61` §61.7.1: 240.000 Hz hardware tick). The tempo
event is `FE 00` plus a little-endian `u16` (`0x8005DCA4`: `lbu` operand[1], `lbu` operand[0], shift/or),
and the corpus tempo words are exact BPM multiples of the same constant:

| `FE 00` word | `word / 218.453333` |
|---|---|
| `0x3333` (13107) | 60.0 |
| `0x4444` (17476) | 80.0 |
| `0x4CCD` (19661) | 90.0 |
| `0x5DDE` (24030) | 110.0 |
| `0x6666` (26214) | 120.0 |

**Tempo law: `BPM = tempo / 218.453333`** — identical to FF8's late-AKAO divisor, and *not* FF7's
`214.998204`. Cross-check against the container: for the 101 songs with a loop and a `length` tag, the
tick model (`48` ticks per beat, delta table `docs/71` §3) predicts the tag exactly for the non-repeating
songs, e.g. `120 Memories of That Day` 19661 → 128.0 s predicted, 128.0 s tag; `221 Gargan Roo` 19661 →
88.0/88.0; `116 Queen of the Abyss` 13107 → 72.0/72.0; `310 Wall of Sacred Beasts` 17476 → 132.0/132.0
(`scratch/ff9/probe_tempo.py`). Songs whose tag counts several loop passes deviate by whole passes
(2.0×, 1.8×, …), which is the tag's play-time policy, not a tempo error — the same situation FF8's
`docs/63` §7.3 documents.

## 5. The direct-articulation and key-split paths exist in FF9 too

The corpus census (`docs/71` §6) puts the shapes on the record: `FE 14` appears 1,804 times (slot
selection through the instrument bank) and `A1` appears 28 times with operands 40–44 (direct articulation
id). This is the same **two program paths** FF8 has (`docs/63` §63.4.3): `A1` names an art id directly,
`FE 14` names an instrument slot whose key-split regions resolve an art. `docs/72` §4 gives the art-id
space (`startArt + nArts` inside a 256-entry space), which the FF9 collection header makes explicit
(`+0x18`) and FF8 did not.

## 6. What this round did NOT decode (for the future output driver)

These were located but are out of scope for an input converter, and are listed so the future round starts
from the right addresses rather than from FF8's:

| Area | Where it was seen | Status |
|---|---|---|
| AKAO post-message handler (message `0x10` dispatch) | `0x8005C8BC` (entry), `0x80055290` (poster) | entry found; the handler's per-message table is not mapped |
| Voice allocator / priority / stealing | not mapped | **unknown**; FF9 uses dynamic allocation like FF8 (the PSF set's >24-track songs require it) but no allocator address is proven |
| Sequence player tick loop, per-track state, effects | `0x8005DB40` is the scanner, not the player | **unknown** |
| FE `0x0E`/`0x0F` PATTERN/END_PATTERN handlers | FF8's table has widths 3/4 at those slots; the FF9 corpus **never uses them** (`docs/71` §6) | width inherited from the shared table and marked [UNVERIFIED] for FF9 |
| `0xE1`/`0xE2` event semantics, `0xE4/0xE5/0xE6` rate-fade semantics | only `0xE6` occurs (9 events, one song); width 3 from the table | width proven, semantics not decoded; the converter consumes them |

The honest summary: **the input path is fully mapped** (two structures, header, track pointers, lengths,
FE widths, note encoding, tempo, bank layout), and **the output path is not**, exactly as the user's
scope requires.

## 7. Reproduction

```powershell
cd C:\AI_Work\Akao_Sequencer
python scratch\ff9\probe_walk_static.py     # the reconstructed tables walk 1696/1696 tracks
python scratch\ff9\probe_fe07.py            # FE 07 candidate semantics (all terminate; layout proven)
python scratch\ff9\probe_e_widths.py        # E-opcode width variants; only E6 occurs in the corpus
python scratch\ff9\probe_tempo.py           # BPM = tempo/218.453333 against the length tags
python scratch\ff9\read_ff8_tables.py       # FF8 static tables (the union's reference)
```

Disassembly in this document was produced by a small ad-hoc MIPS decoder in the probe scripts; the
addresses above are the evidence, and `docs/74` §6 lists the checks the importer's tests pin.
