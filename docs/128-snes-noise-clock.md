# 128 — The SNES noise clock: FF4/FF5 now match CT and FF6

**Status: FIXED AND VERIFIED (2026-10-22).** Follow-up to docs/124: the user, after the Music / Sound Effects
tabs round, reported *"FF4 (and possibly FF5/6 SNES)'s noise clock seems to not match what it should be, could
you please check CT's driver and make it match since that one is good?"*

## 128.1 The two encodings, and why CT was right

`0xAC NoiseClock` carries one operand in the model, and since the SNES importers landed it has had **two
encodings** (`core/include/akseq/chip/snes_noise.h`):

* **PlayStation source**: the operand is the PSX `SPUCNT` noise clock (6 bits, bits 8..13 of the register).
* **Converted SNES source**: bit 7 set, low five bits = the S-DSP's `FLG.NCK`. The Player then runs the noise
  generator at the APU's **exact** rate, `32000 / kSnesNoiseSamplesPerStep[nck]` — not a quantised PSX rate.
  The S-DSP has thirty-two clocks and the PSX sixteen real rates, and the formats' rates do not line up (a
  500 Hz S-DSP clock has no PSX clock closer than about five semitones), which is why the exact NCK travels
  in the model instead of a mapped clock.

The Player's dispatch is `core/src/play/player.cpp` (`CueKind::NoiseClock`): bit 7 → `setSnesNoiseRate(...)`,
otherwise `setNoiseClock(...)`. FF6 and CT (the V4 importer, docs/49 §8 / docs/94) have always set bit 7;
FF4 (V1) and FF5 (V3) did **not**.

## 128.2 What FF4 and FF5 did instead

`core/src/codec/snes/akao_snes_v1.cpp` (FF4, `$DF` → model `0xAC`) emitted:

```cpp
push1(0xAC, ..., static_cast<std::uint8_t>(args[0] & 0x3F));   // NO bit 7
```

and `core/src/codec/snes/akao_snes_v3_convert.cpp` (FF5, `$DD`) emitted the same bare operand. The Player
therefore read an S-DSP NCK as a PSX clock: NCK `$0E` (333 Hz on the APU) became PSX clock `$0E` (10.8 Hz),
about 4.9x low / 2,800 cents flat. This was not subtle on the effects: **87 of FF4's 126 sound effects and 68
of FF5's 176 carry noise clocks** (315 and 242 events), i.e. a large share of the Effects tab's rows. FF4
music carries 5 events (3 ROM-only songs) and FF5 music none, which is why the report sounded effect-heavy.

## 128.3 The drivers say the operand is a 5-bit NCK

Disassembled from the retail SPC snapshots (scratch/lead/noise_handler_probe.py; FF4 from
`FF4SNES/01 The Prelude.spc`, FF5 from `FF5SNES/101 Ahead on our Way.spc`):

* **FF4** `$DF` handler at ARAM `$0F4D`:
  ```
  $0F4D  28 1F     AND A,#$1F          ; NCK = operand & $1F
  $0F4F  C8 10     CMP A,#$10
  ...
  $0F59  C4 7D     MOV $7D,A           ; the per-half clock shadow
  $0F5F  E8 6C     MOV A,#$6C          ; DSP FLG
  $0F61  C4 F2     MOV $F2,A
  $0F63  E4 F3     MOV A,$F3
  $0F65  28 E0     AND A,#$E0          ; preserve soft-reset/mute/echo-disable
  $0F67  ...      OR  FLG shadow
  $0F6B  C4 F3     MOV $F3,A           ; write FLG back
  ```
* **FF5** `$DD` handler at ARAM `$08BE` is the same shape: it opens `28 1F  AND A,#$1F` and merges the value
  into FLG's low bits.
* **FF6** `$CF` (`docs/49` §8): `a & $1F → dp $62/$63`. CT's V4-CT driver shares that command table
  (`docs/94`).

So all four drivers take a 5-bit NCK; the only difference was the model encoding, not the source data.

## 128.4 The fix

One rule in one place, **`core/include/akseq/chip/snes_noise.h`**:

```cpp
// importer:  NCK -> model operand
modelNoiseClockOperandForSnesNck(nck)  = 0x80 | (nck & 0x1F)
// writer:    model operand -> the driver's own NCK
snesNckOperandForModel(op)             = (op & 0x80) ? (op & 0x1F) : snesNckForPsxNoiseClock(op)
```

* `akao_snes_v1.cpp` (FF4 `$DF`) and `akao_snes_v3_convert.cpp` (FF5 `$DD`) emit the flagged operand. FF4
  also reports `"FF4 noise: N $DF clock event(s) carried as the S-DSP's own NCK (0xAC bit 7 set)..."` in the
  song's diagnostics.
* `ff4_spc_encode.cpp` / `ff5_spc_encode.cpp` write the driver's own NCK. They previously did the OPPOSITE of
  the correct mapping: a flagged NCK was converted to a PSX clock and **that** was written as the `$DF`/`$DD`
  operand, and an unflagged PSX clock was written unmapped. FF6's writer already had the correct rule
  (`{0xCF, nck}`); the shared function is now the single copy of it.
* CT/FF6 behaviour is unchanged (they already used the flagged encoding): the tests below pin their corpora
  as controls.

FF4/FF5 **music and sound effects** both flow through these converters (the SFX decode synthesises an ARAM
image and runs the same V1/V3 conversion, docs/127 §5), so the one change covers both tabs.

## 128.5 Measured before/after (same probe, same fixtures)

`scratch/lead/noise_probe.cpp` — decodes every song/effect of the four ROMs through the shipping driver
registry and counts `0xAC` operands:

| corpus | noise events | before | after |
|---|---|---:|---|
| FF4 music (63 songs decoded) | 5 in 3 songs | 5 bare (`0x16`, `0x0e/0x0f/0x10`) | 5 flagged (`0x96`, `0x8e/0x8f/0x90`) |
| FF4 effects (126 decoded) | 315 in 87 effects | all bare | all flagged |
| FF5 music (67 decoded) | 0 | — | — |
| FF5 effects (176 decoded) | 242 in 68 effects | all bare | all flagged |
| FF6 music (77 decoded) | 7 in 4 songs | flagged (control) | flagged (unchanged) |
| FF6 effects (250 decoded) | 205 in 87 effects | flagged | flagged (unchanged) |
| CT music (83 decoded) | 19 in 8 songs | flagged (control) | flagged (unchanged) |

A value a reader can recognise: FF4's ROM song 62 asked for NCK `$16` (2000 Hz on the APU); it used to reach
the Player as PSX clock `$16` (43 Hz) and now reaches it as `0x96`.

## 128.6 Tests

`tests/snes_noise_clock.cpp`, registered as `snes_noise_clock` (fixture-gated, exits 3 / SKIP without the
ROM sets; **1,829 checks, 0 failures** at the time of writing):

1. **The encoding contract**: 32 NCK → `0x80|NCK` → NCK round trips; over-wide operands mask; all 64 PSX
   clocks map to the nearest NCK; and falsifiability — the old reading of NCK `$0E` is > 2,400 cents from the
   APU rate, so a regression to the bare operand fails rather than merely looking different.
2. **The decoded corpora**, music and effects, for FF4/FF5/FF6/CT: every `0xAC` operand has bit 7 and a 5-bit
   NCK; the per-game event counts are pinned (5/0/7/19 music, 315/242/205/0 effects); the sorted raw-operand
   multisets are pinned (FF4 music `{0x8e,0x8f,0x90,0x96,0x96}`, FF6 `{0x90,0x93,0x96,0x98,0x98,0x9a,0x9a}`,
   CT's 19 values); and FF4's `0x96` is looked up specifically.
3. **The snapshot routes and the writers**: the FF4/FF5 music snapshot corpora are decoded (66/67 FF4
   snapshots decode, none carries noise - the FF4 noise corpus is ROM-only, which is pinned rather than
   skipped); a flagged NCK is then injected into a decoded model, exported through `exportFf4Spc` /
   `exportFf5Spc`, re-imported, and must arrive flagged with the same NCK — the old writers fail this.

The rest of the suite is unaffected: the SNES→SNES export tests still round-trip their operands (a flagged
NCK writes the same `$CF`/`$DF`/`$DD` operand a bare one wrote; only the model encoding changed), and
`ctest` was 150/150 at this round (2026-10-22); the registered count has since grown (173 on 2026-10-25) —
`ctest -N` is the contract.

## 128.7 Not claimed / limits

* **The S-DSP's two per-half clock shadows are not modelled.** The chip has one `FLG` register but the
  drivers keep `dp $62`/`$63` (FF6) or `$7C`/`$7D` (FF4) shadow halves; the model has one chip-wide clock and
  the Player applies it chip-wide. The corpus uses one clock per song region in practice; a song switching the
  clock between the two halves at different times is carried as the flat sequence of writes, which is what the
  Player applies in order.
* **A converted SNES song exported to a PSX/PSF target still carries the flagged operand.** That is the model's
  own encoding; a PSX driver would read the low six bits as its clock. This is pre-existing for FF6/CT (their
  importers always wrote the flag) and orthogonal to this fix; the FF7 export path does not remap it.
* **No audio comparison against hardware.** The evidence is the driver handlers (the operand is masked to five
  bits and merged into FLG), the measured corpus before/after, and the Player's exact-rate law — not a
  recording diff. The user's ear is the final check on an FF4 effects pass.
* The FF4 7th boot-DIR sample and the other docs/127 sample-side limits are unchanged by this document.
