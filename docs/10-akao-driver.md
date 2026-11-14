# 10. The FF7 AKAO driver — everything established so far

This is the reference for what the driver does, as opposed to what the file format contains. Everything
here is either read out of the game's own data, measured across all 90 songs, or quoted from a public
source. **Anything inferred is marked as inferred**, and anything unknown is listed as unknown at the
end rather than left to look settled.

FF8 and FF9 are supported now and have their own references (`docs/61`, `docs/69`–`docs/72`); this
document remains the FF7 driver's reference.

---

## 10.1 Container and format

| | |
|---|---|
| Container | PSF1: a zlib-compressed PS-X EXE, then `[TAG]` text |
| Integrity | CRC-32 over the compressed program bytes |
| Library | a MiniPSF needs its `_lib` **beside it**; the flattened image is library + overlay |
| Signature | `AKAO` at the sequence offset |
| Header | `0x14` bytes |
| PPQN | **48** ticks per quarter note |
| Census | 90 songs, 245,107 events, 96,430 notes, **0 unmodelled, 0 unknown reachable** |
| Tracks | max **24** (`417 World Crisis`), none above the SPU's 24 voices |

All 90 songs declare a `length` tag; 80 also declare `fade`.

> The notes figure read `96,411` until 2026-10-11. `psfinfo --decode FF7PSF` now reports **96,430**, and the
> 19-note difference is exactly the `0x83` bytes the tie-boundary correction moved from `Tie` to `Note`
> (docs/14 §5): counting `op 83` across the 90 files gives **19**, in `115 Oppressed People` (2),
> `402 Weapon Raid` (4) and `417 World Crisis` (13) — the same three songs the decoder's own comment names.
> The events figure and everything else in the census are unchanged.

## 10.2 Note encoding

A note is a single byte `op` in `0x00..0x82`:

```
pitchClass = op / 11          // 0..11
durationIndex = op % 11
key       = octave * 12 + pitchClass
deltaTime = kDeltaTimeTable[durationIndex] = {192,96,48,24,12,6,3,32,16,8,4}
```

The **tick advances only on a note, tie or rest** — nowhere else in the stream.

Category split, and it is off by one from what it looks like:

```
isRest = op >= 0x8F
isTie  = !isRest && op >= 0x84
```

> **Corrected 2026-10-11: this block read `op >= 0x83`.** `0x83` is not a tie — it is the last note,
> pitch class 11 (B) at duration index 10, because `0x83 / 11 = 11` and `0x83 % 11 = 10`. The rule is
> `op >= 0x84`, giving eleven tie lengths, and the reason is in docs/14 §5 (BRR890's decompiler uses
> `(status - 0xF0) * 11`, so a note byte is always a multiple of 11 and `0x83` can never be one).
> The old reading deleted that chromatic step from three songs: counting `op 83` over the 90 files
> gives **19**, in `115 Oppressed People` (2), `402 Weapon Raid` (4) and `417 World Crisis` (13) — the
> same 19 notes by which the census total in §10.1 moved.

**A tie has no sound of its own**; it extends the note before it. `0x86` alone occurs **5,128 times**
across the set, so ties are not a rarity to be tolerated — they are load-bearing.

Sounding duration is `deltaTime - 2` **unless slur or legato is on**. That minus two is the driver
cutting the note just before the next one starts, which is exactly the behaviour described below.

## 10.3 The opcode table

Operand counts as the decoder reads them. This is what the stream actually contains, verified by the
census reaching zero unknown.

```
0xA0 End                    0      0xB0 AdsrDecaySustain     2      0xC0 Transpose              1
0xA1 ProgramChange          1      0xB1 AdsrSustainRate       1      0xC1 TransposeRel           1
0xA2 NextNoteLength         1      0xB2 AdsrReleaseRate       1      0xC2 ReverbOn               0
0xA3 Volume                 1      0xB3 ResetAdsr            0      0xC3 ReverbOff              0
0xA4 PitchSlide             2      0xB4 Vibrato              3      0xC4 NoiseOn                0
0xA5 Octave                 1      0xB5 VibratoDepth         1      0xC5 NoiseOff               0
0xA6 OctaveUp               0      0xB6 VibratoOff           0      0xC6 PitchModOn             0
0xA7 OctaveDown             0      0xB7 AdsrAttackMode       1      0xC7 PitchModOff            0
0xA8 Expression             1      0xB8 Tremolo              3      0xC8 LoopStart              0
0xA9 ExpressionFade         2      0xB9 TremoloDepth         1      0xC9 LoopUntil              1
0xAA Pan                    1      0xBA TremoloOff           0      0xCA LoopAgain              0
0xAB PanFade                2      0xBB AdsrSustainMode      1      0xCB ResetVoiceEffects      0
0xAC NoiseClock             1      0xBC PanLfo               2      0xCC SlurOn                 0
0xAD AdsrAttackRate         1      0xBD PanLfoDepth          1      0xCD SlurOff                0
0xAE AdsrDecayRate          1      0xBE PanLfoOff            0      0xCE NoiseOnDelay           1
0xAF AdsrSustainLevel       1      0xBF AdsrReleaseMode      1      0xCF NoiseDelayToggle       1

0xD0 LegatoOn               0      0xE8 Tempo                2      0xF4 OverlayVoiceOn         2
0xD1 LegatoOff              0      0xE9 TempoFade            3      0xF5 OverlayVoiceOff        0
0xD2 PitchModOnDelay        1      0xEA ReverbDepth          2      0xF6 OverlayVolumeBalance   1
0xD3 PitchModDelayToggle    1      0xEB ReverbDepthFade      3      0xF7 OverlayVolBalanceFade 2
0xD4 PitchSideChainOn       0      0xEC DrumOn               2      0xF8 AlternateVoiceOn       1
0xD5 PitchSideChainOff      0      0xED DrumOff              0      0xF9 AlternateVoiceOff      0
0xD6 PitchToVolumeOn        0      0xEE Jump                 2      0xFD TimeSignature         2
0xD7 PitchToVolumeOff       0      0xEF CpuConditionalJump   3      0xFE Measure               2
0xD8 Tuning                 1      0xF0 LoopBranch           3
0xD9 TuningRel              1      0xF1 LoopBreak            3
0xDA PortamentoOn           1      0xF2 ProgramChangeNoAttack 1
0xDB PortamentoOff          0
0xDC FixedDuration          1
0xDD VibratoDepthFade       2
0xDE TremoloDepthFade       2
0xDF PanLfoFade             2
```

`0xE0..0xE7`, `0xF3`, `0xFA..0xFC` and `0xFF` have no name here and are **never reached** — the census
is the evidence for that, not an assumption.

## 10.4 Modulation: `0xB4`/`0xB5` and `0xB8`/`0xB9`

**This was got wrong for several rounds, and the correction is the most useful thing in this file.**

The count across the FF7 set:

| opcode | events | operands |
|---|---|---|
| `0xB4` Vibrato | **1077** | delay, rate, **shape** |
| `0xB5` VibratoDepth | **1075** | depth |
| `0xB6` VibratoOff | 7 | — |
| `0xB8` Tremolo | 9 | delay, rate, **shape** |
| `0xB9` TremoloDepth | 7 | depth |
| `0xBA` TremoloOff | 1 | — |
| `0xBC` PanLfo | 14 | rate, shape |
| `0xBD` PanLfoDepth | 9 | depth |

**`0xB4`'s three operands are delay, rate and SHAPE — not delay, rate, depth.** Two independent
reasons:

1. `0xB5 VibratoDepth` exists as its own opcode with one operand. If `0xB4`'s third operand were the
   depth, `0xB5` would be redundant.
2. The counts are paired: 1077 against 1075. They are a set-up followed by a depth, which is what a
   real usage census looks like when two opcodes belong together.

The earlier code read that third operand as the depth, which had two consequences at once: the
modulator **shape was discarded**, and a shape index — **6, in 976 of the 1077 `0xB4` events** —
**overwrote the real depth of 10** that arrived separately. The observed operand values:

```
0xB4:  delay 96  rate 1  shape 6     ×976        (then delay 48, delay 24, shape 1, shape 5, shape 0)
0xB5:  depth 10                      ×977        (then 15, 5)
0xB8:  delay 0/1/24/96/255  rate 1..10  shape 0/5/6/10
0xB9:  depth 20/30/40/60/100/120
```

**This matches the FF4/FF5/FF6 MML driver**, where vibrato is set with a delay, a speed and a depth and
applies as the default for subsequent notes. The FF7 driver splits the same information across two
opcodes.

`0xB4`'s delay is in **ticks** and is folded into the cue's frame, so the LFO starts that many ticks
after the event. It is not an immediate state change.

### The shapes are RESOLVED — this section used to say they were unknown

> **Corrected.** This section previously read *"Shapes 0, 1, 5, 6 and 10 are used… What each selects is
> not known. Every shape currently renders as a sine wave."* **That is no longer true and had been stale
> for some time**, which cost a round of research: a reader (the Lead, in the `0xF4` round) took it at
> face value and reported the shapes as an open problem after they had already been implemented.
>
> **What is actually true now.** All sixteen form indices are implemented as the driver's own amplitude
> tables in `core/include/akseq/play/lfo_forms.h`, generated from the driver's published `LFO_FORMS[]`
> (source and URL are cited in that header; the project did not derive the table and does not claim to).
> `LfoForm::value()` returns the raw amplitudes, so what the modulation modal plots is what will be
> played. The named forms include **FORM_01 square, FORM_00 staircase, FORM_09 triangle, FORM_08
> triangle-ramp, FORM_06 sine-ramp**, and index `0x0C` is the 256-entry pseudo-random form — carried, and
> reported as absent rather than approximated when unused.
>
> The full census, beyond the five shapes named above: `psfinfo --modulation` over all 90 songs gives
> shapes `0×1, 1×13, 3×14, 5×14, 6×1065, 10×2, 12×5`, rates `1×1071, 2×8, 3×28, 10×1, 11×2, 20×4`, and
> depths dominated by 10 (×1003). `[V]` Note that **shapes 3 and 12 are real and in use** (19 spans) and
> were not in the old list.
>
> **What remains genuinely open** is narrower and is listed in §10.9: whether the driver *normalises* the
> table's own scale, and the exact unit of the depth operand. The waveform question is closed.

## 10.5 Legato and slur

Two **separate** trigger switches, each on/off with no operands:

| | |
|---|---|
| `0xCC` SlurOn / `0xCD` SlurOff | **1576 / 1576 events** |
| `0xD0` LegatoOn / `0xD1` LegatoOff | **91 / 91 events** |

Both do the same thing to note length: with either on, the `duration - 2` shortening is **not** applied.
So the driver's default is **to cut a note just before the next one starts**, and legato or slur
suppresses that cut. A note's encoded duration already reaches exactly to the next note's tick, which
is why the cut is a constant two ticks rather than a computed overlap. **That is the only thing they
share — §10.5.3 measures what each one does to the attack, and they are not interchangeable.**

This is why the piano roll shows sustained notes where a real driver would cut them: the duration
encodes the full span, and the two-tick cut is the driver's, not the file's.

> **Corrected 2026-10-11.** This table used to say `310 / 245` and `9 / 5`. Those were **truncated
> censuses**: `--disasm` defaults to 48 events per track and hides the truncation (docs/20 §20.10.1),
> so an early walk saw about a fifth of the stream and cut spans in half — which is why the on and off
> counts did not match each other. Re-measured two independent ways that agree exactly:
> `psfinfo --histogram FF7PSF` (`0xCC` 1576, `0xCD` 1576, `0xD0` 91, `0xD1` 91) and a per-file
> `--disasm <file> 200000` walk (`scratch/verify/cut_census.py`, which mirrors the decoder's own rule at
> `core/src/codec/akao/akao_seq.cpp:276`). **Every SlurOn has a matching SlurOff**, so these are spans.

### 10.5.1 How much of the set is actually exempt from the cut

Both switches are track data, so the cut is present per note and switched off per phrase. Measured over
the 90 songs (`scratch/verify/cut_census.py`):

| | |
|---|---|
| songs with at least one SlurOn | **56** |
| songs with at least one LegatoOn | **13** |
| songs using either | **57** |
| notes in the cut (`delta - 2`) | 84,810 |
| notes exempt (slur or legato in force) | 11,620 |
| **exempt share of all notes** | **12.1 %** |

The exemption is not spread evenly: `417 World Crisis` is 41.5 % exempt, `410 The Countdown Begins`
38.3 %, `416 One-Winged Angel` 19.7 %, while many songs are 0.0 %. So "does this song get the cut?" has
a per-song answer that the sequence itself supplies, even though the *size* of the cut cannot be set
anywhere.

### 10.5.2 The driver's own output: the cut is real, and it writes the key-off twice

The reference model in §10.2 is a model. This is a measurement of the game's own driver, taken with the
PSF-SPU-Player's emulator core (headlessly, the driver is what a PSF *is*):

```powershell
& .\tools\psf_trace.ps1 -Psf 'FF7PSF\101 The Prelude.minipsf' `
    -Out scratch\verify\psf-prelude-gate.jsonl -Seconds 12 -RequireAkao
```

12 s of The Prelude, 4,776 undecimated SPU register writes, `akaoDetected=1`. Analysis:
`scratch/verify/gate_writes.py`, `gate_timeline.py`, `gate_dupes.py`, `gate_measure.py`.

Key-on / key-off register census: `KEYON_LO` 195, `KEYON_HI` 195, `KEYOFF_LO` 394, `KEYOFF_HI` 394 —
and the LO and HI registers are written **at the same frame** for each event. So there are **195 key-on
events and 394 key-off events: two key-off writes per note**, 543–724 frames apart, with the next key-on
723–1011 frames after the second. The key-offs carry a fixed voice-group mask (observed `0x2400` =
voices 10+13, `0x4800` = 11+14, `0x9000` = 12+15), so the writes are group writes rather than
single-voice ones. At the song's opening the first note is keyed on at frame 7,606 and keyed off at
13,260, and the next note is keyed on at 14,887: a **1,627-frame (36.9 ms) space** measured from the
first key-off, or **904 frames (20.5 ms)** measured from the second. Two ticks at this song's own
apparent rate is ~1,213 frames (27.5 ms), which the two readings bracket.

**Deliberately not claimed:** a tick count. Our tempo model and the driver disagree on this very song by
about 11 % (docs/17, "ALSO NOTED", line 3661), and the observed key-off instants do not land on our tick
grid — so the frame figures above are the measurement and any ×48-PPQN reading of them would inherit
that error.

**Open, and marked so:** *why* the driver writes the key-off twice is not established. A redundant
release write and "the paired voice's own note ending" are both consistent with the writes seen, and the
interval between the two varies (543 and 723 both occur for the same group mask), which fits the second
reading better without proving it.

### 10.5.3 Slur and legato are NOT the same, and the driver says so

Both suppress the cut, which makes them look interchangeable - and that is the whole of their
similarity. **Slur also removes the re-attack; legato does not.** Measured in the driver by A/B, on the
user's own files, by rewriting one opcode byte and tracing the result.

The patch is safe precisely because both switches have no operands, so the stream length and every byte
offset are unchanged: `0xCC` SlurOn is written as `0xCD` SlurOff, and `0xD0` LegatoOn as `0xD1`
LegatoOff, so the flag can never turn on and nothing else in the file moves. Tool:
`scratch/verify/patch_ops.py`. Each patched file decodes identically in every other respect - same
tracks, same 672 events, same 310 notes for Tango of Tears; same 957 for Farm Boy.

| trace | KEYON writes | KEYOFF writes | PITCH writes |
|---|---|---|---|
| `314 Tango of Tears`, slur **on** | 93 | 318 | 1060 |
| the same song, slur **off** | **167** | **358** | 1060 |
| `205 Farm Boy`, legato **on** | 455 | 492 | 5426 |
| the same song, legato **off** | 455 | **822** | 5426 |

20 s and 55 s traces. The two halves say different things, and that is the answer:

* **Slur changes the ATTACK.** With slur off the driver keys on **74 more times** while writing the
  *same* number of pitch values. Per note, frame 270727 of Tango of Tears
  (`scratch/verify/gate_sidebyside.py`):

  ```
  slur on    270727  PITCH v4 0x12F5             <- retune the sounding voice, no key-on
  slur off   270727  PITCH v4 0x12F5  ON v4      <- the same pitch, re-attacked
  ```

  and the same shape at 275370, 285652 and 290475. The difference is localised to the spans: the 1.5 s
  buckets before the first slur span are byte-for-byte identical in key-on counts, and every bucket
  inside a span differs by +4 to +18. `0xCC` is not decoration - the driver really does join the notes.
* **Legato does NOT change the attack.** With legato off the driver keys on **exactly as many times**
  (455, unchanged) and writes **330 more key-offs**. Only the cut comes back. That matches reading the
  legato span directly instead of by A/B: inside it, one voice took **127 key-ons and 16 key-offs** over
  12.8 s (notes joined), where the same song cuts a key-off per note outside.

So the rule is: **legato = "do not cut". Slur = "do not cut, and do not re-attack either"** - the
sounding voice is bent to the next key. That is what the user described from listening, what `Cue::slur`
implements (`core/src/play/player.cpp`), and now what the driver is measured doing. It also means the
player is right not to read the legato flag at all: the decoder has already applied legato's only
effect, its length.

**The note is not cut at the join and not re-attacked either - it is bent, and it runs on.** Per voice
over the same 20 s (`scratch/verify/gate_voicestats.py`), for the track the slur is written on:

| Tango of Tears, voice 4 | key-ons | pitch writes | pitches per attack |
|---|---|---|---|
| slur **on** | **9** | 126 | **14.00** |
| slur **off** | **126** | 126 | 1.00 |

Every other voice in the song has identical counts in the two traces, so the change is confined to the
slurred track. 126 written notes, 126 pitch changes, and one attack per fourteen of them: the voice is
attacked at the top of a run and then bent from note to note, so the cut at each intermediate boundary is
simply not written. The key-off masks say the same thing note by note - at frame 269642 the original
writes `KEYOFF 0x0008` where the patched copy writes `0x0018`, and the difference is exactly the slurred
voice's own bit, which the driver leaves out while a slur is in force. That is the shape the player
implements as one voice with one note-off: the pending note-off is retargeted to the end of each
slurred-into note rather than a second one being pushed (`core/src/play/player.cpp`). **Where exactly the
driver writes the single release is not established** - 41 key-off writes in the trace carry the slurred
voice's bit, and this analysis cannot yet separate the run ends from masks that name a voice already
silent.

**And "tie" is a third thing, not a synonym for slur** - the format has both, and they join notes in
different ways:

| | how it is expressed | pitch | what the driver writes |
|---|---|---|---|
| **tie** `0x84`-`0x8E` | a byte in the stream, carrying a length and no pitch | **cannot change** - the note before it simply lasts longer | nothing at all: the note before it is extended, so there is no new note to key on *(model - the tie path is gate-covered here but the driver's own tie handling has not been traced separately; slur has)* |
| **slur** `0xCC`/`0xCD` | a sticky flag over ordinary notes, each with its own pitch | **changes** - the voice is bent to each new note | a PITCH write per note, with no key-on |

So "a slur is a tie that can change pitch" is the right way to hold it, and the reason the driver must
write a pitch for a slur and must not for a tie is that a tie has no pitch of its own to write. Audibly
both keep one envelope running - no re-attack means the attack/decay in progress simply continues across
the join - which is why they feel like the same gesture.

**What this settles and what it does not.** It settles legato, which docs/22 §3.1.2 recorded as unknown.
It does not explain the doubled key-off write above, and the aggregate counts do not map one-to-one onto
notes - key-off masks are group writes and a voice can be reallocated mid-span - so the per-note
evidence is the load-bearing part of this section, not the totals.

**THIS IS THE SWITCH THE 2A03 IMPORT NOW USES** (2026-10-11, docs/39 §3.4). A NES note is a
per-note register write — full written span, envelope re-attacking — which is legato's shape exactly
and slur's opposite, so `nes_to_akao.cpp` opens every converted track with `0xD0`. The application is
gated on `config::MusicSystemDriver::legatoMode`, because the SNES AKAO V1 line has no such command
(`akao_snes_v1.cpp`), and the method note below is the reason a driver without it must be ASKED rather
than written to and ignored.

**A method note worth keeping.** The obvious way to neutralise a no-operand opcode is to overwrite it
with another one, and `0xF3` looks ideal: docs/02 §2.16 lists it as "unknown meaning, but harmless", and
our decoder walks it without complaint. It is **not harmless to the driver**. The same Tango of Tears
copy with its twelve slur bytes replaced by `0xF3` produced **22** key-on writes instead of 93 - the
music fell apart - while the patched file still decoded to the same 672 events and 310 notes. "Unknown
and harmless" is a statement about this project's decoder, not about the driver, and it should not be
used to build a control. Rewriting the switch as its own Off opcode (`0xCC` -> `0xCD`) keeps the driver's
parse intact, which is why that is the patch above.

## 10.6 Reverb

**The preset name is in the sequence header.** `Sequence::reverbType` is parsed already, and across the
FF7 set it is:

| type | songs | preset |
|---|---|---|
| 1 | 45 | Studio Small |
| 2 | 3 | Studio Medium |
| 3 | 33 | Studio Large |
| 4 | 9 | Hall |

**The register values are in the driver image**: a table of seven standard PSX presets at
`0x3B3F4..0x3B614` in the flattened library, each `0x44` bytes apart, in the standard order — so
`reverbType` indexes it directly. Room, Studio Small, Studio Medium, Studio Large, Hall, Space Echo,
Half Echo at those offsets in that order.

Control opcodes: `0xC2` ReverbOn (1755 events), `0xC3` ReverbOff (59), `0xEA` ReverbDepth (97, two
operands — observed `10240`), `0xEB` ReverbDepthFade (3 operands).

**The DSP is not implemented.** The published algorithm reads four comb addresses (`mLCOMB1..4`) that
it never writes, so the network is silent. See `docs/08` §8.12.1 for the full account of where that
stopped and what would unblock it.

### 10.6.1 What running the driver does and does not reveal

The reference machine can execute the driver and record every SPU register it writes, which ought to be
the direct route to the reverb coefficients. It is not, and that is worth recording so nobody spends
another afternoon on it.

`psfinfo --spu` runs the driver and reports its SPU accesses. At the default 2,000,000 instructions:

```
executed    : 2000000 instructions, 2470519 cycles, 4 VBlank(s)
final PC    : 0x800294A8   stopped: instruction budget exhausted
SPU accesses: 375 (183 write(s)); 167 distinct registers
```

Raising the budget fifteen-fold to 30,000,000 — 66 VBlanks — changes **nothing**:

```
executed    : 30000000 instructions, 37470519 cycles, 66 VBlank(s)
final PC    : 0x800294A8   stopped: instruction budget exhausted
SPU accesses: 375 (183 write(s)); 167 distinct registers
```

Identical access count, identical final PC. The driver reaches `0x800294A8` and stays there, so it is
past initialisation and looping. Everything it was ever going to write, it has written by 2,000,000
instructions.

**And what it writes does not include the reverb coefficients.** The 183 writes are almost entirely the
24 voices (volL, volR, pitch, startAddr, adsr1, adsr2). The only reverb-related registers are:

| register | actual role | writes |
|---|---|---|
| `0x1F801DA2` | reverb work-area base | 1 |
| `0x1F801DA6` | SPU transfer address | 2 |
| `0x1F801DA8` | SPU transfer data | 8 |
| `0x1F801DAA` | SPU control | 5 |

**The tool used to mislabel all of these as voice-26 and voice-27 registers**, because it assumed the
SPU register space is a contiguous run of per-voice blocks. It is not: voice registers stop at
`0x1F801D7E` (voice 23) and voices 24-31 live at `0x1F801E00`, so **everything from `0x1F801D80` to
`0x1F801DFF` is the control and reverb block**. That is named properly now, and the VALUES are printed
rather than only the write counts — which is what made the following readable.

### 10.6.2 What the driver actually writes, with values

```
0x1F801D80  main volume left            values: 0x0000 0x0000
0x1F801D82  main volume right           values: 0x0000 0x0000
0x1F801D84  REVERB OUTPUT VOLUME left   values: 0x0000
0x1F801D86  REVERB OUTPUT VOLUME right  values: 0x0000
0x1F801D8A  key on, voices 8-15         values: 0x00FF
0x1F801D8E  key on, voices 24-31        values: 0xFFFF 0x00FF
0x1F801DA2  reverb work-area base       values: 0xFFFE
0x1F801DA6  SPU transfer address        values: 0x0200 0x0202
0x1F801DA8  SPU transfer data           values: 0x0707 (eight times)
0x1F801DAA  SPU control                 values: 0x0000 0x0010 0x0000 0xC000 0xC020
```

**The reverb is switched off and its output volume is zero.** Bit 7 of `0x1F801DAA` is the reverb
master enable and it is never set — `0xC000` and `0xC020` set bits 15 and 14, not bit 7. And the
work-area base is written as `0xFFFE`, which in 8-byte units is `0x7FFF0`, the very top of SPU RAM:
psx-spx says writing the base also resets the work address to it, so this parks the reverb at the end
of memory, which is what "no reverb" looks like.

So **the driver's init does not set the reverb up at all**, and never writes the coefficients. It is
configured when a song starts, which the emulation does not reach — the driver idles at `0x800294A8`
and further budget changes nothing (§10.6.1).

**That leaves two things as inferences rather than readings**, and they are recorded as such: the
preset table's role, and this project's reverb wet level, which uses `0xEA`'s observed 10240 as full
wet. The driver cannot settle that number, because it never writes the register in the window we can
reach.

**Until that is resolved, the preset table's role is an inference**: it exists in the image, it is in
the standard order, `reverbType` indexes it, and none of that proves the driver reads it.

### 10.6.2 The driver's data area

Searching the region around the preset table found further structures, none of them yet identified.
They are recorded because they are there, not because they are understood.

Immediately **after** the preset table, at `0x3B658`, is a **16-bit linear ramp**: it begins
`0, 6, 13, 19, 25, 31, 38, …` and increments by 6 or 7 — an average of about 6.36 — for thousands of
entries, passing 1362 by `0x3B800`. It is linear rather than exponential, so it is **not** a pitch or
note table; those double per octave. The two halfwords immediately before it are `0x8000, 0x8000`,
which are the last preset's `vLIN`/`vRIN` — confirming that reading of the field.

Before the preset table, from about `0x3B310`, are runs of 32-bit values — `2, 3, 8, 7, 1, 0`, sixteen
consecutive `7`s, then a run of large negatives descending `-2, -1240, -1000, -2312, -3580 …`. They
have the look of parameter tables and none of them has been identified.

**None of this is the modulator shapes.** The search for those looked for wave-shaped runs of bytes and
found only noise, which is what a weak heuristic on undescribed data looks like. See §10.4.

## 10.7 Tempo

`0xE8` Tempo (two operands) and `0xE9` TempoFade (three). The player drives elapsed time through the
tempo map rather than assuming proportionality to the tick count, so a song that changes tempo reports
correct times.

## 10.8 Loops and the `LoopUntil` count

`0xC8 LoopStart` opens a repeat, `0xC9 LoopUntil` closes it, and `0xCA LoopAgain` repeats twice. The
decoder keeps a four-deep stack of `loopBegin`/`loopCounter` per layer, so loops nest.

**The `0xC9` operand is a repeat count, and it is a REAL count everywhere in this set.** This section
used to record the opposite — "always absent, 387 of 387 operand 0" — and that table was wrong:

```
WRONG (what this section said)         RIGHT (measured 2026-10-06, tests/diag_song.cpp)
0xC9 LoopUntil events: 387             0xC9 LoopUntil events: 1225
  operand 0x0: 387                        with a real non-zero count: 1225   every one
                                          counts run 2 .. 208
                                          102a alone: 86 events, all 86 real
```

**The old census printed `target`, which is always 0 for a `0xC9`, and read the zero as "no count".** A
measurement that cannot show the number you need is not a measurement — and because it agreed with itself
387 times it looked like evidence. It was then propagated into the player's loop expansion and into the
loop model in docs/11 11.2, which is how one mis-read field became three rounds of wrong reasoning.
`tools/psfinfo/main.cpp:471` already records the field confusion.

So `0` means 256 as the format says, the MML "a bracket with no number means loop forever" reading has no
evidence in this set, and the code after a `LoopUntil` IS reached once the body has repeated `count`
times — which is what the player does.

**The decoder deliberately does not unroll the body.** Re-emitting its events would give them the same
byte offsets, and gate G2 requires a track's event offsets to strictly increase — the gate caught
exactly that when it was tried. An editor also needs each byte to appear once. So the repeat is treated
as a **playback** fact and recorded on the track: `Track::loops`, `Track::loopPoint` (the byte offset of
the `0xC8`) and `Track::loopEnd` (the byte offset of the `0xC9`). The player unrolls it before building
cues, and carries the accumulated shift past the `LoopUntil` — without that the timeline folds, which was
the "completely broken" 102a report. See docs/11 12.12 and `tests/playback_window.cpp`.

`tests/playback_window.cpp` asserts this, and `docs/11` §11.2 records where the project's loop model
deliberately diverges from a strict driver reading, and why.

## 10.9 What is still unknown

- **The modulator shapes** (§10.4). Which of 0, 1, 5, 6, 10 is a triangle, a sine, a saw or a step.
- **The rate unit.** `0xB4`'s rate is observed as 1 almost always. Whether that is an index into a
  table of periods, or a frequency, is not established.
- **The depth unit.** Read here as sixteenths of a semitone for vibrato and of full scale for tremolo,
  which is an inference, not a reading.
- ~~**`0xDD` VibratoDepthFade and `0xDE` TremoloDepthFade**~~ — **implemented**. The operands are
  `length` and `target` (a raw length of 0 meaning 256), and every event in the collection is
  `length 36, target 0` preceded by a maximum depth: a strong vibrato that settles as the note holds.
  Applied in the Player as a run of instant depth values, mirroring the `0xA9` fade. **All 14 are in
  `408 Hurry, Faster!`.** docs/11 §11.15.
- **The reverb send routing**, and how `0xEA`'s depth maps to wet and dry.
- **`0xC2` ReverbOn appearing 1755 times**, usually at tick 0. Whether repeated ReverbOn is idempotent
  or restarts something is not known.
- **Noise** (`0xC4`/`0xC5`, `0xAC` NoiseClock, `0xCE`/`0xCF` delays) and **pitch modulation**
  (`0xC6`/`0xC7`, `0xD2`/`0xD3`) are decoded but not synthesised.

## 10.10 Sources

- The sequence format, opcode table, note encoding and every census figure in this document: this
  project's own decoder and tooling, over the user's own FF7 PSF set.
- The SPU reverb algorithm and the ten standard presets: the open source **lv2-psx-reverb** by Michael
  Panzlaff (ISC), which documents itself as carrying the presets "used in most games". The seven
  entries in the FF7 driver were located by searching the flattened image for those known patterns.
- The delay/speed/depth structure of FF4/FF5/FF6 vibrato: the user's own knowledge of that driver.

## 10.11 The sample bank is SHARED — document it once, not 90 times

**All 90 songs in the set use exactly one bank.** `psfinfo --bank` over every song, comparing the full
dump **except its first line** (which is the song's own filename), produces **one** distinct result:

```
distinct BANKS (ignoring the filename line): 1 out of 90 songs
  90 song(s), e.g. 101 The Prelude.minipsf
```

Every song reports the same header and the same 93 articulations:

```
  SPU destination 0x01010   sample section 483216 bytes at image +0xE0010
  93 articulation(s)
```

That is what a shared `.psflib` means: the sample bank lives in the library beside the songs, and each
`.minipsf` is a sequence that points at it. **So the manual pass over FF7's samples is 93
articulations, not 90 x 93** — one table, and it is already printed by:

```
psfinfo --bank "101 The Prelude.minipsf"
```

**Two wrong answers were produced before this one**, both by comparing the wrong thing, and both worth
recording because they are easy to repeat:

1. Grouping by a hash of the articulation rows reported **90 distinct banks**, because
   `string.GetHashCode` is not a stable content hash across instances the way one expects.
2. Comparing the **whole** dump reported **90 distinct banks** again, because the dump's first line is
   the song's filename — so every dump differs trivially.

Only comparing the body, with the filename line removed, gives the true answer. The measurement was
right both times; my comparison was not.

## 10.12 The driver's init COMPLETES, which is why the reverb level is an inference

Earlier rounds recorded that the driver "idles at 0x800294A8". Disassembling that address shows it is
**not** the idle at all — it is `bne $v0, $zero, -3`, a **wait-for-flag** inside a subroutine, followed by
`jr $ra`. The tool reports the real idle separately, and it is worth reading:

```
0x801B81C8  1000FFFF  beq $zero, $zero, -1     ; branch to ITSELF
0x801B81CC  00000000  nop
0x801B81D0 ..  all zeros                       ; padding
```

`beq $zero, $zero, -1` is an **unconditional branch to its own address** — `while (true);`. That is the
PSF spec's documented idle loop, and its meaning is **not "waiting" but "finished"**: the program has
run to completion and parked.

**So the driver's initialisation genuinely completes**, and it never writes the 32 reverb registers
during that run. The reverb is configured when a **song** starts, which is driven by the game loop —
code the emulation never executes, because the emulator is handed the driver without the game.

Two consequences:

1. **The preset table's role and the wet level are inferences**, and they stay that way. That is not a
   gap in effort; it is a gap in reachable code. docs/08 8.12 says the same about the level, and it is
   why the level became a **setting** (`reverbWet`) rather than a defended constant.
2. **The earlier "idle" claim was imprecise.** `0x800294A8` is a spin, but it is a *subroutine's* spin,
   not the program's end. Reading the right address took one extra command, and the two look identical
   if you only see "the PC stops moving".

**A note on how to tell them apart**, because it matters for anyone reading the emulator's output: a
self-branch with an offset of `-1` and no exit (`beq $zero,$zero,-1`) is the program parking; a
conditional branch on a register (`bne $v0,$zero,-3`) is a spin, and something is expected to change
that register.

**`psfinfo --mips` now reports both**, so the distinction is visible rather than something a reader has
to know:

```
idle loops  : 1 self-branch+nop pattern(s)  (the pattern the PSF spec documents)
              0x801B81C8
short loops : 125 short backward conditional branch(es)  (ordinary loops, not the end)
              the IDLE loop above is the only one that means the program finished
```

**The second line is deliberately NOT called "wait loops"**, which was my first wording. A short
backward conditional branch is usually just a small loop — this driver has **125** of them — so calling
them waits would have been a worse error than the one being fixed. What matters is the asymmetry: the
idle loop is **one** pattern and it is the only one that means the program finished, and everything else
in that count can exit.

---

## 10.13 Multi-Collection Sample Bank Architecture & One-Winged Angel Choir (Articulations 93..98)

FF7's sound driver supports secondary sample collections loaded alongside the primary sample bank. In the original game data:
- **Collection 1 (Primary Bank)**: 93 articulations (0..92) loaded to SPU destination `0x01010` occupying 483,216 bytes (`0x75F90`), ending at `0x76FA0`.
- **Collection 2 (Choir Bank)**: 6 choir articulations (`achoir`, `bchoir`, `c1choir`, `c2choir`, `dchoir`, `echoir`), unique to *One-Winged Angel* (`sequence.id == 82`).

### 10.13.1 Non-Overlapping SPU Memory Relocation (`0x80000`)
Historically, naive loaders placed Collection 2 directly over `0x38560..0x75A40` in SPU RAM, overwriting instruments 53..58 (tom, drumroll, Kbass, Abass, banjo, fiddle) and corrupting any song referencing RAM above `0x38560` (e.g. Cosmo Canyon, Wutai).

In this application's engine:
1. `kRamBytes` in `spu_voice.h` is expanded to 1 MB (`1024u * 1024u`).
2. Collection 1's 93 articulations (0..92) remain completely intact at `0x01010..0x76FA0`.
3. Collection 2 is relocated to start at **`0x80000`**, cleanly above Collection 1 with zero address overlap.
4. Collection 2's articulations are given distinct IDs **93..98** (`AkaoBank::articulations[93..98]`).
5. For *One-Winged Angel* (`sequence.id == 82`), sequence program changes 53..58 dynamically resolve via `Player::resolveProgram` to articulations 93..98, allowing all 90 songs across the soundtrack to play cleanly without RAM conflicts.

---

## 10.14 Sample Offsetting (Opcode `0xF2` ProgramChangeNoAttack) & Attack Bypass

Several songs (*One-Winged Angel*, *The Fanfare Theme*, *The Prelude*, *Staff Roll*, *Reunion*, *Buried in the Snow*) use string articulations (such as sample 42) with immediate sustain rather than the slow swelling attack inherent to the beginning of the sample recording.

### 10.14.1 Mechanism: `0xF2` vs `0xA1`
This behaviour is encoded directly in the sequence stream via two distinct program change opcodes:
* **`0xA1` (`ProgramChange`, MML `@`)**: Standard program change. Voice playback begins at the sample's attack boundary, `art.spuStart`.
* **`0xF2` (`ProgramChangeNoAttack`, MML `@@`)**: Immediate sustain program change. The driver configures the SPU voice start address to **`art.spuLoop`**, skipping the initial attack swell completely and immediately playing from the sustained loop region.

### 10.14.2 Engine & Sequencer Implementation
- In `Player` and `voiceTrace`, `noAttackOfTrack_[track]` is latched on `0xF2`.
- When key-on occurs with `noAttack` active, `voice.startBlock` is computed as `art.spuLoop / 16u` rather than `art.spuStart / 16u`.
- Exposed in the UI sequencer rack and automation lanes as `EffectKind::SampleOffset` ("Sample Offset").

---

## 10.15 Opcode `0xF4` Overlay Voice Layering (*Anxious Heart*)

Opcode `0xF4` is a dual-voice articulation layer command observed in `104 Anxious Heart`.
- Rather than sounding a single SPU channel per note event, `0xF4` instructs the voice allocator to trigger two complementary string articulations simultaneously across paired hardware channels (e.g. keying 10 sounding voices across the track strip).
- This explains why *Anxious Heart* renders with double the audible voice count of standard rippers and accounts for the rich layered string texture in the original PlayStation game. Detailed measurements and channel traces are documented in [docs/21-akao-overlay-voice-research.md](21-akao-overlay-voice-research.md).
