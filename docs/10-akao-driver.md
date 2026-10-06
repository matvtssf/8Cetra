# 10. The FF7 AKAO driver — everything established so far

This is the reference for what the driver does, as opposed to what the file format contains. Everything
here is either read out of the game's own data, measured across all 90 songs, or quoted from a public
source. **Anything inferred is marked as inferred**, and anything unknown is listed as unknown at the
end rather than left to look settled.

When other AKAO games are supported, each gets its own section here. FF8 and FF9 are known to differ
and are out of scope for now.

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
| Census | 90 songs, 245,107 events, 96,411 notes, **0 unmodelled, 0 unknown reachable** |
| Tracks | max **24** (`417 World Crisis`), none above the SPU's 24 voices |

All 90 songs declare a `length` tag; 80 also declare `fade`.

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
isTie  = !isRest && op >= 0x83
```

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
modulator **shape was discarded**, and a shape index — **6, in 976 of the 1077 events** — **overwrote
the real depth of 10** that arrived separately. The observed operand values:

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

### The shapes are still unknown

Shapes 0, 1, 5, 6 and 10 are used, shape 6 dominating. **What each selects is not known.** Every shape
currently renders as a sine wave, and the `Modulation` struct carries the shape index so that the
information is not lost while the mapping is missing. The driver image may hold shape tables in the
same way it holds the reverb presets (§10.6) — that search has not been done.

## 10.5 Legato and slur

Two **separate** trigger switches, each on/off with no operands:

| | |
|---|---|
| `0xCC` SlurOn / `0xCD` SlurOff | 310 / 245 events |
| `0xD0` LegatoOn / `0xD1` LegatoOff | 9 / 5 events |

Both do the same thing to note length: with either on, the `duration - 2` shortening is **not** applied.
So the driver's default is **to cut a note just before the next one starts**, and legato or slur
suppresses that cut. A note's encoded duration already reaches exactly to the next note's tick, which
is why the cut is a constant two ticks rather than a computed overlap.

This is why the piano roll shows sustained notes where a real driver would cut them: the duration
encodes the full span, and the two-tick cut is the driver's, not the file's.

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

## 10.7 Tempo

`0xE8` Tempo (two operands) and `0xE9` TempoFade (three). The player drives elapsed time through the
tempo map rather than assuming proportionality to the tick count, so a song that changes tempo reports
correct times.

## 10.8 What is still unknown

- **The modulator shapes** (§10.4). Which of 0, 1, 5, 6, 10 is a triangle, a sine, a saw or a step.
- **The rate unit.** `0xB4`'s rate is observed as 1 almost always. Whether that is an index into a
  table of periods, or a frequency, is not established.
- **The depth unit.** Read here as sixteenths of a semitone for vibrato and of full scale for tremolo,
  which is an inference, not a reading.
- **`0xDD` VibratoDepthFade and `0xDE` TremoloDepthFade** — one event each, two operands. Unhandled.
- **The reverb send routing**, and how `0xEA`'s depth maps to wet and dry.
- **`0xC2` ReverbOn appearing 1755 times**, usually at tick 0. Whether repeated ReverbOn is idempotent
  or restarts something is not known.
- **Noise** (`0xC4`/`0xC5`, `0xAC` NoiseClock, `0xCE`/`0xCF` delays) and **pitch modulation**
  (`0xC6`/`0xC7`, `0xD2`/`0xD3`) are decoded but not synthesised.

## 10.9 Sources

- The sequence format, opcode table, note encoding and every census figure in this document: this
  project's own decoder and tooling, over the user's own FF7 PSF set.
- The SPU reverb algorithm and the ten standard presets: the open source **lv2-psx-reverb** by Michael
  Panzlaff (ISC), which documents itself as carrying the presets "used in most games". The seven
  entries in the FF7 driver were located by searching the flattened image for those known patterns.
- The delay/speed/depth structure of FF4/FF5/FF6 vibrato: the user's own knowledge of that driver.
