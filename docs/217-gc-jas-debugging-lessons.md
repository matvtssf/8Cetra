# 217 — Luigi's Mansion JAS: the five mistakes that cost a day, and what proved the fix (2026-11-21)

Status: **post-mortem, measured.** The Luigi's Mansion sequenced music played on the wrong instruments for a
long stretch of this workspace's history. The defect itself was small; the reason it survived so long was
method, not knowledge. This document records both, so the next round does not repeat the five failures below.
Evidence tags follow `docs/README.md`: `[V]` measured here, `[C]` community/second-hand, `[?]` open.

Context: the owner's ground truth is a capture of the game's file-select screen,
`scratch/gc/lm_select/select_recording.wav`, and the cue is confirmed to be `select.com` from the user's disc
(`gc/luigi/Luigi's Mansion (USA).rvz`). The fix landed as commit `cf69fc82`.

## 195.1 The mapping rule was proven externally and never traced into our own C++ [V]

The wave lookup rule was already written down in this workspace before the fix: a Vmap names
`(wsys id, wave id)`, the wave id is matched against a C-DF `WaveID.id`, and the **C-DF array position** — not
the wave id — selects the archive wave (`arc->waves[i]`, the decompilation's `UpdateWave`). The Python probe
`scratch/gc/lm_wave_lookup2.py` printed the whole chain for the cue:

```
program 57 -> wsys 1 wave 358 -> C-DF index 509 -> LuiSec1_0.aw +0x56EDE0, key 46, 32000 Hz, 0x44C4 bytes
```

What the C++ actually did, in `core/src/codec/gc/gc_jai_song.cpp`:

* the wave table was keyed by **list position**: `waves[{wave.wsysId, waveCounts[wave.wsysId]++}]`;
* `resolveWave()` then looked up `waves[{velocity.awId, waveId}]`.

In Luigi's Mansion's containers **position never equals the wave id**: 559/559 waves in WSYS 1 and 349/349 in
WSYS 2 have `pos != waveId` [V]. So every instrument in every cue silently loaded the wrong sample — with
complete, plausible-looking coverage (0 missing waves), which is why completeness checks never caught it.

Fix: `wavesById[{wsysId, waveId}]` is consulted first (and the early-JAS path before the multi-system maps, so
otherwise-unchanged SMS lookups keep working). `[V]` after the fix, `select.com` against the recording:
chroma correlation **0.34 → 0.484** at a single aggregate offset, and **0.8219** over the first 8.0 s.

**Rule.** A rule proved from a spec or a probe is not implemented until the live lookup lines have been read and
their resolved value printed next to the spec's. "The structure is right" and "our code uses it" are different
claims; only the second one ships.

## 195.2 An unmeasured hypothesis was chased instead of measured [V]

The AFC decoder (`core/src/codec/gc/gc_audio_archive.cpp`, `decodeAdpcm4`) carries a 16-pair coefficient table.
A plausible-sounding suspicion — "GameCube AFC defines only 8, the rest are invented" — was promoted to the top
of the next-steps list without touching the data.

A ten-line histogram over `AudioRes/Banks/*.aw` settled it in a second: **411,643 frames use coefficient indices
8-15**, 269,449 of them on index 8 alone [V]. The 16-pair table is the format's real table; the suspicion was
wrong and would have corrupted the decoder if acted on.

**Rule.** For any "the format probably only has N of these" question, count the actual usages in the corpus first.
The histogram is cheaper than the patch review.

## 195.3 The new walker was never diffed against the working one [V]

The early-dialect walker (`EarlyWalker` in `core/src/codec/gc/gc_jai_seq.cpp`) inherited three bugs the older
`Walker` did not have:

1. it closed **all** active voice slots on every note-on, so simultaneous polyphonic voices (track 5's drums,
   all with `dur = 1`) were killed as they started;
2. the `0x9x` timed parameters divided the raw byte by `32768.0f` without the `0x08` (s16-from-8) shift or the
   `0x0C` sign extension — hard-panning every track left and turning 8-bit volumes into about -48 dB;
3. `0xFD` tempo overwrote a single scalar instead of recording a `tempoMap`, which broke every multi-tempo cue
   (`Tittle.com` has 9 tempo changes).

All three were visible by diffing the new walker against the old one, which was sitting in the same file.

**Rule.** When adding a second implementation of something the file already does, diff the two side by side
before debugging the new one. The old code is the cheapest specification you have.

## 195.4 One aggregate score hid a real fix and a recording artifact [V]

After the C-DF fix the aggregate matcher reported `0.484` — a medium number that looks like "still broken".
Slicing per second told the truth immediately: 0.0-8.0 s was already **+0.76** (and **+0.82** after the
quadratic velocity curve fixed a 3x-too-loud `vel=48` drone on tracks 4 and 6), while 8.1-9.35 s of the
recording is a menu-select SFX plus screen fadeout — content our render cannot contain. Cross-checking
`Tittle.com` against `title_recording.wav` gave **+0.814 across all 22.51 s** [V].

**Rule.** A single correlation over a whole clip mixes code defects with recording artifacts. Slice it over
time, and print the per-second curve next to the RMS, before concluding anything from the average. A medium
score at `lag = 0, transpose = 0` is a signal to look closer, not a verdict.

## 195.5 The stale-build trap [V]

`tools/build_gc_render.ps1` compiles only `tools/gc_render.cpp` and links `build-ui/core/akseq_core.lib`. Editing
anything under `core/` and re-running only that script produces a tool that reports old behaviour with no error.
`akseq_core` must be rebuilt first:

```
pwsh -File tools/devbuild.ps1 -Target akseq_core
pwsh -File tools/build_gc_render.ps1
```

**Rule.** Any measurement taken through `gc_render.exe` states which core library it linked. A result that
contradicts a source edit is the stale-library smell first, the decoder second.

## 195.6 The numbers to reuse

* matcher validation: a degraded copy of our own render scores **0.85** against itself, 0.32-0.35 against every
  other cue (`scratch/gc/validate_matcher.py`) — any score below that band is not evidence of a match;
* `select.com` vs the owner's recording: **0.8219** over 0.0-8.0 s at offset 0, transpose 0 (fixed cue);
* `Tittle.com` vs `title_recording.wav`: **0.814** over the whole 22.51 s;
* all 1,030 Luigi's Mansion waves: 16 AFC coefficient pairs in genuine use; 411,643 frames on indices 8-15.

## 195.7 What this round leaves open

* the decompilation's `bankloader.c` remains the unchecked link between a sequence's bank number and the
  registered IBNK, though the observed result now matches the game, so it is a documentation gap, not a defect;
* `docs/194` still describes the family's command set as the Sunshine/Wind Waker one in places; the early
  dialect measured in `gc_jai_seq.cpp` (`EarlyWalker`) is the Luigi's Mansion truth and should be folded into
  the driver document when that section is next touched.

## 217.8 Wind Waker's drum octaves: the field existed, and was clamped twice (2026-11-21) [V]

The owner, with `sea.bms` playing in the shipped build: "the snare is playing very low pitched, the timpani is
playing very high pitched, likely a couple of octaves below and a couple of octaves above". That estimate was
exact, and it named the defect better than any of the earlier analysis.

`JaiInit.aaf` (the Collector's Edition demo, the same 65-bank / 2 042-wave container the running app reports)
carries a **velocity-region pitch ratio** on the two offending instruments of bank 0:

| cue track | program | region pitch ratio | musical meaning |
|---|---|---|---|
| 0 — snare | 13 | 3.563595 / 3.174802 | a little over two octaves UP |
| 13 — timpani | 14 | 0.125 (the zone its keys land in) | exactly three octaves DOWN |
| every other track | 0..36 | 1.0 | — |

Two independent defects discarded it:

1. `gc_jai_song.cpp` accepted `velocity.pitch` only inside `[0.5, 2.0]` and silently substituted `1.0` outside
   it. 3.56 and 0.125 both fell outside, so both became 1.0 — the discard was invisible because the fallback is
   a legitimate value.
2. `sdsp_engine.cpp` applied `HubRegion::pitchRatio` only inside the key-selected-drum branch. Even a ratio that
   survived the builder did nothing for a melodic note.

Fix `79e76a60`: the builder accepts any finite positive ratio (the engine multiplies `basePitch` by it as-is,
`Play_1shot` in the decompilation) and the engine adds the region ratio in semitones for **every** note, once —
the drum branch sets its root key and then takes the same addition, so drums do not get it twice.

Verification: before/after rendering of `sea.bms` through the product engine moved the spectral centroid
1889 Hz -> 1489 Hz over the same 3.0 s (the timpani's three-octave drop dominating the snare's two-octave rise),
`gc_codec` all checks passed, `verify_fast` 7/7, and the owner confirmed by ear. `dist` packaged at 11:41.

**Rule.** A clamp on a data value is a silent data corruption unless the clamped case is reported. This one
survived two different reviews because the substituted value (1.0) is plausible, the field was present and
correct in the source, and the wrongness surfaced only as timbre. When a value is rejected, count it and say so.
