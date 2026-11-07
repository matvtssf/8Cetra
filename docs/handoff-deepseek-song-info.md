# Handoff — Song Info follows the output driver: the SEQUENCE side (for the next agent)

Written 2026-11-07 by the GLM Song Info round. **Read this with `git show cece1d6`** — that commit
already landed and pushed the UI/display half of the user's report ("I imported an SMRPG song and
converted it to FF7's driver, but Song Info still says Suzuki spc700, and the DSP Reverb section still
shows echo info instead of the FF7 AKAO reverb templates").

## What is already done (do not redo, do not re-key onto source facts)

- `ui/song_panel.cpp` refresh(): the Driver Architecture row, AKAO version and chip badges now follow
  `currentDriverId` (the driver in force), and the chip/arch branch uses `driverChipLabel()` instead of
  an ff4/ff5/ff6 id list. **The pane's law is now: architecture/ram/effect vocabulary all describe the
  OUTPUT driver.** Keep that law through your architecture change.
- `setEffectName` re-derives the reverb card (before, a driver change re-titled the card but kept the
  previous family's body — echo rows under a "DSP REVERB" title).
- `ui/shell.cpp` `onReverbPresetChange`: the reverb-hardware gate and the ReverbDialog's driver id follow
  `currentDriverId_`. The FF4 derivation note stays SOURCE-keyed on purpose.
- `setOutputDriverForCheck` plugin branch refreshes the pane; new seam `MainWindow::songInfoForCheck()`.
- New gate `tests/gate_song_info` ([A] fixture-free FF7→FF4, [B] SMRPG→FF7, SKIP without SMRPGSNES/).
  Verified headless: PASS 16 checks. Full ctest + package_dist NOT run (a running akseq-qt.exe held the
  link); the zero-warning bar was met for the touched files.

## What is left for the conversion round (your side)

The reverb card reads `seq_.reverbType` / `seq_.snesEcho` from the loaded model. For a converted session
the model is still the SOURCE's, so an SMRPG song under FF7 shows "None (Bypassed)" — which is TRUTHFUL
today, because the Player takes the preset from `sequence.reverbType` only (player.cpp ~584, no
derivation at playback). When your round converts an imported sequence to the output driver's internal
format ("follows the output driver's capabilities"), convert the reverb state too:

- SNES/S-DSP source → PS1 target: derive `reverbType` with the existing `chip::psxReverbFromEchoDelay`
  law (the rule commit 297f5c5 put in the export path; Hall default). Registers with no PSX equivalent
  (EFB, FIR) are constants-false conversions — see `PsxReverbChoice`.
- PS1 source → SNES target: `core/include/akseq/codec/snes/reverb_to_echo.h` already owns the inverse.
- Depth: the 0xEA depth is `kPsxReverbDepthFullWet` for full wet.

When the model carries the converted state, the Song Info card follows automatically — no further ui/
work is expected or wanted.

## Coordination facts

- `AGENT_CHECKIN.md` had one active row while this landed: glm/suzuki-round2
  (`core/src/codec/snes/suzuki_spc.cpp`, `suzuki_to_akao.cpp`, `tests/suzuki_*`, scratch, dist
  repackage). That round's work was NOT committed by this one; if you are the last agent out, commit it
  per AGENTS.md §11h, explicit paths only.
- A user `akseq-qt.exe` (build-ui) was running while this was built — do not kill it; packaging must
  retry, not work around, the held link.
