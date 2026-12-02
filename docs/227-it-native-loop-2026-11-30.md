# 227 — Impulse Tracker samples are PCM with their own loop points, not PSX ADPCM

**Status:** implemented and measured 2026-11-30. The user's report:

> "The impulse tracker import's samples for `i:\music work\source\ff7ac_cloudsmiles.it` is causing clicks
> and I think it's because it's importing the samples as playstation samples. Please correct the sample loop
> errors. The Impulse Tracker driver should not be based on FF7 Akao, it's its own driver."

They were right about the cause. This file records the measurement, the law, the fix and the evidence.

---

## 1. The defect, measured

`it_bank.cpp` built every sample as a PSX ADPCM row: it truncated a forward loop at its end, repeated a short
loop body, resampled to the storage rate, and — the audible part — **snapped the loop start to the PSX repeat
address grid, one 16-byte / 28-sample block**, choosing the block so the loop BODY's duration stayed right.
The software mixer then sounded that `SourcePcm`, so the module's loop start had been moved by 0–13 frames.

`ff7ac_cloudsmiles.it` has 25 samples; 14 have a normal forward loop. The module's own loop points and the
transcoded ones:

| # | sample | body (frames) | native loop start | PSX-grid start | native seam step | PSX-grid seam step |
|---:|---|---:|---:|---:|---:|---:|
| 3 | harp | 112 | 7715 | 7728 | 4.2% RMS | **82.1%** |
| 4 | tuba | 281 | 5870 | 5880 | 5.3% | **339.5%** |
| 5 | trombone | 785 | 6103 | 6104 | 10.2% | **99.4%** |
| 6 | flute | 56 | 4199 | 4200 | 19.7% | 37.6% |
| 7 | trumpet | 98 | 6788 | 6804 | 37.6% | **166.1%** |
| 9 | horn | 121 | 9678 | 9688 | 29.1% | **218.9%** |
| 15 | clarinet | 98 | 7514 | 7532 | 24.4% | **175.8%** |
| 16 | bassoon | 336 | 8032 | 8036 | 7.6% | **59.7%** |
| 23 | oboe | 56 | 8454 | 8456 | 61.8% | **229.8%** |

("Seam step" is `|pcm[loopEnd-1] - pcm[loopStart]|` divided by the local RMS. A tracker's own seam is the
waveform's next sample, not a step; the grid-shifted seam is a phase jump. A native seam can still be a large
fraction of RMS on a high-frequency waveform — it is the local slope, not a discontinuity.)

The old renderer also crossfaded the loop's last 64 frames and ran "dropout repair" heuristics over the output;
on the pre-fix app render of this module those repairs fired **19,863 times in 60 s** (one every 3 ms), which is
itself a source of audible crackle. Both were compensating for material the import had already damaged.

## 2. The law now implemented

**The IT target sounds the module's own frames and loop points; the PSX ADPCM row is only for the PSX target
and for export.** *(CORRECTED 2026-12-01: "and for export" was true the day this was written — the writer's
`decodeArticulationRun` had no native path yet. It prefers these same rows now, so the `.it` export does not read
the PSX row where a native one exists; AGENTS.md §16, docs/233 §233.9.)* `AkaoBank::SourcePcm` now states a native sample:

* `pcm` — the module's decoded frames, mono (stereo mixed down), **untruncated**, at the sample's `c5Speed`;
* `loopStart`/`loopEnd` — the sample header's own frame indices, `loopEnd` exclusive (0 = the sample end);
* `sustainStart`/`sustainEnd`, `sustainLooped` — IT's sustain loop, carried rather than dropped;
* `pingPong`/`pingPongSustain` — the loop type, carried;
* `sampleRate` = the c5 speed, `rootKey` = 72 (IT C-5 = note 60 = model key 72), `tuneCents` = 0.

The IT mixer's law is the official driver's `GetLoopInformation` (`IT_MUSIC.ASM` 2233-2295), which this file
quotes because it is the authority the bank previously approximated:

* key held: the SUSTAIN loop when the sample has one, otherwise the NORMAL loop;
* key released: the NORMAL loop when the sample has one, otherwise looping stops and the rest of the sample
  plays (the tail after the loop end is real material, not dead bytes);
* no loop: play the sample to its end.

`bank_pcm_material.cpp` mirrors a ping-pong loop into `[body, reversed body]` (duration `2B-2`, so the pitch is
preserved) and leaves a forward loop alone. `sdsp_engine.cpp` selects the sustain/normal region per voice:
`releaseNote` sets `Voice::loopReleased`, and `renderSample` switches regions there. A native row is marked
`SdspSampleSource::nativeSource`; the software mixer does not fade, crossfade or repair it.

## 3. Verification

* `tests/it_bank.cpp` — 20,498 checks, 0 failures; new `testNativeMaterial` pins the native row: full 512
  frames (not the 292-frame loop-truncated PSX copy), loop start 100 (not the grid's 112), loop end 300,
  rate 22050, root key 72, no grid tune; ping-pong material period 398 = 2×200−2; sustain fields 50..150.
* `tests/it_import.cpp` — new `testNativeLoopMixer` builds a 1024-frame sample whose loop body is exactly three
  periods at start 100 (not a grid multiple), imports it, projects it to the hub, renders it through the REAL
  `SoftwareMixerRenderer` at 48 kHz and asserts the steady-state max step is below 0.08 with no 0.10 clicks.
  On the old path the loop start moved to 112 and the test's loop-point assertion alone fails.
* `tests/unit_checks.cpp` — 94/94, including the software mixer's existing looped-source check. Its synthetic
  sample was changed to a whole period in 64 samples so it tests a genuinely seamless frame-0 loop; the
  renderer's frame-0 one-shot workaround now applies only to a real hard seam (>512 of 32768), not to every
  frame-0 loop.
* **The user's file, through the product's own engine** (`ittool --mix`, new mode):
  ```
  ff7ac_cloudsmiles.it
    engine  software mixer; 25 native PCM sample(s), 25 bank row(s) decoded; 1763/1763 notes resolve
    render  20.000 s at 48000 Hz, peak 0.416, RMS 0.0473, max step 0.0523, clicks>0.10 0, repairs 0
  ```
  The pre-fix app on the same file reported `dropout_repairs` 19,863 over 60 s and a max step of 0.095.
* Build records: `it_bank`, `it_import`, `unit_checks`, `ittool` warning-free under `/W4 /permissive-`.

## 4. Files

* `core/include/akseq/play/akao_bank.h` — `AkaoBank::SourcePcm` native fields.
* `core/src/codec/it/it_bank.cpp` — `nativeSourceForSample`; the base and octave-copy rows carry it.
* `core/include/akseq/play/bank_pcm_material.h`, `core/src/play/bank_pcm_material.cpp` — native rows,
  ping-pong mirror, sustain fields, pitch/rate overrides, `nativeSamples` count.
* `core/include/akseq/play/sdsp_engine.h`, `core/src/play/sdsp_engine.cpp` — native pitch, sustain/normal loop
  phase at key-off, `maxPitchStep`.
* `core/include/akseq/play/software_mixer_renderer.h`, `core/src/play/software_mixer_renderer.cpp` — native
  rows skip fades/crossfade/repairs; build summary names native samples.
* `tools/ittool/main.cpp` — `--mix` renders the IT software mixer (the engine the product plays).
* `tests/it_bank.cpp`, `tests/it_import.cpp`, `tests/unit_checks.cpp` — the pins above.
* `docs/142-it-bank.md` — the bank ledger updated.

## 5. What this does not change

The canonical sequence is still the app's model (every driver imports into it); the hub projection and the
IT writer are unchanged. The PSX ADPCM row is still built, because the PSX target and the `.it` exporter need
it — the difference is that the IT driver now has its own sample representation for playback, which is what
the user asked for: "The Impulse Tracker driver should not be based on FF7 Akao, it's its own driver."

*(CORRECTED 2026-12-01: the second sentence's "the `.it` exporter need it" no longer holds — the exporter now
prefers these same native rows (§2's note; docs/233 §233.9). The PSX row is the PSX/SPU target's.)*
