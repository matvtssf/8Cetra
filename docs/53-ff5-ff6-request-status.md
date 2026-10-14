# 53 — The FF5/FF6 music work: request-by-request status

Written for the user, so a glance answers "where is each thing I asked for". Every number here is measured and
its instrument is named; every open item names the exact next step. The detailed records live in
[44-ff5-snes-akao-reference.md](44-ff5-snes-akao-reference.md) (§10–§11), [49-ff6-snes-akao-reference.md](49-ff6-snes-akao-reference.md)
(§14.5), [50-ff6-effects-specification.md](50-ff6-effects-specification.md) (§2.1/§2.1a) and the Lead's
[52-ff5-ff6-cross-driver-verification.md](52-ff5-ff6-cross-driver-verification.md) (§1–§12).

## 1. Clicking sample loops — FIXED in both drivers

| | before | after | the cartridge's own rate |
|---|---|---|---|
| FF5 looped articulations wrapping at >=4x the waveform's own step | 10 of 28 | **3** | 2 of 25 |
| FF6 | 21 of 44 | **3** | 3 of 43 |

No click-free loop is bought with detune: the tuning shift is budgeted at 25 cents (60 only when it removes a
click), and the loop-pitch sign was inverted in both drivers (FF5 mean fineTune `+2.70 -> -2.70`; FF6
`+1.0 -> -0.99`, residual ~57 -> <=1 cent). Instruments: `snes-bank` seam census, `ff5_decode`/`ff6` gates,
`Mesen` seam comparison.

## 2. Opcodes, all of them — evaluated, with the negatives kept

* **THE BIG ONE, FIXED: the FF5 stream could not be READ.** A stray `$F1 LoopEnd` was emitted as a stray
  `0xC9 LoopUntil` — **1,089 closes with no open `0xC8`** — which left the reader's loop state inconsistent and
  parked the walk on the header's `0xFF`. **31 of 67 songs' converted bytes were refused by the decoder and 25
  of 67 exported PSFs refused to re-walk.** Now **0 and 0**, verified by four instruments including the Lead's
  own independent round-trip and a re-export of the song that used to refuse. This is very likely the audible
  *"sequences are jumbled / out of order"*.
* **Tempo — FIXED:** a frozen output clock swallowed mid-song changes (`211 -> 240` emitted `0xE8`; songs with
  a short read **17 -> 0**; Tenderness `1 of 9 -> 9 of 9`).
* **ADSR — FF5 FIXED, and FF6's is now IN FLIGHT because a census found the real cause.** FF5 went from one
  envelope for 40 articulations to **5 on song 0 and 4 on song 6**, converted through
  [46-snes-psx-adsr-conversion.md](46-snes-psx-adsr-conversion.md) (attack, sustain and the RR-6 exponential
  release at 7.94 ms against the SNES's 8.00 ms); FF4's GAIN envelope is gone. For FF6, the bank keeps the
  neutral envelope for two measured reasons (the ROM bank record is exactly `u16 length` + BRR with **no
  envelope field anywhere**, and the runtime `$1A80` table is patched per-song while the game runs) — **but those
  are measurements about the BANK, and the SEQUENCE carries its own envelope: `$DD`/`$DF`/`$E0` (attack rate,
  sustain rate, sustain level) are used 739 times across 36 of the 77 songs and were being DROPPED as one class
  with a reason that is true only of `$E1 AdsrDefault`, which no song uses.** FF5's converter already converts
  exactly those fields through docs/46, so FF6's are being converted now, with a gate anchored on the 739.
* **LFO — FF6 FIXED against a cartridge measurement; FF5's mapping verified, its oracle missing.** The FF6 law
  was **76x too fast** (`f = increment * 36.8664 / 512` predicted 36.87 Hz; headless Mesen measured
  **0.4847 Hz** at one sample per frame). Corrected to `f = increment * 124.0736 / 131072`, clamps
  **299 of 300 -> 0 of 300**, worst error **7374 -> 1331 cents**, with the honest caveat recorded that the
  constant is a CALIBRATION and that the driver's timer disagrees by **3.366x**, cause unestablished. FF5: 134
  `$D7` sites -> 134 `0xB4` + 134 `0xB5`, ranges and roles preserved one-for-one, and the driver masks neither
  cell — so FF6's inversion class does not apply. **No cents figure is derivable for FF5** (no cartridge trace),
  and that is stated rather than invented.
* **Loops — FIXED:** FF5 now loops **375** tracks against the cartridge's 340, with **0 of 67 songs** short of
  the cartridge (was 3) and **no regressions**; FF6's bank agrees with the hardware's BRR loop bit on **all 71
  rows**, and an exported PSF now carries the loop (**0 -> 916** in-stream events, all 458 windows matching the
  metadata).
* **Fades and volume — enumerated, nothing silently lost.** FF5: `$D2` 1843 -> 1865 `0xA8`, `$D3` **104 ->
  104** `0xA9`, `$D4` 710 -> 806 `0xAA`, `$D5` **96 -> 96** `0xAB`, `$F4` **6 -> 6** `0xE9`, `$F5` 1 -> 1,
  `$F6` **used by no song**, so even that limitation carries a zero count. The anchor rule is applied. **And
  the fades reach the FILE the user plays, not just the model**: across 30 exported FF5 PSFs, `psfinfo --disasm`
  finds **32 `A9 ExpressionFade`** and **40 `AB PanFade`** events. The one open sub-question is the LENGTH unit, now **raised and tested structurally**: the fade stepper `$0A62` is
  called from two sites inside the tempo routine `$0304`, whose only reference is a `CALL` from `$02C5`, so it
  sits on the tick side; what remains is whether those sites are gated by the tick carry.
* **`$DB` tuning — FIXED** (3 events; 0.293 cents per unit read from the driver's own `adc`).
* The remaining FF6 measurement questions are stated with their next steps and unattempted: R-1's mechanism
  (a write-watchpoint this MCP does not expose), R-2 the depth law, R-3 `$DB`'s octave dependence, R-4 the five
  boot rows' near-DC loops.

## 3. Mapping modal and tuning — FIXED and looked at

* The reported defect was real: a driver change never rebuilt the instrument model, and the target manifest
  fell back to the SOURCE game's catalogue (398 FF5 names on target programs). Fixed.
* Verified by looking, not by a test: a screenshot of the modal with the FF6 output driver shows INPUT `#4
  sfx5` / `#40 chh` and OUTPUT `29: per1 (GM 116) - approximate match` / `37: Chh (GM 118) - closest match` —
  the suggestions come from the **currently opened output driver**.
* Tuning follows the origin game: FF5's loop-pitch sign fixed and its residual measured; FF6's sign fix above.

## 4. Whole-game sample import — FIXED and verified in the app

* FF5: `FF5 bank: 40 articulation(s) (28 looped, 12 one-shot) from the WHOLE 40-row library ... 236336 bytes`.
* FF6: `FF6 sample bank, 71 articulation(s) (48 looped, 23 one-shot) ... 421376 bytes`.
* Both were previously the song's own rows only. Verified end-to-end through the app's import path with the
  bank replaced, and independently by the Lead's library-scope test (`tests/snes_library_scope`).

## 5. The ARAM target — per the ruling you gave

* The limit is the **output driver's** hardware (FF7/PSX = 512 KiB in the normal configuration; SNES/SFC = 64
  KiB when the output driver is FF5 or FF6), and the used figure is **the loaded song's live working set** —
  the samples the song actually sounds, plus its sequence, the driver runtime and the selected reverb.
* Verified by looking: the top-right readout reads `ARAM SNES/SFC 42K / 64K (65%)` with its legend, and the
  card reads `Allocation Budget (FINAL FANTASY VI) 42 KiB / 64 KiB (65%)`, "Counted: the loaded song's working
  set ... against FINAL FANTASY VI's maximum", with the imported library's size stated beside it. FF7's Prelude
  is unchanged at 487/512.

## 6. Documentation — updated, including the wrong readings

Every section above is in the docs with its instrument, and the retractions are recorded rather than dropped:
FF6's 54-envelope ROM read (retracted — bytes past the driver image), the exported-pointer "off by two" and
"the export path corrupts the buffer" (both refuted by the writer/reader arithmetic and a byte diff), a
circular mid-song-capture test (withdrawn), the FF6 ADSR live-table capture (superseded), `docs/44` §10.0's
stale `96` unresolved-jump stops (**corrected to 54**), §5.3.1's `$06CA`/`$06CF` addresses (**zero references
in the driver image** — corrected), and the `mml-spans` check (it asserted a tiling rule the span model never
promised; fixed, and falsified by construction).

## Open, with the exact next step

1. **FF5 missing intros — FIXED, and it was us deleting them.** The trim dropped every note before a looping
   track's loop point. Its premise was right (the fixture's `dp $0C` is a mid-pass position — the live driver
   reaches addresses *below* it, and Victory's own restart set lands on those minima) but its conclusion was
   wrong: the material between the entry and the loop target is the **first pass the song plays**, not a
   previous pass's tail. A content test with no addresses in it — does the pre-loop (key, duration) sequence
   appear as a contiguous run of the loop body's own sequence? — split the corpus: **100 of 135 tracks carry
   openings (2,397 notes), 35 carry genuine tails (286 notes)**, and on substantial pre-loops it is **54 against
   10**. The drop is now **conditional**, with the threshold (`>= 8` notes) and the asymmetry justified in code
   (an opening called a tail deletes music; a tail called an opening replays a few notes, so ambiguity keeps).
   Through the shipped binary: `111 Tenderness in the Air` **340 -> 456 notes** (`events 887 notes 456`, loop
   intact), `108 Victory's Fanfare` **211 -> 291**. Pinned in **both** directions: removing the condition fails
   the per-song checks at 340/211, never dropping fails the tail check.
2. **FF5 missing notes / late legato bend** (`101 Ahead on our Way`). The missing-notes half is largely the same
   defect as item 1 — its tracks 0/2/4/6 were in the 100 restored openings — and the decode loses nothing else
   measurable: 0 dangling holds, 0 unresolved-jump stops, every one of its 8 programs selects a sample. The
   "legato" half is narrowed to two candidates by measurement: **one melodic track re-attacks at 2.46x the
   hardware's fastest voice while two are at or below it** (tracks 2/4/6/7 are percussion, where per-hit
   re-attack is correct), or the **envelope shape** — the next measurement is the cartridge's ENVX rise time per
   note against the envelopes our converter emits from docs/46.
3. **Victory's octave** (`108 Victory's Fanfare`). Articulation unity is **measured and excluded** (two programs
   on one track at identical shift; five of eight tracks within 2.5 cents), and the implied-key comparison found
   **no legal voice-to-track pairing** (three voices hold the same SRCN), so its ±10–17 semitone spread is the
   ownership confound rather than a tuning offset. **The live lead is the decoder's own admission**:
   `akao_snes_v3.cpp:850` starts every track at an ASSUMED octave (`kFf5OctaveStartDefault`) and the decoder's
   diagnostic says the origin is unestablished — our keys reach 103 where the cartridge's material for that
   articulation tops out at 83, which is the shape of one octave too many. **Next step: read the driver's own
   octave field from its `$E5`/`$E6` handlers** (is it masked or range-checked?) **and what initialises it
   before the first `$E4`** — the captured per-song zero page is the candidate origin. The repeating
   `E5 0B 47 74` figure is NOT a desync, by the way: `noteIndex = opcode / 15` makes it noteIndex 0/4/7 — a
   rising triad with a constant duration index.
4. **FF5's LFO oracle** and **the fade carry gate** — both need a trace/watchpoint this MCP does not expose.
5. **FF6 wrong-samples report** — triangulated: every software link is verified (program->row join, naming,
   library hashes 0/71, slot map 0/77, exported records, **upload 71/71**, pitch rate-corrected). The only
   remaining candidate is the **snapshot data the join was derived from**, which is oracle-only. If you can
   hear a specific wrong sample, naming the song and the instrument is what would let it be chased further.
