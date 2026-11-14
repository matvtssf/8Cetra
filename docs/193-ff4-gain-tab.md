# 193 — FF4 GAIN is PER INSTRUMENT: the readout decision (no per-note GAIN tab)

**Status:** decided and shipped in this round (2026-11-13). Per-note GAIN editing was implemented, rejected by the
owner before it was committed, and removed; what shipped is a per-instrument GAIN readout. This document records
why the rejected shape was wrong, so a later round does not rebuild it.
**Trigger (user request):** *"For the FF4 driver, since everything uses gain, can we get a gain tab and controls for
it?"* → *"an effects tab I mean"*.
**Owner's correction (the decision of record, quoted verbatim):** *"I just feel like it's redundant having the gain
node per note, I feel like the gain is per instrument and not per note, is that correct? I just don't want to lock
this in if it's not right..."* — and then, on the corrected options: *"Per-instrument GAIN readout only (no rack
tab)"*.

---

## 1. What the FF4 driver actually does with GAIN

Two documents measured this on hardware and by disassembly, and both are the source here: **docs/45** (the GAIN
law and all 22 instrument calibrations, Mesen 2 MCP) and **docs/27** (the volume envelopes and the driver's
commands).

1. **Note-on writes a per-voice GAIN byte that belongs to the INSTRUMENT.** `$0C56`–`$0C6D` writes
   `SRCN ← $02C1+x`, `ADSR1 ← $FF` (instant attack), `ADSR2 ← $E0` (infinite 100% sustain), then
   `GAIN ← $02E1+x`. The value in `$02E1+x` is the instrument's canonical GAIN exponential-decrease rate:
   docs/45 §3 measured all 22 — strings/harp **3**, guit/piano/cuica **17**, flute/dbass/crash **13**, bpianostr
   **10**, and the other instruments **0** (a HOLD, not a slow decay). There is no ADSR decay in the music: all
   audible decay is GAIN or the `$DC` software program.
2. **Note-off is a fixed driver release**: `$0925`–`$0934` writes `GAIN ← $B1` (rate 17) and clears `ADSR1`, a
   −60 dB declick tail (docs/45 §4.3). The song can override the per-voice rate with **`0xDD GainRelease <rate>`**
   — a per-track table lookup (`$18C0`), i.e. a persistent per-track state that can appear anywhere in the stream.
3. **The `$DC` software program** (`$1D00` → `$F900+`) is per-track state, re-armed at every note-on; it steps
   volume levels and, when it ends (`0x00`), the driver clears `ADSR1` so the voice continues on GAIN.

**What the decoder records per note is the RESULT, not a setting.** `SongDecoder::recordNoteEnvelope`
(`core/src/codec/snes/akao_snes_v1.cpp`) computes how far the GAIN exponential has fallen by the end of each note
(rate × the note's own remaining span after the `$DC` program), and stores it as
`Sequence::driverExpressionDecays` (`tick`, `from`, `to`, `length`). The Player applies those cues and the hub
projects them as per-note envelope lanes (docs/189 §189.21). This is derived data. It is also approximate: the
decoder's rate comes from the captured snapshot's per-voice `$02E1` byte (or a later `$DD`), not from a
per-instrument lookup at each ProgramChange, because **the routine that initialises `$02E1` has never been located**
(docs/27 §2 "What is NOT yet established" and §5 item 2).

## 2. The rejected shape, and why it was wrong

An effect-rack **GAIN tab** was built with one node per recorded decay, per-note `DECAY TO` editing, and a
`TRACK GAIN` control. The owner rejected it mid-round, correctly:

* **It implied an authorable per-note envelope.** Drawing/editing a node per note says the envelope can be authored
  per note, which the format cannot express: a note's decay is its instrument's GAIN rate applied over its own
  length. There is no per-note GAIN command.
* **A second visual pass made it worse, not better.** Moving the curve to the left pane kept the per-note rail,
  which still advertised a control the driver does not have.
* **The per-instrument GAIN rate cannot be a control either, in the current build.** The measured rates are
  FIXED CALIBRATION DATA for FF4's sound bank. Since the ROM routine that loads the initial `$02E1` values is
  unlocated (docs/27), no song setting can author it and no writer can re-emit an edited value per instrument.
  A knob over it would be an editor that changes nothing the cartridge or an exported `.spc` would hear.

So **no per-note GAIN lane, no per-note GAIN editing, and no per-instrument GAIN knob**. The per-note
implementation was removed before commit; the only reason it is mentioned is that a review of the tree once saw it
(another agent's commit swept `ui/shell.cpp` mid-work; that code was removed again in the same change that landed
this document — see §5).

## 3. What shipped instead: a truthful per-instrument GAIN readout

| Piece | Where | What it does |
|---|---|---|
| `AkaoArticulation::gainRate` (`0xFF` = unknown) | `core/include/akseq/play/akao_bank.h` | the FF4 bank row carries the instrument's measured rate; `0` is the real HOLD value, so unknown is `0xFF` |
| `ff4InstrumentGainRate(int id)` | `core/src/play/akao_bank.cpp` | docs/45 §3's 22 measured rates; the switch groups match `ff4InstrumentAdsrFields`' groups, and a test pins that they cannot drift |
| `ff4GainRateChipLawSilenceMs(rate)` | same | the −60 dB time the readout quotes, computed by `chip::snes::gainDecayToSilenceMs` — **the same law the codec's decay model uses**, so the interface and the audio cannot quote different numbers; infinity for the HOLD |
| `buildFf4Bank` fills the field | `core/src/play/akao_bank.cpp` | `articulation.gainRate = ff4InstrumentGainRate(instrument.id)` for the ROM/snapshot instrument build |
| the readout itself | `ui/instrument_panel.cpp` (`gainReadoutText`, `updateGainReadout`, `gain="%43"` in `summary()`) | one sentence under the instrument's NAME/SOURCE fields: `GAIN rate 17 · exponential decay · -60 dB about 2.65 s (fixed per instrument)`; `GAIN rate 0 · HOLD ...` for a hold; hidden for every bank whose rows do not carry a rate. It is a label, deliberately not a control |
| locale | `locales/en.txt`, `locales/ja.txt` | `instrument.gain.readout`, `instrument.gain.hold`, `instrument.gain.tooltip` |

**Two measured tables exist for the GAIN law and the readout quotes the chip-law one.** docs/45 §2 records measured
slopes and −60 dB times (rate 17 ≈ 0.95 s), while `chip::snes::gainDecayToSilenceMs` computes the theoretical
256-period law (rate 17 ≈ 2.65 s) and is what the codec's own decay model uses. The readout deliberately quotes
the CHIP LAW (named as such in the tooltip and in `ff4GainRateChipLawSilenceMs`'s comment), because a readout that
disagreed with the audio the app renders would be the worse defect. docs/45 §2 remains the hardware measurement of
record for the rate classification.

## 4. Named limits

* **A lone `.spc` bank carries no readout.** `buildFf4SpcBankForImport` builds rows from the snapshot's DIR slots,
  whose sample names are not the cartridge's 1..22 instrument ids, so the measured table cannot be attached without
  guessing. The readout therefore shows for the ROM/snapshot instrument build and stays hidden for a snapshot-only
  bank. A future round could map DIR slots to sample ids through the song's own `0xDB` operands and the `$FF40`
  tuning page, but that is a new measurement, not this one.
* **The per-instrument rate is not editable and not exported**, for the reason in §2 (the `$02E1` loader is
  unlocated). If that loader is located, this becomes a real, exportable model field — that is the correct next
  step for anyone who wants controls.
* **No hardware measurement was made this round.** The rates and the law are docs/45's earlier measurements; this
  round only carries them into the model and the interface and pins them in a test.
* **The rejected per-note code is gone.** It exists nowhere in this commit's tree (see §5).

## 5. Verification (measured in this round)

| # | Check | State |
|---|---|---|
| 1 | `akseq_core` + `akseq-qt` build; zero warnings in `ui/` (`/W4 /permissive- /WX`) | **MEASURED — clean** (locale generator: 2101 keys, en and ja complete) |
| 2 | fixture-free test of the 22 rates, the readout↔ADSR grouping agreement, and the chip-law times | **MEASURED — `conversion_table` 718 checks, 0 failures**, section `[8]` PASS |
| 3 | the readout is on screen for a real FF4 instrument bank | **MEASURED — `scratch/shots/ff4-instrument-gain.png`**: the FF4 ROM Prologue's Instruments tab, strings selected, shows `GAIN RATE 3 · EXPONENTIAL DECAY · -60 DB ABOUT 70.74 S (FIXED PER INSTRUMENT)` under the fields; `--selftest-ui`'s pane line carries `gain="GAIN rate 3 · ..."`; the other 21 rows were spot-checked by the test |
| 4 | `--ui-strings` resolves in both languages, with the new keys | **MEASURED — `ui strings: 344 of 344 resolved PASS` in en and ja** after the new keys; every key is reached (the readout uses all three) |
| 5 | the full test list | **MEASURED — full `ctest` 251/252**; the only red is the long-documented pre-existing `driver_fit` (docs/175 item 5), and six `n64_*` tests report SKIPPED (not run). This change adds no red |
| 6 | the packaged binary, not only the development tree (AGENTS §5) | **MEASURED** — `tools/package_dist.ps1 -BuildDir build-ui` produced `dist\8Cetra-3f8af687-win64.zip` (SHA256 `1A48B273A00716F05A31403982FEEA0A83F27B6EBE6288F593FA7B6A607C9469`) and `dist\8Cetra\8Cetra.exe`; the PACKAGED exe was run on the same FF4 ROM fixture: its `--selftest-ui` pane line carries the same `gain="GAIN rate 3 · ..."` sentence, its Instruments screenshot (`scratch/shots/packaged-ff4-instrument-gain.png`) is byte-identical to the dev-tree one, and its `--ui-strings` reports 344/344 PASS in en and ja |

**Tree note.** While this round was in progress, another agent's commit (`51483910`, the Song List preview work)
swept the in-progress `ui/shell.cpp` hunks of the rejected GAIN tab into HEAD while the headers stayed uncommitted.
The change that lands this document removes those hunks from `ui/shell.cpp` again (they are the only part of that
commit this round touches); that is recorded here rather than left as a mystery in the file's history.

## 6. Files this round

`core/include/akseq/play/akao_bank.h` (the field + three declarations), `core/src/play/akao_bank.cpp` (the rates,
the chip-law forwarder, the builder fill), `ui/instrument_panel.h` / `ui/instrument_panel.cpp` (the readout label,
its selection/tab/retranslate wiring, `summary()`'s `gain=` readback), `locales/en.txt` / `locales/ja.txt` (three
keys each), `tests/conversion_table.cpp` (section `[8]`), plus this document, `docs/README.md`'s row and
`docs/STATE.md`.
