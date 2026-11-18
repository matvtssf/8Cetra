# 207 — Baking a source onto an output driver: what is baked, and what is not

The user, 2026-11-17, after loading Twilight Princess `shop04.bms` and switching the output driver to FF7:

> all the notes messed up.. are output drivers that don't support multiple drum kits and such, aren't they all
> supposed to be hard baked into the capabilities of each output driver? that's another thing that needs to get
> audited. I want to be able to take the wii shop channel music and convert it to Final Fantasy 7 if I want to

They are right about the principle. This document is the audit: what the projection already bakes, what it did
not (and now does), and what is still missing for the Wii Shop Channel and Twilight Princess.

## 207.1 What was fixed in this round (`3bd1a6f5`)

`realizePsxSequence` (`core/src/hub/psx_realize.cpp`) now prepares a COPY of the hub before making a single
event, because an AKAO/PSX target has two hard limits and neither is repairable in the byte stream afterwards.

**1. The tick base.** The AKAO driver's beat is 48 ticks — `akao_encode.cpp` writes `FD 30 04` whatever the
model claims — while `HubTiming::ticksPerQuarter` is the SOURCE's base (docs/154 D-hub-1). Twilight Princess
`shop04.bms` is 120 ppq: 12478 ticks at 128 BPM is 48.7 s, and realized verbatim it became 260 beats = 121.9 s.
`rescaleToPpq` now scales every tick and span (notes, programs, controls and their fades, vibrato delays, pan
LFOs, slides, envelopes, tempo/meter maps, length, loop) and reports it.

**2. One voice per track.** An AKAO track is monophonic: a note byte's own span IS the wait to the next event, so
two notes that start on the same tick cannot both sound. Measured on the Wii Shop Channel's main theme (`SEQ_4`,
12 tracks, 1326 notes, 48 ppq):

| track | notes | notes at gap 0 |
|---|---|---|
| 5 | 211 | 145 |
| 9 | 148 | 113 |
| 10 | 155 | 107 |
| 11 | 159 | 109 |
| 12 | 39 | 12 |
| all others | — | 0 |

**486 notes sit on the same tick as the note before them on their own track, and the song contains no 1- or
2-tick gap anywhere.** Realized as-is, the exporter's repair (commit `fe2d7e0a`) dropped all 486 — 37 % of the
song. `splitPolyphonicTracks` now assigns overlapping notes to their own tracks by greedy first-free allocation
(the same rule the N64 importer's Flatten uses), copies the per-track program/control/envelope state to every
lane, and names a 63-track ceiling instead of folding notes back onto a track that cannot hold them.

The session hub is never modified: the GC/Wii engine plays it directly and must not be rescaled.

## 207.2 What was already baked

* **Samples.** `gc_bake_to_psx` decodes each JAudio wave, resamples it to the target rate and encodes PSX-ADPCM,
  reporting the SNR, the loop placement and the resample count.
* **Instrument slots.** One articulation per (bank, program) slot, in first-use order, with the program map the
  Player reads.
* **Drum kit rows.** A percussion slot's per-key waves are baked as their own articulations, published as
  `programMap[kPercussionProgramBase + key]`, with the Pmap pan carried on the row.
* **Effects the target cannot express** are counted and named rather than invented (the effect map's job).

## 207.3 Still not baked — the open gaps

**A. Drum rows above key 63 have no program.** `gc_bake_to_psx.cpp:284` publishes `programMap[64 + key]` only
for `key < 64`, because the reserved percussion region is 64..127 (64 rows). Twilight Princess `shop04.bms`'s
percussion keys run **30..100**, so every row from 64 up is baked as an articulation the Player can never select
(it exists only for the SF2). The region is also only 64 wide while a song may need more than 64 kit rows across
its kits — shop04 reports **113 percussion keys across 2 drum kits**. The fix is to assign a compact global kit
index (0..63) at bake time and have the sequence carry `0xA1 = 64 + index` before each percussion note, with the
row's `unityKey` set so the sample plays at its recorded rate; rows beyond 63 must be merged by wave identity and
the merge counted. This is the "multiple drum kits" case the user asked about.

**B. The sequence never states a percussion program per note.** The GC importer's display/fallback model gives a
percussion track one track-level program (the slot), so every drum key on that track resolves to the SAME
articulation and is transposed by its key. Nothing emits `0xA1 = 64 + kitRow` for the notes, which is the
convention the N64 and NinSPC paths already use (`ninspc_to_akao.h:34`, `n64_import.cpp:1036`). Without A, this
cannot be finished.

**C. The sample bank does not fit the FF7 host.** TP `shop04.bms` needs **4,026,752 bytes** of the host's sample
section; the FF7 host image holds **483,216**. The export refuses correctly
(`replaceBankInImage: the replacement bank needs 4026752 byte(s) ... which holds 483216`) but there is no
capability bake between "the source needs 4 MB" and "the target has 483 KB": nothing downsamples, drops the least
used kit rows, or tells the user which instruments would have to go. The Wii Shop Channel's `SEQ_4` does fit
(it exports; 718,648 bytes), so this is the TP-scale case, not a universal blocker.

**D. Program numbers are source-domain in the hub.** `HubProgramChange::program` is the JAudio bank index (bank 11
carries 240 of them; TP `shop04.bms` uses program 190 on its lead track). The hub is right to keep the source's
own number, and the display model already maps it to a slot, but any consumer that writes `0xA1` straight from
`program` would emit an operand above 127. The projection's `articulationOf` path handles it; a future writer
must not bypass it.

## 207.4 What this means for the user's two goals

* **Wii Shop Channel → FF7**: works, and now keeps all 1326 notes instead of 840. The export writes a
  718,648-byte PSF that the PSF oracle detects as AKAO driver type 1.
* **Twilight Princess `shop04.bms` → FF7**: still blocked by gap C (4 MB of samples into a 483 KB host) and
  gaps A/B (its 2 drum kits and keys up to 100).

## 207.5 Verification

`tests/hub_planner.cpp` gained 5 checks (253 total, 0 failed). Proven non-vacuous by restoring
`core/src/hub/psx_realize.cpp` from `HEAD` and rebuilding: 4 fail — "realized at the AKAO driver's 48 ticks per
beat", "a chord is split onto its own monophonic track", "60 ticks -> 24", "no realized track holds two attacks
on one tick" — and the gate reads 249 passed / 4 failed.

The GUI binary could not be relinked this round: the user's running `akseq-qt.exe` holds the link (`LNK1104`),
which is the documented refusal. The core library and the gate are built and committed.

## 207.6 Correction (2026-11-17, `0760a288`): the polyphonic split is NOT enabled

§207.1's second item describes `splitPolyphonicTracks` as part of the realized path. It is not: enabling it
unconditionally in `3bd1a6f5` turned a Wii Shop Channel export into a **hard FAIL**, because the rest of the
pipeline still assumes ONE REALIZED TRACK PER HUB TRACK — `bakeSourceByteEffects` refuses a sequence whose track
count differs from the hub's ("REFUSED: the sequence has 26 track(s) but the hub score has 12"). The split now sits
behind `PsxRealizeOptions::splitPolyphonicTracks` (default **false**) with the refusal named at the option and at the
call site; `tests/hub_planner.cpp` drives it with the flag ON, so the algorithm stays tested while it is unshipped.

Consequences for the claims in this document:

* §207.4's *"Wii Shop Channel → FF7 … keeps all 1326 notes instead of 840"* is the **flag-ON** measurement, not the
  shipped behaviour. With the flag off (the shipped path) the export still writes a valid PSF and still keeps
  **840 of 1326** notes: the 486 same-tick notes are dropped by the exporter's chord repair (`fe2d7e0a`).
* §207.5's 5 checks and the non-vacuous 249/4 run stand: they pass the flag on, which is the point of the option.
* The **tick-base rescale** (§207.1 item 1) ships and is untouched by `0760a288`; TP `shop04`'s realized length is
  48.7 s, not 121.9 s.
* The lane-map work needed to ship the split is the prerequisite for gaps A and B below it: `bakeSourceByteEffects`
  (and anything else keyed by track index) must be handed the realized-track → hub-track map before the split can
  be enabled in the product.
