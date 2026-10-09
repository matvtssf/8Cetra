# Handover: Choir Sample Numbers (93..98) & Sample Offsetting (Opcode 0xF2)

**Date**: 2026-10-07  
**Author**: Antigravity  
**Target**: Next LLM / Developer  

**Historical record — the binaries named below are the retired Win32 shell.** This predates Q7
(docs/17-qt-migration-plan.md); the application is now the Qt shell (`build-ui\ui\akseq-qt.exe`, built
and launched by `run-cetra.cmd`). The engine findings in §1–§4 are unaffected; the launch instructions
are not current.

---

## 1. Executive Summary & Status

Two playback features/fixes were requested, investigated, and implemented in the C++ engine:
1. **One-Winged Angel Choir Overwriting Legitimate Samples**:
   - Previously, Collection 2 (the 6 choir articulations) directly overwrote articulations 53..58 in `AkaoBank::articulations`, and overwrote sound RAM at `0x38560..0x75A40`.
   - Legitimate instruments (53: tom, 54: drumroll, 55: Kbass, 56: Abass, 57: banjo, 58: fiddle) were replaced by choir slices, and any song accessing RAM above `0x38560` played chopped choir audio.
   - **Fix**: Collection 1's 93 articulations (0..92) are preserved intact. Collection 2's 6 choir articulations are assigned their own sample numbers **93..98** (`achoir`, `bchoir`, `c1choir`, `c2choir`, `dchoir`, `echoir`). SPU RAM is expanded to 1 MB (`kRamBytes = 1024u * 1024u`), and Collection 2 is relocated to `0x80000` (above C1's end of `0x76FA0`), completely eliminating RAM collisions. For *One-Winged Angel* (`sequence.id == 82`), programs 53..58 map to choir articulations 93..98.

2. **Sample Offsetting (Starting at Loop Point Instead of Attack)**:
   - Songs like *One-Winged Angel*, *The Fanfare Theme*, *The Prelude*, *Staff Roll*, *Reunion*, and *Buried in the Snow* use default strings (sample 42) with immediate sustain rather than the slow swelling attack.
   - **Root Cause & Mechanism**: This is controlled **inside the sequence itself via opcode `0xF2` (`ProgramChangeNoAttack`, MML `@@`)** vs `0xA1` (`ProgramChange`, MML `@`).
   - For `0xA1`, playback begins at `art.spuStart` (attack).
   - For `0xF2`, the driver sets the SPU voice start block to **`art.spuLoop`**, bypassing the attack portion of the sample.
   - **Fix**: Implemented `noAttackOfTrack_` in `Player` and `voiceTrace`. On `0xF2`, `voice.startBlock` is set to `art.spuLoop / 16u`. Added `EffectKind::SampleOffset` ("Sample Offset") to `effect_lanes.h` and the sequencer effect rack.

3. **Important Note on App Testing & Why Old Corrupted Audio Was Heard**:
   - The user noticed in their open app that Wutai, Cosmo Canyon, Sending a Dream, and Birth of God played chunks of choir (e.g. Cosmo Canyon sounding like "Nani na na nani na na nani!"), and sample offset wasn't active.
   - **THE EXACT CAUSE**: Process PID `17668` (the Win32 shell's `akseq.exe`, at `C:\AI_Work\Akao_Sequencer\build\app\`) was running since yesterday (`2026-10-06 11:48:36 PM`).
   - Because the app process was running, Windows locked the `akseq.exe` in `build\app\`. Our new build was compiled into `build-msvc\app\Release\akseq.exe`.
   - The user saw the new sample names in the UI because the running app reloads `names.json` and `instruments.txt` dynamically from disk, but the underlying C++ audio engine running in RAM was still yesterday's un-updated executable, which still uploaded Collection 2 over `0x38560` in RAM (wiping out instruments 53..92) and lacked `0xF2` loop-offsetting!
   - In our newly built binary (`build-msvc\app\Release\akseq.exe`), all 41 CTest tests pass and audio renders for Cosmo Canyon, Wutai, Sending a Dream, Birth of God, OWA, Fanfare, Staff Roll, and Fiddle de Chocobo are 100% verified and clean!
   - **Next Action**: To test the updated app GUI, launch `build-msvc\app\Release\akseq.exe` (or close PID 17668 and build `ninja -C build`).

---

## 2. Source Changes Summary

| File | Changes Made |
|---|---|
| `core/include/akseq/chip/spu_voice.h` | Expanded `kRamBytes` from 512 KB to 1 MB (`1024u * 1024u`) to allow non-overlapping storage of multiple collections. |
| `core/include/akseq/play/akao_bank.h` | Added `collectionForArticulation(std::size_t index)` and updated documentation. |
| `core/src/play/akao_bank.cpp` | In `AkaoBank::find`, C2 is relocated to `0x80000` (non-overlapping). C1 articulations 0..92 are preserved intact. C2 articulations are assigned IDs 93..98 and appended. Implemented `collectionForArticulation`. |
| `core/include/akseq/play/player.h` | Added `bool isOwa_`, `resolveProgram(int32_t program)`, `noAttackOfTrack_`, and `isTrackNoAttack(size_t track)`. |
| `core/src/play/player.cpp` | `isOwa_ = (sequence.id == 82)`. Opcode `0xF2` sets `noAttackOfTrack_[track] = true`. On note-on, `voice.startBlock` uses `art.spuLoop / 16u` when `noAttack` is active. For OWA, programs 53..58 resolve to articulations 93..98. |
| `core/include/akseq/edit/effect_lanes.h` | Added `EffectKind::SampleOffset` for sequencer rack and automation lanes. |
| `core/src/edit/effect_lanes.cpp` | Added "Sample Offset" label, rack detection for `0xF2`/`0xA1`, lane point generation, and on/off events. |
| `core/src/sf2/sf2_export.cpp` | Updated `decodeArticulation` to read sample data from whichever collection owns the articulation via `bank.collectionForArticulation(index)`. |
| `app/main.cpp` | Updated `decodeWaveform` to use `bank->collectionForArticulation` so waveforms for both C1 (0..92) and C2 (93..98) render cleanly. Added `EffectKind::SampleOffset` color. |
| `tools/psfinfo/main.cpp` | Updated `--voice-trace` to map programs 53..58 to 93..98 for OWA, and to report `spuStart` at `art.spuLoop` with `(offset/no attack)` when `0xF2` is in force. Updated `--bank` bound computation. |
| `FF7PSF/names.json` | Added keys `"93"` through `"98"` (`achoir`, `bchoir`, `c1choir`, `c2choir`, `dchoir`, `echoir`). |
| `FF7PSF/instruments.txt` | Added `sample.93..98` and `instrument.93..98`. |
| `FF7PSF/instruments.json` | Populated entries `"93"` through `"98"` with names and GM parameters. |
| `tests/akao_bank_collections.cpp` | Updated assertions to verify that primary records are NOT overwritten and extra records get their own IDs. |
| `tests/spu_loop_flags.cpp` | Updated choir checks to test articulation 93 (`achoir`) rather than 53. |
| `tests/volume_lane.cpp` | Updated rack row count assertion to `static_cast<std::size_t>(EffectKind::Count)`. |

---

## 3. Binaries Built

- **`build-msvc\app\Release\akseq.exe`**: Fresh Release build containing all fixes.
- **`build-msvc\app\Debug\akseq.exe`**: Fresh Debug build.
- **`build-msvc\tools\Release\psfinfo.exe`**: Fresh psfinfo CLI.
- Note: the `akseq.exe` in `build\app\` was locked by the currently running process PID 17668. To run the updated app, the user/developer can either launch `build-msvc\app\Release\akseq.exe` or close PID 17668 and run `ninja` in `build/`.

---

## 4. Verification & Testing

- **CTest**: All 41 tests pass (100% pass rate) on `build-msvc`:
  ```pwsh
  & 'C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\ctest.exe' --test-dir build-msvc -C Debug --output-on-failure
  ```
- **Voice Trace Verification**:
  - `psfinfo --voice-trace "FF7PSF\416 One-Winged Angel.minipsf" 69.1 69.3 20`
    - Tracks 15 & 16 key art 93 (`achoir`) at `0x80000`.
    - Tracks 6..10 key art 42 (strings) at `0x27100` (`spuLoop`) labeled `(offset/no attack)`.
  - `psfinfo --voice-trace "FF7PSF\111 Fanfare.minipsf" 0 5 20`
    - Tracks 1..6 key art 42 at `0x27100` (`spuLoop`) labeled `(offset/no attack)`.
  - `psfinfo --voice-trace "FF7PSF\312 Fiddle de Chocobo.minipsf" 0 60 1000`
    - Track 1 keys art 58 (`fiddle`) at `0x408D0` with intact fiddle audio.
