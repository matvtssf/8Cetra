# FF5 diagnostics — the instruments the FF5 driver work is measured with

These are **not built by CMake**. Each is run by hand, and every number in `docs/57` and in the FF5 sections
of `docs/44` came from one of them. They live here rather than in `scratch/` (which is gitignored) so the
next round can re-run a measurement instead of re-deriving it.

Two oracles are involved and they answer different questions:

| oracle | what it is | what it can answer |
|---|---|---|
| the cartridge | a headless Mesen 2 fork with an MCP socket, launched by `tools/mesen_launch.ps1` | what the S-DSP registers actually did — pitch, KON/KOFF, envelope — i.e. what the music IS |
| `akseq-mcp` | this application's own in-process MCP server (docs/47) | what the SEQUENCER did — the decoded sequence, live per-track state, the cue log, the modulation trajectory |

Neither can stand in for the other: the cartridge cannot say what our sequence contains, and our sequence
cannot say what the hardware played. Most defects in this area are found by putting the two side by side.

---

## Building the C++ probes

After `. tools\devshell.ps1`, from the repository root:

```
cl /nologo /std:c++20 /EHsc /MD /O2 /I core\include tools\ff5\diagnostics\ff5_dump.cpp ^
   /Fe:tools\ff5\diagnostics\ff5_dump.exe /link build-ui\core\akseq_core.lib ^
   build-ui\_deps\zlib-build\zlibstatic.lib build-ui\core\src\chip\akseq_chip.lib
```

The same command builds `ff5_lfo_census.cpp` and `ff5_tuning_dump.cpp`.

| probe | what it measures |
|---|---|
| `ff5_dump <census\|src\|ff7\|around> <songIndex> [track] [tick]` | one song, event by event: the FF5 source stream (commands, notes, `$D6` operands) and the converted FF7 stream, or a per-opcode census of both |
| `ff5_lfo_census` | every `$D7`/`$D9`/`$DB` operand over all 67 snapshots — this is where "FF5's depth is 195 in 97 of 134 events" comes from |
| `ff5_tuning_dump [songIndex]` | the `$1A00` tuning word per program and the FF5 bank's own `unityKey`/`fineTuneCents` per articulation, next to the pitch each implies |

## The Python probes

They need `build-ui\ui\akseq-qt.exe` to exist (the Qt runtime is deployed beside it by the build, so no
`PATH` setup is required) and, for the cartridge one, a Mesen instance launched first:

```
pwsh -File tools\mesen_launch.ps1 -Rom "FF5SNES\107 The Battle.spc" -TimeoutSeconds 150
```

| probe | what it measures |
|---|---|
| `ff5_oracle_pitch.py --seconds 20 [--voice N] [--skip S]` | the CARTRIDGE's own per-voice pitch (`$x2/$x3`), SRCN and envelope over time. This is the reference for every pitch claim. **A PITCH CHANGE IS NOT A NOTE**: a bend or a tie holds one pitch across several notes and a repeated pitch reads as two notes that never started, so use it for pitch and never for spacing. |
| `ff5_oracle_counters.py --seconds 150 [--voice N] [--ticks-per-second R]` | **THE NOTE SPACING, from the driver's own duration counters at `$3C + 2*voice`** — reload value = the written length, gap between reloads = what the cartridge plays, both in ticks with no tempo or onset model involved. Refuses to run unless the duration table at ARAM `$192F` matches FF5's, which also proves the emulator is on the snapshot's song. Use THIS for any "notes are too long/short" claim. |
| `ff5_mcp.py --spc <spc> --call <tool> --args <json>` | any `akseq-mcp` tool against an FF5 snapshot, with the application's stdout sent to a FILE (a pipe deadlocks the launch — see docs/57 §1) |
| `ff5_loops.py --spc <spc>` | the converted sequence's per-track loop structure: event count, end tick, loop flag, loop point, and every `0xC8`/`0xC9`/`0xCA` opcode with its tick |
| `ff5_export_1to1.py --spc <spc> [--psf out.psf]` | the export check: export, reload, and compare every track's `(tick, opcode, key)` against the import, with the advisory fields reported separately |
| `ff5_bank_dump.py <psf> [--key N]` | the articulation table a file carries (unity key, loop blocks, ADSR) |
| `ff5_synth_song.cpp <song> --stream <hex> --out <spc>` | build a ONE-NOTE song by patching a real `.spc` snapshot's sequence region at the driver's own live track pointers, then prove it with the in-tree decoder before it is measured | *what does the driver do with one value, with no other track or effect to confound it*; refuses a stream that would run into the next track, and a ROM-synthesised image (no CPU registers, so it cannot play) is refused as playable |
| `ff5_probe.py --seconds <n> [--aram 0x3C:16] --out <json>` | capture the DSP register file and ARAM windows, timestamped by `frame_count` | *what the registers did over time*; frames and not wall clock because this fork runs ~11.24x real time |
| `ff5_measure.py --section <delays\|pitch\|speed\|modulators\|all> --mode emit\|analyse` | the song list for a measurement section, and the tables derived from the captures | *FF5's delay/pitch/speed/modulator laws*; results and the unresolved items are docs/58 |
| `ff5_measure_batch.ps1 -Runs <json> -Synth <exe> [-Only prefix]` | build, play and capture every song in a run list, one headless Mesen per song, stopped afterwards | *re-running a measurement end to end*; PowerShell owns the emulator because a Python-owned launcher takes it down with the pipe |
| `ff5_layer_match.py --spc <spc> --midi <mid>` | which of our tracks is which reference-MIDI layer, scored over one global tick shift and octave |
| `midi_dump.py <notes\|bends\|summary> <file.mid> [track]` | a minimal SMF reader, so a reference MIDI can be read on the command line |
| `wav_pitch.py <track\|segments> <file.wav>` | short-window autocorrelation pitch over a render, for measuring a vibrato or a glide in cents |
| `ff5_song_probe <spc> [--rp]` | the recovered TRUE track starts beside the snapshot's live cursors, then the converted model's per-track end tick against the PLAYER's expanded timeline -- the instrument that found the mid-pass start and the double-expanded counted loops (docs/44 section 14) |
| `ff5_slur_spans_probe <spc>` | the EDITOR's `edit::slurSpans` for a converted song: how many slur arcs the piano roll will draw, and from which key to which |

## The one thing to remember about the MCP client

`tools/akseq_mcp_client.py` opens the application's stdout as a **pipe** and reads a single readiness line.
Loading an FF5 song prints a per-articulation bank report, which fills the pipe and blocks the application
**before the MCP socket opens**, so a `spawn()` against `--spc` times out at 120 s while the identical command
line works when stdout goes to a file. `ff5_mcp.py` therefore redirects stdout itself.
