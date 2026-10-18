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

## Verification bar

AGENTS.md §7 is the contract: zero warnings in `ui/`, every ctest listed by `ctest -N` green (every `gate_`
green), every `--selftest-*` exits 0, `--ui-strings` resolves in `en` and `ja`, one build tree, no stray
processes. A skipped gate is not a passing gate.
