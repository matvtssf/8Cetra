# 188 — Playback's coupling to the PlayStation layer: the mechanisms, confirmed (2026-11-12)

**What this file is.** A confirmation of the mechanisms that, on 2026-11-12, made all playback go out through the
PlayStation layer, written for the session that reworked this. **That session took the lead on the
design.** This file does not propose a design, an interface, an order of work, or a target architecture; it
records what the code did on that date, where each assumption was encoded, and what then read it.

**Status of this record: it is a snapshot of the state BEFORE the rework, not the product's architecture.** The
rework landed (docs/189): playback relays a target-neutral plan through `play::Renderer` to the **selected
output driver's own engine**, and the PS1 SPU is one engine among several — the native one for the ff7/ff8/ff9
drivers, alongside the six S-DSP families, the NES 2A03 APU, the N64 RSP engine, the PS2 SPU2 engine, the
GameCube DSP engine (`play::GcDspRenderer`, docs/194) and the IT/NDS software mixer. Read every present tense
below as "as measured on 2026-11-12".

**The requirement as the user stated it** (2026-11-12):

> "everything outputting through a playstation layer is bad. because it should be using a central format and
> then relaying to the output drivers which are not all playstation, this causes multiple conversions which
> confuses things."

and, on what memory limits mean for software-based output drivers (the same day):

> "In the future, N64 and other software-based output drivers won't have memory limits (well, sorta.. I am
> assuming the memory limit will be the system hardware that's playing it back. Like N64 won't show an ARAM
> limit except for what's on the system output, or whatever the driver intentionally limits if it has one)"

Those two statements are the acceptance criteria. They are recorded here as given, not interpreted.

---

## 188.1 The mechanisms, as measured

### M1 — Sample storage is the PSX's

Every non-PSX source's samples are re-encoded to PlayStation ADPCM and uploaded into SPU ARAM before the
Player can sound them:

* N64 VADPCM → PSX ADPCM: `core/src/codec/n64/n64_bank.cpp` (the bank builder's transcode step;
  `--selftest-n64` reports it as "transcode: … source → PSX-ADPCM bytes; ARAM fits the ARAM window").
* The shared PSX transcode helpers under `core/src/codec/ps1/` and the SNES transplant
  `core/src/codec/snes/snes_sample_transplant.cpp`.
* The upload itself lives on the Player side (`core/src/play/player.cpp`, ARAM/transfer paths), so a session
  that plays an N64, SNES, NDS or IT song is holding that song's samples as PSX ADPCM in a 512 KiB SPU
  window. The import's diagnostics report the SOURCE bytes separately (e.g. "1622414 source bytes → 401696
  encoded bytes"), but the engine that sounds them is the PSX one.

### M2 — The mix is the PS1 SPU model

`Player` (`core/include/akseq/play/player.h`, `core/src/play/player.cpp`) allocates notes on the PS1's
24-voice pool with its own allocator and synthesises with the PS1 envelope/pitch/ADPCM laws. No source's own
voice pool is modelled at playback: the N64 engines' note pools (16 notes SM64 / 24 OoT+MM, docs/187 §187.3),
the S-DSP's 8 voices and Impulse Tracker's 64 software channels all become tracks on this one 24-voice model.
`--selftest-n64` and the PS2/NDS rounds all print the ARAM and voice budget of this model.

### M3 — Reverb is a per-source branch inside the Player, not an output stage

`PlayerOptions` (`core/include/akseq/play/player.h`) carries the architecture switches:

* `useSpu2Reverb` — the PS2's two reverb cores (`chip/spu2_reverb.h`);
* `useN64Reverb`, `n64ReverbSystem`, `n64ReverbPreset` — the N64 AL aux-bus simulation
  (`core/include/akseq/play/n64_reverb.h`, `core/src/play/n64_reverb.cpp`);
* the S-DSP echo travels in the document instead (`Sequence::snesEcho`, `SnesEchoState`), and the PS1 SPU
  reverb (`core/include/akseq/chip/psx_reverb.h`) is the default.

`core/src/play/player.cpp` dispatches the wet-send bus between these (~L4632 `useSpu2Reverb_` branch, ~L4664
`n64Reverb_ != nullptr` branch, ~L4727 SPU2/else; the PS1 unit is the base). The branch is chosen by which
SOURCE is playing (via the load path in `ui/playback.cpp`), not by the selected output driver. The units
themselves are standalone DSP modules: `play::N64Reverb` already exposes `configure(...)` and
`process(send, mix, ...)`.

### M4 — One budget field is both the source's capacity and the playback unit's limit

`core/include/akseq/config/driver.h`, `MusicSystemDriver::budget` (`BudgetSpec`/whatever the current struct
is named: `{channels, aramBytes, maxTracks}`), is read as BOTH:

* the SOURCE driver's own figures (e.g. the NDS rows' 16 fixed channels), and
* the PLAYBACK unit's figures for non-PSX sources, for which the registry deliberately stores the PlayStation
  numbers. The header says so literally at ~L159 ("budget carries the PSX figures (the NDS rows'
  precedent)"), ~L720 ("so the budget carries the PSX playback figures — the NDS rows' precedent") and ~L815
  (Impulse Tracker). The N64 row is `{"n64", …, {16, 512u * 1024u, 16}, …}`.

Consequences read directly off that field:

* `ui/shell.cpp` `MainWindow::aramFigures()` (~L29382) takes the limit from the running driver and returns
  `outputDriverId`/chip label with the numbers;
* `ui/song_panel.*` (`SongFacts::aram*`, `channelsBudget`, `maxTracks`) prints them: the N64 session's card
  reads **"N64 SAMPLE MEMORY (ARAM)"**, owner "NINTENDO 64 (AUDIOSEQ)", `402 KiB / 512 KiB` — the 512 KiB is
  the PSX SPU window. This is the memory-limit conflation the user's second quote above names.
* `ui/song_list_dialog.cpp` (Tracks / "N of N" tiles) and `driver_structure`/`midi_import` layout checks read
  the same `budget` for their ceilings;
* the transport's channel budget (`runningDriver().budget.channels`) and `SongFacts::channelsBudget` feed the
  polyphony rows.

### M5 — The playback entry point is PSX-shaped, and per-architecture

`ui/playback.cpp` `loadPlaybackSequence(...)`/`PlaybackSession` builds ONE `PlayerOptions` per session, into
which the source-specific knobs are written: `n64ReverbSystem`, `n64ReverbPreset`, `reverbWetPercent`, the
bank/image pointers, ARAM expectations. There is no output-driver abstraction between the canonical model and
the Player: the load path decides which PSX-model playback variant to construct (`useSpu2Reverb` etc.), and
`Player` is the only renderer.

### M6 — Contrast: the EXPORT side is already output-driver-selected

For context only, because it is the asymmetry that makes the playback coupling visible: export chooses a
writer from the output driver (`OutputForm::SpcSnapshot` for the SNES writers vs the PSX/NDS/N64 sequence
writers; `core/src/codec/*/*_write.cpp`, registry rows' writer registration). Playback has no equivalent
choice point.

## 188.2 Each coupling point, and what it asserts today

| # | symbol(s) | what it asserts today | read by |
|---|---|---|---|
| M1 | `n64_bank.cpp` transcode, `ps1_sample_transcode.cpp`, `snes_sample_transplant.cpp`, Player ARAM upload | source samples are represented as PSX ADPCM in a 512 KiB PSX window | import diagnostics (source bytes), `aramFigures()` |
| M2 | `Player` voices/allocator (`player.h`, `player.cpp`) | playback = PS1 24-voice model for every source | VU strip, `--selftest-*` lines, docs/181 voice length |
| M3 | `PlayerOptions::useSpu2Reverb` / `useN64Reverb` / `n64ReverbSystem` / `n64ReverbPreset`; wet-send dispatch in `player.cpp`; `Sequence::snesEcho` | the reverb/echo unit follows the SOURCE, chosen in the load path; units are mutually exclusive | Song Info DSP Reverb card (`facts_.n64Reverb*`, `facts_.snesEcho`), `effectCardReport()` |
| M4 | `MusicSystemDriver::budget`; `aramFigures()`; `SongFacts::aram*/channelsBudget/maxTracks` | one field is both source capacity and playback limit; non-PSX rows store PSX figures | Song Info ARAM card/title, tracks/polyphony rows, song list tiles, structure & MIDI-layout checks |
| M5 | `ui/playback.cpp` load paths; one `Player` per session | no output-driver selection exists between canonical model and renderer | every playback surface |

**The memory-limit point specifically (user's second quote).** The registry row for the N64 output driver
carries `{16, 512u * 1024u, 16}` because playback is a PSX 512 KiB window today. Under the user's stated
future semantics, a software-based output driver has no such fixed ceiling: the limit is the hardware of the
system actually playing the song back, or a limit the driver itself intentionally declares. The Song Info
"N64 SAMPLE MEMORY (ARAM)" card, the `aramBytes` field's PSX values, and `aramFigures()`'s choice of owner
are the places this is currently encoded.

## 188.3 What currently depends on these assertions

Measured consumers, listed so the lead session knows what a change reaches. These are current-behaviour tests
and UI surfaces; how they are updated or replaced is that session's decision, not something this note
prescribes.

* Tests/checks: `tests/n64_playback.cpp` (N64 render through the PSX Player), `tests/n64_sfx.cpp` and the
  `--selftest-n64` voice-length line (docs/181), the reverb/channel `--selftest-n64` lines (docs/187),
  `gate_song_info` (N64 badge and chip/budget laws), `driver_registry` (registry rows, incl. the new
  `driverChannelsAreSoftware`/`driverHardwareOutputChannels` helpers), `gate_*` ARAM/UI readbacks.
* Docs that assert the current mechanism: docs/87 §3 (chip label with the ARAM budget), docs/121 (NDS rows'
  "budget carries the PSX playback figures" precedent), docs/165/166 (N64 engines), docs/167 (N64 import and
  the `Player` note), docs/171 §171.3 (N64 reverb on the Player's wet-send bus), docs/181 (voice length),
  docs/185 (driver kit registry facts), docs/186 (USF identity), docs/187 (reverb data, software-channel
  wording, virtual-channel facts).
* UI surfaces: Song Info ARAM card + Tracks/Polyphony rows + DSP Reverb card; Song List details tiles; the
  transport VU strip and its 16/24-cell modes; `--report`/`--selftest-ui` readbacks.

## 188.4 What in this file is verified, and what is not

* Verified by direct reading/inspection during the 2026-11-12 N64 round: the N64 row's literal budget values;
  the header comments quoted above; `aramFigures()` and `SongFacts` as the ARAM card's source; the N64 reverb
  preset catalogue and its use by the Player; the wet-send dispatch branch points in `player.cpp`; the
  `--selftest-n64` readbacks; the Song Info "N64 SAMPLE MEMORY (ARAM)" rendering (screenshot).
* NOT traced line by line for this note: every call site of the PSX transcode helpers, the exact set of ARAM
  upload paths, and any playback code that assumes SPU voice numbering outside `player.cpp`. A symbol-level
  grep for the PS1 unit (`psx_reverb.h`, SPU voice tables, `aram` upload) is the next step for whoever owns
  the change.
* Line numbers above will drift; the symbol names are the stable part.
