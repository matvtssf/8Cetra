# 188 — Handoff: moving playback off the PlayStation layer to a central format (2026-11-12)

**Written by the N64 round (`n64-reverb-channels`, commit `75205272`) for the session that is reworking
playback away from the PSX/SPU hub.** The user's words, 2026-11-12:

> "I have another chat session where it's going to be working to change that to a central driver, technically
> everything outputting through a playstation layer is bad. because it should be using a central format and then
> relaying to the output drivers which are not all playstation, this causes multiple conversions which confuses
> things."

This file is a starting map, not a specification. It records **where the PlayStation coupling lives today**,
**which behaviour and tests currently depend on it**, and **which facts from recent rounds must survive the
refactor**. Read `docs/STATE.md`, `docs/11-open-work.md` and `docs/README.md` as usual first; this is the one
thing those files do not yet say in one place.

---

## 188.1 What is already central, and what is not

**Already central: the AUTHORING model.** Every source imports into the canonical AKAO event model
(`akseq::codec::akao::Sequence`: tracks/events, 0xA1/0xA3/0xAA/0xC2/0xEA/… opcodes), and the writers export
from that model. That part is not the problem.

**Not central: PLAYBACK.** The Player is still a PlayStation SPU model underneath, and every non-PSX source is
transcoded into it:

* samples are re-encoded to PSX ADPCM and uploaded into SPU ARAM, for N64, SNES, NDS and Impulse Tracker
  sources alike (`ui/playback.cpp` load paths; `core/src/codec/n64/n64_bank.cpp`'s VADPCM→PSX-ADPCM
  transcode; `core/src/codec/ps1/` transcode helpers);
* the mix is the PS1's 24-voice allocator, whatever the source's own voice pool is (the N64's 16/24-note
  pools, the S-DSP's 8 voices, IT's software mixer);
* reverb is a hardcoded per-architecture branch inside the Player: PS1 SPU reverb by default, SPU2 for
  `useSpu2Reverb`, the S-DSP echo for SNES documents, and — as of 2026-11-10/12 — a cleanroom N64 AL aux
  bus (`useN64Reverb`). They are alternatives, not an output stage that any driver can own.

**The visible symptom the user has already seen:** the Song Info card for an N64 session says
**"N64 SAMPLE MEMORY (ARAM)"** and shows `402 KiB / 512 KiB` — the 512 KiB is the **PlayStation's SPU RAM
budget**, labelled as the Nintendo 64's. The number is honest for what playback does, and dishonest for the
machine it names. That card is the coupling made visible, and it should become the first thing the refactor
answers: *whose number is this?*

## 188.2 The seams (symbols, not line numbers — lines drift)

| seam | where | what it does today |
|---|---|---|
| Playback entry | `ui/playback.cpp` `loadPlaybackSequence(...)` / `PlaybackSession`; `PlayerOptions` in `core/include/akseq/play/player.h` | one `PlayerOptions` carries the source-specific playback knobs next to the generic ones |
| Per-architecture reverb | `PlayerOptions::useSpu2Reverb`, `useN64Reverb`, `n64ReverbSystem`, `n64ReverbPreset`, `reverbWetPercent`; `core/src/play/player.cpp` wet-send dispatch (~L4632-4760: `n64Reverb_`, SPU2, S-DSP, PS1 `reverb_`) | the Player branches on WHICH UNIT to run; the unit is not an output-driver property |
| N64 reverb simulation | `core/include/akseq/play/n64_reverb.h`, `core/src/play/n64_reverb.cpp`; presets from SM64 `gAudioSessionPresets` / Zelda64 `sReverbSettings` | already a standalone DSP module — it only needs the Player to stop owning it and an output stage to accept it |
| SPU2 reverb / S-DSP echo | `core/include/akseq/chip/spu2_reverb.h`, `Sequence::snesEcho` (`SnesEchoState`) | same shape: a unit that could be selected by the output driver rather than by a Player flag |
| Voice/sample budgets | `core/include/akseq/config/driver.h` `MusicSystemDriver::budget` (`channels`, `aramBytes`, `maxTracks`); comments at ~L159, ~720, ~815 say "the budget carries the PSX playback figures — the NDS rows' precedent" | ONE budget field serves both the SOURCE's own limits and the PLAYBACK unit's limits; non-PSX rows therefore report PSX playback numbers |
| Songs/ARAM card numbers | `ui/shell.cpp` `MainWindow::aramFigures()` (~L29382) and its consumers in `song_panel` (`SongFacts::aram*`, `maxTracks`, `channelsBudget`) | the pane's "N64 sample memory" is the PSX playback budget |
| Source/playback split already named | `core/include/akseq/config/driver.h` `driverChannelsAreSoftware` / `driverHardwareOutputChannels` (added 2026-11-12) | the one place that already distinguishes "software channels over 2 output channels" from "hardware voices" — the refactor should generalise this rather than re-derive it |
| Writers are separate | `core/src/codec/*/*_write.cpp`, `OutputForm::SpcSnapshot` vs PSX/NDS/**N64** writers | export already picks a writer by output driver; playback should gain the same per-driver choice |

**Do not assume the answer is "remove the PSX model".** PSX sources are *supposed* to play on an SPU model.
The problem is that the SPU model is the ONLY renderer, so the N64/S-DSP/IT sources are converted into it.
The likely shape: canonical model → **per-output-driver renderer** (PSX SPU, S-DSP, N64 RSP audio engine, IT
software mixer, …) → 2-channel out, with each renderer owning its own voice pool, sample format and reverb
stage. The N64 reverb module and the S-DSP echo are the first two that could be lifted into that stage.

## 188.3 What must not regress (each has tests/docs pinning it)

1. **N64 voice-length fix** (user report 2026-11-12): a font SFX's gate is the sample length at its key-39
   PLAYBACK rate (`core/src/codec/n64/n64_sfx.cpp`, `n64_import.cpp` `fillBakeSampleSeconds`); pinned by
   `tests/n64_sfx.cpp` (OoT `FONT_SFX_1_023` = 529 ticks, falsifier 211) and the `--selftest-n64` line
   `OoT voice length: … [PASS]`. Full story: docs/181.
2. **N64 reverb data in Song Info** (this round): the pane reads the engine tables through
   `play::n64ReverbPreset(...)`, names the preset the Player actually runs, and shows the stream's own sends.
   The `--selftest-n64` checks read the RENDERED labels (`OoT reverb: … [PASS]`, `OoT channels: … [PASS]`).
   A per-driver renderer must keep a way for the pane to name the running reverb unit and its real numbers.
   Details: docs/187 §187.1-§187.2.
3. **N64/IT "software channels" wording**: modal note "16 software channels over 2 hardware output channels;
   N64 MML (AUDIOSEQ)" and the Song Info words `Software channels allocated` / `Software Polyphony`. The
   source's virtual-channel facts (16 ch × 4 layers = 64 lanes/player; note pools 16 SM64 / 24 OoT+MM;
   3/4/5 players) are in docs/187 §187.3 — do not collapse them into the Playback unit's figures.
4. **USF picked-file identity** (`resolveSongSelection`, sequence 60 for Kokiri; 109-row folder) — docs/186.
   Not playback, but it shares `ui/playback.cpp`/`ui/shell.cpp`; do not sweep it up.
5. **Song Info chip/budget laws**: `gate_song_info` pins that an N64 target badges N64 hardware (not PS1) and
   that `driverChipLabel` matches the budget owner (docs/87 §3). A central format must keep "whose limit is
   this" answerable; changing `budget` semantics will need that gate updated deliberately, not deleted.

## 188.4 House rules that apply to this refactor (from AGENTS.md)

* One shared checkout: read `AGENT_CHECKIN.md` first, add ONE row before writing (scope = the files you will
  touch), delete it when done. Package/test/build are shared too.
* Commit and push every verified increment; never `git add -A`; never sweep another session's dirty files.
* Verify on the binary the user runs: `dist\8Cetra\8Cetra.exe` (repackage with
  `tools/package_dist.ps1 -BuildDir build-ui`), not just `build-ui\ui\akseq-qt.exe`.
* The N64 round just touched `ui/shell.cpp`, `ui/song_panel.*`, `ui/song_list_dialog.cpp`,
  `core/include/akseq/config/driver.h`, `locales/{en,ja}.txt`, `tests/driver_registry.cpp` — expect those
  files to change under you; rebase rather than revert.
* The user's standing architecture point (2026-11-12) is the acceptance test: *one central format, then
  relay to the output driver; no conversion chain that makes two machines' figures describe one pane.*
* If a decision is genuinely the user's (e.g. whether PSX sources keep an SPU-only renderer, or which
  renderer the N64 source maps to by default), ask with the measured trade-off, not with a survey.

## 188.5 Suggested first measurements

1. Draw the current path for one non-PSX source end to end: N64 import → bank transcode → `PlayerOptions` →
   Player voices → ARAM. Count the conversions and name each one (this is the "multiple conversions that
   confuse things" the user is pointing at).
2. List every reader of `MusicSystemDriver::budget` and every UI surface that prints it
   (`song_list_dialog`, `song_panel`, `driver_structure`, `midi_import` layout, ARAM card, VU strip). That is
   the blast radius of splitting source-capacity from playback-capacity.
3. Decide whether the reverb/echo units become an `OutputStage` interface (`process(send, mix)` is already the
   shape of `play::N64Reverb`) and whether `PlayerOptions` shrinks to the generic knobs only.
4. Only then start moving code; keep the N64/S-DSP tests green at every step.
