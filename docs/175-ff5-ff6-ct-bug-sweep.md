# docs/175 — FF5 / FF6 / CT driver bug sweep: work packages for delegation

2026-11-11. Source: the user's bug report pass (17 symptoms across FF5 / FF6 / CT), grouped into
measurable work packages. Each WP is self-contained enough for one agent to pick up and run:
fixtures, symptom, ranked hypotheses, the exact measurement recipe, the likely fix locations, and
the acceptance bar. Nothing in this document is a fix — every WP starts with an ORACLE MEASUREMENT.

## Ground rules (bind every WP)

1. **The oracle is spcplay first.** `C:/ai_tools/spcplay/spcplay.exe` (SNESAPU) and its MCP wrapper
   `python C:/ai_tools/spcplay/spc_oracle_mcp.py --port 8799` (tools: `spc_render` with
   `solo_channels`/`mute_channels`, `spc_info`, `spc_f0`, `spc_f0_compare`). SNESAPU caveat (known
   disagreement, docs/135 §6): it plays a 2-block loop body as 32 samples where chipsynth plays 31 —
   loop-PITCH questions carry that caveat, everything else is unambiguous.
   **CHANNEL INDEXING (measured 2026-11-12, docs/179 §9): spcplay `-s`/`-m` channel numbers are 1-BASED**
   (channel N = 0-based DSP voice N−1 = 8Cetra track N−1), and `--solo 0` mutes *everything* (a silent
   1.0 s wav, no error). 8Cetra mute masks are 0-based bits. An oracle-vs-ours A/B must therefore pair
   `--solo N` with 8Cetra `mute_mask = 255 & ~(1 << (N-1))`; the Lufia round's "+290 cents" was exactly
   this off-by-one (oracle `--mute 239` soloed track 3, ours soloed track 4, a written-in harmony third).
2. **8Cetra renders come from the audit tool or the in-app MCP**, never hand-patched WAVs:
   `snes_spc_route_audit.exe wav ff5|ff6 <spc> <track> <outdir> <seconds>` (track solo, both routes),
   `... sustain <spc> <program> <key> <seconds> <out.wav>` (one note), `... dump/inspect/brr` for
   bank forensics; `scratch/ff5_stream/ab_audio.py` for time-aligned A/B.
3. **A symptom is not understood until the oracle render and ours are time-aligned and the delta is
   named** (spectral, timing, or level, with numbers). No "fixed" claims without the A/B.
4. **Fixtures are read-only.** Never delete or rewrite anything under FF5SNES/, FF6SNES/, CTSNES/.
   New renders go to scratch/.
5. **The FF5SNES corpus digest in tests/ff5_bank.cpp is corpus-dependent** — adding snapshots
   changes it (re-pin with a dated comment naming the additions; done twice already).
6. Shared tree: check in/out in AGENT_CHECKIN.md; never sweep another agent's staged files.

## Report → WP map (every user report accounted for)

| Report | WP |
|---|---|
| FF5 vibrato delay 2x too fast | WP-D |
| FF5 316 The Prelude echoes too loud | WP-G |
| FF5 127 Musica: noise "filter with resonance" | WP-F |
| FF5 127 Musica track 4 M11 octave-down sweep + unstable first sweep | WP-E |
| FF6 313 Last Dungeon intro blips; M14 ch7 bass breaks M15; wrong sample names | WP-A + WP-B |
| FF6 301 New Continent intro tones missing/blipping | WP-A |
| FF6 214 Devil's Lab blips + noise sweeps off | WP-A + WP-F |
| FF6 206 Spinach Rag missing detuned chorusing | WP-C |
| FF6 205 Slam Shuffle whiny noise; "Q on a filter"; looped tones = blips | WP-F + WP-A |
| FF6 202 Coin Song looped tone buzz; FF5 126 Reminiscence same tone | WP-A |
| FF6 Ending theme / CT 102 Chrono Trigger: loop markers system | WP-H |
| CT 308 Undersea Palace PWM pitch + editable PWM settings | WP-I |
| CT 204 People Without Hope memory-state first notes | WP-J |
| CT 302 Tyran Castle missing tones | WP-A |
| CT 999 Fall of Zeal pitch bends misaligned | WP-E |
| CT 999 Ozzie Laugh "clickclick click" | WP-K |
| CT 999 Ozzie Scream plays the castle theme instead of the SFX | WP-J |

---

## WP-A — FF6/CT "looped tones not looping" (the blips) and the Coin Song buzz
**Size: large. The highest-value root-cause hunt in this sweep. Reports: 5 songs + 2 single-symptom.**
**STATUS: PARTIALLY FIXED (cd96a2f8, 2026-11-11).** The root cause turned out to be NEITHER the
driver loop table NOR the DIR loop points: the resident-kit DIR records carry `loop == start`
WITH the repeat bit on their END block (the hardware replays the whole sample from the top), and
the snapshot extractor classified every loop==start record as unlooped because the FF6/CT caller
did not set `residentLoopAtStartLoops` (the FF5-only flag from 2026-11-08). The rows encoded
END|MUTE: the sample played once, the voice stopped, the envelope tail ran out -- the blip.
Measured: 313's tracks 0-5 (the melodic pads) rendered ~500x too quiet; the sustain probe
reproduced the blip on ONE held note; after the one-line flag fix, track 0 renders
526->600->192 with re-attacks every measure and the full mix carries the oracle's structure.
STILL OPEN under this WP: the same resident-loop reading for the CT ROM route
(`buildSnesRomSlotBankForImport`, whose `entry.looped` still says 0 for residents -- CT ROM-route
previews still blip; the .spc route the user audits is fixed) and the Coin Song/Reminiscence
loop-buzz (a different, interior-loop alignment defect). The new probes (`wav ff6|ct`,
track forensics via `track 0x40+n`, ff6/ct sustain mode) live in snes_spc_route_audit.cpp.

**Symptom.** Specific sustained tones in FF6 313/301/214/205/302 and CT 302 play as short blips:
the voice attacks, runs a moment, and cuts — the classic sound of a one-shot sample hitting its
END flag because nothing looped it. On the oracle (and hardware) these tones sustain. Separately,
FF6 202 Coin Song's main tone DOES loop but with a buzz (loop point wrong by some bytes); FF5 126
Reminiscence uses the same sample and shows the same buzz.

**Fixtures.** FF6SNES/`313 Last Dungeon.spc` (intro), `301 New Continent.spc` (intro + mid-song
synth line), `214 Devil's Lab.spc`, `205 Slam Shuffle.spc`, `202 Coin Song.spc`; CTSNES/
`302 Tyran Castle.spc`; FF5SNES/`126 Reminiscence.spc`, `202 Coin Song.spc` if present.

**Ranked hypotheses.**
1. The loop lives in the DRIVER'S per-song loop table, not (only) in the DSP DIR page. Precedent:
   FF4's driver keeps a per-song (start, loop) record table at ARAM $1F00 (docs/24 §1.3) and our
   FF4 snapshot bank reads it. The FF6 V4 and CT drivers very likely carry the analogous table,
   and our FF6/CT slot banks read loop points from the DIR page instead. A DIR entry with
   loop == start (one-shot looking) but a driver table entry with a real loop = exactly "no loop
   in ours, loops on hardware". **Measurement:** pick ONE blipping tone in 313: identify its SRCN
   slot and the moment it sounds; dump the DIR entry (start/loop); scan the snapshot ARAM for a
   (start, loop) record pair matching that DIR start (the FF4 table shape: u16 start, u16 loop,
   terminated by 0xFFFF); cross-check the addresses against the driver's table base (the FF6/CT
   analog of $1F00 — find it from the driver disassembly or by structure). spcplay looping the
   tone proves the snapshot carries the information somewhere.
2. The loop solve chose "no loop" for these rows (hasLoop/loopOffset in the FF6 library, or the
   .spc route's END|REPEAT walk rejecting them). Check `art.spuLoop == art.spuStart` for the
   failing rows in the built bank (inspect mode / a probe).
3. The row IS looped but the loop length is so short the voice's envelope dies first (blip-like) —
   distinguishable by measuring the blip duration vs the loop length.

**Fix locations (hypothesis 1).** The .spc slot bank (`core/src/play/snes_auto_bank.cpp`,
`buildSnesSpcSlotBankForImport`) and the FF6/CT ROM routes (same file + `akao_bank.cpp`
`buildFf6BankForImport`): prefer the driver table's loop when it disagrees with DIR (the FF4
snapshot-bank precedent: "record k reads its own byte"). Keep the cartridge/snapshot parity rule:
both routes must install the same loops or ct_snes section F fails.

### WP-A progress log — 2026-11-11, first measurement session (313 Last Dungeon)

**THE SYMPTOM IS NOT LOOP POINTS.** Measured so far, all with the new audit probes
(`snes_spc_route_audit wav ff6|ct <spc> <track|0x40+track> <dir> <sec>` — full mix/solo/track-event
forensics; `sustain <spc> <program> <key> <sec>` now takes ff6/ct snapshots too):

1. **DIR dump** of 313: 14 entries; slots 0/1/2/5/6 = the resident 32-64-sample kits (END|LOOP,
   DIR loop == start); **slots 33 (6400 samples) and 36 (4000 samples) = END-without-LOOP,
   DIR loop == start** — one-shot-looking big melodic samples; no driver (start,loop) record table
   found in an ARAM scan (the one hit overlapped the DIR page itself — false positive).
2. **Full-mix A/B vs oracle**: the oracle modulates (rms 76-137 per 100 ms); ours is a FLAT wash
   (rms ~2820 constant). Track solos: **track 6 (program 35) is the flat drone**; tracks 0-5 (the
   actual melodic pads, programs 1/32) render at **rms 0-5 — ~500x too quiet**; track 7 has real
   notes but quiet. The oracle's audible music IS tracks 0-5.
3. **Sequence decode is healthy**: track 0/6 event dumps show proper notes, keys, durations
   (whole notes with ties, 8-tick figures with rests). The bank data is healthy: art 1's stored
   PCM decodes at **full scale (pcmPeak 32768)**; art 8 at 21933; art 11 (the drone) at 28225.
4. **Sustain probe isolates the blip**: ONE held note through the same bank --
   program 1 (art 1, the 4-block resident pad): **attacks ~250 ms then goes DEAD** (the user's
   blip, reproduced in isolation); programs 32 and 35 sustain their full notated length and
   release correctly.
5. **Art 1's stored PCM**: head = zeros (the driver's silent-prepend block), then the loud square
   seed content, loopBodyPeak full-scale. The loop point = the sample's start (DIR loop == start),
   so the loop should replay [silence + square] -- a buzz, not death. **The voice's sound STOPS
   while the note is still held.**
6. The silent tracks' control streams carry `$C2 0` (twice), `$EA 0x2016/0x2015` (the V4
   per-slot page pointers), `$AD 43 / $B1 64 / $BB 6` (ADSR overrides) -- all legitimate values
   (0x43 = the docs/46 table's SNES-AR-8 attack, in range for FF7 songs). The loud tracks carry
   none of these.

**Conclusion of the session: the defect is in the PLAYBACK of the resident-kit rows** -- a voice
whose sample carries END|LOOP-with-loop==start dies after one pass instead of looping (or its
loop body decodes silent). The candidates, in order: (a) the Player/chip's END|REPEAT handling
for a row whose `spuLoop == spuStart` (the repeat address is the FIRST block -- check
`chip::spu` decode + `voice.loop.repeatAddress` for this shape); (b) the FF6 slot bank's transcode
of the silent-prepend resident kit (the 2026-11-09 FF5 ROM-route precedent: decode the UPLOADED
form, silent block included); (c) the `$C2 0` semantics (echo-clear vs noise-mode) on the silent
tracks. **Next step:** trace art 1's voice in the chip decode (does the END|REPEAT block jump to
block 0?), then the (b)/(c) candidates. The ADSR-value red herring is CLOSED: 0x43 is the
docs/46 table's own output, in range, loud on FF7-native songs.

**Acceptance bar.** Every cited tone sustains in our render through at least 3 loop cycles;
time-aligned A/B vs the oracle within a few cents of envelope; the Coin Song/Reminiscence buzz
measured gone (seam-step metric under the docs/94 6E click rule); ct_snes and ff6 tests green.
**Delegation:** one strong agent; needs the driver-table forensics patience. No UI work.

## WP-B — FF6 wrong sample names in track lists
**Size: small.** Fixture: FF6SNES/313 Last Dungeon.spc. The track list resolves program → row via
`ff6LibraryRowFor(songIndex, program)` then names via the library table (`buildFf6BankForImport`
in `akao_bank.cpp`, the "USER'S NAME FOR THIS SAMPLE" join). Suspects: the per-song join returning
the wrong library position for this song, or WP-A's driver-table loops changing the row identity.
Measure first: which slots/names the song's directory actually loads (dump) vs what the list
shows. **Acceptance:** 313's track list names match the library rows the directory loads;
ff6 tests green.

### WP-B progress log — 2026-11-12: FIXED in 7b67a2cc (the shown list never held the game's names at all)

**THE DEFECT WAS THREE FAULTS IN A ROW, not one wrong table entry.** Measured over all 166
`FF6SNES/*.spc` fixtures, on three independent sides: the SHOWN side (`build-ui\ui\akseq-qt.exe --spc
<fixture> --report` -> the shell's own `trackName track N name=... shows=...` lines, the exact strings
`ArrangementView::instrumentNameReport()` paints); the title-join side (`snapshotSampleNames()`); and
the LOADED side (each DSP directory entry at ARAM `$5D<<8` walked to its END block and content-matched
against `instruments/ff6.sample_library.json` -- the extraction's own method,
`counts.snapshotsResolvedByContent` = 163/166).

1. **THE SHOWN LIST COULD NOT CARRY THE NAMES.** The `.spc` slot bank the Open path installs,
   `buildSnesSpcSlotBankForImport`, rebuilt every row's name as `"Sample <slot>"` and threw away the
   auto bank's library-name join. So even a correct join could not reach the track list: on the
   pre-fix tree the cited fixtures' `trackName` rows read `Sample 0`/`Sample 1`/..., and the pin's
   corpus check measured **2238 of 2238** loaded rows named wrongly.
2. **THE TITLE JOIN WAS A FIRST-MATCH SUFFIX, AND IT TRIED THE FF5 TABLE FIRST.** Measured on the
   pre-fix `snapshotSampleNames()`:
   * 9 of 166 fixtures joined the **FF5 slot map** -- the wrong game's library -- because four FF6
     titles are shared with FF5 songs: `106 Fanfare` ("Fanfare" suffix-matched FF5 "Victory's
     Fanfare"), `124 The Decisive Battle`, `303 The Fierce Battle`, `316 The Prelude` (+ their
     `ff6-*` copies). "Fanfare" also suffix-matched the FF6 decoy "999 Unused Fanfare" before its own
     "106 Fanfare" by the same rule; "Train" matched "116 The Phantom Train" only by forgetting the
     word "Phantom", which happened to be right because the extraction unions those captures.
   * 14 fixtures joined **nothing at all**: `314b`/`314c` ("Dancing Mad (part 2/3)"), `315b` ("Ending
     Theme (part 2)"), `3.15 - Ending theme #2 fixed for TSSF` (ID666 "3.15 - Ending Theme #2"),
     `999 Strong Wind` ("Strong Wind"), `999 Train` (**EMPTY** ID666 title -- this file also carries
     an APE tag, not a title), `216 uh` (ID666 `"??"`), the two composites `999 Dancing Mad (Full)` /
     `ff6-b01`, and the foreign V4 test snapshot. Their lists fell back to placeholders/FF7 words.
3. **THE LOADED SIDE was already right.** 313 Last Dungeon: all 14 named DIR rows match its own
   library rows, and its title join happened to be correct -- the acceptance held for 313 but the
   mechanism did not work for the other 15 fixtures (the WP-B text's "suspects" were both wrong; it
   was neither the row identity nor WP-A's loops).

**SHOWN vs LOADED, post-fix (app `--report`, cited fixtures; loaded row = DIR content match).**
Pre-fix `shown` was `Sample <slot>` for every line below (the pin failed on exactly that).

| fixture | shown track names (post-fix) | loaded rows include | verdict |
|---|---|---|---|
| 313 Last Dungeon (ord 71) | sfx2, timpani, sbass, sfx1 | trumpet, timpani, strings, sbass, rsnare, crash | match |
| 106 Fanfare (ord 40) | trumpet, dbass2, dguit, rsnare, kick, sfx1 | trumpet, dbass2, dguit, rsnare, chh, ohh, kick | match (was FF5) |
| 999 Train (ord 29, EMPTY title) | sfx1, chh, sfx5 | nguit2, trumpet, strings, bassstr, trombone, timpani, flute, rsnare, chh | match, content-named |
| 315b Ending Theme (part 2) (ord 76) | strings, bassstr, trombone, rsnare, crash, timpani | strings, bassstr, trombone, oboe, horn, crash, timpani, harp | match (union 3.15) |
| 3.15 - Ending theme #2 ... (ord 76) | same names as 315b | same union rows | match |
| 314b Dancing Mad (part 2) (ord 52) | organl, tbell, organh, sbass, crash, timpani | organl/tbell/organh/sbass/... | match (union 314a) |
| 999 Strong Wind (ord 50) | sfx5, sfx4, sfx1 | sfx rows of the 999 Rumbling union | match |
| 316 The Prelude (ord 0) | harp | harp (+ song slots) | match (was FF5) |

**THE FIX (7b67a2cc; `core/src/play/snes_auto_bank.cpp` targeted, FF5 path untouched).**
1. **The game comes from the DRIVER PROBE, not the title** (`probeFf6SpcAram` -> only a native
   `FinalFantasy6` variant may use `kFf6SlotMap`/`kFf6SampleContentIds`; the V3 FF5/SD2 probe keeps
   its existing join). An FF6 snapshot can no longer join the FF5 table.
2. **Strict title rule** in the new `codec/snes/ff6_snapshot_song.h`: exact table title, else the
   UNIQUE exact remainder after the ROM catalogue token (`^[0-9]+[a-z]?\s+`); an exact/remainder tie
   returns -1 (missing names beat another song's names). The multi-snapshot unions are an explicit
   alias table with provenance (the extraction's `primary`/`aliases` union sets, cited from
   `instruments/ff6.sample_library.json` `songKeyRule`): `314b`/`314c` -> 314a, `315b`/`3.15` -> 76,
   `Strong Wind` -> 999 Rumbling, `Train` -> 116.
3. **Content identity for every loaded slot.** New generated
   `codec/snes/ff6_sample_content_ids_generated.h` (generator `tools/make_ff6_sample_content_ids.py`,
   registered in `tools/check_generated_provenance.py`; it verifies each row's `sha1`/`lengthBytes`
   against the manifest before emitting): one (length, FNV-1a 64) key per library row over the row's
   whole BRR stream. The DIR walk fingerprints each slot's bytes and names the row it ACTUALLY loads,
   overriding the title-joined row when they disagree. This is what names `999 Train` (empty title),
   `216 uh`, and the union captures -- the extraction's own resolution, run at import time.
   Why FNV-1a 64 and not the manifest's sha1: the core has SHA-256 only and the bank already carries
   the FNV primitive; a row needs BOTH keys and a unique hit, so a foreign stream would need a
   64-bit collision (<= 71/2^64) to be misnamed.
4. **The `.spc` slot bank carries the auto bank's real row names** instead of rebuilding
   `"Sample <slot>"` (a generic `Sample NN` placeholder still falls back to the slot placeholder, so
   an unknown image behaves exactly as before). That is the half that makes the names reach the list.

**PIN.** `tests/ff6_name_join.cpp`, registered in `tests/CMakeLists.txt`, fixture-gated (exit 3 with
no `FF6SNES/`). Proven FAILING on the pre-fix tree: **13 failures** -- all 12 cited fixtures'
`Sample N` rows against their extraction ordinal (`313->71, 106->40, 999 Train->29, 315b/3.15->76,
314b/c->52, 999 Strong Wind->50, 999 Unused Fanfare->34, 316->0, 124->16, 303->44`), the corpus check
2238/2238 mismatched, and the (then absent) resolver cases. Now green, including the corpus property
"every loaded row's name IS that row's library name" and the resolver's exact/remainder/union/
ambiguous cases (`Fanfare` -> 40 not 34; `Dancing Mad (Full)` -> no join, named by content instead).
Commands: `pwsh -NoProfile -File tools/devbuild.ps1 -Target ff6_name_join -Test "ff6_name_join"` ->
1/1 passed; `... -Test "ff6|ff4_spc_import|spc_slot_bank_completeness"` -> 19/19 passed.

**RESIDUALS, named.** (a) `999 Dancing Mad (Full)` and `ff6-b01` name their rows correctly by content
but have no single ROM ordinal -- they are composites of 314a-e, and the extraction excludes them from
the per-song map; no title join is attempted. (b) `ff6FierceBattle_test` is a foreign V4 driver
snapshot: the probe gate keeps FF6 names off it (the library excludes its 8 non-FF6 samples).
(c) The content table is regenerable only with the manifest's `.brr` cache or the FF6 ROM plus
`scratch/ff6/rom_song_table.json`-era inputs, like the other fixture-backed generated headers.
(d) The in-app MCP spawn (`--mcp-port <p> --spc <fixture>`) did not become ready in this environment
--- the readiness line named a port the flag did not set and nothing listened; the name measurement
therefore used `--report` (the same `instrumentNameReport()` strings the track rows paint) plus the
pin's bank-level assertions. The MCP name gap itself is real: `akseq_bank`/`akseq_snapshot` carry no
name strings, so `--report` is the headless surface for this WP.

## WP-C — FF6 per-slot tuning: Spinach Rag's missing chorusing
**Size: medium.** Fixture: FF6SNES/206 Spinach Rag.spc (+ oracle solo of the chorusing voices).
**Hypothesis.** The FF6 bank tunes each row from `ff6SampleTuningWord(row)` — ONE word per unique
sample (the generated table averages across snapshots). But the hardware's `$1A00` tuning table is
PER SLOT and built at runtime: the same sample loaded into two slots with different tunings gives
the chorusing, and our per-sample word flattens the difference. The FF5 bank already solved this
class of bug by appending per-slot copies ("128 The Day Will Come holds sample $6E6D at slot 35
and slot 38 at different tunings" — see buildFf5BankForImport's per-slot copy block). FF6 never
got that fix. **Measurement:** dump Spinach Rag's directory + tuning page (the probe in
ff6_spc_slot_envelopes reads the $1A80/$1A00 pages — reuse it); find the doubled sample with two
tunings; A/B the beat rate vs the oracle. **Fix:** per-slot tuning copies in
`buildSnesSpcSlotBankForImport` (the snapshot carries the live per-slot page — ff6_tuning's own
records prove it: 166 snapshots, every (song, slot) has a word). **Acceptance:** Spinach Rag's
chorus beats match the oracle's beat period within a few percent; the generated per-sample table
stays for the ROM route (documented residual).

### WP-C progress log — 2026-11-12, measurement + fix (`$DB Tuning`, NOT per-slot tuning)

**THE HYPOTHESIS ABOVE IS REFUTED, MEASURED.** For `FF6SNES/206 Spinach Rag.spc` there is no doubled sample
across slots: all eight voices play **SRCN slot 32** (the snapshot's own DSP SRCN registers are 0x20 on every
voice), every track selects **program 32**, and ARAM `$1A00 + 2*32` carries **one** word (`$60B0`). A per-slot
tuning copy cannot detune anything in this song; the `.spc` route already reads the per-slot word. The real
cause is the SEQUENCE's `$DB Tuning` command, and the converter's scale for it was wrong by ~256x.

**ROOT CAUSE.** Tracks 4-7 (the doubled piano lines) issue `$DC 32` then `$DB 2` at tick 0 (ROM file offsets
0x0968D5/0x0968DA, 0x0968E1/0x0968E6, 0x0968ED/0x0968F2, 0x0968F9/0x0968FE). FF6's pitch routine at ARAM `$0554`
adds the operand to the PROGRAM TUNING WORD'S LOW BYTE before the multiply (`mov a !$f740+x` / `clrc` / `adc a
!$f760+x`), so

```
T(n) = 256 + signed8(tuningWordLow + n)        cents = 1200*log2( T(n) / T(0) )
```

i.e. one unit is 1/256 of the TUNING SCALE (13.5..27 cents), not 1/65536 of the pitch register (0.293 c as
docs/49 §14.5 recorded). The old law called `$DB 2` **+0.05 cents**, rounded it to zero FF7 units and dropped
the command -- both piano copies then played in dead unison, the user's "missing detuned chorusing".

**HARDWARE WITNESS = the snapshot's own live voice state** (a `.spc` IS the oracle for its own song):
`$F740` = `$B0/$60` on all eight voices; `$F760` low = **0 on voices 0-3, 2 on voices 4-7**; captured pitch
registers `0x0B04` vs `0x0B24` for two voices playing the SAME note (`$F761` = `$3B` both) =
**1200*log2(2852/2820) = +19.53 cents**. The new law reproduces that to 0.03 cents (178/176).

**MEASUREMENT TABLE** (oracle = spcplay via `scratch/spc_oracle.py`; ours = `snes_spc_route_audit.exe wav ff6
<abs spc> <track> <abs outdir> 10`, solo tracks; analysis `scratch/wp-c/analyze.py diff`).

| measurement | oracle (spcplay) | ours BEFORE the fix | ours AFTER the fix |
|---|---|---|---|
| detune between the doubled voices (sustained A4, 4.3-4.8 s, high-resolution f0) | 440.46 Hz vs 445.58 Hz = **+20.0 cents** | 440.506 vs 440.506 Hz = **+0.01 c** (median of 98 windows, 4-10 s) -- no detune at all | trk0 440.5 Hz vs trk4 18.75 c sharp = **+18.79 c** (median 98 windows); emitted value 2 FF7 units |
| detune implied by the snapshot's own pitch registers (hardware state) | 0x0B04 vs 0x0B24 = **+19.53 c** | not modelled (command dropped) | law = +19.56 c, emitted +18.75 c (0.8 c quantisation) |
| beat rate at that note (beat = abs(f1-f2)) | 5.12 Hz from the two f0s = **195 ms**; 19.53 c at 440.5 Hz predicts 4.99 Hz = 200 ms | **0 Hz -- no beat** | 18.75 c at 440.5 Hz = 4.79 Hz = **209 ms** (+4.5% vs the register-derived 200 ms) |
| band-envelope beat (pair-sum, 4.3-4.8 s, 443+-55 Hz, 2 Hz FFT resolution on 0.5 s) | dominant 4 Hz bin, 49.2% share | 4 Hz bin absent (23% at 4.6 Hz in the pre-fix run) | dominant 4 Hz bin, 49.0% share -- same modulation structure as the oracle |
| `$DB` sites converted, all 77 songs | 16 sites in 8 songs (this decoder; the earlier probe recorded 15, the walk has since reached one more in `314e`) | 3 converted, 13 DROPPED | **16 converted**, one `0xD8` each, per-track values equal to the law |
| Spinach Rag's four emitted `0xD8` | +19.56 c on the cartridge | none | 4 x `0xD8 2` = +18.75 c |
| `tests/ff6_tuning` / `ff6_opcode_widths` / other ff6 gates | -- | the new pin failed (19 failures) | **82 checks / 0 failures; all 17 ff6-pattern ctest tests green** |

**THE FIX (files).**
* `core/include/akseq/codec/snes/akao_snes_v4_convert.h` -- `ff6TuningCentsForWord(operand, tuningWord)` (the
  law above) and `Ff6ConvertOptions::ff6ProgramTuning` / `haveFf6ProgramTuning`. ALSO
  `kFf7TuningCentsPerUnit` corrected **6.25 -> 9.375**: `player.cpp` maps FF7's `0xD8` as `raw/128*12`
  semitones (a signed byte spans ONE octave), so a raw unit is 9.375 cents, not 1/16 semitone. The 1.5x error
  was MEASURED on the intermediate fix (3 units rendered 33.8 c where the oracle has 19.5); with 9.375 the
  law's +19.56 quantises to 2 units = +18.75 c.
* `core/src/codec/snes/akao_snes_v4_convert.cpp` `case 0xDB` -- computes cents from the tuning word of the
  program in force (`ctSourceProgram`), falling back to the track's first `$DC` when the `$DB` precedes it
  (measured on `999 Rumbling`, `999 Blazing Fire`, `210a`), quantises through 9.375 c/unit.
* `core/src/codec/snes/ff6_spc_encode.cpp` -- the `.spc` route fills the per-program table from the snapshot's
  own ARAM `$1A00` page (address taken from the driver's loader through `Ff6AramProbe::tuningTableAram`).
* `core/src/codec/snes/akao_snes_v4_rom.cpp` -- the ROM route fills it from `kFf6SlotMap[song][program]` joined
  to `ff6SampleTuningWord(row)`; programs the song does not load keep the driver's `$FFFF` unity sentinel.
* `tests/ff6_tuning.cpp` section 3 (the failing pin, written FIRST and watched fail: 19 failures pre-fix):
  corpus population 16 sites / 8 songs; Spinach Rag's four sites on tracks 4-7 with program 32; the snapshot's
  captured registers as the hardware witness; the law against that witness; BOTH routes emit 4 x `0xD8` with
  the law's value; every corpus site's per-track value. PASSES: 82 checks, 0 failures.
* `tests/ff6_opcode_widths.cpp` -- its `$DB` block encoded the superseded 1/65536 law (and asserted "12 of 15
  round to zero"); rewritten to the measured law. Its section 13 "note-dependence" study is RETIRED: the true
  interval is a function of the tuning WORD and has no note term, so that question is answered by
  construction.
* Commands: `pwsh -NoProfile -File tools/devbuild.ps1 -Target ff6_tuning,ff6_opcode_widths -Test "ff6"` ->
  17/17 ff6 tests pass (the only failure in the first run, `ff6_name_join`, was another agent's in-flight file
  and went green on the retry after 60 s -- external, not this change).

**RESIDUALS, named.**
1. **The ROM route's generated per-sample tuning table STAYS for FF6** (this WP's acceptance): measured
   equivalent to the runtime page over the corpus (166 snapshots, 818 (song, slot) occurrences, every one of
   the 71 rows one word), so per-slot copies are NOT needed for FF6. The `.spc` route reads the live page.
2. **FF7's `0xD8` is FLAT while FF6's `$DB` is register-proportional**: the emitted interval is quantised to
   one FF7 unit (9.375 c; 0.8 c low here) and cannot re-weight if that track changes program after the site.
   Both effects are below the target's resolution for this corpus.
3. **The SPC WRITE path's `$DB` inverse (`encodeTuning` in ff6_spc_encode.cpp) still uses the superseded
   unity law** -- it is the export direction, out of this WP's read path, and named here rather than changed
   without a measurement.
4. **CT/BSGAME keep the superseded unity model** (`haveFf6ProgramTuning == false`): their `$DB` page is not
   located in this build; changing their pitch behaviour without a measurement would be the silent
   approximation this tree's gates exist to refuse.

## WP-D — FF5 vibrato delay remeasure (the user hears 2x too fast)
**Size: medium, measurement-led.** Fixtures: find 2-3 FF5 songs with clearly delayed vibrato
(candidates: 126 Reminiscence, 220 fragments, strings-heavy songs — sweep the corpus with the f0
tool). **Measurement:** for each, oracle-render the vibrato track solo, run `spc_f0` over the
note, measure the onset delay from key-on to first pitch deviation; render ours with
`snes_spc_route_audit wav ff5` and measure the same; table the deltas. ALSO measure against the
driver: FF5's `$B4` (vibrato) delay operand semantics — the current law (docs/58 raw ticks) was
verified for FF4/FF7; FF5's V3 driver may count the delay in a different unit (frames? 2-tick
units?). **Fix location:** the FF5 converter's vibrato event (`akao_snes_v3_convert*` — where $B4
becomes the model's vibrato delay) or the Player's vibrato delay path if the unit is converted
wrong downstream. **Acceptance:** onset delay matches the oracle within ~10 ms on 3+ songs across
at least 2 delay values; a generated table or unit law written down in a docs section.
**Delegation note:** the user explicitly says ONLY the delay portions — do not retune rate/depth.

### WP-D RESULT (2026-11-11): the delay was already right; the defect is the DEPTH RAMP

**Method.** Solo-track renders both sides: oracle `spcplay.exe -wav -f -q -s 1` (channel 1 = track 0),
ours `snes_spc_route_audit wav ff5 <spc> 0 <dir> <secs>`. Measurement script
`scratch/ff5_stream/vib_onset.py` v3 — splits each sounding region at sustained >80-cent pitch steps
(so a legato melody becomes one segment per note, not one per phrase) and requires a 2.5–10 Hz period
before calling anything vibrato; a 60 ms gap split alone merged 7 notes into one "0.8 s delay".

**The delay is correct.** Onset from key-on to first sustained deviation, seconds:

| song | `$D7` delay operand | oracle | ours |
|---|---|---|---|
| 105 Lenna's Theme | 12 | 0.684–0.712 (5 notes) | 0.718 |
| 116 Harvest | 12 | 0.408–0.414 (3 notes) | 0.416 |
| 113 Sealed Away | 24 | ~0.30 (all segments) | ~0.30 |

docs/58's raw-tick law stands, and ff5spc.asm confirms the unit three times: `$07b7` stores the
operand RAW into `$0160+x`, `$0462` reloads it into `$0100+x` at key-on, and `$0355` decrements it
once per musical tick beside the note-duration counter (a `setp` at `$0354` makes the direct-page
`$00+x` accesses hit `$0100+x`). `$ba`/`$bb` gate only SFX channels. Operand order is
(delay, rate, depth) — `$D7 12 20 201` on Lenna's, so no swap either.

**What was actually wrong: the depth ADDS IN over three LFO cycles.** `$0d17` ("calculate
vibrato/tremolo amplitude") annotates itself:

```
; |       delay      envelope (3 cycles)                                    |
; |   |<--------->|<----->|<----->|<----->|<----->|<----->|<----->|         |
; |                  1/4     1/2     3/4     full    full                   |
```

and its code matches: bit 0 of the phase counter halves twice (×1/4), bit 1 once (×1/2), bit 2 gives
×3/4, each cleared as it is consumed; `$34 == 0` is full. Our player jumped to full depth the moment
the delay expired, so the full swing arrived in about a third of the cartridge's time — which the ear
reports as "the vibrato delay is 2× too fast" even though the *delay* was right.

Depth envelope, cents p-p in 200 ms windows, 113 Sealed Away from note-on:

| t (s) | 0.1 | 0.2 | 0.3 | 0.4 | 0.5 | 0.6 | 0.7 | 0.8 | 0.9 |
|---|---|---|---|---|---|---|---|---|---|
| oracle | 5 | 8 | 14 | 18 | 21 | 25 | 30 | 36 | 36 |
| ours BEFORE | 22 | 32 | 33 | 33 | 33 | 33 | 33 | 33 | 33 |
| ours AFTER | 8 | 9 | 14 | 16 | 24 | 25 | 31 | 33 | 33 |

**Implementation.** `PlayerOptions::ff5VibratoDepthRamp` (default false → every other driver and
every existing test byte-identical), set from `AkaoVersion::SnesV3` only (ff5/sd2) in
`ui/playback.cpp::applySourcePitchPolicy` and in the snapshot preview in `ui/shell.cpp`. The player
derives the ramp as `3.0 / vibratoRateHz` and applies the four quantised steps. Pin:
`tests/vibrato_note_delay.cpp` section [5] (renders the same sequence with and without the flag;
fails on a build that ignores it). The preview self-test now reports `ramp=` in its pitch-law line.

**Still open in this area (out of WP-D's scope per the delegation note):** the saturated swing
measures ~33 cents where the oracle reaches 36 — a residual in the depth LAW (`$0d17`'s
`(amp*2+1)` magnitude against our bit-7 range law), and the tremolo has the same three-cycle
envelope by construction from the same routine but was not measured.

## WP-E — Pitch-slide laws: FF5 $D5/$D6 (Musica octave bug), CT bends (Fall of Zeal)
**Size: large. Two-linked.**
**E1. FF5 $D5 as a pitch envelope (the recorded root cause).** The records already hold it: live
hardware shows Musica's noise voice PITCH sweeping 304→9757 while our converter imports `case
0xD5` as PANFADE; ff5spc.asm documents $D5 as "set pitch w/ envelope" (duration → $FAC1, target →
$0120). Implement $D5 as FF5's pitch envelope in the converter + player pitch path (the FF4 $D6
pattern is the model). **Measurement:** Musica track 4 measure 11's sweep — oracle f0 trajectory
(spc_f0) vs ours; the user reports ours lands an OCTAVE low and the FIRST sweep of the song is
unstable/octave-jumping while later sweeps are stable-but-wrong — that first-sweep instability
points at slide-armed-before-first-note state (the CT effect's `snesSfxFirstSlideAtKeyOn`
precedent in player.cpp) AND at the $D6 raw-semitone scaling defect already on record ("46 $D6
events emitted RAW as semitones while the hardware does −5.02 for a ramp reading +12").
**E2. CT Fall of Zeal bends.** Same measurement recipe on CTSNES/999 Fall of Zeal.spc (oracle f0
vs ours); the CT $C8/$C9 slide-target law is in ct_snes section X/M — check the 0xA4 conversion
rounding against the oracle.
**Fix locations:** FF5 converter + player slide state (`player.cpp` slide-armed-before-note
handling), CT writer/decoder slide paths. **Acceptance:** Musica M11 sweep at the oracle's octave
and stable on the first sweep; Zeal bends' f0 within ~20 cents of the oracle through the ramp;
regression pins written as tests (a failing pin FIRST per house rules).
**Delegation:** split E1/E2 if two agents; E1 is FF5-only files, E2 touches CT paths.

### WP-E1 progress log — 2026-11-11, first measurement session

**THE LAW IS MEASURED; THE FIX IS SCOPED BUT NOT SHIPPED.** The oracle measurement (spcplay,
channel-4 solo of 127 Musica Machina): track 4's first `$D6` (operand +52, base key 29) glides
44.2 -> 147 Hz = **20.6 st = 0.396x the operand**; the older ff45 record (operand +12 -> 5.02 st
= 0.418x) brackets it. The chip performs ~0.4x the operand's semitones -- our emit is RAW (+52 st
= 2.5 octaves past the hardware), which is the user's "pitch sweeping up but an octave lower".

**THE NAIVE FIX BREAKS SILENT BEYOND.** Scaling every operand by 0.4 changed 218 The Silent
Beyond's rendering: its tracks 4/5 carry one-tick `$D6` slides with operands > 12 whose RAW bent
keys the 218 slur checks pin ("every slurred note is a BEND -- within an octave", leaps 94 after
the scale). Those checks were measured from the RAW rendering (never oracle-verified), and the
scaling un-clamps their bent keys, which changes the spans' note keys. **THE REMAINING SCOPE
(recorded so the next session can execute it):**
1. Oracle-render 218 The Silent Beyond (full mix + the slide tracks soloed), f0 the bent notes
   inside the spans, and measure the chip's true intervals for THEIR operands -- this either
   confirms the 0.4x law at small/large operands or replaces it with the real table.
2. Re-pin the 218 slur checks against the MEASURED rendering (dated re-pin, the ff5_bank digest
   precedent), not against the raw rendering.
3. Then land the scaling (the ff5_convert pin is in the tree as a named SKIP -- grep "$D6 slide-law
   pin is known-open" in tests/ff5_convert.cpp -- and flips to the assertion once the law is
   confirmed).
The probe: `snes_spc_route_audit wav ff5 <spc> 0x40+<track> <dir>` dumps a track's notes/slides
(now with the event cap raised to 2000); `spc_oracle_mcp spc_render` + `spc_f0` for the oracle
trajectories.

### WP-E1 progress log — 2026-11-12, second session: THE 0.4x LAW IS FALSIFIED

**THE PREVIOUS SESSION'S 0.4x "LAW" IS A MID-RAMP SAMPLE, AND THE SCALING MUST NOT LAND.** The
first session compared a glide START (44.2 Hz, the key-29 note's attack) with a pitch 147 Hz picked
somewhere in the FIRST THIRD of the same glide. The glide is not instantaneous: 127's first `$D6`
block is operand +52 with **length operand 192 = 193 driver ticks** (~2.7 s at this song's ~72
ticks/s), while the note that carries it sounds only 48-96 ticks before the next note retargets the
voice. The ramp is therefore NEVER sampled at its endpoint by that method. Measured directly:

* **Method.** Oracle `spc_render` channel-4 solo of `FF5SNES/127 Musica Machina.spc` vs our
  `snes_spc_route_audit.exe wav ff5 <spc> 3` track-3 solo (the app's own path:
  `snesAdditivePitchSlide=true`). f0 by autocorrelation over 25-1200 Hz
  (`scratch/wp-e1/f0_analysis.py`, `compare_f0.py`, `side_by_side.py`), same-instant comparison.
* **Result, same-instant cents (ours - oracle), first glide group (tick 408, key 24, `$D6 +52`,
  length 193 ticks):** +26.2 (6.10-6.50 s), +27.3 (6.50-7.00 s), +30.3 (7.00-7.50 s), +36.7
  (7.50-7.90 s); next group (key 29, same glide): +55.5 to +74.6; third: +64.3 to +95.0. Both
  trajectories rise together in time (oracle 123.5 -> 476 Hz over 6.25-7.90 s; ours 113.1 -> 486 Hz
  over 6.20-7.90 s). If our emitted +52 were 2.5x the chip's interval, the same-instant pitches
  would differ by thousands of cents, not tens.
* **The operand IS literal semitones**, ramped constant-step in the 14-bit pitch register. This
  agrees with docs/58 section B3's own measurement: a length-0 (one-tick) `$D6 +12` lands at exactly
  +12.00 (register 2417 -> 4834). The old "ff45 record" (operand +12 -> 5.02 st) is the same
  mid-ramp artifact on a longer glide.
* **218 census (the recorded remaining-scope item 1).** 218's "tracks 4/5" are our track indices
  3/4 (0-based) and carry 52 `$D6` each: **operands are +-1/+-2, length operand 0** -- NOT ">12" as
  the first log says. Nothing in 218 requires a 0.4x scale, so the slur checks were never at risk
  from one; the converted output (36 slur spans, 148 retuned notes, `leaps 0`) stays green and needs
  no re-pin for a scale that does not exist.
* **Action taken (item 3 of the previous log, inverted):** the `$D6` raw-operand pin in
  `tests/ff5_convert.cpp` is RELABELLED as a confirmed literal-interval law (it still asserts 52,
  which is now the correct expectation, not a "known-open defect"); no converter scaling is landed.

**CORRECTIONS TO THIS DOCUMENT'S WP-E1 TEXT.** (a) `$D5` is NOT a pitch envelope in this driver:
`tools/ff5/driver/ff5_driver.asm` handler `$073C` writes the pan accumulators `$FA41`/`$FA81` -- it
is PanFade, exactly as the converter imports it. The "duration -> `$FAC1`, target -> `$0120`"
description in the E1 paragraph matches the **`$D6`** handler at `$0778`. (b) The user's Musica
symptom therefore still needs its own attribution; it is not the operand scale.

**WHAT IS STILL OPEN, WITH THE NEXT STEP.** A full-song same-instant f0 comparison shows a later
region (rows 19.5-26 s) where ours is ~+278 cents (median) above the oracle with wide scatter; this
is NOT yet attributable because the same-instant alignment assumes both renders share a timeline,
and the two RMS envelopes track to ~40 s then diverge around 41.6 s (likely the loop point, WP-H
territory). Next measurement: align by note ONSET (not wall clock) and compare ramp shape per note;
then census the corpus's `$D6` sites whose target note is high enough for `sub_0527`'s octave `ASL`
on the 16-bit register to WRAP (`$0527`..`$0587` in the driver; target = table[note%12] shifted by
(note/12-4), 16-bit, then masked to the DSP's 14-bit register) -- that wrap, not the operand scale,
is where a "stable but wrong" sweep would come from.

## WP-F — Streamed-noise coloration and sweeps (Slam Shuffle whine, Devil's Lab, Musica "filter")
**Size: medium, continuation of docs/172 + the capture round.** The user hears the zone takes as
"filtery with a resonance" / "Q on a filter" / Devil's Lab "sweeps sound off". Two halves:
1. **Sweeps:** the live driver sweeps the noise buffer's pitch ($D5 — WP-E1). Until $D5 lands,
our noise rows play static where hardware sweeps; after WP-E1 lands, verify the zone rows sweep
naturally (they are ordinary rows).
2. **Coloration:** the zone takes are the captured cycles; the live stream drifts 9%/cycle
(measured). The current takes carry 16/4/1 cycles. Options to measure: (a) more cycles in the base
take (ARAM: 1 KB per extra cycle — 32 cycles = +16 KB, still small); (b) blend the echo-region
content the earlier capture masked (the docs/172 open hole: an unmasked whole-ARAM diff over 60 s
was recorded as never-run — run it now on the one-note fixture: `scratch/mcp` has the Mesen MCP
logs; the masked diff excluded $D200–$FA00); (c) accept the residual. Measure each option's
envelope + drift-match against a LONG oracle capture (60 s) before asking the user to listen.
**Acceptance:** Slam Shuffle noise A/B vs oracle — spectral-envelope delta under ~1 octave of
tilt and no audible repetition period; Devil's Lab sweeps follow WP-E1's law.

### WP-F progress log — 2026-11-12: the `$D5` premise is falsified, the A/B is measured, and option (a) is landed

**0. THE PLAN'S PREMISE IS DEAD, SO THE SYMPTOM GOT ITS OWN MEASUREMENT.** The "sweeps" half above
assumed a `$D5` pitch envelope. WP-E1's second log (this file) falsifies that: in the FF5 driver
`$D5` is PanFade, and the `$D6` slide operand is literal semitones. FF6's own noise commands are
`$CF NoiseFreq` / `$D0 NoiseOn` / `$D1 NoiseOff` (docs/49 §4) and the V4 converter already maps
them to `0xAC` / `0xC4` / `0xC5`; no `$D5`-class envelope exists to import. The two fixtures were
therefore measured oracle-first with no pitch-envelope assumption.

**1. WHICH TRACKS CARRY THE SOUND, AND HOW THEY MAP TO THE ORACLE.** Renders: ours =
`snes_spc_route_audit.exe wav ff6 <spc> <track|0x40+track> <outdir> 20` (44.1 kHz mono solos; the
0x40+track mode is the converted-event/row forensics); oracle = `scratch/spc_oracle.py render`
(spcplay/SNESAPU, 32 kHz stereo, `--solo 1..8`, one pass; 136.4 s for 205) and `--mute` not needed.
Tracks were mapped to oracle CHANNELS (DSP voices) by RMS-envelope cross-correlation over a ±2 s lag
search, 20 ms envelopes, `scratch/wp-f/map_channels.py`. The mapping is unambiguous and aligned
(lags -0.10..+0.16 s):

| our track | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 |
|---|---|---|---|---|---|---|---|---|
| best oracle channel | 1 | 2 | 3 | 4 | 5 | 6 and 7 | 7 and 6 | 8 |
| envelope correlation | .78 | .86 | .93 | .85 | .96 | .97 / .96 | .96 / .95 | .82 |

Tracks 5/6 share oracle voices 6/7: FF6's driver allocates voices dynamically, so one sequence
track's hits land on more than one DSP voice over the song. Track 7 (622 events, converted program 4)
is the one row the streamed-noise instrument installs on, and it maps to channel 8.

**2. SLAM SHUFFLE'S STREAMED-NOISE A/B — INSIDE THE ACCEPTANCE.** Frame-based spectral statistics
(2048-sample Hann frames, hop 1024; frames kept when RMS >= 10 % of the file's 95th-percentile frame;
`scratch/wp-f/frames.py`), 20 s of ours against the oracle's channel-8 solo:

| measurement | oracle ch8 | ours, before option (a) | ours, after option (a) |
|---|---|---|---|
| active / total frames | 1939 / 4239 | 185 / 860 | 185 / 860 |
| RMS of active frames | 0.01466 | 0.01082 | 0.01083 |
| spectral centroid | 2589 Hz | 2186 Hz | 2229 Hz |
| spectral flatness | 0.1404 | 0.0885 | 0.0923 |
| spectral tilt | -13.04 dB/oct | -9.64 | -9.61 |
| median narrow-peak ratio | x9.0 | x8.4 | x8.3 |
| bands 20-100/100-300/300-900/900-2.7k/2.7-8.1k/8.1k+ dB | 9.8 / 14.1 / 18.1 / 20.0 / 16.5 / 6.9 | 10.0 / 13.3 / 16.4 / 16.9 / 11.3 / 3.4 | 10.0 / 13.3 / 16.4 / 16.9 / 11.3 / 3.5 |

Centroid delta **0.21 octave** (bar ~1 octave); worst band delta 5.2 dB (top octave, where the
oracle is brighter); no narrow peaks beyond the oracle's own class. Repetition: both sides' band
envelopes autocorrelate at **1.040-1.060 s** (the song's bar, r 0.85-0.92) and at 2.08-2.12 s; ours
has NO separate peak at the take loop (1.0038 s: waveform r = +0.009, band envelope adds nothing).
The PSX resampler interpolates fractionally, so a raw waveform-autocorrelation test AT the loop
length cannot show an exact repeat; the loop length is therefore pinned as a designed constant by
the test (section 5) rather than inferred from audio.

**3. THE NAMED RESIDUAL — THE WHINE IS NOT THE NOISE ROW.** Tracks 5 and 6 (both select converted
program 7) correlate .95-.97 with oracle voices 6/7 but are a completely different TIMBRE: ours are
**sustained loop tones at 1050.0 Hz (= 44100/42, an exact 42-sample period) and 3708.7 Hz** with a
harmonic series (.5x/2x/3x/4x), while the oracle's same voices are broadband noise:

| measurement | oracle ch6 / ch7 | ours track 5 / track 6 |
|---|---|---|
| spectral centroid | 6991 / 7135 Hz | 9879 / 9664 Hz |
| spectral flatness | 0.526 / 0.548 | **0.000 / 0.082** |
| spectral tilt | -0.73 / -0.53 dB/oct | +0.57 / +0.61 |
| dominant period (waveform) | none (LFSR noise) | **42 samples = 1050.0 Hz** / 3708.7 Hz |
| envelope correlation to oracle | -- | .97 (same rhythm) |

Root cause is NOT the zone takes: these tracks select program 7 (the 81-byte slot-7 "epianotone"
sample), not the noise instrument. They are rendered as pitched loops at their (octave-10/15) keys;
the hardware's same voices are noise. This is an FF6 percussion/noise-generator-path question
(does the hardware select the S-DSP noise generator for these voices), NOT a captured-take question,
and options (a)/(b) cannot touch it. **Recorded as WP-F's accepted residual and a new open item**;
next measurement: a Mesen DSP-register capture of `NON ($3D)`/`PMON ($2D)` for song 205 while these
voices sound (or the driver's `$D0`/`$CF` census for this song) — not run in this increment.

**4. THE DRIFT, RE-MEASURED.** From the generator's pinned oracle capture
(`wave/noise_capture_ch3.wav`, 32 kHz, the user's one-note `ff5noise` fixture through spcplay): the
steady region's consecutive cycles (2006.869 samples = 62.715 ms each) correlate **median r = 0.907**
over 12 pairs, i.e. **9.3 % drift per cycle** — confirms docs/172's ~9 %.

**5. OPTION CHOSEN: (a), WITH THE FAILING PIN FIRST.** Option (b) was not run: the unmasked
whole-ARAM diff needs a fresh 60 s Mesen capture (the docs/172 capture already records the payload
STATIC over 12 fixtures / 42 played rows, and AGENTS §7 makes emulator work the expensive, approval-
bearing option), and the measured delta above is not in the take loop. So (**a**): every zone take's
consecutive-cycle count is doubled, which (i) removes the LOW zone's literally ONE frozen cycle — a
100 %-periodic texture, exactly the "bandpass coloration" the user reported — and (ii) halves the
base/mid loop repetition:

| zone take | before | after | loop period before -> after |
|---|---|---|---|
| low, key 33 | 1 cycle | 2 cycles | 0.6324 s -> 1.2641 s |
| mid, key 54 | 4 cycles | 8 cycles | 0.7517 s -> 1.5035 s |
| base, key 73 | 16 cycles | 32 cycles | 1.0038 s -> 2.0070 s |
| appended run | 60,176 B | 120,320 B | +60,144 B of SPU-ADPCM |

Bank size consequence: FF6 205's slot bank 60,688 -> 120,832 sample bytes; 214's 101,600 ->
161,776 (against the PS1's 512 KiB profile, still 32 %). **Failing pin first**: new section [7] of
`tests/streamed_samples.cpp` asserts the doubled design in SECONDS (base >= 2.0 s, mid >= 1.4 s,
low >= 1.2 s, low >= 2 captured cycles). Written before the change: **177 checks, 4 failures**
(the four new ones, reported values 1.004 / 0.752 / 0.632 s, low 1.00 cycles). After regenerating
the table with `tools/make_streamed_sample_table.py` (`ZONE_BASE_CYCLES = (2, 8, 32)`):
`streamed_samples` green, and the affected suites all green —
`devbuild.ps1 -Target streamed_samples,noise_key_zones,snes_auto_bank,ff5_bank,ct_snes,snes_spc_route_audit,snes_library_scope,ff6_tuning,ff6_spc_slot_envelopes,spc_slot_bank_completeness -Test "<those names>"`:
9/9 tests passed (streamed_samples 5.16 s; ff5_bank, noise_key_zones, snes_auto_bank, ff6_tuning,
ff6_spc_slot_envelopes, spc_slot_bank_completeness, snes_library_scope, ct_snes all Passed).
The generated header diff is ONLY the three zone PCM arrays and their loop ends/length comments
(21,810 changed lines are those arrays); no capture row, reference PCM or long-loop constant moved.

**6. DEVIL'S LAB (214): THE FIXTURE DOES NOT USE THE NOISE INSTRUMENT.** Measured converted program
map per track: tracks select programs 0, 1, 2, 7 (track 7) and 32, 33, 34, 35 (tracks 0-6) — **no
track selects program 4**, the row the streamed-noise installs on; 205 is the only one of the two
fixtures that plays the zone instrument. One converted pitch slide is visible in the first 30 control
events (track 7, tick 1230, `0xA4` operand 6162; the audit's forensic print caps at 30 control
events, so this is not a census). The acceptance sentence "Devil's Lab sweeps follow WP-E1's law"
**could not be adjudicated on these tracks**: the affected tracks are texture/percussion, and
same-instant f0 comparison scattered by thousands of cents on both sides (spc_f0_compare: rows at
-2491, +1689, +5912 c) because there is no single pitch to track. Next measurement (open): a
`sustain` one-note probe per program with a `$C8`-driven slide, comparing the swept interval against
the oracle's own channel solo — the FF6 `$C8` operand law itself is not yet measured and is a
candidate for its own WP.

**7. FILES.** `tools/make_streamed_sample_table.py` (ZONE_BASE_CYCLES + comments),
`core/include/akseq/codec/snes/streamed_samples_generated.h` (regenerated: the three zone arrays,
their loop ends and the provenance comments), `tests/streamed_samples.cpp` (section [7], the failing
pin now green), this log. Measurement scripts under `scratch/wp-f/` (spectral.py, frames.py,
repeat.py, eval_lags.py, map_channels.py, drift.py; renders under `scratch/wp-f/{ours,oracle,after}`).

**8. RESIDUAL RISK.** (1) The doubled takes cost +60 KB of SPU-ADPCM per bank that carries the zone
instrument; both measured banks stay under a third of the PS1 profile, but a bank already near the
ceiling would now overflow — no such bank was measured here. (2) The loop-seam discontinuity is
LARGER after doubling: 32 cycles of a 9 %/cycle drift means the take start and end are further
apart, so the audible artifact moves from "short repetition" to "a 2 s-periodic seam click"; the
test pins the design, not the seam, and no click metric was run on the shipped render. (3) The
Slam Shuffle whine residual above is unfixed and is NOT the zone take. (4) 214's sweep acceptance is
unverified (section 6).

## WP-G — FF5 echo loudness (The Prelude)
**Size: small-medium.** Fixture: FF6SNES/316 The Prelude.spc (FF5's Prelude) — solo the echo-wet
voices. The recorded echo law (e8f1c9d): "AKAO SNES drivers write EVOL = EchoVolume operand >> 1 —
FF4 $D4, FF5 $F5, FF6 $F2; converters halved; export writers inverted". The Prelude's notational
echoes being LOUD suggests FF5's $F5 operand law differs (the "notational echoes" may also be
literally repeated notes at lower velocity — check the score first, then the echo return level).
**Measurement:** oracle vs ours, per-echo-note level table (dB deltas). **Acceptance:** echo level
within ~1-2 dB of oracle; the $F5 law written down.

### WP-G progress log — 2026-11-11, FF6 316 The Prelude (fixture FF6SNES/316 The Prelude.spc)

**STATUS: FIXED AND MEASURED.** 0.89 dB residual against the oracle, inside the 1-2 dB bar. The
divergence was NOT the converter's `$F2` law: it is the S-DSP **main volume** on the echo send/return
path, which the model never carried.

**Step 1 — the score first: the "echoes" are the DSP echo unit, not repeated notes.** Track forensics
(`snes_spc_route_audit.exe wav ff6 <spc> 0x40+n <dir>` for all 8 tracks) show an eight-track canon:
tracks 7..0 play the same figure staggered by 12 ticks and transposed +2 semitones per track (track 7
keys 48/72/96/72 at ticks 0/96/192/288, track 6 keys 50/74/98/74 at ticks 12/108/204/300, ...). Every
track carries the same `$C4`-derived expression (0x1C = 60 expressed as the model's `0xA8 60` at tick
0) and **no velocity/volume event anywhere in the stream changes a note's level**, so there is no
"repeated notes at lower velocity" mechanism to fix. The song's echo is the chip's: the snapshot's
S-DSP block runs **EDL 5 (80 ms), EFB 70 ($0D=$46), EVOL 25/25 ($2C/$3C=$19), FIR identity
(7F 00 ..), EON $FF ($4D), FLG $00 (echo writes enabled), MVOL 63/63 ($0C/$1C=$3F), ESA $CD**, and
the stream issues `$F2 EchoVolume`, `$F4 MasterVolume`, `$F7/$F8` echo fades.

**Step 2 — the recorded `$F2` law is CONFIRMED, and the converter is right.** Probe:
`snes_spc_route_audit.exe echo "FF6SNES/316 The Prelude.spc"` → `v4  snapshot EVOL 25 | cue EVOL:
25(x2)` — i.e. the live S-DSP EVOL (25), the driver's own $F2 shadow (ARAM `$4D` = $19 = 25), and the
implied EVOL of the converter's two `0xEA` cues (prologue depth 2016 and the `$F2` site's 2015, both
2015/2016 x 127/10240 = 25) agree. `$F2` operand = 50, `50 >> 1 = 25` = the recorded law (e8f1c9d).
Nothing was changed in the converter's `$F2` handling.

**Step 3 — the oracle echo return level, measured with a real dry reference.** A measurement-only copy
of the fixture under `scratch/wp-g/` (driver FIR shadow, ARAM `$66..$6D`, zeroed) renders the song with
the echo return exactly zero; an independent copy with the EVOL shadow (ARAM `$4C/$4D`) zeroed renders
**bit-identically** (peak 0.21356, rms 0.03557), so `full - dry` IS the echo return. Whole-song mono
RMS: oracle full 0.036930, dry 0.033779, **echo 0.015621 → echo/dry = -6.70 dB**.

**Step 4 — root cause: MVOL scales the dry only.** Running the S-DSP echo arithmetic (the same integer
steps as `core/src/chip/snes_echo.cpp`: FIR >>6 with the 16-bit wrap on taps 0-6, EVOL/EFB >>7,
EFB 70, EDL 5, identity FIR) on the oracle's dry reproduces the oracle's measured echo with
**waveform correlation 1.0000** but a gain of **2.0293 = 128/63 (+6.15 dB)**. That is exactly
`1/(MVOL/128)`: the hardware output is `out = MVOL * voiceSum + echoReturn` — the main volume scales
the dry voice mix, while the echo SEND is tapped from the voice sum **before** it and the echo return
is added unscaled. Our model carried no MVOL at all (the chip's main volume is the user's
`masterGain`), so the rendered echo sat 20*log10(128/63) = 6.16 dB too quiet against the dry.

**Step 5 — measured oracle vs ours, before → after.**

| measure (FF6SNES/316 The Prelude) | echo rms | dry rms | echo/dry | delta vs oracle |
|---|---|---|---|---|
| oracle (spcplay, whole song) | 0.015621 | 0.033779 | **-6.70 dB** | — |
| ours BEFORE (audit tool, real slot bank, 10 s) | 0.00858 | 0.03374 | **-11.89 dB** | **5.19 dB low** |
| ours AFTER (same render, dry x MVOL 63/127) | 0.00858 | 0.016739 | **-5.81 dB** | **+0.89 dB** |
| test pin `snes_echo` [15] (decoded model, preview bank) | — | — | **-6.40 dB** | +0.30 dB |

The echo return itself does not change (it is the unscaled wet path); the DRY is what the law scales.

**Step 6 — the fix (files and what each carries).**
* `core/include/akseq/codec/akao/akao_seq.h` — `SnesEchoState::mainVolume` (MVOL, 0..127, default 127):
  not an echo register, but the S-DSP output-stage gain the echo's balance depends on.
* `core/src/chip/snes_echo.cpp` — `snesEchoStateFromDsp` reads `$0C/$1C` (signed, louder side, clamped
  0..127); `SnesEcho::configure` captures it and `mainVolume()` exposes it.
* `core/src/play/player.cpp` — in the S-DSP echo mix, the dry is scaled by `mainVolume()/127` and the
  wet is left alone: the chip's main volume stays the USER's trim (previously the only main volume in
  play), and the song's MVOL is applied where the hardware applies it. Solo = wet only; bypass removes
  the wet but keeps the main-volume-scaled dry, as on hardware.
* `core/src/project/project_file.cpp` — `mainVolume` is bit-packed into the existing echo `present` i32
  (`(mainVolume+1)<<8 | present`, absent echo still writes 0), so old project files load and read back
  as MVOL 127 (the old rendering) and the format version does not move.
* Tests: `tests/snes_echo.cpp` gains [15] (the failing pin: before the fix it measured -12.49 dB on the
  decoded fixture and FAILED; it now asserts the oracle's -6.70 dB within 2 dB and that the model
  carries the file's MVOL 63) and [10] now checks MVOL against the DSP block for FF4/FF5/FF6 fixtures
  (FF4 Prelude 64, FF5 127, FF6 Prelude 63). `tests/CMakeLists.txt` gives `snes_echo` the FF6 fixture
  directory.

**Verification (commands/results).**

    pwsh -NoProfile -File tools\devbuild.ps1 -Target ff6_effect_order,project_roundtrip,reverb_to_echo -Test "ff6_effect_order|project_roundtrip|reverb_to_echo|snes_echo"
    → 4/4 passed: project_roundtrip, ff6_effect_order, snes_echo, reverb_to_echo

The wider S-DSP render/parity/gate set (`ff4_oracle_compare`, `ct_snes`, `snes_noise_clock`,
`gate_snes_spc_route_audit`, `suzuki_render_probe`, `rd_snes`, `target_bake_ff5`) could not be rebuilt
in this session: `core/src/codec/snes/ct_snapshot_capture.cpp` is an untracked in-flight file of
another agent's and fails to compile (C2440 at its line 285), which now blocks every `akseq_core`
relink. **Residual risk, named:** the MVOL scaling changes the absolute dry level of every S-DSP song
(-6.16 dB for this FF6 snapshot, FF4 Prelude's MVOL 64 gives -4.5 dB, FF5 is unity 127 and unchanged),
so any check that pins an absolute S-DSP render level or an FF4-oracle level comparison must be
re-read; none could be re-run after the broken file appeared.

**Other residuals.**
* The report says the echoes are too LOUD; on this fixture our pre-fix echo measured 5.19 dB too
  QUIET against the cartridge, and the fix makes the echo's prominence *higher* (by restoring the
  hardware's dry attenuation). If the user's ear complaint persists, it is not the echo level of this
  file. The report-map row above says "FF5 316 The Prelude" while FF5's own Prelude fixture is
  `FF5SNES/222 The Prelude.spc` (not this WP's fixture; FF5's snapshots run MVOL $7F = unity, so this
  law does not change FF5's balance).
* The whole-song absolute level still differs from the oracle because the performance itself does not
  align sample-for-sample (our 0-10 s mix measured +4.4 dB against the oracle's first 10 s before the
  fix; the per-track balance/handful of note-level differences belong to WP-A/WP-C, not WP-G).
* Project files written before this change reload with MVOL 127 (the pre-fix behaviour) by design; a
  re-save persists the register.

## WP-H — Loop-marker system audit + the Markers tab (FF6 Ending, CT 102)
**Size: large. A FEATURE, the user specified the design.**
**Requirement (user's words, restated):** the sequencer must parse and SHOW ALL loop points, but
ignore them for playback by default — play straight through the entire song — with the loop
control exposed as a Markers-tab setting that simulates the game's own loop management. An audit
of the whole looping system against the drivers' actual loop opcodes, with anything missing added
to the Markers tab.
**Fixtures.** The user's corrected SPC ("3.15 - Ending theme #2 fixed for TSSF" — locate it; if
absent, ask the user for the path), CTSNES/`102 Chrono Trigger.spc` and `102 Chrono Trigger
(Looped).spc`, FF6's staff roll if present.
**Current state.** The sequence model carries `markers` (rendered in the effect rack's page 3),
loop regions are parsed (`edit::loopRegions`, docs referenced in it_write.cpp), and the player
unrolls 0xC8/0xC9 counted loops. What's missing per the report: the FF6/CT song-level jump opcodes
(0xEE Jump / 0xEF conditional / 0xF0 loop-branch / 0xF1 break) are likely being followed as
playback jumps; the markers list doesn't show them all; there's no playback-policy control.
**Plan:** (1) audit every loop-affecting opcode in the FF4/FF5/FF6/CT decoders and list which are
parse-and-ignore vs playback-followed today; (2) markers: emit ALL loop/branch points into
`seq_->markers` with their opcodes and targets; (3) playback: a PlayerOption ("follow song loops"
default OFF for imported songs' loop-jump opcodes, ON for the normal end-loop) with the Markers
tab control writing to it; (4) the song end becomes the last played tick, past the loop point.
**Acceptance:** 102 Chrono Trigger plays through the loop into the bridge and ending; the Ending
theme plays through all its (broken-in-the-SPC) loop points; the Markers tab lists every loop
marker with its opcode; tests pin the marker enumeration on fixtures.
**Delegation:** needs both core and UI work; the largest UI surface in this sweep.

### WP-H progress log — 2026-11-12 (increment 1: the audit, the markers, the PlayerOption; the CT ending decode and the Markers-tab control are still open)

**STATUS: PARTIAL, AND THE PART THAT LANDED IS VERIFIED.** The loop-opcode audit is done, the FF6/CT
decoder now emits every loop/branch point into `Sequence::markers`, and `PlayerOptions::followSongLoops`
(the Markers-tab policy: "play the imported song straight through") exists and is pinned. NOT landed: the
CT 102 continuation decode (the "bridge and ending"), the Markers-tab UI control, the shell wiring that
makes OFF the default for an import, and FF4/FF5 marker emission. The residual list is at the end of this
log, named rather than hidden.

#### 1. THE AUDIT — every loop/branch-affecting opcode and what it does today

The plan's named suspects (`0xEE Jump` / `0xEF conditional` / `0xF0 loop-branch` / `0xF1 break`) turned
out to be **the AKAO MODEL's opcodes, not the SNES drivers'**: no FF4/FF5/FF6/CT converted sequence
contains one (`grep pushRaw(0xEE|0xEF|0xF0|0xF1` in `akao_snes_v1.cpp`, `akao_snes_v3_convert.cpp`,
`akao_snes_v4_convert.cpp` = no hits). Those three converters resolve the driver's branches AT DECODE TIME
and emit only `0xC8 LoopStart` / `0xC9 LoopUntil` / `0xCA LoopAgain`. So no song-level loop jump is
"followed as a playback jump"; what playback followed was the **end-loop range** (`track.loops` /
`loopPoint` / `loopEnd` → the wrap at `loopEndTick`), which is exactly what the user wants off by default.

Source-driver layer (what the walk does with the byte):

| family / file | opcode | meaning | decoder today |
|---|---|---|---|
| FF4 V1 `akao_snes_v1.cpp` | `$E0 count` | LoopStart | counted loop **unrolled by the walk** (no model event); operand 0 = for ever |
| FF4 V1 | `$F0` | LoopEnd | counted: **unrolled**; infinite: walk **STOPS**, records `loopForever`+`loopTick`, converter emits `0xC8`+`0xC9(1)` |
| FF4 V1 | `$F4 u16` | Goto | **followed**; a revisit to a decoded address = the track's for-ever loop → `0xC8`+`0xC9(1)` |
| FF4 V1 | `$F5 count,u16` | LoopBreak | **conditional, followed** when the per-level counter matches; not emitted (control flow already resolved) |
| FF4 V1 | `$F6` | CPU-controlled jump | **NOT followed** (falls through; recorded as "undetermined") |
| FF4 V1 | `$F1`, `$F7`..`$FF` | End | ends the track |
| FF5 V3 `akao_snes_v3.cpp` | `$F0 count` | LoopStart | counted **unrolled**; 0 = for ever |
| FF5 V3 | `$F1` | LoopEnd | infinite: walk **STOPS**, `loopsForever`+`loopAddress`+`loopTick`; counted: **unrolled** |
| FF5 V3 | `$F9 count,u16` | LoopBreak | **conditional, followed** when the per-level counter equals the operand; not emitted |
| FF5 V3 | `$FA u16` | Goto (base in `dp $06/07`) | **followed**; a backward jump = the song loop |
| FF5 V3 | `$F2`,`$FC`,`$FD`,`$FE`,`$FF` | End | ends the track (SD2: `$FC/$FD` fall through) |
| FF5 V3 | `$FB` | — | **not a named V3 command** in this build; recorded as an unknown command if it appears |
| FF6/CT V4 `akao_snes_v4.cpp` | `$E2 count` | LoopStart | counted **unrolled by the walk** (`operand+1` passes); operand 0 = infinite → `$E3` stops with `GotoLoop` |
| FF6/CT V4 | `$E3` | LoopEnd | decrements/returns; the event is recorded (once per pass) |
| FF6/CT V4 | `$F5 count,u16` | LoopBreak | **taken on pass == count** of the innermost loop (VGMTrans rule; the measured 105 Battle Theme fix) and followed; not emitted |
| FF6/CT V4 | `$F6 u16` | Goto | **followed**; a destination already visited = the song loop (`GotoLoop`); converter emits `0xC8`/`0xCA` + `track.loops`/`loopPoint`/`loopEnd` |
| FF6/CT V4 | `$F9` | FF6 IncCpuSharedCounter (0 op); CT/BSGAME CpuControlledSetValue (1) | **report-only**: counted, no branch modelled |
| FF6/CT V4 | `$FA` | FF6 ZeroCpuSharedCounter (0 op); CT/BSGAME **CpuControlledJumpV2** (selector + u16) | **NOT followed** (parse-and-ignore; recorded/counted only). *This is where CT 102's exit into the bridge/ending is.* |
| FF6/CT V4 | `$FC` | FF6 CpuControlledJump (u16); CT/BSGAME PercussionOff (0) | FF6: the walk **STOPS** at the site by default (`Ff6DecodeOptions::cpuJumpBranch` 0..3, the Dancing Mad gate); CT/BSGAME: percussion mode switch |
| FF6/CT V4 | `$EB`..`$EF`, `$FD`..`$FF` | End | ends the track |

Model / playback layer:

| opcode (AKAO model) | decoder (`akao_seq.cpp`) | playback (`timeline_expand.cpp` + `player.cpp`) |
|---|---|---|
| `0xC8 LoopStart` | opens a counted loop (no jump in the model; records `loopPoint`) | the expansion **unrolls** the body `count` times |
| `0xC9 LoopUntil` count | closes; sets `track.loops`/`loopPoint`/`loopEnd`; the walk falls through | expansion **unrolls** `count` passes (0 = 256) |
| `0xCA LoopAgain` | jumps back to the opener → walk revisits and the track's decode ends | expansion **repeats the body to `musicLastTick`**; FF6/CT converters emit this close for every looping track |
| `0xEE Jump` (2 op) | **TAKEN at decode** (walk follows; a backward target ends the track) | no playback jump — already resolved; no marker |
| `0xEF CpuConditionalJump` (3 op) | recorded, **NOT taken** | not taken; no marker |
| `0xF0 LoopBranch` (3 op) | recorded with target, **NOT taken** | the expansion **TAKES it on the final pass** of the enclosing counted loop (jumps past its `0xC9`); no marker |
| `0xF1 LoopBreak` (3 op) | recorded with target, **NOT taken** | **not taken**; no marker |
| per-track `loops`/`loopPoint`/`loopEnd` | set by `0xC9`/`0xCA` and by the FF4/FF5/FF6/CT converters | the Player derives the wrap range from it; `PlayerOptions::loop` (transport Loop) decides whether it wraps |
| `edit::loopRegions` | separate editor walk: one region per `0xC8`/`0xC9` pair (count) and per `0xC8`/`0xCA` (uncounted) | drawn as repeat barlines by the score/arrangement; **it never saw the song-level loop-jump opcodes** (`$F5`/`$F6`/`$FA`) at all |

**What was actually followed at playback today, in one sentence:** the model's end-loop range and its
counted loops — `0xC8/0xC9` unrolled, `0xCA` padded to the music's length, `0xF0` taken on the final pass
— and nothing else. The FF4/FF5/FF6/CT branches were already resolved by the decode, and the markers list
was **empty for every one of those songs**, so the Markers page said "No markers" for the streams that are
full of them.

#### 2. WHAT LANDED (verified increment 1)

* **Markers, FF6/CT:** `akao_snes_v4_convert.cpp` now emits one marker per SOURCE BYTE of a loop/branch
  opcode (`$E2 LoopStart`, `$E3 LoopEnd`, `$F5 LoopBreak`, `$F6 Goto`, CT `$FA CpuJump`, FF6 `$FC CpuJump`),
  grouped by address (an `$E3` re-read once per pass is ONE point, with "reached Nx" in the description),
  deduped by (tick,name), sorted by tick. The NAME is the source opcode (the tab lists the marker "with its
  opcode"); the description names the track and the branch's resolved destination TICK (or its byte plus
  "(not decoded)" when the walk never reached it). `$F6` markers sit at the DESTINATION (the loop start /
  movement start); every other opcode at its site. Measured enumerations (pinned by `loop_markers`):
  CT `102 Chrono Trigger` **11 markers** (`0xF6 Goto @1584` = the song loop start, `0xFA CpuJump @4464` =
  the game-state exit, `0xE2/0xE3` brackets on tracks 4/7); FF6 `3.15 - Ending theme #2 fixed for TSSF`
  **186 markers** (`$E2/$E3` brackets, `$F5` voltes with resolved destination ticks e.g. `pass 3 → tick
  34752`, `$F6` movement jumps); `315b Ending Theme (part 2)` its `$F6` back-edge marker at tick 13248;
  `315a` has no loop points (straight playthrough).
* **Playback policy:** new `PlayerOptions::followSongLoops` (`true` by default, so every existing caller
  and test is byte-identical). The wrap is now the PRODUCT of the two switches —
  `loopEnabled_ = options.loop && options.followSongLoops && hasLoop()` — with live setters
  `Player::setFollowSongLoops` / `Player::setLooping` that compose rather than overwrite each other. With
  following OFF the loop RANGE is still computed and published (`hasLoop()`, `loopStartTick()`,
  `loopEndTick()`), so the tab can draw it, but the song plays from tick 0 to its last played tick and
  reports `finished()` with `loopCount() == 0`.
* **Failing pin FIRST:** new `tests/loop_markers.cpp` (+ one `add_test` in `tests/CMakeLists.txt`,
  fixture-gated on `CTSNES/` + `FF6SNES/`, SKIP exit 3). Written before the marker emission: **red on the
  old tree at 12 FAILURES of 39 checks** (every fixture printed "0 marker(s)"), **green after at 39/39**.
  Command: `pwsh -NoProfile -File tools\devbuild.ps1 -Target loop_markers,ff6_loop_structure -Test
  "loop_markers|ff6_loop_structure"` → both Passed. Wider run over everything the Player loop/option
  change can touch — `playback_window, loop_render, loop_regions, timeline_expand, ff6_loop_break,
  ff6_loop_structure, ff6_loop_player, loop_markers, pause_resume, ff6_opcode_widths, ff6_loops,
  ff6_spc_export, ct_snes` — **12 of 13 Passed**; the one failure (`ct_snes`, check W "999 Ozzie Laugh
  is an effect capture … got id -1") is another work package's in-flight CT-SFX pin, not a loop/marker
  assertion, and it fails on code this increment does not touch.
* **Existing pin adjusted:** `tests/ff6_loop_structure.cpp` used to assert `markers.size() == 3` for
  Dancing Mad; the contract is now "the three Tier markers are present and ordered by position, the loop
  markers come with them", so the exact count is no longer meaningful.
* **Audit table:** above. `Sequence::markers` and `edit::loopRegions` are both included.

#### 3. RESIDUAL — not landed, named

1. **CT 102 continuation (the "bridge and ending").** Measured on track 0: the `$FA CpuControlledJumpV2`
   at tick 4464 (`+0xA7` in the stream, `01 D5 F6`) names destination `0xF6D5` = **the byte immediately
   after the `$F6 Goto`** at `+0xAF` (`68 F6 00`, whose destination `0xF668` is the loop start at tick
   1584): i.e. the game's own exit into the continuation. The walk still stops at the `$F6` revisit, so the
   coda is never decoded and the played length is the one pass (tick 4656). Required next:
   `Ff6DecodeOptions` continuation mode (when a CT `$F6` back-edge is found and the track's `$FA` exit
   targets the byte after it, continue the walk there; record the loop metadata AND the continuation),
   plus a `Sequence` field for the bounded loop end tick so the wrap stays at the game's loop end (4656)
   and not at the coda's end. The pin for this was REMOVED from `loop_markers.cpp` rather than left failing
   (the increment has to be green); the shape is recorded here so the next round can restore it verbatim.
2. **The Markers-tab control + shell wiring.** Not started. The Markers page is a painted `LaneCanvas`
   (tab index 2, `ui/effect_rack_view.cpp`'s `paintMarkersPage` — the "page 3" of the render switch), so the
   control wants a real `QCheckBox` in its header strip: `EffectRackView::setFollowSongLoops` +
   `followSongLoopsChanged`, `Playback::setFollowSongLoops` (pass `options.followSongLoops` in
   `Playback::load` and call `player_->setFollowSongLoops` live), and a shell connection that sets it
   **FALSE on load for an `ff4/ff5/ff6/ct` source** and TRUE otherwise, then mirrors it into the transport
   loop state. **Until that lands the app's default behaviour is unchanged** — the core policy is in place
   and pinned, but no UI writes it.
3. **FF4/FF5 markers.** The FF6/CT converter is fully covered; FF4's walk keeps its loop bookkeeping private
   (`loopForever`/`loopTick` only) and FF5's `Ff5Song` event list would need a small emission helper. The
   audit table records their opcodes; no markers yet.
4. **Native AKAO (FF7) `0xEE/0xEF/0xF0/0xF1` markers** — out of this WP's FF4/FF5/FF6/CT scope; the table
   records what decode and playback do with each.
5. **Markers for FF6 `$FC`** are emitted only for the FF6 family; the CT/BSGAME `$FC` is PercussionOff and
   is deliberately not a marker (a percussion switch is not a loop point).
6. **Marker density.** 186 markers on the FF6 ending theme is "every loop point" as asked, but a crowded
   Markers page; a level/opcode filter (song loops vs counted brackets) is the obvious UI follow-up.
7. **The `$F0` final-pass rule has no marker round trip**: the expansion takes `0xF0 LoopBranch` on the last
   pass, but `akao_seq.cpp` still does not take it at decode (comment "NOT YET FIXED"); that is recorded in
   the table rather than changed here.

### WP-H progress log — 2026-11-12, session 3: CT 102's CONTINUATION IS DECODED (residual 1 above is closed)

**COMMIT `ec04b3dc`.** The session-1 log recorded the shape and stopped in front of it; this lands the
decode. Every track of `CTSNES/102 Chrono Trigger.spc` carries a CT `$FA CpuControlledJumpV2` whose
destination is the byte immediately after its `$F6` back-edge — the GAME's own exit into the bridge and
ending. The walk now follows it.

**WHAT WAS BUILT (measured shape only, so nothing else moves).**
* `Ff6DecodeOptions::ctContinuation` (OFF by default) and `Ff6Track::ctExitDestinations` /
  `ctContinuationRomAddress` / `ctLoopEndTick`.
* The V4 walk: a CT `$FA` records its resolved destination (not taken — its condition is a GAME-CPU value).
  When a track's `$F6` revisit finds an exit whose destination **equals the `$F6`'s own fall-through byte**,
  the walk keeps the loop metadata, records `ctLoopEndTick` = the `$F6`'s tick, and CONTINUES at the exit
  instead of ending the track; the coda's events are appended after the loop body. FF6/BSGAME and every CT
  song without that exact shape are byte-identical (off by default; the shape is narrow).
* The converter: a continuation track keeps `hasLoop`, and its in-stream `0xCA LoopAgain` is emitted **at
  `ctLoopEndTick`** (the game's loop end) with the coda after it, instead of at the track's end.
* The Player: a loop closed by a FOR-EVER back-edge does not continue into the events after it (the reader
  returns for ever, so music after the close is unreachable from inside the loop). When any looping track
  closes with `0xCA`, the loop range ends at that close; `0xC9 LoopUntil` keeps the existing "loop to the
  music's end" rule. Without this the imported CT loop reported **1584..9456** (over the ending).
* Enabled on BOTH CT routes — the `.spc`/ARAM decode and the cartridge decode — so they agree.

**MEASURED (2026-11-12).** One pass, still the VGMTrans v1.3 oracle for the loop body: 820 notes, per-track
72/120/53/52/324/79/52/68, endTick 4656. With the continuation: **1741 notes**, per-track
**150/191/96/139/467/246/140/312**, endTick **9456**; ALL EIGHT tracks take their own exit (the marker list
names two because markers dedupe by source byte); every track's loop closes with `0xCA` at tick **4656**;
the ROM route's song 24 (byte-identical track region) gives the identical **1741/9456**. Player:
straight-through plays to 9456 and finishes (`loopCount 0`); following ON loops **1584..4657** (the +1 is
the player's inclusive end; asserted 4656..4657) and never over the ending.

**NO ORACLE FOR THE ENDING, BY CONSTRUCTION.** The exit is a GAME-CPU event, so no capture ever plays the
coda; the pins are therefore STRUCTURAL — the exit addresses, the decoded per-track counts, and the bounded
`0xCA` close. A build that stopped at the `$F6` again fails two new `ct_snes` checks (coda present, `0xCA`
still at 4656) and `loop_markers`' played-length check.

**TESTS.** `ct_snes` re-baselined (3 one-pass pins, ROM song 24's note/tick, and the ROM percussion census
328→619 hit(s) / 2→3 kit indices — the ending's third index measured): **655 checks / 0 failures**. Affected
set `loop_markers, ff6_loop_player, loop_render, loop_regions, timeline_expand, ff6_loop_structure,
ff6_opcode_widths, ff6_loop_break, pause_resume, ff6_spc_export, playback_window` → **11/11 Passed**.

**REMAINING under WP-H.** FF4/FF5 marker emission (residual 3), native FF7 branch markers (out of scope)
and the marker-density filter (residual 6) — residual 2 below is CLOSED.

### WP-H progress log — 2026-11-12, session 3b: the Markers-tab control + shell wiring LAND (commit `5fe590ad`)

**WHAT LANDED.** The user's requirement — show every loop point, ignore them for playback **by default**,
with a Markers-tab setting that simulates the game's own loop management — is now in the app, not only in
the core:
* `ui/effect_rack_view`: a real `QCheckBox` in the shared header strip, shown **only while the Markers page
  is selected**; `setFollowSongLoops` mirrors the Player state with the signal **blocked** (a programmatic
  push must not read as a user click) and `followSongLoopsChanged` reports the user's toggle.
* `ui/playback`: `Playback::setFollowSongLoops` pushes the Player live (`loopEnabled_ = loopRequested_ &&
  followSongLoops_ && hasLoop()`, so the song keeps playing and simply starts/stops wrapping),
  `followSongLoops()`, and `followSongLoopsRequested_` so an explicit choice survives a reload.
* **The import default** is set where every load passes: `applySourcePitchPolicy` writes
  `options.followSongLoops = !isSnesAkaoFamily(sourceDriverId)` — OFF for an ff4/ff5/ff6/ct/sd2 source,
  TRUE otherwise, so native FF7/PSX playback is byte-identical.
* `ui/shell`: the signal is connected to Playback; `refreshEffectRack` pushes the Player's value back into
  the box on every load.
* `locales/en.txt` + `locales/ja.txt`: `effect.markers.followLoops` and `.hint`, full parity.

**SHIPPED-PATH CHECK (in `--selftest-ui`, needs a loaded song: `--spc ... --selftest-ui`).** It clicks the
REAL checkbox with `QCheckBox::click()` and reads the live Player. CT 102:
`playerFollow=0 rack=0 unchecked` (the import default), `markersTab: offered=1 visible=1 checked=0`, then
`click: player 0 -> 1 (wired)`, `otherTab: visible=0`. FF7 `101 The Prelude.minipsf`: `playerFollow=1
checked` (native default unchanged) and the whole ui self-test **PASSES**. What a broken build says: without
the policy line the CT import reads 1; without the shell push the box does not mirror; without the
connection the click leaves the Player at 0; without the header creation there is no box.

**SCREENSHOTS LOOKED AT** (`scratch/wp-h/markers-en.png`, `markers-ja.png`): CT 102 = 8 tracks / 1741 notes /
tick 0 of 9456; the Markers page lists 24 timeline markers; bottom-right box reads "Follow the song's own
loop jumps" / 「曲本来のループジャンプに従う」, unchecked. `--ui-strings` exits 0 in both locales.

**RESIDUAL OBSERVED WHILE VERIFYING (pre-existing, NOT this wiring).** With a CT song loaded,
`--selftest-ui`'s pane-edit checks fail with content-dependent reasons (effect-rack node move + group drag
on 102, the ADSR knob on 104, the LFO picker on 308), while the same self-test PASSES on an FF7
`.minipsf`. They therefore predate and do not depend on this control; recorded for the next bug-hunt round
rather than fixed here.

### WP-H progress log — 2026-11-12, session 3c: the EXPORT consequence of the continuation (two round-trip tests went red, and why)

**WHAT THE FULL SUITE FOUND.** Enabling the continuation by default made two EXPORT round-trip tests red,
both by construction rather than by a broken test:
* `ct_spc_export`: `102 Chrono Trigger` re-decoded with 124 of track 0's 257 note-like bytes. The model side
  is right; the WRITER was: a continuation model's `0xCA` was written as the FF6 `$F6` back-edge and the
  writer marked the rest of the track unreachable ("the driver keeps taking the back-edge"), so the coda
  never reached the exported .spc.
* `snes_sample_transplant`: the exported CT snapshot re-decoded with the loop flag differing on all 8 tracks
  (same cause), and CT ROM song 24 now sounds **8** distinct samples, not 7 — the third kit drum is in the
  decoded ending (5 melodic + 3 kit drums).

**THE FIX — A CONTINUATION MODEL IS WRITTEN AS A LINEAR PASS.** In `ff6_spc_encode.cpp`'s `case 0xCA`, when
events follow the closer in the same track, the `$F6` back-edge is now OMITTED (the `0xC8` opener emitted
nothing for a `LoopAgain` closer, so the body is written once and the coda follows) and the export's
diagnostics say exactly that: *"a CT continuation loop was written as a LINEAR pass … a standalone .spc
cannot express the game-CPU exit that starts the ending"*. The exported file therefore plays the WHOLE
composition once and carries no loop point — which is the honest representation: only the game's CPU can
take the `$FA` exit, so a loop in the file would make every coda byte unreachable.

**PINS UPDATED, WITH THE REASON IN THE TEST.** `ct_spc_export::compareModels` and
`snes_sample_transplant`'s CT snapshot check now accept a loop-state difference ONLY for a structurally
detected continuation track (an event after the `0xCA` close) — every other difference still fails — and the
transplant's sample count is 7 → 8 with the measured explanation. Verified:
`ct_spc_export` **105 checks / 0 failures**, `snes_sample_transplant` **Passed**.

**RESIDUAL.** An exported CT import loses its loop point (it plays once); the app's own model keeps it and
the Markers tab still shows it. That is a property of the format, named rather than papered over.


## WP-I — CT PWM tuning + editable PWM settings (308 Undersea Palace)
**Size: medium-large (one measurement + one feature).**
1. **Tune it.** The recorded suspect stands: `appendCtPwmPulseRow` carries unityKey 72 / fine 77
   from the Undersea Palace trace's "500 Hz at unity" assumption — measure the PWM's actual pitch
   from the oracle (solo the PWM voice, f0 the steady state, at 2+ keys), fix the fold.
2. **Make it editable.** The PWM is a SYNTHESISED row (the Player animates duty frames; docs/94
   §6): expose its driver settings (duty range, LFO rate, update rate — the PwmPulse fields) as an
   editable section in the most appropriate tab. The PwmPulse struct already carries the law
   (`AkaoBank::PwmPulse`); the UI section edits a copy the Player uses. If the team puts it in
   Effects, match that tab's layout conventions. Persist per song document.
**Acceptance:** Undersea Palace PWM f0 within a few cents of the oracle at two keys; editing the
duty/LFO settings is audible immediately and survives save/reload.
**Delegation:** measurement half is small (any agent); the UI half medium.

### WP-I progress log — 2026-11-12: the PWM pitch is measured and FIXED; the editable-settings UI half is COMPLETE

**ITEM 1 (TUNE IT) IS DONE.** The recorded unityKey 72 / fine +77 was the right trim but it was missing the
stored-rate fold, so the row played ~4 semitones flat.
* **Oracle measurement.** `CTSNES/308 Undersea Palace.spc`, spcplay channel-1 solo vs our
  `snes_spc_route_audit wav ct <spc> 0` track-0 render, same-instant f0 (autocorrelation 25-4000 Hz,
  `scratch/wp-e1/f0_analysis.py` + `compare_f0.py`). BEFORE: a CONSTANT ratio error -- median -405.8 cents
  over 333 matched rows, -405..-416 on every individual note (550.8/522.7/347.7/695.8 Hz oracle groups).
  A constant ratio (not an interval error) is the signature of a dropped rate fold. The arithmetic is exact:
  the row's 112-sample loop is 500 Hz at its recorded 56,000 Hz, but the model plays rows at 44,100-Hz
  semantics, so at unity it sounds 44100/112 = 393.75 Hz -- 12*log2(56000/44100) = **413.5 cents flat**.
* **Failing pin FIRST.** New `tests/ct_pwm_pitch.cpp` (target `ct_pwm_pitch`, fixture-gated on CTSNES/, SKIP
  return 3): red on the old tree at **-412.7 cents** on both `308 Undersea Palace` and `313 World
  Revolution` (want 522.46 Hz = the hardware's 4280/4096 register * the pulse's recorded 500 Hz, got
  411.66 Hz; trim wanted 490.6 cents, got 77).
* **Fix.** `appendCtPwmPulseRow` now folds the stored rate like every other bank row
  (`rateTuningShift(kCtPwmRateHz)`: whole semitones into `unityKey`, remainder into `fineTuneCents`):
  unityKey 72 -> 68, fine +77 -> +90, sounding trim 490 cents at model key 72 = 522.4 Hz. The `ct_snes`
  PWM tuning check is re-expressed as the same sounding-trim invariant (it had pinned the pre-fold pair).
* **AFTER (oracle A/B, same method).** Over 288 non-octave matched rows: median **+4.8 cents**, mean +2.2,
  p10 -3.0, p90 +10.0 (a further 52 rows were f0 octave-artifact detections on one side, not pitch errors);
  per-key groups +3.5..+11 cents at 347.8 / 522.7 / 550.8 Hz. Inside the WP's "a few cents" bar at several
  keys. Residual: the +5-cent median is the integer-cents fold rounding (413.5 -> 413) plus per-widget
  pitch quantisation; named rather than tuned away.
* Verified: `pwsh tools\devbuild.ps1 -Target ct_pwm_pitch,ct_snes -Test "ct_pwm_pitch|ct_snes"` -> both
  Passed; the audit-tool A/B above was run on the freshly relinked `snes_spc_route_audit.exe`.

**ITEM 2 (MAKE IT EDITABLE) IS COMPLETE.**
* **UI Controls:** `SampleViewPane` exposes editable controls for `dutyMin`, `dutyMax`, `lfoHz`, and `updateHz`
  under a dedicated "Chrono Trigger PWM Pulse" group when the loaded sample is the PWM pulse row.
* **Localization:** Localized keys added to `locales/en.txt` and `locales/ja.txt` (`sample.pwm.title`,
  `sample.pwm.dutyMin`, `sample.pwm.dutyMax`, `sample.pwm.lfoHz`, `sample.pwm.updateHz`) with full parity.
* **Wiring:** `SampleViewPane::pwmPulseSettingsEdited` -> `InstrumentPanel::pwmPulseSettingsEdited` -> `MainWindow` ->
  `Playback::setPwmPulseSettings` -> `Player::setPwmPulseSettings`. Live changes immediately update the active audio player
  and update the session bank for `.8CT` document saving and project roundtrip reload.
* **Verification & Test Pin:** Added regression test `tests/pwm_ui_settings.cpp` (target `pwm_ui_settings`) verifying
  live mutation via `Player::setPwmPulseSettings`, immediate value verification, and roundtrip `.8CT` serialization/deserialization.
  Passed cleanly: `ctest --test-dir build-ui -R pwm_ui_settings` (100% passed).

### WP-I progress log — 2026-11-12, session 2: the PWM settings UI is VISUALLY VERIFIED (en + ja)

**A HEADLESS WAY TO REACH THE ROW.** The PWM Pulse group exists only while the PWM row itself is showing, and
that row has no model sample (it is a bank articulation appended from the driver's resident payload), so no
mouse-free path existed to photograph it. Added `--sample N` / `--sample pwm` (with
`MainWindow::selectSampleForCheck` / `selectPwmSampleForCheck` →
`InstrumentPanel::selectSampleForCheck` / `selectPwmSampleForCheck`), which selects through the SAME
`showSample` / `setArticulation` call a list click reaches. `--sample pwm` finds the row by its measured
`AkaoBank::PwmPulse::startAddress` (0xBE40 on this bank; 80 bytes = the 5-block animated payload).

**LOOKED AT (scratch/wp-h/samples-pwm-en.png, samples-pwm-ja.png).** CT `308 Undersea Palace`, Samples rail,
the row "018 PWM pulse (instrument 16)" selected: the pane shows the captured 80-byte payload (loop 28..140)
and the group with its MEASURED defaults — Duty Min **52 %** (33/64), Duty Max **98 %** (63/64), LFO Rate
**30** in 0.1 Hz units (= 3.048 Hz, the measured 60.0988/19.716), Update Rate **60 Hz** (60.0988, once per
emulated frame). Japanese renders the same group (「クロノ・トリガー PWM パルス」, 最小/最大デューティ,
LFO 周波数, 更新周波数). `pwm_ui_settings` still Passes (live mutation + `.8CT` round-trip), and
`--ui-strings` exits 0 in both locales.

**ONE LABEL BUG FOUND AND FIXED BY THE SCREENSHOT:** the LFO spin is in 0.1 Hz units
(`pwmLfoSpin_->setValue(pulse.lfoHz * 10)`), but its caption said "LFO Rate (Hz)" — it read **30 Hz** for the
measured 3.048 Hz. The caption is now "LFO Rate (0.1 Hz)" / 「LFO 周波数 (0.1 Hz)」, which says what the
number is. Residual: the synthetic row name "PWM pulse (instrument 16)" is English-only in the Japanese UI
(it is a bank articulation name, not a catalog string), and the spin boxes present the law in integer steps
(duty 1 %, LFO 0.1 Hz) rather than continuous values — named, not fixed here.

## WP-J — CT snapshot/game-state inputs: 204's variant first notes + Ozzie Scream's channel suppression
**Size: medium-large. Two symptoms, one root: we ignore snapshot state the game/players honour.**
1. **204 People Without Hope** (+ Variants 1/2): the first note(s) differ per a game memory state.
   Measure with the oracle: render each variant's opening through spcplay and compare against ours
   note-for-note; identify the choosing mechanism (a driver conditional — 0xEF CPU-jump on a RAM
   flag the GAME sets; the snapshot's RAM pages carry the flag). Fix: read the flag from the
   snapshot RAM (like the FF4 tuning page) and pick the branch the hardware picks; ALSO expose it
   as a Markers-tab / import setting so the user can flip it.
2. **999 Ozzie Scream:** spcplay plays a sound effect; we play Magus's castle theme. Hypothesis:
   the SFX snapshot's initial DSP state (channel mutes / the SFX player's channel masks) or its
   song start suppresses the music channels, and we start the music anyway. Measure: spc_info /
   register dumps of the first second (which channels key on in the oracle), vs our render.
   Fix: honour the snapshot's channel suppression at load (the player's per-channel mute init from
   the snapshot DSP registers), and parse the SFX driver's suppression opcodes.
**Acceptance:** each variant's first notes match the oracle; Ozzie Scream renders the SFX only;
settings exposed and persisted.
**Delegation:** one agent, core-only.

### WP-J progress log — 2026-11-11/12, measurement session 1 (two symptoms, one root: the import ignores captured state)

**STATUS: the measurement half is DONE and the plan's CPU-conditional hypothesis is FALSIFIED. The
core is landed as a new self-contained module (`core/include/akseq/codec/snes/ct_snapshot_capture.h`,
`core/src/codec/snes/ct_snapshot_capture.cpp`) with pins in `tests/ct_snes.cpp` section W; the app
wiring is deliberately NOT landed yet (the decode file `ff6_spc_encode.cpp` is under another WP's
targeted edits — see "Residual" below).**

Instrument notes that change how every number below is read:

* spcplay's FULL-MIX CUI render prepends exactly **0.5 s of digital silence** (16000 samples at
  32 kHz): `spcplay -wav -q -o` and the MCP wrapper's `spc_render` both show it; `-s N` solo renders
  do NOT (verified by direct invocations under the oracle's render mutex, 2026-11-12). So a full-mix
  oracle render is (0.5 s silence + the song from t=0), and the eye/pitch comparisons below use the
  solo renders (time-correct) or subtract the 16000 samples.
* The `snes_spc_route_audit wav ct` route takes DECIMAL track numbers: `0x40+n` is parsed by
  `std::atoi`, so event forensics is `64+n`, not `0x40+n`.

**SYMPTOM 1 — CT 204 People Without Hope (+ Variant 1, Variant 2). The CPU-conditional hypothesis is
FALSIFIED; the differing state is the captured S-DSP voices.**

1. The three snapshots are NOT flag variants. Their ARAM song bytes are identical — V4 header at
   ARAM `$2000`, track region `$2024..$244D` (span **1065** bytes), compared byte-for-byte — and so
   are their per-track cursors (dp `$02..$11` = `$203F,$210D,$2186,$21FB,$226E,$22CC,$2357,$23FB`)
   and dp `$D2/$D3/$7B/$8E` (all **0**). A walk of all eight tracks with CT's on-snapshot 60-byte
   command-length table (ARAM `$15CC`) finds **zero `$F9` CpuControlledSetValue and zero `$FA`
   CpuControlledJumpV2 sites**: nothing in this song branches on a game flag.
2. The oracle (spcplay) renders of the three variants are sample-identical up to sample **16069**
   (t = 0.502 s, i.e. the 0.5 s pre-roll plus the first 2 ms of audio), then diverge (first-4 s
   max |diff| 8,488-15,313 LSB). Solo-channel renders localise it: **channel 7's opening differs
   materially in every variant** (base 50/175/200 Hz; Variant 1 725/875 Hz; Variant 2 1475/1750 Hz),
   while channels 2/3/4/5/6/8 differ only slightly and only from 0.8 s on (echo-ring/state tails,
   max diff 1.6k-12.4k LSB on a 32k full scale). The cause is in the snapshot's DSP register block:
   voice 7's captured pitch register is **`$0233` / `$08CC` / `$1198`** for base / V1 / V2, with KON
   `$F0` (voices 5-8 keyed) in all three.
3. Ours renders the three variants IDENTICALLY (we ignore the captured state) and the song's own
   opening matches the oracle base channel-for-channel once the pre-roll is removed: our track
   solos map to the oracle channels 1:1 (track 1 -> channel 2 at 800 ms with 1300/450 Hz,
   track 4 -> channel 5 = the 75 Hz drone, track 7 -> channel 8, etc.). So the play-from-tick-0
   content is right; what is missing is the **captured voice state** (`readCtSnapshotCapture`
   exposes it: per-voice pitch/SRCN/volumes/ADSR/GAIN + the two volume registers, and the per-track
   cursors). The effect on the first notes is precisely the oracle's per-variant channel-7 pitch.
4. `tests/ct_snes.cpp` section W pins the measurements: identical song bytes + cursors, the three
   different voice-7 pitch registers, the captured-pitch-to-key law, and (for absence of doubt) that
   the 204 snapshots are a MUSIC capture, not an effect capture.

**SYMPTOM 2 — CT 999 Ozzie Scream.spc is a CT EFFECT CAPTURE; the castle-theme song region is stale
silenced state.**

1. Oracle: the effect is a **single voice**. Channel-solo renders over the 5 s capture: channels
   1-7 are **rms 0 in every 100 ms window** for the whole render; channel 8 alone sounds (rms
   1404-1840, first audible at 0 ms in its solo render / 500 ms in the full-mix render after the
   pre-roll). The full mix equals the channel-8 solo plus the 0.5 s pre-roll.
2. The snapshot state says why, in registers: **KON `$C0`** (voices 7,8 keyed), **NON `$80`** (the
   S-DSP noise generator on voice 8), **ENDX `$2F`** (voices 1,2,3,4,6 ended), voices 1-7 volumes
   **0/0** (the driver's own suppression; voice 7 is keyed but silent, so exactly one voice sounds),
   and the effect player's cursors dp `$1E/$20` = **`$411C`/`$412F`** — both INSIDE a resident effect
   row's streams: row **`$BD`** = streams **`$4111`/`$4124`**, which the pack names **"Ozzie falling"**
   (the file's ID666 title is "Ozzie Scream"). `dp $8E` reads `$BD` here, but it is the STALE
   last-effect cell in general — WP-K measured the same cell stale on `999 Ozzie Laugh.spc` ($A4
   "Enemy scream 4" while the cursors `$3817`/`$3835` name `$6B` "Evil laugh"; section WP-K below).
   So the PLAYING row is derived from the live cursors, never from `dp $8E`.
3. The resident CT effect bank is present in this snapshot at its documented home (table `$2F00`,
   streams `$3300..$46FF`; 183 non-zero rows, every non-zero word inside the stream area — the same
   183 rows docs/130 section 1 measured on the cartridge). So the snapshot can decode its OWN effect
   with the synthetic machine state docs/130 section 5 established for the ROM route.
4. `decodeCtSnapshotSoundEffect(999 Ozzie Scream)` decodes effect `$BD` from the snapshot's own
   driver image + bank: **2 tracks** (the row's two streams) and **2 note events**, the effect
   player's measured echo (EDL 5, EFB `$41`, EVOL `$14`, FIR `$7F`) and the snapshot's MVOL. Ours
   currently decodes the stale music region instead (**6 tracks, castle theme** — the user's
   report). The detection is not a blanket "has a bank": the three 204 music snapshots carry the
   same resident bank and must NOT be treated as effect captures. The measured rule is: resident
   bank validates AND a live cursors names a row (that row is the id) AND **no music voice is keyed**
   (`keyOnMask & $3F == 0`; the effect player owns voices 7,8) AND at least one voice is silenced.
   The cursor half ALONE is not enough and the measurement says why: a music capture's two cursor
   cells land inside some row's stream by coincidence (204 base `$3F64/$3F77` -> rows `$AE`/`$AF`;
   `102 Chrono Trigger` -> `$4E`/`$4F`; Voice of Lavos `$46EF` -> `$F4`/`$FE`; Tyran Castle ->
   `$01`/`$B5`), so the keyed-voice half is what rules those out. Pinned in section W, including the
   negative (the 204 music snapshots refuse effect decode by name) and the WP-K cross-check
   (`999 Ozzie Laugh` resolves to `$6B` from cursors, not `$A4` from the stale `dp $8E`).
5. **A/B render (our decode vs the oracle).** Our decoded effect, rendered through the snapshot's own
   slot bank (Player, 44.1 kHz, OneToOne, full song): rms per 250 ms **745/849/846/825/886/744/592/
   434/325/229/176/123/94** — loud at once, decaying, ending at 3.35 s. The oracle channel-8 solo:
   **1548/1747/1752/1817/1797/1627/1304/1032/813/616/478/352/241/66/22/8/0/0**, ending at 4.25 s,
   spectral centroid 2219 Hz / flatness 0.254 (noise-like). The castle-theme route that was shipped
   renders the OPPOSITE envelope: **14/33/41/76/88/87/111/149/172/243/257/300** per 250 ms (a
   crescendo of music) with centroid 3633 Hz. So the fix's user-visible effect is measured: the
   opening is now the effect's attack-and-decay on one voice, not music. Named residual: our level is
   ~-4.9 dB below the oracle (596 vs 1047 overall rms) and the centroid is 1661 Hz vs 2219 Hz — the
   effect's noise voice is the one thing the sequence decode + slot bank does not fully reproduce yet
   (the oracle's whole render is the S-DSP noise generator on voice 8, NON `$80`).

**LANDED (this session).** `ct_snapshot_capture.{h,cpp}`: `readCtSnapshotCapture` (per-track
cursors, delta, DSP voice state, KON/KOFF/ENDX/NON/MVOL, effect bank validation, effect-capture
decision with the cursor-derived effect id), `ctSnapshotEffectBankOk` / `ctSnapshotEffectRow`,
`decodeCtSnapshotSoundEffect`, and `ctCapturedPitchKey` (the captured pitch register -> model key law
a resume policy needs). Pinned in `tests/ct_snes.cpp` section W. Verified: `pwsh -NoProfile -File
tools\devbuild.ps1 -Target akseq_core,ct_snes -Test "^ct_snes$"` -> **1/1 Passed, ct_snes 647
checks / 0 failures** (the section also renders the decoded effect and pins that it attacks then
decays — the oracle's envelope — rather than the stale music's crescendo).

**RESIDUAL / NOT LANDED (named, not hidden).**

* **The app wiring.** Two additions are required, both in `core/src/codec/snes/ff6_spc_encode.cpp`
  which another WP is editing this session, so they were not made: (i) `#include
  "akseq/codec/snes/ct_snapshot_capture.h"`, and (ii) at the top of `decodeFf6SpcToFf7`, before the
  music decode, route an effect capture through `decodeCtSnapshotSoundEffect(snapshot)` and a
  captured-state policy through the capture state. Until then the app still plays the castle theme
  for `999 Ozzie Scream.spc` and still starts 204 from tick 0.
* **The user-facing policy** (planned as an import/Markers setting, default "play the song from the
  start", opt-in "start from the captured game state") is not exposed or persisted yet; the module
  provides the state and the pitch law it needs.
* **The 204 resume itself** is a playback-policy feature, not a sequence fix: the captured voices are
  keyed mid-note and the per-track cursors are mid-stream, so resuming means seeding the eight voices
  and starting the tracks at the cursors. The measurement stub showed a naive "start at the captured
  cursors" render does NOT reproduce the oracle opening (it keys high alternating notes at t=0) —
  the oracle's content matches play-from-tick-0 + the captured sustained voices, which is why the
  module reads the voices rather than re-pointing the sequence.
* **Oracle A/B caveat**: spcplay's full-mix 0.5 s pre-roll must be subtracted in any future A/B, and
  the SNESAPU-vs-chipsynth looped-END-block disagreement (docs/135 section 6) still applies to
  loop-pitch questions.

### WP-J progress log — 2026-11-12, session 2: THE APP WIRING IS LANDED (effect captures decode as their effect)

**THE MODULE'S ROUTE IS NOW THE IMPORT PATH.** `decodeFf6SpcToFf7` (the function every V4 `.spc` open,
preview and convert-check calls) now reads the captured state first and returns the snapshot's own resident
effect when `readCtSnapshotCapture` says the capture is an effect capture. The two additions the session-1
log scoped are exactly what landed: the include, and the early branch before the music decode. Nothing else
in the function changed; a music capture falls through unchanged.

**FAILING PIN FIRST, THEN GREEN (tests/ct_snes.cpp section W, new [4b]).** On the module-but-no-wiring tree
the pin measured two failures:
* `W. THE IMPORT PATH returns the snapshot's resident sound effect...` -- the import's diagnostics did not
  name effect `$00BD`;
* `W. the import path's sequence IS the effect decode: 2 track(s) expected, got 6` -- the stale castle
  theme. After the wiring: `ct_snes: 653 check(s), 0 failure(s)`.
The same file's section V (`999 Ozzie Laugh`) was RE-PINNED with the new contract: it used to assert "the V4
reader refuses the pure-SFX capture"; it now asserts the reader decodes the capture's OWN effect `$6B`
(2 tracks, diagnostics naming it). The corpus count moved from "91 decoded, 1 sound-effect dump" to
"92 decoded, 0 sound-effect dumps" -- the one dump that had no read path now has a correct one.

**USER-VISIBLE RENDER, MEASURED (audit tool, rebuilt first -- the stale-binary trap again).**
`snes_spc_route_audit wav ct "CTSNES/999 Ozzie Scream.spc" -1 ... 6` reports **2 track(s)** and its full mix
per 250 ms is 749/827/853/867/854/761/579/432/320/234/167/124/92/26/3/0 -- the oracle channel-8 shape
(1548/1747/1752/1817/1797/1627/1304/1032/813/616/478/352/241/66/22/8) i.e. loud at once and decaying to
silence by ~4.25 s. The stale castle theme rendered the opposite, a 14->300 crescendo. The ~5 dB level and
the less-noise-like centroid are the session-1 effect-decode residuals, unchanged by the wiring and named,
not hidden here.

**VERIFIED:** `pwsh tools\devbuild.ps1 -Target ct_snes,... -Test "ct_snes|..."`
-> 5/5 Passed (`ct_spc_export`, `gate_snes_spc_route_audit`, `ct_sfx_oracle`, `ct_snes`, `ct_sfx_samples`;
`ct_snes` 653 checks / 0 failures).

**STILL OPEN under WP-J:** the 204 captured-state resume policy and its user-facing import/Markers setting
(default "play from the song's start"); the effect route already fixes Ozzie Scream without that setting.

## WP-K — CT 999 Ozzie Laugh "clickclick click"
**Size: small-medium.** Fixture: CTSNES/999 Ozzie Laugh.spc. Measure first: oracle vs ours;
spectrogram the clicks (periodic? at the loop period? at the frame rate?). Hypotheses ranked: the
laugh is a streamed/rewritten payload like the PWM (static in our snapshot → clicks at the
rewrite cadence), or a loop point landing mid-waveform (buzz-clicks at the loop rate), or noise-
clock (0xAC bit 7) handling. If the clicks are at the frame rate → streaming (the docs/172
capture campaign's method applies: per-frame ARAM diff). **Acceptance:** the laugh matches the
oracle's character; the mechanism written down.

### WP-K progress log — 2026-11-11, measured and fixed

**THE FIXTURE IS NOT A SONG.** `CTSNES/999 Ozzie Laugh.spc` is the corpus's one pure SOUND-EFFECT capture
(the open path has refused it by name since the CT round: docs/94 §4). Measured this session:
* Its V4-CT header at ARAM $2000 is empty -- D == E == $8AF2, which is the probe's own "empty track region"
  refusal. `decodeFf6SpcToTf7` refuses it, correctly.
* Its ARAM $2F00..$46FF is the cartridge's resident effect bank at ROM 0x07430B **byte for byte (0 bytes
  differ)**, so the machine state is complete enough to identify the effect.
* **WHICH EFFECT.** The driver's live stream cursors (`dp $1E/$1F` = $3817, `dp $20/$21` = $3835 -- the CT
  effect player's two per-voice program counters, docs/130 §3's join) both fall inside the two streams of
  effect id **$6B**: first stream $3809..$3818 (cursor +$0E), second $381A..$383D (cursor +$1B). Effect $6B
  is "Evil laugh" in the 2005 Chrono Compendium SFX pack's names; the file's own ID666 title is "Ozzie
  Laugh". `dp $8E` reads $A4 and is the STALE last-effect cell of a game-play capture, not this effect --
  the pack's single-effect captures are why $8E is normally the reliable cell, and this file is the
  counter-example.

**THE AUDIBLE MECHANISM (the clicks).** The OPEN path refuses the file, so the only route that makes sound
for this row is the Song List / Open modal ROW PREVIEW. `previewSpcBytesCore` tests `probeFf6SpcAram(...)
.isFf6` -- FALSE here (`driverAramBase != 0` with an unreadable song) -- and falls through the SD2/FF5
probes to the FF4 V1 branch, which is the "silent misroute" the open path's own comment records as found
and fixed in `openV4Spc`. It was still live on the preview path. Measured (the new `ct_snes` section V,
pre-fix): `buildFf4SpcBankForImport` builds a **5-row** bank from the CT tuning page read as FF4 records and
`decodeSpcToFf7` walks the V4 driver's SFX data as **8 tracks / 32 notes**, shortest note **46 ticks**
(~0.48 s at the CT effect tempo). That is four 8-voice attacks of FF4-decoded garbage on a 5-row garbage
bank: a short burst train, i.e. the user's "clickclick click". Nothing in the laugh's own machinery
(streamed payload, loop point, noise clock) is involved -- the ranked hypotheses are all closed as NOT the
symptom: the capture's ARAM $2F00 block is static and the rewrite cadence measured earlier (~4.3 Hz, docs/94
§6D) is not audible, the file has no song region to loop, and 0xAC handling does not enter it.

**SHIPPED-PATH A/B (`--folder CTSNES --spc "CTSNES/102 Chrono Trigger.spc" --preview-song <row>`, row 80 =
`999 Ozzie Laugh.spc` in `folderSongPaths`' sorted 94 rows):**
* `dist\8Cetra\8Cetra.exe` (pre-fix, built 2026-11-11 20:43): `previewSong 80: playing` -- the misroute
  sounds.
* rebuilt `build-ui\ui\akseq-qt.exe` (post-fix): `previewSong 80: FAILED to start` -- the row now reports
  the ordinary preview error instead of playing garbage.
* Controls are unchanged in both binaries: rows 2 (`102 Chrono Trigger`), 79 (`999 Ocean Waves`) and 81
  (`999 Ozzie Scream`) all `playing`. Only the pure-SFX capture's row changed.

**THE FIX.** The FF4 V1 snapshot decoder now refuses an image that does not carry FF4's V1 driver image at
ARAM $0C71 (`ff4DriverImageInAram`, the fingerprint censused 2026-10-24: **67/67** FF4 snapshots match,
**0/802** non-FF4 snapshots do). The mixed-driver rule belongs at the reader, not at each caller: the open
path's by-name rule was right and the preview inherited the gap. Every image the FF4 route legitimately
decodes carries the fingerprint (a real snapshot; an 8Cetra export on an FF4 base; the FF4 sound-effect
decoder's synthesised image, whose driver copy spans ARAM $0800..$1FFF). Files: `core/src/codec/snes/
akao_snes_v1.cpp` (guard + its comment), `core/include/akseq/codec/snes/akao_snes_v1.h` (contract),
`tests/ct_snes.cpp` section V (the failing pin, written BEFORE the fix: pre-fix 597 checks / 1 failure,
post-fix 597 / 0). Related FF4/SNES tests all green: the 26-test group `ff4_|ct_*|snes_*|rd_snes|driver_fit`
passes (see the commit body for the exact command).

**THE LAUGH ITSELF: WHERE IT PLAYS AND HOW CLOSE IT IS.** A captured CPU/DSP state cannot be rendered by
8Cetra -- that needs an SPC700 emulator, which is what spcplay is. The laugh IS playable through the
cartridge's own sound-effect route (`--rom "CTSNES/Chrono Trigger (USA).sfc" --snes-sfx 55`, row 55 = id
$6B), and it matches the oracle strongly:
* Oracle render of the .spc (spcplay, 3.5 s, 32 kHz): audible 0.50..2.40 s, three "ha" humps at 730/1190/
  1650 ms (**460 ms spacing**), peak 4814, RMS 535.
* Our render of effect $6B (48 kHz): audible 0..1.66 s, humps at 220/680/1140 ms (**460 ms spacing**), peak
  4141. Aligning the two 10 ms envelopes: **best lag 510 ms (spcplay's start latency), correlation 0.978**
  over the whole 3 s. The 510 ms lead is the only timing difference; peak-normalised window RMS tracks
  within ~0.05 (e.g. 0.565/0.601, 0.379/0.419, 0.208/0.235).
* Named residual: the inter-burst valleys are drier in ours -- 9% / 5% of peak against the oracle's 22% /
  16%. That is the effect player's echo/release tail (the decoder carries the measured EDL 5, EFB $41,
  EVOL $14 constant), a timbre difference on a sound that *does* play; it is not the reported click and is
  left as a residual rather than folded into this fix.

**RESIDUALS / RISKS.** (1) The preview now shows the generic "cannot preview" status for such an image
rather than the open path's detailed sentence; opening the row still prints the full by-name refusal.
(2) The rule is FF4-specific by construction: the other readers have their own discriminators, and a
foreign image reaching one of those would need the same treatment if a caller ever bypasses its probe --
no such caller is measured. (3) The echo-tail residual above. (4) `999 Ozzie Laugh.spc` remains
unrenderable in-app by design; the honest route to the sound is the cartridge effect row, now measured.

## Suggested execution order and delegation

1. **WP-A** (loops/blips — 6 symptoms, biggest bang), **WP-E1** ($D5/$D6 — unlocks Musica and
   Devil's Lab sweeps) — start these two first, on two agents.
2. **WP-C** (Spinach), **WP-D** (vibrato delay), **WP-G** (Prelude echo) — three medium
   measurement-led packages, parallel-safe (disjoint files, but ALL touch converter/bank files —
   coordinate via AGENT_CHECKIN.md rows and rebase discipline).
3. **WP-H** (loop markers feature), **WP-I** (PWM), **WP-J** (snapshot state) — feature-ish, can
   run any time; WP-H is the largest UI surface.
4. **WP-B**, **WP-K**, **WP-F**(coloration half) — small follow-ups.
**Dependencies:** WP-F's sweep half depends on WP-E1 ($D5). WP-B may fold into WP-A. Everything
else independent.

## Definition of done for the sweep

Every report row above: oracle-vs-ours A/B numbers recorded in the WP's docs section, the root
cause written down, a failing-pin test added BEFORE the fix, the fix green in ctest, and the
user's ear as the final gate. No silent approximations; every residual named.

## Round status — 2026-11-12 (end of the round that worked this list)

**VERIFIED STATE (re-measured 2026-11-12 after the continuation + Markers-tab work).** Full tree build green;
`ctest` **242/243** (5 N64 fixture SKIPs), and the ONE red gate is `driver_fit` — root-caused below, not a
work package of this list. The full suite found two ROUND-TRIP export tests that the continuation decode
made red (`ct_spc_export`, `snes_sample_transplant`); both are fixed by the linear-pass export (`d7e82286`)
and green in this run. Every `--selftest-*` exits 0 with its documented preconditions (a bare run of the
song-dependent ones reports "no song loaded", which is their documented requirement — `--rom … --snes-song
13 --replace-bank` for `reverb-bank`, `--nes-rom … --nes-song 0` for `nes-import`, any loaded song for
`edit*`/`project`/`convert`); `--ui-strings` exits 0 in both `en` and `ja`; one ACTIVE build tree
(`build-ui`; the two `build-*.quarantine-*` directories are old quarantines, documented in their sessions).
Everything below is committed and pushed to `origin/main` (HEAD `d7e82286` at the time of writing).

### Closed in this round (WP -> evidence commit)

| WP | outcome | commit |
|---|---|---|
| WP-E1 | The "0.4x `$D6` law" is FALSIFIED: the operand is literal semitones; the raw pin is relabelled as CORRECT and no scaling was landed | `d10b4955` |
| WP-I (tune) | CT PWM row was 413 cents flat (56,000 Hz stored rate never folded into the tuning); `ct_pwm_pitch` pin; oracle A/B median +4.8 c over 288 rows | `7b481b42` + `74229c0c` |
| WP-K | CT `999 Ozzie Laugh` is an SFX capture (effect `$6B`), and the FF4 V1 reader now refuses a foreign driver image (the preview misroute that made the clicks) | `6a495ba3` |
| WP-B | FF6 names: the slot bank discarded names, the title join tried FF5 first, 14 fixtures joined nothing; content-keyed naming + strict/union join | `7b67a2cc`, `1d30ec65` |
| WP-G | S-DSP MVOL scales the DRY path only; echo/dry was 5.19 dB low; MVOL read from the snapshot, project-file packed | `7fc5d33a` |
| WP-C | FF6 206 Spinach Rag chorusing = `$DB Tuning` register-proportional (per-slot hypothesis refuted); new law + both routes fill the tuning page | `9cc24ed4` |
| WP-H (core) | loop/branch opcode audit; all FF6/CT loop markers emitted; `PlayerOptions::followSongLoops` | `5db8faee` |
| WP-H (CT ending) | CT 102's continuation decoded: the walk follows the game's `$FA` exit; 1741 notes / endTick 9456, loop still closes `0xCA` at 4656; both CT routes | `ec04b3dc` |
| WP-H (UI) | Markers-tab follow-loops checkbox + shell wiring; import default OFF, native unchanged; selftest + en/ja screenshots | `5fe590ad` |
| WP-H (export) | a CT continuation model is written as a LINEAR pass, so the two round-trip tests that the continuation made red go green | `d7e82286` |
| WP-I (UI) | PWM duty/LFO settings panel (localized, live, persisted) — antigravity's row | `366a2185` |
| WP-J | CT 204's CPU-conditional hypothesis FALSIFIED (captured voice state instead); Ozzie Scream = effect `$BD` capture; `ct_snapshot_capture` module + pins (no app wiring yet) | `14c7be7a` |
| WP-F | Slam Shuffle noise A/B inside the bar (0.21 octave centroid, no take-loop period); option (a): zone takes doubled 1→2 / 4→8 / 16→32 cycles | `12c92537` |
| WP-D | GLM: the FF5 vibrato defect is the missing DEPTH RAMP (3 LFO cycles, 4 quantised steps), not the delay — the delay law was already right | `2ffcb44c`, `302407aa` |
| (triage) | Shared SNES ROM-SFX synthetic snapshots had MVOL 0, so WP-G's law silenced FF4/FF5 SFX; `makeSfxSpc` writes unity + pin | `74229c0c` |
| (triage) | provenance re-stamp after WP-F edited its generator post-stamp | `18717f68` |

### OPEN — with the exact next step

1. **WP-E2 (CT Fall of Zeal bends)** — not fixed. Measured: our decode is 6 tracks / 22-40 events, track 0
   ending at tick 520 = ONE ~7 s loop body (the 82 s oracle render is the same body repeated); the first pass
   matches the oracle's rising-swell shape (rms 5→852 vs 7→852), but same-instant f0 on this dense rising
   texture is not a clean A/B. Code fact: the CT `$C8` wrap-aware targets ARE implemented
   (`ff6AnnotateCtDriverPitchSlides`) and called from `decodeFf6SpcToFf7` and the CT ROM route. Next: measure
   that annotator's return count/records on this song, then endpoint f0 at each slide's END (never mid-ramp —
   see the WP-E1 trap). Notes kept at `scratch/wp-e2/NOTES.md`.
2. **WP-F residuals** — (a) tracks 5/6 render SUSTAINED LOOP TONES at 1050.0 Hz (=44100/42) and 3708.7 Hz
   where the oracle's same voices are broadband noise (flatness 0.000/0.082 vs 0.526/0.548): an FF6
   percussion/noise-generator-path item, open; (b) `214 Devil's Lab` does not use the streamed-noise
   instrument at all (no track selects program 4), so its "sweeps follow" acceptance is unadjudicated (the
   texture tracks give no single f0) — next is a one-note sustain probe per program with a `$C8` slide vs the
   oracle channel; (c) after doubling the take cycles the loop seam is 2 s-periodic at the measured
   9.3 %/cycle drift and no click metric has been run on it.
3. **WP-H residuals** — CT 102's CONTINUATION IS DONE (`ec04b3dc`: the walk follows the game's `$FA` exit;
   1741 notes / endTick 9456; loop stays `0xCA` at 4656; both CT routes; see session 3). The MARKERS-TAB
   CONTROL + SHELL WIRING are DONE (`5fe590ad`: a real checkbox on the Markers page, import default OFF for
   an AKAO SNES source, live while playing, selftest-pinned and screenshotted en/ja; see session 3b). Still
   open: FF4/FF5 marker emission, an opcode filter for the 186 markers on the FF6 ending, and the
   pre-existing content-dependent `--selftest-ui` pane-edit failures on CT songs (recorded in session 3b).
4. **WP-J wiring — DONE (session 2).** `decodeFf6SpcToFf7` now routes a CT effect capture through
   `decodeCtSnapshotSoundEffect` (the include + early branch); pinned in `ct_snes` section W [4b] and the
   `999 Ozzie Laugh` section V contract re-pinned to "decodes its own effect $6B". See the WP-J session-2
   log. Still open under WP-J: the 204 captured-state resume POLICY + its import/Markers setting.
5. **`driver_fit` (the one red gate; NOT on this list)** — root cause, proven by a git-worktree bisect: it
   passed at `6a495ba3` and fails from `7b67a2cc` (WP-B). WP-B correctly stopped FF6/FF4 snapshots from
   joining the wrong-game FF5 sample library; the FF4 EXPORT fallback bank
   (`builtin_outputs.cpp` builds `buildSnesAutoBankForImport({}, driverBase)` when the caller passes no target
   bank) had been relying on that accidental FF5 name join — its rows were named "kick"/"snare"/..., and
   `target_bake.cpp`'s `percussionRows` classifies drums BY NAME. With the correct gating the FF4 fallback rows
   are "Sample NN", so the FF7→FF4 writer bakes 0 drums and reports them unmapped. Fix scope: give the FF4
   snapshot/fallback bank its cartridge drum names — a content-keyed FF4 sample-id table generated from the
   FF4 ROM at build time (the WP-B pattern), or an explicit record->sample-id table for the supplied export
   base. FF4 work was NOT in this round's list, so it is reported, not fixed.
6. **WP-D (GLM) residuals** — see its own WP-D progress log in this file.

### Measured traps recorded this round (do not re-learn)

* spcplay FULL-MIX renders prepend exactly 0.5 s (16000 samples at 32 kHz) of digital silence; `-s` solo
  renders do not. This is why the WP-J oracle comparisons looked 0.49 s early until the pre-roll was removed.
* `snes_spc_route_audit` takes DECIMAL track numbers: `64+n` is the track-forensics dump for track n;
  `0x40+n` parses as `atoi("0x40...")=0`.
* After any core source change, RELINK the audit tool before an A/B: the first WP-I A/B ran the stale binary
  and still read the old pitch.
* A ramp's midpoint is not its endpoint: the WP-E1 "0.4x" and WP-I "flat" reads were both mid-flight samples
  of long glides/sweeps, and each took a fresh measurement to dislodge.
* Synthetic `.spc` images (the ROM sound-effect routes) are zero-filled outside what the caller writes, so any
  DSP-block-derived field must default rather than read the zeros (the MVOL/silent-SFX trap).
* Oracle channel numbers are not our track numbers: map them by RMS-envelope cross-correlation before any
  same-instant comparison.

