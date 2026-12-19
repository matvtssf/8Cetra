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

## Verification

- `pwsh -File tools/devbuild.ps1 -Target xg_import,psfinfo`: builds clean.
- `build-ui\tests\xg_import.exe`: **408 checks, 0 failures** — including new assertions for the
  oracle-measured 216 tempo, the shared-bank alias resolving to bank 68 program 15 (and not the
  pre-switch program 2), track 13 selecting the shared art at tick 5856, and every XG
  articulation's forced Rr=6/linear key-off.
- `psfinfo --xg-import "XGPSX\216 Awakening.psf"`: 23 tracks, 3494 notes, 123.38 s, 19
  articulations, 18 samples, 2 bank selections.
- `psfinfo --xg-render ... 50 44100`: rendered cleanly (peak 9112, RMS 1335.4).

## 4. Output target: Xenogears now plays through its own xgpsx driver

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
