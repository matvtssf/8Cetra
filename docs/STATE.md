# STATE — where 8Cetra is right now

**The first sections of this file are the current state** (through "Where the audit stands"); everything from
"Where the output-driver round stands (started 2026-10-18)" down is a dated round log kept as evidence.
Long-form history lives in `docs/` and `docs/archive/`; the closed 2026-10-17 audit programme is
`docs/audits/07-fix-status.md`, and today's workspace record is
`docs/audits/09-workspace-cleanup-audit-2026-10-25.md` §12. If a document disagrees with this file about what is
current, this file wins; if it disagrees about a measurement, the measurement's own document wins.

Snapshot: **2026-11-05** (`git log` is authoritative for the commit). **v0.8.5 is tagged** (tag `v0.8.5` =
`1aca4f6`; notes `docs/releases/0.8.5.md`; archive `8Cetra-0.8.5-win64.zip`, sha256 `faaa8355…8e3e`; 50
commits since v0.8.4): **MIDI import 2.0** (analyse the file, offer the
optimisations, use each driver's own vibrato/pitch-slide/loop commands, per-source-track patches and inferred
slur, SF2 as a sound library; the reported silent-import and notes-cut-short defects fixed), the **`.8CT`
project file v1** with its optional `HUB0` hub chunk, the **neutral hub's H2** adapters/planner/fidelity
ledger, **"One Open"**, the **Score view** fixes, VU meters during a Song List preview, bundled fonts, and the
editor defect rounds. The GitHub release and its assets are **not published** (the publishing session had no
token); the tag and the verified package exist, and docs/146 records how to publish it. **v0.8.1 is released**
(tag `v0.8.1` =
`c404398`; notes `docs/releases/0.8.1.md`; artifacts in `dist/`; GitHub release published 2026-10-28 with the
zip, its `.sha256` and `files.json`). It carries **125 commits since v0.8.0**: the bilingual EN/JA audit, the
FF4 / Chrono Trigger / N-SPC / FF5 / FF6 sound-effect rounds, the Score tab, PlayStation disc images, and an
update dialog that renders the release's changelog as markdown. **v0.8.2 is released on 2026-10-28** (tag
`v0.8.2` = `86ecd3f`; notes `docs/releases/0.8.2.md`; archive
`8Cetra-0.8.2-win64.zip`, sha256 `7d8eddc3…cc95`): the PS2 VU strip's second row, Letter-ratio score pages with
a page indicator, and the Score view's Print button. **v0.8.3 was released and then WITHDRAWN the same day**
(GitHub release and tag `v0.8.3` deleted at the owner's request; record in `docs/releases/0.8.3.md`): its page
kept the Letter ratio but the SHEET grew to the tallest system — the owner measured *"more like 8 1/2 x 20"* —
and it added an in-app print preview modal, which the owner did not want (*"Windows 11 has a built in print
preview I wanted"*). **v0.8.4 replaces it (2026-10-28; tag `v0.8.4` = `f62e9da`, notes
`docs/releases/0.8.4.md`, archive `8Cetra-0.8.4-win64.zip`, sha256 `5cc08bd6…8961`)**: `fitContentToPage()`
draws the whole score through one uniform content scale so every sheet is exactly US Letter (a 16-part FF7
score is a miniature page at `scale=0.553`, a 2-3 staff song at `1.000`), and the Print button bakes the sheets
to a PDF and opens it in the system PDF viewer, whose preview and print path are the real ones;
`--score-print-pdf` verifies every page is 612 x 792 pt (8.5 x 11 in). The 2026-10-17 audit-fix programme is
**closed out**. The owner's instruction of 2026-10-25: **all feature rounds are closed — bug squashing only**
(the owner's 2026-11-03 orders for the MIDI import 2.0, `.8CT` and hub rounds superseded it for those rounds).

**The update feed is the PUBLIC repository's latest release, and this repository is private (the owner's choice
on 2026-10-28), so a shipped build's automatic check stays dormant** — the path is verified with
`--update-source` (docs/146); it starts working when the repository is made public. The release body is the
version's own `docs/releases/<version>.md` and the offer dialog shows it verbatim (markdown, 120 KB cap,
`AKSEQ_SHOT_NOTES_END` for the scroll-to-end capture).

Closed before the release: **SD2** (docs/133) and the **SuzukiSnes** family SD3/SMRPG (docs/134) land and play
(native `sd2`/`sd3`/`smrpg` writers remain Phase-C stubs, so those games never default to ff7), and
**FFX / PS2-SPU2** is executed (docs/144; round section at the end of this file). Nothing below is a work plan.

## 0.8.1 — N-SPC audit round (2026-10-25; released 2026-10-28)

The user's N-SPC audit list (ActRaiser 1/2, Super Mario World, Super Mario All-Stars) is measured and fixed;
the full account is `docs/132-nsnes-input-output.md` **§9.8**, with every fix pinned by one of the six N-SPC
gates (`ninspc_decode_audit`, `ninspc_convert_audit`, `ninspc_lanes_audit`, `ninspc_smw_rom_audit`,
`ninspc_vibrato_audit` and the original five). Headlines, each hardware-measured with Mesen 2 as the oracle:
the **section-length law** was max-over-tracks instead of first-track-END, so songs ran 2–4x long and
repeated material ("sequences repeating themselves") — SMW Title 20304/1415 → **4968/662** (VGMTrans
per-track identical), ActRaiser Opening 7776/1224 → **6240/1208**; the **S-DSP echo register map** in the
decoder was wrong (EDL/EFB/EVOL read from the wrong registers) and the bridge sent echo per-track instead
of per-voice EON, masked EFB's sign and force-enabled on `$F8` — Opening now matches the captured registers
(EON `$7F`, EDL 2, EFB **-90**, EVOL 48); **pitch slides** `$F9/$F1/$F2` lost their delay and target law
(Opening had zero audible bend); **`$F4` tuning** was 24x too deep (Sky Palast's +3.9 cents played +93.75;
the user's "detune far too deep"); the **vibrato/tremolo LFO** was FF7's shape at the wrong delay/rate —
the measured S-DSP law now renders Fillmoa at 5.47 Hz / 77 cents vs hardware 5.46 Hz / 75.6 cents;
**SMW's samples** were a 768-byte truncated bank from a mis-offset copy and the wrong instrument-table
block — now 20 DIR / 28 440 BRR bytes byte-identical to the fixtures, bank 134 articulations / 252 240 bytes;
**SMW's song batches** were guessed by decode-acceptance, so 14/36 songs used the wrong upload batch;
**Super Mario All-Stars** now loads and plays through a new content-anchored reader + `NinSpcProfile::Smas`
(**95 songs listed, 92 decode with 92/92 cartridge-vs-rip parity**, 3 named `$FF` captures + 4 no-song
captures excluded by name); **SFX tempo** was the composer default the hardware SFX-gates — ActRaiser effects
now play at the driver's own MEASURED tick (**7.96 ms/unit = 157.04 BPM**, the live-gameplay median; a music-only scene reads 8.60 ms and the old 147.06 is superseded) and SMW effects state their engine tempo `$38`
(**136.72 BPM**), with the Song Info card showing the played rate ("why don't SFX show tempos?");
and the **driver-aware effect rack/Song Info** drop FF7's Crossfade and show the N-SPC echo card, Volume tab
and real loop markers. Music fidelity remains the user's own later audit by their instruction; named limits
(SMW loop-length hardware capture, FIR-index substitution, three All-Stars `$FF` captures, All-Stars SFX,
Suzuki's unmeasured pitch/echo policy) are
listed in §9.8.8.

## Unreleased — 0.8.1 (N-SPC follow-up: drums, fade direction, crash pitch, echo on ROM, 2026-10-25/26)

The user's post-package reports are fixed and pinned by `ninspc_convert_audit` [8]–[11] plus the decode
audit's percussion pins (`docs/132` **§9.8.9**, maintained since the audit round):
**ActRaiser 1 ROM channel-7 drums** played the trumpet because the percussion base is the song's own `$FA`
(the snapshot ARAM read was 0 in the cartridge route; now taken from the first `$FA`, `$CA`→row 17 /
`$CB`→row 18 on both routes); the **`$spc` crash octave** was the driver's 0x24 pitch class (48+slot
Standard / 36+slot Earlier, was 60+slot); the **ActRaiser 2 fade-in** was an expression fade from 127
(loud→quiet) where the hardware ramps the volume cell 22→60 (quiet→loud); the **crash cymbal's tuning** now
uses the driver's own pitch register `P=((pitchWord*$0217)>>8)` — Opening's crash row measures −15.16
semitones against the hardware `$06A9` relation (−15.17), previously natural rate (15 semitones sharp);
**SMW Star Road's hi-hat** plays its own 6-byte drum records (SRCN 6 / ADSR `$0E,$6A` / `$8C,$E0` — the
Mesen capture's exact drum-voice registers) instead of melodic row 1's glockenspiel, with the melodic table
bounded to its real 19 rows and the hi-hat pair 3.00 semitones apart matching hardware `$0EA1`/`$0C4E`; a
GAIN-mode rate-0 slot is a full-level hold with an instant attack (the SMW drum render peak 4 → 1161).
**Echo on the ROM route** is verified equal to the `.spc` route at the Player's echo unit
(`snesEcho[present,enabled,steps=74280,audible=65113,volume=48]` on both); the ROM report's "reverb cues:
none" line counts source `$C2` events and is not the Player's echo. Verified: zero-warning Release build,
**ctest 184/184**, `tools/selftests_all.ps1` **16/16**, all eleven N-SPC/effect gates green. **Still open:**
the ActRaiser SFX fixed tempo (measured ≈2.2× faster than the music tick — ≈4.8 ms/unit — but the absolute
timer-period read is not yet trustworthy, so the constant is unchanged and §9.8.9 says so).

**Song List preview (same follow-up, §9.8.9 items 7-9).** Two user reports were one path: the preview's
sandbox Player never applied the source's S-DSP law, so N-SPC rows auditioned with the PlayStation
defaults — **no echo** (the preview target predicate answered `None` for the `NinSpcSpc700` family) and
**standalone SFX at 126.95 BPM** (the preview did not set the bridge's `fixedTempoPeriod`, unlike the
open path's 157.04). Both are fixed in `previewSpcBytesCore`, which now calls the same
`applySourcePitchPolicy` the open path uses and takes a `standaloneSfx` flag from both cartridge call
sites; `--selftest-songlist-preview` pins them (ActRaiser rows report
`snesEcho[present,enabled,...,audible=54810,volume=48]`; an ActRaiser effect row reports
**bpm 157.04 = expected**; the constant moved to the live-gameplay measured tick). The emitted oracle `.spc` images are now BOOTABLE too — the container
header had PC=0 (silent in Mesen); the builder writes the fixture-measured execution state (PC `$0400`,
SP `$CF`) and `ninspc_actr_sfx` pins it.

## Unreleased — 0.8.1 (bilingual audit round, 2026-10-25)

`core/include/akseq/version.h` is bumped to **0.8.1**; the changelog entry is `docs/releases/0.8.1.md`
(publish with `tools/publish_release.ps1 -NotesFile docs/releases/0.8.1.md` once committed). A full EN/JA
localization audit fixed the **Song Info pane**, the **Driver Status / driver-change modals**, the **automation
lane labels / rack tabs / Add Effect names** and the rest of the UI text that bypassed the catalog (details:
`docs/21-locale-audit.md` Part III, including §20's effect-name follow-up). Catalogue: **1,713 → 1,853 keys**,
en/ja identical. New: the driver-status list is an **editable document** (`docs/driver-status.md`, shipped
beside `8Cetra.exe`; `package_dist.ps1` fails if it is missing). Verified: full Release build zero warnings,
**ctest 175/175**, `--ui-strings` **261/261** in `en` and `ja`, Japanese screenshots looked at (Song Info pane,
Driver Status, Open modal, Add Effect, automation lanes, rack). Still English by decision: preset names,
opcode/hex/notation tokens, the `ADSR` acronym, and diagnostic output.

## Released — 0.8.0 (2026-10-25)

Tag `v0.8.0` = commit `bd9cc1b`; release notes `docs/releases/0.8.0.md`. Artifacts: the portable folder
`dist/8Cetra/` (the app is `8Cetra.exe`, renamed from `akseq-qt.exe`) and `dist/8Cetra-0.8.0-win64.zip` +
`.sha256`; the dev package is `dist/8Cetra-bd9cc1b-win64.zip`. The binary is **unsigned** (one SmartScreen
warning) and there is **no installer** (portable folder). **Caveat:** `tools/package_dist.ps1` prunes every
older `8Cetra-*.zip`, including the release asset — copy it out before the next packaging run (audit 09
§3.1). Self-update: docs/146. Test registration at this snapshot: **173** in `build-ui` (`ctest -N`; a static
registration count, not a ctest run — `nes_volume`/`nes_notes` SKIP while `FF123NES/` is absent, and a skip is
not a pass).

Build-tree names other than `build-ui` in the log below (`build-lead`, `build-ctdrv`, `build-crash`,
`build-verify`, `build-mcp`, `build-check`) were session trees deleted on 2026-10-25 (audit 09 §12) — history,
not paths to use.

## What the product is

8Cetra is a sequencer and sound-driver tool for Squaresoft console music: PlayStation AKAO/PSF (FF7–FF9),
Super Famicom AKAO V1/V3/V4/V5 (FF4–FF6), and NES drivers (FF1–FF3). The **8 is an octave mark**, not a
version. AKAO is the format it reads.

## Where the code lives

| Path | What it is |
|---|---|
| `core/` | Portable engine: PSF container, AKAO decoders/encoder, playback, editing model, chip layer |
| `app/audio/` | The WASAPI audio backend. Added by the top-level `CMakeLists.txt`, deliberately not by a shell |
| `ui/` | The Qt 6 shell — **the application** (`build-ui/ui/akseq-qt.exe`, one Theme, one way to build it) |
| `tests/`, `tools/` | ctest suite, gates, diagnostics and packaging |
| `legacy/win32-shell/` | The retired Win32 shell. Reference only, not built by default (audit UI-26) |
| `docs/audits/` | The 2026-10 audit reports plus `07-fix-status.md`, the running fix tracker |
| `docs/archive/` | Historical round logs, plans and resumes. Reference, not current state |

## Build and verify (canonical)

```
. .\tools\devshell.ps1                     # cl/cmake/ninja/ctest on PATH; never vcvars .bat or .cmd
cmake --build build-ui --parallel           # Release/Ninja, AKSEQ_FIXTURE_DIR=FF7PSF
ctest --test-dir build-ui --output-on-failure -j 4
pwsh -NoProfile -File tools\selftests_all.ps1 -BuildDir build-ui
pwsh -NoProfile -File tools\verify_both.ps1 # Release + Debug, both must build and pass
pwsh -NoProfile -File tools\package_dist.ps1 -BuildDir build-ui
```

Screenshots: `akseq-qt.exe --screenshot <path> --exit-after <ms>`. Never launch through a `.cmd`, never set
`QT_QPA_PLATFORM=offscreen` (no `qoffscreen.dll` in the deployed kit), and never kill a running `akseq-qt` to
unlock the link — report the `LNK1104` instead (AGENTS.md §7, §9).

## Where the audit stands

`git log` is authoritative for commits; `docs/audits/09-workspace-cleanup-audit-2026-10-25.md` §12 for the
workspace record. `07-fix-status.md` is the closed-out tracker for the 2026-10-17 audit round — every count in
it is that round's. As of this snapshot:

- Core findings: **all closed** (CORE-01…20; CORE-11's generated table now lives behind one data `.cpp`).
- UI: every finding closed, **UI-04's off-thread half included** (`f48db1c`) — the key-off render no longer
  holds the audio mutex.
- Tests/tools/build: the verification-honesty findings, packaging order, Qt-kit guard and repo hazards are
  closed; the remaining items are LOW/hygiene or deletion-only.
- Cleanup executed twice — 2026-10-17 (~5.6 GB) and **2026-10-25 (audit 09: +11.41 GiB free; repo 14,928.8 MiB
  / 41,237 files; one build tree; zero linked worktrees; zero junctions under `scratch/`)**. `scratch/` is
  retained as evidence (~13.1 GiB) but is pruned by class — do not cite a scratch path as durable; audit 09
  §12 records exactly what was removed.

## Where the output-driver round stands (started 2026-10-18)

The user's request: enable FF8/FF9 **output** drivers, start using the dynamic channel-priority output system,
make the VU meters show which dynamic channels are engaged, map converted effects to the target driver's
vocabulary, and keep input/output drivers modular so third parties can add their own (GBA, PSX FF5/6, FFOrigins,
DS FF3/4). `docs/83` is the design of record; `docs/84` is the third-party driver guide.

Landed so far (commits `a342219`, `ef37b6b`):

- the plugin contract (`core/include/akseq/driver/`): InputDriver/OutputDriver, registry with duplicate-id
  refusal, FF8/FF9/FF7 input adapters over the tested importers, the FF7 output adapter;
- `PlayerOptions::allocation` + the `VoiceStatus`/`voiceOfTrack`/`dynamicDrops` getters the meters read;
- the VU strip's dynamic-engagement display (track number per voice in dynamic mode, accent for a relocated
  voice, mapping/drops tooltip), fed from Playback/Player, with OneToOne rendering unchanged;
- `onDriverChange` applies the session driver's allocation policy and reloads the open Player;
- `psfinfo --ff9-extract-base` (the user's own 0xF0000 driver prefix, so the FF9 writer can compose a
  self-contained file around it);
- the Export dialog's output-driver selector over `driver::outputDrivers()` and the dispatch in `exportPsfTo`.

The round is IMPLEMENTED AND VERIFIED (docs/85 is the verification companion). Commits: the plugin contract
and adapters (`a342219`), the VU/driver-policy shell work (`ef37b6b`), the FF8/FF9 effect map + encoder +
output drivers (`e8bb0eb`), the dynamic channel-priority allocator with its 205-check test (`53cc82a`), and the
export path end to end (`5057798`: `driver::writePsf`, the Export dialog's output-driver selector, the
`--output-driver`/`--driver-base` headless seam, and the measured timing fix in the V3.x writer).
`config/driver.h` marks FF8 and FF9 `Current` in both directions.

Not in this round: dynamic `.dll` plugin loading, a richer interchange model, FF8/FF9 instrument key-split
rebuild on export (converted songs export one articulation per program), drum-kit translation for native FF7
sources, and carrying `FE 10/11/1D/1E` through the FF9 importer (the Player's reserved-voice cursor is
implemented and app-wired; the importer drops those ops today, so a retail FF9 song cannot exercise it
end-to-end yet — scheduled as its own follow-up).

## The output-target correction (2026-10-18, after using that build)

The user's correction, and `docs/86` is its record: **"We don't have FF9 output yet, we need that"**, every
game's driver set must target its own output target when one exists (FF8 song -> FF8 output, FF7 song -> FF7
output; FF1–6 have no writer yet, so the **lowest target ff7**), and an FF8/FF9 output session must use the
dynamic channel priority in the hardware VU meter **"keeping the tracks"**.

What was wrong, measured: the Song List's output-driver list was a literal `{"ff7", "ff8"}` whose selection
had no caller (so FF9 was absent and nothing it offered applied); the session target never followed the loaded
game (an FF9 song played as static FF7, `mask=0x000F80`); FF8/FF9 imports still merged >24 tracks into 24 even
though those drivers allocate voices dynamically; and FF9 export demanded a driver base even when the loaded
document was itself an FF9 PSF.

What now holds: `driver::outputTargetForSource` is the one rule (own writer, else the first-registered lowest
target ff7); every load path (`openSong`, `openSpc`, `openNesSong`, both `openSnesSong` branches, `newSong`)
resolves and applies the target before building the Player, and the PSF export default follows it; the Song
List combo lists every registered `Current` writer (FF9 included), shows FF8/FF9 documents' own driver, and
suggests the row's game's target — a user move is the only thing treated as an override; `kMaxModelTracks = 32`
lets a dynamic target keep every FF8/FF9 part (the Player runs 24 voices in `LowestPriority`, clamps in
`OneToOne`), and the importers take the target's ceiling and merge only for static targets; FF8/FF9 export uses
the loaded document (or the psflib beside it) as the driver base. A manual FF7 target on a kept-track song
warns (`status.target.tracksNotHeld`) instead of losing tracks silently. The mapping modal is the
**translation controller** (the user, 2026-10-18: "whether you want to use FF5 on FF7, or later on it'll be
used to downgrade FF9 to FF5"): it opens only for a cross-system load, so FF8→FF8 and FF9→FF9 no longer ask
(nothing to translate); cross-system loads to FF7 still open it, and translations to a V3 writer wait for
that target's instrument catalogue (the user's "later on"). `--selftest-ui` records the decision.

Verified on the packaged build: FF9 default is `source=ff9 target=ff9 session=ff9 allocation=lowest player=lowest
PASS` with a staggered hardware mask, and `--export-psf` with **no flags** writes a self-contained FF9 PSF that
re-imports as the same 22 tracks / 1804 notes; FF8 102 keeps 26 tracks (bank "26 channels, 26 programs") and
export/re-import preserves 26 tracks / 901 notes; FF9 416 keeps its 27 non-empty tracks (was 24); FF7 stays
`OneToOne` with the static mask; FF5/FF4/NES sessions report `currentDriver=ff7`. New checks: player 244,
plugin_registry 54, ff8_import 283, ff9_import 2424 — all green; `selftests_all` 10/10; `--ui-strings` 65/65 in
`en` and `ja`; zero warnings. `docs/86` has the commands, screenshots and the honest limits.

## The FF4/FF5/FF6 SPC output round (2026-10-18, after the output-target correction)

The user's request: enable FF4/FF5/FF6 as output drivers whose exported `.spc` files **follow the unedited
driver**; bake FF4's missing ADSR/slur features into GAIN; keep the editor able to use 24 channels while
DISPLAYING the SNES limits (red VU 9–24, red/yellow ARAM past 60 of 64 KiB); rename Reverb to Echo in both
locales; support SNES echo in place of reverb with source credits; and warn+offer consolidation on export
of a >8-track song. `docs/87` is the design and verification record.

Landed and verified:

- **Output drivers**: `ff4` (SNES V1), `ff5` (V3), `ff6` (V4) registered through the plugin contract, each
  writing a complete `.spc` whose driver, tables, sample bank and PC/register state come from the user's own
  unedited snapshot (`codec::snes::exportSnesSpc`, `SpcSnapshot`); the shell resolves the base from the loaded
  snapshot, `--driver-base`, or a picker, and writes `.spc` bytes directly (no PSF wrapping). The encoders
  invert `docs/24`/`docs/44`/`docs/49` with `docs/77` as the effect chart; FF4 bakes release→`$DD` and
  decay→the measured `$DC`/GAIN engagement (docs/45), counting what cannot be represented.
- **Gates**: `ff4_spc_export` 220 checks, `ff5_spc_export` 455 (opt-in corpus 67/67 songs note-identical),
  `ff6_spc_export` 73 (38 of 71 fixture songs fit their snapshot region; 33 refuse with byte counts),
  `spc_output_driver` 46 (the three drivers through their registry interface), `snes_echo` 67,
  `track_consolidate` 42. Full suite **109/109** in `build-lead`; each encoder owner's tree also 107/107.
- **Shipped-path measurement**: an FF5 song exported with no flags writes a 65,920-byte `.spc` and re-opens
  as the same 8 tracks / 1,600 notes; a 13-track FF7 song aimed at the FF5 writer with an explicit base
  writes 8 tracks and reports "5 track(s) dropped"; the console's own echo, DSP block, driver bytes and
  sample bank are byte-identical to the base (asserted per driver).
- **UI**: VU channels 9–24 red under an 8-channel target, ARAM `used / 64 KiB` with the used figure and
  percentage red over the budget and yellow from 60 KiB, the export warning modal with a default-off
  consolidate option, and the "Reverb"→"Echo" rename in `en` and `ja` (loc_catalog 5,726/0; `--ui-strings`
  65/65 in both). Screenshots looked at: `docs/images/ff5-target-hardware-limits.png`, `docs/images/snes-export-limit-modal.png`, `docs/images/echo-preset-en.png` / `echo-preset-ja.png` (the per-workstream captures live in the gitignored `scratch/shots/`).
- **Echo**: the Player runs an S-DSP echo (8-tap FIR, EDL/EFB/EVOL/FLG, per-voice EON from the existing send
  bus) instead of the PS1 reverb whenever the model carries `Sequence::snesEcho`; PS1 playback is pinned
  byte-identical by the existing reverb tests. Exported DSP blocks are written only from snapshot-derived
  state — corpus defaults keep the base's measured block and say so. About credits nocash fullsnes + the
  SNESdev S-DSP register documentation and Mesen 2 as the measurement oracle; no code was transcribed.
- **Pre-existing defects fixed on the way**: `probeFf5Spc` claimed FF4 snapshots as FF5 (the `.spc` open
  route decoded an FF4 file into 256 invented notes — now discriminated by the V3 driver image, measured
  0/5888 vs ~5,800/5888); the shared `noPanLine()` helper's claim that SNES AKAO has no pan was false (all
  three drivers carry pan); `--selftest-ui` had been failing on the effect rack since the markers tab landed
  (count 2→3 fixed).

Not in this round, named: `.spc` IMPORT for FF4/FF6 (their output therefore needs the user's snapshot
chosen at export); emulator playback verification (structural/re-import only); FF6's 33/71 corpus fit;
the xid6 trailer; cross-system (FF7→SNES) sample-slot fidelity.

**Corrections after the user's review (2026-10-18; docs/87 §7).** (1) The mapping modal no longer opens for
a same-system import on ANY driver: FF8/FF9 already skipped (docs/86's translation controller), and the SNES
modal now uses the same predicate (`snesImportNeedsInstrumentMapping`), so FF4→ff4, FF5→ff5 and FF6→ff6 ask
zero times — headless lines `spc-mapping:`/`snes-mapping: skipped: FF5 -> FF5 needs no translation (PASS)` —
while a forced cross-system target still asks exactly once (`--selftest-snes-modal` rewritten and passing on
the FF4 and FF6 ROMs). (2) The FF5 preview sandbox's echo was wired but SILENT and is fixed: the synthesised
FF5 snapshot wrote EDL/EVOL/EON/EFB but left the FIR registers zeroed, so the echo unit ran every step and
reported `audible=0`; the identity FIR is now written, `--selftest-songlist-preview` asserts every SNES
preview's echo is present, enabled AND audible (FF4/FF5/FF6 all `audible≈58-61k` of 64k steps) and covers all
four preview branches, and the FF5 ROM route's echo provenance is retagged so an export keeps the user's own
snapshot DSP block instead of a synthesised filter. Full ctest 110/110, selftest bar 10/10.

**The driver-fidelity round (2026-10-18, second review; docs/88, commit `a43f566`).** The user's report that the
sequencer was "acting like a PlayStation driver rather than a Super Nintendo driver" had a concrete cause: the
FF4/FF5/FF6 rows in `config/driver.h` carried `ChannelAllocation::LowestPriority`, so SNES music was allocated
across the PSX engine's 24 voices. They are now `OneToOne` (`--selftest-ui`: `allocation=lowest player=lowest`
→ `allocation=onetoone player=onetoone`). The S-DSP's 8-voice ceiling is scoped to native SNES documents after
a measured correction: clamping a converted 16-track FF7 song to eight tracks silenced it (103 Mako Reactor
keys notes only on tracks 10/13/14/15 in its opening), and the user's earlier rule was that >8-channel songs
still play in the editor with 9-24 red — measured masks: native FF6 `0x0000E0`, converted FF7 under ff5
`0x004200` inside the red band. Landed in the same round: `reverbToEcho` per game (154 checks), the
`bakeForTargetDriver` contract with FF4/FF5/FF6 rules (drums as sequences, FF4 ADSR→GAIN/release, slur→pitch,
legato dropped, tremolo→volume; 66/62/56 checks) wired into loaded playback and preview
(`bake[...baked=yes slurToPitch=18...]`, target echo audible, peak 5073), the target-bank mapping modal with
"Import from input" (FF4 bank listed, 22→23 articulations, program map resolves), supplied export bases so the
user is never asked for a `.spc` (FF7 → ff4/ff5/ff6 each writes 65,920 bytes with no base flag, report names
"base supplied by 8Cetra"), the VU leaking-pixel fix (3,648 → 0 off-cell px), the Export modal's SPC label and
one-Save-As flow, a ROM's own writer as its default target (`cf9b870`), and FF7→FF6 looped songs (88/90 FF7
corpus). The FF4 tremolo bake also had a runaway loop (index reset each pass grew the event vector without
bound — the likely cause of the machine's page-file blow-ups); fixed and covered by the 66-check FF4 bake test.
Verified: zero-warning build, ctest **115/115**, selftests **10/10**, `--ui-strings` 73/73 en+ja. Evidence and
screenshots in docs/88 §7. Still named as limits: the imported-sample BRR/ARAM half of "Import from input", a
target bank needs the target game's data (supplied bases cover it), and converted songs keep editor width
rather than an 8-voice clamp.

## Verification bar

AGENTS.md §7 is the contract: zero warnings in `ui/`, every ctest listed by `ctest -N` green (every `gate_`
green), every `--selftest-*` exits 0, `--ui-strings` resolves in `en` and `ja`, one build tree, no stray
processes. A skipped gate is not a passing gate.

**Second pass on the driver-fidelity report (2026-10-18, same evening; docs/88 §9).** Strict 8-voice SNES
playback now keeps the music: songs with more tracks than the target's voices are folded onto eight channels
for PLAYBACK with `consolidateTracks` (editor tracks untouched, 9-24 red), so the sequencer sounds like the
driver instead of going silent (measured 104 Anxious Heart: 15->8, 276 notes kept/10 dropped; preview and loaded
playback report `voices=8` + target echo audible). The crash this exposed was a real heap-use-after-free found
by an ASan build: `InstrumentPanel` kept a raw `AkaoBank*` across a bank-changing `Playback::load`; both load
sites now re-point it immediately. A manual driver change during a preview rebuilds the sandbox in place
(ff7 reverb -> ff5's own echo, asserted by a new selftest line). SNES imports with a different SNES target skip
the legacy FF7 modal and offer the TARGET-BANK modal after the import (FF6 music + ff4 target: mapped FF4 bank,
bake `adsr=113 releaseKept=15 slurToPitch=16 legatoDropped=42`; FF7 + ff4 target-bank PASS). The Export modal's
SPC-injection UI is removed (no driver-base row, no OK gate; one Save As, supplied base used silently).
`FF7 999 Unused` was measured as the conversion fixture: exported to all three writers at 65,920 bytes, the
ff4 bake reporting `drums=125` once the target bank is bound. The outstanding driver-fit gate now exists:
`tests/driver_fit.cpp` bakes 999 Unused for ff4/ff5/ff6, fails if a baked model retains any opcode that
target's rule file cannot express, and now carries the end-to-end round trip (bake -> fold to eight voices ->
encode into 8Cetra's supplied snapshot -> decode with that driver's decoder): every model note is found after
re-import (all three 563/563 notes) and the exported echo is the driver's own (EDL 5; EFB 0x46 FF4, 0x64
FF5/FF6). The FF5/FF6 drum gap is closed as far as the supplied snapshots allow: the auto bank builder now
names each row it extracts from a supplied FF5/FF6 snapshot from the game's own sample library
(`tools/make_snes_sample_names.py` embeds the tracked manifests; `kFf5SlotMap`/`kFf6SlotMap` do the join), so
FF5's supplied bank exposes 10 named percussion rows and FF6's 9, and the bake writes `drums=125` for all three
targets; the 36 hits beyond those rows (the source kit has 12 records) are counted unmapped by name. The same
naming makes the mapping modal's OUTPUT column speak the game's vocabulary for FF5/FF6. Bar after the pass:
zero-warning build, ctest 116/116 (includes driver_fit), selftests 10/10, ui-strings en+ja. Named limits: the
36 hits beyond each supplied bank's percussion rows stay unmapped without changing the supplied sample set;
automatic headless target-bank binding remains off after it stalled even without the import gesture
(interactive Change/load offer remains); imported-sample BRR transcode into the exported ARAM is still staged;
no emulator launched.

## 2026-10-19 report (999 demo + Final Battle re-export; docs/88 §10, commit 852732c)

**Two fixes. (1) The SNES export path did not bake a foreign model for the target (playback did), so a converted FF7 999 export lost its drums; OutputRequest::sourceDriverId + baking in ncodeSnesSnapshot (with a target bank built from the supplied snapshot when the caller's bank has no percussion rows) makes ff4/ff5/ff6 exports report aked the model ... 125 drum hit(s) as notes and write them into the 65,920-byte .spc; driver_fit gates the writer path. (2) The FF4 writer refused songs larger than the supplied base's 4,080-byte song region (out of memory after a few edits); it now fills that region and spills track streams into free ARAM spans computed from the base's own DSP directory and BRR END flags, leaving every sample/driver byte identical - new fixture-free test f4_free_space proves a long song exports with 13 samples byte-identical and 1,440 notes re-decoding. Open: bug 2 (FF7->FF4 Convert performing an arrangement) needs the observable named by the user; the ARAM pane's 96KiB reading on an FF4 import is the PSX-ADPCM playback bank, not the writer, and should quote the song's original BRR bytes next. Full-tree packaging was blocked by another agent's in-flight hex-viewer files in the shared tree; this commit was verified in a clean worktree at HEAD.

## The MML tab's hex viewer (2026-10-19, docs/89)

The user's request: a hex viewer "to see the details of an SPC or PSF", in the MML tab, showing "real time
changes", and explaining any byte in the SPC/PSF/ROM when clicked. Landed as `core/hexdoc` (regions, per-byte
notes and per-track timelines for the AKAO program image, PSF container, SPC snapshot incl. FF5/FF4 ARAM events
and all 128 S-DSP registers, iNES and SNES ROMs) plus `ui/hex_view` (`HexPane`: source selector, follow
playhead, custom-painted grid, explanation page). The shell offers each loaded document's own bytes (sequence
image only when the model IS that image's sequence; the PSF/SPC/ROM bytes kept by the load paths; an FF5 ROM's
synthesised snapshot and its cartridge). Layout is the user's steer: **MML text left column, hex viewer right
column, explanation below the grid** ("put the hex viewer on the RIGHT now the bottom ... it makes no sense to
put two thin views of text vertically, it leaves too much open space on the right side"). Real time = rebuild on
load and on every edit (`refreshModelViewsForEdit`), live spans from `spansAtTick` at the transport poll,
forward-only follow; a click on an event byte also seeks there. The explanation page is localized in `en` and
`ja` through **558 `hexdoc.*` catalog keys** (the user's "please don't forget the jp locale for the explanations
page"), with English output byte-identical (verified by hash across 24 documents) and identifiers — mnemonics,
register names, hex, note names — left as identifiers.

Measured: zero-warning build; `hex_document` **346/346** checks (incl. a Japanese section); `loc_catalog`
**9800/9800**; ctest **121/121**; `selftests_all` **11/11** (the new `selftest-hex` row included);
`--ui-strings` 73/73 in `en` and `ja`; ASan `--selftest-hex` exit 0, no report. The final suite/screenshot/
package evidence was taken from a **clean worktree at the feature commit** because the shared main tree carried
another workstream's in-flight edits (and an earlier rebuild hit `LNK1104` on the user's running app); the
package is `dist\8Cetra-540f304-win64.zip` (sha 32C39BF7…), promoted into `dist\8Cetra`, and the promoted
`8Cetra.exe --selftest-hex` exits 0 with PASS, with a packaged Japanese-explanation screenshot reviewed.

A separate finding, NOT fixed here: with `mcpActive=1` in the cwd-local `akseq-settings.txt`, akseq-qt finishes
its work and then exits `0xC0000409` at shutdown (an in-app-MCP shutdown issue; an older package reproduces it);
verification runs used a clean working directory. Recorded in docs/89 §4.1 / §7.3 for the MCP workstream.


Defects fixed on the way: (1) a **pre-existing heap-use-after-free** (docs/89 §7.1): `InstrumentPanel` keeps a
raw `AkaoBank*`, and the edit paths (`applyModelChange`, undo, redo) rebuilt the Player without re-pointing it,
so the next load read freed memory — ASan found it while diagnosing an apparent crash in `--selftest-hex`;
`syncInstrumentPanelBank()` now runs after every Player rebuild, the rule the load paths and `onDriverChange`
already followed. (2) The MML text and hex documents were stale after transpose/undo/redo (those paths skip
`refreshFromModel`), making "real time changes" a claim; `refreshModelViewsForEdit` refreshes exactly the two
model views. (3) A note byte's explanation showed the generic fallback instead of the note rule, and spelled
notes an octave above the piano roll's own `key/12 - 1`; both fixed and pinned by checks.

Limits: FF4 `.spc` note bytes carry no ARAM address in that decoder (commands/tables only); SNES/NES ROMs get
container/header explanations, not per-note ones; a converted song offers no sequence-image source; the PSF
program is zlib-compressed (the sequence image is the decoded view); live spans exist only for the sequence
image; the pane does not edit.



## The Convert path: FF7 samples through FF4/FF5/FF6, and the SPC sample manifest (2026-10-19, docs/90)

The user's scenario 1, reported from the shipped build: an FF7 song opened in FF4's driver "opens up in the
sequencer … but when playing, all I can hear are FF4 samples", the Export modal says "Music system: FF7"
while in FF4 mode, and the exported .spc plays "FF4 samples, with a jumble incorrect sequence stream";
the same for FF5 and FF6. Six measured causes, all fixed:

1. **Convert Original was read and ignored on PS1→SNES** — the mapping accept path always applied the
   target-bank mapping, so the button did exactly what Arrange to Driver did. Convert now keeps the SOURCE
   bank, and Arrange still maps onto the target game's palette.
2. **No PS1→BRR transcode existed.** play::encodeBrr (new: 9-byte S-DSP blocks, closed-loop predictor
   search; measured sine SNR 55.71 dB, real PSX pipeline 55.45 dB) plus play::transcodePs1SamplesToBrr
   now decode the used samples from PSX ADPCM, resample 44.1→32 kHz and write BRR into the target
   snapshot's free ARAM and directory; every other slot in the target's window is zeroed. The used set for
   999 Unused: 9 programs → 9 samples, 42,528 PSX bytes → 30,465 BRR bytes (FF4 slots 64..72, 7 zeroed;
   FF5/FF6 8..16, 25/26 zeroed).
3. **The export's program operands were not the converted manifest's** (128 below 0x40 — resident boot
   samples, the user's "jumble"). The transcode returns model-program → target-slot and the writers emit
   it; the re-decode is exact on all three writers (551 → 551 notes).
4. **The Export modal's Music-system row named the source document.** It now derives from the same combo
   the export dispatches on and retitles with the writer ("Final Fantasy IV" in FF4 mode).
5. **The FF6 writer emitted cross-track $F6 loop destinations** (pre-existing, found by the round-trip
   check): a sequence-global 0xEE Jump target was resolved through the global label table into another
   track's bytes, measured 633 re-decoded notes against the 551 played (track 7: 1 vs 69). FF6 can only
   express an in-track back-edge, so such a jump is written as the track's own loop and counted in the
   report. 	ests/ff6_spc_export now gates the per-track note counts of non-counted-loop tracks.
6. **The GAIN/ADSR conversion tables were duplicated three times.** They are one matrix header now
   (core/include/akseq/codec/snes/snes_conversion_table.h, consumed by all three drivers and the FF4
   bake); the refactor caught a 14-entry transcription bug in the moved decay table and full-table pins
   now guard it.

Playback: the source bank is augmented with the song's twelve drum-kit records as named rows
(play::buildSongDrumBank; bake drums=161 drumUnmapped=0 on 999), then akedForTargetDriver applies the
target's rules — FF4 GAIN envelopes through the matrix — and the Player plays FF7's samples through the
FF4/FF5/FF6 driver. Evidence: --selftest-convert PASS on ff4/ff5/ff6 (bank, exact used-sample manifest,
sequence re-decoded = sequencer); ctest **127/127** (incl. rr_encode, conversion_table,
ps1_sample_transcode); 8Cetra MCP ank="converted ff7 sample bank (ff4 driver)" with the convert report
live; Mesen 2 headless loading the exported .spc with the directory byte-identical and voices sounding on
the exported slots (ff4 slots 64-66, ff5 slot 11). Named limits: FF4's 16-slot window refuses larger
sample sets by count; the FF5 decoder reads the converted drum program one octave low (writer heuristic,
named in the transcode test); the supplied FF6 base snapshot was captured mid-song, so a sustained
emulator voice watch resumes that frozen state (docs/48 §2b) even though the file's directory and all nine
payload starts verify in-emulator; and Arrange to Driver is unchanged.

**Round 2 (2026-10-19, after the user played the exported .spc).** The user's second scenario-1 report ("even
a tiny song doesn't work"; mapping modal has no consolidation option and its previews play the wrong samples;
Track 5 drum samples wrong; export "corrupted samples and jumbled sequence"; why is Output driver listed in
the Export modal) produced six fixes, each verified against `build-ui\akseq-qt.exe` and, for the exported
container, in headless Mesen 2 and VGMTrans v1.3:

1. **Mapping-modal consolidation** (the reported missing option): a checked "Consolidate tracks to 8
   channels" checkbox appears when the song exceeds the target driver's channel budget; both accept
   buttons return the budget and `applyTrackConsolidation` runs the same merge the export warning uses on
   the editing model BEFORE the bank bake/Player load. 999 Unused: 10 -> 8 tracks, 599 notes, export
   re-decodes 599.
2. **Mapping-modal input audition** now plays `loadedSourceBank_` (the FF7 document's own bank), not
   `playback_.sharedBank()` (the target-derived bank): demo lines `bank=source arts=99` for every input row.
3. **Export modal**: the Output-driver combo is gone; the writer is the session's loaded driver and only the
   Music-system row remains (`export modal driver control: absent; writer id "ff4"`).
4. **Drum pitch**: the bake now emits the kit record's `relUnityKey` (carried on the appended row), which is
   what the native Player uses, instead of the articulation's unity key; selftest cross-checks every baked
   drum note against the record key (0 mismatches).
5. **Exported .spc playback (the big one)**: a `.spc` resumes the APU at the captured PC, so the writer's
   replaced bytes were being executed from the base song's mid-song track positions. The FF4 writer now
   points the container's SPC700 PC at the driver's own start-song loader ($1530, located by its bytes and
   guarded by SP/stack checks), which reads the exported $2000 pointers; Mesen: 8/8 live track pointers stay
   inside their own new spans through an 8 s watch (before: 2/8, two tracks ended). It also writes the
   per-slot tuning byte `0x00` at $FF00+operand for the written programs (Mesen +208.3 cents correction on
   voice 5), and translates the model's playback loop to `$E0 0`/`$F0` (the loop was previously dropped).
6. **Consolidated export program carry**: `consolidateTracks` inserts the source track's program change
   before a merged note and restores the destination's program after; VGMTrans then sees the 48 piano notes
   with their own `$DB` (track 0: program 69 then 67 at tick 4032). The ID666 title also stopped being the
   source path (`FF7 999 Unused`).

Evidence: ctest **127/127**; `--selftest-convert` PASS (ff4/ff5/ff6 551->551, consolidation 10->8 and
599->599, checkbox/preview-bank lines); VGMTrans v1.3 (built from the vendored tree; `tools/vgmtrans_check.py`)
on the fixed export: 8 tracks / 551 notes / 1,325 events / 5,758 ticks / 117.19 BPM, per track 68,68,179,50,
92,69,1,24, and 16 SF2 samples (7 resident + 9 converted at slots 0x40..0x48); same-game control 1,640/1,640
note-identical. Named limits: FF5/FF6 start-state/loop parity in progress; absolute per-articulation tuning
needs a transcode seam; model echo needs the driver's zero-page shadows; the FF4 bake's "jump dropped"
diagnostic is pessimistic now the loop is restored; "preview notes on the timeline" was not reproduced.

**Round 2 addendum (same night): FF5/FF6 parity + absolute pitch + the consolidated-export loop.** FF5 and FF6
exported `.spc` files had the same mid-song-resume defect as FF4, and their writers now enter their own
drivers' start-song entries: FF5 **ARAM $0DA8** (header-load loop at +$9F) with the three start-path
zero-page flags forced, FF6 **ARAM $0A3F** (sequence-init at +$84) with dp $C4/dp $C6 start flags forced and
the echo routing left to each track's $D4. FF5 also gained a real V3 loop translation (`$F0 0` + `$F1`, or a
live backward 0xEE) and FF6's V4 `$F6` back-edge was verified. Mesen before/after: FF5 silent with 0/8 voices
mid-state -> 8/8 live pointers inside their spans for ~11 s, voices 4/8, SRCN 10-16 on the transcode slots,
loop wrap; FF6 1/8 then 0/8 pointers and churning ARAM -> 8/8 inside spans, voices 2/8, SRCN 12/14, wrap via
$F6. VGMTrans decodes both: FF5 8/551 notes, FF6 8/552 (counted-loop +1, same as pre-fix). FF4 absolute pitch
was measured and fixed too: driver natural-rate key Kref = 69 (two-note octave measurement 2,435/4,870),
nine used slots' source unities 50.01/39.21/67.09/74.08/39.19/60/72/72/72, hybrid per-slot tuning byte +
resample, bytes written into $FF00+operand, Mesen sounding-pitch error <=4 cents on all nine slots
(artifact scratch/exp_conv_pitch3.spc sha256 E66622CC...37B2C6). Two consolidated-export loop defects found and
fixed: unreachable `$F1` after the closing `$F0` removed, and merged events' byte offsets cleared so the writer
writes `$E0 0` at tick 770 (not tick 0). Named limit: VGMTrans's MIDI of the consolidated export still
measures 647 notes against the sequencer's 599 (extra notes at ticks 5,808-6,334; file correct by our decoder,
non-consolidated export measures 551/551). Final gates on the canonical build: ctest **127/127**,
selftests_all **12/12** (incl. ui-strings en+ja), dist package rebuilt and `dist\8Cetra\8Cetra.exe
--selftest-convert` PASS.

**Round 2 follow-up (same night, consolidated-export loop):** the consolidated VGMTrans mismatch was chased to
its cause with an instrumented VGMTrans build (event trace) and writer diagnostics: a merged source note could
sit at a tick where the destination already has an own tie/rest event, so the FF4 writer (which walks events in
time order) overshot its clock (measured closing `$F0` at tick 6336 instead of 5760). Fixes: merged notes may no
longer start on an own note/tie/rest tick (999: 6 colliding notes dropped, model 593, re-decode 593/593); the
consolidated End tick is clamped to a looping destination's own end; merged-event byte offsets are cleared so
they cannot be read as the loop point. Residual: VGMTrans's consolidated MIDI still reports extra loop-tail
notes (636 vs 593) because a note inside an own REST span still over-advances the writer; the proper fix is to
split the rest around the merged note in the consolidation model (named limit). Added `--consolidate-to N`, the
headless form of the mapping modal's consolidation answer, so `--convert-original --export-psf --report` can
produce and check a consolidated file without clicking; the non-consolidated export is unchanged (sha256
E66622CC…37B2C6, VGMTrans 8 tracks / 551 notes). ctest 128/128 green during this round; packaging blocked
temporarily by another workstream's in-flight ui/effect_rack_view.cpp.


## Chrono Trigger's modified AKAO SNES V4 driver (2026-10-19, docs/94)

The user's request: *"Chrono Trigger's soundtrack (should be supported ... it must be using a weird modified
version of the Akao driver from FF6 ... Please get Chrono Trigger opened. If it's a different version of Akao
driver then we need to add support for it. We'll need to also make an instrument definition for it too but I
will do that later."*

The diagnosis was right: CT is a rearranged AKAO SNES V4. Measured: driver base ROM 0x0724C5 (SPC: ARAM
$0200); note ladder/pitch/command tables at driver-relative +$1BB3/+$1B6D/+$13CC (FF6: +$15D1/+$158F/+$16F9);
the command-length table differs in exactly four opcodes (`$F9` CpuControlledSetValue len 1, `$FA`
CpuControlledJumpV2 len 3, `$FB` PercussionOn, `$FC` PercussionOff, `$FD` VolumeAlt len 1); tempo is timer
`$2A` with a +20/256 operand scale (VGMTrans' AKAOSNES_V4_CT reading, and its 130.21 BPM for operand 130);
the song lives at ARAM $2000/$2024 (immediate `e8 24 8d 20`), not FF6's $1C00/$1C24; the per-slot tuning table
is at ARAM $1F00, found through the driver's instrument loader; and the snapshot's DIR page is the
`PROGRAM == SLOT` sample map (17 loaded samples, slots 0..39 for 102).

Landed (commit `d45efa7`): `Ff6Variant` through the decoder, ROM probe and converter (CT table/meanings/tempo,
percussion state, no FF6 per-song slot table for a CT song); `probeFf6SpcAram` identifies either V4 variant by
table positions+content and locates the song from each driver's immediate; `play::buildSnesSpcSlotBankForImport`
(a slot-keyed bank from the snapshot's own directory, with its per-slot tuning under the project's AKAO SNES
law); `MainWindow::openV4Spc` (the `.spc` route now opens CT and FF6 snapshots with their own samples, and the
report prints `spc-bank:` plus the variant diagnostic); and the FF6 import-note counter now matches the
decoder's exact phrase, because CT's `$FA` tally contains "CpuControlledJump" and made a continuing track look
truncated.

Verified: `--spc "CTSNES\102 Chrono Trigger.spc"` opens 8 tracks / 820 notes / endTick 4656 / 130.21 BPM with
a 17-articulation slot bank tuned from $1F00; VGMTrans v1.3 on the same file measures the same 8 tracks, the
same 820 notes (72/120/53/52/324/79/52/68) and 4656 ticks; the ROM path agrees exactly on song index 24 (its
track region is byte-identical to that snapshot's, 8 tracks / 820 notes / 130.21 BPM). Corpus: 91 of 92 CT
`.spc` decode; the refusal is `999 Ozzie Laugh.spc`, an SFX dump with an empty song region, named as such.
New `tests/ct_snes` (70 checks, fixture-free sections + fixture-gated oracle/ROM/corpus), full ctest
**131/131**, selftests 12/12, ui-strings 73/73 en+ja, zero-warning build, screenshot
`docs/images/ct-spc-opened.png`. Not done, by the user's own plan: the instrument definition (slot names, GM
patches, the percussion table at ARAM $F120) - the bank names rows `Sample <slot>` and flags percussion tracks
`VoiceKind::Percussion` without re-keying them; CT LFOs use the FF6-measured V4 laws (stated in the
conversion diagnostics); no CT `.spc` writer (an FF6-base export refuses by name). The `CTPSX/*.psf` set is a
separate, unrelated fixture problem: its files reference a `ct.psflib` that is not in the folder.

**Package (same night):** `dist\8Cetra-80aac26-win64.zip` (sha256 `E144C629...09D`), a HEAD that
contains the CT commits, promoted into `dist\8Cetra`. The promoted `dist\8Cetra\8Cetra.exe --spc
"CTSNES\102 Chrono Trigger.spc"` re-run reports 8 tracks / 820 notes / 130.21 BPM / the 17-row slot bank
tuned from $1F00 / the CT $FA line; the package's own `--selftest-ui` + `--ui-strings` (en/ja 73/73) pass.
Final gates on the tree: ctest **131/131** (ct_snes included), selftests **12/12**, zero-warning `ui/`
(two pre-existing warnings remain outside it: `akao_track_consolidate.cpp` C4804,
`tests/nes_ff3_diag.cpp` C4456).

## Chrono Trigger's ROM import: recorded samples, recorded loops, real titles (2026-10-20, docs/94)

The user's report: a CT song opened or previewed from `CTSNES/Chrono Trigger (USA).sfc` plays the WRONG
samples, the loops are seam-search guesses instead of the game's, and the Song List shows
`Song NN (ROM 0x...)` placeholders. The `.spc` route for the same music is correct and is the oracle
(`102 Chrono Trigger.spc` and CT ROM song index 24 carry byte-identical track data).

Diagnosis was measured, not assumed: `$DC`'s operand is the S-DSP SRCN slot, the cartridge holds the sample
BYTES but not the loader state that says which slot each sat in, and the generic auto bank ordered rows by
ROM address (`program % 62`), so program 33 played address-order row 33; the packed records carry the loop
flag, not the point, so 30 loop starts had to be CHOSEN; no per-slot tuning words; no resident PWM slot;
and `ff6ListSongs` fell back to `ff6DiscoveredTitle` because the V4 cartridge names no songs.

Landed as four commits (`c565389`, `4e72307`, `5d50cfb`, `f991f97`; the refactor first so the two routes
share one transcode):
* `tools/make_ct_rom_slot_map.py` regenerates, from the cartridge + the 92 snapshots, the per-song plan
  (`ct_rom_slot_map_generated.h`: 95 plans / **1252** slot rows) and the titles
  (`ct_rom_song_titles_generated.h`: 82 real, unique titles; 13 honest placeholders). Census: 95 headers,
  82 songs, 90 pairs (89 byte-identical + song 50/`314 Last Battle.spc` pointer-relocated, delta 0x8015),
  tuning table `$1F00` in 92/92, PWM resident 92/92, 7 cartridge-absent rows (songs
  1/11/17/21/23/39/75), 9 stale one-block entries dropped by the shared import floor. Every row is
  sha256-cross-checked against `CTSNES/sample_library.json` and against each snapshot's `slotsBySong`;
  both headers are stamped by `tools/check_generated_provenance.py` (`--check` covers 10 headers now).
* `play::buildSnesRomSlotBankForImport(rom, songIndex)`: PROGRAM == SLOT from the plan, recorded loops kept
  (`keepLoopStart`), the snapshot's tuning word applied, rows named like the `.spc` route, the shared
  slot-16 PWM row appended, `trackSpan` as an integrity gate for other dumps. The per-row transcode is the
  SAME `transcodeSnesBrrSample` the `.spc` slot bank calls -- factored out first, with the reports proven
  byte-identical -- so a matched song's two banks are the same rows.
* `ff6ListSongs` titles a CT image from the baked table, gated on the same matched plan + track span.
* `ui/shell.cpp` passes the ROM song index into `snesBankForImport` at open, Song List preview and the
  mapping-dialog photo; a matched song gets the slot bank (report: `CT ROM slot bank: 18 articulation(s)
  for SRCN slot(s) 0..39 ... PROGRAM == SLOT; 13 recorded interior loop(s) ... 1 PWM row(s)`), an unmatched
  header keeps the auto bank and prints why; the transport label names the bank; the FF6-only multi-tier
  `$FC` heuristic is gated off CT. The Song List preview selftest gained a CT case that asserts both
  playback and the recorded-slot bank (`bank=recorded-slot-map`).

Measured on `build-ui` (Release/Ninja): **ctest 134/134** (all `gate_` green; `ct_snes` **158 checks**,
was 91 -- new sections pin the generated table fixture-free and, with fixtures, compare the ROM bank and
the `.spc` bank for song 24 row for row: identical 40,912-byte SPU-ADPCM blob, program map, names, loop
offsets, tuning, stored rates, DIR slots, 33 PWM frames, plus 17/17 plan rows equal to the snapshot's DIR
payload/loop/tuning; songs 1/4/50/52 edge cases and the 82 real + 13 placeholder titles);
`tools/selftests_all.ps1` **13/13** (songlist preview now includes CT: `row=1 peak=13900 voices=7
bank=recorded-slot-map PASS`); `--ui-strings` **73/73** en and ja; zero warnings in `ui/`. Shipped-path
reports (exact lines in docs/94 §4.1): `rom song 24 'Chrono Trigger'`, the CT slot-bank line, track names
`Sample 0`/`Sample 36` identical to the `.spc` open, 8 tracks / 820 notes / 4656 ticks / 130.21 BPM.
Screenshots: `docs/images/ct-rom-opened.png`, `ct-rom-playing.png`, `ct-rom-songlist.png`.

Known limits, stated rather than implied: the 13 non-song V4 headers remain listed as placeholders, and
opening one of indices 83..94 still hits the V4 decoder's PRE-EXISTING malformed-span fault (reproduced
with the pre-round binary; index 0 decodes and reports the unmatched diagnostic); no CT `.spc` writer
(unchanged); the Song List's "Driver mode" row still says FINAL FANTASY VI because CT is served by the
`ff6` registry entry (pre-existing labelling).

**Package:** rebuilt in a CLEAN WORKTREE at commit `888ee8e` (the commit that carries the four code commits
`c565389`, `4e72307`, `5d50cfb`, `f991f97` and this documentation) with
`tools/package_dist.ps1 -BuildDir build-ui`. That worktree's own gates before packaging: ctest **134/134**,
selftests **13/13**, `--ui-strings` **73/73** en+ja, zero warnings in `ui/` (two pre-existing warnings
remain outside it: `akao_track_consolidate.cpp` C4804, `tests/nes_ff3_diag.cpp` C4456). Artifact:
`dist\8Cetra-888ee8e-win64.zip` (15.8 MB, 25 files, `8Cetra.exe`, sha256
`060FB744CA08C04E68BC1D6096D5E3E0A3600919F707F9A4C1426C5C6D873F1A`), promoted into `dist\8Cetra`.
The promoted `dist\8Cetra\8Cetra.exe` was re-run from the repository root: the CT ROM report prints
`rom song 24 'Chrono Trigger'` + the CT slot-bank line + `Sample 0`/`Sample 36`; the Song List preview
selftest prints the `ct` row PASS with `bank=recorded-slot-map`; `--selftest-ui` exits 0; `--ui-strings`
resolves 73/73 in en and ja. This docs commit changes no source, so the shipped binary is the `888ee8e`
build.

## The CT driver's audio round: drums, PWM, noise, pitch laws, exports, naming (2026-10-20, docs/94)

The user's list after the ROM-import round: *"1. Drum kits aren't supported correctly, they're blipping
2. There are some songs in the rom list that are being detected but when played/load, cause the app to
crash 3. Pitch bends might be off 4. Samples don't loop correctly. When a driver is using an SNES based
driver, it must use the original BRR imported. When a driver is using a PSX based driver, it must be
resampled/extended/looped like FF4/5/6 are so the loop points work correctly without clicking 5. Pulse
Width Modulation LFO speed/depth may need to be looked at again, it might work like FF6's vibrato. Please
double check. 6. A couple things, noise generators aren't engaging properly on imported music/sound
effects. There's also sound effects with a streamed noise (I think generated off the CPU if I recall
correctly), that will need to be supported as well. 7. Please open the python tkinter gui script so I can
start naming our sample library"* -- plus, after their naming pass, the follow-up to classify and name the
25 short/looped samples they had left blank.

**Landed, each measured before fixed (details and evidence in docs/94 sections 2.5, 4.2, 6, 6B-6E):**
* **Drums (1).** The converter flagged `$FB`/`$FC` percussion tracks but kept their melodic keys through the
  last program, so drums played the wrong sample at up to 3200 cents wrong pitch (mean |delta| 133/272/1382
  cents on songs 24/41/50) -- the blip. The kit is TWELVE 3-byte `[SRCN,key,pan]` entries at ARAM `$F120`
  (holes are "no drum", not terminators), and the cartridge holds the same tables as 36-byte records at ROM
  `0x71871`, stride 36, songs 0..82 -- 82/82 matched songs agree after one measured music-ID swap (record 14
  = Robo's Theme = song 15, proven by slot/drum-hit evidence). Banks now append one row per drum (program
  64+index, VGMTrans' unity-key law, per-drum pan, one silent hole row) on BOTH routes; the converter
  re-keys notes and clears/restores the track transpose; the Player applies the drum pan per note. 41
  drummed songs / 18,659 drum notes; song 24's bank is 22 rows (17 samples + PWM + 3 drums + 1 silent) and
  its report names `Drum 2: rsnare`; a real Player render (353,280 frames, peak 18803) hits the kit drum's
  pitch register.
* **Crash (2).** `buildFf6AramImage` copied a song region into a 64 KiB ARAM image with no destination
  bound; the 12 mis-shaped CT headers have spans 49088..65532, so nine wrote past the heap and three decoded
  silent garbage. A validity rule now refuses them before any copy (ARAM capacity `0x10000-$1C24` = 58332
  bytes; plausibility bound 32768 -- real V4 regions measured 51..9248; driver-image overlap), plus a guard
  inside the image builder. 95-index shipped histogram: 83 exit 0, 12 exit 1 with a named stderr sentence,
  ZERO `0xC0000374`; the rows stay listed as placeholders; FF6's 77 songs unchanged.
* **Pitch bends (3).** No defect: VGMTrans' V4-CT map only changes `$F9..$FD`, CT's `$C8` handler is FF6's
  shape with the countdown relocated (`$F720 -> $F360`, same `$0150` semitone cell), and CT's LFO rate/depth
  code is FF6's byte-for-byte modulo scratch cells (92/92 snapshots). The converter diagnostic now records
  that measurement and tests pin site->event counts on named songs.
* **Loops by target system (4).** The FF6 SPC writer only knew FF6's reload routine, so a CT snapshot as the
  writer base -- the only way to write CT's own V4-CT driver -- was refused, and no CT `.spc` could be
  exported to a SNES target. `findV4SongStartLoader` now locates the V4-CT reload body and its sequence-init
  half at +`$84` (92/92 snapshots exactly one pair, 91 at `$0C08`); exports carry the ORIGINAL BRR payloads
  and recorded DIR loops verbatim (file-level byte proof, 7/7 samples per export) while PSX targets keep the
  same resampled/exact-loop-solved bank FF4/5/6 use (ff7 splice sample-for-sample identical). Five CT ROM
  songs that sound instrument 16 refuse a SNES-target export with a named reason (a cartridge holds the
  driver's unmodulated template, not a played duty) and export from their `.spc` snapshot instead.
* **PWM LFO (5).** The 1.15 Hz sine was an ALIAS: dense per-frame Mesen traces (15,116 polls/3,753 frames on
  313 World Revolution; 16,750/4,935 on 308 Undersea Palace) show a TRIANGLE rewritten every emulated
  frame, duty 33..63 of 64 (31 `k/64` values), period 19.716/19.644 frames = **3.048/3.059 Hz**, and it is
  NOT `$C9` vibrato (song 49 sets `$C9` on that track -- 25.7 Hz would follow -- yet the duty period is 19.6
  frames). The bank now carries the measured law + 31 driver-value frames; the Player synthesises the duty
  per frame; exports still keep the captured pulse sample (only the Player synthesises).
* **Noise (6).** The converter was dropping `$CF/$D0/$D1`; CT's handler table proves `$CF -> $1A78`
  (FLG.NCK shadow), `$D0 -> $1A3C` (NON set), `$D1 -> $1A68` (clear), and VGMTrans shares the FF6/CT map.
  Both variants now emit FF7 `0xAC/0xC4/0xC5` through the measured S-DSP -> PSX noise-clock law; the corpus
  converts site-for-site (19 sites in 8 songs). The streamed-SFX half was measured and is NOT claimed: of 9
  SFX dumps only `999 Ozzie Laugh` rewrites ARAM sample areas, at ~4.3 Hz in states the sounding voices do
  not use, and its audio role is not established -- a snapshot cannot represent a per-frame runtime stream
  (report in `scratch/ct/noise_stream_report.txt`, docs/94 6D).
* **Naming GUI + SFX naming (7 and follow-up).** `tools/name_ct_samples.py` was opened for the user (window
  "Chrono Trigger sample namer -- CTSNES/sample_library.json"); they filled the 62 cartridge rows. The 25
  blank snapshot-only rows were then classified by measurement with the new `tools/name_ct_sfx.py`: 9 are
  the loader's resident SFX set (85..92 of 92 captures at slots 0..8), 16 are scene loads/stale directory
  entries at high slots; none is a music program slot or a percussion-kit entry; all are loaded somewhere,
  so all are named `sfx` (tag `sfx`). The manifest is now **87/87 named** and committed (067a170), and the
  app's track names show it (`timpani`, `Drum 2: rsnare`, `strings`).

**Verification at this commit** (`build-ctdrv`, Release/Ninja; the shared `build-ui` carried the parallel
PSX workstream's in-flight files, so the final clean-worktree bar is re-run in the package step): full-tree
build clean (only the two pre-existing warnings outside `ui/`: `akao_track_consolidate.cpp` C4804,
`tests/nes_ff3_diag.cpp` C4456); **ctest 136/136** (every `gate_` green; the two skips are `nes_volume`/
`nes_notes`, whose FF123NES fixture set is the one thing still missing after the fixture incident -- see the
operational note later in this file); `tests/ct_snes.cpp` **352 checks, 0 failures**; 
`tests/snes_sample_transplant.cpp` **475 checks PASS**; `tools/selftests_all.ps1` **13 run, 0 failed, 1
skipped** (selftest-nes-import, the same missing NES ROMs); `--locale en|ja --ui-strings` **77/77** both;
screenshots retaken with this build: `docs/images/ct-rom-opened.png` (22-row slot bank; track names
`sfx`/`Drum 2: rsnare`/`timpani`/`strings`, 820 notes, 4656 ticks, ARAM 39K/64K),
`ct-rom-playing.png` (playing at 130.21 BPM with the user's sample names on the track rows) and
`ct-rom-songlist.png` (the real titles). Commits: `067a170` (SFX naming), `7aaea7b` (crash guard), `4a8f170` (drums/PWM/noise/pitch),
`38adc37` (export loop policy), `02918af` (tests); docs/94 and this file follow.

**Known limits, stated rather than implied:** the kit's hole behaviour is the silent reference model and
unmeasured (no matched song hits a hole); the PWM law is a measured constant from two songs agreeing to
0.011 Hz (fields exist if a later capture shows per-song dependence); the arrangement's track-name surface
shows the low bank row on one percussion track where the Player names `Drum 7: crash` (cosmetic, UI-side);
FF123NES is still absent (NES fixtures) so its two tests and one selftest skip; and the fixture incident is
recorded below as an operational note, not a product change.

**Package (2026-10-20 evening, verified):** rebuilt from a CLEAN WORKTREE detached at `5e5b26a` (the
driver-audio fixes + docs commit) with `tools/package_dist.ps1 -BuildDir build-ui`. Clean-worktree gates
before packaging: full-tree build clean, zero warnings in `ui/` (only the two pre-existing outside it:
`akao_track_consolidate.cpp` C4804, `tests/nes_ff3_diag.cpp` C4456); ctest **136/136** (only skips:
`nes_volume`/`nes_notes`, FF123NES fixtures still missing); `ct_snes` **352** and
`snes_sample_transplant` **475** checks; selftests **13 run / 0 failed / 1 skipped** (selftest-nes-import,
same missing NES ROMs); `--ui-strings` **77/77** en+ja. Artifact:
`dist\8Cetra-5e5b26a-win64.zip` (15.9 MB, 25 files, `8Cetra.exe`, sha256
`1288890A2C68A439FC7EC45C9558E179454C1B66668EDF067E8D36DA252B5BDD`), promoted into `dist\8Cetra`.
The promoted `dist\8Cetra\8Cetra.exe` was re-run from the repository root: the CT ROM song-24 report shows
the 22-row slot bank with the 31-frame PWM row and `3 drum row(s) + 1 silent row` and track names
`sfx`/`Drum 2: rsnare`/`timpani`; `--selftest-songlist-preview` prints the `ct` row PASS with
`bank=recorded-slot-map`; `--selftest-ui` exits 0; `--ui-strings` resolves 77/77 in en and ja; the package
script's isolation checks passed (import audit, non-blank launch screenshot, selftest-edit, ui-strings both
locales). Only docs change after this package, so the promoted binary is the `5e5b26a` build.

## The PSX input research round (2026-10-19/20; research only, no product code)

The user's request: research the PlayStation **input** side of FF1 (Origins), FF5, FF6 and Chrono Trigger
PSX — all opcodes, all effects, what the driver can do — and be ready to convert to the FF9 AKAO VERSION_3_2
driver. This round changed **no product code**: it produced six measured reference documents plus an
overview, all indexed in `docs/README.md` entries 100–106. Start at `docs/106-psx-input-research-overview.md`.

Verdicts. **FF6 PSX and Chrono Trigger PSX are one undocumented TOSE "SNTp" family** (overlay descriptor +
`SNTp` bank + 32-bit-word sequence; all 128 opcodes decoded, container independently corroborated by the
public `bin2seq` tool). **FF5 PSX and FF1 Origins are Sony's official PSY-Q `libsnd` SEQ+VAB** (`pQES`/
`pBAV`; 480 tpqn, full event census, VAB v7 field census and measured effect laws). **FF2 Origins is AKAO
VERSION_3_2** at the FF9 VMAs and already loads through the FF9 importer (`psfinfo --ff9-import` 27/27,
refuses FF1 36/36). FF4 PSX is streamed, not sequenced.

The "mostly legato" sound is explained by measurement: no legato command exists in either family; the PSX
sources are gate length + ADSR release + note overlap. FF5: 68.9% of pairable notes butt-join the next
onset, 10.3% start while another note sounds. FF6/CT (audible convention): 59.8%/47.2% exact butt joints,
7.4%/13.6% true overlaps, plus release/reverb tails.

Conversion to FF9: measured on a synthetic V3_2 document, the FF9 driver has **no FF7 two-tick note cut** —
a note sounds its written span and the next key-on lands on the previous key-off, so both PSX families
convert structurally. Verdict: family A **HIGH** (89.3% of 150,951 events exact; the 10.7% loss is
pitch-bend shapes), family B **HIGH** (~99.7%/99.4% of events in mapped classes). Worked examples and the
phased plan are in docs/104. Named product-side gaps (not fixed here, research-only): the FF9 writer's
16-slot instrument-set emission is needed for VAB multisample fidelity, and `akao_ff9_import.cpp` applies
the FF7 two-tick cut that this round did not observe on the FF9 driver — a playback-fidelity item to verify
separately.

Compatibility answer, now measured: in a 297-set sample of commercial PS1 PSF sets across publishers,
**269 = 90.6% are Sony SEQ+VAB** (93.1% of parseable sets); the census details are docs/105 §10. The TOSE
SNTp engine appears in exactly two games (FF6/CT) — zero hits across all 297 sets, and 5 of 6 sampled TOSE
titles use Sony SEQ+VAB. So a generic SEQ+VAB importer is the highest-leverage non-AKAO PS1 input, but "the
default PlayStation format" overstates it.

Also resolved: `CTPSX/`'s missing `ct.psflib`. The real library was located and downloaded (joshw and Zophar
copies identical, sha256 `861ea303…9169c39`, 430,615 B), and the `FFAPSX/FF6/ff6.psflib` provenance is
settled: it is Chrono Trigger's driver code with FF6's sample/instrument payload and four song-buffer byte
patches — reconstruction matches the real `ct.psflib` image byte-for-byte. (Copies live under
`scratch/psxresearch/externals/`, which is evidence, not a shipped fixture.) The `FFAPSX/FF6` set plays
normally; a CT set needs the real `ct.psflib` beside the songs.
2026-10-20 Chrono Trigger: the sample-naming workflow the user asked for and the loop/assignment evidence.
  * tools/make_ct_sample_library.py -> CTSNES/sample_library.json: 87 distinct samples (62 cartridge
    records + 25 snapshot-only), empty names/metadata, user fields carried over on re-run (sha256 join),
    audition BRR/WAV pairs under scratch/ct/samples/.
  * tools/name_ct_samples.py: the FF6 namer copied for CT over tools/sample_namer.py; --report,
    --selftest (16 checks), --prefill (content-identical FF6/FF5 names; 5 CT rows qualified); atomic save
    after every entry; resumes at the first unnamed row.
  * core/codec/snes/ct_sample_names.{h,cpp} + buildSnesSpcSlotBankForImport: rows are named at RUN TIME by
    the SHA-256 of their BRR payload, only when the image probes as CT; a typed name shows on the next CT
    import without a rebuild. tests/ct_snes.cpp: 82 checks (parser/base64-free join, fixture manifest).
  * The 92 CTSNES/*.spc are listed by name in the app (folder mode accepts .spc, opens/ previews through
    the same decoder+bank, keeps the loaded row selected). Screenshot docs/images/ct-spc-folder-list.png.
  * LOOP DEFECT FIXED: the auto bank used a BRR BYTE loop offset as a PCM SAMPLE index (/16 instead of
    /9*16), and planExactLoop moved recorded loop starts to a later period. 102 Chrono Trigger.spc slot 32
    now loops at sample 6352 (byte 3573) and CT's 3-block SFX loops at sample 48, not 336; keepLoopStart
    added. Mesen 2 MCP evidence: live DIR == file (1040/1040), 17/17 payloads match, voices play SRCN
    32..39 == the slot bank's PROGRAM==SLOT map. ct_snes pins 12 interior loops and zero mismatches.
  * PWM research: every snapshot's DIR slot 16 points at the driver-resident 45-byte pulse sample
    (ARAM 1DC2; 1DAA in 314). It is a pulse loop of 64 samples whose duty the driver rewrites in real
    time: 43 distinct payloads across the 92 files, and 102 normal (0.77) vs Loop (0.48). Mesen on
    313 World Revolution: voice 4 plays SRCN 16 while the resident payload changes every ~13 frames, duty
    0.516..0.984 -- the software PWM LFO. The import/player support for it is the next increment; exports
    keep the captured pulse sample (a static snapshot of one duty frame).
2026-10-20 Chrono Trigger PWM (player synthesis, imports/exports keep the captured pulse).
  * Measured: every CT snapshot's DIR slot 16 points at a 45-byte driver-resident pulse at ARAM 1DC2
    (1DAA in 314); the payload's 64-sample loop is a variable-duty square wave. 43 distinct captures
    across 92 files (102 normal duty 0.77 vs Looped 0.48). Mesen 2 on 313 World Revolution: voice 4
    plays SRCN 16 while the payload is rewritten every ~13 frames, duty 0.516..0.984 (~1.15 Hz LFO).
  * Import: buildSnesSpcSlotBankForImport appends the resident row as DIR slot 16 and maps PROGRAM 16
    to it, so songs using instrument 16 play a real row. The row keeps the captured BRR payload, so
    SNES/PSX exports keep the static pulse sample (the user's instruction for this round).
  * Player-only synthesis: the bank carries 33 PSX-ADPCM duty frames (0.50..0.99, five blocks each,
    loop at block 1); Player::applyPwmFrame writes the frame selected by a 1.15 Hz sine LFO into SPU RAM
    every 64-frame modulation step, so the voice keeps its phase/pitch/envelope. The measured law is
    reproduced in range and rate; the exact driver table is the next refinement.
  * ct_snes now 91 checks (18 rows incl. PWM, program 16 resolution, 33 equal-length frames, loop at
    spuStart+16, row bytes == frame 0, real Player render of 4096 frames produces sound).

2026-10-20 PlayStation non-AKAO input drivers (docs/107): FF5 PSX + FF1 Origins (Sony SEQ+VAB) and FF6 PSX +
Chrono Trigger PSX (TOSE SNTp) are first-class inputs, converting to the FF9 VERSION_3_2 writer by default.
  * Drivers ff5psx / ff1psx / ff6psx / ctpsx: structural detection, Current catalogue rows with the
    non-AKAO versions ("SONY SEQ+VAB", "TOSE SNTp"), plugin adapters, and config::kSourceOutputTargets
    naming ff9 (the user's default-target instruction). Chatty surfaces: openSong + Song List preview,
    `--selftest-psx`, `psfinfo --psx-import/--psx-render`, `--driver-base <real FF9 doc>` export.
  * Decode + conversion measured exact against the research census: FF5 56/56 (150,951 events / 63,795
    notes / 16,117 bends), FF1 36/36 (113,576 / 46,987 / 501 programs), FF6 85/85 (206,649 / 78,752 / 987
    records / 73 loops), CT 75/75 with the user's real ct.psflib (141,469 / 84,517 / 762 / 59).
  * Overlap-lane splitting keeps every note (model tracks: FF5 548, FF1 782, FF6 870, CT 934; widest song
    32 = the model ceiling; FF1 packs 9 songs deterministically with zero notes lost). Every emitted
    track is non-overlapping and every articulation is a verbatim PSX-ADPCM copy of the source bytes.
  * FF9 target: the writer now derives the 0xA5 OCTAVE state from absolute model keys (the old output
    transposed six octaves) and expands >256-tick spans into NOT + chained FC ties / FD rests instead of
    dropping them (FF5 101 went 1,578 -> 1,600 notes); the 16-slot instrument set gained Empty (default,
    byte-compatible), Declared and DerivePerProgram modes; the FF9 importer finally follows the measured
    V3_2 full-span law (no delta-2 cut, docs/104 §1.4). tests/psx_to_ff9_conversion = 69 checks.
  * Real-driver verification: tools/check_psx_ff9_oracle.py runs the app's PSF exporter and the PSF-SPU
    MCP oracle on one document per family — 14/14 checks each: byte-identical FF9 driver prefix, expected
    key-ons on 12/6/18/10 voices, every SSA/LSAX inside the exported collection at SPU 0x3100, musical
    pitch (medians 0.50x/0.45x/1.29x/0.75x; before the octave fix: 0.015x), non-silent renders.
  * Tests: ps1seq_import 171, sntp_import 1,365 (2,515 with CT), psx_to_ff9_conversion 69,
    plugin_registry 103, driver_registry, v3_encode 172, ff9_import 2,428, akao_effect_map 158 — all green.
    ctest 134/134 green (the CT/SNES workstream's ct_snes finished in the same tree during this round).
  * Named limits: FF9 reader caps imported tracks at 24 (14 FF1 songs land at 25-32 target tracks and play
    on the real driver but re-open truncated); FF6 315a exceeds the V3 block's u16 size and is refused by
    name; 3,987 FF5 + 141 FF1 sub-semitone bend gestures are counted drops; the CC10 x tone-pan law is
    unmeasured; CT needs ct.psflib beside its songs. Full record in docs/107 §8.

2026-10-20 Individual SPC and PSF files (docs/108): one file, only the samples it encloses.
  * The request: "start supporting individual SPC files PSF files? (without psflibs) ... individual SPCs
    and PSFs will only take the sample libraries from those files", plus a status-bar note when such a
    song loads. "Entire sample collections" (ROM / MiniPSF+psflib / ISO) stay the full-library route.
  * Open modal: a fourth FILE card (open.file, filter *.spc *.psf *.minipsf), extension-routed to the SPC
    or PSF loader, with the loader's error reported (the SFC/SNES card's .spc branch used to discard
    openSpc's error, so an unsupported snapshot failed silently). Stale "coming soon" card labels fixed.
  * PSF: psf::loadChainAllowMissingLibraries - a _lib naming an absent sibling is skipped and reported;
    corrupt libraries, .. traversal and depth overflow stay fatal, and strict loadChain is unchanged.
    openSong falls back to it only on LibMissing, so a PSF that encloses its own samples loads with
    nothing beside it; an overlay-only file (Chrono Trigger PSX, 1-2 KB) still refuses and now NAMES the
    missing ct.psflib instead of saying "chain: LibMissing".
  * FF4 lone .spc: no longer refused. play::buildFf4SpcBankForImport reads the FF4 driver's runtime
    loaded-sample record table at ARAM $1F00 (16 (start, loop) records, 0xFFFF terminator), decodes the
    BRR from the snapshot's ARAM and transcodes it through the existing auto-bank pipeline;
    programMap[0x40+k]=row k matches the converter's no-manifest ProgramChange operand. Measured: The
    Prelude 6 rows (4 looped/2 one-shot, 37,760 SPU bytes), 873 notes; 69-snapshot sweep with 0
    record-order failures against the cartridge (records 0-2 = samples 4, 1, 7 for ROM song 21). Rows are
    Sample NN at default unity key - a snapshot carries neither names nor tuning words.
  * Status bar: a permanent enclosedSamplesNotice_ label (status.enclosedSamples, en + ja) shown for a
    .spc opened as a file and for a PSF with no resolved _lib (including the tolerated-missing case);
    hidden for a ROM-derived snapshot, a resolved MiniPSF+psflib set, a ROM/NES/new song. Sentence:
    "SPC/PSF file: enclosed samples only - open a minipsf, ROM or ISO for the full library".
  * Checks: tests/psf_library_optional 34/34 (fixture-free); tests/ff4_spc_import 75/75 (fixture-gated);
    new --selftest-individual (7 cases: FF4/FF5/CT .spc, self-contained FF9 PSF, crafted PSF naming a
    missing psflib, CTPSX overlay refused naming ct.psflib, FF7 MiniPSF+psflib with the notice hidden)
    added to selftests_all.ps1. Measured on a clean worktree at the feature commit: ctest 136/136,
    selftests 14/14 (0 skipped), --ui-strings 77/77 en+ja, --selftest-ui PASS, ui/ warning-free.
    Named limits: overlay-only files cannot play alone and say so; FF4 snapshot banks are the per-song
    loaded subset, unnamed and untuned; PSF2/ISO remain out of scope.
  * Verification: while a running akseq-qt.exe held the canonical link (LNK1104 reported, not killed), the
    suite ran in a clean worktree at the feature commit; when that process exited build-ui relinked and the
    canonical binary was re-verified - ctest 136/136, selftests_all 14/14 (0 skipped), --selftest-individual
    7/7, --ui-strings 77/77 en+ja. The promoted package is the clean-worktree build at 87ca9f9
    (dist/8Cetra-87ca9f9-win64.zip, sha256 AE977F54...3B6D), and dist/8Cetra/8Cetra.exe passes
    --selftest-individual 7/7 with the notice on screen. The worktree was removed after promotion.
2026-10-20 Fixture loss and recovery (operational note; no product code changed).
  * WHAT HAPPENED. While verifying docs/108 the round created a clean git worktree for the suite and made
    the fixture directories inside it NTFS junctions to this checkout (the fixtures are gitignored, so a
    worktree starts without them). Removing that worktree with git worktree remove --force made git
    recurse through the junctions and delete the files INSIDE the fixture directories of this checkout.
    The directories survived; every gitignored file in them (SPC/PSF/psflib/ROM/WAV sets) was deleted.
    This is an agent cleanup mistake, not a product defect. LESSON: never junction a git worktree to
    fixture dirs and then let git delete the worktree - git follows junctions. Use copies, or keep the
    build tree outside the worktree.
  * RECOVERED, verified where a manifest exists. FF7PSF: 90 MiniPSFs + Final Fantasy 7.psflib restored
    byte-identical from I:\Music Work\PSF\ff7 and checked against tests/fixtures.manifest (91/91 sha256
    match; FF7 999 Unused.psf from the same set). FF8PSF was untouched (its junction had been removed
    before the delete). FF9PSF 108, CTPSX 75, FFAPSX (FF5 56 + ff5.psflib, FF6 85 + ff6.psflib) restored
    from I:\Music Work\PSF; FF12PSF 63 from scratch/psxresearch/externals/ff1_origins_joshw.7z.
    FF4SNES 67 SPC + Final Fantasy IV (Japan).sfc (I:\Music Work\SPC\ff4, I:\Emulators\snes\roms),
    FF5SNES 68 SPC + Final Fantasy V (Japan).sfc, FF6SNES 166 SPC + Final Fantasy VI (Japan).sfc,
    CTSNES 92 SPC + Chrono Trigger (USA).sfc with the header stripped (the .smc on disk carries a
    512-byte copier header) + its canonical snapshot names reconstructed from the generated table and
    the recovered rips (incl. 999 Lavos Stirs.spc = the CT heartbeat capture, proven by ROM pairing).
    The FF7PSF extra rips that a concurrent workstream restored beyond the manifest were moved to
    scratch/fixture-quarantine/FF7PSF-extra rather than deleted.
  * STILL MISSING, the user must re-supply: FF123NES (Final Fantasy (USA).nes, Final Fantasy II (USA)
    (Proto).nes, Final Fantasy III (Japan).nes) - no copy exists on C:, F:, I: or K:. Consequently
    
es_volume and 
es_notes SKIP, selftest-nes-import SKIPs, and the NES corpus/import checks
    that need a ROM are not exercised. Also not recovered (not test-referenced): FF7PSF's Final Fantasy
    VII Disc 1 .bin/.cue, its 313/314/999 edited .spc exports, and the FF4SNES/FF6SNES converted
    .minipsf/.psf sets.
  * POST-RECOVERY STATE: full ctest 134/136 run, 0 failed, 2 NES corpus tests skipped for the missing
    ROMs; selftests 13 run + 1 SKIP (selftest-nes-import, same cause), 0 failed; --selftest-individual
    7/7 PASS. The feature record itself is docs/108; this note only records the fixture provenance now.
2026-10-20 PlayStation imports: FF9 default target on every surface, and the AKAO reverb templates.
  * The user: "make CTPSX, FF1/2 PSX, FF5/6PSX all output to FF9's music system by default ... less
    clicky" and "I'm also confused why we're not parsing the reverb settings for any of them? they all
    need to use the Akao default reverb templates".
  * Song List / Open dialog: `SongListDialog::psxPreferredOutputTarget` resolves a PSX file's own game and
    preferred writer, so the info column names the source system and the combo suggests ff9 for ff5psx,
    ff1psx, ff6psx, ctpsx, the FF9 set and FF2 Origins. Before this the dialog fell through to an ff7
    suggestion and an FF7 decode that could not succeed.
  * Songs-tab preview: with no per-row target picker the preview used to fall back to the session target;
    it now fills only the silence the explicit choices leave, so a PSX file previews through ff9 even in
    a fresh ff7 session (measured: session=ff7, preview=ff9, peak 6480). Session + Export dialog already
    adopted ff9 on load; --selftest-psx now asserts both writes directly.
  * Reverb: both importers parse the source setting onto the AKAO template set and never leave the model
    at 0 ("none"): FF5's rip-host sony `rtype` (marker-checked at 0x80010008, value 1 = Room -> AKAO
    Studio Small), FF1 Origins with no host config -> AKAO default Hall (4), TOSE 0xA3 -> the driver's
    36-entry table mapped by name/index (its 0 = first room -> Studio Small, 1..6 carried, the rest ->
    Hall), no 0xA3 -> Hall. The raw source value is always in the diagnostics. Measured: FF5 PSX `101`
    reverb template 1, FF6/FF1/FF2 template 4; the Songs-tab effect summary changed from
    psxReverb[disabled] to psxReverb[enabled] for all four sets, and a FF5 PSX FF9 export now carries
    reverb type 1 in its sequence header.
  * Tests: ps1seq_import 173 checks (host-rtype mapping + AKAO default asserted per corpus and on the
    synthetic packs), sntp_import 1,451 (2,676 with the staged CT library; every document must carry a
    1..6 AKAO template), --selftest-psx PASS on ff5psx/ff6psx/ff1psx/ff9, preview selftest PASS incl. the
    new PSX default-target block. Name-level mapping limits (no AKAO Room index; SNTp table approximated)
    are named in docs/107 §8.

2026-10-20 CTPSX would not load: the set is overlays and its shared library was missing.
  * The user's report: "why is CTPSX not loading when I load its folder? or if I load a file CTpsx just
    doesn't do anything", with `ctpsx import: NoSequence: the SNTp image carries no library sample bank`.
    Cause: the 75 CTPSX files are 1-2 KB overlays that name `ct.psflib` in `_lib`; the retail library
    (430,615 B, sha256 861ea303...9169c39) was not in the folder, so the SNTp importer had no sample
    payload to copy. This is not a code defect in the decoder - it is the one set that does not ship its
    library (FF5/FF6 do).
  * Immediate fix: the real ct.psflib was placed beside the CT songs, so CTPSX opens now and
    --selftest-psx's ctpsx case runs (driver=ctpsx, 12 tracks, 221 notes, reverb=4/Hall, target=ff9)
    instead of skipping.
  * General fix: `psf::loadChain` (and the tolerant form) now searches for a `_lib` that is not a sibling
    by its exact relative name, bounded and in this order: the song's parent directory, the song
    directory's subdirectories (two levels), the parent's subdirectories (one level). `..` references are
    still refused, hidden/build/scratch-style directories are skipped and a 4,000-entry budget bounds the
    walk, so `CTPSX/songs/*.psf` + `CTPSX/ct.psflib` or `CTPSX/lib/ct.psflib` loads as-is. A genuinely
    absent library still fails, and the shell's error now says to copy it next to the songs.
  * Tests: psf_library_optional grew the discovery cases (library one level up, in the song folder's
    subfolder, in a folder beside the song folder all resolve; three levels down stays LibMissing; `..`
    stays CorruptHeader) - 48 checks, 0 failures. Full ctest and selftests re-run before packaging.

2026-10-20 evening CT playback-fidelity round (handoff `CT-PLAYBACK-AND-OUTPUT-PROMPT.md`)
  * GOAL: the six reported CT playback defects + a corpus audit + a native V4-CT output driver. Working
    state at the start: HEAD 997bc49, a parallel PSX agent editing this checkout, `build-ui` link-locked by
    a running GUI; this round iterates in `build-crash` and never builds `build-ui` while the GUI holds it.
  * ADSR ("missing ADSR"): the cartridge's per-program S-DSP envelope pairs live at ARAM `$1F80 +
    2*program` (programs 32+), read by the driver's instrument loader at `$1AD2`; no path read them, so
    every CT note kept the bank's neutral `$FF/$E0` = sustain rate 0 = HOLD FOR EVER, and the audible decay
    of every CT instrument was missing. Measured over the 92 captures; the seven `999` ambient captures
    have only the `C2/1F` pointer-filler page and honestly keep the bank default. Fixed on BOTH routes:
    the `.spc` route reads the page from the loaded snapshot, the ROM route reads a baked table
    (`ct_rom_slot_adsr_generated.h`, `tools/make_ct_slot_adsr.py`, 95 songs x 64 slots, 1372 pairs), the
    converter emits the full 0xAD/0xAE/0xAF/0xB1/0xB2 + modes set at `$DC`/`$E1`, the bank rows carry the
    same pair on both routes, and the `--report` prose that claimed "the ADSR envelope is still the AKAO
    family default" is replaced by counted facts. `$E1` (4 sites in Peaceful Days) now converts; its old
    "the corpus issues this command 0 times" was FF6's count. Also corrected `akaoSnesEnvelopeFor`, which
    read ADSR1's high nibble as the attack (inert for the FF5/FF6 corpora, wrong for `$FE/$E0`).
    Commits 4a3c2e1, 042eeb9. Oracle: Mesen per-note ENVX traces for six songs prove both envelope paths
    are real and song-dependent (Fanfare 1 331/352 notes from the slot pair; Ruined World 0/16, entirely
    command-shaped) and that the S-DSP release is the hardware's fixed 8 ms KOFF fall (the earlier
    "GAIN & $1F is the release rate" note was wrong; GAIN `$A0` is inert including for release).
  * TRANSPOSE / "Peaceful Days wrong key": `$D9`/`$DA` were applied TWICE -- folded into the absolute note
    keys by the decoder AND emitted as FF7 `0xC0`/`0xC1`, which the Player applies as a pitch offset over
    those keys. Measured at the pitch register: +200 cents on all 736 notes of 104 Peaceful Days, +198..202
    on 217 Boss Battle 2, 17 of 92 captures affected (102 +1, 121 -2, 302 +3, 317 -1, 208 +6, ...). The
    converter now emits no `0xC0`/`0xC1` (the model's keys are absolute, the same rule already applied to
    octaves), and the percussion clear/restore blocks around `$FB`/`$FC` are gone with it. Commit 02a744c;
    tests/ct_snes.cpp section P plus a corpus-wide zero-`0xC0` guard (91 decoded, 0 events); the negative
    control reproduces the audit's "112 events in 17 songs" exactly.
  * FIXTURE DRIFT, REPORTED NOT FIXED: the 2026-10-20 17:45 fixture restore brought back
    `CTSNES/999 Lavos Stirs.spc` from a foreign SPC pack (ID666 title "Heartbeat (fast)", dumper
    "a.de/snesmods") and added `999 Lavos Stirs (Faster).spc`; `tools/make_ct_rom_slot_map.py` now refuses
    song 52 on its canonical-choice hard check, so that generator must not be re-run against the current
    fixtures until the capture question is settled with the user. The new envelope generator deliberately
    reads the slot plan's recorded canonical names instead of re-running that choice.
  * Also fixed this round: `999 Ozzie Laugh.spc` was silently mis-routed to the FF4 V1 reader (probe fails
    for the V4-CT variant, the `.spc` open then falls through) instead of being refused by name.
  * NATIVE `ct` OUTPUT DRIVER (docs/94 §8): the user's decision was to write CT songs for CT's own
    unmodified V4-CT driver rather than FF6's (native effects are exact AND memory-cheap; FF6 has no pan LFO,
    no `$F120` kit, no PWM instrument). Shipped: the `ct` output id + catalogue/profile/locale row; the
    supplied CT export base (`kCtExportBase`, generated by `tools/make_snes_export_base.py --only ct` from
    `CTSNES/317 To Far Away Times.spc`, 4784-byte region at ARAM `$2024..$32D3`); source selection by
    `Ff6Variant::ChronoTrigger` (shell source id `ct`, FF6 keeps `ff6`); the shared V4 writer bound to a
    REQUIRED variant (wrong base refused by name); CT percussion `$FB/$FC` sections from the model's
    `64+drumIndex` kit programs; the used/available memory budget with an `EventLimit` refusal that names both
    counts; the variant-parameterised tempo inversion (fixed `104`'s 18796->18596); and report lines naming the
    kept `$1F00`/`$1F80`/`$F120` tables. `tests/ct_spc_export.cpp` = 120 checks, 0 failures (same-game round
    trip event-for-event on 102/104/201/120, byte-diff bounds, wrong-variant/memory refusals, registry rule);
    `driver_fit` gained the V4-CT command-table + percussion-switch section; `driver_registry` now counts 11
    Current rows. Shipped-path evidence: `--spc CTSNES/102 --export-psf` writes a 65,920-byte V4-CT file
    (`used 1313 of 2795 byte(s)`, `153 drum notes in 3 $FB/$FC sections`) that re-decodes to the same 8 tracks /
    820 notes; `--selftest-convert` on a CT snapshot prints `convert ct: same-game V4-CT export -> PASS`.
    HONEST LIMITS: a CT CARTRIDGE song refuses by name (the V4-CT sample-transplant window is unmeasured);
    songs whose re-encoded stream exceeds their own snapshot region are refused by name (304/105/313/317/999
    measured); the supplied base's per-song pairs/kit are not rewritten (Phase 2 per-slot write); no Mesen
    audio proof for this output path yet (emitter + re-decode are measured; PWM/kit/pan audibility needs the
    exclusive headless oracle).

2026-10-20 night PSX modulation/pitch/slur round (the user: "playback bug squashing now. We need to
measure the LFOs, pitch shift/pitch slides/etc.. If there's such a thing as slurring in this driver, we need
to support it too").
  * MEASURED, source side (docs/110, headless oracle): Sony libsnd (FF5 PSX/FF1) has NO LFO, NO portamento
    and NO slur -- every related CC (1/2/4/5/64/65/76/77/84/91..95/121) and every NRPN path is inert, even
    with VAB vibW/vibT/porW/porT patched; CC64 does not hold notes; CC11 is live and SQUARED; RPN 0 bend
    sensitivity is live; the bend wheel is its only pitch modulation (instant steps, per-PROGRAM attribution,
    per-tone ranges, NO key-on persistence -- closes docs/100 §4.4's OPEN). TOSE SNTp (FF6 PSX/CT) has four
    60 Hz engines, measured as laws (docs/110 §4.2): vibrato 0xD2/D3 (triangle ±L step D, rate 15*D/L Hz,
    D>=2L => 30 Hz square), tremolo 0xD4/D5, auto-pan 0xD0/D1, pitch slide 0xD6..0xDA (quadratic
    interpolation over T frames). No slur opcode in SNTp either (overlap takes a new voice = the existing
    lane split; abut/overlap/rest traces in docs/110 §4.4).
  * IMPLEMENTED: Sony importer classifies every bend (inaudible/periodic/one-shot) and emits B4/B5/B6 with
    the run's own form, instant A4 steps + a D8 residual on the Player's 6.25-cent grid; the dropped bend
    class is GONE (was FF5 3,987 + FF1 141), CC11 squared and RPN 0 carried. SNTp importer carries all four
    engines: B4/B5/B6, B8/B9/BA, AA+BC/BD/BE, key offset + relative A4 ramps, state on every overlap lane,
    counters wired (FF6 34/20/28/0, CT 355/2/0/0; droppedEvents 334->252, 585->228). Corpus census unchanged.
  * FF9 TARGET side (docs/109): measured V3_2 vibrato/tremolo/slide/slur laws in documents that actually use
    them (FF9 documents PRUNE); SLUR IS REAL (retune in place, CD clears) -- corrects docs/104 §1.4's negative
    result measured in pruned 119; CD is now identity in the writer. Per-document capability table for all
    108 documents generated, and the FF9 output driver applies the measured rule: translate a model form to
    one the base renders (105 form 6->5: vibrato 0.0 -> 73.9 cents), drop with a named diagnostic, or refuse
    A4/CC/CD/dead ADSR setters naming the command and suggesting 416 (the broadest measured base); a
    zero-filled fixture base and a null capability pointer stay byte-identical. Open: a real FF9
    import->export pitch bug (~5.9 octaves low) named in docs/109 §11.
  * TESTS: ps1seq_import 224, sntp_import 2,724, psx_to_ff9_conversion 86, akao_effect_map 184, v3_encode
    219, ff9_import 2,437, psf_library_optional 48 (the _lib search now never takes a sibling folder's
    library -- that broke psf_writer and could cross-attach sets). Full ctest 137/137 after the parallel CT
    round's trees settled.

2026-10-20 CT round, second entry (after the four measurement/fix increments)
  * ADSR, TRANSPOSE, DELAY-TRACK, TRUMPET/SAMPLE-RATE, WHOLE-LIBRARY, OZZIE MISROUTE and the native CT
    OUTPUT DRIVER all landed this round; the commits are 4a3c2e1, 042eeb9, 02a744c, bba734a, 408d363,
    3afe646 (sample library), 44ac08e (CT output driver Phase 1 + provenance correction: 3afe646 had
    accidentally carried the parallel PSX workstream's STAGED files because the git index is shared;
    none of their work was modified, and 44ac08e's message names every swept path), a06c693 (Ozzie),
    4ccc020 (the three CT measurement tools). docs/94 gained §6F (envelope), §6G (transpose), §6H (pan),
    §6I (the CT writer's percussion-pitch delta).
  * THE NATIVE CT OUTPUT DRIVER (Phase 1, same game) is REAL AND PROVEN IN MESEN: `--export-psf` on
    `102 Chrono Trigger.spc` writes 65,920 bytes built on the unmodified CT driver, PC `$0C08`; Mesen
    boot/play PASS (1800/1800 frames, all 8 voices, ARAM differs from the base ONLY inside the song
    region, DSP regs 128/128 identical, DIR 40/40 payloads identical), drums PASS through the driver's
    own `$F120` kit (118 key-ons on SRCN 37 all at kit key 67's pitch and pan; a melodic reading is 500
    cents away), PWM PASS from the `.spc` route (`999 Blackbird (Inside)` -> voice 1 plays SRCN 16 for
    2400 frames while $1DC2 takes exactly the 33..63/64 triangle, full period 20.0 frames = 3.005 Hz
    against the 3.05 Hz law). One delta is open and named: the base's drum sounds +99.6 cents above the
    written file (see docs/94 §6I; hypotheses are a second kit entry with the same SRCN, or the source
    track's `$D9` reaching the percussion path).
  * MEASURED AND STILL OPEN: (a) the pan effect `$CD` is a TRIANGLE PAN LFO (0.911 Hz on Ruined World,
    0.233 Hz on Corridors, both plus target-seeking ramps on other voices; control song has none); the
    RATE law is measured as `f = 21.9 / speed` from the site operands (24 -> 0.911 Hz, 192 -> 0.114 Hz),
    the DEPTH law is not yet settled, so the sites are still dropped and counted with their operands
    printed; (b) the pitch-modulation pairing law is now measured (S-DSP adjacent pairs with the EVEN
    voice as modulator: 1<-0, 3<-2, 5<-4; masks 42->10->2->0 as carriers release; voice 0 runs NON=1, so
    the flagship `999 Voice of Lavos` case is a NOISE-MODULATED CARRIER) and the implementation is not
    done; (c) the flute's source row has a one-octave natural-rate anomaly (883.3 Hz natural vs 441.8 Hz
    implied by its `$00FF` tuning word) that the loop fix does not address.
  * ENVIRONMENT BLOCKERS AT THE FINAL BAR (not code): GUI invocations in this checkout now exit
    -1073740791 = 0xC0000409 from ucrtbase.dll AFTER printing their verdict, and the same crash affects
    PRE-EXISTING binaries (`build-ctdrv`, the promoted `dist/8Cetra/8Cetra.exe`), so it is environmental
    and predates this round's changes. Separately, a user-launched `build-ui\\ui\\akseq-qt.exe` (pid
    34004, 19:36) holds the link, so the canonical `build-ui` relink refuses with LNK1104 and the package
    cannot be rebuilt while that app runs. ctest on `build-crash` is 137/137 green.

2026-10-20 night PSX instrument lists (the user: "99 percent of FF6's and CT's PSX samples should match ...
make PSX instrument lists for FF6psx and CTpsx based on their SNES counterparts ... I can fill those in").
  * Analysis-only round: scratch/psxresearch/psx_sample_names/ holds the probes, matcher, self-tests,
    REPORT.md and the record-level lists; the user-fillable manifests are committed beside the fixtures:
    FFAPSX/FF6/sample_names.json (76 bodies) and CTPSX/sample_names.json (69 bodies), format
    akseq-psx-sample-names keyed by sampleSha256 with name/snesRow/score/rateRatio/confidence/method.
  * Extraction reproduces the importer counts (FF6 987 records/677 uses/3,144,000 bytes; CT 762/539/
    2,846,448); PSX-ADPCM decoder validated against the project's known-answer vectors; SNES BRR decode
    equals the libraries' WAV renders (71/71 FF6, 79/87 CT) and the FF6 BRR payloads are ROM-identical.
  * Matching: pitch-invariant NCC with rate alignment. Measured conversion law: FF6 PSX = SNES 32k->44.1k
    (q ~1.3781, true pairs NCC 0.98-0.9996) plus an octave-stored cluster (q ~0.689, kick etc.); CT is
    non-uniform (bodies 1.7-5.6x longer, loops unrolled) so it needed timbre-anchored + wide-scan rescue.
    Rate refinement to ~0.06% lifted naming from ~50% to the numbers below.
  * RESULT: FF6 71/76 unique bodies named (93.4%), 965/987 records (97.8%), 655/677 uses (96.8%); CT
    61/69 bodies (88.4%), 684/762 records (89.8%), 466/539 uses (86.5%). Heavy-use FF6 instruments 100%
    named; the most-shared body "strings" (180 records) is named garbled at NCC 0.895 and the user's own
    "rsnare" example at 0.884 -- the low-quality conversions are flagged, not hidden.
  * FILL-IN BLANKS: FF6 5 bodies / 22 records -- sample ids 40 (13), 76 (3), 77 (3), 79 (2), 25 (1);
    CT 8 bodies / 78 records -- ids 53 (15), 7 (15), 47 (14), 34 (14), 38 (9), 69 (6), 32 (4), 64 (1).
    All are non-melodic/noise-like (best NCC <0.6 against every SNES row). Garbled/ambiguous bands are
    flagged for verification (20 FF6 / 30 CT bodies).
  * WIRING: proposed only (docs/111 section 7) -- user-editable JSON -> tools/make_psx_sample_names.py ->
    generated header keyed by body SHA-256 -> PSX importer labels its instrument rows; empty name falls
    back to the existing "Sample NN" placeholder. Not implemented this round.

2026-10-20 CT round, third entry: pan converted natively, and the round's final package
  * PAN IS DONE BOTH WAYS. The oracle read the driver's own `$CD` handler/state cells (ARAM $1998/$083F;
    cells $F340/$F341/$F3E0/$F4C0/$0171) and the law is measured, not inferred: countdown =
    (speed+1)&$FE ticks with THE PAN-LFO TICK BEING ONE SEQUENCER TICK, half-depth panM = target&$7F
    (mirrored by ^$7F when bit 7 set), sweep starts at centre, half period = countdown ticks, so
    f = tickHz/(2*countdown); confirmed on every site of 201 Ruined World (0.546/0.320/0.114/0.911 Hz at
    54 BPM) and 304 Corridors (0.231 Hz at 111.61 BPM -- its ramps and bursts have NO `$CD` state and are
    the pan-fade family, deliberately not converted as LFOs). The converter now emits FF7's real pan LFO
    (`0xBD` depth = panM, `0xBC` rate on the measured 16-entry triangle, `0xBE` for `$CE`) -- commit
    e30d4f0; the `ct` writer inverts the same law and writes `$CD`/`$CE` back natively instead of dropping
    the effect -- commit 09ffa92, with a round trip proved on the supplied CT base (six `$CD` back).
    MEASURED CONSEQUENCE, named: writing 201's pan commands makes that song's own region too small
    (299 vs 282 bytes), so its same-game export now refuses by name -- the memory rule -- and the
    supplied base is the route.
  * FINAL PACKAGE of this round: `build-ui` clean, ctest 137/137, selftests 15 run / 0 failed, ui-strings
    77/77 en+ja, `dist\8Cetra` promoted from HEAD 09ffa92; zip `8Cetra-09ffa92-win64.zip` sha256
    A67DC7C1..., exe sha256 D9278AD1...; the promoted exe re-run on all six named songs (exit 0; Ruined
    World now reports six pan LFO sites, Peaceful Days the folded transpose, Memories of Green the `$DC`
    envelopes) and the CT native export (65,920 bytes, driver=ct).
  * STILL OPEN after this round: pitch modulation (pairing law measured: even voice modulates odd, 1<-0/
    3<-2/5<-4, masks 42->10->2->0, voice 0 noise-modulated) -- implementation not started; the FF4/5/6
    pan-slide BAKE for the user's ruling; the flute's one-octave source-row anomaly; the CT writer's
    percussion +99.6 c delta (cause settled: runtime track transpose, not a second kit entry); the corpus
    audit's other dropped classes ($E8 one-time duration 228 sites/17 songs, in-stream end 114/16,
    $F7/$F8 echo fades 94/91, `$D2/$D3`+`$D4/$D5` invisible to the census); and the fixture drift
    (`CTSNES/999 Lavos Stirs.spc` came back from a foreign pack in the 17:45 restore, so
    make_ct_rom_slot_map.py's canonical check refuses song 52 -- regenerate only after the capture
    question is settled).

2026-10-20 CT round, fourth entry: pitch modulation (the user's highest-value item) implemented
  * THE MEASUREMENT (Mesen oracle, scratch/ct/pm_report.md): PMON reads 42 -> 10 -> 2 -> 0 on `999 Voice of
    Lavos`, i.e. three adjacent S-DSP pairs (1<-0), (3<-2), (5<-4) with the EVEN voice as the modulator,
    released one by one by the driver; voice 0 runs NON=1 (the noise generator) and is voice 1's modulator;
    the driver's dp $89 shadow is the request, the DSP's PMON register the authoritative pairing. The oracle
    also established the check's limit: PMON acts inside the carrier's sample fetch, so it never appears in a
    pitch register -- the measurable trajectory is the driver's own software pitch (the $C9 vibrato /
    portamento the converter already emits).
  * WHAT LANDED: (a) the `$D2`/`$D3` and `$D4`/`$D5` classes now carry census tallies and per-site
    diagnostics, and each `$D2` site is checked against the hardware pair law -- "hardware pair (track t-1
    modulates track t)" for an odd t>0, a WARNING otherwise -- because the class had been emitted with NO
    tally, which is how it stayed invisible in the corpus audit and in this song's report; (b) the Player's
    dynamic allocator now grants a pitch-modulated (carrier) track only an ODD voice, on the free scan AND
    the steal scan, so the S-DSP modulates it by the voice below rather than by an unrelated neighbour (if
    every odd voice is busy the note drops and is counted -- the honest loss); OneToOne sessions (FF7 and
    the SNES rows, which is what this app plays these songs on) already seed track t -> voice t and keep the
    measured pairing. The song's model measures exactly three `$D2` sites on tracks 1/3/5, no `$D3` (the
    driver clears the mask with the pair lifetime), and the single `$C4` NoiseOn on track 0.
  * VERIFIED: tests/ct_snes.cpp section U (three carriers on 1/3/5, no 0xC7, noise on track 0, all three
    named as hardware pairs, zero warnings) -- ct_snes 484 checks / 0 failures; tests/playback_window.cpp's
    dynamic-allocation case (a carrier whose free-voice order would be voice 2 must get voice 3) with a
    RECORDED NEGATIVE CONTROL: with the rule disabled the same binary reports "carrier track 2 -> voice 2"
    and fails 2 checks, with it restored voice 3 and 0 failures (121 passed); full ctest 137/137 green.
  * REMAINING, unchanged and named: the FF4/5/6 pan-slide BAKE for the model pan LFO; the flute's one-octave
    source-row anomaly; the CT writer's +99.6 c percussion delta (cause settled: runtime track transpose);
    the corpus audit's other dropped classes ($E8 228/17, in-stream end 114/16, $F7/$F8 94/91, D2/D3 now
    visible); the fixture drift on `999 Lavos Stirs.spc`; and Phase 2 of the ct output driver (cross-game and
    the per-song supplied-base tables).

2026-10-20 CT round, fifth entry: the FF6 pan-LFO bake (the user's pan ruling) and the FF4/FF5 native path
  * THE RULING (recorded in scratch/ct/ROUND_RULES.md): "Panbrello must be baked with pan slides that
    FF4/5/6snes use if those are the output drivers". What the writers actually have: FF4 and FF5 have
    NATIVE pan LFOs (FF4 `$D9`, FF5 `$DB`/`$DC`), and their writers already carry a model 0xBC/0xBD
    natively -- the round rules' rule 4 says native is right where the target has it, and it is cheaper and
    exact, so nothing is baked there. FF6 has NO pan-LFO command, so the FF6 writer now bakes the model pan
    LFO into a chain of FF6's own `$C7 PanFade` steps: one step per about period/8 model ticks (eight
    segments per LFO cycle, never shorter than 6 ticks, widened so a single LFO cannot exceed 120 steps),
    the triangle sampled at each step, each step's length carrying the time since the last, and the chain
    closed back to the track's centre pan when the model's `0xBE` arrives. The report COUNTS the steps and
    their byte cost ("N x a model pan LFO baked into this target's own $C7 PanFade chain (3N byte(s))"),
    because baking spends the fixed song region; a song that does not fit still refuses by name.
  * VERIFIED: tests/ff6_spc_export.cpp section 11 injects a pan LFO into the measured FF6 song's model
    (`316 The Prelude`), exports through `exportSnesSpc("ff6", ...)`, and checks the report names the bake
    and NOT a dropped PanLfo class, then re-imports the written bytes and finds 233 `$C7 PanFade` steps
    whose pan range is 0..112 -- a moving chain, not one static pan. ff6_spc_export: 139 checks / 0
    failures (was 132); the FF4 and FF5 export gates stay green (223 and 485 checks). Full ctest 137/137.

2026-10-20 CT round, sixth entry: the percussion transpose (the CT output proof's +99.6 c delta)
  * CAUSE SETTLED BY THE ORACLE: the base plays the drum at kit key 68 where the written file played 67;
    "a different kit index with the same SRCN" is ruled out by code (the percussion re-key routine is
    byte-identical and addresses the kit at fixed $F120/$F121/$F122, the kit table is byte-identical, its
    only SRCN-37 entry is drum 2 at key 67, and both traces keyed SRCN 37 with pan 80) -- so the cartridge's
    percussion path carries the track's RUNTIME TRANSPOSE, which the import had folded into melodic keys
    only (our drum notes are key 60+index through the kit row's own key).
  * FIXED: inside a CT percussion section the converter emits the track's transpose as a model 0xC0 (and
    $DA relative sums accumulate into it), states it when the section opens at $FB if it was set before,
    and resets it to 0 at $FC. Model drum keys stay 60+index; the Player applies 0xC0 in its modulation
    stage (multiplying the voice's pitch), so PLAYBACK sounds the kit pitch shifted by the transpose
    exactly as the cartridge does (measured: drum 7's kit pitch 3931 sounds 4164 = +100 cents on the song
    whose percussion track carries $D9 +1), and the ct writer turns the 0xC0 back into $D9 before/inside
    the $FB section so the WRITTEN file carries it too.
  * TESTS ADAPTED, NOT WEAKENED: the corpus guard now allows a 0xC0 ONLY on a track that plays the
    percussion kit (a melodic 0xC0 is still the double-transpose defect and still fails: 0 melodic
    events across the 92 captures); the percussion register expectation is the kit pitch shifted by the
    model's own transpose values (the two integer pitch tables can differ by one register unit, so the
    comparison has a 2-unit tolerance). ct_snes 484 checks / 0 failures; full ctest 137/137.
  * Mesen re-verification of the written file's drum register was dispatched to oracle-mesen (export 102
    Chrono Trigger from the current build, trace base vs written); the result is reported when it lands,
    and docs/94 section 6I says exactly that rather than claiming the re-measurement.

2026-10-20 CT round, seventh entry: the percussion transpose is VERIFIED IN MESEN (delta 0.000 cents)
  * oracle-mesen re-exported 102 Chrono Trigger from the current tree (69a2983) and traced base vs written:
    the base's 91 kit key-ons on SRCN 37 (kit drum 2, key 67, pan 80) all sit at pitch register 5738; the new
    written file's 119 key-ons on the same kit entry all sit at 5738 too -- 0.000 cents, where the old
    artifact measured 5416 (+99.984 cents). The written stream carries exactly five $D9: D9 01 before each
    of the three $FB sections and D9 00 before each $FC reset (the transpose stated for the kit, cleared for
    the absolute melodic keys); the export's dropped list has NO transpose class, and the container boots
    with 8 voices and identical DIR/payload identity at connect and end (51/51 base, 57/57 written).
  * New artifact: scratch/ct/out/ct_102_r2.spc, 65,920 B, sha256 7e882e88...; report section appended to
    scratch/ct/ct_output_mesen.md.
  * STATUS: the code and docs for this are committed (69a2983); the promoted dist package still carries the
    previous build (086787b) because a user-launched build-ui akseq-qt (pid 41476, 20:18) holds the link --
    package_dist refuses with LNK1104 as it should, and a managed background waiter will run it when the app
    closes. Nothing is killed and no stale exe is copied over dist.
  * FLUTE, recorded for honesty: the "one octave" note is about the SAMPLE's recorded pitch versus the note
    name (recorded fundamental at unity 883.3 Hz against the tuning word's unity key 69.07): the row's
    stored pitch is the game's own, our key->register arithmetic mirrors the driver's (base key 69, the same
    law validated on FF5/FF6), so playback transposition matches the cartridge; the user's reported CLICK was
    the loop, whose source seam is clean (0.48x) and whose playback now uses the exact-divisor rate. No code
    change was made for the octave note and none is claimed.

2026-10-20 CT round, eighth entry: Voice of Lavos audit — APU-generated sound supported exactly
  * THE USER'S REPORT: samples in Voice of Lavos "streaming off the CPU or streaming off the APU and
    realtime-updating the ARAM", affecting the pitch modulation's timbre. MEASURED with Mesen 2 via the
    repo's MCP launcher (scratch/ct/aram_stream_probe.py, aram_stream_probe2.py): NO DIR-referenced music
    sample payload is rewritten during the song. The live ARAM traffic is (a) the echo ring $8900..$F0FF
    (the S-DSP echo unit, already modelled), (b) the resident PWM pulse at $1DC2 (slot 16, the one the bank
    already carries as its "PWM pulse (instrument 16)" row -- this song does not play it), and (c) the
    driver's software LFO/pan/volume state at $F2xx..$F5xx ($F340 countdown, $F360 semitones, $F3E0 step,
    $F4C0 accumulator, $F540 shadow). What DOES stream and drives the pitch-modulation timbre is the APU
    NOISE GENERATOR: voice 0 is NON=1 for 305 frames and modulates voice 1, and the FLG clock is NCK 16
    (500 Hz) then NCK 19 (1000 Hz) -- the PSX grid's nearest are +555 and -531 cents away, which is the
    audible difference.
  * BUILT: the S-DSP noise clock law is now shared in akseq/chip/snes_noise.h; the model carries the APU's
    own clock (0xAC bit 7 + 5-bit NCK, un-flagged operands keep the FF7 PSX-clock meaning); the Player runs
    the generator at the exact APU rate (ChipState::setSnesNoiseRate, phase-accumulated LFSR); the FF6/FF4/
    FF5 writers write $CF/$DF/$DD back unchanged (mask the flag; a PlayStation-sourced model gets the
    inverse). The report prints both the APU rate and the PSX-clock error per site.
  * VERIFIED: tests/ct_snes.cpp section W (model carries NCK 16/19 flagged; same-game ct export re-imports
    with the same NCKs -- 492 checks / 0 failures; CLI report shows "FLG.NCK 16 (500.000000 Hz) carried as
    the APU's own clock ... nearest PSX clock 36 (689.062500 Hz, 555 cents error)"); tests/spu_hardware.cpp
    (499 LFSR steps in one second at 500 Hz, 999 at 1000 Hz, PSX clock 36 still 689 -- register path
    unchanged); full ctest 137/137.
  * STILL OPEN on this song: the two 102.63 Hz vibrato sites are quantised to FF7's fastest representable
    form (the driver itself writes pitch once per frame, so its audible modulation is the frame-rate alias;
    reproducing that exactly needs a driver-update-rate-aware LFO, not done yet). Recorded, not claimed.

2026-10-20 CT round, ninth entry: Voice of Lavos noise channel — modulator voices are silent directly
  * USER: "the noise channel Track 1 sounds like 3 or 4 octaves lower than what it should be ... I know
    that's a noise generator enabled channel." MEASURED against the cartridge trace: the PMON modulator
    voices 0/2/4 (they modulate 1/3/5) have VOL L/R = 0 on EVERY frame; the carriers carry the level.
    PMON reads the voice output BEFORE the volume, so the driver runs the modulators silently. Our model
    carried their $C4 levels (track 0 = 16/127), so the app played the noise generator directly as a
    500 Hz-stepped rumble 3-4 octaves below the carrier -- the reported symptom.
  * FIXED: in the V4-CT converter finalization, a track whose voice is the modulator of a 0xC6 carrier
    has all volume/expression events zeroed (0xA3/0xA8 operands, 0xA9 fade target), with a per-track
    diagnostic; the PMON path is untouched (pre-volume output). Verified: report names the three track
    pairs; tests/ct_snes.cpp section W pins the zeroed set {0,2,4} and that carriers keep their volume
    (494 checks, 0 failures); full ctest 137/137.
  * Also in this round (uncommitted before): the S-DSP noise clock is carried exactly (0xAC bit 7 + NCK),
    the Player runs the APU generator at the exact rate (500/1000 Hz here; PSX nearest +555/-531 cents),
    and the writers write $CF/$DF/$DD back unchanged. Mesen ARAM audit: no music sample payload streams
    in this song; the live ARAM traffic is the echo ring, the resident PWM pulse (slot 16, unused here),
    and the driver's LFO/pan state at $F2xx-$F5xx. Recorded in docs/94 6D2/6D3.
  * STILL OPEN on this song: the two 102.63 Hz vibrato sites are quantised to FF7's fastest representable
    form (the driver writes pitch once per frame, so its audible modulation is the frame-rate alias; a
    driver-update-rate-aware LFO is not implemented).


2026-10-20 late FF5 PSX modulation round, correction 3 (the user: "when it gets high it's supposed to delay
slightly and have an LFO for vibrato"). The held high note's 11592/11692 alternation is a STREAMED VIBRATO, not
quantisation noise, and a run-level model cannot express it (the same run holds the slurs on both sides). The
importer now detects VIBRATO STRETCHES inside a run: fast (<=40 model ticks) + large (>=0.003 wheel) reversals;
the stretch centre is carried as A4/D8 (local linear, one-cycle median-spacing window), depth = median leg
half-swing, rate = median half-period, and B4 is armed at the note start with the stretch's own DELAY plus B6 at
its end. Measured 218: vibrato 46, b4 4, slide 583, a4 100, d8 89; the flute at 4:55.53 arms B4 delay 112 ticks
(~1.6 s, after the ~1.36 s ramp), rate 3, shape 9, depth 9. 103 still arms 31 B4/B5 arms and its rendered
vibrato check passes; tracks 6/7 carry the 3:46.87-3:48.22 A4 staircase. ps1seq_import 247 checks 0 failures;
full ctest 137/137 on build-verify. Docs: docs/110 9.2. NOTE: the packaged app still needs a relink/package
(the user-launched build-ui instance holds the link); importer and tests are built and green.
2026-10-20 late FF5 PSX modulation round, correction 2 (the user: "the flute at track 1 measure 108 4:55.53 is
freaking out and playing incorrect notes"). Fixed in core/src/codec/psx/sony_seq_import.cpp:
  * The long flute note at source tick 205560 is a held bend (centre dither, one ramp up, hold, back). Round 4
    counted the REGISTER QUANTISATION (8191/8193, then 11592/11692 - 100-unit steps every 80 ticks) as vibrato
    and carried a least-squares "centre" over a multi-gesture run; the line drifted into the upcoming ramp, so
    the note started a major third sharp and kept climbing (measured: A4 +3/-2/+1/-1, B4 depth 0x90 ~±150c).
    Fix: 4%-of-wheel reversal deadband (above the 100-unit quantisation), depth from the MEDIAN half-swing
    between reversals (not the run's global range), and a local-linear centre whose window comes from the MEDIAN
    reversal spacing (not the mean, which could see the ramp before it started).
  * Measured 218: vibrato 162/b4 12 -> vibrato 0/b4 0, slide 629, a4 132, d8 123; the flute's centre window
    carries no pitch event before the ramp, its keys are 76,77,76,77,79; the ending gestures are A4/D8
    staircases. 103's 25 genuine streamed vibrato runs still arm B4/B5 at the shape-correct rate/depth.
  * Tests: ps1seq_import 244 checks 0 failures; [3b2] now also pins the flute window/keys/no-arm and the
    channel-6+7 bend gesture (>=2 tracks, positive net A4 semitones). Docs: docs/110 §9.1.
  * NOT YET VERIFIED IN THE PACKAGED APP: a user-launched build-ui\ui\akseq-qt.exe held the link during this
    round, so the app relink/package must happen after it closes (the importer and tests are built and green).
2026-10-20 late FF5 PSX modulation round (the user's follow-up: "vibrato is missing except for that one weird
spot in Silent Beyond", "the slurs aren't playing … no pitch bend parsed … vibrato erroring out where there should
be slurs"). Both defects were real and are fixed in `core/src/codec/psx/sony_seq_import.cpp`:
  * B4's rate code now uses the SHAPE's own LFO loop length (square 2 / triangle 16 / sine 39 entries:
    hz = (6.25*39)/(code*loopLength)). The old shape-blind 6.25/hz played streamed two-level vibrato at ~61 Hz
    instead of ~4.5 Hz - the "missing vibrato". Measured/asserted: 103 Four Valiant Hearts arms B4 for
    ~4.5 Hz and B5 for the source's ±10-cent swing (oracle PITCH alternates 3438/3458 every ~110 ms).
  * Vibrato vs slur is now RATE-based (>=4 reversals with mean half-period <=30 model ticks). The old "any
    direction change" rule turned every slur (bend up and back) and every held-bend dither into a huge B4
    warble: the "vibrato erroring out where there should be slurs" and "no pitch bend parsed".
  * A vibrato on a moving centre is decomposed: the least-squares trend is carried as A4/D8 and only the
    residual oscillation as B4/B5. Silent Beyond's ending ramp+hold gestures now emit pitch-bend movement
    (218: a4 78 -> 192, d8 77 -> 223; the ending's A4/D8 were zero before) instead of four giant B4 arms.
  * FF1 Origins unchanged in kind (90 B4 arms, 6 square runs) and still imports.
  Tests: ps1seq_import now 236 checks 0 failures, with new guards [3b2] (103 rate/depth, 218 ending A4/D8) and
  cases (f) triangle rate through the 16-entry loop, (h) a single up-and-back bend is a slur with no B4,
  (i) slur-under-vibrato decomposition. Docs: docs/110 §9 (correction + measurements). Full ctest/selftests
  re-run before the commit; repackaged with tools/package_dist.ps1 -BuildDir build-ui.
2026-10-20 evening PSX SNTp playback-fidelity round (the user's eight-defect list: CT Huh!/Ruined World/People, FF6 Gau/Techno/Slam Shuffle/Fanatics + Tose reverb documentation)
  * MID-NOTE 0x88 = PITCH BEND (docs/112 §1). The handler retunes every voice the track owns, so a write inside
    a held note is a bend; the old import baked 0x88 into the NEXT note's key only. Carried now as instant
    A4 length-1 steps for sparse retunes, an A4 per whole-semitone crossing for sampled ramps, and
    B4/B5/B6 for periodic runs (>=3 reversals). Measured: Huh! six writes at ticks 18..48 = +2..+15 st
    (oracle PITCH 2475->5890 = 2.38x); Gau's vibrato triangle +/-16 c; People's tracks 5/7 bends. App-side
    verification through the debug seam: pitch steps +1,+4,+7,+10,+13 st, no intermediate values (instant).
    Huh! is a pitch bend, not a slur: SNTp has no slur opcode (docs/110 §4.4 answers the user's question).
  * RUINED WORLD'S SY77 ATTACK was the PORT'S ENVELOPE, not the ADSR bytes (docs/112 §2): CT's ADSR is the SPU
    hardware ADSR (copied verbatim); chip::spu::Ramp applied the exponential-attack quartering at reset()
    instead of only above 0x6000, so ADSR1=0xB9FF took 262,136 samples (5.95 s) where the oracle's ENVX
    takes ~114,664 (2.60 s). Fixed in chip/spu_adsr.cpp (dynamic quartering in tick()); test_spu_adsr pins
    the slow pad (114,000..116,000) and the fast cases (5/63 samples).
  * PER-INSTRUMENT PAN (record +3) measured on the oracle: Techno maracas (94) 388/732 = 0.530, Fanatics
    jingles (50) 627/788 = 0.796, centre 719/719. Imported as a combined per-note AA + A8 scale.
  * SLAM SHUFFLE / FANATICS "JUMBLED" = SAME-TICK LOOP-MARK ORDER (docs/112 §5). A track can end a section
    and begin the next on one tick; 0x85 runs before the following 0x90..0x97. The old lower_bound/upper_bound
    insertion put closes after starts at that tick, so the Player's LIFO closed the WRONG loop (the counted
    390..582 intro stayed open). LoopPair now records startSeq/endSeq and the lane assembly inserts all
    closers (stream order) then all starts; loopPoint/loopEnd are the OUTERMOST infinite pair. Verified by
    a driver-slot simulation (Slam 499 notes / first 3736 ticks, Fanatics 404 / 1200), the Player's expanded
    timeline (499 / 403) and the oracle (497 key-ons in 40 s). tests/sntp_import [7] pins the order, the loop
    point and the counts.
  * FF9 TARGET: A4 does have a speed operand (length; docs/109 §4) - nothing missing on the input side; the
    V3 writer's fillTrackGaps advances the byte clock by a note's whole gate, so model automations inside a
    gate are written after it (export shows no pitch movement; the app Player is correct). Named in docs/112
    §6 as a separate writer round, not hidden.
  * NOISE LAYER IMPLEMENTED (docs/112 §7): 0xA0 is the chip-wide NOISE CLOCK (SPUCNT bits 8..13, not a
    reverb work area), carried as model 0xAC; the 0x8C explicit-voice trigger (Slam Shuffle 8C 0500 at
    tick 6) now becomes a synthetic noise track - C4 NoiseOn + a long note on a dedicated articulation
    with the measured envelope ADSR1 0xBE0F / ADSR2 0 / volume A3=1 A8=63. stats.programs still counts the
    source records (987/762); stats.noiseNotes counts the synthetic note and the corpus test asserts
    modelNotes == sourceNotes + noiseNotes. Measured: Slam Shuffle model is now 10 tracks / 517 events;
    the render's 0.2-4 s window has the noise bed's slow attack (RMS 0.000054 -> 0.000333) where it was
    silent before. The release-mask 0x8C form stays dropped/counted (no corpus user).
  * TOSE REVERB PRESETS DOCUMENTED (docs/113, documentation only): table 0x8005BF88, stride 0x44, 36
    presets of 67 bytes, byte-identical in ff6.psflib and ct.psflib; all 36 blocks printed with raw hex
    and 33 u16 words; measured usage (FF6 presets 12/15; CT 0x61, 15x6, 17/20/22/35 x1); the current
    reverbTypeForSntpType mapping is named a choice, not a table match; the 0xA3 wrapper's inner copy
    guard (state 7/8) is marked OPEN.
  * STILL OPEN: SEQ+VAB instant-bend parity check app-side (Sony importer already emits A4 length 1 +
    D8 residual); the FF9/V3 writer places mid-note control events after the note's written gate (the
    app Player is correct; named for its own writer round); the noise track does not restart at a
    transport loop wrap. Tests: sntp_import 2,731 checks 0 failures (was 2,724; [7] added), test_spu_adsr
    265,018 checks 0 failures; full ctest and selftests re-run before the commit. Docs: docs/112 and
    docs/113 new, docs/README and this file updated.

2026-10-20 Streamed-sample / pitched-noise round (docs/94 section 6D4; the user's noise-generator clock complaint)
  * THE USER'S COMPLAINT, FIXED: "please correct the clock speed of the noise generator for the CT driver,
    it's not playing the right pitch. I told the last LLM 3 times and it ignored it." The previous round
    made the MODEL right (V4/V4-CT converter emits `0xAC` with bit 7 + the S-DSP NCK; tests/ct_snes section
    W proved it) but nothing checked the PLAYER's copy: `player.cpp`'s `0xAC` cue builder did
    `e.operand & 0x3F`, which deletes bit 7, so the flagged operand fell through to `setNoiseClock()` and
    the NCK's numeric value was applied as a PSX clock -- NCK 16 (500 Hz) played as PSX clock 16 =
    **21.5 Hz** (and NCK 19 as 21.5 Hz too; the low two clock bits are fractional). About 4.5 octaves low.
    Fixed by carrying the operand byte (`& 0xFF`); `apply()` already branches on bit 7. MEASURED in
    tests/playback_window.cpp: flagged `0x80|16` vs plain `16` now differ in 175,652/176,400 samples and
    the middle second has 558 vs 25 level transitions (~22x); negative control on the reverted line: 0
    samples differ, 25 vs 25 transitions, 2 checks fail. Committed 0808a67, pushed; full ctest 137/137.
  * THE STREAMED-SAMPLE QUESTION, MEASURED (the user's "ARAM modified noise sample ... 79 sample sound ...
    MUST be updating in real time"): a per-emulated-frame Mesen 2 capture (new
    tools/capture_streamed_sample.py, headless via tools/mesen_launch.ps1, survey + frame-exact focus
    modes) over **12 fixtures, 31,773 emulated frames (8.8 emulated minutes), 9,839 complete state
    samples**: NO played DIR slot's payload is rewritten anywhere. Named set: FF6 "Strong Wind"/ff6-s03
    slots 3+4 (the PMON noise modulator SRCN 4 at pitch 689..2589 and its carrier) static; FF6 "Slam
    Shuffle"/ff6-205 slots 1-7 (incl. SRCN 7 at 12384/24576) static; FF5 "Musica Machina" 8 played slots
    static; CT "999 Voice of Lavos" slots 1/4/6/32/33 (incl. the 45-byte slot 4) static. Eight more CT/FF6
    ambient SFX rips (Blackbird Outside, Earthquake, Rain and Flowing Water, Tsunami, Fall of Zeal, Ocean
    Waves, Time Vortex, Rumbling) all static too. The only animated sample-area payload in the corpus is
    CT's RESIDENT PWM PULSE slot 16 ($1DC2/$1DCB): rewritten once per emulated frame (59.05/53.87 Hz on two
    runs, median interval 1 frame), 31 duties 33..63 of 64, triangle period 19.87 frames = 3.025 Hz
    (reproduces docs/94 section 6's 19.716/3.048), never played by any of the 12 fixtures and already
    modelled by PwmPulse. The other "animated" spans are the S-DSP echo ring and stale DIR entries aliasing
    driver variables (ff6-205 slot 74's `$F86C` byte cycle is unplayed). So the pitched-noise instrument's
    sample is STATIC; the real-time thing was the APU noise generator, whose clock the fix above repaired.
  * BUILT: `AkaoBank::StreamedSample` (the PwmPulse pattern generalised: loopAddress/attackBytes/
    updateHz/staticFrame/frames), `Player::applyStreamedSampleFrame` + the render-loop wake (exactly like
    `applyPwmFrame`), and the measured data as code: tools/make_streamed_sample_table.py ->
    core/include/akseq/codec/snes/streamed_samples_generated.h (12 capture rows, 42 played-slot rows all
    static, 1 animated row = the resident pulse's 63 captured 45-byte states) with hard count checks and
    provenance registered in tools/check_generated_provenance.py. `buildSnesSpcSlotBankForImport` joins a
    snapshot by WHOLE-FILE sha256, records `AkaoBank::streamedCapture` and appends the measured verdict to
    the `--report` bank line ("streamed-sample capture: Voice of Lavos -- 5 played sample slot(s) measured
    STATIC over 630 emulated frame(s) ... the only animated ARAM payload ... resident PWM pulse (slot 16,
    63 captured state(s) ...)"). The generic attach seam (kind 1) is wired and refuses a capture that does
    not fit the row's geometry. EXPORT TRADE stated in every report: SNES target = the unmodified driver
    performs the rewrite, no animation is written, base snapshot bytes stay; PSX target = the STATIC
    representative frame (the bank's own sample bytes) is the sample.
  * VERIFIED: new tests/streamed_samples.cpp, **91 checks, 0 failures** -- generated-table integrity (all
    42 played rows static, the pulse row's 63 5-block states/static representative), real banks (CT/FF6/FF5
    carry no animation, report the measured verdict; the SRCN 4 row's source bytes hash to the capture's
    static payload; an uncaptured CT snapshot inherits nothing), the animator fed the real captured states
    and real row geometry (80-byte row -> 64-byte loop run, decoded high-run 58..111 of 112 = the driver's
    33..63 duty range) plus three refusals, the Player A/B (animated vs static: 132,102/132,300 samples
    differ; spectral flatness reference 0.2205, static 0.0193, animated 0.0633 -- moves toward the user's
    wave/noise2.wav; negative control byte-identical), and the SNES export (real ff6-102 export with a
    streamed row attached: trade line present, base sample bytes + DIR entry verbatim). Full build-crash
    ctest re-run before the commit.
  * HONEST LIMITS: no shipped song attaches an animation (the capture found none), so the animator is
    exercised by the tests and the captured resident-pulse states; the Player's noise-character A/B is
    synthetic by necessity (the user's reference audio is the required character, and the capture is the
    evidence no song needs it today); the replay is not frame-locked (two runs matched 89/261 voice rows),
    so captured frame numbers are per-run and the pulse's captured sequence is evidence, not a bit-exact
    cycle; FF6/FF5 windows were 129.7 s (still sounding); FF5's V3 noise clock is still quantised
    (`$DD -> 0xAC {a & 0x3F}`), the same class of defect for a different driver, recorded not fixed blind.

2026-10-20 Streamed-noise follow-up: the user's correction, implemented (docs/94 section 6D4.6)
  * THE USER: "you still have not gotten that streaming noise to work. And when I say 'Streaming noise' I do
    not mean water, I mean a noise sample that is streaming its contents through ARAM." Accepted as the
    correction: the 12-fixture capture measures `.spc` PLAYBACK (SPC700 only), and a snapshot cannot carry
    the game side's ARAM streaming -- the static verdicts of 6D4.2 are about the SNAPSHOT, not the game.
  * WHICH SAMPLE, measured: the AKAO resident SFX noise sample -- 45 BRR bytes = 5 blocks = 80 samples (the
    user's "79-sample sound"), loop at byte 27, payload sha256 88e538cc12c650ed..., byte-identical in FF6
    "Strong Wind" slot 4 (the PMON noise modulator), FF5 "Musica Machina" slot 4 and CT "999 Voice of Lavos"
    slot 4 (the user's channel 5); 9 played-slot rows across the 12 fixtures carry it. The join is that
    payload sha256, not a slot number.
  * IMPLEMENTED THE TRADE: `buildStreamedNoiseAnimation` (play/streamed_sample_animation) and the bank
    builder now recognise the sample by its payload sha256 and attach `AkaoBank::StreamedSample` to its row;
    the Player replaces ONLY the row's loop region once per emulated frame (60.0988 Hz), so attack/pitch/
    envelope/pan are untouched. The stream's CHARACTER is the user's own reference `wave/noise2.wav` (0.94 s,
    44.1 kHz mono, sha256 3a4c2629...), embedded in the generated table as 64 deterministic cuts resampled
    and PSX-ADPCM-encoded onto the row's exact loop block run; the generator hard-checks the sample's
    identity/families/loop and the reference's sha256 and refuses a different character. SNES export writes
    NO animation (the game's own driver/CPU streams; base snapshot bytes stay); PSX export carries the
    captured STATIC sample; both reports state the trade.
  * VERIFIED: `tests/streamed_samples.cpp` now 112 checks / 0 failures. Real CT 999 bank carries exactly one
    streamed animation (the noise row: 80-byte PSX row, 48-byte attack, 32-byte loop run, 64 frames); a
    real-song A/B (modulator/carrier tracks 2-5) differs in 175,774/176,400 samples with the stream ON vs
    the static sample, two static renders byte-identical (negative control); tone-vs-reference A/B keeps
    flatness 0.2205 reference / 0.0193 static / 0.0633 animated. Full build-crash ctest re-run and the
    package rebuilt/verified below.
  * HONESTY: the frames are SYNTHESISED from the user's stated reference character, not a byte capture of
    the driver's stream (a snapshot cannot show that stream); the sample IDENTITY is measured. Recorded in
    the generated header and the bank report in those words.

2026-10-20 Streamed-noise follow-up (FF5 route): the generic auto-bank builder now joins the instrument too.
  The streamed-noise implementation (c828b4f) attached through the slot-keyed bank, which FF6/CT `.spc` opens
  use; an FF5 `.spc` opens through buildSnesAutoBankForImport and therefore played the resident noise sample
  statically. The same content join (payload sha256 88e538cc..., 45 B / 80 samples) is now applied in the
  auto-bank builder as well. VERIFIED on the built app: the FF5 "Musica Machina" `--report` now says
  `1 streamed-noise row(s): the resident SFX noise sample's CONTENTS are streamed by the Player ... the
  bank's bytes stay the captured static sample, which is what an export carries`, so all four round test
  songs stream in the Player and keep the captured static sample for exports.
  TREE NOTE: the full build-crash ctest for this increment is 137/138 with loc_catalog failing on another
  workstream's committed locale work (a key present in the source table but missing from the generated
  catalog); streamed_samples (112 checks), spu_hardware, playback_window, ct_snes, snes_sample_transplant and
  the four *_spc_export tests pass. Last full green suite on this branch: 138/138 at c828b4f. Packaging and
  shipped-exe verification re-run after this commit.

2026-10-20 Streamed-noise package: 8Cetra-3417ad7-win64.zip sha256 414A3C80..., promoted to dist\\8Cetra; shipped exe re-run on all four fixtures (report shows 1 streamed-noise row each, exit 0), PSX export states the static-representative trade, SNES export keeps base bytes and states the driver-streams trade. Build-ui package isolation checks green (77/77 ui-strings both locales, selftests PASS).

2026-10-20 Streamed-noise close-out: full suite green + the Mesen register comparison
  * FULL CTEST GREEN: `ctest --test-dir build-crash` -> 138/138 passed (150 s). The earlier 137/138 was a
    STALE BUILD TREE, not another workstream's regression: `locgen` writes the locale catalog into the build
    tree, and the build tree's copy predated the other workstream's locale commit, so `loc_catalog` compared
    source catalogs against a stale generated table (1535 vs 1536). Regenerating it (akseq_loc_catalog) and
    rebuilding `loc_catalog` makes it pass; after a full build the same tree is green. Named because the
    first reading was wrong and a stale artifact must not be reported as someone else's defect.
  * THE MESEN REGISTER COMPARISON (objective item): the captured hardware timeline for 999 Voice of Lavos
    vs the converted model -- FLG.NCK 16->19 at hardware frame 236 (3.93 s) vs model tick 384 = frame 240.4
    (4 frames / 66 ms later, MATCH within the capture's own frame quantisation); PMON mask 42 then
    10/2/0 at frames 334/335/337 and NON 1->0 at 337 vs the model, which emits three 0xC6/one 0xC4 at tick 0
    and NO offs: the model keeps the noise modulation alive after hardware clears it, NAMED as the next
    measurement (driver's clear-on-voice-end rule), not guessed.
  * Re-verified on the shipped package (8Cetra-3417ad7): all four fixtures --report exit 0 and state the
    streamed-noise row; PSX export states the static-representative trade; SNES export keeps base bytes and
    states the driver-streams trade; selftests 15 run/0 failed/0 skipped; ui-strings 77/77 both locales;
    full build-crash ctest 138/138.

2026-10-20 The streamed noise was enabled and INAUDIBLE: the reference recording is quiet (level fix)
  * USER: "are you sure you enabled it? Singing mountain sounds like a tone and not a noise sound. the voice
    of lavos' second track is still not being modulated by the noise in track 1". The join/animation/writes
    were present; the result could not be heard because `wave/noise2.wav` peaks at 255/32767 (rms 152.9) and
    the bank wrote its cuts RAW over a near-full-scale sample: ~-39 dB of "silence" every frame.
  * MEASURED BEFORE: Singing Mountain `301` noise channel solo rms 5.7 (tonal tracks 300..1000); Voice of
    Lavos `999` track 4 (a sample-4 voice) rms 6.5; captured noise row rms 13,402.6 vs streamed frames
    117..180; the PMON pair fed by a sample-4 modulator was the weak one -- the cue was there, its input was
    silent.
  * FIX: `capturedRowRms` decodes the row's own PSX-ADPCM and `StreamedNoiseRequest::targetRms` applies one
    gain to every frame (the reference's own variation preserved, peaks clamped); both bank routes pass it.
  * VERIFIED AFTER: streamed_samples 117 checks / 0 failures (row 13,402.6 / frames 13,381.7 / bank frames
    13,381.7 / negative control 153.5 = -38.8 dB); Singing Mountain noise channel 579..795 rms per second;
    Voice of Lavos track 4 6.5 -> 623.75 and every PMON pair still changes 263k+/264.6k samples; full ctest
    139/139. Package rebuilt; --report lines re-checked on all four fixtures.

2026-10-20 Mute is a level, not a key-off: a muted modulator still drives PMON.
  Repro: Voice of Lavos tracks 0+1 with track 0 muted -> PMON changed 0 of 352,800 samples (carrier unmodulated).
  Fix: a track that feeds a carrier PMON is kept keyed and silenced by zeroing its levels/bases (unmute re-derives
  from gain/pan); other muted tracks keep the click-free key-off. tests/mute_solo.cpp +2 checks (muted modulator
  94.7%, channel-volume-0 modulator 94.7%; 7 checks/0 failures); real-song probe 0% -> 99.6%; full ctest 139/139.

## The NDS / Nitro round: 2SF + SDAT/SSEQ/SBNK/SWAR (2026-10-21, docs/121)

The user's round: research the Nintendo DS sound format and ship a working NDS input driver, with the
effect lanes/typed nodes any new feature requires, exporting to the FF9 target by default. Three sets in
the workspace (`DS/CT`, `DS/FF3`, `DS/FF4` — 186 `.mini2sf` songs and three `.2sflib` libraries) are now
first-class: they open from the Open dialog and the folder Song List, play through the existing Player,
and export to the FF9 writer.

**What landed** (commits `e74fcc5` doc, `9eabd43` container, `c9dd499` input family, `a7d65bb` UI,
`c851182` B0 + effect docs):

* **Container.** `core/src/psf/psf_file.cpp` reads PSF-family version 0x24: the program is
  `u32 loadAddress, u32 dataSize, data[]` (not a PS-X EXE), a `.2sflib` carries the SDAT archive and a
  `.mini2sf` is ten bytes whose 2-byte overlay is the SDAT INFO/SEQ record index. `psf::Program` now
  carries the song overlay out of the merged image, and a chain that mixes PSF1/2SF is refused.
* **Input family.** `core/src/codec/nds/` — SDAT archive, SSEQ decoder (the measured 256-command table,
  WAIT-only clock, CALL/RETURN inlining, infinite-loop proof), SBNK/SWAR/SWAV bank transcode (IMA decode,
  PSG synthesis, native-rate PSX-ADPCM with a per-song ARAM budget policy) and the model mapping
  (velocity baked into A8, squared level law, bend as C0+D8, ADSR inverted, loops as C8/CA, dry reverb,
  everything else counted and named). Drivers `ctds`/`ff3ds`/`ff4ds` plus a general `nds` row, default
  target ff9; `psfinfo --nds-import|--nds-tracks|--nds-render` are the headless seam.
* **Effect rack.** No new tab and no new node kind: the DS families map onto Volume/Pan/Vibrato/Tremolo/
  ADSR/Slur/Pitch/Tempo. The one needed change was **B0**: the standing-pitch nodes (`0xC0/0xC1/0xD8/0xD9`)
  are now reachable (Pitch tab), drawn (synthesised lane) and legible (tuning raw byte through 0.09375
  st/unit before the ±12-page scale) — docs/114 §3.6, docs/115 §7, docs/77 §5.7.

**Measured.** `docs/121` is the reference and its §8 the verification record. Headlines: all 186 songs
resolve their SDAT record; the SSEQ decode matches VGMTrans's MIDI exports **724/724** on note count,
tracks, pitch, velocity and timing (2,586 tracks / 272,229 notes, zero undefined command bytes); the bank
census is 3,258 IMA waves with a zero parse-failure rate; 186/186 song banks build with 0 unresolved uses
and the largest is 507,616 B against the 512 KiB ARAM window (2 songs storage-downshifted to 3/4 rate,
pitch exact to 0.51 cents). Renders: CT `102 Chrono Trigger` 15 tracks/1,550 notes peak 16,426; FF3
`02 Prelude` 26 articulations peak 9,409; FF4 `102 Prelude` 21 articulations peak 9,420. FF9 export →
`importFf9` → render round trip peak 16,433. Bar: ctest **144/144** (10/10 `gate_`), selftests **15/15**,
`--ui-strings` **77/77** en+ja, zero warnings in `ui/`. Screenshots: `docs/images/nds-ct-songlist.png`,
`nds-ct-playing.png`, `nds-pitch-tab-standing-state.png`.

**Named limits.** No DS audio oracle (VGMTrans is note-level only; renders prove non-silence, not
bit-exactness); two songs lose bandwidth to fit ARAM; the DS velocity exponent and modulation depth are
[U] and reported; loop pitch is preserved with the seam folded into fine tune; PSG noise is one-shot; a
`.2sf` without the mini overlay is refused by name; exported DS music is dry (the FF9 writer substitutes
its header template but writes no send). Also fixed on the way: `SongFacts::importNote` was filled by no
code path, so no importer's report reached the Song Info pane — restored.

**Follow-up (2026-10-21): the release was cutting sharp, and now it is measured.** The user heard the
imported DS notes' release clipped. The first conversion had mapped the four ADSR bytes by inverting their
code positions; the DS envelope is the ARM7 sound library's own software envelope, so its law was read from
the NitroSDK source and the 2SF host ARM7 tables (5.2095 ms step, `CalcDecayCoeff` decay/release, a
one-step floor at attack 127, a SQUARE sustain level) and the PS1 codes are now chosen against this
project's measured SPU segment times (`core/include/akseq/codec/nds/nds_envelope.h`, shared by the sequence
import and the bank builder). FF4's release byte 110 goes from PS1 shift 4 (5.4 ms measured) to shift 13
(1,009.7 ms; the DS law says 1,005.4 ms), and a note rendered through the Player and the song's own bank
now rings **697 ms** to -40 dB where it rang 2 ms. `tests/nds_import` pins the anchors, the monotone
time-ratio (worst 1.40x over all 128 release bytes) and that end-to-end tail; docs/121 §5.6/§8.6 record the
law and the correction, docs/77 §5.7 and docs/114 §3.6 were updated. The Song Info Import Note had been flooded with the whole diagnostics vector; it now renders one warning sentence selected from the report (first musical line, capped) with the full report on the row's tooltip, and the NDS importer prepends a human summary line (7 tracks / 1740 notes intact, dry by design, rates approximated by measured time). tests/nds_import pins the note as data (136/136).

**Follow-up 2 (2026-10-21, FF4 Baron's theme): the tail taper, the per-note program change, the key maps.**
Three reports, three different defects, all fixed. **(1) The release was a bit too long** because the
measured-time conversion matched the PS1 release's "Off" time to the DS full-scale time; the PS1 release
reaches -40 dB at 97% of its Off time while the DS's dB-linear ramp reaches it at 55%, so the audible tail
was 1.4-1.8x too long. The anchor is now the -40 dB point on both sides (`kPsxReleaseShiftDb40Ms` /
`releaseDb40Ms`): release 110 -> PS1 shift 12 (490 ms at -40 dB vs the DS's 556 ms), 118 -> 11, 100 -> 13;
worst ratio over all 128 bytes 1.41x. **(2) Notes of the same instrument were cut** because the DS keeps a
track's `0xD0..0xD3` across an instrument change while the model Player resets a track's envelope at
`0xA1`; NDS key-split/drum songs emit one `0xA1` per `(program, key)`, so most notes took the BANK
articulation's release (FF4: a 10.4 ms click for some instruments, 1 s for others). The importer now
re-states the sequence's envelope fields after every program change it emits (`stats.adsrRepushes`, 752 for
FF4's first song); the Player test measures 5 ms without the restatement vs 440 ms with it. **(3) The
Instruments pane had no key map** because the imported source instrument set carried no regions; the
transcode facts now carry the SBNK region's key range and the importer fills `SourceInstrument::regions`
(and `SourceInstrumentSet::drums` for kits), so the pane draws SAMPLE / LOW KEY / HIGH KEY strips. The
parse itself was cross-checked against the raw SBNK bytes (`psfinfo --nds-instruments` + a scratch
re-parser): FF4 Baron 11/11 regions exact, FF3 Prelude 26/26, CT Battle 1 17 of 50 (only the regions that
song plays are transcoded - named limit). Verified: ctest 144/144 (nds_import 150/150), `--ui-strings`
77/77 en+ja, `--selftest-*` 15/15, screenshots `scratch/nds/shots/instr-baron-keys.png`,
`instr-ff3-keys.png`, `instr-ct-keys.png`. docs/121 §5.6/§8.8.

**2026-10-21: the NES high notes follow the BANK, not the session's output driver (docs/60 §5 item 5).**
The high-note fan-out (`0xA1` onto a higher-rooted octave copy) was gated on
`runningDriver().multisample` — the session's OUTPUT driver — and that became wrong the moment FF8/FF9
became `Current` and a Nintendo DS import started targeting **ff9** by default: the next NES ROM imported
with `multisample = true` while the bank builder is still the VERSION_1_0 one, so the ten copies were
skipped and no `0xA1` was baked. **Measured through the shipped app** (`--output-driver ff9 --nes-rom
"FF123NES/Final Fantasy III (Japan).nes" --nes-song 1`, read over the MCP seam): "NES 2A03 bank (39
synthesized voices)" and 0 high-copy `0xA1`s, so every note above the base reach (pulses above key 84, the
triangle above 72) played up to two octaves flat; on ff7 the same song imports 49 voices. The fix is
`nes_bank.h`'s `nesBankIsMultisample()` (the bank's target, `config::defaultDriver()`), read by
`openNesSong` and both Song List preview branches, and `--selftest-nes-import` re-imports the open ROM
under an ff9 output target and asserts 49 voices — 39 on the pre-fix build, so the check is falsifiable.
Verified: build zero warnings, ctest 144/144, `--ui-strings` 78/78 in en and ja, the selftest PASS with the
ff9 case, and the MCP `akseq_status` bank line quoted above on the fixed and pre-fix binaries.

## The Music / Sound Effects tabs and ISO sources round (2026-10-22)

The user's request: **two tabs in both song lists** (the Open modal and the sidebar tab) - one Music, one
Sound Effects; **limit the collections to ROMs and ISOs**; **detect sound effects in FF1/2/3 NES and
FF4/5/6 SNES**; **add music extraction from ISOs, starting with FF7** and then **FF7 sound effects**;
**sound effects openable in the sequencer exactly like a music sequence**. `docs/124` is the design of
record; `docs/125` (FF7 disc images), `docs/126` (NES effects) and `docs/127` (SNES effects) are the
evidence documents. Commits `4d5d21e` and `26b6237` on 2026-10-22.

**What now holds.** Both surfaces share one catalogue type (`core/include/akseq/collection/song_catalog.h`:
`SongKind` / `CatalogSong` / `SongCatalog`) and one header-only tab strip (`ui/song_list_tabs.h`); a row
carries its own `kind` + family `sourceIndex`, so a row number can never be read across tabs. Tabs appear
for ROM and ISO sources; the folder `.psf` list keeps its single list (D1). The Open modal gained the
`.iso/.bin/.cue/.img` family and dispatch, and the CLI gained `--iso / --iso-song N / --iso-sfx N /
--nes-sfx N / --snes-sfx N` plus `--selftest-song-tabs`.

- **FF1/2/3 NES** (docs/126): FF2 lists 34 effects (the 5 music-track-table SFX tracks + 29 bank-$05
  register scripts: 195 notes / 6 rests / 98 sweep glides all landing in the model); FF3 lists all 97
  bank-$36 SFX entries (436 notes, driver envelopes supplied; 95 unique headers, aliases kept distinct).
  FF1's 9 ad-hoc 6502 SFX routines are DETECTED (exact byte signatures) and listed `verified=false`;
  FF1 has no note stream - decode refuses by name with the routine's address, and a 6502/APU capture is
  named as the only future route (docs/126 §1.1). Effect sequences use a doubled tick grid (1 NES frame =
  4 master ticks, 300 BPM) because AKAO's shortest note is 3 ticks; wall-clock timing is exact and the
  choice is in every sequence's diagnostics.
- **FF4/5/6 SNES** (docs/127): 126 / 176 / 250 effects listed and decoded (225/330/478 tracks,
  1205/2571/2223 source notes; 100% decode), tables/banks pinned (FF4 table 0x0239CC/bank 0x022258, FF5
  0x041F97, FF6 0x05205E; FF6's 79 acyclic jump streams flattened, 51 ending in a jump). The music list is
  provably untouched. Effects play through the game's own **resident** boot samples:
  `play::buildSnesResidentSfxBankForImport` (6/8/8 rows, `programMap[slot]=row`) - before it, FF4 effects
  sounded samples 1..7 and FF6 fell back to the FF7 bank.
- **FF7 disc images** (docs/125): ISO9660 reader for `.iso` (2048), raw `.bin/.img` (2352 Mode 1/2) and
  `.cue` first data track; FF7 identified from `SOUND/INSTR.ALL`+`INSTR.DAT` content; music discovered by
  scanning files AND decompressed payloads (8-byte+gzip, LZSS) for AKAO sequences, validated by decode,
  deduped by id, titled from the 90-pair fixture table; decode assembles the PSF fixture's exact playback
  image (load VMA 0x80010000, INSTR tables at the measured offsets, sequence slot VMA 0x801d0000 = offset
  0x1C0000 - the brief's 0x1d0000 mixed coordinate systems and was corrected from every minipsf's textVma).
  `SOUND/EFFECT.ALL` is parsed per the game driver's layout (0xC800 B, 1024 two-u16 stream slots, streams
  at +0x1000); each effect's own stream bytes are wrapped in a minimal AKAO header and decode through the
  same `Ff7DecodedSong`/bank path. Disc export is refused by name (no PSF driver base), not written broken.
- **The tree-wide headless crash is fixed**: the STORED MCP switch started the listener from the shell
  constructor while only `--mcp-port` connected `aboutToQuit`, so every check/exit run printed its result
  and then died with 0xC0000409 in ucrtbase. The stop handler is now unconditional; measured exit 0 with
  the same settings file that crashed before (the selftests_all workdir avoided the symptom by using its
  own port; the product path did not).

**Verified.** Release/Ninja `build-tabs` then canonical `build-ui`; `ctest` 149/149 including the new
`nes_sfx` (805 checks), `snes_sfx` (2906 checks) and `ff7_iso` (157 checks); `--selftest-song-tabs` with
and without `--iso scratch/lead/ff7-synthetic.iso` all PASS, exit 0 (ISO 6 music/4 effects, FF1 24/9,
FF4 70/126 through both surfaces, folder strip hidden); `--ui-strings` 78/78 in en and ja; the effect
open path verified on the shipped CLI for FF4/FF5/FF6 with the resident bank detail printed, and
screenshots looked at for NES/SNES/ISO Music + Sound Effects tabs, the modal, the empty-effects state and
the `ja` labels - the checked-in captures are `docs/images/songlist-tabs-iso-music.png`,
`songlist-tabs-iso-sfx.png`, `songlist-tabs-nes-sfx.png`, `songlist-tabs-modal-iso.png`,
`songlist-tabs-ja.png` and `songlist-tabs-ff4-effect-open.png`. The packaged user binary
(`dist/8Cetra/8Cetra.exe`, zip `8Cetra-a7d4cec-win64.zip`) ran the same `--iso ... --selftest-song-tabs`
and exited 0. **No retail FF7 ISO exists in this workspace**: the disc path is proven on a synthetic
ISO9660 image built from the retail PSF fixture (`tools/make_ff7_test_iso.py`), and docs/125 §125.7/§125.8
states exactly which facts a retail disc would confirm (module carriers, real EFFECT.ALL table, timing).
FF1's limitation is stated above; no effect names exist in any of the three SNES cartridges or FF1/FF3's
tables, so those rows are titled `Sound Effect NN` (FF2's music-table tracks and the nine FF1 routines
carry researched names).

### Follow-up (2026-10-22): the SNES noise clock — FF4/FF5 now match CT (docs/128)

The user, after the tabs round: *"FF4 (and possibly FF5/6 SNES)'s noise clock seems to not match what it
should be, could you please check CT's driver and make it match since that one is good?"* The report was
right. CT and FF6 (the V4 importer) carry the S-DSP's 5-bit `FLG.NCK` in `0xAC NoiseClock` with bit 7 set,
and the Player then runs the noise generator at the APU's exact rate (`32000 / kSnesNoiseSamplesPerStep`).
FF4 (V1 `$DF`) and FF5 (V3 `$DD`) wrote the NCK as a **bare 6-bit operand**, which the Player reads as a PSX
`SPUCNT` clock: NCK `$0E` (333 Hz) played as PSX clock `$0E` (10.8 Hz), > 2,400 cents flat. That is not a
rare corner in the new Effects tab: **87 of FF4's 126 effects (315 events) and 68 of FF5's 176 (242 events)**
carry noise clocks; FF4 music has 5 events, FF5 music none, FF6/CT were already correct and stayed unchanged.
The drivers' own handlers prove the operand is five bits (FF4 ARAM `$0F4D` and FF5 ARAM `$08BE` both open
`28 1F AND A,#$1F`, then merge the value into FLG's low bits preserving `$E0`). The fix is one encoding
contract in `chip/snes_noise.h` (`0x80|NCK` in, NCK out) used by both converters; the FF4/FF5 SPC writers were
also backwards (they converted a flagged NCK to a PSX clock and wrote that as the driver operand) and now
write the driver's own NCK, like FF6's always did. New `tests/snes_noise_clock.cpp` (1,829 checks) pins the
encoding, the four drivers' music **and** effect corpora (event counts and raw operands, e.g. FF4's `0x96`),
falsifiability (> 2,400 cents), and an FF4/FF5 import → inject NCK → export → import round trip; the full
suite is 150/150. docs/128 records the evidence and the limits (the model's one chip-wide clock vs the
driver's two shadow halves; a converted SNES song exported to PSX still carries the flagged operand, which is
pre-existing and orthogonal).


### Follow-up 2 (2026-10-22): the FF4 effects as `.spc`, and the pitch ceiling (docs/129)

The user, wanting to hear the converted effects through a hardware-accurate emulator: *"can you export the
detected FF4 sound effects into a folder and make them all SPC?"* then *"can you export them to
`I:\music work\SPC\ff4\sfx`?"*. The new CLI mode `--rom <snes rom> --snes-effects <dir>` decodes every
detected effect through the Effects-tab entry point, writes each into the app's supplied FF4 reference
snapshot with `exportSnesSpc`, and re-imports every written file with the project's own importer. Delivered
**126/126** files `ff4_sfx_001..126.spc` + `manifest.tsv` to that folder (byte-identical SHA-256 copy; 65,920
bytes each; 126/126 re-import with their notes; the writers drop 2 song-level anchor events per effect, 252
total). Note: the app could not create files on the user's `I:`/`F:` "Work Drive" volumes from a freshly built
unsigned native executable (PowerShell and `cmd.exe`/`certutil` can write; raw `CreateFileW` fails with
access-denied for a locally compiled binary) - the export was written locally and copied with PowerShell, so
the artifacts are identical, but that environment refusal is not fixed.

The same round measured the user's pitch hypothesis: **12 of the 126 FF4 effects carry 144 notes above key
96**, models reaching key 102-191 (effect 52 sweeps key 14..191; effect 98 has 120 notes up to 120). The clamp
is `AkaoBank::pitchFor`'s register ceiling (`kPitchUnity 0x1000`, `kPitchMax 0x4000` -> 4x = unity+24
semitones; the resident rows' unity keys are 68/80 with 56000/28000 Hz stored rates, so the ceiling lands near
key 92-104). Every note past it plays at 4x. The `.spc` exports are the measurement the user asked for: they
play our decoded **model** through the cartridge's own driver, so an emulator-vs-app difference is a
player/bank fault while an emulator-vs-game difference is a decode fault; the user's duplicate/decimate-and-bake
idea is the named next step if the ceiling belongs to the model. New `tests/ff4_sfx_spc_export.cpp` (639
checks) pins the whole export pipeline and effect 52's key-191 case.

### Follow-up 3 (2026-10-22): hardware SFX capture, and the vibrato operand order (docs/24 section 11.6)

The user played FF4 in the Mesen 2 MCP build while `tools/snes_dsp_capture.py` watched the S-DSP read-only
(the first attempt wrote voice volumes and froze the music; that mistake is recorded here rather than
repeated: the capture is now read-only and triggers on the driver's own SFX start - a track pointer into the
effect bank at ARAM `$B300-$C9FF`). Seven SFX bursts from ordinary battles, repeated attacks reproducing
identical bursts, show: **every captured SFX voice runs in S-DSP GAIN mode (`ADSR1 = 0xFF`), with GAIN values
in the exponential-decrease family `0xA0/$AD/$B0/$B1/$B4` (rates 0/13/16/17/20), i.e. an exponential GAIN
decay rather than the ADSR our converter models; the voices are panned, not centred (VOLL/VOLR ratios such
as 28:12, 42:14, 7:23, 11:34 that stay fixed while both values ramp with the volume).** That confirms the
user's "missing GAIN envelope" and "missing pan" reports as real hardware properties. The capture also gives
the per-effect SRCN/pitch/envelope table for comparing the app's playback after the translation fixes.

The same round fixed the **vibrato operand order** the user's "pitch modulation" report exposed: docs/24
section 11.6 had already established that FF4's `D8` operands are delay, SCALE (read only as the LFO's arm
flag and a scale), DIVISOR (the $10C7 divide, i.e. the rate), and the shipped converter read operand 2 as the
rate and operand 3 as the depth. Effect 108's `D8 00 02 FF` therefore played a fast vibrato at depth 255 in
the app; it now converts to rate code 0x7F (divisor 255) with depth 2/10, exactly the cartridge's operands.
`D7` and `D9` take the same swap, and the SPC writer's inverse writes FF4's order (delay, depth, divisor).
Tests: `tests/ff4_import.cpp` [5b] now checks the whole-ROM rate against the operand-3 law and
`tests/ff4_sfx_spc_export.cpp` pins effect 108's depth/rate bytes (old order fails). ctest 151/151 in
build-tabs; docs/24 section 11.6 is marked APPLIED with the evidence.

Still open from the capture: the GAIN-mode envelope translation (the app models ADSR) and the SFX start
routine's per-voice pan/volume initialisation.

### Follow-up 4 (2026-10-22): Chrono Trigger's sound effects, and the resident-SFX sample-loop rule (docs/130, 131, 132)

The user, 2026-10-22: *"Chrono Trigger SNES's sound effects are not being detected, please try to find them a
little better"* and *"there are some sound effect samples that are not being looped correctly in FF5/6/CT …
you should be able to compare our extractions with … `I:\Music Work\SPC\CTSoundFX`"*, plus the explicit
instruction to use the Mesen 2 MCP and 8Cetra's own MCP to compare. Commit `05aa2dd` is the code.

**CT's effect bank, measured.** The cartridge's boot-resident V4-CT bank is at ARAM `$2F00` = ROM
`0x07430B` (256 × two u16: the two voice pointers), streams at `$3300–$46FF` = ROM `0x07470B`, resident SFX
samples at ARAM `$4700` = ROM `0x740B6` (9 BRR streams, DIR slots 0–8), all confirmed against the 183-capture
oracle pack *and* the live emulator. The table was validated through the driver's own command widths (CT's
60-byte table at ROM `0x73891`; commands start `$C4`; CT's End set is FF6's minus `$FD`, which is `VolumeAlt`),
with `$E9/$EA` `JumpToSfx` flattened through the same table. **183 effects are listed and all 183 decode**
(353 tracks, 887 source note events, 53 infinite `$E2` loops containing every one of the pack's 51 `[LOOPS]`
ids; extras `E3/F4` documented). The count is 183, not 181: `0x67`/`0x80` have a null first table word and a
valid second stream, proven from the captures' live `dp $8E` id and `dp $1E/$20` cursors. The pack's names are
a **research claim** (Chrono Compendium, Dirtie/JLukas) baked by a provenance-stamped generator with the
pack's `[LOOPS]` / `NOT USED IN EVENTS` / `REQUIRES SONG n` markers stored as facts, never as title text; 16
effects select non-resident sample slots and the decode says so. Music is untouched (95 songs, same rows).
Pinned by `tests/snes_sfx.cpp` (5,094 checks).

**The loop rule, fixed for all four SNES AKAO games.** The resident-SFX builder had decided "looped" from
`loopOffset != 0`, so every cartridge row whose DIR loop equals its start (FF5 slots 0,1,2,5,6,7; FF6 rows
0,1,2,5,6; CT slots 0,5) played once although every one of those END blocks carries `END=1 LOOP=1`, and a
576-byte length-walk cap had silently dropped FF4's real 1,044-byte 7th row. The decision is now the
END-flagged BRR block's LOOP bit, with the DIR loop word (offset 0 = a whole-sample loop). Measured base
rows: FF4 7 (6 looped + 1 one-shot, the 7th now reachable for sustained effects `0x7C/0x7D`), FF5 8 looped
(was 2 looped + 6 one-shot), FF6 8 looped (was 3 + 5), **CT 9 looped** (2 whole-sample loops) from the new
`tools/make_ct_sfx_samples.py` → `ct_sfx_samples_generated.h`, integrity-gated so a tampered image is refused
rather than played. The rows changed where the user could hear it: FF6 rows 1/2/5 (`0xDF`, `0x21/0xFB`,
`0x77/0xA7`), FF5 slots 5/7 (`0x3C/0x69/0x80/0x84`, `0x87`) and CT slots 0/5 — both loop-at-start rows, used
by sustained effects `50/5E/71/BE/BF` and `6C/88/BB/C0/C3/E0`. The shell was passing its provenance id
`"ct"` to the builder, which only knew `"ff4/5/6"`, so the Effects tab had been falling back to CT's *music*
auto bank (62 rows); the builder now accepts `"ct"` and the shipped call is pinned by `ct_sfx_samples`. The
instrument libraries' one-shot flags are deliberately retained and separately pinned (they are an instrument
policy; the effects bank reproduces the cartridge). `tests/ct_sfx_samples.cpp`: 807 checks.

**The MCP comparison the user asked for.** Mesen 2 MCP (headless, `tools/mesen_launch.ps1`, one SPC per
session) read the live S-DSP and ARAM while the emulated SPC700 continued from each oracle capture: the
table/streams/samples and the DIR page are byte-identical to the file and the cartridge (0 mismatches over
57 captures), `dp $8E`/`dp $1E`/`dp $20` match the table entry and cursor, and **all nine CT resident DIR
slots were measured repeating on hardware** (94 looping voices; whole-sample loops at slots 0 and 5; slot 7
via effect `0x44`), including the ENDX lesson that "ENDX set" marks a pass, not a one-shot. 8Cetra's MCP on
the verification shell (git worktree at the round base + this round's core; the `build-ui` shell of the
moment was held by another workstream's build/test process) opens the same effects as `SNES AKAO V4` /
driver `ct` with `has_loop`, our sequence loop ticks and the CT resident bank, and renders them sustained.
The comparison tool (51 `[LOOPS]` ids) reports **MISMATCH 0: MATCH 40, PWM-served scope notes 5 (four of them
the slot-16 PWM row, one the per-song slot-33 case), not measured 2, excluded capture-attribution 4**
(docs/132). Also measured for the FF4/FF5/FF6 half: their row lists from the ROM bytes our builders read
match the captures' live DIR/END data with zero mismatches (docs/131 §7.1).

**The two pitch defects the user found while testing (2026-10-22, fixed after the commit above).**
*"Cursor Selection is an octave lower than it should be ... probably 2 octaves"*. Two measured causes:
(1) CT effects that never issue `$DC` start their cartridge voices on **SRC slot 2**, not slot 0 — proven
from the Mesen traces (effect `0x4B` voice 0: no `$DC`, hardware `SRCN=2`; `0xFE`: `SRCN=2`). The decoder now
carries `Ff6DecodeOptions::initialProgram` (default 0, so music is byte-identical) and only
`ctDecodeRomSoundEffect` passes 2. (2) CT's driver copies a **two-byte tuning word per SRC slot from ARAM
`$1F00`**; in all 183 captures the resident slots hold `00E1 C8C4 00E1 00E1 0000 007A 0019 0000 005A` (unity
keys 71/74/71/71/69/62/67/69/64, not 72). The resident-SFX bank ignored them, which is the audible octave
error: slot 5 played register 3898 where hardware plays 10832 (−1770 cents). The bank now applies the word's
`unityKey`/`fineTuneCents` directly (no rate fold) and the generated table pins them. Measured after the fix
on the same effects the Mesen traces cover: `0x4B` 4282/10091 vs hardware 4280/10088 (+0.9¢/+0.6¢), `0x88`
10778 vs 10832 (−8.6¢), `0xFE` 4282 vs 4280 (+0.8¢).
*"Voice of Lavos' pitch modulation ... not working because the pitch is clamped, we really need to get our
SNES pitch limits right."* Loaded-song playback never left PlayerOptions' default `PitchRange::Clamp`, so a
native S-DSP import was pinned at 4×unity and the chip model clipped the upward half of any modulation.
`Playback::load` now chooses `WrapSnes` (the S-DSP's 14-bit register wrap) whenever the SOURCE or the target
is an S-DSP family driver (ui/playback.cpp). The one-session Mesen reference for `CTSNES/999 Voice of
Lavos.spc` is recorded (carrier SRCN 33, PITCH 3609↔7218 = one octave at ~0.79 Hz, PMON/NON clear during the
watch); the app-side trajectory comparison is an **open item** (one sampled track still showed a 16-bit clamp
value, and the snapshot route's track↔voice mapping differs from the Mesen reference), recorded rather than
claimed fixed.

**Verification.** Full `ctest --test-dir build-ui`: **153/153 green** at the committed state (including
`gate_mcp_transport`, `gate_ui`, `hex_view`, `snes_sfx` 5,114, `ct_sfx_samples` 956, `snes_noise_clock` —
whose CT effect pins moved 0/0 → 86 effects / 204 events because CT's effects now exist — and
`generated_provenance`). The last pre-commit targeted run after the pitch fixes: `snes_sfx` PASS (5114
checks), `ct_sfx_samples` PASS (956 checks), `generated_provenance` PASS. The canonical
`build-ui\ui\akseq-qt.exe` prints `snes-sfx: opened sound effect 0` + the CT resident bank for
`--rom CTSNES\Chrono Trigger (USA).sfc --snes-sfx 0/13`. New tools: `tools/make_ct_sfx_names.py`,
`tools/make_ct_sfx_samples.py`, `tools/mesen_sfx_loop_probe.py`, `tools/sfx_loop_compare.py`,
`tools/devbuild.ps1` (serialised builds for the shared tree). Limits are stated in docs/130 §7-8 (no effect
names in the cartridge; 7 effects use per-song-loaded sample slots the resident bank cannot carry — program
16 is served by the synthesised PWM row — and an effect decode carries no per-slot tuning/envelope state
beyond the measured tuning words) and docs/131 §8 (FF4/FF5/FF6 have no per-effect SPC oracle; their loop
evidence is the cartridge DIR/BRR plus the effect census, with CT's identical samples cross-checked on
hardware).

## The N-SPC round: ActRaiser / ActRaiser 2 / Super Mario World (2026-10-22/23, docs/132)

**The user's ruling, and what it changed.** *"input drivers must target same output target if it exists
(ie: ActRaiser N-SPC targets ActRaiser N-SPC if there's an output with it). NOT FF7 by default"*, then
*"this is not to be mapped to FF7, it's to be mapped to ITS OWN OUTPUT DRIVER ... It can convert to FF7
later"*. So an N-SPC import lands with **its own bytes** (`SourceDriver::NinSnes`; `Event::opcode` is the
snapshot's status/vcmd byte) — the NES family's contract applied to the SNES's second format family — and the
default output target is the matching N-SPC writer through the registry's same-id rule (`actraiser`,
`actraiser2`, `smw`, all `Current` rows). The AKAO writers refuse a non-AKAO model by name.

**Input.** `codec/snes/ninspc_spc.*` probes the driver image with VGMTrans's patterns, verified against all
34 `ActRaiser1and2` snapshots (`ptnInstrVCmdACTR` at `$07DF` with BGM base 12; `ptnInstrVCmdACTR2` at `$0891`
with the `$0FE0` lookup; the Standard 27-entry length table byte-equal on both games; DIR read from DSP `$5D`
rather than the reference's `ptnSetDIR`, which matches neither captured ARAM). The playing song is found by a
validated BACKWARD walk from the zero-page cursor (`$40`), because a snapshot's cursor can sit mid-playlist or
on the loop jump itself (`ActRaiser 2 "Overworld"`: playlist `[$63FB, jump $FF → $63F3]`, cursor `$63F5`) and
ActRaiser 2's captured ARAM carries no usable song list. Profile resolvers are baked into
`NinSpcSong::logicalForByte` for the bridge and the reports.

**Playback.** `ninspcToAkao` bridges the document to the AKAO-shaped Player at load time — the `nesToAkao`
seam — with the bridge options stored on `PlaybackController` so every later load re-bridges. Echo is built
from the song's OWN commands over the snapshot's captured registers (`$F5` EON/EVOL, `$F6` off, `$F7`
EDL/EFB and a FIR index that is counted rather than invented, `$F8` fade applied at its target) and written
onto the bridged sequence's `snesEcho` (docs/132 §2.6a has the measured register table).

**Output.** `exportNinSpcSpc` writes for the three ids against the user's own snapshot: a VERBATIM mode when
the model is the base's own decode (fingerprint-equal; measured 0 bytes different) and a re-encode mode for
edited models into one flattened section with a hard ARAM budget and a named refusal past it.

**Three sample-bank defects the user found by listening** (*"samples are bad but sequence is sounding good"*),
all fixed and measured (docs/132 §2.6b): one-shot samples (`loop == start`) were skipped because their
computed span was zero; loop-bounded spans truncated every looped sample so the END-flag check then skipped
them; and a skipped sample shifted every later program onto the wrong row because the bridge used the
DECODE's map instead of the rows the bank appended (`NinSpcBankMaps`). ActRaiser 1 "Opening": 12 melodic + 1
drum row / 43,504 bytes before, **32 melodic + 2 drum rows / 89,600 bytes** after; the app's ARAM meter reads
12K/64K instead of 10K.

**Verification.** `ctest --test-dir build-ui`: **154/154 green** (the new `ninspc_spc` gate included, and
`snes_import_driver` now that the three drivers publish `mappingRows`/`nameForRow`). The `ninspc_spc` gate is
fixture-gated on `ActRaiser1and2/` and SKIPs without it: 34/34 snapshots decode to the right profile with
notes (Opening 1224, Title 915) and no unknown opcodes, the verbatim export is byte-identical, a tampered vcmd
length table is refused BY NAME naming the length table, and the writer refuses an ActRaiser song through an
ActRaiser 2 base or the `smw` id. `tools/selftests_all.ps1`: 16 run, 0 failed. Screenshots of both imports are
recorded (8 tracks, 1224/915 notes, ARAM SNES/SFC meter). **Super Mario World has no fixture in this tree**:
the Earlier reader is implemented from the reference and its corpus assertions SKIP — recorded as blocked, not
dropped.

**Oracle work, partial and stated as such.** Headless Mesen 2 played `ActRaiser1and2/1/01 Opening.spc` (no
window, no MOTW, `tools/mesen_launch.ps1`) and its S-DSP state was captured: a 42 s WAV and a per-poll
key-on timeline read from ENVX rising edges with each voice's PITCH/SRCN (49 key-ons in the 25 s window
sampled). The mix-level comparison against 8Cetra's render is coarse (different chip and envelopes): it
reported matching first onsets and, on dense windows, a large pitch spread that measures the two chips'
mix, not the sequence. The decisive evidence for the SEQUENCE is structural and already green (the 1224-note
decode and the byte-identical round trip); a cue-level onset comparison through `akseq_cue_log` against
Mesen's key-on timeline is the **open item** left for the next round, with the oracle data on disk
(`scratch/ninspc_mesen_opening.wav`, `scratch/ninspc_mesen_keyons.json`) and the harness in
`tools/ninspc_accuracy_compare.py`.

**Follow-ups from the user's listening pass (2026-10-23).**
*"the opening also has a couple issues with the pitch bend"* — the bridge had `0xA4 PitchSlide`'s operands
REVERSED (the Player reads `(length, semitones)`; the bridge wrote `(semitones, length)` for both `$F9` pitch
slides and `$F1/$F2` pitch envelopes). Fixed, and the `ninspc_spc` gate now asserts every bridged `0xA4`
carries a non-zero LENGTH in raw[0] on "Opening" (the reversed form writes 0 there).
*"Fillmoa is having some trouble with the note lengths"* — measured and recorded in docs/132 §5.5: the file's
`D18` notes land as 24-tick spans with the 19-tick gate, the session tick is 0.02133 s (58.59 BPM from the
file's `$E7 18`), and both Mesen (0.266 s) and our render (0.25-0.26 s) space the notes identically — so the
span, gate law and tempo are not off by the factor a length error implies. What remains unmeasured is the
driver's KEY-OFF vs our note-off (an ENVX trace cannot separate key-off from a fast envelope decay); that
oracle capture is the open item.
*"remember to tie their outputs to their drivers"* — asserted, not assumed: the gate checks, for every corpus
song, that `outputTargetForSource(id)` resolves to the same id (never ff7) AND that
`preferredOutputTargetForSource(id)` holds the same answer.

**Second listening pass (2026-10-23).** *"the notes are far too staccato"* — GAIN-mode instrument slots carried the
FF4 declick envelope (instant release), so notes stopped dead at the gate; they now derive their envelope from the
GAIN byte through the measured GAIN timing (Fillmoa has seven such slots). *"so many of the notes are out of tune"*
— drum rows were tuned to the melodic root, so percussion (key 60+slot) played an octave low; drum rows now sound
at the sample's natural pitch. *"you also didn't make the song preview work in the song lists"* — two causes:
`previewSpcRow` had no N-SPC branch, and `openSpc` never recorded `songFolder_`/`songPath_`, so the Song List
could not even find the row it had just opened. Both fixed; `--selftest-songlist-preview` now covers actraiser and
actraiser2 and passes (audio at the output rate, echo present). *"test with i:\music work\spc\smw"* — the gate now
reads that set: **61 of 65 probed snapshots decode** (the four refusals are named in the gate log: the Nintendo logo
capture with cursor $0, and three streams reaching `$F9`/`$FD`); one file is a Yoshi's Island Standard image and is
refused by name. The Earlier section filter (track streams above their header) and the corrected `$ED` width are what
the corpus measured. Full `ctest`: **155/155 green**. VGMTrans CLI: the tree has the **source** (with
`src/ui/cli/main_cli.cpp`) and GUI binaries only — no built `vgmtrans-cli` exists on this machine, so the MIDI oracle
the user suggested is the next round's build step.

**The MIDI oracle round (2026-10-23, overnight).** Built `vgmtrans-cli` from the workspace's own
VGMTrans source copy (`scratch/ff6/vgmtrans_src/vgmtrans-master/build-cli`, no Qt; MSVC needed
`/DNOMINMAX /EHsc /D_USE_MATH_DEFINES`), which exports per-note MIDIs of `.spc` snapshots —
the comparison oracle the user asked for ("export using VGMTrans' CLI and compare our imports to
the midi files"). `tools/ninspc_midi_compare.py` reads the MIDI and 8Cetra's landed model through
`akseq_track`. RESULT: ActRaiser Opening and Fillmoa decode EXACTLY (every melodic track: same
note counts, same pitch ranges, same rhythm ratios — e.g. Fillmoa 868/948/1024/548/1400/576);
ActRaiser 2 Title matches on ALL SEVEN tracks including percussion. This proves the Fillmoa "note
lengths" report was never in the sequence — spans and ratios match the oracle; the audible fault
was the GAIN-envelope release (fixed this round). SMW: track 0 of Title identical (159=159);
other tracks differ by COUNT because VGMTrans deduplicates repeated sections and ours plays the
playlist faithfully (deliberate; the driver repeats `$1510`). SMW corpus now decodes **64 of 65
probed snapshots** (was 61): unmapped Earlier vcmds now SKIP with a counted diagnostic (the
oracle's own EVENT_UNKNOWN0 behaviour), and a cursor-$0 capture ("Nintendo Logo", no song playing)
is a clean skip. The "91 Yoshi" file in the user's folder is a Standard-base image and is refused
by name. Tuning at register level: the oracle's PITCH registers imply root 48.00 for the one clean
slot; our law says 48.31 — the residual is the SPC700 note-ladder quantisation the reference
shares. Mix-FFT is recorded as NOT a tuning oracle (dense-mix peaks follow loudness balance).
Full `ctest`: **155/155 green**.

**Same-game export verified for all three N-SPC games (2026-10-23).** The `ninspc_spc` gate's
round-trip phase now covers ActRaiser 2 "Title" and SMW "Overworld" beside ActRaiser "Opening":
all three verbatim exports differ from the user's snapshot in the ID666 song-name field ALONE
(0 bytes elsewhere). The Song List preview selftest covers all three games (actraiser peak 5065,
actraiser2 4777, smw 7037, each at the output rate; SMW's song sets an echo state with no audible
steps — its own `$F5` choice, carried as captured).

**Third listening pass — the bridge dialect bug (2026-10-23, late).** *"ActRaiser 1 and 2 are
horrible. Fillmoa sounds way too staccato. Peaceful World sounds like someone's mashing the
general rhythm and not playing the right notes. Super Mario World is playing all the same
sample … some notes off sync."* THREE playback bugs, each now measured:

1. **THE BRIDGE KEYED ITS CONTROL SWITCH ON STANDARD SLOTS.** `e.opcode - 0xE0` is meaningless for
   an Earlier document (vcmd base $DA): SMW's `$DA` program change read as slot $FA (dropped —
   so NO program change ever fired and every track played one sample, exactly the user's
   "playing all the same sample"); SMW's `$E2` TEMPO read as Standard's pan-fade slot; `$E7`
   VOLUME read as TEMPO — which is also "notes off sync" and "repeating erroneously". The switch
   is now keyed on the CANONICAL MNEMONICS the decode sets (stable across dialects); the Loop
   edge likewise ("Call", not the $EF byte — Earlier calls are $E9). The decode side was already
   exact (the MIDI oracle proved it), which is why this had passed every gate: the gates measured
   the LANDING, and the mangling was one layer later, in playback only.
2. **GAIN rows attacked at rate 0** — the S-DSP's SLOWEST attack, a seconds-long fade-in: notes
   barely started before the gate cut them. That is the persisting "way too staccato" on Fillmoa
   (7 GAIN slots) and why Peaceful World's melody was inaudible under the percussion ("mashing
   the rhythm, not the right notes" = percussion heard, melody missing). GAIN rows now attack at
   F (instant) — direct-GAIN holds its level, decrease-GAIN decays.
3. **SMW drum rows used the Standard percussion byte base $CA** instead of Earlier's $D0.

VERIFIED: ninspc_spc gate green; MIDI comparison re-run unchanged (decode untouched); full ctest
155/155; preview selftest PASS for actraiser/actraiser2/smw (SMW now shows its echo state as the
song sets it — disabled on Title, carried honestly). The bank itself was never the "same sample"
culprit — measured 128 distinct sample starts; the mangled program changes were.

**Post-fix render verification (2026-10-23, same session).** Fillmoa through the fixed build: the
first note reaches 50 % of its peak in **25 ms** (an attack-rate-0 fade-in took seconds — the
measure that named the staccato). SMW Title through the fixed bridge: dominant spectral pitches
over the first 12 s span **five distinct semitone classes across more than two octaves** (1176,
880, 294, 1976, 1756 Hz) — many samples in play, not one. And "17 Peaceful World" was exported to
MIDI by the VGMTrans CLI and compared: **all seven tracks identical** to our decode
(90/67/82/52/43/25/26 notes, same ranges, same rhythm ratios) — the notes the user heard missing
were the inaudible GAIN-attacked melody, not a wrong decode.

## The Chrono Trigger SNES sound-effect audit round (2026-10-23, docs/135)

**The user's request and the three reports attached to it.** *"Audit Chrono Trigger SNES sound effects.
Utilize Mesen 2 MCP to verify oracles at i:\music work\spc\ctsoundfx with the imported sound effects in
8cetra."* Reports: **pitch modulation is wrong** ("Voice of Lavos being a song that is also affected; tuning
the pitch modulation to be SNES perfect may fix a lot of songs"), the **backup/secondary noise** the AKAO
drivers stream through ARAM ("on SNES it is a driver feature so it must not affect our ARAM count; on PS1/PS2
it should be a real sample that eats the ARAM budget; find its long loop point"), and **Cursor selection**
("sounds like the right sample but the note is off tune").

**1. Cursor selection: the note was 413.6 cents flat and its glide was the wrong shape — both fixed.** The
resident-SFX bank applied the driver's ARAM `$1F00` tuning word with NO stored-rate fold, so CT's seven
56,000 Hz-stored rows played **−413.58 cents** flat and slots 0/5 **+786.42** sharp; the live Mesen register
traces had only proved the *word law's register*, not the audible pitch. The bank now folds each row's own
`rateTuningShift` (base and octave-copy arms; copies fold their own rate — 14 of 15 solve at 44100, slot 0's
+1 copy at 28000). Verified in the canonical binary: Cursor's render at t=0 moves 1097.8 → 1394.7 Hz
(**+413.4 cents exactly**), NoteOn register 5716 → 7260 = audible 5716.2 = the hardware word law. The effect's
`$C8` slide was also wrong: the cartridge adds a constant delta to the 14-bit PITCH register
(`pitch(k)=floor(P0+k(P0*2^(S/12)−P0)/(L+1))`, +1318/tick for Cursor) while the model ramped linearly in
semitones. A source-aware Player law (`PlayerOptions::snesAdditivePitchSlide`, set from the SOURCE family by
`ui/playback.cpp`) now renders the additive shape; per-tick rendered f0 1397.2/1721.5/2041.6/2368.9/2683.4/
3014.8 Hz against hardware-derived 1392–1394/1717.7/2039.7/2361.7/2683.8/3005.8 (+6.5 to −0.2 cents; the old
build was −158 cents at tick 1). Two independent witnesses (Lead canonical build, ct-sfx build-verify) agree
within 0.5 cents. Commit `8be6a7e` (bank fold + tests/generator/provenance), `f302dac`/`fc627dd` (slide law).

**2. Pitch modulation: the S-DSP's 4-source-sample ceiling — fixed; Voice of Lavos' song-level pitch decode —
measured, named, NOT fixed.** A direct port of Mesen's Step4 recursion shows the hardware advances at most ONE
four-sample BRR group per 32 kHz DSP sample (`min(P,0x4000)/0x1000 source samples/frame`, |dev| ≤ 2.4e-4). Our
chip capped the app step at 0x7FFF, but app pitch units are stored-rate scaled, so a PM-pushed carrier could
advance twice the hardware rate: randomized 4000-case comparison **max 1094 / p99 932 cents too fast before,
p99 3.9 / mean −0.3 cents after** a per-voice `Voice::stepLimit = 0x4000*storedRateHz/outputRate` set at
key-on and applied to every voice (PSX path byte-identical); a render-path check advances 128 samples post-fix
vs 179 pre-fix. Hardware corroboration: Voice of Lavos PMON `0x2A` 0.083–5.537 s then `0x0A/0x02/0x00`; the
app emits the same ON mask/pairing on tracks 1/3/5 (no offs — a named residual); the cap engages on **25.4 %**
of the v0→v1 PMON samples. **Voice of Lavos is still audibly wrong** for a different, song-level reason: the
decoded music `$C8` slides are additive like the SFX ones but do NOT fit the SFX scaling (C8 `0D 4E`: L=13,
S=+78 → +4228/tick for 5 steps vs the law's +66141/14 steps; C8 `84 F0`: L=132, S=−16 → −252/tick vs
−68.16; the ratios 0.064 and 3.70 are not one factor). Root cause is in the CT **music** `$C8` handler's
accumulator arithmetic (docs/49 Q-9), which is still unfitted; the raw hardware series and app cues are in
`scratch/ctsfx/audit/lavos_music_c8.json`, and the named next step is to disassemble the handler at ARAM
`$17F2` + its per-tick pitch update and emulate its 16-bit arithmetic before converting. Also named: the
software-vibrato range on FF6 Strong Wind differs (694 c p-p app vs 1,031 c hardware), and `writePitch`'s
`WrapSnes` ceiling is in app units where it should be rate-scaled. Commit `f302dac` (cap + slide law +
`test_spu_pitch` 297 checks), `fc627dd` (ui seam).

**3. The backup/secondary noise: a driver feature on SNES, a real charged looping sample on PS1/PS2 — done.**
`play::buildStreamedSampleExportPlan` gives SNES targets a byte-identical bank (the driver streams ARAM itself;
0 bytes added, no ARAM charge, report says so — proven by a dual FF6 export) and PS1/PS2 targets one REAL sample
(the user's `wave/noise2.wav`, 44.1 kHz SPU-ADPCM) looped at the measured long loop point, its exact byte count
charged (PS1 host splice 17,472 → 41,216 = **+23,744 bytes = 1,484 blocks**, fits 512 KiB at 7.9 %; FFX PSF2 WD
bank 18,432 → 43,008, 23,744 charged of 2 MiB). The loop point: aperiodic noise, wrap-step rule, **start 0 / end
41,552 / length 41,552 = 0.942222 s / 1,484 blocks / 23,744 bytes, seam 1,099 = 0.662× median**; the
next-longest candidates are clicks. A real generator bug was found and fixed: the embedded reference PCM was the
WAV's BYTES (peak 255, rms 152.9 — the old "the reference is very quiet" story), now signed int16 (rms 13,188.3)
with the level match ~unit gain and a 1/64 quiet-reference negative control. Commit `45dd11e`.

**4. The 183-capture audit (the user's headline request) — complete.** Hardware 183/183 (Mesen from-t0 DSP
register traces, own-instance identity guards, one headless instance per capture) and app 183/183 (the shipped
`--rom <CT.sfc> --snes-sfx <row>` path over the app's MCP). Verdicts: **22 MATCH + 160 MATCH-WITH-SCOPE-NOTE + 0
MISMATCH + 1 NOT-MEASURED (`0xAD`, probe socket reset — named, never a match)**, 0 EXCLUDED (the 2005 pack's
id-mismatches resolved by the measured attribution window). Decode checks independent of the verdicts: 183/183
open as `SNES AKAO V4`/driver `ct`; app loops **53 == the cartridge's 53 infinite `$E2` loops, zero set
differences**; track counts equal the cartridge's stream counts; 66 pitch-scored effects median 1.3 / max 59.4
cents; no hardware voice sounded a slot the programs do not select. Committed tools were hardened for this
(`tools/mesen_sfx_loop_probe.py` from-t0/slim/own-instance, `tools/sfx_loop_compare.py` cue-log pitch + 183-row
sweep). Commit `6406a20` (audit + docs).

**Verification.** `tools/devbuild.ps1 -All` exit 0; **`ctest --test-dir build-ui`: 156/156 passed** (every
`gate_` test included); `tools/selftests_all.ps1 -BuildDir build-ui`: **16 run, 0 failed, 0 skipped**, with
`--ui-strings` resolved in en and ja; the packaged build is made with `tools/package_dist.ps1 -BuildDir
build-ui` in this round. Round document: docs/135; corrections landed in docs/94 §6D5 and docs/131. Commits:
`45dd11e`, `8be6a7e`, `f302dac`, `fc627dd`, `6406a20`.

**The user's fourth pass (2026-10-23, night) and what it exposed.** *"THEY ALL STILL DON'T OUTPUT
TO THEIR OWN DRIVERS BY DEFAULT — this is the 5th time"* — and the meta-finding is the answer:
**dist/8Cetra/8Cetra.exe was packaged 22:10 the previous evening**, before the GAIN-attack fix,
the bridge dialect rewrite, the SMW unknown-skip and the preview work. Every "still bad" in that
pass matches the stale build's behaviour. AGENTS.md §9's repackage rule was not followed by this
agent after the later rounds; the repackage is this round's closing step. The registry/catalogue
default-target rule itself is verified correct in the gate (`outputTargetForSource(id) == id` and
the table agree, for all three ids).

Also this round: **the Nintendo Logo plays** — a cursor-$0 capture means no song was started, and
the locator now falls back to the game's song list found STRUCTURALLY (a run of ≥3 words each
naming a valid playlist; SMW's is at ARAM `$1368`, 4 entries) and decodes its first entry
("01 Nintendo Logo.spc decoded from the structural song list" in the gate). Echo mystery solved by
register sampling: the ActRaiser driver SWEEPS EVOL live (17 distinct states in 30 s, EVOL_L 0..$7F,
plus an EDL/route change) — the songs carry their echo level in `$F5`'s own operands (Fillmoa $46,
Opening-class songs ~$30), which the fixed bridge already lands; the continuous sweep is driver-side
modulation we do not sequence, stated as a limit. Corpus MIDI verification harness:
`tools/ninspc_midi_corpus.py` (per-song CLI export + note/pitch compare). First A1 pass with it:
12/19 exact, and EVERY mismatch is drum-key presentation (VGMTrans remaps percussion to a GM kit;
ours keep the driver's keys — e.g. 49 vs 61 is +12 presentation) except "03 Descent" t1 (17 vs 34,
a 2x pattern-unroll question open for the next round) and one single note in "18 Ending" (400/401
matched; the corner recorded).

## The CT music `$C8` pitch engine: measured on the hardware (2026-10-23, round 2, docs/94 §6C2)

The one item docs/135 left open — *"Voice of Lavos ... pitch modulation"* — was taken from "does not fit the
SFX law" to a **measured mechanism**, and the remaining step is a well-posed arithmetic fit, not a guess.

Two live Mesen 2 MCP probes (`scratch/lead/lavos_cells.py` v1, `scratch/lead/lavos_engine.py` v2 at 1.6 kHz of
wall time) read the CT driver's own pitch-engine cells from the resumed APU, and `scratch/lead/spc700_full.py`
(a disassembler built from Mesen's opcode tables) disassembled the cartridge driver image (ARAM = ROM `0x0724C5`
+ `$0200`; verified byte-identical at `$0200/$073D/$17F2`). The mechanism, now listed in docs/94 §6C2:

* `$C8` handler `$17F2`: countdown `L+1` -> `$F360+X` (X = 2*track; track 1 = `$F362`), semitone operand ->
  `$0150+X` (`$0152`).
* Slide arm/update `$064B`: virtual note `$F3A1+X` += operand; target = routine `$06BD` = CT's own pitch table
  at ARAM `$1D6D` (13 entries, `0879 08FA 0983 0A14 0AAD 0B50 0BFC 0CB2 0D74 0E41 0F1A 1000 10F3`) scaled by
  `$F380+X + $F3A0+X` and shifted by `octave-4` with **16-bit wrap**; step = `(target - accumulator)` divided
  by the countdown with a 16-bit fraction (three `DIV YA,X`), stored 24-bit at dp `$9B/$9C/$9D`.
* Per-tick consumer `$081C`: countdown--; 24-bit accumulator (`$F4E1+X` low, `$F520+X` mid, `$F521+X` high)
  += step; DSP PITCH = `(accumulator>>8) & 0x3FFF` — **wrapped, not clamped**.

**Measured on `999 Voice of Lavos.spc` track 1** (scale 60; virtual note 59 before): `C8 0D 4E` (L=13, S=+78)
countdown 13 -> 0, accumulator>>8 +4228/+4229 per tick from **P0 = 5056** (exactly `$06BD`'s A=59 output) to
**64255**, writes wrap (9136, 13513, 5586, 13895, 1887, 10345, ...); `C8 84 F0` (L=132, S=−16) countdown 133,
accumulator ~−104/tick from 64151, virtual note 121. So the model error is the **target arithmetic**
(`P0*2^(S/12)` vs the driver's wrapping 16-bit table target); the additive ramp and the 14-bit write wrap are
already modelled in the Player.

**Still open, named:** the wiring, not the arithmetic. Round 2 settled the arithmetic with an SPC700
interpreter (`scratch/lead/spc700_mini.py`) that runs `$06BD` against the captured live ARAM: A=59 -> 5056,
A=137 -> 64256, A=121 -> 50432 — all three match the measured hardware values exactly, so the earlier
hand-decode's 18-unit discrepancy is resolved (after the second MUL the code moves the HIGH byte into A and Y
keeps the sum's high byte; the scaleHigh branch multiplies the HIGH byte and adds the whole word back). The
routine is ported as `ff6PitchTargetRoutine()` (`akao_snes_v4.h`/`.cpp`, commit `65abcc4`) and
`tests/snes_pitch_target` pins 21 interpreter-vs-hardware cases (green, fails on the old ratio-only target by
construction).

**Round 3 wired it and the song defect is fixed (commit `5ceb233`).** The `.spc` route fills the converter's
`ctProgramTuning` from the snapshot's own ARAM `$1F00` page, `ff6AnnotateCtDriverPitchSlides` records each
`$C8` slide's `(base, from, to, length)` on the converted sequence (tracking the track's program, its notes and
the driver's `$C8`-THEN-note order), the Player emits the driver's integer register-space ramp
(`snesDriverSlideSeries`, `step24 = trunc(diff<<8/countdown)`), and `Player::writePitch`'s `WrapSnes` path now
MASKS the 14-bit register modulo `voice.stepLimit` (`0x4000*storedRate/outputRate` app units) instead of
clamping at 0x3FFF app units — the clamp was the dimension error that pinned the carrier. **Verified end to end
on the app** (build-ui shell, MCP seam, `999 Voice of Lavos.spc`): track-1 records are 5056→64256 (len 13) and
64256→50432 (len 132) — the measured hardware values — and the Player's modulation trace plateaus are 11837,
17231, 1866, 7247, 12676, 18026 app pitch units against the hardware's masked positions ×1.2706 = 11795,
17170, 1724, 7097, 12470, 17844, wrap cycles included. Tests: `snes_pitch_target` 41 checks, `ct_snes` 508
checks (fixture-gated Lavos records), both green. Named residuals (not the slide target): the software
vibrato's depth is relative to the note base while the driver's is relative to the current register, so a large
slide's vibrato swing is smaller than the hardware's; PMON stays on for the song's last ~1 s; per-song slots
32/33/34/38 stay outside the resident bank. Docs/135 §2/§4 and docs/94 §6C2 carry the measured numbers;
`scratch/lead/lavos_music_c8_FINDINGS.md` the full history.

**Round 4: the two named residuals investigated; both are register-level, not the user's defects.** (a) The
PMON mask's lifecycle is now measured rather than assumed: a frame-stamped Mesen capture shows the hardware
clearing `0x2A`→`0x0A`→`0x02`→`0x00` at emulated frames 333-336, and the driver's End handler at ARAM `$1D4A`
calls the `$D3` handler (`$1AB5`, clearing the voice's bit in `dp $58`/`$59` and recomputing the PMON shadow
`dp $8B`), the noise-off handler (`$1A68`) and the mask-clear routine (`$1A2C`). The song has no `$D3`
commands, which is why the converter emits no `0xC7`: the clear is driver behaviour at track end. The app keeps
its mask afterwards, but the carriers are released by then, so the difference is inaudible (docs/94 §6J, docs/135
§2). (b) The "vibrato depth base-vs-current" item needs its own isolated measurement: pm-hat's Strong Wind
comparison was a written-pitch RANGE over a window (694 vs 1,031 cents p-p), which mixes note changes with the
vibrato swing, so the difference is not attributable from that data; a dedicated single-note capture is the
probe. No code changed in round 4; the shipped package
(`dist/8Cetra-7a1e7aa-win64.zip`) already contains the Lavos fix and was verified with the packaged exe.

**Round 5: the Cursor effect's remaining "pitched downward" is fixed — the effect player applies the first
slide step at key-on.** The user heard it after the stored-rate fold and was right: `00.spc` saves PITCH 7,030
with KON pending, while the decoded note's own base is 5,716, and 7,030 − 5,716 is exactly one step of the
effect's `$C8 (12,+24)` register slide — so the first audible pitch is step 1, not the base. The app started at
the base (≈3.6 semitones flat for the first 10.4 ms of a ~70 ms effect) and caught up, which is why the earlier
per-tick check from tick 1 missed it. Fix: `Sequence::snesSfxFirstSlideAtKeyOn` (set only by the CT resident-SFX
decoder) + the Player's `0xA4` additive and driver-slide branches pre-step the series on the note-on frame.
Verified in the canonical shell: first cue frame 0 value 58 (was 0), written registers 8,951..17,329 app units =
7,049..13,646 hardware-equivalent vs oracle 7,030..13,620 (≤5 cents), rendered per-tick f0
1,718.8/2,031.2/2,359.4/2,687.5/3,000.0/3,328.1 Hz vs the user's reference 1,734.4/2,062.5/2,375.0/2,703.1/
3,015.6/3,328.1 (≤26 cents; tick 0 was 1,395 Hz = −370 cents before). All four measured CT slide sites start at
step 1, so the rule is the effect player's. `tests/ct_sfx_samples.cpp` +8 checks incl. a pre-fix control.
Details: docs/135 §1.

**SD2/SD3/SMRPG native output writers, verbatim-first (2026-10-24).** The user: "If you want to
throw in SD2 and SD3 and SMRPG to make them output to their own drivers I wouldn't complain." The
Phase-C pending stubs are replaced by REAL `sd2`/`sd3`/`smrpg` output drivers
(`codec/snes/sd2_suzuki_spc_encode.cpp`, `Sd2SuzukiOutputDriver` in builtin_outputs.cpp): an
unmodified song exports as the user's own snapshot byte-for-byte (fingerprint of the fresh
re-decode + convert/bridge vs the request, per-event opcode/operands PLUS key and delta after the
gate caught an opcode-only hash passing a transposed note), and an edited song is refused BY NAME
with the re-encode named as the follow-up. Gate `sd2_suzuki_export` (fixture-gated): SD2
verbatim 0 bytes different; SD3 and SMRPG verbatim likewise; edited-model and cross-family
refusals proven. Full `ctest`: **158/158 green**. The full sequence-stream re-encoders (docs/133
§5's spec) remain the named Phase-C+ follow-up for edited songs.

**SHIPPED: `dist/8Cetra-9548417-win64.zip` (SHA256 9F6E9239ECD8BD1B28EE1514C69F26AC79CA3E5A154358C8DDFF513955B5DCF4, 36 files).** The Cursor fix is verified IN THE PACKAGED BINARY, not only the build tree: launched `dist/8Cetra/8Cetra.exe` with `--rom CTSNES/Chrono Trigger (USA).sfc --snes-sfx 0` through the MCP seam, its first PitchSlideSlide cues are frame 0 value 58, frame 459 value 105, ... (the fixed series), and its offline render's per-tick f0 is 1,718.8/2,031.2/2,359.4/2,687.5/3,000.0/3,328.1 Hz against the user's reference WAV 1,734.4/2,062.5/2,375.0/2,703.1/3,015.6/3,328.1 Hz (-26..0 cents). The package was built from the clean commit 9548417 in a detached worktree (`C:\AI_Work\8Cetra-pkg-cursor`, `package_dist.ps1 -BuildDir build-pkg`) because the shared build-ui tree was being edited by another workstream mid-build (package_dist correctly refused twice); its isolation checks passed (launch, `--selftest-ui`, `--ui-strings` en+ja; the two FF7-fixture checks skipped because that worktree has no fixtures - the fixture-dependent music path is what the packaged-exe probe above covers). Earlier package labels in this file (7a1e7aa, 38fd8c9) are superseded by this one.

**The SNES S-DSP echo's host-rate conversion is band-limited in BOTH quality modes (2026-10-24, docs/136,
commit `2ab0239`).** The user: *"In 'High quality' mode the reverb sounds really nice ... any way we can make
the SNES echo not alias in normal and high quality modes? (this shouldn't be an emulation, it's just high
quality versions of what we have)"*. Two conversion defects were in `chip::SnesEcho`, both measured with the
same probes: (1) the input was the BOX AVERAGE of the host samples between two 32 kHz steps, which is not a
low-pass — a 19 kHz send folded to 13 kHz at only 0.9 dB below an 8 kHz passband control at 44.1 kHz (2.1 dB
at 48 kHz) because a one-host-sample step passes the alias at unity; (2) the wet return was ZERO-ORDER HELD,
putting a 20 kHz image of a 12 kHz tail at 4.8 dB below the tone. Now `SnesEcho` converts with the same
`spu_sinc.h` Blackman kernels the voices and the PS1 reverb use: a 65-tap host-rate anti-alias kernel whose
input is taken at the exact fractional host position (cutoff 16 kHz, stretched by hostRate/32000), and a
49-tap reconstruction of the wet return. BOTH quality modes use it — the user asked for no aliasing in Normal
and High and for a high-quality version of the effect rather than emulation; the deliberate exception is
documented at `RenderQuality` in `play/player.h`. At exactly 32 kHz both conversions are bypassed, so the
S-DSP arithmetic (FIR/EDL/EFB/EVOL/FLG/EON) is still sample-exact and every pinned 32 kHz render is unchanged.
Fixed wet delay: 65 host samples = 1.47 ms at 44.1 kHz (68 = 1.42 ms at 48 kHz), reported by
`wetDelayHostSamples()`. MEASURED AFTER (printed by `snes_echo`): 19 kHz fold 59.3 dB below the control at
44.1 kHz / 51.2 dB at 48 kHz; 20 kHz image 57.2 / 82.1 dB down; 8 kHz and 12 kHz passband controls 0.347 and
0.491 of full scale. A new fixture-backed section renders the real FF5 snapshot `101 Ahead on our Way.spc`
through the shipping importer at 32/44.1/48 kHz with the echo bypassed, soloed and normal: echo-only
0.1163/0.1162/0.1162 against dry 0.2520/0.2522/0.2520 — the converted echo's LEVEL is the hardware path's at
every rate. `tests/snes_echo.cpp` 67 → 102 checks. FULL `ctest` 158/158; all 16 selftests against
`build-ui/ui/akseq-verify.exe` (the user's shell held the canonical link; no process killed); zero warnings.
The packaged binary was built from a clean worktree at `2ab0239` (the shared `build-ui` shell could not relink
while the user's app was open): `dist/8Cetra-2ab0239-win64.zip` (SHA256
`1D94B812AFF197D3E062FD41358DB5411810885A49C3A076E5DE477CB507C4CD`, 36 files), README-FIRST records the
commit, isolation checks passed (import audit, launch+screenshot, `--selftest-ui`, both `--ui-strings`); its
two FF7-fixture checks SKIPPED as in earlier clean-worktree packages, and `--selftest-hex` against the packaged
exe exits 3 (its own SKIPPED contract: the compiled fixture path is in the fixture-less worktree). A clean A/B
against the parent commit `d5adf60` (its own worktree) shows a PS1 song rendering **byte-identically** across
both builds, and the FF5 full-mix RMS agreeing within ±0.3 dB in every measured window except one 3.2 dB
beating window (1–4 s) — the wet return's new 1.4 ms offset changes its interference with the dry, not its
level; [14] is the level measurement. One pre-existing, out-of-scope observation: the persisted
`reverbWet` setting is never applied to playback at startup (only the Preferences apply path calls
`Playback::setReverbWet`), so the settings file's documented "0 silences it" does not take effect on a fresh
session; named here, not fixed in this round.

## Round 2026-10-24 (later) — the N-SPC full-driver audit (glm-5.3-flash:nspc-audit)

The user's audit round: every N-SPC opcode checked against the VGMTrans reference per driver,
effects incl. echo verified, master tuning questioned, Mesen/app parity, cross-song spill, ROM +
SFX import. Commits **969a9b6** (four decode/bridge/writer defects fixed), **fc6e3b0 + adac262**
(a tuning-law change and its revert — see docs/132 §8 for why), **392774c** (docs/132 §5.6
correction + §8/§9/§10: the pitch-law open question with raw captures, the ROM/SFX assessment,
the spill test).

FIXED in 969a9b6, each with a gate check: (1) SMW's silent drums — the bridge hardcoded the
Standard percussion base `$CA`, so every Earlier drum byte `$D0-$D9` resolved to slot 6..15 and
no kit program was ever emitted; the base now travels on the probe through one source shared by
bridge/bank/writer. (2) The unclosed pattern loop — the decode unrolls `$EF` calls but the
bridge emitted a bare `0xC8`, which paired with the playlist loop's `0xC9` and looped the song
from the call site; the bridge now emits nothing for a call (counted). (3) `$E5` master volume
wrote the expression cell the note velocity also lives in (the next NoteParam erased it);
master × track now multiply into the model's one volume cell, as the driver computes gain.
(4) The edited-song re-encode was broken three ways: Standard operand widths written into
Earlier streams, every per-section End written as a `$00` (ending the flattened track after
section 1 — measured 229 of 1415 notes on SMW 02 Title), and the section header laid over the
playlist's jump word (track 0 decoded the playlist itself: 1 of 159 notes). Profile widths,
Ends dropped, section at region+6; an edited SMW song now round-trips every note.

MEASURED, OPEN (docs/132 §8): the register-law round (synthesized chromatic probe played
headless in Mesen, S-DSP registers at ENVX edges) proved the driver's ladder exact 12-TET and
the §2.5 pitch law incomplete at words like `$07A8` (measured root 48.00, law 59.98; patching
`$0380`→`$0280` on the same slot moved the root by zero, so the pitch bytes are not a plain
multiplier across the range). The first fix modelled it as a register wrap and was REVERTED —
its mechanism cannot occur (the `$0217` product never reaches `$3FFF` on any real word). The
drum rows: hardware P(slot 0) = 4207 at kit key 60 = −0.46 semitone from natural rate; the
natural-rate rows the bank already builds are the best measured behaviour and stay.

TESTED, NO SPILL (docs/132 §10): sequential app loads Opening → Fillmoa → AR2 Title → Opening
give 3 distinct track states with the reload byte-identical — the decode/bank/bridge path is
clean in this build; a future report should name the song pair.

VERIFIED: the full `ninspc_spc` gate green in an ISOLATED worktree build at 392774c (the shared
`build-ui` produced self-contradictory runs of the same check during the round — a stale 09:08
object and racing links while four agents build; the worktree is the authoritative bar).
Full `ctest` and packaging follow below.

## Round 2026-10-24 — Radical Dreamers full support (docs/137)

**VERIFIED AND CLOSED (commit `c71fce3` is the RD core; the UI wiring + docs commit follows it on
`main`).** Full support for *BS Radical Dreamers — Le Trésor Interdit* — AKAO SNES V4 with the `BSGAME`
minor version — input (`.spc` + the headerless cartridge's music list and SFX), the **native `rd` output
driver as the RD session default**, and the **FF7 conversion path that PSF export uses** (`ff7` selectable,
never default). All four workstreams are independently verified: `rd_snes` 446 checks, `rd_rom` 590,
`rd_spc_export` 172, `rd_convert` 972 — 0 failures each; `ctest` **163/163**; `selftests_all` **16/16**;
`--ui-strings` **81/81** in en and ja; zero warnings. Measured on the shipped path: RD `.spc` opens as
driver `rd` with `target=rd` and the SNES/SFC hardware view; the ROM lists **24 songs** (fixture order) and
opens "01 Summer Day" as 7 tracks / **934 notes** / 72.12 BPM; the Sound Effects tab lists **109** resident-
bank effects and opens them; the native writer exports **65,920 bytes** (sha256 `9ed735c2…`) that re-imports
exact and whose VGMTrans MIDI equals the source capture's; `--output-driver ff7 --export-psf` reloads as
7 tracks / 934 notes / endTick 8160. Mesen 2 MCP (headless) shows the exported `.spc` playing non-silent
(7 voices ENVX > 0, BSGAME table intact, DIR `$22`, timer cells `$F1=$03/$FA=$27`); 8Cetra MCP reports
`driver=rd`, `format=SNES AKAO V4`, `bpm=72.1169`, 7 tracks. Screenshots: `docs/images/rd-spc-playing.png`,
`rd-rom-songlist.png`, `rd-rom-sfx-tab.png`. Named limits (docs/137 §9): per-song sample packets `[U]` for
the ROM route, RD FIR table unlocated, `$F9/$FA/$FD/$FE/$EB` plan-only with zero corpus sites, and the
`$2380` per-program ADSR gate for the slot bank pending in another workstream's file.

Measured and landed before the section was opened: the BSGAME profile (driver at ARAM `$0200`; command-length
table `$1864`/driver+`0x1664`, note ladder `$203B`/`+0x1E3B`, pitch table `$1FF5`/`+0x1DF5`, command-address
table `$17EC`; song header `$2400`, track region `$2424`; timer 0 `$27` with no operand scale — 24/24
snapshots), the BSGAME event map (`$F4` VolumeAlt, `$F7`/`$F8` one-operand echo feedback/FIR, `$F9`/`$FA`
CPU-controlled, `$FB`/`$FC` percussion, `$FD`/`$FE` unknown), and the cartridge: HiROM, 2 MiB, driver at ROM
`0x0D0BFC`, a 24x3 song-pointer table at ROM `0x0D4208` (HiROM `$CD:4208`) resolving 24 contiguous
length-prefixed records in bank `$CF`, no title table (titles from the fixture convention), and the eight
"ambience" fixtures proved to be music records rather than SFX. The registry row `rd`, `isSnesWriterDriverId`,
`kSourceOutputTargets {"rd","rd"}`, the instrument profile and the en+ja `driver.title.rd` strings are in.

Still being verified as this section was written: the BSGAME decoder/probe (`rd_snes`), the headerless-ROM
module and SFX list (`rd_rom`), the native writer + default-target test (`rd_spc_export`), the FF7
conversion/PSF reload (`rd_convert`), shell wiring and the full gate run.

## Round 2026-10-21/24 — FFX / PS2-SPU2 support, plan 122 executed through P5 (docs/144)

**EXECUTED AND VERIFIED.** The user's FFX ambition became a first-class **PS2/SPU2 session profile** and
input/output family: a 48-voice (2 cores × 24), 2 MB, two-core hardware profile; a 64-track model
ceiling; bank identity (`AkaoBank::id`); the VU's 8/24/48 SFC-PSX-PS2 views with the PS2 ARAM budget;
PSF2 container + SquarePS2 BGM/WD input (`ffx`, 92/92 corpus); the **`ffx` PSF2 output writer** (the
user's 2026-10-21 decision reversal — data-only, the user's own `ffx.psf2lib`, never emitted); the
**ffx→ff9 24-lane downsize with a per-song loss ledger and the 448 KiB usable bank fit**; and the
**per-core SPU2 reverb** measured from the oracle's register dump and split per core. `docs/123` is the
P0 research report; `docs/144` is the implementation record with every measured number.

Landing commits (in order): `ce5ca62` (64-track ceiling) · `12fc18b` (48-voice two-core profile, 2 MB,
`HardwareProfile`) · `5837b3b` (`AkaoBank::id`) · `472452a` (48-voice session proof) · `8323526`
(model-wide 64 ceiling) · `cec3e48` (SFC/PSX/PS2 system-mode buttons, PS2 chip label) · `f119bda`,
`66ec3da`, `b2f11bb`, `6e271f8` (stereo pairs, polyphony, WD loop) · `ff1fd87` (PSF2 container) ·
`c0bdfed` (FFX input driver) · `6f3bb88` (bends + reverb map) · `c732e11` (reverb modal names SPU2) ·
`7382500` (polyphonic export) · `ac92a40` (chord art) · `169bf27`/`5381a4b` (per-note velocity) ·
`17bbfe0` (SPU2 reverb unit, measured room) · this round: per-core wet split (`spu_voice` second bus +
two Player units), the P3 effect completion (sustain/LFO/pan-LFO/ADSR mapped by measurement, **and the
reverb-send correction: 0x60/0x61 ARE the per-track send** — the earlier "no reverb opcode / send is a
driver default" model was wrong and over-sent reverb on every track; now 0x60→0xC2, 0x61→0xC3 at the
event tick, 137 of 1105 tracks dry), the ff9 bank fit (`fitBankToSampleBudget` + `psf_writer` wiring),
and the P5 hardening gates `ffx_hardening` + `ffx_effects`.

Measured highlights (full numbers and every measured effect law in docs/144): **92/92 FFX songs
import**, 1105 tracks zero desync; the import/render gate `ffx_import` **69/69** (stereo-pair halves,
bank-labelled rows, the exact bend law), the new `ffx_effects` gate **53/53** (sustain baked into note
durations; LFO #1 → `0xB4/0xB5/0xDD`, LFO #2 pan → `0xBC/0xBD`, ADSR fields → `0xAD/0xB1/0xB2`;
report-only set `{0x0A,0x0D,0x28,0x29,0x3E,0x7F}` with 0 dropped diagnostics), `ffx_export` **35/35**
(the oracle plays the exported `.minipsf2`; bendy round trip 400 vs 400; C2/C3 ↔ 0x60/0x61 send round
trips equal), `spu_reverb` 142/142, `ffx_hardening` **795/795** (down-size ledgers, 92-song ff9 write
corpus, perf, memory). PS2 performance: densest song 105a Other World (37 tracks) renders **15–19×
realtime**, a 48-held-note worst case **8–11×**, bank 933 KB = 44.5 % of the 2 MB profile. ff9 downsize:
76/92 songs need the bank fit, 61 fit after trimming, **15 fail by name** (one sample alone is larger
than the 448 KiB usable profile: 12 Hymns ~460–500 KiB, 105c 794,336 B, 902 478,544 B, 903 867,280 B) —
never a silent write. Reverb parity is structural (oracle per-core VMIXEL/VMIXER masks, now explained by
the 0x60 sites, vs the app's per-core wet energy); wet-audio parity is NOT claimed because the oracle
traces registers, not PCM. Named limits: FFX `0x02` loop-count law [U], FFX-unused opcode bodies [U],
flat-overlapping region resolution [U], the `ffx` writer has no effect-event inverse yet (named per
event), PS2 output requires the user's own `ffx.psf2lib`, and the Info card/modals were corrected to
name the SPU2's measured rooms instead of the PS1 Hall preset.

Also verified in this round's tree: full `ctest` **170/170 passed** (the one failure found mid-round,
`playback_window`'s stack-overflow segfault, was this round's own regression — two inline `Spu2Reverb`
units grew every `play::Player` and tipped the test's ~1 MB main frame; the units are now heap-allocated
only for an SPU2 session, `player.cpp`), `--ui-strings` en+ja unresolved=0 (1652 locale keys, loc_catalog
11585/0), canonical `--selftest-ui` PASS, and the FFX Song tab reports `chip="PS2 SPU2" arch="PlayStation
2"` and `ARAM PS2 470K/2048K`. Note: `--selftest-ui` WITH a song loaded still fails its effect-rack pane
checks on an FF7 song identically — pre-existing and not this round's (docs/144 §144.9).

**FFX reverb room (2026-10-24, after the P5 round):** the user reported To Zanarkand's reverb
should be longer ("hall maybe?"). The driver selects the SPU2 room PER SONG: oracle traces of all 92
fixtures show 68 songs keep the startup Studio Large window (ESA 0xFC810/0xC810, span 0x37F0 hw) and
24 switch the whole area to Hall (102 In Zanarkand: ESA 0xFA910/0xA910, span 0x56F0 hw = 22,256 vs
14,320 halfwords). The selection lives in driver code, not in the BGM/WD bytes, so the measured 24-id
table is carried in `core/include/akseq/codec/ps2/square_ps2_reverb.h`; the import stores the preset in
`Sequence::reverbType` and the Player generates both core windows from it
(`spu2ReverbConfigForPreset`, which reproduces both measured configs field for field). DSP card and
reverb dialog name the song's room. `spu_reverb` is 159/159.

**FFX sustain as a model event + the Sustain tab (2026-10-24, next round):** the pedal is no
longer baked into note durations; it is a model event (0xFB `SustainPedal`, FFX writer maps it back to
the driver's 0x3C) and the Player holds a note-off that lands under the pedal until the pedal-up
(`PlayerOptions::sustainEnabled`). The measured ledger is unchanged (524 sites / 1,086 deferred / 1,480
model notes; 102 alone 176 sites) and ffx_import/ffx_effects/ffx_export are 69/60/35 green. The tab is in
the EFFECT RACK with all the other effect tabs (the user's correction: it must not be a sidebar rail tab):
`EffectKind::Sustain` is a switch page like Echo/Reverb, so the rack Main page shows `Sustain 88 pts` for
102 track 1 and the tab strip reads Main | Tempo | Markers | Volume | Reverb | Sustain, with the pedal
ON/OFF lane and switch page inside; screenshots looked at on 102 track 1. A first attempt that rebuilt the Player from the toggle WEDGED the window
when the click came through the in-app MCP seam; the render-time hold replaced it, verified live (toggle
while playing, app still answers, audio continues). MIDI CC64 is the documented lane this feeds.

**Shipped-binary verification of the FFX fixes (2026-10-24, later the same night):** the packaged
`dist/8Cetra/8Cetra.exe` (built 21:37) was opened on `FFXPS2/102 In Zanarkand.minipsf2` and the
screenshots were looked at: the Song Info card reads `PS2 SPU2` / `ARAM PS2 486K/2048K`, and its DSP
REVERB row now names `Hall (SPU2 core 0 + core 1)`, `22256 halfwords / core`, `89024 Bytes (2 x
44512)` - the per-song room, not the battle default; `Playback & Loop Structure` says `NO LOOP DEFINED`
for this song. The new Sustain tab (rail 8) in the same packaged binary reads `Sustain Pedal`, `This
song carries 176 sustain-pedal events (88 down, 88 up)` and its On/Off button toggles
(`Sustain: ON (pedal played as written)` / `Sustain: OFF (release every note at its note-off)`);
`--ui-strings` in that binary is `113 of 113 resolved PASS`. The canonical tree bar after the fixes:
full build exit 0 (no `ui/` warnings), `ctest` **170/170**, `selftests_all` **16 run, 0 failed, 0
skipped**, full ctest was re-run after a8b2980 (cue-kind name table / AKAO 0xE0) because that commit
fixed six tests the sustain commit had broken (pitch_slide_semantics, ff6_opcode_widths, cue_trace,
ff4_import, ff6_loop_break, ct_sfx_samples). The user's other two reports could not be reproduced in
the current engine and are reported as such rather than claimed fixed: a 130 s offline render of 102 has
NO loop wrap (the model ends at ~98 s, `hasLoop()==0`, silence after; the song's C8/CA markers are
per-track and the Player defines no song loop), and the high keys 76..91 all carry BOTH stereo-pair
articulations (14/15, 16/17, 18/19) with the render balanced between channels (measured in the same
probe; the oracle also keys two hard-panned voices for keys 85..91). The overlap-looping/high-note/
right-only reports remain for the user to re-test on the packaged build.

**THE INSTRUMENTS TAB LISTS THE FFX WD BANK AS ONE INSTRUMENT (2026-10-24, 144.14).** The user: "not 20 different regions in the list.. it should be one piano instrument with all samples assigned to it (and if it's a stereo pair, the samples should be listed in rows hard panned left and right)". The flat bank was always right; the model the pane built was FF4-7's one-instrument-per-program shape. `config/instrument_layout.h` + `AkaoBank::instrumentLayout` now carry the source's own grouping, the FFX importer fills it in its region walk, and `modelFromBank`'s layout overload builds ONE instrument with its 20 regions/samples; an empty layout is the exact old 1:1 model (all PSF/cartridge banks). Screenshot on 102: `INSTRUMENTS (1)`, `000 WD 130 instrument 0`, KEY MAP REGIONS with PAN alternating 0/127. `ffx_import` 90/90, `instrument_model` 400 checks, `instrument_standard` 330, `ffx_hardening` 795/795.

**FFX Song List preview fix (2026-10-24, next round):** the user's "all I can hear is the right
channel with reverb" on 102 In Zanarkand was the preview sandbox Player built without the SOURCE's
material flags: `polyphonicTracks` false collapsed each stereo pair to its hard-right half, and
`useSpu2Reverb` false ran the PS1 reverb instead of the song's SPU2 room (Hall). The FFX preview branch
now derives those two (plus the 48-voice profile, the target's velocity lane and the sustain switch)
the way `Playback::load` does, and `.minipsf2`/`.psf2` rows default their preview target to their own
ffx writer. `--selftest-songlist-preview` gained a fixture-gated FFX case that measures BOTH channels
and the session flags; run before the fix it failed with the report's own numbers
(`polyphonic=0 spu2=0 L/R=0.21 FAIL`) and after it passes (`polyphonic=1 spu2=1 L/R=0.70 PASS`), with
the rest of that suite still green.

## Round 2026-10-25 (later) — the N-SPC CARTRIDGE round: music AND sound effects from the ROMs

**IMPLEMENTED AND VERIFIED.** The user's request: *"make the N-SPC drivers be able to load music and
sound effects from the roms"*. Delivered as one façade (`ninspc_cart.h/.cpp`) plus three game
readers — `ninspc_actr_rom` (ActRaiser + ActRaiser 2 music, new), `ninspc_smw_sfx` (Super Mario
World effects, new), `ninspc_actr_sfx` (both Quintet games' effects, new) — with Super Mario World's
2026-10-24 music route (`ninspc_rom`) folded into the same shell branch. Every row is assembled from
the cartridge into the ARAM image the driver would run and decoded through the ONE `.spc` path, so
the ROM route and a `.spc` snapshot share decode, bank, bridge, output target and playback by
construction. docs/132 §9 is rewritten as the measured record (schemas for each game, the corrected
SMW SFX layout, every approximation counted).

Measured: **19/19 ActRaiser + 15/15 ActRaiser 2 + 36/36 Super Mario World songs** and **39/39 +
39/39 + 92/92 sound effects** build and decode from the `.sfc` images alone. The ActRaiser music
gate compares every decode against the fixture snapshot (notes/tracks/endTick): 34/34. `docs/132`
§9.4 records the SMW SFX block (ROM `$70E46` = ARAM `$5570`, 19 nine-byte instruments, SET1 42 ids
/ SET2 52 ids, 94 streams, 92 rows; SET1 `$22`/`$24` excluded by name) and the correction that the
old `$1380/$1390/$13A0 → $1Dxx` words are per-level MUSIC, not effect selectors. §9.5 records the
Quintet resident banks (A1 ROM `$32C6C` → ARAM `$2400`; A2 ROM `$E30F3` → ARAM `$1400`), the
`word 0 = header` table rule, the driver-proved SFX program path (A1 skips the `$11FF` BGM base, A2
skips the `$0FE0` lookup; programs 0..11 only) and the sample-ORDER tables (A1 `[0..8,14,9,10]` at
ROM `$33333`, A2 `[0..11]` at ROM `$E382A`; a naive in-order copy is wrong for A1 sample 9).

**Shell path verified on the shipped route** (the user's `akseq-qt.exe` held the canonical link, so
the verified binary is `akseq-verify.exe` linked from the same objects): `--rom` lists 19/15/36
songs; `--snes-song 0` opens ActRaiser "01 Opening" (8 tracks / 1224 notes, driver `actraiser`, bank
54 articulations / 154,464 B SPU-ADPCM), ActRaiser 2 "01 Title" (8 / 915, 52 / 183,360 B) and SMW
"02 Title" (8 / 7452); `--snes-sfx 0` opens an effect on SMW and ActRaiser (through `openSpcBytes`,
so bank/bridge/playback are the ordinary ones); `--snes-effects <dir>` wrote SMW 92 + manifest and
ActRaiser 39 + manifest, every row `reimport=ok`. The Sound Effects tab is fed by the same
`romCatalog()`; screenshots were looked at (ActRaiser list, loaded song with tempo lane, SMW pane,
SMW and ActRaiser effects opened — status bar reads `Sound Effect 1:01`, 8 tracks / 1 note and
`Sound Effect 06`, 8 tracks / 20 notes).

**Verification bar for this round:** full Release build (only the expected `LNK1104` for the running
`akseq-qt.exe`; no warnings), `ctest` **179/179 passed** (the four new gates `ninspc_actr_rom`,
`ninspc_smw_sfx`, `ninspc_actr_sfx`, `ninspc_cart` included, beside the existing `ninspc_spc`),
`selftests_all` **16 run, 0 failed, 0 skipped** against `akseq-verify.exe`, `--ui-strings` en+ja
resolved.

**NOT CLAIMED — the user's audit is next.** Music FIDELITY: the user reported on 2026-10-25 that
"ActRaiser music and SMW music is bad" and asked for this round to finish the loading work only.
The loaders are not the suspect — they reproduce the cartridge uploads byte-for-byte (34/34 fixture
parity for the Quintet songs; the snapshot gate unchanged) — so that audit should look at the
shared N-SPC decode/bank/playback path, i.e. the open pitch law (docs/132 §8) and the drum-slot law
(§2.5). Named limits of this round: SMW's excluded silent rows, ActRaiser 2's unlocated sound-id
pointer table and undecoded per-song sample loader (fixture-derived, audited), no effect names
(the cartridges name none), audible SFX playback not emulator-verified, and the SMW SFX
approximations in docs/132 §9.4 (volume→velocity quantisation, 23 SET-2 noise-form effects play
their BRR record instead of the noise generator, 2 looping rows play once).

## Round 2026-10-25 (later) — Impulse Tracker folders: song-list rows and preview (docs/148)

**IMPLEMENTED AND VERIFIED.** The user's request: *"Let's add music previewing for folders with
impulse tracker files please"*, with *"i:\music work is your best bet for that"* naming the folder.
`.it` input/output itself landed in docs/138–142; this round adds the folder surface the request is
about: a folder of modules is a song-list collection now, and clicking a row auditions it.

Three gaps were measured and closed. (1) `folderSongPaths()` did not list `.it`, so `I:\music work`
— 80 `.IT` modules + 3 `.spc` + 1 `.minipsf2` at its root, with 31 `.it~` backups correctly ignored —
listed **4** files and now lists **84**. (2) `previewPlaySong`'s folder branch had `.spc`/`.nes`/PSF
routes only, so a module row fell into `loadChain` and reported the preview error. (3) the Song List
dialog/pane read a folder row through the PSF reader, so a `.it` row's driver/tracks/tempo were blank
and the output combo stayed on the session default.

Implementation: `ui/it_preview.h` (header-only) holds the ONE registry import route
(`importItModuleBytes`/`importItModuleFile` — the same `detectInputDriver` + driver `read` the open
path runs, now also used by `openItModule` so the two cannot diverge) and a cheap
`describeItModuleFile` for the info column (container parse + a no-bank import: track count and first
tempo, no PSX-ADPCM transcode on every arrow-key move). `previewPlaySong` gains an `.it` branch that
imports the module, hands the Player its sample bank, expands the per-note velocity table through the
new shared `ui::prepareVelocityForPlayback` (now also behind `Playback::load`, so the audition and the
load play the same velocity law), sets the sandbox rate to `audioSampleRate()`, and applies
`applyPreviewOutputTarget` + `applySourcePitchPolicy`. The row's default target is `it` (the
registry's same-id rule: `it` is both input and output driver) on both surfaces: the dialog suggests
it on the row change, and the shell's folder fallback pulls it when no dialog is open. The info card
shows the module's own 26-byte song name, `IMPULSE TRACKER (IT2)` driver/version, tracks, tempo and
`None (Bypassed)` reverb; Length stays blank because a module carries no length tag (named limit,
docs/148 §5).

**Measured through the shipped path.** `--selftest-songlist-preview` (new `.it` case, fixture-gated on
`I:\music work/ff7ct1.it`): `folderRows=84 row=43 suggested=1 target=it started=1 peak=16574
rate=44100/44100 click=55ms -> PASS` — the folder lists the modules, the dialog names `it`, the
session target was forced to ff7 first and the row pulled it back to `it`, and the Songs tab's own
Preview button produced audio at the device rate (55 ms import+bank cost for that 142 KB module).
Falsifiable: reverting only the listing gives `row=-1`; only the preview branch gives
`started=0 peak=0`; only the dialog suggestion gives `suggested=0`.

**Verification bar:** Release build zero warnings (`/W4 /WX`; the canonical link was held by a
running `akseq-qt.exe`, so the app-side checks ran against `akseq-verify.exe`/`akseq-itverify.exe`
linked from the same objects); `ctest` **179/179 passed**; `selftests_all` **16 run, 0 failed,
0 skipped**; `--ui-strings` en+ja resolved. The packaged binary the user runs was then verified
directly: `dist\8Cetra\8Cetra.exe --selftest-songlist-preview` printed the `.it` PASS line above and
exited 0 (22 PASS lines, no FAIL). Screenshots looked at: the Open modal over `I:\music work`
(EN and JA) and the Songs tab after opening `I:\music work\ff7ct1.it` (`shots/it-folder-preview/`,
git-ignored). `--folder "I:\music work" --song 43` printed `songSwitch 43: opened`, so the new row is
not audition-only — accepting it opens the module through docs/138's route.

**Concurrent-commit note:** the UI half of this feature was swept into commit `0ef66c6` by the
parallel N-SPC round, whose message names these files explicitly; this round's docs commit adds
docs/148 and the index/STATE records only.

## Instruments and drum kits from every input driver (2026-10-26, docs/150)

The user: *"Right now there's instrument 0 because none of the samples in ActRaiser (N-SPC) or some other
drivers are not creating single sample instruments, or drum kits like it should be. FF4/5/6 are definitely an
example of what should be done, and CT is an example of what the drumkits should look like."* Measured on the
binary the user runs (`dist\8Cetra\8Cetra.exe`, `AKSEQ_INSTRUMENT_LIST_DUMP=1`): the Instruments tab listed
**0 rows** for every ActRaiser 1/2, SMW and SD3/SMRPG import (`.spc` and ROM routes alike), while CT (30),
FF5 (18), FF6 (15/71) and the foreign auto bank (10) were correct.

Cause: `buildNinSpcBankForImport` and `buildSuzukiSpcBankForImport` fill `articulationNames` but leave
`AkaoBank::programMap` empty on purpose (their bridge writes the ROW INDEX into the `0xA1` operand), and
`InstrumentPanel::listedPrograms` walks `programMap` for exactly that combination — an empty walk. Fix: both
builders now declare `AkaoBank::instrumentLayout`, one single-sample full-range instrument per row named from
the row, with the percussion rows flagged through the new `BankInstrumentLayout::drum` so `modelFromBank` marks
them `InstrumentKind::Drum`. After: ActRaiser 1 Opening **0 → 34** (32 melodic + 2 drum rows), ActRaiser ROM
song 0 **0 → 54**, ActRaiser 2 Stage Clear **0 → 14** (`Drum 0`, `Drum 1`), SMW Title **0 → 27**, SD3 Not Awaken
**0 → 9**, SD3 Left-Handed Wolf **0 → 17** (`Drum 2`, `Drum 9`), SMRPG Happy Adventure **0 → 38** (12 drums);
CT/FF4/FF5/FF6/auto/PSF/NES unchanged. Pinned by `ninspc_spc`'s bank phase, `suzuki_spc`'s bridge block and the
fixture-free `instrument_model` layout test, and falsified by disabling the layout append (`ninspc_spc` fails 97
checks). Full account and the per-driver table: `docs/150-instrument-lists-from-every-input-driver.md`.

## Chrono Trigger PSX disc: the SNES rows play the right samples (2026-10-27, docs/124 section 124.6)

The user: *"When it scans, it does pull the SNES songs in (good), but it plays everything with the wrong
samples. I understand Square probably put in a slightly different ROM or it could be the japanese version of
the game, but we need it to load the correct samples per song please."* Both guesses were right about the
cause and wrong about the fix: the disc's `ROM.BIN` is the Japan cartridge, and its music bytes are IDENTICAL
to the US fixture but the whole block sits **0x92 bytes lower** (all 1252 plan payloads byte-identical, 1251 of
them at exactly `-0x92`; the percussion array is `-0x46`), so the recorded US offsets read the neighbouring
sample for every instrument.

`buildSnesRomSlotBankForImport` now joins each plan row on CONTENT: a new generated header
(`ct_rom_sample_fingerprints_generated.h`, from `tools/make_ct_rom_sample_fingerprints.py`, provenance-stamped)
bakes an FNV-1a anchor + SHA-256 verifier per row, one hash per percussion record, and a track-hash-keyed plan
for the one capture with no US header (`999 Unknown Fanfare.spc`, which the Japan cartridge holds at its
headers 81/82 -- 681-byte track region, 15 rows). The US dump keeps its byte-identical scan-free path; a moved
image is resolved in one pass over the ROM, every hit verified by SHA-256; the percussion array is located by
shape AND by how many of its records match (the Japan image contains a shape-valid lookalike at 0x70E0B that
scores 0/83); `sourceBrrOffset` is the image's offset so exports copy the right bytes; the Japan-only headers
get the capture's title.

Measured: on the Japan ROM song 24 now reports 76 articulations / 13 recorded loops / 17 tuned / 9 resident /
3 drum rows with track names `sfx`/`water`/`timpani` -- identical to the US dump -- and all 82 real songs build
a slot bank (80 index plans relocated by content, 2 content-keyed), 0 auto-bank fallbacks. On the disc
catalogue, `--iso` SFC row 48 (`Fanfare 1 (SFC/SNES)`) opens with the same track names as the cartridge
route. Tests: `ct_snes` 519 checks, `sntp_iso` 55 checks, both 0 failures; full ctest on the shared tree 187/187 passed (404.24 s); the clean-worktree package gate is 186/187 with the pre-existing unrelated ninspc_decode_audit red named in docs/124.6b; packaged into
`dist\8Cetra` and re-measured on the promoted exe (packaged from a clean worktree at e969ef4, dist\8Cetra-e969ef4-win64.zip sha256 44A45276496E6E187F470A873A17CB2C4883D08A15F8A60C94BCF6481E7B90A0, promoted to dist\8Cetra and re-run on the disc). Documented, with the measured offsets and the
content-join design, in `docs/124` section 124.6.
Follow-up from the same report: the Song List's per-row target suggestion for a mixed catalogue resolved
through the DISC's id (`ctpsx` -> FF9), so selecting an SFC/SNES row suggested FF9 even though opening it
targeted `ct`. `CatalogSong` now carries the row's own `sourceDriverId` (the CT PSX paired list stamps its SFC
rows with the embedded cartridge's driver), and the Song List dialog/pane resolve the DRIVER row and the
suggested target through it; the PSX rows keep FF9. Pinned by `--selftest-song-tabs` with `--iso`
(`song tabs iso target: PASS: SFC row suggests ct (want ct); PSX row suggests ff9 (want ff9)`), which also
exposed and fixed an empty-sound-effects-tab false FAIL on this disc.

## Chrono Trigger SNES follow-up round: echo delay, Frog's Theme bends, Undersea PWM pitch (2026-10-27)

Three of the user's reported defects are fixed, each measured and committed with its evidence:

* **Wrong echo settings on a number of songs** (`8135fa1`). The CT ROM route hardcoded EDL 5 (80 ms) for every
  song (plus corpus-default EFB/EVOL/FIR/EON) because a cartridge song has no register block. Measured across
  the 92 captures, EDL is **3..15** and only **24/92** are at 5. `tools/make_ct_rom_echo.py` bakes each song's
  canonical capture's DSP echo registers and `decodeFf6RomSongToFf7` feeds them to the converter; the PSX
  reverb preset follows the per-song delay. `ct_snes` 527 checks green.
* **Frog's Theme bends far too deep / like a transposition** (`ddc9b51`). Only the `.spc` route filled
  `Ff6ConvertOptions::ctProgramTuning` (ARAM `$1F00`) and called `ff6AnnotateCtDriverPitchSlides`; the ROM/SNES
  route did neither, so every cartridge CT bend used the old semitone-ratio model. The tuning page is now baked
  per ROM song (95 x 64) and the annotation runs: **Frog's Theme (song 42) gets 34 driver-ramp slides, 0
  before**. `ct_snes` 532 green.
* **Undersea Palace's PWM pitch** (`4f2804d`). The dense S-DSP trace in the tree
  (`scratch/ct/pwm_fine_308 Undersea Palace.json`) shows voice 0/1 sounding SRCN 16 at PITCH
  **2856/4280/4534/5712** for model keys **65/72/73/77** (exact equal temperament, 4280 at key 72). The 56 kHz /
  112-sample row plays 500.0 Hz at unity, so key 72 needs **+76.5 cents**; the old stored-rate fold put it at
  key 62, about **9 semitones sharp**. The row is now key 72 + 77 cents. `ct_snes` 533 green.

Also this round: `AGENTS.md` gained **section 12** (never delete user data; fixtures read-only; no junctioned
build/worktree trees; enumerate reparse points first; quarantine over delete) after the fixture-deletion
incident, and `ff6_spc_dump` prints event operands (needed to identify the PWM track).

Still open from the user's list: **Quiet Beach .spc is broken hard** (its samples are provably identical to the
song's ROM plan; the suspects are the streamed `noise2.wav` substitution into slot 4's shared SFX sample and the
out-of-range slot-137 row -- one symptom sentence would settle it), and the **delayed note starts** on Boss
Battle 1 / Bike Chase / Last Battle (first-note dump: tracks enter at ticks 96..624; must separate composition
lead-in from a playback shift before editing). Full ctest/selftests/package for this round: see the round report.

Package and verification for this round. The shared tree ran `ctest --test-dir build-ui` **186/187** after the
three fixes; the single red is the **pre-existing, unrelated** `ninspc_decode_audit` (`$00 is the End event`),
which is red before and after this round and is not a CT test -- every CT test is green (`ct_snes` 533 checks,
`sntp_iso` 55). The package was built from a CLEAN worktree at `52b7de4` **without any junctions**: its
`CTSNES` fixture and the `scratch/ct/samples` audition BRR were COPIED into the temp tree (the new AGENTS
section 12), where `ct_snes` again reports **533 checks / 0 failures** on the packaged sources. Artifact:
`dist\8Cetra-52b7de4-win64.zip`, 41 files, sha256
`926FB641B721170AC99BFB9E8D83D62BB51CFB3B45C66C9D40EDF036E986B4CA`, promoted to `dist\8Cetra`. The promoted
exe opens Frog's Theme (`snes-bank` from snapshot `119 Frog's Theme.spc`, `target bake target=ct source=ct`)
and `308 Undersea Palace` (`spc-bank` 24 articulations), and `--ui-strings` resolves 261/261 in en and ja.

Quiet Beach ADSR (2026-10-27): the reported "ADSR not playing correctly on SC 02" was the Player refusing to write
an ADSR register to a SOUNDING note. The song's `$1F80` page is the neutral pair, so its real envelope arrives as
sequence commands, and on the slot-2 tracks the sustain-rate command lands 12 ticks AFTER the note-on -- the
Player stored it and waited for the next note-on. Fixed with a level/phase-preserving register write
(`Envelope::configure` + `updateRamp`, never `keyOn`) and pinned by `tests/adsr_sounding_note.cpp` (3 checks;
reverting the fix leaves the level at 32767 instead of 0). `ct_snes` 533/0. docs/94 section 6I. Delayed starts on
Boss Battle 1 / Bike Chase / Last Battle remain open: source ticks equal model ticks on both routes (the tempo at
operand 90 is 90.21 BPM through the CT law), so no conversion-level tick shift was found; the desync must be
named against a concrete reference before changing playback timing.

Delayed starts (2026-10-27): the reported Boss Battle 1 / Bike Chase / Last Battle delay was `$E8 OnetimeDuration`
ignored by the FF6/CT walks (it was honoured only for BSGAME). VGMTrans applies it for every V4 variant; the in-tree
oracle `scratch/ct/vgm2/Boss Battle 1.mid` puts the first notes at tick 2/2/96/96/2/98/2/2 while the old decode put
six tracks at 192 (190 ticks late vs the others = the desync). The decoder now applies it for every variant, so
Boss Battle 1's render is at full level from 0.0 s instead of 2.5 s; ct_snes 534/0 pins the oracle ticks. docs/94 6J.

Bend wrapping (2026-10-27, user: "the bends are kinda glitching out by pitch wrapping"): the driver-slide
annotation now refuses slides whose `ff6PitchTargetRoutine` origin/target is 0 (the routine's "past the word"),
which previously reached `snesDriverSlideSeries` as an impossible ratio and let the 14-bit wrap move the pitch to
an unrelated value; such slides fall back to the smooth additive 0xA4 model. ct_snes 535/0 pins that every
annotated Quiet Beach bend has a real origin/target. Frog's Theme's bends were measured as alternating -2/+2
semitones every 12 ticks and their targets are inside the register, so the exact wrapping gesture still needs the
song/gesture from the user.

Package (2026-10-27, after the Quiet Beach ADSR, E8 delayed-start and bend-wrap hardening commits):
`dist\8Cetra-0899eb6-win64.zip`, 41 files, sha256
`6167A85E988B509201E84F83A44922C7EB5FCB75433FF838031E5CDD6A7FD6B4`, built from a clean worktree at
`0899eb6` WITHOUT junctions (its CTSNES fixture and `scratch/ct/samples` audition BRR were COPIED in, per AGENTS
section 12), where `ct_snes` is **535 checks / 0 failures**. Promoted to `dist\8Cetra`; the promoted exe resolves
261/261 ui strings, opens ROM song 41 (`snes-song: 41 imported`), and its renders show Boss Battle 1 at full level
from 0.0 s (the E8 fix) and Quiet Beach with the shaped ADSR. Targeted ctest on the shared tree
(`ct_snes|adsr_sounding_note|sntp_iso|streamed_samples|snes_echo|snes_auto_bank`): 6/6 passed.

Final verification (2026-10-27, round 7): full `ctest --test-dir build-ui` is **187/188** on the shared tree. The
only red is `ninspc_decode_audit` ("Standard $00 is the End event", NinSnesProfile) -- N-SPC work from another
agent's in-flight changes, red before this round and outside the Chrono Trigger scope. A `playback_window` SEGFAULT
in one run was a flake: the test passes standalone (124 checks) and in the next full run. `rd_snes` failed after
the `$E8` change on an outdated pin that asserted FF6's `$E8` is a no-op; that pin now expects the override
(`820b779`, rd_snes 446 checks / 0 failures). The shipped `dist\8Cetra` binary remains the verified `0899eb6`
build: every later commit is tests, tools or comments (`8fed34f`, `820b779`), so the package's code is unchanged.
Still open from the user's newest feedback: the bend-wrap gesture (only `314 Last Battle` and `999 Voice of Lavos`
drive a target past the 14-bit register, and that target is the measured hardware value) -- needs the song/gesture.

Streamed noise (2026-10-27, user's ninth ask): FIXED and shipped. The reference join was streaming into DIR slot 4,
which Quiet Beach never selects (its played programs are 2, 0 and 7), so the substitution was inaudible; the CT
slot bank now also animates the resident SRCN-7 row that channel 6 ($DC 7 at tick 48) actually plays
(`651825d`, docs/94 6D4.7). Verified: streamed_samples 164/0 on the shared tree (the real Quiet Beach bank
carries the SRCN-7 animation; the real-song render changes in 182,805 of 264,600 samples with the stream on; the
two static renders remain byte-identical), ct_snes 535/0, and the PACKAGED exe's report names "the CT
streamed-noise instrument is SRCN 7 (the user's channel 6 / SC 07)" with 2 streamed-noise rows. Package built from
a clean worktree at `651825d` WITHOUT junctions (CTSNES and scratch/ct/samples copied in): `dist\8Cetra-651825d-win64.zip`,
41 files, sha256 `5D07F417008B09F116BE838D2741D15D443ED97730A10602C0E1C49EBD23517E`, promoted to `dist\8Cetra`; the
promoted exe's Quiet Beach render differs from the pre-fix build in 56.7% of samples (163,432 of 288,000). Open:
Quiet Beach pitch wrapping -- a 15 s render of the real song produced ZERO Player-level pitch wraps (the
`WrapSnes` path never crossed its modulus), so the remaining candidate is the song's own C8 sawtooth ramps
(+10 semitones in 3 ticks, -45 over 56 ticks), which still needs its hardware semantics settled.
**THE STREAMED NOISE WAS A TONE -- FIXED AND SHIPPED (2026-10-27, commit `f2290e2`, docs/94 6D4.8).** The user,
after 651825d reached the right row: *"the streaming noise sounds wrong, it sounds like a tone when it's not
supposed to be a tone."* Measured cause: the resident SFX row's own loop is 48 samples, so per-frame reference cuts
repeated at 44100/48 = 919 Hz; the shipped 651825d Quiet Beach render put **25.6% of its spectral energy within 2 Hz
of 807.8 Hz**. Fix: a streamed row whose loop cannot hold a frame is no longer animated -- the row becomes the
user's reference recording as ONE 44.1 kHz looping sample (1484 SPU-ADPCM blocks, 41,552 samples, 0.942222 s, the
PS1 export's own measured long loop), appended on a block boundary with the level fixed at the captured row's
13,402.6 RMS. Gated on the sequence selecting PROGRAM 7 (six CT fixtures do); the cartridge route applies the same
replacement inside its song section, so the cartridge/snapshot byte-identical-prefix parity still holds.
Verification: ct_snes 535/0; streamed_samples 207/0 (Quiet Beach SRCN 7 stored 44.1 kHz with the whole 23,744-byte
loop and NO animation; channel-6 solo spectral flatness 0.5502 against the reference's 0.2205; the 807.8 Hz share
0.2558 -> 0.0009; Lavos, which never selects program 7, keeps its captured row). Package built from a clean
detached worktree `C:\AI_Work\ctpkg_f2290e2` (no fixtures copied, no junctions) at `f2290e2`:
`dist\8Cetra-f2290e2-win64.zip`, 41 files, sha256
`4895DD1A82124CC93BADE17D9DC704887000FFED98F730A46F06E32B5CDDF098`, promoted to `dist\8Cetra`. The PACKAGED exe
was verified itself: its bank report contains "the streamed-noise row is the user's reference recording as ONE
looping sample: 1484 SPU-ADPCM block(s), 41552 sample(s) at 44.1 kHz (0.942222 s)", and its Quiet Beach render's
807.8 Hz share is **0.0009** against 0.2558 before the fix.

**STILL OPEN (user's parallel report): "even Frog's Theme is bending at the wrong pitches".** Measurements so far:
the ROM slide annotation's positions match the hardware S-DSP PITCH registers in 13/14 cases; per-track solo renders
put the fundamentals at equal temperament (track 0 -6 cents, track 7 -14 cents); track 1's alternating +/-2 semitone
`$C8` pair does play down then up as annotated (+2.2 semitones measured on the up-ramp). No defect has been
reproduced in that path yet, so this needs the user's concrete reference (which note/bar, and what the game does
instead) or a hardware-audio oracle Mesen does not currently expose.

