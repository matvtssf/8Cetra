# 08 — Playback fidelity: what we simulate, and what we do not yet

This document exists because "as long as our playback is accurate" needs a number attached to it.
Every figure below is measured from the 90 FF7 fixtures with
`psfinfo --histogram FF7PSF`, so it is a census, not an estimate.

## 8.1 We are a re-synthesiser, not a PSF emulator

```
.minipsf + .psflib
  │  PSF container parse, zlib inflate, _lib overlay flatten      ← the real format
  ▼
AKAO sequence decoder → our own Sequence model                     ← re-implementation
  ▼
Player: events → cues → SPU voice registers                        ← re-implementation of the DRIVER
  ▼
SPU engine: ADPCM decode, ADSR, pitch counter, mixing              ← re-implementation of the CHIP
  ▼
PCM → WASAPI
```

The PSF's MIPS code is **never executed during playback**. `app/main.cpp` does not construct an
`emu::Machine`; the Player drives `chip::spu::render()` directly.

Why: a running MIPS program is opaque, and everything this application is *for* — the piano roll,
editing, surgical export — needs a decoded, structured model. You cannot drag a note in a `lw`/`sw`
stream.

The price: playback accuracy is bounded by how faithfully we reimplement Square's driver. Four
audible defects found by listening in one session were all in that gap — the tempo operand read as
a byte instead of a 16-bit period, the loop address never applied and then wiped by key-on, the
`AUTOCONVERTPCM` format mistake, and the sequence's own ADSR events ignored. An emulator would have
got all four right by accident.

## 8.2 The oracle, and why it matters more than it has been used

`core/src/emu/` implements an R3000 interpreter with an HLE kernel, interrupts, DMA and VBlank.
`Machine` records every SPU register access with its value and instruction index
(`spuAccesses()`), which its own header calls *"the raw material for oracle O-1: the driver's own
key-on/key-off and parameter writes."*

Verified working on a real song: 2,000,000 instructions, **0 faults, 0 unknown opcodes**, 3 syscalls,
a DMA into SPU RAM, VBlanks delivered.

It is reachable only through `psfinfo --mips` / `--run`, and it has **not yet been used to validate
playback**. That is the single largest gap in this document: for every "✗" below, the driver's real
behaviour is observable rather than guessable. Making these features *matches the driver* instead of
*looks plausible* means running the oracle and reading the registers it writes.

## 8.3 The census

Status is what the **player** does, at 2026-10-04. `decoder` means the event's effect is already
folded into the model (note keys and durations), so the player needs to do nothing.

| opcode | event | count | status |
|---|---|---|---|
| 0xA0 | End | 119 | ✓ |
| 0xA1 | ProgramChange | 1,491 | ✓ |
| 0xA2 | OneTimeDuration | 1,565 | ✓ decoder |
| 0xA3 | Volume | 1,637 | ✓ |
| 0xA4 | PitchSlide | 78 | ✗ |
| 0xA5 | Octave | 1,707 | ✓ decoder |
| 0xA6 | IncrementOctave | 7,052 | ✓ decoder |
| 0xA7 | DecrementOctave | 6,960 | ✓ decoder |
| 0xA8 | Expression | 5,355 | ✓ |
| 0xA9 | ExpressionFade | 6,627 | ✓ stepped cues |
| 0xAA | Pan | 1,851 | ✓ |
| 0xAB | PanFade | 231 | ✓ stepped cues |
| 0xAD,0xAE,0xAF,0xB1,0xB2 | ADSR rates | 354 | ✓ |
| 0xB4 | Vibrato | 1,349 | ✗ pitch modulation |
| 0xB5 | VibratoDepth | 1,349 | ✗ pitch modulation |
| 0xB6 | VibratoOff | 29 | ✗ |
| 0xB8,0xB9 | Tremolo + depth | 16 | ✗ |
| 0xBB,0xB7,0xBF | ADSR modes | present | ✓ |
| 0xBC,0xBD | PanLFO + depth | 35 | ✗ |
| 0xC0,0xC1 | Transpose | 4 | ✗ (negligible) |
| 0xC2,0xC3 | ReverbOn/Off | 1,635 | ✗ no reverb engine |
| 0xC6,0xC7 | PitchModOn/Off | 2 | ✗ |
| 0xC8,0xC9 | LoopStart/LoopUntil | 806 | ✗ player plays through and stops |
| 0xCC,0xCD | Slur on/off | 2,354 | ✓ decoder |
| 0xD0,0xD1 | Legato on/off | 92 | ✓ decoder |
| 0xD8,0xD9 | Tuning | 42 | ✗ |
| 0xE8 | Tempo | 224 | ✓ |
| 0xEA | ReverbDepth | 97 | ✗ |
| 0xEC,0xED | DrumOn/Off | 53 | ✗ **percussion** |
| 0xEE | Jump | 739 | ✓ decoder |
| 0xF0 | LoopBranch | 8 | ✓ decoder |
| 0xF2 | ProgramChangeNoAttack | 106 | ✓ |
| 0xF4..0xF7 | Overlay voice + balance | 118 | ✗ |
| 0xF8,0xF9 | AlternateVoice | 45 | ✗ |
| 0xFD,0xFE | TimeSignature / Measure | 334 | metadata only |

## 8.4 Priority

Ordered by (audible impact × count), not by count alone.

1. **Drum kits (0xEC).** Only 53 events, but percussion is binary: either the drum sample plays or a
   melodic instrument does. A drum kit is a separate articulation table, and `0xEC`'s operand is a
   relative offset to it — the same "which region of the sample data does this note start in"
   question as key-split instruments. This is the nearest thing in the data to a **sample offset**
   feature and it is the most likely remaining "that instrument is wrong" cause.
2. **Vibrato (0xB4/0xB5, 2,698).** The **pitch modulation** the format actually uses in FF7; the
   dedicated PitchMod events appear twice in the whole game.
3. **Reverb (0xC2/0xC3/0xEA, 1,732).** 1,600+ songs' worth of reverb sends into an engine that has
   none. Large perceived difference, and a real feature rather than a fix-up.
4. **Song looping (0xC8/0xC9, 806).** Songs currently play through and stop; FF7 tracks loop.
5. **PitchSlide / Tuning / Tremolo / PanLFO.** Small counts, cheap once the LFO machinery exists.
6. **Overlay and alternate voices (0xF4..0xF9).** 163 events; a layering feature.

## 8.5 The rule this document exists to enforce

For anything in the ✗ column, the question is not "does it sound plausible" but **"does it match the
driver"** — and the driver is runnable. A feature marked ✓ above on the strength of reading a
reference implementation is a hypothesis; the ones marked "stepped cues" and "ADSR" are exactly
that, and they are switchable or measurable so they can be checked rather than believed.
