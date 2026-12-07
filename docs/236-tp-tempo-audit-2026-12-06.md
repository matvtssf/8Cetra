# 236 — Twilight Princess tempo audit: `field_link_day.bms`'s intro tempos (2026-12-06)

**The owner's report:** *"please audit and fix tempo issues in twilight princess. field_link_day.bms's intro tempos
are off"*

The audit covers the whole 168-document Twilight Princess corpus (`Z2SoundSeqs.arc`, the user's
`scratch/tp-howl` extraction) and the fix is one rule in one place: **the tempo map is the sequence's default
path — the one that takes no conditional branch.** Everything below is measured on this machine; the "before"
numbers come from the binary the owner runs (`dist\8Cetra\8Cetra.exe`, 2026-12-04) and the "after" numbers from
`build-ui\ui\akseq-qt.exe` built from this change.

## 236.1 The failing window first (AGENTS.md §15.1)

The window is the first 3.5 s. `--gc-set <tree> --gc-song 71 --export-hub`, reading `timing.tempo_map`:

| | before (shipped `dist\8Cetra\8Cetra.exe`) | after (this change) |
|---|---|---|
| tempo points | **47** | **8** |
| tick 0 | **100 BPM** | **145 BPM** |
| tick 240 | 146 BPM | — |
| tick 1012 | 143 BPM | 143 BPM |
| ticks 2880 / 3360 / 3600 | 80 / 200 / 146 BPM | — |
| points past the song's length (20,209 ticks) | **32** (ticks 35,572..55,372) | **0** |
| loop | 1972..20212 | 1972..20212 (unchanged) |
| notes / tracks | 1760 / 16 | 1760 / 16 (unchanged) |

The document's own first tempo command is `E0 00 91` = **145 BPM**; the old map played the first 240 ticks at
100 BPM (0.83 s) instead of 145 (0.25 s), then 146, and it carried a 200 BPM spike at tick 3360 and an 80 BPM
one at 2880 — a position handler's transition tempos, not the song's. At 120 ticks per beat the intro's 1012
ticks are 3.49 s at 145 BPM and the loop (18,240 ticks at 143) is 63.8 s.

## 236.2 What the document is (measured, not assumed)

`field_link_day.bms` is a **position-dispatch** sequence — the dynamic overworld music. `[V]` walking it:

* The **root track is a conductor**, not music: `C1 00 00 0C A1` (open track 0), `D8 62 00 78` (timebase 120
  ticks/beat), then a linear run of labelled positions with a tempo and a wait each —
  `POS_INTRO` (`E0 00 91` = 145, wait 1012), `E0 00 8F` = 143, wait 960, `POS_A1` (143, wait 3840), `POS_A2`
  (1920), `POS_A3` (3840), `POS_A4` (960), `POS_A5` (3840), `POS_A6` (3840), then `C7 00 00 5D` — the loop
  back-edge to `POS_A1` at tick **20212**. Every position length is a whole number of 480-tick bars except the
  intro (1972 = 4 bars + 52 ticks).
* **Every position polls a port and may jump to a handler**: `D0 09 00` (read port), `DA 03 .. ..`, `C4 01 00 07 F5`
  (conditional call), `DA 03 .. ..`, `C8 01 <addr>` (conditional jump). The handlers are
  `POS_F1` @0x5A2 (tempo **100**, wait 2880, tempo **80**), `POS_G1` @0x5BD (tempo **200**, wait 240, tempo
  **146**, wait 960, `D8 01 00 0D`, jump back to `POS_A1`), `POS_D1` @0x5E0 (143), `POS_E1` @0x733 and
  `POS_E2` @0x790 (a 13-step ritardando 144 → 142 → 140 → … → 99 → 108 → **200**), plus 0x27D / 0x221 / 0x4DE /
  0x47C / 0x540. **46 of the document's 54 tempo commands sit in those handlers.**
* `-----jmpSEQ-----` @0x7F5 is the conditional-call target: it restarts track 0 at 0x81D, which reads the
  position and opens tracks 0..15 at addresses from a **per-position table** (`DC 0E 05 00 0A 61 00` +
  `91 40 C1 <track> <reg>` — a register-masked `openTrack`). The walker cannot resolve a register address, so
  those 16 opens are recorded and not walked; the 16 **unmasked** opens in track 0's default body @0xCA1 are
  the arrangement we decode (1760 notes, the position the game starts in).
* The engine plays **one** path through that dispatcher. The static walker (docs/194 §194.9) takes **both**
  sides of every condition it cannot evaluate, so all 46 handler tempos land on the conductor's clock — each
  at the tick of whichever conditional jump reached it first in the depth-first walk.

## 236.3 The defect, and why it is not a tempo-law problem

The tempo **law** is unchanged and is not what was wrong: `0xE0 <s16>` is BPM, one tick is
`60 / (BPM × ticksPerQuarter)` seconds (docs/194 §194.3/§194.8; the corpus's 0xE0 operands are 20..500, almost
all 50..200). The defect was **which commands reach the map**:

1. `gc_import.cpp` built the map from **every** `0xE0` command the walker recorded, into a
   `std::map<tick, bpm>`, so a handler's tempo at a tick it never plays at **overwrote** the song's own
   (last writer wins, in *walk* order — arbitrary).
2. That is why tick 0 read 100 (the walk visited `POS_F1` after the intro), tick 240 read 146, and 32 points
   sat past the end of the song.

## 236.4 The fix

* **`gc_bms.h` / `gc_bms.cpp`** — every decoded command and note now carries `conditional`: TRUE when the
  segment holding it was entered through a `0xC4`/`0xC8` **target**. An `openTrack` child inherits its opener's
  flag; a `0xC3` call and a `0xC7` jump are walked inline and inherit it; a conditional branch target is
  marked. The fallthrough after a conditional jump stays on the opener's path — it is what plays when the
  condition is false.
* **`gc_import.h` / `gc_import.cpp`** — the map is now `projectTempoMap(sequence)`, the one home of the rule:
  take the `0xE0` commands with `conditional == false`; **inside one tick the last command still wins**, which
  is the engine's own order (19 TP documents state two or three tempos back to back at tick 0 — `d_lv02` 89 →
  130, `demo10` 500 → 76, `e_dg01` 88 → 70 → 84 — and the later one is the effective one). Branch tempos are
  counted, never projected, and the import report names them (count, tick range, BPM range).
* **Fallback, so nothing is invented:** a document whose default path states *no* tempo keeps the branch
  tempos (the pre-fix behaviour) and the report says so in a WARNING. No document in the TP corpus needs it.
* A register-masked `0xE0` whose value is a literal now also lands in `GcBmsSequence::tempos` (it already
  reached the command list); one whose value comes from a register occupies one byte and cannot be resolved.

## 236.5 The corpus audit (168 documents, all decode)

| measured | count |
|---|---|
| documents that decode | 168 / 168 (108,028 notes, unchanged) |
| documents with a tempo command on a **conditional branch** | **1** — `field_link_day.bms`, 46 of its 54 |
| documents whose tempo map changes with this fix | **1** (`field_link_day.bms`) |
| documents with two or three tempos at the **same tick** | 19 — all at tick 0, all sequential in the root, all unchanged |
| documents with a **register-masked** tempo command | 0 |
| documents with notes on a conditional-branch segment | 14 (named in each import report; see §236.7) |
| documents with any byte offset walked more than once | 106 (pre-existing; see §236.7) |
| documents with a tempo point past their last note | 12 (two of them — `staff_roll01/02` — are tempo-only conductors with no notes, which the import refuses) |

## 236.6 Verification

* `tests/gc_codec.cpp` — `checkTempoProjection()` (always runs): a synthetic document whose fallthrough states
  145 BPM at tick 0 and 143 at tick 240 while a conditional jump's target states 100 at tick 240 and 200 at
  tick 480. The old rule projects `{0:145, 240:100, 480:200}`; the map must be `{0:145, 240:143}`, the branch
  tempos must be counted (2) with their tick/BPM range, the branch-only document must fall back, and a
  document with no tempo must still map 120 BPM at tick 0.
* `tests/gc_codec.cpp` — corpus gates (fixture-gated): **46** conditional-branch tempo commands, all in
  `field_link_day.bms`; and that document's imported map is exactly the 8 default-path points, opens at 145,
  is 143 everywhere else, ends at tick 16372 inside the loop, still projects 1760 notes, and names the dropped
  tempos in its report.
* **Non-vacuity, measured:** with the rule deliberately broken (`if (!command.conditional || true)`) the same
  binary fails 9 of the new checks — `the tempo map holds the 2 default-path points (measured 3)`,
  `field_link_day's tempo map holds its 8 default-path points (measured 47)`,
  `field_link_day opens at the intro's own 145 BPM (not a position handler's 100)`, and the rest.
* **A/B against the pre-change tree:** with my five files reverted (`git checkout --` on exactly those paths,
  backups kept) the fixture run fails the **same three** checks it fails with the change — "every planned note
  names an instrument", "every planned TP note resolves to a sample through the GC engine", "notes after the
  last note-off get a sounding length (d_lv07 tail chord)". They are caused by this fixture tree holding only
  2 of the ~90 `Z2BgmWave_*.aw` archives (the import reports hundreds of "wave … is not present in its
  archive; the region is dropped"), **not** by this change. The corpus section was already red on this tree.
* `gc_driver`, `gc_engine`, `gc_bake_roundtrip`: all pass (exit 0).
* **The shipping path, both binaries:** `dist\8Cetra\8Cetra.exe` (before) vs `build-ui\ui\akseq-qt.exe` (after)
  with the same `--gc-set … --gc-song 71 --export-hub` command; the table in §236.1 is those two files.

## 236.7 What this does not claim, and what is still open

* **Which branch the game takes is not knowable from the sequence.** The projection is the path that takes no
  conditional branch; a game-driven position change would sound that handler's tempo instead (100/80 for
  `POS_F1`, 200/146 for `POS_G1`, the ritardando for `POS_E1/E2`). The report says so on every such document.
* **Notes on a conditional branch are unchanged and now named.** 14 documents carry them — `bajobattle.bms`
  2377 of 5844, `e_dekutoad.bms` 575 of 2162, `boomboss.bms` 161 of 1092, `e_fireman` 5, `e_ganon04` 3,
  `e_goma01` 3, `e_hg02` 3, `e_tn` 3, `e_variant` 5, `e_zant` 3, `magnegoron` 5, `sumo` 5, `e_common` 2,
  `e_bossbaba02` 7 — and each import now says how many and that the decoder cannot say whether the game plays
  them. Dropping them is **not** safe without evaluating the conditions (a document whose music lives only in a
  branch would lose all of it), so it is named, not changed.
* **The register-masked `openTrack` table is still not walked**, so `field_link_day.bms` plays its starting
  position's arrangement only (1760 notes). That is the same path the tempo map now describes.
* **106 documents have some byte offset walked more than once** (code reached by fallthrough from two
  segments, or a call target that is also a branch target). It duplicates commands and notes; it is a
  pre-existing walker issue, untouched here, and it does not affect the tempo map (no tempo offset in the
  corpus is walked both on and off a conditional branch).
* **The canonical/display model's 16-bit AKAO period still saturates at 121.93 BPM at 120 ppq** (docs/219), so
  the import report now says "8 tempo point(s) exceed what a 16-bit AKAO period can state" for this song
  (145/143 BPM). Playback reads the hub and is unaffected; that clamp is the documented open item, not this
  round's.
* **No reference recording of this song is in the workspace**, so 145 → 143 BPM is the document's own command
  read through the measured law, not an onset match against the game. The law itself is unchanged by this fix.
