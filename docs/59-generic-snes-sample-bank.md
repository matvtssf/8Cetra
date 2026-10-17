# 59. The sample bank of a game this build has no library for

**Written 2026-10-16.** The user's request, verbatim:

> *"we removed the gates that stopped non FF music from being loaded, and non-FF music does load, but we have
> an issue where the samples don't import. We need to add a function where if a game is imported but there's
> no instrument.json for it, that it should just replace the sample and the instrument libraries with its own
> samples and make instruments from it automatically."*

and the limit accepted in the same conversation:

> *"We can keep the convert / apply mapping modal, but we just won't be able to auto-detect instruments because
> unknown games won't have instrument.jsons. In those instances, just list the samples like they are in the
> samples/instruments and keep the destination samples listed so users can manually assign if the wish"*

and the explicit constraint afterwards:

> *"so just to be clear, you're not actually autogenerating instrument.jsons for CT are you? I'd prefer people
> be able to export their own"*

**Nothing this round does writes any file.** The auto bank exists in memory for the imported song; the only
way an `instruments.json` appears is the existing Export/Save path (`exportManifest`), driven by the user.

---

## 1. What was actually broken

Commit `053fd24` removed the game-identity gates, so a V4 image that is not FF6 — the fixture in this tree is
`FF6SNES/Chrono Trigger (USA).sfc` — lists its songs and decodes them. What it could not do was sound like
itself: `buildFf6BankForImport` refuses by name ("the song is not one of the 77 in the ROM table, and the
program map is PER SONG"), so the import fell back to the FF7 bank. Measured before this change on CT song 0:

```
snes-bank: FF6 bank: the song is not one of the 77 in the ROM table ...
snes import: soundbank REPLACED with the source game's own bank
snes import: bank in use: FF7 sample bank, 99 articulation(s)
trackName track 1 name=Sine Wave Mid shows=Sine Wave Mid
```

The second and third lines contradict each other, and every track row carries FF7 program 0's name.

## 2. What an unknown game's image does carry: a packed BRR record bank

Nintendo's AKAO-era encoders store a game's whole sample bank as a run of records:

```
u16 LE  payload length in bytes (always a whole number of 9-byte BRR blocks)
bytes   that many BRR blocks; the LAST one carries the END flag
```

A run is self-delimiting, so the bank is found by **structure** and not by any per-game offset. Calibrated
against the three cartridges this tree already knows (`scratch/generic_bank/calib2.py`):

| image | records recovered | reference |
|---|---|---|
| FF4 (`Final Fantasy IV (Japan).sfc`) | **22** | the cartridge's 22 instruments |
| FF6 (`Final Fantasy VI (Japan).sfc`) | **63** | docs/49 §2.1: exactly 63 per-song records in the chain |
| FF5 (`Final Fantasy V (Japan).sfc`) | 33 | FF5's own 40-row library (it also has a separate SFX chain framed differently, which is why this is not 40) |
| Chrono Trigger (`Chrono Trigger (USA).sfc`) | **62**, one region `0x7730D..0xA8ACC` | all 62 decode to loud PCM |

The scan's rules are measured decisions, not preferences (`core/src/codec/snes/snes_brr_bank.cpp`):

* A record is valid when its u16 length is a non-zero multiple of 9 with room for two blocks, the END flag is
  set on the **last** block and on **no earlier** block. An earlier draft also demanded shift <= 12 and lost
  real samples (FF6 lost two, CT lost four, all using shift 13, which the S-DSP treats as 12) — every 4-bit
  shift field is legal, so that filter is gone.
* **A run is a chain of adjacent records** — the discriminator that makes the scan usable, since a lone
  length-looking u16 occurs everywhere in a 4 MiB image. Runs shorter than 3 records are discarded.
* Runs within 16 KiB are one region, and every valid record **inside** the region is kept; the largest region
  by payload bytes wins. Measured, this is what makes FF6's interrupted chain and CT's four shift-13 records
  come out whole.
* Fewer than four samples is a refusal, not a bank.

## 3. What the builder does — and deliberately does not do

`akseq::play::buildSnesAutoBankForImport` transcodes each extracted sample to PSX SPU-ADPCM with the same
helpers the per-game builders use:

* one-shots are encoded at the cartridge's 32000 Hz and the rate offset is folded into `unityKey` /
  `fineTuneCents` (FF6's and FF5's measured rule; no resampling at all);
* looped samples whose loop point the image records (`$5D` directory, `.spc` route) use it; looped samples
  whose loop point is **not** in the record get a start **chosen** by a seam search in the sustained latter
  part of the sample, and the report counts those rows. The BRR loop flag cannot supply it: FF4's own loop
  table gives +27 and +369 bytes where every block carries the flag, and CT's looped records set it on every
  block too;
* loops are solved exactly onto the 28-sample grid where the geometry allows (`planExactLoop`, with the
  period measured by `measureLoopPeriodSource`), and snapped with a cents correction only as a fallback;
* **one articulation per sample, named `Sample NN`** — literally what the sample is;
* the AKAO family's neutral `$FF/$E0` envelope (FF4's note-on pair; FF6's cartridge carries the same pair as
  its per-program default at ROM `0x05203A`);
* **no program -> sample map**, `programMapIsPerSong = true`. The operand of `$DC ProgramChange` is an SRCN
  whose meaning the game's loader builds at run time — docs/49 §14.5ao measured that this assignment is not in
  FF6's cartridge in five encodings, and a foreign game offers this build no snapshot. A guessed map presented
  as the game's would be the failure shape the sibling builders exist to prevent.

The instrument list and the sample list follow automatically: `InstrumentPanel::setBank` rebuilds its model
from the loaded bank's articulation count and names, so both panes show the game's own samples. Measured with
`AKSEQ_INSTRUMENT_LIST_DUMP=1` on CT: `instrument list: 62 row(s), names from the loaded bank`, rows
`000 Sample 01` … `061 Sample 62`.

## 4. The `.spc` route, and why its directory cannot be taken at face value

A `.spc` holds ARAM plus the DSP's 128 registers, so the sample directory is in the file: `$5D` (`DIR`) names
its page, each entry a `(start, loop)` pair. Two measured problems with a naive 256-entry walk of this tree's
FF5 snapshots (`scratch/generic_bank/ff5_chain*.py`):

* **the slots a game does not use are not zeroed.** FF5's driver writes 42 entries; reading all 256 walked 210
  "successfully", most landing in the echo ring, and produced **37** instruments where the song loads 18.
* **the echo ring is not sample data.** Register `$6D` (`ESA`) names its page; any entry whose stream would run
  into that region is rejected.

The anchor is the same idea as the cartridge route's run: the loader copies samples back to back, so one
sample's end is the next sample's start. Only the longest packed chain is taken, entries that begin inside an
accepted sample (a second loop view of the same bytes) are skipped rather than treated as a break. Measured:
the chain reproduces the loaded set — **18** samples for `101 Ahead on our Way`, 10 for
`218 The Silent Beyond` — where the unfiltered walk gave 37. A game whose loader does not pack contiguously
yields only the packed part; the report says how many were found.

This matters for a bare FF5 `.spc` opened without a cartridge: the per-game FF5 builder needs the ROM, so the
auto bank is now what plays (18 articulations, honouring the snapshot's own loop points) instead of FF7's.

## 5. Where the shell uses it

`snesBankForImport` (anonymous namespace in `ui/shell.cpp`) asks the per-game builder first and falls back to
the auto builder. Three call sites now share **one** bank, built once and used for the modal preview and the
load, because two builders are two chances to disagree about which recording a row is:

* the FF6/V4 ROM path (a foreign V4 image, where the per-game builder refuses);
* the FF4 path (same fallback for an unrecognised V1 image);
* the `.spc` path (`openSpcBytes`) — a foreign or bare snapshot.

Further shell changes:

* **a foreign image plays its own samples by default.** There is no curated FF7 mapping for it, so
  `replaceSnesBank_` starts true and the modal's own buttons still override it;
* the mapping modal is unchanged: left column = the song's programs labelled with the sample their audition
  actually plays (`#121 Sample 07`), right column = the FF7 catalogue, for manual assignment;
* the transport label says what is playing — `game sample bank (auto, 62 articulations)` — not "FF6 sample
  bank";
* `pushTrackInstrumentNames` now names a row through `AkaoBank::articulationForProgram` (the same resolution
  the Player uses) instead of requiring an explicit `programMap` entry, so an auto bank's own names reach the
  track rows instead of falling through to "Sine Wave Mid";
* the `--shot-dialog map` screenshot path builds the same bank the import builds, so the photograph is of the
  real modal.

## 6. Verification

* `build-ui` (Ninja + MSVC), zero warnings.
* **ctest: 85 of 85 pass**, including the new `snes_auto_bank` (33 checks). Its fixture-free half writes a
  synthetic cartridge and a synthetic `.spc` whose contents it knows and asserts the extractor finds exactly
  those, refuses a lone decoy record, and (for the snapshot) takes the loop points from the directory rather
  than choosing them; the fixture half pins FF4 = 22, FF6 = 63, CT = 62, FF5 snapshot = 18, and the CT auto
  bank's playable shape (>= 55 articulations, every start inside its own section, every row named
  `Sample NN`, no program map, deterministic program resolution).
* every `--selftest-*` flag exits 0 with the fixture it needs; `--locale en --ui-strings` and
  `--locale ja --ui-strings` both resolve 64 of 64 (124 differing lines).
* CLI, final binary: CT song 0 → `bank in use: game sample bank (auto, 62 articulations)`, track rows
  `Sample 01`, 251,568 bytes of SPU-ADPCM; FF5 `.spc` → 18 articulations; FF4 song 1 → 22 articulations and
  `strings`; FF6 song 0 → 71 articulations and `harp` (no regressions).
* CT `--export-psf`: `bank spliced: 62 record(s) at image +0x156000, 251568 sample byte(s)` — inside the
  host's 483,216-byte sample section.
* the mapping modal photographed (`scratch/shots/map.png`): `#249 Sample 02` on the left, the FF7 catalogue on
  the right.

## 7. What is not claimed, and the open edges

* **The program -> sample assignment is not the game's.** A foreign image's program numbers are SRCNs whose
  meaning is runtime state; the player's `program % articulationCount()` rule applies. Songs will play the
  right *collection* of timbres with a wrong assignment until the user maps them by hand, which the modal is
  for.
* One set of envelope and one default unity key, for the same reason (per-instrument envelope and tuning words
  are runtime tables). The mapping modal's transpose column is the user's correction.
* Loop starts on the cartridge route are chosen, not read. The report counts them.
* A non-contiguously packed `.spc` bank yields only its packed part; a V4 image with more than one packed
  audio block yields the largest.
* The decoder itself for a foreign V4 image is the FF6 one; on this tree's CT fixture many discovered headers
  decode to zero notes (song 0, a header in the `0x3F83B` region, decodes 4 tracks / 1416 notes). That is the
  next round's question, not this one's; the samples are imported regardless.
