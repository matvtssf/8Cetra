# Xenogears `216 Awakening` — tempo, track-14 sample change, track-21 ring-out

Follow-up to docs/242. The owner reported three audible defects in 8Cetra's playback of
`XGPSX/216 Awakening.psf`:

1. the tempo is slightly too fast compared with the PSF-SPU-Player oracle;
2. the fast synth line on UI track 14 (model track 13) does not change sample around measure 31;
3. the triangle-like sample on track 21 does not ring out.

For (2) and (3) the owner warned that the oracle is also wrong and that the soundtrack, not the
oracle, is the reference. The fixes below are therefore taken from the driver code in the PSF and
the container's intended shared bank, and only (1) uses the oracle as the reference.

## 1. Tempo — the musical-tick constant was 0.36 % fast

The driver's 240 Hz root-counter callback accumulates tempo ticks linearly in the tempo operand
(`S+0x54 = tempo * S+0x66`, `S+0x66` is a constant base). A long-onset-slope fit against the
PSF-SPU-Player register trace, run on two songs at different tempos, gives the same constant:

| song | tempo operand | old model BPM | oracle-measured BPM | implied C (samples) |
|---|---:|---:|---:|---:|
| 216 Awakening | 138 (`0xA0 8A`) | 168.862 | **168.254** | 45212.8 |
| 103 Bonds of Sea and Fire | 68 (`0xA0 44`) | 83.208 | **82.909** | 45212.3 |

The old constant was `C = 45050`; both songs agree on `C = 45212.5` (the 0.36 % difference is
audible as the reported "a bit fast", about 0.44 s over Awakening's 123 s). `smd_import.cpp` now
uses `kMusicalTickBaseSamples = 45212.5`; Awakening imports as 123.38 s and 168.254 BPM.

While in the same handlers, corrected the slide durations: `0xE2`, `0xEA`, and `0xF8` operands are
already **musical ticks**, because the countdown is decremented in the per-tick updater
(`0x8003C4C4` is called from the tick loop at `0x8003C2D0`), not once per 60 Hz VSync. The
importer had converted them from frames, stretching short slides/ramps by ~2.26x at Awakening's
tempo. Docs/118 and docs/119 are updated.

## 2. Track 14 / model track 13 — `0xFE 00` did not change the sample

At tick 5856 (measure 31) the source track executes, in order:

```
AF                percussion off
FE 00             bank select id 0
AC 02             program 2
...               eight-tick (fast) synth line
```

Driver `0x8003E4F0` looks the requested bank id up in the loaded-bank list and, when the lookup
fails, stores the **list head** into the track's bank pointer. The driver's init registers the
shared bank at `0x800B0000` before the song bank, so the list head is **shared bank 38**, not the
song bank 68. The PSF container for 216 omits the shared bank (its bytes at `0x800B0000` are
zero), which is why the oracle also plays this wrongly: it registers a bogus bank id 0 from the
zeroed region, and 8Cetra's importer fell back to the song's default bank 68. Program 2 of bank
68 is the same instrument the track was already playing as a percussion kit hit, so no sample
change could be heard.

The shared bank's program 2 is the standard game-wide instrument whose sample body and record
match **bank 68 program 15** exactly (25,280-byte body, same loop/fine/semi/ADSR), except for its
sample-collection offset. Since bank 38 is byte-identical across the 31 corpus files that carry
it, the importer now keeps a 13-entry fingerprint table for shared bank 38 (record fields + FNV-1a
of each sample body). When a container omits bank 38 and the driver falls back to it, the
importer resolves the shared program to the duplicate embedded instrument. For 216, program 2
resolves to bank 68 program 15; the importer emits 19 articulations (18 song-bank programs plus
the shared-bank alias) and 258 baked `A1` events, and track 13's tick-5856 `A1` selects the new
sample.

## 3. Track 21 — key-off forces release rate 6 / linear on every voice

Track 21's triangle-like sample (percussion key 50 → kit instrument 6 = bank 68 program 6) is
retriggered every 384 ticks, then the last note ends at tick 14304 into rest. The driver's
key-off routine `0x8003EB5C` masks the released voices' ADSR2 with `0xFFC0` and ORs `6`:

```
ADSR2 = (old & 0xFFC0) | 6      → release mode bit5 = 0 (linear), release rate = 6
```

The importer had baked the WDS record's own release fields (for program 6: release rate 10,
exponential), so 8Cetra's release tail was much shorter than the driver's. It now bakes
Rr=6 + linear into every XG articulation, and the sequence's `0xC5`/`0xCA` release-rate/mode
overrides are ignored for key-off purposes because the driver overwrites them at release.
Track 21's final note now decays with the driver's slow release.

## 4. Track 14's fast synth line: `0xD6 02` is SLIDETOKEY (the slurring)

The owner's follow-up: the measure-31 synth still sounded wrong — in the original it was
louder and slurring. Track 13 (UI track 14) has two events the importer was still dropping:

```
5856: D6 02     SLIDETOKEY over 2 ticks
6240: D6 00     disarms it
```

Driver handler `0x8003D884` stores the operand in `T+0x70`, sets the `T+0x04` bit-2 key-slide
flag for a nonzero operand, and clears that flag for zero. The note handler
(`0x8003CB34`-`0x8003CBA4`) then, on every note while the flag is set, computes
`(newKey - oldKey) << 24`, divides by `T+0x70`, starts PITCH at the **old key**, and adds that
step once per tick until it reaches the new key (while still keying on the note). The oracle
trace for `216` track 13 shows this exactly for the first fast note: key 53 at 43.539 s →
intermediate → key 40 at 43.555 s, i.e. two ticks, then key 40 → key 42 over the next two ticks.

The importer now models the armed state as a per-note absolute pitch offset (`0xC0`, the old-vs-new
key difference) plus a relative glide (`0xA4`, length = the D6 operand, delta = the negative of
that difference). `D6 00` emits a `0xC0 0` reset so following ordinary notes do not inherit the
last glide's offset. In `216` the first fast note becomes `C0 = 13` (key 40 + 13 = old key 53)
and `A4` length 2 / delta -13, matching the oracle's key 53 → 46.5 → 40 path; the 48 fast notes
now carry 48 slides and the import reports `dropped 0 event(s)` (it previously reported two D6
drops). The source's `0xE0 18` channel volume (24) and status velocities 20→60 are unchanged:
the driver's oracle VOLL at the first note is 472 with pan 0, which the model's volume × velocity
product already reproduces; the missing loudness/character was the missing pitch trajectory, not
an unread volume command.

## Verification

- `pwsh -File tools/devbuild.ps1 -Target xg_import,psfinfo`: builds clean.
- `build-ui\tests\xg_import.exe`: **410 checks, 0 failures** — including new assertions for the
  oracle-measured 216 tempo, the shared-bank alias resolving to bank 68 program 15 (and not the
  pre-switch program 2), track 13 selecting the shared art at tick 5856, its `D6 02` key-slide
  (13-semitone offset, 2-tick glide, cleared at 6240), and every XG articulation's forced
  Rr=6/linear key-off.
- `psfinfo --xg-import "XGPSX\216 Awakening.psf"`: 23 tracks, 3494 notes, 123.38 s, 19
  articulations, 18 samples, 2 bank selections.
- `psfinfo --xg-render ... 50 44100`: rendered cleanly (peak 9112, RMS 1335.4).

## 5. Output target: Xenogears now plays through its own xgpsx driver

The owner asked why Xenogears defaulted to FF9 conversion when there is a Xenogears output
driver, and asked for its own driver. The catalogue row existed, but no `OutputDriver` was
registered under `xgpsx`, so `outputTargetForSource("xgpsx")` found no same-id output and used
`config::kSourceOutputTargets`'s `{"xgpsx", "ff9"}` row. That routed playback through FF9's
`LowestPriority` dynamic allocator instead of the XG row's `OneToOne` policy.

`builtin_outputs.cpp` now registers `XgOutput` under `xgpsx` (the GameCube row's playback-only
precedent: `version=SquareSmdWds`, `allocation=OneToOne`, `canEncode=false`, and a named export
refusal until a native SMD/WDS PSF writer exists), and the source-target table maps `xgpsx` to
itself. The app now reports `target bake target=xgpsx source=xgpsx baked=no` for `216`; no FF9
conversion is attempted. The FF9 export chain remains available when explicitly selected and
`tests/xg_to_ff9_conversion` still passes. `tests/plugin_registry` and `tests/driver_registry`
pin `outputTargetForSource("xgpsx")` to the new driver; the PSX self-test expects
`target=xgpsx fileDefault=xgpsx/xgpsx session=xgpsx exportDefault=xgpsx`.

Also added the missing `capcomv3` target-effects capability row (pre-existing target-effects
coverage failure) and brought `tests/driver_registry`'s release-order expectation up to date
with the already-registered `mmx1`/`capcomv3` rows.

## 6. High-note PITCH wrap (`andi ..., 0x3FFF` -> `PitchRange::WrapPsx`)

The owner reported that track 14's (model track 13) measure-31 fast synth line still sounded
wrong at the top of the run and asked whether a pitch limit was active. It was: `AkaoBank::pitchFor()`
clamped anything at or above `0x4000` to `0x3FFF` for every non-SNES session (`PitchRange::ExtendSamples`
falls through to `Clamp` when no octave-up copy exists).

Disassembling the embedded PSF drivers confirms that **every Square PSX software driver masks the
computed `VxPitch` with `andi ..., 0x3FFF` (modulo `0x4000`) before storing it to the SPU**, rather
than clamping:

| Game / driver | Family | Confirmed `andi ..., 0x3FFF` VMA | Notes |
|---|---|---|---|
| Xenogears (`xgpsx`) | `SquareSmdWds` | `0x8003EE04` | `sh v0, 0x0042(s0); ori v1, v1, 0x0004` |
| Final Fantasy Tactics (`fftpsx`) | `SquareSmdWds` | `0x80017364` | `sh v0, 0x0046(s0); ori v1, v1, 0x0004` |
| Final Fantasy VII (`ff7`) | `V1_0` | `0x8002F1D0`, `0x8002F23C`, `0x8002F6AC`, `0x8002F728` | `sh ..., 0x00F8(t0/a2)` |
| Final Fantasy VIII (`ff8`) | `V2` | `0x80015A34`, `0x80015AB8`, `0x80015EAC`, `0x80015F3C` | `sh v0, 0x0104(a2)` |
| Final Fantasy IX (`ff9`) | `V3_0` | `0x800580F8` | `sh v0, 0x0128(s0)` |
| Chrono Cross (`ccpsx`) | `V3_0` | `0x8004CA48` | `sh v0, 0x0118(a2)` |
| Parasite Eve (`pe`) | `V2` | `0x8008896C` | `sh v0, 0x010C(a2)` |
| Chrono Trigger PSX (`ctpsx`) | `ToseSntp` | none (uses `slti 0x4000` -> clamp `0x3FFF`) | excluded from wrap |

The PSF-SPU-Player oracle trace for `216 Awakening` (`voice 12`, `43.5..46.4 s`) confirms the wrap
on both note-ons and `D6 02` slides:
- key 88 (oracle unity 60): `4096 * 2^(28/12) = 20643` -> oracle `4258` (`20643 mod 16384 = 4259`, ±1 rounding)
- key 90 (oracle unity 60): `4096 * 2^(30/12) = 23170` -> oracle `6786` (`23170 mod 16384 = 6786`)
- key 95 (oracle unity 60): `4096 * 2^(35/12) = 30929` -> oracle `14544` (`30929 mod 16384 = 14545`, ±1 rounding)
- descending slide at `45.5758 s`: `4258 -> 1482 -> 15464` (`1482 + 16384 = 17866`, smoothly descending across the wrap boundary).

Fix:
- Added `config::wrapsPsxPitchRegister(AkaoVersion)` (`V1_0..V3_2` and `SquareSmdWds`).
- Added `PitchRange::WrapPsx` in `player.h`.
- `AkaoBank::pitchFor(..., bool wrapPsxRegister = false)` wraps the native 44,100 Hz register value
  modulo `kPitchMax` (`0x4000`) **before** scaling by `kSpuNativeRate / outputRate`, so 48 kHz live
  playback produces the exact same folded hardware pitch as 44.1 kHz.
- `Player`'s slide/bend/LFO `writePitch` path wraps modulo `0x4000 * kSpuNativeRate / sampleRate_`
  for `PitchRange::WrapPsx`.
- `ui/playback.cpp` selects `PitchRange::WrapPsx` for non-SNES sessions whose source driver satisfies
  `wrapsPsxPitchRegister`. `Clamp` remains the default and `WrapSnes`/`ExtendSamples` are unchanged.

## 7. Pan LFO on Track 8 / bank 68 program 12 (`EC 18 3A 00 EB 48`)

The owner also reported a pan LFO being ignored on Track 8 (model track 7, UI track 8; bank 68
program 12; source bytes `EC 18 3A 00 EB 48` right before `AC 0C`). Two defects in `smd_import.cpp`
killed it:

1. `0xEC` emitted `0xBD` (`PanLfoDepth`) using the local variable `panLfoDepth` (still `0` when
   `EC` precedes `EB`), and `0xEB` only updated the local variable without emitting `0xBD`. The
   same post-arm gap existed in `0xD7` (vibrato depth) and `0xE3` (tremolo depth).
2. `0xEC`/`0xED`'s operand 1 (`0x3A` = 58 in `216`, `0x3C` = 60 in `207`) is the actual LFO
   amplitude loaded by handler `0x8003DF78` (`lb a0, 1(s2); sll a0, a0, 24`). The oracle trace for
   `216` voice 6 shows a full-swing triangle pan LFO (`VOLL`/`VOLR` 423..6204, period 132 updates =
   1.892 Hz); `depthCodeForSourceLfo(0x48)` yielded only `14/128` (±11%).

Fix:
- `0xEC`/`0xED` now map nonzero signed operand 1 (`amp`) to `panLfoDepth = clamp(amp * 2, 1, 127)`
  (`116` for `0x3A`, matching the oracle's ±90% swing), default to smooth bipolar sine
  (`LFO_FORM_07`, not the 2-step bipolar pulse `LFO_FORM_01`), and use the half-tremolo rate law
  (`hz = 60 / P`, giving `rate = 3` / `2.03 Hz` on `216` vs oracle `1.892 Hz` and matching `207`'s
  `2.10 Hz`).
- `0xEB` is a **per-note linear depth fade-in** (`0x8003DF3C`): `step = 1024 / (4 * (op + 1))` at
  240 Hz, ramping from 0 to full depth 1024 and resetting on every note-on. For `216`'s `EB 48`
  (`op = 72`): `step = 3` -> `341 ticks` = **1.42 s** (oracle voice 6 starts at center `4519/4520`
  at `0.7485 s`, ramps through `4124`, `5008`, `2540`, `5660`, `955` to full `6204/423` at `2.20 s`,
  then resets to center on the next note at `3.6055 s`). Carried as the optional second operand of
  `0xBD` (10 ms units: `142`); `Player` multiplies `panSwing` by `clamp(panSince / panFadeSeconds, 0, 1)`
  and resets `panStartSeconds` on note-on when `panFadeSeconds > 0`.
- `0xD7` and `0xE3` now emit `0xB5`/`0xB9` when their respective LFOs are already armed.
- `tests/xg_import.cpp` pins model track 7's `0xBC` form `7`, rate `3`, and `0xBD` depth `116`, fade `142`.

## 8. Retail ISO verification: `FE 00 AC 02` IS the 50%-duty square wave (`bank 0 prog 2` == `bank 251 prog 0`)

Checking the retail `Xenogears (Disc 1).bin` and `Xenogears (Disc 2).bin` ISOs settled §2 definitively:

- `216 Awakening`'s `smds` (Disc 1 LBA `118907`) and `wds bank 68` (Disc 1 LBA `118749`) are **100%
  byte-identical** to `216 Awakening.psf`. The PSF sequence and song bank are not corrupted.
- However, all 46 XGPSX PSFs omit **bank 0** (the 39-program resident wave/SFX bank at Disc 1 LBAs
  `108754`/`110836`/`257077` and Disc 2 LBAs `173066`/`175148`/`244306`; all 6 copies byte-identical,
  `hdr = 0x2A0`, `pcm = 0xEE50`, `max_prog = 38`, `bank 0 prog 0..4` = noise, sine, 50% square, saw,
  pulse).
- **Retail `bank 0 program 2`** is a 48-byte pure **50%-duty square wave** (block 2 =
  `00 07 66666666666666 aaaaaaaaaaaaaa`, 14× `+24576` / 14× `-24576`, loop `0x20`, `unityKey = 80`,
  `fine = 238` / `+93 cents`, `adsr = 00ff7f0431037f00`).
- **Even better, that exact same 48-byte square wave is already embedded in 46/46 XGPSX PSFs at
  `0x80050940` as `wds bank 251` (`0xFB`, 1 program)** — registered **first** at the head of
  `0x80069558` by `0x8003F6E8` (and `0x8003806C` appends later banks at the tail). `smd_import.cpp`
  previously skipped `kTemplateBankId` (`251`) and fell back to `bank 38 program 2` (= `bank 68
  program 15`, `unityKey = 65`), which was the wrong instrument and caused keys 90..95 to wrap.
- With the true `unityKey = 80, fine = 238` square wave, track 13's fast line (keys 40..95) plays
  from `166 Hz` (E3) to `3956 Hz` (B7, `PITCH = 10287`), **never reaching `0x3FFF`** and matching the
  owner's OST MP3 ears. (Why the PSF oracle sounded wrong: `0x8003E5BC` has no bounds check, so
  `AC 02` read past `bank 251`'s 1-program table into zeroed memory / `unity = 60`!)
- `smd_import.cpp` now retains `bank 251` (`templateBank`) and resolves `requestedBank == 0,
  program == 2` to `ProgramKey{251, 0}` (`bank 251 program 0`, 19 samples / 322,560 bytes on `216`).
  `216` is the only song in all 46 XGPSX PSFs with an unresolved `0xFE` + `0xAC` bank select.
  `PitchRange::WrapPsx` stays in place because all Square PSX drivers still genuinely mask `VxPitch`
  with `andi ..., 0x3FFF`.

## 9. PitchSlide returning to 0.0 froze `voice.pitch` at the penultimate step

Testing `216 Awakening` track 13's `D6 02` square-wave line exposed a general `Player` bug:
when `CueKind::PitchSlide` returned `m.pitchSlide` to `0.0` on a track with no vibrato or tuning,
`applyModulation`'s early-out (`m.pitchSlide == 0.0`) skipped the voice and `pitchModActive` was
`false`, so `voice.pitch` stayed stuck at the penultimate slide step for the entire remaining note
(e.g. `key 95` / B7 = `10280` froze at `9158` / A7 for 50 ms — every one of the 48 notes was 1–6
semitones off).

Fix: `Player::applyModulationCue`'s `CueKind::PitchSlide` handler now restores `voiceBasePitch_`
(and `altVoiceBasePitch_`) immediately when `m.pitchSlide` transitions from nonzero back to `0.0`
with `!m.vibrato && m.tuning == 0.0`. Solo track 13 now glides cleanly `8159 -> 9158 -> 10280`
(G7 -> A7 -> B7) and holds `10280` (3952.88 Hz, MIDI 107.01) for the rest of the note.

Also confirmed why PSF players miss `bank 0 prog 2` (`bank 251 prog 0`): all 46 PSF rips strip
`bank 0`, `0xFE 00` falls back to head `bank 251` (`0x80050940`, `lastInstrument = 0`), and
`0x8003E5BC` has no bounds check so `AC 02` reads past the 1-program header into `0x80050990`
(silent PCM block 1, `adsr1=0, adsr2=0, fine=0, semi=0`).
