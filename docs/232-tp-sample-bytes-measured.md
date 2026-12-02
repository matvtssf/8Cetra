# 232 — "The Twilight Princess samples are still wrong": measured, and it is the SAMPLE BYTES, not the key map

**2026-12-01.** The owner's report stands after every key-map fix: *"Zelda Twilight Princess shop samples are STILL
wrong when converted to IT. It also corrupts within 8Cetra's playback."* This file records what was measured, so the
next round starts from data.

> **RETRACTED 2026-12-01, same day, by [233](233-tp-samples-correction.md).** §232.1's conclusion — that the
> written bytes are not the waves the central format carries — was **two arithmetic bugs in the measuring
> script** (a frame count compared across a resample, then the rate compensation inverted), not a fact about the
> export. With the bake's target rate applied, **18 of 19 samples match a hub wave**, every source loop is
> carried, and the mismatch is the wave NUMBERING (docs/233 §233.1–§233.2). The measurements in §232.2 and
> §232.3 stay as they were taken; read them with docs/233's correction, and note that the export's job is to
> write the hub's material, which is what it does.

## 232.1 The key map is right; the samples are not the hub's waves

`scratch/central-fidelity/compare_it_samples.py` matches the module's sample NAMES against the session hub's, and
`match_samples_by_length.py` then matches them by FRAME COUNT and pitch rate, which is name-independent:

```
20 module samples, 684 hub samples
name matches            : 0 of 20      (module "Z2BgmWave_0.aw#259" vs hub "...aw#62", "#65", ...)
frame+rate matches      : 1 of 20      (and that one is a coincidence: a different wave of identical length)
19 of 20 exported samples match NO hub wave in either length or rate
```

So the export is not merely naming waves differently — **the bytes it writes are not the waves the central format
carries.** The key map is verified correct (program 190: keys 0-44 → sample 16, 45-115 → sample 17, matching the
bank's regions), which is why "the right sample at the right key" was fixed and still sounds wrong: the sample at
that key is the wrong audio.

## 232.2 It predates this round

The shipped 0.8.17 module (`tp-139-baseline.it`, kept from the first measurement) carries the SAME names and the same
first length (174,384 frames), so the defect is long-standing, not a regression from docs/229-231.

## 232.3 The two candidate mechanisms, with the measurement that separates them

1. **The bake resolves different waves than the hub.** The export runs `bakeGcSelectedInstruments`, which resolves a
   region's wave from the raw `GcAudioArchive` by `(source->waveBankId, velocity.waveId)` and labels it
   `archive + "#" + wave->waveIndex`; the hub material resolves by the same call but stores the sample under the
   hub's id. If the two ever disagree about the wave BANK or the archive, the labels and the PCM both diverge — which
   is what is observed.
2. **The writer decodes the wrong span of the baked bank.** `it_write`'s `decodeArticulationRun` bounds each
   articulation's PSX-ADPCM run by its own end-flagged block / the next articulation's start. A run that does not
   terminate where the bake intended yields a longer, garbage-tailed sample — and sample 1 is **174,384 frames**
   (6.9 s at 25.6 kHz) for a wave the hub would state at ≤126,528 frames at 44.1 kHz.

Discriminating test for the next round, in order:

* print the bake's `articulation.spuStart`, `storedRateHz`, the encoded block count, and the WAVE's own
  `sampleCount/length/sampleRate` for one instrument's regions, next to the hub's sample entry for the same region;
* compare the module sample's frame count against `blocks * 28` for that articulation: if it matches the BLOCK count,
  the decode span is the bake's blocks and the bake is the suspect; if it exceeds it, the run is over-reading;
* listen to ONE sample: `--gc-audition-sample N` renders the NATIVE path (peak 1363 on row 0, i.e. real audio), while
  `ittool --mix` renders the MODULE's decode — the pair separates "the source decode is wrong" from "the exported
  bytes are wrong".

## 232.4 What was verified this round

| what | how | result |
|---|---|---|
| OoT 6 → IT envelope vs the source render | `psfinfo --n64-render` (12 s, 48 kHz) vs `ittool --mix` of the module, 20 ms RMS | **correlation 0.982**, no window where the module is >1.8x the source |
| N64 release law | `hub::n64OotDecayIndexReleaseSeconds` re-read | index 242 = 150 ms at full level, so the module's 163 ms is the decomp's law, NOT a 10x conversion error (my earlier hypothesis was wrong) |
| module vs hub sample bytes | two matchers above | 19 of 20 unmatched |

**The first row is why no note-end change was made this round:** on the fixture the owner named, the exported
module's envelope already tracks the source within 2%, so a global note-end rewrite is not the fix; the remaining
end complaint needs the specific passage where it is audible (AGENTS.md §15.1), not a corpus average.

**The last row is the live defect** and it is the one the owner hears: the module's samples are not the session hub's
waves.
