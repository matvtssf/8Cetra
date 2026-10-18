# STATE — where 8Cetra is right now

**This file is the one-page current state.** Long-form history lives in `docs/` and `docs/archive/`; audit
findings and their commits live in `docs/audits/07-fix-status.md`. If a document disagrees with this file about
what is current, this file wins; if it disagrees about a measurement, the measurement's own document wins.

Snapshot: 2026-10-17, after the audit-fix programme (see `docs/audits/00-*.md` … `07-fix-status.md`).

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

`docs/audits/07-fix-status.md` is authoritative for counts and commit hashes. As of the snapshot:

- Core findings: **all closed** (CORE-01…20; CORE-11's generated table now lives behind one data `.cpp`).
- UI: every finding closed except the off-thread half of **UI-04** (the key-off render no longer holds the
  audio mutex; it still runs on the GUI thread).
- Tests/tools/build: the verification-honesty findings, packaging order, Qt-kit guard and repo hazards are
  closed; the remaining items are LOW/hygiene or deletion-only.
- Cleanup executed: ~5.6 GB reclaimed (dist rotation to newest, stale build trees, root `.obj`, quarantined
  root audio, archived docs). `scratch/` is retained because its large traces are cited evidence.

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

## Verification bar

AGENTS.md §7 is the contract: zero warnings in `ui/`, every ctest listed by `ctest -N` green (every `gate_`
green), every `--selftest-*` exits 0, `--ui-strings` resolves in `en` and `ja`, one build tree, no stray
processes. A skipped gate is not a passing gate.
