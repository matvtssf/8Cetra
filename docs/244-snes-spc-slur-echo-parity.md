# 244 — FF6 SPC slurs and SNES echo, and the singular-vs-ROM/ISO parity audit

**Date:** 2026-12-19
**Status:** fixed and gated; commits `4f8bc01a` (engine/slur/echo), `88f0c0d2` (slur envelope-stage
preservation), `e549e4a6` (safe stale-material clearing on open).

The user's report: *"There's a bug with FF6's SPCs where the slurs and snes echoes aren't playing,
but they do when played from the rom. Please fix, and investigate all other singular formats and
ensure they match their rom/iso scanning versions."*

## 1. Root cause: the SPC route was on a different playback engine than the ROM route

A `.spc` carries the captured ARAM (the sample directory and payloads) and the 128 S-DSP registers.
`MainWindow::openSpcBytes` captures that material with `Playback::setSdspMaterial`, so the session
declares the S-DSP target and `Playback::buildSdspEngine` really builds the **native `SdspEngine`**.

The FF4, FF6 and CT **ROM** routes do not go through `openSpcBytes`; they decode the cartridge and
call `playback_.load` without any S-DSP material, so they fall back to the **Player** (the PS1 SPU
model). That Player has always honoured two things the native engine could not see:

1. **Slurs.** The FF6/CT converter emits `0xCC/0xCD` spans from `$E4/$E5`; `akao_projection` sets
   `HubNote::slurred` on every note of a span, and the Player retunes the sounding voice instead of
   re-attacking it (`player.cpp` `cue.slur`, one note-off retargeted to the span's end).
   `scheduleFromHub` never copied `HubNote::slurred` to `ScheduleNote`, and `SdspEngine::startNote`
   always built a new voice. Every FF6/CT `.spc` therefore re-attacked every slurred note.
2. **Echo routing and volume.** `akao_projection` projects the song's `$D4 EchoOn` / `$D5 EchoOff`
   into the per-track `HubLevelParam::ReverbSend` lane (the FF7 model's `0xC2/0xC3`), and
   `0xEA ReverbDepth` (`$F2 EchoVolume`) into the same lane's level. The native engine ignored the
   lane for its S-DSP echo and routed only by the snapshot's **captured EON register** (`$4D`).
   That register is a point-in-time snapshot: 21 of the 80 FF6 `.spc` fixtures carry EON `$00`, and
   Awakening carries `$BD` while its track 1 switches echo on at tick 1512 and off at 3072 via
   `$D4/$D5`. Those routes stayed dry (or lost the later section) in the engine while the Player
   followed the song's own cues. The engine also never applied `$F2 EchoVolume` changes to EVOL.

This is why a song from the ROM sounded slurred and echoed, and the same song from its `.spc` did not:
not a decode difference (the snapshot and ROM models agree note-for-note — `ff6_spc_export` pins
998 events with zero differences), but a **hub → plan → engine** gap on the route that has the
S-DSP material.

## 2. The fix

### 2.1 Slurs on the plan and in SdspEngine

* `ScheduleNote::slurred` now carries `HubNote::slurred` (`hub_schedule.h/.cpp`).
* `SdspEngine::startNote` calls `slurRetune` for a slurred note:
  * it finds the track's sounding voice, or one whose key-off landed on **this frame** (the ordinary
    back-to-back slur: previous note's end equals the new note's start); the key-off is cancelled,
    its pre-release envelope/loop state is restored, and the voice keeps its position and envelope;
  * the pitch is recomputed with the same `applyNotePitchToVoice` formula as a normal attack
    (source rate, key ratio, row tuning, S-DSP 14-bit clamp / Capcom deferral);
  * the voice's `noteId` becomes the new note's, so the new note's own note-off ends it; the LFO
    phase is restarted at the slurred note (the Player's `noteOnSeconds` law);
  * the first note after `SlurOn` (no sounding voice), and a slurred note after the previous note
    had already ended (the Player's `prevNoteEnd >= tick` law), still attack normally.
* `SdspEngineStatus::notesStarted` is NOT incremented by a retune: a slur is one voice, not a new note.

### 2.2 Dynamic echo routing and EVOL

* `SdspEngine` keeps a 64-track `trackEchoSend` / `trackEchoLane` state. At configure:
  * a track with any `ReverbSend` control point is **lane-driven**; its EON bit starts from the
    captured routing mask and is updated by each lane point (`value > 0` = send on, `0` = off);
  * a track with no `ReverbSend` lane keeps the captured `routingMask` bit (old behaviour for
    factories/ROM conversions without the explicit commands).
  The renderer's echo send test now consults this state instead of the frozen mask.
* `HubEchoState::volumePoints` (new, optional in HUB0 JSON, written only when non-empty) carries the
  song's `$F2 EchoVolume` / `0xEA ReverbDepth` automation: `akao_projection` records
  `{event.tick, depth/10240}` for every two-byte `0xEA` on a SNES profile. `scheduleFromHub` copies
  it; `SdspEngine` sorts the points into frames and applies each with
  `chip::SnesEcho::setVolumeFromDepth` (the same inverse the Player uses).
* Awakening's projected echo is the snapshot's exact DSP state (EDL 5, EFB 70, VOL 25/127,
  EON `BD`, FIR `{7F,0…}`) plus its three volume points (tick 0 ×2, tick 1512).

### 2.3 Stale S-DSP material across opens

`Playback` keeps the captured snapshot material across reloads of the *same* song (edits re-use it),
but no non-snapshot open route ever cleared it. Opening an FF4/FF6/CT ROM (or a PSF/IT/N64/ISO file)
after an `.spc` could therefore leave the previous song's ARAM/DSP installed. Every non-snapshot
open entry now calls `playback_.clearSdspMaterialForOpen()` (PSF `openSong`, NES, ISO, IT, N64/GC
imported loads, new song, MIDI adoption, project load without a snapshot, and `openSnesSongImpl`
before the FF4/FF6/CT ROM branches). That new method clears only the stored ARAM/DIR/DSP buffers: the
outgoing native engine may still be rendering on the audio thread while the UI starts the next open,
so it must not be reset there; `Playback::load` joins the device and destroys it safely. The older
`clearSdspMaterial()` (tears the engine down) stays for the conversion paths that used it.
`openSpcBytes` clears and then installs THIS snapshot's material; project loads with a snapshot
install it as before. This also protects the later output-driver change path.

## 3. Verification

All builds are `build-ui`, tests are the rebuilt `build-ui/tests/*.exe` (no ctest full-suite run in
this round; the affected gates were run individually).

| Gate | Result |
|---|---|
| `tests/sdsp_slur_echo.cpp` (new) | **33 checks, 0 failures**: schedule carries slur; slurred pair = 1 attack, +7 semitones (224.4 Hz → 332.9 Hz, ratio 1.484), non-slurred counterexample = 2 attacks, first-note and after-gap slur still attack; synthetic ReverbSend lane turns echo on with captured EON=0 while static mask stays dry; volume point raises EVOL; Awakening snapshot echo state equals DSP registers, track 1 lane off/on/off at 0/1512/3072, 41 slurs reach the plan, 32 s engine wet energy lane 43560.6 vs static-EON-only 42875.3 |
| `hub_planner`, `hub_schema`, `hub_export`, `session_build`, `snes_projection` | 256 / 42 / 253 / 15 / 26 checks, 0 failures (the optional hub echo volume field round-trips) |
| `ff6_slur_windows`, `ff6_spc_export`, `ct_snes`, `ff4_snapshot_bank`, `rd_snes` | PASS / 139 / 651 / 200 / 451 checks, 0 failures |
| `ff7_iso`, `psf2_container`, `psf_2sf`, `nds_import`, `sntp_import` | 157 / pass / 50 / 163 / 2742 checks, 0 failures |

The new test fails on the pre-fix tree by construction: `ScheduleNote::slurred` did not exist, and
even with the field the old engine starts 2 notes on the synthetic slur pair (the check asserts 1)
and its static EON=0 render has 0.0 wet energy (the lane check asserts > 0).

## 4. Singular-format parity audit (the other formats)

Every supported lone-file format was traced through the shell and measured where a ROM/ISO twin
exists. **The only engine divergence found was the S-DSP one above** (FF4/FF6/CT `.spc` vs ROM);
the others share both the decode and the playback path.

| Lone format | ROM/ISO counterpart | Result |
|---|---|---|
| `.spc` FF4 | FF4 ROM (`openSnesSongImpl` generic branch) | decode parity covered by `ff4_spc_import`/`ff4_snapshot_bank`; engine now honours dynamic echo routing for both (FF4 has no slur command) |
| `.spc` FF5, MMX1/2, SD2, SD3, SMRPG, Lufia 1/2, N-SPC, SMAS | same ROM's synthesised snapshot | ROM already routes through `openSpcBytes` (`build…SpcFromRom`) → same native engine and same material; no divergence to fix |
| `.spc` FF6 / CT / RD | FF6/CT ROM, RD ROM | FF6/CT ROM use Player; RD ROM synthesises a snapshot and uses the native engine. Slur + echo lane fixes close the engine gap; `ff6_slur_windows` (ROM model) unchanged, `rd_snes` 451 checks |
| `.spc` one file, other games | (none) | route is the only path; no counterpart |
| `.psf` / `.minipsf` (with or without a `.psflib`) | PS1 disc ISO (`--iso`) | FF7 disc decode parity is pinned by `ff7_iso` (same 0x1e0000 image, same model, 157 checks); TOSE SNTp disc **PSX rows are deliberately staged back through `openSong`**, so they take the ordinary PSF path and cannot differ; FF8/FF9/other PS1 families have no ISO scanner. Both routes use the Player (PS1 SPU) — no native material. |
| `.miniusf` / `.usf` | N64 ROM `.z64/.n64/.v64` | both go through `loadN64SetFromPath` → `openN64Song` → `loadN64ImportedSong`; measured live: Zelda 64 `01 Title Theme.miniusf` and OoT (Rev A) ROM hub exports are **deep-equal excluding provenance** (16 tracks, 221 notes, 7 samples/instruments, same tempo map, same loop/lanes) |
| `.mini2sf` / `.2sf` | NDS cartridge (not supported) | no ROM scan route in the app; the PSF2/PSF1 flatten + `importNds` is the one path (`nds_import` 163 checks, `psf_2sf` 50) |
| `.it` | (none) | standalone module; no ROM counterpart; its own SoftwareMixer target |
| `.bms` / `.gcset` | GameCube disc/image | `openGcBmsFile` calls `openGcSource` on the same extracted tree the disc route uses; song loads converge on `loadGcImportedSong` (which now clears stale S-DSP material first) |
| `.nes` | (is itself a cartridge, not a scan of another format) | no lone-vs-scan pair |

The audit is recorded here rather than as separate code changes because no other route diverged.

## 5. Files touched

* `core/include/akseq/play/hub_schedule.h` — `ScheduleNote::slurred`.
* `core/include/akseq/play/sdsp_engine.h` / `core/src/play/sdsp_engine.cpp` — slur retune, echo
  routing state, echo-volume lane, release-frame snapshot fields.
* `core/include/akseq/hub/hub_score.h`, `core/src/hub/hub_score.cpp`,
  `core/src/hub/akao_projection.cpp` — `HubEchoVolumePoint` / `HubEchoState::volumePoints` and
  projection from `0xEA` (optional HUB0 JSON member `volume_points`).
* `core/src/play/hub_schedule.cpp` — copy the slur flag.
* `tests/sdsp_slur_echo.cpp`, `tests/CMakeLists.txt` — new gate.
* `ui/shell.cpp` — clear stale S-DSP material on non-snapshot opens / the FF4/FF6/CT ROM path.

## 6. Remaining honest notes

* FF6 **ROM** still fills its echo state from the documented corpus defaults for EFB (0x64) and FIR
  (identity) because it has no registers and FF6 has no generated per-song echo table (CT does,
  `ct_rom_echo_generated.h`). The `.spc` route uses the snapshot's exact EFB 70 / FIR. Both now sound
  echo with the same per-track routing and EVOL automation; the snapshot is the more exact of the two.
* The `.spc` slot bank has only the samples that snapshot loaded while the ROM route carries the
  full 73-row library — that difference is the documented design of a lone-file import (docs/108),
  not a bug; the program→slot mapping and tuning are the same.
* Dynamic EVOL was verified synthetically (volume point raises the engine's EVOL) and the snapshot's
  point list equals `$F2` depth/10240; no end-to-end audio correlation against spcplay was measured
  in this round.
