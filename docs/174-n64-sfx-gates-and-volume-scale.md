# 174 — N64 round 2: the SFX gate law, the engine's third volume multiplicand, and what the oracle proved next

**Status: executed 2026-11-10, the same day's second round.** The user's ear reports after round 1
(docs/173): *"some of it's better, Zelda's sound effects other than the voices are still cut short and not
really making proper sounds. notation is too short in some cases, in Mario I am hearing volumes being far
too sensitive and cutting notes, etc.. we got closer, but we need to get that ADSR correct and we need to
measure note lengths better."* And the standing instruction: *"remember to use the USF MCP tool we have to
measure oracle and make ours match it."*

---

## 174.1 What the oracle measured this round, and what it ruled OUT

Method: the USF MCP's own harness JSON (`scratch/n64/work/audit-bends/`, 20 s renders of Lon Lon Ranch and
SM64 Title), per-voice sounding windows from `RESAMPLE` events (first A_INIT → last event per state block),
onset-flux drift, per-window RMS profiles ours-vs-oracle, and per-note duration distributions.

| hypothesis | measurement | verdict |
|---|---|---|
| SM64 velocity law mismatch ("volumes far too sensitive") | decomp `seqplayer.c:736/:738` (`velocitySquare = vel·vel`) vs our `round(127·(v/127)²)` bake; mixer target law `velocity·vol >> 5` (playback.c:143) | **laws match** — the square bake is correct |
| SM64 gate law mismatch ("notation too short") | decomp `layer->duration = noteDuration·delay/256` (seqplayer.c:756) vs our decode | **laws match** — and SM64's onset drift is ±0.3 s over 12 s, so the tempo map is right too (docs/171's 1.9 s "lag" was the old pitch A/B picking a wrong global lag, not tempo) |
| Voice stealing (notes cut) | our model's sounding concurrency for Lon Lon: peak 13, mean 7.1 (new `psfinfo --n64-notes`) | **not polyphony** — the 24-voice PS1 pool it then ran on never saturates |
| Wrong pitch (intro inaudible) | dominant frequency of the intro: ours 437.8 Hz vs oracle 438.9 Hz | **pitch is right** — the intro was quiet, not detuned |

What remained, measured:

* **Lon Lon's intro ran −21..−30 dB below the oracle** (per-0.5 s RMS profiles); mid-song windows aligned at
  −0.2..−3 dB; one passage +8.7 dB loud. Per-passage level chaos, not a constant offset.
* **SM64's render is FLAT** (600–700 RMS in every window) where the oracle swings 685↔3,600 — the song's
  dynamics. Its −15 dB intro and −23..−27 dB passage at 9.5–14 s remain, and are the drum-attack/release-tail
  work (docs/171 §171.5 item 2), which needs its own round.
* `SFX_ENGINE_player_023`'s report: **9 of 16 note gates "no usable duration … rounded up"** — the
  minimum-ladder rounding was the SFX cut-short mechanism.

## 174.2 Fix A — delay-0 notes take the engine's own sample-length gate

The engine's law (docs/166 §4.6): a delay-0 note's duration is synthesised from the sample. The mapper now
carries the bank's transcode facts through the bake plan (`N64ProgramBakePlan::sampleSeconds`,
`fillBakeSampleSeconds`, both public in n64_import.h): when a delay-0 note's program resolved to a sample,
its gate is that sample's PCM length in ticks (+2, the ladder margin the font-SFX fix uses) at the tempo in
force. Without the fact the minimum gate stands, named as before.

The plumbing the fix needed: the sound-effect engine rows built their bank AFTER the map (the 0xA1s were
injected post-hoc by `bakeSfxProgramChanges`), so no bank fact could reach the mapper. The Zelda engine path
now builds the bank FIRST (`prepareZeldaEngineBank`) and imports with the full bake plan — the 0xA1s bake
during the map, and the delay-0 gates resolve. The SM64 soundref path keeps its flow (SM64's gate-0 law is
full-length, not sample-derived) and its post-hoc bake unchanged.

**Measured:** `player_023`'s report now says *"6 delay-0 note(s) whose bank-resolved sample gave the gate
the engine's own length"* (was: all minimum); the sfx gate's corpus line: **12 of 14 sampled engine rows**
carry sample-length gates. Lon Lon's intro: **−21..−30 dB → −2.9..−13.5 dB** (median ≈ −6 dB).

## 174.3 Fix B — `volumeScale` (0xE0) is carried, not counted

The engine's channel volume is THREE multiplicands: `volume · volumeScale · fadeVolume` — decomp
`seqplayer.c:1385` (OoT `volexp = value/128`, default 128) and the same /128 law in SM64
(`chan_setvolscale`, `seqplayer.c:1726`). Our import counted 0xE0 as an approximation and dropped the
multiplicand entirely, so every passage under a volexp played at the wrong level. It is absolute-replace
state (not a fade), so it folds into the 0xA3 exactly like a setvol: `foldedVolume` now multiplies
`volumeScaleRaw/128`, the channel mapper applies it on change, and a stray LAYER-scope volexp stays counted
(the format defines it for the channel context only). Report line: `volume scale: N 0xE0 …`.

**Measured:** Lon Lon carries 2 such sites; the pin ([11e]) asserts 127·(64/128) = 64 half-level, setvol
100 under it = 50, and restore-to-128 = 100.

## 174.4 New audit seams

* `psfinfo --n64-notes <set> <seq> [track]`: the imported model's per-note dump (tick/key/duration and the
  volume·expression level in force) plus a per-second sounding-concurrency histogram — our side of the
  oracle's per-voice windows, the standing A/B instrument for note-length and volume questions.
* `psfinfo --n64-render <set> <seq> <out.wav> <seconds> <rate> <soloTrack>`: the solo-track render
  (mutes every other track) so one model track's level can be measured directly.

## 174.5 Verification

`tests/n64_import` **571/0** (new [11e]: the VolumeScale fold), `tests/n64_sfx` **PASS with fixtures**
(the sample-derived-gates pin ≥1 row; measured 12/14), `tests/n64_playback` **116/0** (the pinned render
checksums did not move: SM64 seq 1/2 have no 0xE0 sites and no delay-0-with-bank notes; OoT seq 3's first
2 s is unaffected), full `ctest` **238/238** with `AKSEQ_N64_DIR`, zero warnings in the build, zero new
warnings in the touched tools. The oracle A/B artifacts live under `scratch/n64/work/audit-bends/`.

What the checks catch if the fixes are absent: [11e]'s 0xA3 operands cannot exist (the old fold has no
scale input); the sfx pin counts 0 rows with sample gates (the old plan never carried sampleSeconds);
`--n64-sfx` on player_023 prints no "delay-0 note(s) whose bank-resolved sample…" sentence.

## 174.6 Open (`[?]`)

1. **SM64 dynamics** (the flat render): the drum-attack character (docs/171 §171.5 item 2, onset-jump ratio
   ours 7.7 vs oracle 16.2) and the release tails. The velocity/gate/tempo laws are proven equal, so the
   residual is in the envelopes and the percussion transients — a measured, self-contained next round.
2. **OoT/MM vibrato** (317 SFX sites), the song-level loop pair (G6/N3), the −12 dB Player volume unity
   (docs/171 §171.2d) — unchanged from docs/173.
3. Lon Lon's residual −6..−8 dB windows: plausibly the same drum-attack class; re-measure after 1.
