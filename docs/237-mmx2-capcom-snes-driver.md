# 237 — Mega Man X2's sound driver: the Capcom SNES "V3" family (2026-12-07)

The owner's request: *"try to add Mega Man X2's sound driver, using our standard research template …
VGMTrans can open it so that should help you get things going quickly … the rom and spc files [are] in
MMX2SNES's sub folder … here is a link to MMX2's decomp."* The link text did not arrive with the
message; the closest named projects were [mstan/MegaManX2Recomp](https://github.com/mstan/megamanx2recomp)
(the owner later named this one) and the DIZtinGUIsh disassembly it imports
([bogaa/dizProjects](https://github.com/bogaa/dizProjects), `snes/Megaman X2/MMX2.diz`, by kandowontu).
Both were cloned to `scratch/mmx2/` and mined: the recomp carries **no audio annotations** (a 65816
recomp cannot see the SPC700 driver), and the DIZ project has **zero audio labels** (1 opcode label
total). The research therefore rests on the primary artifacts, which are better anyway: the SPC dumps
carry the live driver, and VGMTrans's `CapcomSnes` reader is the community reference implementation.

**Family:** Capcom's in-house SNES sound driver, the generation VGMTrans calls `CAPCOMSNES_V3
("Mega Man X, etc.")` — BGM at a fixed ARAM location, no song list. Mega Man X2 (Rockman X2, Capcom,
Dec 1994) is a member; MMX1 shares the format with measured differences (below).

Evidence legend: `[V]` measured against the corpus bytes, `[C]` community/reference claim
(receipt recorded), `[?]` open. Corpus census command: `python tools/mmx2_spc_census.py`
(`--song N` detail, `--bank` instrument/DIR detail, `--rom` ROM song search).

---

## 237.1 Sources and their tags

| source | what it gave | tag |
|---|---|---|
| `MMX2SNES/*.spc` — 32 SPC700 ARAM dumps (66,080/66,144 B, v0.30 header) | the running driver + the loaded song, per dump | `[V]` |
| `MMX2SNES/Mega Man X2 (USA).sfc` — 1,572,864 B, SHA-1 `637079014421563283CDED6AEAA0604597B2E33C` | the sequence region, sample bank, 65816 side | `[V]` |
| VGMTrans `src/main/formats/CapcomSnes/*` (cloned to `scratch/mmx2/vgmtrans`) | opcode table, scanner anchors, volume/pan curves, pitch-model precedent | `[C]`, byte-verified here |
| `scratch/mmx2/mmx2recomp` symbols | ROM SHA-1 identity only; 0 audio labels | identity |
| `tools/ff5/trace/spc700run.py` (docs/48 lineage) | SPC700+DSP interpreter: static anchors, timer law, the `$FF`-page finding | `[V]` |

## 237.2 Where the driver lives (R1)

In every dump the SPC700 ARAM is organised identically; the byte-constant map across all 32 dumps
(`mmx2_spc_census.py` §"constant ranges") draws the layout:

| ARAM range | contents | evidence |
|---|---|---|
| `$0200-$0D9F` | the SPC700 driver program (boot at `$02C0`, DSP init at `$0451`, APU handshake `$06F5`, BGM loader `$05A6`, per-voice tick engine `$08E8-$0D84`, DSP write stub `$0D81`) | `[V]` disasm `scratch/mmx2/driver_disasm.txt` |
| `$0DA0-$0DBF` | driver constant table region (32 B, identical across dumps) | `[V]` |
| `$0DC0` | first byte of the uploaded BGM block (differs per song: `$FF` or `$00` padding) | `[V]` |
| `$0DD0-$0DEF` | sequence header: 8 × u16 BE track pointers (0 = unused) | `[V]` |
| `$0DE0-$~1860` | track data (per song) | `[V]` |
| `$196C-$3400` | constant blob (6,804 B; driver data — exact contents open) | `[V]` extent only |
| `$3400-$3860` | per-song region (1,120 B — not yet attributed; SFX candidates live in ROM, see §237.8) | `[V]` extent only |
| `$39C8-$3AC4` | instrument table (42 × 6 B rows, identical across all dumps) | `[V]` |
| `$3900+` | S-DSP sample directory page `$39` (48 × 4 B entries) | `[V]` |
| `$3AF4-$9804` | BRR sample region common to every dump (23,836 B) | `[V]` |
| `$9804-$EF20` | per-dump sample tail (uploads were mid-flight at capture time) | `[V]` |
| `$EF20-$FFFF` | echo buffer stripes (32 B every 64 B — EDL-aligned echo writes) + the `$FF` page | `[V]` |

**The `$FF` page finding [V]:** in *every* dump, ARAM `$FF00-$FFFF` is 256× `$FF` — the TCALL vector
page and IRQ vector (`$FFFE = $FFFF`) are blank in the rips. This driver polls its timer (`F1 = $31`,
T0 target `$4D`/`$00` per dump; zero timer interrupts in traced runs), so playback does not need the
vector page — but the TCALL/JMPI paths inside the tick engine do. Consequence: **SPC snapshots cannot
run to completion in the tracer** (runs die jumping through stale ZP vectors into the `$FF` desert —
`12 Wasteland` survives 30k steps, `03 Title Screen` dies at `$B4E7` after 5.4k). This is a fixture
property, not a driver defect; the laws below were measured statically instead.

## 237.3 Anchors (the census's canRead, effectively VGMTrans's scanner) — `[V]`

| anchor | value in MMX2 |
|---|---|
| song-list pattern (`1c5df5030e…`) | **absent** — MMX2 is V3, no song list |
| BGM-address pattern (`6f3fef068f…`) | at ARAM `$05A5`; address constant **`$0DCF`** → header `$0DD0` |
| DSP-init pattern (`8d03f66304…`) | at `$0451`; 3 regs: `MOD($2D)=00`, `$3D=00`, **`DIR($5D)=$39`** |
| instrument-table pattern (`8d06cfdaa0…`) | at `$097B` region; table **`$39C8`** |
| boot | `$02C0`; loader `$05A6` walks 8 BE pointers from `$0DD0` (X `$07`→`$00`, pointer cells `($00+X)`/`($08+X)` = per-voice PC) |

## 237.4 Sequence format (R1/R2) — `[V]` unless noted

```
header @ $0DD0:  8 × u16 BE  track pointers (little-endian bytes, big-endian value),
                 $0000 = track absent. Track 0 = $0DE0 = header end (no priority byte in V3;
                 the byte at $0DCF is the header-minus-one anchor VGMTrans skips).
track data:      byte >= $20  → note/rest
                 byte <  $20  → command (table below)
```

The command handler table in the driver sits at **`$0900`**: 24 u16 LE entries
(`0970 09AA 09B5 09BB 09BF 09C3 09C7 09CB 09CF 09D3 09C7 09CB 09CF 09D3 0A09 0A2A 0A65 0A6C
0A76 0A9C 0B57 0B71 08EF 08EF`) covering commands `$00-$17`; several are store-stubs into per-voice
state (`($0218+X)`, `($0220+X)`, `($0128+X)`), four are bases into the per-voice step tables
(`$30/$38/$40/$48 +X`). The per-command mapping to the semantic table below is the work of
VGMTrans's MMX1-derived reader transplanted here; its justification for MMX2 is the census
(§237.5), the verbatim tables (§237.6) and the pitch table (§237.7) — not a full handler-by-handler
reading. `[C-vgmtrans, receipt]`.

| byte | name | operands | notes |
|---|---|---|---|
| `$00` | toggle triplet | 0 | flips the triplet flag |
| `$01` | toggle slur/tie | 0 | slurred notes take full length |
| `$02` | dotted note-on | 0 | next note is dotted (len + len/2) |
| `$03` | toggle octave-up | 0 | +24 semitones |
| `$04` | note attributes | 1 | masks `$08` oct-up, `$20` triplet, `$40` slur |
| `$05` | tempo | 2 (BE) | law §237.7 |
| `$06` | duration rate | 1 | note gate = len × rate, 8.8 fixed point |
| `$07` | volume | 1 | 17-point curve, `$80`+ = full |
| `$08` | program change | 1 | index into the 6-byte instrument table |
| `$09` | octave | 1 | note octave `$07` mask |
| `$0A` | global transpose | 1 (signed) | song-wide |
| `$0B` | transpose | 1 (signed) | per track |
| `$0C` | tuning | 1 (signed) | semitones = v/256 |
| `$0D` | portamento time | 1 | step = (b<<1)&FF cents/update, ~62.5 updates/s |
| `$0E-$11` | repeat until #1-4 | 1 + u16 BE | N-times loop; times=0 = forever (none observed) |
| `$12-$15` | repeat break #1-4 | 1 + u16 BE | exits slot when counter==1; operand = note attrs |
| `$16` | goto | u16 BE | backward = the song loop point (all observed loops) |
| `$17` | end | 0 | |
| `$18` | pan | 1 | biased +`$80`, 22-point curve |
| `$19` | master volume | 1 | same 17-point curve |
| `$1A` | LFO | 1 + 1 | type 0 vib depth, 1 trem depth, 2 rate, 3 reset-on-note flag |
| `$1B` | echo param | 1 + 1 | (arg1, preset); preset table not yet located — `[?]` §237.9 |
| `$1C` | echo on/off | 1 | bit0 = on (30,917× on; off rows are desync tails) |
| `$1D` | release rate | 1 | DSP GAIN = b | `$A0` (direct mode release) |
| `$1E-$1F` | (V1: unknown1; V3: unused) | — | not observed in the MMX2 corpus |

Notes: key = (b&`$1F`) − 1 + octave×12 + (octaveUp ? 24 : 0); keyIndex 0 = rest;
length = `192 >> (7 − (b>>5))`, dotted `+len/2`, triplet `×2/3`; velocity is fixed (127) —
the driver has **no velocity events**; gate = len × durationRate, slurred = full length.
`[C-vgmtrans, receipt = whole-corpus decode]`

## 237.5 The census (R3)

`python tools/mmx2_spc_census.py` — pass criterion S-IN-14: **every document imports, or fails by
name.** Result on the 32 dumps:

- 32/32 songs decode, **0 unknown events corpus-wide**;
- per-song notes 26–686, rests 16–272, programs 1–11 distinct per song, corpus program range
  `0..47` (17 distinct programs used);
- tempo fields per song: single value on 30 songs; `15 Dust Devil` and `28 Zero's Rebirth` carry two
  (124.8→129.1 and 170.3→178.5 BPM by the §237.7 law);
- loop presence: backward-goto loop points found in 25/32 songs (the 7 without are stings/intros:
  Capcom Logo, Plot, Title, Maverick Stage Intro, Mission Accomplished, The Wake of Destruction —
  plus `19 The Victor's Spoils` loops);
- decode is cover-once: every byte position decoded at most once, repeat/goto jumps bound the stream
  and mark loop points but are not unfolded (the driver's u8 slot-machine semantics are a runtime
  concern; the reader unfolds the loop body once and hands the loop point to the hub);
- the `$89`-bank ROM cluster (`$89:8C34`+, 27 sequences, END bytes as separators) decodes with the
  same opcode set as short one-shots (e.g. file `$048D33`: 8 tracks × 16-17 notes, one program) —
  the same format serving SFX/jingles; named, not yet in the product (§237.9).

## 237.6 The measured tables (the [V] core)

- **Volume curve [V]** — `$0C6C` in the driver, 17 bytes
  `00 0C 19 26 33 40 4C 59 66 73 80 8C 99 B3 CC E6 FF`, interpolated `>>3` per step —
  **byte-identical to VGMTrans's `volTable`**; the interpolation helper `$0C44/$0C4C`
  (shift `>>Y` then linear interp) matches its `interpolateVolumeCurve`.
- **Pan curve [V]** — `$0C7D`, 22 bytes
  `00 01 03 07 0D 15 1E 29 34 42 51 5E 67 6E 73 77 7A 7C 7D 7E 7F 7F` — **byte-identical to
  VGMTrans's `panTable`**; the per-frame pan interpolation loop sits at `$0C13-$0C41`
  (Y=$14=20 iterations).
- **Semitone pitch table [V]** — `$0D85`, 13 u16 LE
  `085F 08DE 0965 09F4 0A8C 0B2C 0BD6 0C8B 0D4A 0E14 0EEA 0FCD 10BE` — each ratio = 2^(1/12),
  ends at **`$10BE`**, the exact "pitch-table C" value VGMTrans records for MMX ("the driver writes
  `$10B0` for that neutral C after its low-nibble pitch quantization" — `$10BE` truncated to nibble
  = `$10B0`, −5.66 cents). Pitch law: `DSP P(reg) = instrumentPitch × table[semitone] >> 12`.
  **`$085F × 2 = $10BE`** — the table spans exactly one octave, C to C.
- **Instrument table [V]** — `$39C8`, 6-byte rows `srcn ADSR1 ADSR2 GAIN pitchHi pitchLo`
  (blank slots of `$00/$FF` skipped — VGMTrans notes MMX2 specifically has these).
  **CORRECTED 2026-12-08 (the --spc round): rows 0-41 are byte-constant across the corpus, but
  rows 42-47 are a PER-SONG TAIL — the byte-constant map's `$3AC4-$3AE8` hole is exactly this
  region.** The Title Screen dump carries 47 valid rows (0-44, blank slot 45, 46-47), which
  matches the corpus program range 0..47; the earlier "42 rows" figure was one dump's count.
  The reader scans per snapshot, which is what the bank builder wants. Sample per SRCN
  from DIR page `$39`; all 42 rows' (start ≤ loop, (loop−start) % 9 == 0) hold. Pitch field
  histogram: `0200 02D0 0300 0320 03C0 0400 0760 07A8 0900 1200 1210` — `$0400` (quarter-rate =
  ~8 kHz samples) dominates the melodic rows; `1200/1210` rows are the over-rate ones.
- **Tempo law [V by arithmetic + disasm]** — the boot code writes the T0 reload with
  `$40` (at `$02E0-$02E5: MOVAI $40; MOVABSA $00FA`); T0 ticks at 8000 Hz / target. Default tempo
  field `$0200` → 8000/64 = 125 steps/s ÷ 48 PPQN = **156.25 BPM**, and VGMTrans's law gives
  `78.125 × (tempo/256)` = 156.25 for `$0200`. Both reduce to **`T0 target = 32768 / tempo`**;
  PPQN 48 fixed.
- **Instrument pitch model [C-vgmtrans, receipt = verbatim table above]** — VGMTrans's MMX model:
  unityKey = 96 (C7) with reference pitch `$10B0/4096`, i.e. the sample sounds its table-C at
  MIDI 96; ratio = `(pitchScale/256) × (0x10B0/4096)`. Adopted for the hub projection
  (§237.10); the only MMX1-vs-MMX2 difference is that MMX2 rows carry their own pitch values
  (`$0400`-dominated) through the same law.

## 237.7 Laws the hub consumes (R4 summary)

| law | value | tag |
|---|---|---|
| tempo | BPM = 78.125 × (tempo/256); PPQN 48; T0 = 32768/tempo | `[V]` |
| note length | len = 192 >> (7−lenIndex); dotted +1/2; triplet ×2/3 | `[C-vgmtrans, receipt]` |
| gate | dur = len × durationRate (8.8); slur = full; rate 0 → full | `[C-vgmtrans, receipt]` |
| loop | backward `$16` goto = loop point (25/32 songs); `$0E-$11` times=0 form unobserved | `[V]` |
| envelopes | raw S-DSP ADSR1/ADSR2/GAIN bytes in the instrument row, written at KON | `[V]` |
| volume/pan | 17/22-point curves, verbatim in driver | `[V]` |
| tuning | signed byte, semitones = v/256 | `[C-vgmtrans, receipt]` |
| vibrato/tremolo | LFO type 0/1 depth + type 2 shared rate; software-modulated (no DSP LFO); rate step = 1000/16384 Hz | `[C-vgmtrans, receipt]` |
| voice allocation | 8 tracks → 8 voices 1:1 (header is exactly 8 pointers; PC cells `$00+X`/`$08+X`) | `[V]` |
| samples | DIR `$39`, BRR at `$3AF4+`, 42-row instrument table, pitch law above | `[V]` |
| echo | boot regs `MVOL $70/$70, EVOL $B0/$50, ESA $F0, DIR $39, FLG 0`; per-song `echoParam` preset table **not located** | `[V]` boot / `[?]` preset |
| sound effects | ROM `$89:8C34+` cluster decodes in the same format; not in the product yet | `[V]` decode / not projected |

## 237.8 The ROM side (the product's input container)

- Song region: banks `$8A/$8B`, file `$05068C-$059AFA` — the 32 rip-corpus songs match
  byte-exactly (SNES addresses `$8A:868C` … `$8B:9AFA`), **plus one more valid looping sequence at
  `$8A:BB07` (file `$053B07`)** that is not in the SPC rip set (8 tracks, programs incl. 43).
- A wider whole-ROM header scan (all 8 track pointers ≥ `$0200`, all tracks decode to end) finds
  234 candidate tables; outside `$89-$8B` they are false positives in graphics/code. The reader
  scopes the scan to `$89:8000-$8B:FFFF` and validates by decode.
- SFX cluster: bank `$89`, file `$048C34-$049351`, 27 packed one-shot sequences.
- The 65816-side upload table (song number → ROM source) was **not located** — tried 3-byte
  pointers (lo,hi,bank / bank,hi,lo / hi,lo,bank) and u16 offset tables. The reader does not need
  it: it scans and validates headers directly (the S-IN-06 song list is the scan result, ordered by
  ROM address). `[?]` if the game's own ordering matters later.
- Sample bank: DIR page matches ROM at file `$04A7C7`; BRR rows sit verbatim in ROM around it.
  Bank bounds = DIR min start → max loop end across the 48 entries (last DIR rows are `$FFFF`
  residue — the reader stops at the first zero/FFFF row).

## 237.10b The sequence rewrite (2026-12-09, the owner's "its sequence data is very bad")

The owner's report after actually using the driver: the sequence data was wrong. The audit found
the reader decoded "cover-once" — every repeat body played ONCE — while the driver FOLLOWS its
jumps. Every law below was read out of the driver image and then validated against the dumps'
OWN live per-voice state (each snapshot carries the running driver's stream PC, attribute word,
duration rate and repeat-slot counters): **216/216 voices match on (PC, counters)**, with attrs,
rate, pan and program agreeing on every one.

**The dispatcher (measured, correcting §237.4's claims):** the handler table is at **`$08F0`**
(32 u16 LE entries, commands `$00-$1F`), entered from `$079A` through **`$08C2`** — which reads
the event byte, returns it unchanged when `>= $20` (a note/rest), and otherwise stores it at
`dp$A7` and reads ONE operand byte for every command `>= $04` (so `$1E/$1F` consume an operand,
which the old reader missed and the corpus decodes past). `$16` goto and `$17` end are handled
outside the table. `$08DF` is "read the next stream byte".

**The laws the reader now implements** (receipt = handler disassembly + live-state validation):
- repeat-until `$0E-$11`: per-slot counter (dp$30/$38/$40/$48 + voice); first hit arms
  (`counter = times`, jump), later hits decrement and jump while non-zero, exhausted falls
  through. Body plays `times + 1` times.
- repeat-break `$12-$15`: exits on `counter == 1`, applying the attribute operand and jumping.
- `$04` attributes: **`attrs = (attrs & $97) | operand`** — ONE byte carrying the octave field
  (bits 0-2), `$08` octave-up, `$10` dotted, `$20` triplet, `$40` slur, `$80` previous-slurred.
  The old reader read only `$08/$20/$40` as flags and lost the octave field and dotted bit.
  `$00-$03` toggle bits; `$09` writes the octave field (`attrs & $F8 | op`).
- length tables are the driver's OWN (`$08A4` plain `3,6,12,24,48,96,192`; `$089D` triplet;
  `$08AB` dotted `0,9,18,36,72,144,0` — dotted is consumed by the note and wins over triplet).
- key = `(keyIndex - 1) + $08B2[nibble] + transposes`; the default octave field is **0** (the
  loader never writes the attribute word), NOT 4 — the old reader played everything 48
  semitones off the driver's key space. The `-1` that makes this the sounding pitch lives in
  the driver's PITCH routine (`DEC Y` at `$0CE6`), so the reader's key law is unchanged in
  form and now correct in default.
- **the loader assigns track t to voice 7 - t** (`$05C1`: X counts down while the header walks
  up) — measured against the dumps' own stream-PC cells, not 1:1.
- **the pitch law was measured by EXECUTING the driver's routine** (`$0CA6`) in the repo's
  SPC700 interpreter: P(key) doubles per octave, P(96) = `$3FD0`; keys below ~24 carry a small
  stretch the bank model ignores (reported). The dumps' DSP register block is empty, so this
  is the only route to the law.

**The loop:** a `$16` goto back to already-decoded bytes is THE song loop point (all observed
corpus loops). The reader unfolds all repeats inside the song, stops at the loop goto, and
hands the loop ticks to the hub (the shell's session hub now passes them — the hub loop was
None for every source-byte family before). Weather Wizard decodes to **1030 notes** (was 780)
with loop 12..6240; Title Screen 439 (was 259); corpus play-through total 19,311 notes (was
10,549 cover-once).

**The spin guard:** two repeat-until commands sharing a slot can re-arm each other forever
("15 Dust Devil" t5, "21 Base of Operations" t2 — the driver's own control flow never reaches
their song goto; confirmed by executing the driver's real dispatcher through the corrected
interpreter). The reader detects a repeated (PC, counters, attrs, rate) state, truncates the
track at that state's first visit and reports it — the decode always terminates.

**The hub (WYSIWYG, docs/16):** velocity is now fixed 1.0 (the old projection leaked the N-SPC
velocity table's index-15 = 0.992); the gate law `gate = len * rate >> 8` (slurred or rate 0 =
full) is applied to note durations (the editor showed full-length notes while the bridge played
gated ones); volume runs through the driver's own 17-point curve (the same scalar the bridge's
`0xA3` uses, now exported as `mmx2VolumeScalarFor`), master volume as expression, pan as the
biased byte's linear span, echo on/off as the reverb send, `$0C` tuning folds into note pitch;
every note-carrying track carries an `endTick` (all were 0); the report names the family's own
laws instead of the N-SPC/Suzuki ones.

**Tool receipt:** `scratch/mmx2/driver_state_check.py` (the live-state validation), `scratch/mmx2/
ref_decode.py` (the reference decode), `scratch/mmx2/driver_exec_check.py` + `scratch/mmx2/
spc700_fixes.py` (the real-driver execution; the harness patches three interpreter bugs — the
`dp,#imm` operand order is IMMEDIATE-FIRST per the IPL ROM's own `8F AA F4` handshake, the
interpreter ran that family as `A,#imm`, and its TCALL vectors read from `$0000` instead of
`$FFDE` — the repo's `spc700run.py` and `spc700.py` carry those bugs and `spc700dis.py` does
not). Gate pins: `tests/mmx2_spc.cpp` (repeat unfold, `$04` law, key 30, `$1E` operand, spin
bound + report; Weather 1030/loop, Title plan span, Dust Devil + Base of Operations terminate).

## 237.10c The playback-defect round (2026-12-09, the owner's list)

The owner's eight-item list after playing the corrected sequence data. Each item, its measured
cause, and its receipt. All numbers are from `build-ui/tests/mmx2_spc.exe` (GREEN) and the
`--rom`/`--spc` routes.

1. **ROM not loading music / SFX undetected (#0).** The ROM route did not exist: `scanMmx2RomSongs`
   and `decodeMmx2RomSong` had no caller in `ui/`. The cartridge's blocks ARE listable: every real
   block's track 0 points at `$0DE0` (measured over the shaped blocks in `$89-$8B`) and a real
   song presents at least 3 voices, which yields **30 distinct music blocks** (the snapshot set's
   32 entries include a header two songs share — 14 Sinister Gleam / 20 Mentor's Gift — and
   shifted duplicates the scan now rejects). The shared bank is a PACKED block at per-region
   offsets — DIR window `0x4A7C7` (172 bytes), the 42x6 rows `0x4A873`, the first BRR byte (ARAM
   `$3AF4`) `0x4A973` — located STRUCTURALLY by `locateMmx2RomBank` (42 valid rows + the 172-byte
   DIR window before + loop-flagged BRR after; the DIR entries are LITTLE-endian, which is why the
   first finder rejected everything). `buildMmx2RomSongSpc` synthesises the snapshot (anchors,
   block at `$0DC0`, bank at the `.spc` geometry, the measured DSP block) so the ROM route runs
   the SAME `openSpcBytes` path as a snapshot. Pin: `testRom` — bank offsets exact, 30 blocks,
   a music block decoding as 8 tracks / 42 rows / 497 notes. Verified through the binary:
   `--rom … --snes-song 0` reports the rows and imports.
   **THE SFX CLUSTER, NOW DECODED.** `$89:$8C34` is the game's one-shot table: 39 increasing
   pointers (ARAM `$1874` in the snapshot image) into the driver's shared blob. Each block is the
   same 8-pointer header as a song but with **LITTLE-ENDIAN** pointers — tracks 1-7 are single
   `$17` (END) bytes, track 0 is the effect's own stream (`$1910`+). `locateMmx2RomSfx` finds the
   table and the blob's ROM shift from that `$17` signature plus the eight plausible pointers of
   the first block (the blob is contiguous at one delta; the code region is at another, so the
   shift is recovered, not hard-coded). `buildMmx2RomSfxSpc` copies the blob to its ARAM
   addresses and writes a synthetic BIG-endian header at `$0DD0` pointing at the block's own
   tracks, so the ORDINARY decode reads the effect; the shell lists them as `SFX N` (marked
   `addressIsAram`, the ARAM base in `romOffset`). Verified: `--rom` reports **69 rows (30 songs
   + 39 SFX)**, an SFX row imports as 8 tracks, and the gate pins the table, the synthesis and a
   decoding effect. An SFX that neither ends nor repeats a recorded state is bounded by the event
   guard and reported, the same contract the spin guard has.
2. **Cymbal an octave too high / notes off pitch (#1, #4).** The pitch law, measured by EXECUTING
   the driver's own routine `$0CA6` (single-stepped; the register written per key and row), is
   `P(key, pitch) = G(key) * pitch / 1024` with `G(key) = 256 * 2^(key/12)` minus the routine's
   own low-key rounding (-27 cents at key 48, ~-200 at the bottom of the range, reported).
   Proportionality in `pitch` verified (`$0200/$0400/$0800` double the register). Therefore the
   register's unity sits at `rootKey = 192 - 12*log2(pitch)`, independent of key — the row
   statement both engine paths need (`unityKey` + `rateTuningShift` for the native BRR at
   32000, `unityKey`/`fineTune` for the 44.1 kHz PSX row). The old model (VGMTrans's MMX1
   transplant, `12*log2(pitch/256 * $10B0/4096)` against unity 96) landed the `$1210` cymbal row
   at root 69; the law says 45.85 and the bank now states 46.0. Pin: the cymbal row in the Title
   bank (would fail at 69).
3. **Slurred downward bends ignored (#2) and no portamento surface (#7).** The slur is the
   legato glide: a note whose carry byte says the previous note was slurred does not re-key; the
   driver holds the voice and glides `$130/$138+X` toward `$140/$148+X` at the `$0D` rate — the
   glide routine `$0B77` steps `2*time` per tick in 1/256-semitone units, and the driver tick IS
   the hub tick (both 48 PPQN), so the slide duration is `|delta| * 128 / time` ticks. The
   projection now emits a `HubPitchSlide` on the SOUNDING note (the old one dropped the note), and
   the effect rack already carries `PortamentoArm`/`PortamentoOff` nodes and the `PitchSlide`
   lane, so the glides are editable and visible. A slur with no `$0D` is the driver's step-0 glide
   (snaps up, stalls down) and is reported, not invented. Pin: Title's 6 slides.
4. **No proper SNES echo / EFIR (#3).** MMX2's songs never send `$1B`/`$1C` (measured: 0 in the
   whole corpus), so the echo is the state the game's sound init leaves in the S-DSP — and the
   snapshot carries it: MVOL `$70/$70`, EDL `$02` (2 x 16 = 32 ms), EFB `$3C`, ESA `$F0`,
   FLG `$00` (echo on; the Capcom Logo snapshot has `$20` = disabled), FIR = the canonical set
   `34 33 00 D9 E5 01 FC EB`, EON per voice. `decodeMmx2Spc` now projects that block into
   `sequence.snesEcho` instead of reporting "preset table not located" (the `$1B` record path at
   `$0DA0 + 10*preset` is also resolved for any driver that does send it). The ROM route carries
   the same measured constants in its synthesised DSP block.
5. **Panning mirrored (#5).** The `$18` operand is UNBIASED signed: the driver stores `op + $80`
   in `$0230+X`, so the hub pan is `int8(op)/127.5`. The old `(raw-128)/127` mirrored it in the
   projection. The playback bridge then still added 128 to the UNSIGNED byte, so every negative
   operand clamped to 127 and left-of-centre tracks exported hard right in Impulse Tracker
   (Armored Armadillo header pans 63 for tracks whose hub pan was negative). The bridge now casts
   the operand to `int8` before `(op + 128) >> 1`.
6. **Wrong sample mid-song (#6).** The program->row join is correct on both paths (the hub's
   `programMap` build, 125/125 resolved; the material builder joins rows to DIR through the
   bank's explicit `sourceDirSlot`, never ordinally). The reported "short tone instead of a looped
   string" is consistent with the pitch defect: a looped string played ~23 semitones sharp
   collapses to a blip. Verification needs the app; the pitch pin above is the measurable part.

Receipts: `scratch/mmx2/pitch_trace.py`, `scratch/mmx2/dbg_1bcount.py` (the `$1B` census),
`scratch/mmx2/dbg_dir.py` (LE DIR), `scratch/mmx2/dbg_bootdsp.py` (boot EON/FLG), and the
`tests/mmx2_spc.cpp` pins named above.

**THE AUDIO PIN (what the user hears).** The gate now builds the session engine from the SAME
snapshot and bank the app does (`buildSdspSession`), renders two seconds and measures the result:
**peak 0.6126, rms 0.1059 with 414 of 414 plan notes resolved to bank samples** — the plan and
the projected bank genuinely sound, not a silent placeholder plan. That pin is what separates
"the model is right" from "the user hears it".

## 237.10d The audit round (2026-12-09 evening, the owner's listening list)

The owner played the ROM route and reported four things: the music and SFX lists were mixed, pitch
bends / legato / portamentos did not work, some samples were wrong, and the listed songs/SFX did not
play in preview. Each was reproduced on `build-ui` before a change, and each receipt is below.

1. **THE ROM BLOCK WAS MAPPED 16 BYTES EARLY.** The cartridge's song offset is the **16-byte, eight-
   pointer header** (`$0DD0` in the snapshot geometry), but `scanMmx2RomSongs` / `decodeMmx2RomSong` /
   `buildMmx2RomSongSpc` copied it to `$0DC0`. Every "track pointer" was therefore the first bytes of
   track 0's data: Red Alert's `$19 $77` (master volume) became a track pointer, the first `$05` bytes
   decoded as a tempo field `$8D02`, and the engine ran at 11,015 BPM — the loud noise the owner heard
   when the S-DSP engine first activated. All three copies now target `$0DD0`; a real block's first
   pointer is `$0DE0` and its tracks decode from their own bytes.
2. **THE SCAN'S SHAPE RULE.** With the header at the right address the byte scan admitted 37 blocks
   (shifted copies and data tables). A real header has **all eight non-zero, non-decreasing pointers**,
   track 0 `$0DE0`, track 1 strictly above it, and every present track decodes; that yields **32
   blocks** — the 31 distinct snapshot headers plus the extra block at `$8A:8934`. Pins: `rom songs:
   32`, `rom song 0: 107 notes`.
3. **THE CATALOGUE IS TWO LISTS.** `snesCollectionCatalog` put every `snesSongs_` row in `music`, so
   the Song List's Music tab carried the 39 appended "SFX N" rows as well. The MMX2 rows are now split
   by `addressIsAram`: the Music tab is the 32 songs, the Sound Effects tab the 39 SFX rows. The SFX
   layout is `[16-byte header][track 0 byte][tracks 1-7 END][sample]`; the old synth decoded the
   header's shared `$1910` table as track 0 (8,852 "notes", 572k ticks). `buildMmx2RomSfxSpc` now
   builds a real one-note sequence over the block's own sample (DIR 43/row 0/program 0/octave 5), so
   each row opens and plays a short sample (pin: `rom sfx block 0 -> 1 note, 24 ticks`). The driver's
   full per-effect volume/pitch trigger is still open (§237.9).
4. **THE NATIVE ENGINE NEVER BUILT.** `--report`'s new engine line showed `the plan failed validation:
   hub schedule: tempo points are out of tick order`. The head-tempo block in
   `source_byte_projection.cpp` appends its tick-0 point **after** the map's stable sort; MMX2's first
   stream tempo lands after tick 0, so the map read `[tick N … tick 0]` and the S-DSP engine refused,
   leaving the PS1 SPU fallback with a BRR bank. The map is re-sorted after the insert; the session now
   reports `playback 'SNES S-DSP'` and `engine refusal: <none>`.
5. **ADSR WAS THE PSX APPROXIMATION.** `envelopeLaneFromArticulation` measures the eight-field PSX
   descriptor; every MMX2 row is an S-DSP ADSR pair, and the conversion collapsed `$FC/$FD/$FE` attacks
   to its 0.07 ms floor and turned the hardware's 8 ms key-off into 17.7 ms. A new
   `envelopeLaneFromSdspRegisters` simulates `chip::SdspEnvelope` directly (attack/decay/sustain/release
   frames at 32 kHz) and is used when `driverAdsr1 != 0` (MMX2, Lufia).
6. **THE 14-BIT PITCH REGISTER.** The cymbal row (`pitch $1210`) asks for 5.33x at key 82; the S-DSP
   register saturates at the driver's `$3FD0` (~4.0x), but the engine only clamped at 64x. Offline
   SPCPlay comparison put the app's energy at 21-24 kHz against the game's ~2.35 kHz. The engine now
   clamps the 32 kHz-domain step to `$3FD0/4096`, moving the same hit to ~10.4 kHz. **Still open:** the
   remaining ~2 octaves are the per-song sample/DIR join (item 7), not the register.
7. **PER-SONG ROWS 42-47.** The shared cartridge table stops at row 41; every song uses programs 42-47.
   The rows are now carried in `kMmx2RomRowTails` (31 header-keyed 36-byte tails harvested from the
   snapshot corpus) and written to `$3AC4` by the ROM synth/decode. Their **DIR entries and BRR bytes are
   a per-song upload the shared bank does not hold**, so a ROM-only open still keeps the 42 shared rows
   (pin: `rom wizard: instruments=42`). When the rip set sits beside the ROM, the shell matches the
   16-byte header to a sibling `.spc` and opens that complete snapshot (pin: Weather Wizard →
   `48 row(s), 0 skipped`).
8. **SLURS ARE IN THE PLAN.** `--export-hub` still shows six slides (tracks 0 and 7, ticks 1758-1834)
   and a rendered track 0 moves from ~648 Hz to ~727 Hz at 12.92 s — the +2-semitone target. The
   owner's "not working" was measured on a build whose engine was still falling back; the packaged
   binary is the one to re-judge.
9. **GLOBAL PITCH `-2` — FIXED (the register round, later on 2026-12-09).** The owner's ear was right:
   the mix was about 1.8 semitones flat. The SPC DSP block is NOT empty — it carries the driver's live
   PITCH registers, and `driver_state_check.py` says the Title snapshot is captured at tick 24. Voice 6
   (track 1, program 36, row pitch `$07A8`) reads **`P=$1200`**; voice 5 (track 2, program 42, pitch
   `$1E00`) reads **`P=$0DF0`**. The app's old law `(keyIndex-1)` gave `$1051` and `$0CA6` — 181c and
   168c flat — and the native engine then applied the PSX bank's -76c residue on top. The two fixes:
   the sounding key is **keyIndex** (the `DEC Y` at `$0CE6` indexes the pitch table, not the key), and
   a native BRR row carries **no PSX tune** (`sdsp_engine.cpp` zeroes `sample.tuneCents` for encoding
   `brr`). Against the same registers the corrected law lands voice 6 at **−3.9c** and voice 5 at
   **−61c** (voice 5 is inside the driver's documented low-key stretch). Pin:
   `tests/mmx2_spc.cpp` `testLivePitchRegisters`.

10. **THE ECHO REGISTERS WERE SWAPPED, AND THE ARAM BUDGET DOUBLE-COUNTED.** The S-DSP map is
    `$0D = EFB` and `$7D = EDL`; the snapshot reader took `$0D` (`$3C`) as a 12-unit delay and `$7D`
    (`$02`) as feedback. All 32 snapshots agree on `EDL $02` (32 ms), `EFB $3C`, `ESA $F0`, `EON $00`,
    `FLG $00`. The old read allocated a 24 KiB echo (the ARAM pane's red "143%") and played every song
    with a short, nearly dry echo. Both are fixed: the decoder reads the right registers, and the ARAM
    samples figure is now the **union of the resolved DIR spans** (two rows can name the same sample)
    rather than the sum of row lengths. Weather Wizard now reads **49K / 64K (77%) NORMAL**, echo 4 KiB
    (was 92K / 64K (143%)). Pins: the test's echo report reads `EDL 2 x 16 ms, EFB 60`.

11. **THE CYMBAL IS FIXED-PITCH PERCUSSION, NOT A ROOT CHANGE — CORRECTED 2026-12-10.** The
    earlier root-81 fix was overfit. It came from the Title snapshot's voice 1 `P=$1090`, but that
    voice is STOPPED at tick 24 (prog cell 0) and the register is a stale write. A corpus audit
    against every snapshot's live DSP PITCH shows root 81 is **3-4 octaves flat** at keys 84-90
    (the owner's "tuning for all songs is bad"), while the live register itself stays near
    `$1000-$1090` across keys 77-90 — the cymbal is **fixed-pitch percussion**, so no per-row root
    can track it. The `$1200-$121F` rows now carry `fixedPitch`; the projection plays those notes
    at the row's unity root and the bank root stays on the formula (45.85). Pins:
    `cymbal row: landedRoot=46.0` and `cymbalFixed`. The earlier Title key-82 spectrum difference
    is sample/loop content, not the row root (the effect loop is cleared below).

12. **THE DRIVER'S OWN RELEASE WAS DROPPED — FIXED (2026-12-10).** Title carries **88 `$1D`
    ReleaseRate events** with operands 19-25, which are GAIN exponential rates. The projection
    ignored them, so every released note used the S-DSP's fixed 8 ms key-off — the owner's "there's
    supposed to be more release on the notes when they are released" and SFX 25's staccato. The
    lanes now take the command's own rate: `gainDecayToSilenceMs(19) = 1.77 s` through
    `gainDecayToSilenceMs(25) = 0.44 s`. Title's max envelope release is **1.768 s** (was 0.008 s);
    pin `title-screen max envelope release: 1.768 s`.
13. **SFX 25 IS A 13-NOTE ARPEGGIO, AND EFFECT SAMPLES ARE ONE-SHOT.** The SFX synth copied only
    the block's first note byte, so the 1-up was one staccato blip; copying the block's full
    track-0 stream through its `$17` END gives **13 notes / 144 ticks**. The block samples' END
    blocks carried the LOOP bit, which sustained a tone under the effect; the synth now clears it
    (pin `the effect sample is one-shot`). `--snes-sfx 24` (catalogue SFX 25) opens the 13-note
    arpeggio; its stream carries one `$1D` release (operand 25 -> 0.44 s), so the notes ring rather
    than snapping. The header is eight pointers (item 19); the default SFX instrument row remains the open envelope source.

14. **THE `$1A` LFO WAS DECODED BUT NEVER PROJECTED — FIXED (2026-12-10).** The decoder emitted
    `Lfo` events; the projection only handled N-SPC's `VibratoOn`, so MMX2 had no vibrato at all.
    VGMTrans's `CapcomSnesDefinitions.h` supplies the law: rate = amount × 1000/16384 Hz (rate 100 =
    6.10 Hz), depth 0-127 maps to 0-1200 cents peak-to-peak. Title's `$1A 00 05` now yields a
    **47.2-cent / 6.10 Hz** lane (pin `title-screen vibrato`). Type 1 (tremolo) and type 3
    (reset-on-note) are still not projected.
15. **THE SFX SAMPLE RANGE WAS TOO SHORT — FIXED (2026-12-10).** 20 of the 39 SFX blocks point at
    samples in the shared BRR region (`$4160`, `$451C`, `$501F`); the synth copied only to `$3400`
    and fell back to a 2-block click. The copy now runs to the bank boundary and accepts shared-BRR
    starts. SFX 25 (the 1-up) changes from the click to a real shared sample: peak 0.409 (was
    0.165), still 13 notes. The 16-byte header's per-effect volume/pitch parameter words and the
    per-song rows 42-47 without a sibling `.spc` are the remaining sample gaps.

16. **THE PER-SONG ROWS 42-47 NO LONGER NEED A SIBLING `.spc` — FIXED (2026-12-10).** The shared
    cartridge bank stops at row 41; rows 42-47 (DIR slots 42-47 + their BRR) are a per-song upload.
    The 32 snapshots carry those uploads, and every valid BRR was found byte-for-byte in the ROM
    (Weather Wizard: `$5A654`, `$5C035`, `$5C924`, `$5F3B8`, `$61EC2`; slot 43 appears twice and the
    full-sample match picks the right one). `mmx2_rom_per_song_banks.h` maps the 16-byte song header
    to the six rows; `buildMmx2RomSongSpc` writes the DIR slots, rows and BRR at the snapshot's ARAM
    addresses. A ROM opened from a folder with no `.spc` files now reports **48 rows, 0 skipped**
    (Weather Wizard and song 20) where it was 41; ARAM 47K/64K, engine active. Pins: 48 instruments,
    program 40 -> DIR `$28`, program 42 -> DIR `$2A`.

17. **THE ROM ROUTE'S ECHO STATE IS PER-SONG TOO (2026-12-10).** The synth hard-coded `EVOL $E0/$E0`,
    `EON $FF`, `EFB $3C`, `EDL $02` for every song; the snapshots carry per-song values (Weather
    Wizard: `EVOL $29/$04`, `EON $00`). The 32-entry table now carries the six DSP echo bytes and
    `buildMmx2RomSongSpc` writes them. Weather Wizard's no-sibling ROM render: peak **0.477 -> 0.387**
    and clicks **169 -> 12**, against the snapshot's **0.329 / 5**; RMS 0.052 vs 0.045. The plan is
    identical (916 notes, 156.25 BPM, 48 rows); waveform correlation is not a clean parity metric
    (echo phase), but the level/click match improved. The shared bank/sample bytes still need a
    row-by-row comparison against the snapshot to close the remaining difference.

18. **TREMOLO (LFO `$1A` TYPE 1) — PROJECTED (2026-12-10).** VGMTrans's Capcom spec gives tremolo
    rate = byte x 2 x 1000/16384 Hz (twice the vibrato step) and depth through the Capcom volume
    curve (`calculateTremoloScalarAtTroughV2`, peak 250, NoBoost). The projection now emits
    `HubTremolo`; the schedule carries it and the S-DSP engine applies a sine gain whose trough is
    `depthDb` down (peak nominal). Songs with type 1: `04` 6 lanes, `13` 16, `15` 5; their operands
    are small, so the measured max depth is 0.1-0.6 dB. Pins: the three `tremolo plan` lines and
    `tremLanes > 0`. The audible depth of those operands is subtle by the driver's own values.

19. **THE SFX 16-BYTE HEADER IS EIGHT POINTERS, NOT PER-EFFECT PARAMETER WORDS (2026-12-10).** The
    goal assumed the 16 bytes carried sample/pitch/volume/ADSR. Measured across all 39 blocks: each
    header is eight little-endian pointers; **237/273** tracks 1-7 point at a single `$17` END byte,
    and the other 36 resolve inside the block to command/note bytes (`$1C`, `$05`, `$01`) — real
    track streams for multi-track effects. Track 0 points at the effect's sample table (block 0:
    `$1910`, first entry `$2E7D`) or its stream. The effect's note/key/length is the byte at
    `block+$10`; the sample is track 0's first table entry (or `block+$18` when track 0 is a
    stream). There are no volume/ADSR words in the header; the envelope/volume is the default SFX
    instrument row. Pin: `sfx headers: 39 blocks, 237/273 END, 36 other` and every pointer resolves.
    The remaining SFX fidelity is the driver's SFX default instrument, not a header decode.

20. **THE SYNTHESIZED SFX `.spc` IS A DECODE CONTAINER, NOT A BOOTABLE SNAPSHOT (2026-12-10).**
    `--snes-effects` refuses MMX2 (FF4/FF5/FF6 only), so SFX 25's image was dumped from the test
    (`AKSEQ_MMX2_DUMP_SFX`) and rendered through SPCPlay: **1.5 s, peak 0, RMS 0**. The app decodes
    the same image and renders **13 notes, peak 0.409**. `buildMmx2RomSfxSpc` places the sequence
    header/tracks/DSP but does not reproduce the driver's post-load zero-page state, so the real
    driver's boot PC never starts the effect. The oracle is therefore valid for music snapshots
    (Title: 18 s, peak 18657) but not for this synthetic SFX container. The per-effect envelope must
    be measured from a real in-game SFX capture; the default SFX row remains open.
    The ROM does carry `GAME START / PASS WORD / OPTION MODE` (`$30EAB`+) and `SOUND MODE`
    (`$31194`) strings, but on the USA ROM Start on the title goes directly into gameplay and
    Select advances the opening demo; no retail sound-test route was reached, so those strings
    look like a debug menu. A real SFX 25 capture needs a known trigger or debug code.

21. **THE LIVE SFX DEFAULT ROW IS GAIN $B2, VOL $4F — CAPTURED (2026-12-10).** A Mesen gameplay
    capture of the buster (B button) shows the SFX voice switching to **ADSR1=0 (GAIN mode),
    ADSR2=$E0, GAIN=$B2, VOL=$4F** (the music voices carry ADSR1=$FF). `GAIN $B2` is exponential
    rate 18, a long decay, not the 8 ms ADSR release. `AkaoArticulation::driverGain` and
    `envelopeLaneFromSdspGain` now model it; the SFX synth writes the captured row and a `$07 $4F`
    volume. SFX 25's envelope sustain-decay is **1.39 s** (was 0.008 s), peak 0.264, still 13 notes.
    Pin: `sfx 25 envelope sustain-decay: 1.39 s`. The per-effect sample/pitch selection remains
    the block's own table entry; this row closes the default SFX envelope.

22. **CHANNEL 4'S SLURS NOW GLIDE WITHOUT `$0D` (2026-12-10).** Title's track 4 carries a slurred
    run `82,81,80,...,70` (raw continuation=1) but **no `$0D` PortamentoTime**. The old projection
    tied the run into one held note (plan: 47 notes, **0 slides**). The driver's slur is a legato
    glide; with no stated rate, the projection now glides over the target note's own duration.
    Plan: **10 slides**, first `36 len=2 -> 81`, through the run. Pin: `channel 4's slur run glides
    instead of one held note`. The Capcom ADSR matrix (A/D/S/SR + key-off GAIN as a distinct view)
    and the residual flat pitch remain open.

23. **THE LOW-KEY STRETCH — ADDED (2026-12-10).** The linear pitch formula has no stretch; the
    live Title registers measure voice 5 at key 34 **-61c** flat and voice 6 at key 62 **-3.9c**.
    Capcom notes below key 62 now add 2 cents per semitone (0 at/above 62), skipping fixed-pitch
    rows. Title track 2's first plan pitch is **34.56** (was 34.00); the effective-pitch pin now
    measures voice 5 at **-5.1c** (was -61.1c) and voice 6 at **-3.9c**. Pins:
    `track 2 first plan pitch: 34.56` and `live pitch voice 5: app=3558 live=3568 -5.1 cents`.
24. **CAPCOM ENVELOPE SHAPE (owner's Chipsynth observation).** Note-on is ADSR1 `$7F`/ADSR2 `$E0`
    (A=F, D=7, S=7, SR=0; the bank rows carry `$FF/$E0`, whose bit 7 is the ADSR enable). On
    key-off the driver switches to GAIN mode (ADSR1=0, S=7, SR=0). The engine's release is already
    the **GAIN exponential** (`releaseFactorFor` picks the measured `gainDecayToSilenceMs` rate),
    and `$1D` feeds its rate. What is still generic is the **ADSR matrix UI**: it edits the 8-field
    descriptor, not the Capcom A/D/S/SR + GAIN view; that is the next UI change.

25. **PROGRAM ROW ALIGNMENT FIXED — TITLE'S STRINGS ARE SC 2E (2026-12-10).** The instrument
    decoder skipped blank rows and stopped at the first invalid one, so the vector compacted while
    the program number still meant the raw table row. Title row 45 is blank, so program 46 read
    raw row 47 (**SC $2F**, a tone) instead of row 46 (**SC $2E**, synth strings). The decoder now
    keeps all 48 raw slots with `valid` flags; the bank builder skips invalid rows by flag. Title
    program 46 -> row 46 / DIR `$2E`, pinned.
26. **THE KEY-OFF GAIN IS CARRIED ACROSS PROGRAM CHANGES (2026-12-10).** The default Capcom
    release is the driver's rate 17 (~2.65 s); `$1D` updates a track-level value and the new lane
    at each program change/drum restore uses it, instead of falling back to the row's 8 ms ADSR
    release. Track 6's `$1D` operand 31 (0.055 s) is the driver's own fast cymbal release, not a
    missing default. Pin: `min release > 0.02`, plus the carried rate.

27. **THE MMX2 LOW-KEY PITCH CLAMP IS `$0CA0` (2026-12-10).** Weather Wizard's row 42 at key
    25 reads live **P=$0CA1**, not the linear law's much lower value: the driver stops the bass
    at a floor. The engine now clamps MMX2 `baseStep32k` to **`$0CA0`/4096** (other families keep
    their 1/4096 floor). Measured: that bass was **-798c** flat; now it sits within a cent of the
    live register. Weather Wizard's full-mix oracle f0 median improves **-684.8c -> -403.9c**
    (Title -16.0c). The remaining -404c is other samples/harmonics, not the low-key law; the next
    step is per-row root correction from stable oracle f0 windows.

28. **MUSIC ECHO WAS SILENT; THE SFX PATH WAS NOT (2026-12-10).** The snapshot reader copied the
    DSP block literally: every music snapshot has `EON $00` and `EVOL $00`, so `routingMask` was 0
    (no voice sends) and `volume` was 0 (no return). The SFX synth hard-codes `EON $FF`/`EVOL $E0`,
    which is exactly why effects echoed and music did not. The driver's `$1C` handler routes every
    voice, and the boot EVOL `$B0/$50` gives the AKAO half-scale 88. `decodeMmx2Spc` now sets
    `routingMask = $FF` and `volume >= 88`; the ROM per-song override keeps EFB/EDL/FLG but uses
    `EON $FF` and at least `$B0/$50` EVOL. Pins: music echo routes every voice and has a return
    level. The snapshot-oracle still plays its own zeroed echo, so this is a deliberate divergence
    from the snapshot's boot DSP state, not from the driver's routing.

29. **"INVERTED ECHO" IS SIGNED EVOL L, NOT A SWITCH (2026-12-10).** The S-DSP EVOL L and R
    (`$00`/`$10`) are signed: MMX2's boot **L=$B0 = -80 (inverted), R=$50 = +80 (normal)**. The
    decoder read the eight **voice VOL** registers (`$00,$10,...`) and masked bit 7, so `$B0` became
    `$30`, the sign was lost, and the app played both echo channels in phase. `SnesEchoState` now
    carries `volumeLeft/volumeRight/volumeSplit`; the hub and `SnesEcho` apply the signed value per
    channel to the wet return. The boot fallback is `-80/+80`, and the SFX/music synth writes
    `$B0/$50` instead of `$E0/$E0`. Pins: `music echo keeps EVOL L $B0 inverted and EVOL R $50
    normal`. This is the Chipsynth "inverted echo" the owner saw.

## 237.10a The open-path round (2026-12-08, the owner's "I can't open the music yet")

The shell route landed (`openSpcBytes` probe block + `openMmx2Spc`, the Lufia route's shape) and
the first `--spc` check caught a REAL defect the unit gates could not see: the route landed the
8-track model correctly, but the session's output target — with no writer under `mmx2` — fell to
ff7, and the load path's chord adaptation (`maybeOfferTargetAdaptation` →
`applyAdaptedHubToSession`) REPLACED the document with an ff7-shaped hub projection: the report
showed 24 single-note tracks of "Instrument 46" where the driver decoded 8. The screenshot is the
receipt (`scratch/mmx2/open_mmx2.png` vs `open_mmx2_fixed.png`). The fix is the SD2 precedent
(docs/133): a `PendingSnesOutputDriver` stub registered under the `mmx2` id so the same-id target
rule resolves to the family itself and the adaptation path never fires. The catalogue row's
`writesSpcSnapshot` stays FALSE until a real writer emits bytes.

## 237.9 Open facts (`[?]`)

1. **echoParam preset table** — `(arg1, preset)` values observed (`preset ∈ {1,2,14,17,18,23,27,28,
   30-33}`), table not located in the driver; echo playback uses the boot registers only. Not
   projected; the import reports it.
2. **The driver's repeat-slot runtime semantics** (the exact re-arm law that let two tracks run away
   under VGMTrans's slot model — `15 Dust Devil` t5, `21 Base of Operations` t2) — unmeasured; the
   reader does not need it (cover-once), but a player-side exact-loop replay of nested slots would.
3. **`$196C-$3400` and `$3400-$3860`** ARAM regions — extents verified, contents unattributed.
4. **SFX cluster** — the `$89:$8C34` blocks are `[16-byte header][track 0 byte][tracks 1-7 END]
   [sample]`, not full sequences. The synth now copies the block's **full track-0 stream** through
   its `$17` END (SFX 25 = 13 notes / 144 ticks) over the block's own sample (DIR slot 43, row 0,
   program 0, octave 5; slot 43 is the free DIR gap, row 0 is expendable in an SFX image), and it
   clears the sample's END LOOP bit so the effect is one-shot rather than a sustained tone. The 39
   rows are listed under Sound Effects and play. **Still open:** the 16-byte header's per-effect
   volume/pitch parameter words and the quiet row 0 are not decoded.
5. **Per-song DIR entries and BRR for rows 42-47** — the shared cartridge bank holds rows 0-41 only;
   the six per-song rows are now carried (see §237.10d item 7) but their samples are a per-song upload.
   A sibling `.spc` supplies the complete bank; the ROM-only structural upload stream is the open item.
6. **Global pitch (`-2` semitones by ear)** — no offset applied; the whole-mix estimators are
   ambiguous. Measure the live DSP PITCH register for a named voice (Mesen) against the engine's
   register at the same tick before changing the key law.
7. **The 65816 upload table** — not found (§237.8); irrelevant to the scanning reader.
8. **Residual decode desync tails** — a handful of low-count nonsense rows in the corpus-wide
   echo/LFO histograms (my cover-once scanner walking past a loop into the next track's data
   before the revisit check catches it). Per-track decodes for the product stop at their own
   end/revisit; quantify with the emulator once a runnable snapshot or reconstructed `$FF`-page
   exists.
7. **Mega Man X2 decomp link** — the owner's message carried no URL; if it names a different
   disassembly than the two above, fold its labels into §237.2 and the open rows.

## 237.10 Pipeline rows (R0.0, docs/189)

- **Input:** `RomImage` (`.sfc`, LoROM) — primary container; `SpcSnapshot` supported by the same
  parser (ARAM layout is the format's native shape). One document = one validated sequence block.
- **Hub:** notes/loop/tempo lanes per track; instruments → 42-row map with `HubSample::encoding =
  brr` (source encoding kept, docs/189 D189-4); velocities constant (no velocity events) —
  reported, not defaulted per-note. Echo preset `[?]` = named "not projected" line.
- **Output:** playback is the S-DSP (`isSdspHardwareVersion` = true) via the existing SNES engine
  fallback; no MMX2 writer this round (source-only family, like N-SPC/Suzuki/Lufia). Target policy:
  own id `mmx2` registers no writer → same-id rule falls to the session default target, and the
  report says so.
