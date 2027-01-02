# AUDIT 04 B-11: the chip layer's `test_harness.h` and private headers are test support, not a public
# include path. One INTERFACE target carries it, instead of ~15 test targets each reaching into
# core/src/chip directly.
add_library(akseq_chip_test_support INTERFACE)
target_include_directories(akseq_chip_test_support INTERFACE ${CMAKE_SOURCE_DIR}/core/src/chip)

# AUDIT 04 B-08: eight generated headers are committed because regenerating them needs fixtures the repo must
# not contain. Nothing detected a generator edited without regenerating its header; this gate records a digest
# of the generator source in each header and fails when the two disagree. Fixture-free.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
  add_test(NAME generated_provenance
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/check_generated_provenance.py --check)
else()
  message(STATUS "akseq tests: Python3 interpreter not found; generated_provenance gate is not registered")
endif()

# THE NATIVE S-DSP ENGINE'S SLUR + ECHO PARITY (2026-12-19): a lone FF6 .spc plays through the SdspEngine
# while the same song from the ROM falls back to the Player; the engine must honour HubNote::slurred and the
# projected ReverbSend routing so the SPC sounds like the ROM route. Fixture-free for the synthetic slur
# case; the real-snapshot echo case exits 3 (SKIP) when FF6SNES/ is absent.
add_executable(sdsp_slur_echo sdsp_slur_echo.cpp)
target_link_libraries(sdsp_slur_echo PRIVATE akseq_core)
target_compile_options(sdsp_slur_echo PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(sdsp_slur_echo PRIVATE "AKSEQ_FF6_DIR=\"${CMAKE_SOURCE_DIR}/FF6SNES\"")
add_test(NAME sdsp_slur_echo COMMAND sdsp_slur_echo)
set_tests_properties(sdsp_slur_echo PROPERTIES SKIP_RETURN_CODE 3)

# THE FF6 SLUR WINDOWS, pinned by the check the pre-fix tree fails: no REST may lie inside a
# `0xCC`..`0xCD` window (the driver clears BOTH flags at the rest), the span rule holds inside and outside,
# and 119 The Serpent Trench keeps the continuous run the Mesen watch measured. Needs the ROM, so it exits
# 3 and CTest SKIPs without it.
add_executable(ff6_slur_windows ff6_slur_windows.cpp)
target_link_libraries(ff6_slur_windows PRIVATE akseq_core)
target_compile_options(ff6_slur_windows PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff6_slur_windows PRIVATE "AKSEQ_FF6_DIR=\"${CMAKE_SOURCE_DIR}/FF6SNES\"")
add_test(NAME ff6_slur_windows COMMAND ff6_slur_windows)
set_tests_properties(ff6_slur_windows PROPERTIES SKIP_RETURN_CODE 3)

# THE FF5 SLOT TABLE'S INDEX SPACE. The slot map stores a 0-based POSITION into `kFf5LibrarySamples[]`,
# but the library JSON's `index` field is 1-based, and the generator used to store that field instead. Every
# slot then resolved to the NEXT sample in the library -- which the user heard as "samples are still
# defaulting to FF7 samples". This test is fixture-free for the index space (a 1-based value reaches
# `libraryRows`, one past the last valid position) and uses the ROM, when present, to check that each row
# holds the bytes the cartridge loaded.
add_executable(ff5_slot_map ff5_slot_map.cpp)
target_link_libraries(ff5_slot_map PRIVATE akseq_core)
target_compile_options(ff5_slot_map PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff5_slot_map PRIVATE "AKSEQ_FF5_DIR=\"${CMAKE_SOURCE_DIR}/FF5SNES\"")
add_test(NAME ff5_slot_map COMMAND ff5_slot_map)
set_tests_properties(ff5_slot_map PROPERTIES SKIP_RETURN_CODE 3)

add_executable(psf_robustness psf_robustness.cpp)
target_link_libraries(psf_robustness PRIVATE akseq_core)
# REGISTERED, WHICH IT WAS NOT. docs/04 §4.8 and docs/README both call this a GATE ("Robustness gate
# (malformed input, §4.8) — 23 checks green"), and the binary was built and then never added to CTest, so
# nothing in the suite ran it. It is fixture-free by design ("unlike G1 it runs on any machine"), which is
# exactly what makes it safe to register. Its own scratch directory is relative and gitignored.
add_test(NAME gate_psf_robustness COMMAND psf_robustness)

# A PSF WITH NO `.psflib` BESIDE IT (docs/108). The strict chain load refuses a missing `_lib` -- that
# stays true, and gate_psf_robustness pins it. The open path's tolerant form keeps the members that DO
# exist and reports the missing one, so an individual PSF that carries its own samples still loads.
# Fixture-free: the test writes its own PSF files.
add_executable(psf_library_optional psf_library_optional.cpp)
target_link_libraries(psf_library_optional PRIVATE akseq_core)
target_compile_options(psf_library_optional PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME psf_library_optional COMMAND psf_library_optional)

# THE ONE SESSION BUILD (2026-11-15, the user's "preview and sequencer should be exactly the same"): the plan and the
# native S-DSP engine the loaded session, the Song List preview and the diagnostic probe all call. Fixture-free: a
# synthetic ARAM/DIR snapshot, a bank and a hub carrier. It pins the plan-source law (a carrier wins and says so), the
# DIR join, the preview's no-tempo refusal, the named refusals, and that two callers asking the same question render
# byte-identical PCM. The real-fixture route parity lives in gate_song_info section [P].
add_executable(session_build session_build.cpp)
target_link_libraries(session_build PRIVATE akseq_core)
target_compile_options(session_build PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME session_build COMMAND session_build)

# THE PSF-FAMILY 2SF CONTAINER (version 0x24, Nintendo DS): the program prefix, the `_lib` chain
# placement, the 2SF memory-layout flatten, the carried song overlay, the measured SDAT address, and
# the refusals (a PSF2 version byte, a 2SF writer, a chain that mixes layouts). Fixture-gated on DS/
# and exits 3 (SKIP) without it, like ff8_import/ff9_import/ct_snes. docs/121.
add_executable(psf_2sf psf_2sf.cpp)
target_link_libraries(psf_2sf PRIVATE akseq_core)
target_compile_options(psf_2sf PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(psf_2sf PRIVATE "AKSEQ_DS_DIR=\"${CMAKE_SOURCE_DIR}/DS\"")
add_test(NAME psf_2sf COMMAND psf_2sf)
set_tests_properties(psf_2sf PROPERTIES SKIP_RETURN_CODE 3)

# THE PSF2 (0x02) CONTAINER — the filesystem in the reserved area, the FFX input path's floor
# (docs/123 §123.1). Synthetic refusals run fixture-free; the corpus half (92 minipsf2 + the
# ffx.psf2lib seven) is gated on FFXPS2/ and exits 3 (SKIP) without it, like psf_2sf.
add_executable(psf2_container psf2_container.cpp)
target_link_libraries(psf2_container PRIVATE akseq_core)
target_compile_options(psf2_container PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(psf2_container PRIVATE "AKSEQ_FFXPS2_DIR=\"${CMAKE_SOURCE_DIR}/FFXPS2\"")
add_test(NAME psf2_container COMMAND psf2_container)
set_tests_properties(psf2_container PROPERTIES SKIP_RETURN_CODE 3)

# THE FFX / SQUARE PS2 DECODER (docs/123 §123.2-§123.5). Detection, the 92-song import, the
# measured track-count laws, dropped-opcode diagnostics discipline, and a 2 s non-silent render
# of 109 Battle through the real Player. Fixture-gated on FFXPS2/ and exits 3 (SKIP) without it,
# like psf2_container. FF7PSF/ is optional (the PSF1 rejection sub-check skips without it).
if(NOT AKSEQ_NO_CHIP)
  add_executable(ffx_import ffx_import.cpp)
  target_link_libraries(ffx_import PRIVATE akseq_core)
  target_compile_options(ffx_import PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
  target_compile_definitions(ffx_import PRIVATE
      "AKSEQ_FFXPS2_DIR=\"${CMAKE_SOURCE_DIR}/FFXPS2\""
      "AKSEQ_FF7PSF_DIR=\"${CMAKE_SOURCE_DIR}/FF7PSF\"")
  add_test(NAME ffx_import COMMAND ffx_import)
  set_tests_properties(ffx_import PROPERTIES SKIP_RETURN_CODE 3 TIMEOUT 120)
endif()

# THE FFX OUTPUT WRITER'S ROUND TRIP (docs/122 §122.2.8): import -> encode through the ffx
# driver -> parse the exported PSF2 -> re-import -> the oracle plays it. Fixture-gated on
# FFXPS2/; the oracle half skips (exit 3) when the PSF-SPU tracer is absent.
add_executable(ffx_export ffx_export.cpp)
target_link_libraries(ffx_export PRIVATE akseq_core)
target_compile_options(ffx_export PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ffx_export PRIVATE
  "AKSEQ_FFXPS2_DIR=\"${CMAKE_SOURCE_DIR}/FFXPS2\""
  "AKSEQ_SPU_TRACE=\"C:/AI_Work/PSF-SPU-Player/source/build/mingw32-release/psf_spu_trace.exe\"")
add_test(NAME ffx_export COMMAND ffx_export)
set_tests_properties(ffx_export PROPERTIES SKIP_RETURN_CODE 3 TIMEOUT 180)

# THE FFX P4/P5 HARDENING GATE (plan 122 §122.4 P4/P5): the ffx -> ff9 24-voice downsizing
# path with its per-song loss ledger, and the PS2 performance/memory measurement
# (48 voices / 2 MB / 64 tracks). Fixture-gated on FFXPS2/ and exits 3 (SKIP) without it.
if(NOT AKSEQ_NO_CHIP)
  add_executable(ffx_hardening ffx_hardening.cpp)
  target_link_libraries(ffx_hardening PRIVATE akseq_core)
  target_compile_options(ffx_hardening PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
  target_compile_definitions(ffx_hardening PRIVATE
      "AKSEQ_FFXPS2_DIR=\"${CMAKE_SOURCE_DIR}/FFXPS2\"")
  add_test(NAME ffx_hardening COMMAND ffx_hardening)
  set_tests_properties(ffx_hardening PROPERTIES SKIP_RETURN_CODE 3 TIMEOUT 300)
endif()

# THE FFX P3 EFFECT GATE (plan 122 §122.4 P3 / docs/123 §123.8 item 5): the sustain pedal and the
# LFO/vibrato family the P2 decoder first consumed-and-dropped, plus the oracle-measured classification
# of the remaining audible-effect candidates. Fixture-gated on FFXPS2/ and exits 3 (SKIP) without it.
if(NOT AKSEQ_NO_CHIP)
  add_executable(ffx_effects ffx_effects.cpp)
  target_link_libraries(ffx_effects PRIVATE akseq_core)
  target_compile_options(ffx_effects PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
  target_compile_definitions(ffx_effects PRIVATE
      "AKSEQ_FFXPS2_DIR=\"${CMAKE_SOURCE_DIR}/FFXPS2\""
      "AKSEQ_SPU_TRACE=\"C:/AI_Work/PSF-SPU-Player/source/build/mingw32-release/psf_spu_trace.exe\"")
  add_test(NAME ffx_effects COMMAND ffx_effects)
  set_tests_properties(ffx_effects PROPERTIES SKIP_RETURN_CODE 3 TIMEOUT 300)
endif()

add_executable(unit_checks unit_checks.cpp)
target_link_libraries(unit_checks PRIVATE akseq_core)

add_executable(akao_encode akao_encode.cpp)
target_link_libraries(akao_encode PRIVATE akseq_core)
target_compile_definitions(akao_encode PRIVATE "AKSEQ_FIXTURE_DIR=\"${AKSEQ_FIXTURE_DIR}\"")

# Undo history. No fixtures: the stack is pure bookkeeping over the model, so it must be provable
# without a single song file and run on any machine.
add_executable(edit_undo edit_undo.cpp)
target_link_libraries(edit_undo PRIVATE akseq_core)
# Length-changing edit invariants (audit CORE-03/CORE-04): a refused insert must not mutate the model, and
# a successful one must move the track's loop byte offsets. Fixture-free.
add_executable(edit_shift edit_shift.cpp)
target_link_libraries(edit_shift PRIVATE akseq_core)
# NOTE EDITING FOR SOURCE-BYTE DOCUMENTS (docs/158; the owner's 2026-11-07 ruling). Fixture-free: the landed
# N-SPC/NES model is built in the test, and the checks pin the move/duration/key/delete/split/insert/transpose
# contracts including the tie group, the neighbour bounds, the achieved distance and branch-target remapping.
add_executable(source_notes source_notes.cpp)
target_link_libraries(source_notes PRIVATE akseq_core)
target_compile_options(source_notes PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME source_notes COMMAND source_notes)
# EFFECT-TAB EDITING FOR SOURCE-BYTE DOCUMENTS (docs/158 §158.8). Fixture-free: delete removes the dialect's
# own commands (and clears the EON route for reverb); add inserts the documented opcode or clones the song's own
# measured command, and refuses a family the song never used instead of fabricating operands.
add_executable(source_effects source_effects.cpp)
target_link_libraries(source_effects PRIVATE akseq_core)
target_compile_options(source_effects PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME source_effects COMMAND source_effects)

# Arrangement layout for the two-pane editor. No fixtures: it is pure geometry over a
# Sequence, so it must be provable without a song file.
add_executable(song_layout song_layout.cpp)
target_link_libraries(song_layout PRIVATE akseq_core)

# THE SCORE (SHEET MUSIC) LAYOUT (docs/149). Fixture-free: the engraver is pure arithmetic over a Sequence
# (bars, ties, beams, rests, clefs, groupings and the canonical effect annotations), so its invariants must be
# provable without a song file and on any machine - the same argument the arrangement layout test makes.
add_executable(score_layout score_layout.cpp)
target_link_libraries(score_layout PRIVATE akseq_core)

# Localization catalog coverage (docs/07). Fixture-free: it reads the source-of-truth catalogs and
# the generated table and compares them, so it runs on any machine. It is the gate that makes
# "Japanese is complete" a requirement rather than an intention - docs/07 7.2 says a missing
# Japanese string must fail, never fall back to English silently.
add_executable(loc_catalog loc_catalog.cpp)
target_link_libraries(loc_catalog PRIVATE akseq_core)
target_compile_definitions(loc_catalog PRIVATE "AKSEQ_LOCALES_DIR=\"${CMAKE_SOURCE_DIR}/locales\"")

# The tempo map (multi-tempo scheduling). Fixture-free: it builds a synthetic two-tempo sequence and
# asserts the four tick/time conversions, because the first version of the map silently made every
# song fall back to the default tempo and that looked like working code.
if(NOT AKSEQ_NO_CHIP)
  add_executable(tempo_map tempo_map.cpp)
  target_link_libraries(tempo_map PRIVATE akseq_core)
  target_compile_options(tempo_map PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
  add_test(NAME tempo_map COMMAND tempo_map)
endif()

# Text encoding / the PSF tag code-page bridge (docs/07 7.1). Fixture-free: bytes in, decision out.
add_executable(encoding encoding.cpp)
target_link_libraries(encoding PRIVATE akseq_core)

# Persisted settings. Fixture-free, and it touches the filesystem only in its own temp directory.
add_executable(settings settings.cpp)
target_link_libraries(settings PRIVATE akseq_core)

# The instrument / sample model (docs/12). Fixture-free: it is pure bookkeeping over an articulation
# count and a name table, so it runs on any machine. It tests the MIGRATION hardest, because losing a
# name the user already had is the one failure this change must not introduce.
add_executable(instrument_model instrument_model.cpp)
target_link_libraries(instrument_model PRIVATE akseq_core)
target_compile_options(instrument_model PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME instrument_model COMMAND instrument_model)

# THE MIGRATION'S OWN GATE (config/instrument_catalog.h): every per-game instrument definition resolves
# from ONE `instruments/` folder, named by the detected game id, and a miss is empty rather than another
# game's list. Fixture-free on purpose -- the catalogue is committed data, not a game fixture -- so a file
# left behind in the old directory or a resolver that stops finding a packaged copy fails HERE instead of
# shipping an application whose instruments are all unnamed.
add_executable(instrument_catalog instrument_catalog.cpp)
target_link_libraries(instrument_catalog PRIVATE akseq_core)
target_compile_options(instrument_catalog PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME gate_instrument_catalog COMMAND instrument_catalog)

# THE PSX SAMPLE-BODY NAMES (docs/111 section 7): the two manifests the user filled in
# (instruments/ff6psx|ctpsx.sample_names.json) parse, resolve through the one catalogue resolver, and
# join by SHA-256. Fixture-free, like the catalogue gate above: the manifests are committed data. The
# importer half of the join (FF6 101a record 0 == "organl") is pinned in sntp_import.cpp.
add_executable(psx_sample_names psx_sample_names.cpp)
target_link_libraries(psx_sample_names PRIVATE akseq_core)
target_compile_options(psx_sample_names PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME gate_psx_sample_names COMMAND psx_sample_names)

# The FF8/FF9 instrument standard and the driver capability table (config/instrument_standard.h): the
# "selection tool" the instrument tab and the bake both read. Fixture-free - it is a table of format claims
# plus the volume law and lookup rules, and it must be provable without a song.
add_executable(instrument_standard instrument_standard.cpp)
target_link_libraries(instrument_standard PRIVATE akseq_core)
target_compile_options(instrument_standard PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME instrument_standard COMMAND instrument_standard)

# THE DRIVER CAPABILITY AUDIT: the effects-destinations modal reads the output-writer registry, the
# playback profiles, the hub's multisample predicate and the instrument profile. Fixture-free; it prints
# the live capability matrix and pins the modal's facts (notably: no driver with its own writer may be
# described as having no output encoder / playing through FF7).
add_executable(driver_capabilities driver_capabilities.cpp)
target_link_libraries(driver_capabilities PRIVATE akseq_core)
target_compile_options(driver_capabilities PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME driver_capabilities COMMAND driver_capabilities)

# The instrument-default bake (codec/akao/akao_instrument_bake.h): which effects a target driver needs
# baked, the exact AKAO commands, the per-track dedup and the decoded-sequence insertion order. Fixture-free
# so it runs everywhere; the FF8/FF9 importers' fixture tests prove the same writer on real songs.
add_executable(instrument_bake instrument_bake.cpp)
target_link_libraries(instrument_bake PRIVATE akseq_core)
target_compile_options(instrument_bake PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME instrument_bake COMMAND instrument_bake)

# The music system driver registry. Fixture-free: it is a table of budgets, channel rules and
# catalogue keys, and the Song tab prints all of them together. It exists because the user's point was
# that the SONG's track count and the DRIVER's channel count are DIFFERENT numbers, and one careless edit
# could quietly collapse them into one.
add_executable(driver_registry driver_registry.cpp)
target_link_libraries(driver_registry PRIVATE akseq_core)
target_compile_options(driver_registry PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME driver_registry COMMAND driver_registry)

# MIDI import/export and SF2 export.
add_executable(test_midi_sf2 test_midi_sf2.cpp)
target_link_libraries(test_midi_sf2 PRIVATE akseq_core)
target_compile_definitions(test_midi_sf2 PRIVATE "AKSEQ_FF7PSF_DIR=\"${CMAKE_SOURCE_DIR}/FF7PSF\""
                                                   "AKSEQ_SOURCE_DIR=\"${CMAKE_SOURCE_DIR}\"")
target_compile_options(test_midi_sf2 PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME test_midi_sf2 COMMAND test_midi_sf2)

# THE HUB-NATIVE MIDI/SF2 EXPORT (docs/205): the plan both writers read, the kit-at-unity law, the program/preset
# agreement, and the options (modulation vs pitch wheel, slurs, slides, velocity, expression, baked ADSR).
add_executable(hub_export hub_export.cpp)
target_link_libraries(hub_export PRIVATE akseq_core)
target_compile_options(hub_export PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME hub_export COMMAND hub_export)

# The target-aware MIDI import pipeline (docs/143).
# COORD: appended by glm-5.3-flash:midi-import alongside the Impulse Tracker round's edits to
# this file; this block only adds its own target.
add_executable(midi_import midi_import.cpp)
target_link_libraries(midi_import PRIVATE akseq_core)
target_compile_options(midi_import PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME midi_import COMMAND midi_import)

# THE MIDI-IMPORT TARGET CAPABILITY TABLE (config/target_effects.h, docs/151 §151.2). The modal's native
# choices are gated on this table, so it is reviewed by a test: every registered output driver has a cited
# row, and the cells the importer depends on are pinned. Fixture-free.
add_executable(target_effects target_effects.cpp)
target_link_libraries(target_effects PRIVATE akseq_core)
target_compile_options(target_effects PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME target_effects COMMAND target_effects)

# THE MIDI IMPORT ANALYSIS PASS (docs/151 §151.2). The import modal is built on this data, so the facts it
# reports are pinned: file/channel facts, the file's own RPN/NRPN calibration, tempo/meter/markers, loop
# conventions, the dropped-feature ledger and determinism. Fixture-free (SMFs built in memory).
add_executable(midi_analyze midi_analyze.cpp)
target_link_libraries(midi_analyze PRIVATE akseq_core)
target_compile_options(midi_analyze PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME midi_analyze COMMAND midi_analyze)

# THE MIDI IMPORT CALIBRATION LAWS (docs/151 §151.4, midi_calibration.h). Source units -> physical units
# -> target operands; the numbers the modal shows before the user commits. Fixture-free.
add_executable(midi_calibration midi_calibration.cpp)
target_link_libraries(midi_calibration PRIVATE akseq_core)
target_compile_options(midi_calibration PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME midi_calibration COMMAND midi_calibration)

# THE MIDI IMPORT TRACK LAYOUT (docs/151 §151.5, midi_track_layout.h). Polyphonic MIDI split onto
# one-sounding-note-per-track notation with voice-leading cost, the target's track/voice budget, temporal
# consolidation and the explicit steal/keep policies. Fixture-free.
add_executable(midi_track_layout midi_track_layout.cpp)
target_link_libraries(midi_track_layout PRIVATE akseq_core)
target_compile_options(midi_track_layout PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME midi_track_layout COMMAND midi_track_layout)
# THE MIDI AUTO-SLUR PLANNER (midi_slur.h): which source tracks become slur runs (one sounding voice),
# why a chord or a held voice refuses a whole track, the offTick rule, gap tolerance and determinism.
# Fixture-free; the real-file measurements behind the law are in the header.
add_executable(midi_slur midi_slur.cpp)
target_link_libraries(midi_slur PRIVATE akseq_core)
target_compile_options(midi_slur PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME midi_slur COMMAND midi_slur)
# THE MIDI MODULATION DETECTOR (docs/153 §153.3/§153.4, midi_modulation.h): constant / delayed / ramp /
# oscillating CC 1 shapes, shared by the analysis report and the converter. Fixture-free.
add_executable(midi_modulation midi_modulation.cpp)
target_link_libraries(midi_modulation PRIVATE akseq_core)
target_compile_options(midi_modulation PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME midi_modulation COMMAND midi_modulation)
# REPEATED-BAR FOLDING (docs/153 §153.6, midi_repeats.h): bar-block equality, min passes/bars, loop pair.
add_executable(midi_repeats midi_repeats.cpp)
target_link_libraries(midi_repeats PRIVATE akseq_core)
target_compile_options(midi_repeats PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME midi_repeats COMMAND midi_repeats)
# SF2 SOUND-LIBRARY IMPORT (docs/153 §153.7, sf2_import.h) plus the exporter structure fixed in the audit
# round: the test writes a small bank/model through the real exporter and reads the bytes back two ways.
add_executable(sf2_import sf2_import.cpp)
target_link_libraries(sf2_import PRIVATE akseq_core)
target_compile_options(sf2_import PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME sf2_import COMMAND sf2_import)
# .8CT PROJECT FILE (docs/155, project_file.h): full-model round-trip, deterministic re-encode, and the
# corrupt/truncated/version failures. Fixture-free.
add_executable(project_roundtrip project_roundtrip.cpp)
target_link_libraries(project_roundtrip PRIVATE akseq_core)
target_compile_options(project_roundtrip PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME project_roundtrip COMMAND project_roundtrip)
add_executable(project_recovery project_recovery.cpp)
target_link_libraries(project_recovery PRIVATE akseq_core)
target_compile_options(project_recovery PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME project_recovery COMMAND project_recovery)
# PSX ENVELOPE IN PHYSICAL UNITS (docs/156 increment 2): ADSR operands -> seconds through the shipping SPU
# model; the analytic attack is checked against a brute-force state-machine run.
add_executable(psx_envelope_law psx_envelope_law.cpp)
target_link_libraries(psx_envelope_law PRIVATE akseq_core)
target_compile_options(psx_envelope_law PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME psx_envelope_law COMMAND psx_envelope_law)
# NEUTRAL HUB SCHEMA v0 (docs/154, docs/156 increment 3): deterministic JSON round-trip, exact integer ticks,
# nullable fields, and the strict failure cases (version/type/missing/trailing/unknown enums).
add_executable(hub_schema hub_schema.cpp)
target_link_libraries(hub_schema PRIVATE akseq_core)
target_compile_options(hub_schema PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME hub_schema COMMAND hub_schema)
# PSX -> HUB PROJECTION (docs/156 increment 4): tempo/meter/loop, note ticks/pitch/audible length (ties),
# voice kinds, bank identities, the named-loss ledger, and the schema round-trip of the result.
add_executable(psx_projection psx_projection.cpp)
target_link_libraries(psx_projection PRIVATE akseq_core)
target_compile_options(psx_projection PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME psx_projection COMMAND psx_projection)
# SNES -> HUB PROJECTION (docs/156 increment 5): S-DSP echo in hardware units (signed EFB, EON routing, signed
# FIR), BRR encoding/rate identities, the shared note/tie walk, the named driver-lane losses, and round-trip.
add_executable(snes_projection snes_projection.cpp)
target_link_libraries(snes_projection PRIVATE akseq_core)
target_compile_options(snes_projection PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME snes_projection COMMAND snes_projection)
# SOURCE-BYTE FAMILIES -> HUB PROJECTION (docs/158 Phase 1): the N-SPC and Suzuki tempo laws, notes with tie
# folding, the driver-aware effect lanes as volume/pan/reverb-send breakpoints, the captured S-DSP echo in
# hardware units, the transcoded bank identities, the caller-supplied loop and the named not-projected lanes.
add_executable(source_byte_projection source_byte_projection.cpp)
target_link_libraries(source_byte_projection PRIVATE akseq_core)
target_compile_options(source_byte_projection PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME source_byte_projection COMMAND source_byte_projection)
# HUB EDIT PRIMITIVES (docs/158 Phase 2, docs/159 §159.3.1): every edit's bounds (nothing clamps silently),
# canonical ordering after a move, lane-family removal (the editor half of deleting an effect tab), the echo
# object's separate identity, the native-anchor staleness rule, the JSON round-trip and the planner ledger after
# a lane removal.
add_executable(hub_editor hub_editor.cpp)
target_link_libraries(hub_editor PRIVATE akseq_core)
target_compile_options(hub_editor PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME hub_editor COMMAND hub_editor)
# SAME-DRIVER EFFECT BAKE (docs/158 Phase 2, docs/159 §159.3.2): an unedited projection bakes to no change; a
# removed volume/pan lane removes only its own native commands; a removed reverb-send lane clears the EON bit and the
# stream's EchoOn operand follows; a cleared hub echo disables the captured echo; foreign docs are refused.
add_executable(source_byte_effect_bake source_byte_effect_bake.cpp)
target_link_libraries(source_byte_effect_bake PRIVATE akseq_core)
target_compile_options(source_byte_effect_bake PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME source_byte_effect_bake COMMAND source_byte_effect_bake)
# HUB PLANNER + LEDGER AUDIT (docs/156 increment 6): decisions follow the capability table, every lane the
# projection removes is named, and the checker catches both an unexplained difference and a false claim.
add_executable(hub_planner hub_planner.cpp)
target_link_libraries(hub_planner PRIVATE akseq_core)
target_compile_options(hub_planner PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME hub_planner COMMAND hub_planner)
# MIDI -> HUB PROJECTION (docs/156 increment 7): converted notes/timing, analysis facts (format, division
# rebase, peak voices), named dropped features, the import report, and SF2 sample/preset identities.
add_executable(midi_projection midi_projection.cpp)
target_link_libraries(midi_projection PRIVATE akseq_core)
target_compile_options(midi_projection PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME midi_projection COMMAND midi_projection)
# HUB ADSR -> PSX ADSR FIELDS (docs/156 increment 8): measured-lane inversion, reported quantization error,
# legal field bytes, non-PSX refusal by name, and determinism.
add_executable(envelope_projection envelope_projection.cpp)
target_link_libraries(envelope_projection PRIVATE akseq_core)
target_compile_options(envelope_projection PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME envelope_projection COMMAND envelope_projection)
add_executable(envelope_matrix envelope_matrix.cpp)
target_link_libraries(envelope_matrix PRIVATE akseq_core)
target_compile_options(envelope_matrix PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME envelope_matrix COMMAND envelope_matrix)
add_executable(multisample_bake multisample_bake.cpp)
target_link_libraries(multisample_bake PRIVATE akseq_core)
target_compile_options(multisample_bake PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME multisample_bake COMMAND multisample_bake)

add_executable(hub_adaptation hub_adaptation.cpp)
target_link_libraries(hub_adaptation PRIVATE akseq_core)
target_compile_options(hub_adaptation PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME hub_adaptation COMMAND hub_adaptation)
# HUB SAMPLE-LIBRARY BUDGET (docs/156 increment 9): block-law transcode estimates, target memory rows, named
# unknown sizes/encodings, overflow stated in the report and the planner ledger.
add_executable(bank_budget bank_budget.cpp)
target_link_libraries(bank_budget PRIVATE akseq_core)
target_compile_options(bank_budget PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME bank_budget COMMAND bank_budget)
# IT -> HUB PROJECTION (docs/156 increment 10): real per-note velocity from the side table, IT bank identities,
# importer stats/diagnostics named in the report, schema round-trip, and the no-bank case.
add_executable(it_projection it_projection.cpp)
target_link_libraries(it_projection PRIVATE akseq_core)
target_compile_options(it_projection PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME it_projection COMMAND it_projection)
# HUB STRUCTURE (docs/156 increment 11): peak polyphony, track/voice budget losses, loop repeat limits and
# non-native loop forms, the marker-lane gap, and the planner report integration.
add_executable(hub_structure hub_structure.cpp)
target_link_libraries(hub_structure PRIVATE akseq_core)
target_compile_options(hub_structure PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME hub_structure COMMAND hub_structure)
# HUB0 PROJECT CHUNK (docs/156 increment 12): deterministic regeneration, .8CT round-trip, v1 compatibility
# without the chunk, SNES echo in the payload, and named refusals for sources with no adapter.
add_executable(hub_chunk hub_chunk.cpp)
target_link_libraries(hub_chunk PRIVATE akseq_core)
target_compile_options(hub_chunk PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME hub_chunk COMMAND hub_chunk)
# THE MIDI PITCH GESTURE DETECTOR (docs/153 §153.3, midi_pitch.h): slides vs instant bends. Fixture-free.
add_executable(midi_pitch midi_pitch.cpp)
target_link_libraries(midi_pitch PRIVATE akseq_core)
target_compile_options(midi_pitch PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME midi_pitch COMMAND midi_pitch)

# DIAGNOSTIC ONLY, not registered with CTest: instruments the counted-loop expansion in the Player
# constructor on one real song. It exists because the expansion is the only code that knows which
# PASS of a 0xC8..0xC9 loop it is on, and a folded timeline there is invisible in the audio.
if(NOT AKSEQ_NO_CHIP)
  add_executable(diag_song diag_song.cpp)
  target_link_libraries(diag_song PRIVATE akseq_core)
  target_compile_definitions(diag_song PRIVATE "AKSEQ_FIXTURE_DIR=\"${AKSEQ_FIXTURE_DIR}\"")
endif()

# The PSF playback window (length and fade). Fixture-free.
if(NOT AKSEQ_NO_CHIP)
  add_executable(playback_window playback_window.cpp)
  target_link_libraries(playback_window PRIVATE akseq_core)
  target_compile_options(playback_window PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
  add_test(NAME playback_window COMMAND playback_window)
endif()

# The SPU reverb preset table: the driver's own values, and the unit arithmetic. Fixture-free.
if(NOT AKSEQ_NO_CHIP)
  add_executable(spu_reverb spu_reverb.cpp)
  target_link_libraries(spu_reverb PRIVATE akseq_core)
  target_compile_options(spu_reverb PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
  add_test(NAME spu_reverb COMMAND spu_reverb)
endif()
# The driver's own LFO waveform tables. Fixture-free: header-only data and the loop rule.
add_executable(lfo_forms lfo_forms.cpp)
target_link_libraries(lfo_forms PRIVATE akseq_core)
target_compile_options(lfo_forms PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME lfo_forms COMMAND lfo_forms)
# Guest RAM width bounds (audit CORE-01): the emulator must not write past its 2 MB RAM vector when
# a guest performs a 16/32-bit access whose start is in the last bytes. Fixture-free.
add_executable(emu_bounds emu_bounds.cpp)
target_link_libraries(emu_bounds PRIVATE akseq_core)
target_compile_options(emu_bounds PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME emu_bounds COMMAND emu_bounds)
# Modulation spans: the data behind the track list's modulation badges. Fixture-free.
add_executable(modulation modulation.cpp)
target_link_libraries(modulation PRIVATE akseq_core)
target_compile_options(modulation PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME modulation COMMAND modulation)

# THE CUE TRACE AND MODULATION TRAJECTORY: the two rings the MCP log tools read (docs/47 §2.3).
# Fixture-free and mostly audio-free. What it pins is the CURSOR CONTRACT — every record exactly once,
# aged-out records reported rather than dropped — because a log that quietly loses records makes a
# diagnosis confident and wrong. It also asserts that tracing is OFF until asked and that a traced render
# is byte-identical to an untraced one, which is the whole justification for touching the audio path.
add_executable(cue_trace cue_trace.cpp)
target_link_libraries(cue_trace PRIVATE akseq_core)
target_compile_options(cue_trace PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME cue_trace COMMAND cue_trace)

# The articulation-name file. Fixture-free: text in, names out. Mostly about the ways USER-AUTHORED
# data goes wrong - a stray comma, a truncated entry, a key that is not a number - because none of
# those may throw or discard the entries that were fine.
add_executable(volume_lane volume_lane.cpp)
target_link_libraries(volume_lane PRIVATE akseq_core)
target_compile_options(volume_lane PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME volume_lane COMMAND volume_lane)

# THE TYPED BREAKDOWN OF THE VOLUME LANE (docs/91): which canonical event each volume-lane point came from,
# the shape vocabulary (set / ramp up / down / flat / default / cut), the read-only rules, the consecutive-ramp
# level-program grouping that keeps an FF4 import readable, the export outcome per target generation, and the
# locale registry the left pane resolves in en and ja.
add_executable(level_nodes level_nodes.cpp)
target_link_libraries(level_nodes PRIVATE akseq_core)
target_compile_options(level_nodes PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME level_nodes COMMAND level_nodes)

# THE OUTPUT DRIVERS' TEMPO CAPABILITY (docs/92): the BPM range each family's tempo field can encode, pinned
# against the law function it summarizes (ff7 304.82, ff8/ff9 299.98, ff4/ff5 276.72, ff6 255.41; floor 20).
add_executable(tempo_range tempo_range.cpp)
target_link_libraries(tempo_range PRIVATE akseq_core)
target_compile_options(tempo_range PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME tempo_range COMMAND tempo_range)

# THE MODULATION TABS' TYPED NODES (docs/93): the canonical node model behind the Pan/Panbrello page, and the
# in-flight-ramp CUT rule shared with effect_lanes. Fixture-free synthetic sequences.
add_executable(effect_nodes effect_nodes.cpp)
target_link_libraries(effect_nodes PRIVATE akseq_core)
target_compile_options(effect_nodes PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME effect_nodes COMMAND effect_nodes)

# THE EFFECT RACK'S NODE EDITS (2026-10-20): moving a control event to a note boundary, deleting one (a
# length-changing edit with shifts and a branch-target refusal), and setting one operand byte. Fixture-free.
add_executable(effect_edit effect_edit.cpp)
target_link_libraries(effect_edit PRIVATE akseq_core)
target_compile_options(effect_edit PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME effect_edit COMMAND effect_edit)
# One render() call across a counted loop's end (CORE-05). TIMEOUT turns the old code's non-returning
# wrap into a failure instead of a hung suite.
add_executable(loop_render loop_render.cpp)
target_link_libraries(loop_render PRIVATE akseq_core)
target_compile_options(loop_render PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME loop_render COMMAND loop_render)
set_tests_properties(loop_render PROPERTIES TIMEOUT 60)
add_executable(loop_regions loop_regions.cpp)
target_link_libraries(loop_regions PRIVATE akseq_core)
target_compile_options(loop_regions PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME loop_regions COMMAND loop_regions)

# THE NOTATION'S SLUR FIGURE (2026-10-15). Fixture-free: `buildPianoRollLayout` over synthetic sequences.
# It is the layout half of the user's "slurring should display as notation overlapping the previous note
# and all the notes should change colour": which notes are in the figure, where the curve runs, and the
# FF5 case, whose slur form is the TIE and which therefore has no `0xCC` to find. A negative control (a
# plain pair of notes carries NO flag) is what keeps a build that flags everything from passing.
add_executable(slur_layout slur_layout.cpp)
target_link_libraries(slur_layout PRIVATE akseq_core)
target_compile_options(slur_layout PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME slur_layout COMMAND slur_layout)

# The EXPANDED timeline, and moving a note in time. Fixture-free. These two are the pair the sequencer
# tab rests on: the editor draws `buildExpandedTimeline`'s axis (so a counted loop occupies the time it
# actually plays and the playhead agrees with the audio), and a note drag commits through
# `moveNoteStart` (which must leave every OTHER event's tick untouched, because the format encodes time
# as a sum of deltas and a careless move silently retimes the rest of the track).
add_executable(timeline_expand timeline_expand.cpp)
target_link_libraries(timeline_expand PRIVATE akseq_core)
target_compile_options(timeline_expand PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME timeline_expand COMMAND timeline_expand)

# The MML view of the sequence model (docs/14). Fixture-FREE for everything except the last
# section: the whole opcode table is round-tripped synthetically, which is stronger than sweeping
# the songs because the songs do not contain every opcode (the census over 90 files never meets
# 0xEF, 0xF0/0xF1, 0xDC, 0xDA/0xDB, 0xEA/0xEB or 0xEC). The final section then does sweep the
# songs, model AND bytes, and exits 3 when FF7PSF is absent so CTest reports SKIP.
add_executable(mml_roundtrip mml_roundtrip.cpp)
target_link_libraries(mml_roundtrip PRIVATE akseq_core)
target_link_libraries(mml_roundtrip PRIVATE akseq_chip_test_support)
target_compile_definitions(mml_roundtrip PRIVATE "AKSEQ_FIXTURE_DIR=\"${AKSEQ_FIXTURE_DIR}\"")
target_compile_options(mml_roundtrip PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME mml_roundtrip COMMAND mml_roundtrip)
set_tests_properties(mml_roundtrip PROPERTIES SKIP_RETURN_CODE 3)

# The second sample collection: found by shape, identified by overlap, merged, and uploaded over the
# first (core/src/play/akao_bank.cpp). Fixture-FREE - the two-section image is built inside the test,
# so it runs everywhere - and it is what LOCKS the merge rule rather than describing it. The real
# image's offsets are verified separately, against captured SPU RAM.
add_executable(akao_bank_collections akao_bank_collections.cpp)
target_link_libraries(akao_bank_collections PRIVATE akseq_core)
target_link_libraries(akao_bank_collections PRIVATE akseq_chip_test_support)
target_compile_options(akao_bank_collections PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME akao_bank_collections COMMAND akao_bank_collections)
# AUDIT 04 T-03: this test prints "DID NOT RUN" for FF4-ROM sections and used to exit 0 anyway. It now
# returns 3 when a fixture skip happened, and this property makes ctest record SKIPPED instead of PASS.
set_tests_properties(akao_bank_collections PROPERTIES SKIP_RETURN_CODE 3)

# THE EXACT LOOP ALIGNMENT: the arithmetic that replaced the loop-point search. Pure, no audio, no fixtures --
# it asserts the two PSX grid conditions and that the loop is a whole number of source periods, which is the
# property the old conversion could not satisfy and the reason the user could hear clicks through four
# statistics that all read clean.
add_executable(loop_alignment loop_alignment.cpp)
target_link_libraries(loop_alignment PRIVATE akseq_core)
target_compile_options(loop_alignment PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME loop_alignment COMMAND loop_alignment)

# THE FF4 IMPORT IN REPLACE-SOUNDBANK MODE: the three defects the user reported against it. Section [1]
# is fixture-free (the Player's loop-point contract, with the old broken convention as a falsifier);
# sections [2] and [3] need an FF4 ROM and exit 3 without one, because a skipped test is not a passing
# test (docs/04 4.5) and every claim in them is about real sample and sequence bytes.
add_executable(ff4_import ff4_import.cpp)
target_link_libraries(ff4_import PRIVATE akseq_core)
target_link_libraries(ff4_import PRIVATE akseq_chip_test_support)
target_compile_options(ff4_import PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME ff4_import COMMAND ff4_import)
set_tests_properties(ff4_import PROPERTIES SKIP_RETURN_CODE 3)

# THE FF5 (AKAO SNES V3) DECODER. Asserts against the FF5SNES fixtures on facts established
# independently of the decoder: the eight zero-page track pointers for two songs, the duration
# table's address and contents, the sample directory's ten per-song slots, and the driver's own
# dispatch tables located by signature. It also asserts that the two OPEN questions (the duration
# ORDERING, docs/44 Q-10, and the $B4-$C2 class NAME) are REPORTED rather than silently assumed,
# because a decoder that hid them would pass while being wrong.
add_executable(ff5_decode ff5_decode.cpp)
target_link_libraries(ff5_decode PRIVATE akseq_core)
target_compile_options(ff5_decode PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff5_decode PRIVATE "AKSEQ_FF5_DIR=\"${CMAKE_SOURCE_DIR}/FF5SNES\"")
add_test(NAME ff5_decode COMMAND ff5_decode)
set_tests_properties(ff5_decode PROPERTIES SKIP_RETURN_CODE 3)

# SD2 (AKAO SNES V3-SD2, docs/133): fixture-gated on SD2SNES/, clean SKIP without it.
add_executable(sd2_decode sd2_decode.cpp)
target_link_libraries(sd2_decode PRIVATE akseq_core)
target_compile_options(sd2_decode PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(sd2_decode PRIVATE
  "AKSEQ_SD2_DIR=\"${CMAKE_SOURCE_DIR}/SD2SNES\""
  "AKSEQ_FF5_DIR=\"${CMAKE_SOURCE_DIR}/FF5SNES\"")
add_test(NAME sd2_decode COMMAND sd2_decode)
set_tests_properties(sd2_decode PROPERTIES SKIP_RETURN_CODE 3)

# Cartridge route for SD2/SD3/SMRPG (docs/133/134): fixture-gated on the three ROMs.
add_executable(snescart_rom snescart_rom.cpp)
target_link_libraries(snescart_rom PRIVATE akseq_core)
target_compile_options(snescart_rom PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME snescart_rom COMMAND snescart_rom WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(snescart_rom PROPERTIES SKIP_RETURN_CODE 3)

# SD2/SD3/SMRPG NATIVE EXPORT (docs/133 section 5 Phase C): verbatim-first writers.
add_executable(sd2_suzuki_export sd2_suzuki_export.cpp)
target_link_libraries(sd2_suzuki_export PRIVATE akseq_core)
target_compile_options(sd2_suzuki_export PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(sd2_suzuki_export PRIVATE
  "AKSEQ_SD2_DIR=\"${CMAKE_SOURCE_DIR}/SD2SNES\""
  "AKSEQ_SD3_DIR=\"${CMAKE_SOURCE_DIR}/SD3SNES\""
  "AKSEQ_SMRPG_DIR=\"${CMAKE_SOURCE_DIR}/SMRPGSNES\"")
add_test(NAME sd2_suzuki_export COMMAND sd2_suzuki_export)
set_tests_properties(sd2_suzuki_export PROPERTIES SKIP_RETURN_CODE 3)

# SUZUKI (AKAO SNES SuzukiSnes: SD3 / Super Mario RPG, docs/134): fixture-gated on SD3SNES/ and
# SMRPGSNES/, clean SKIP without them; FF5SNES is the cross-misprobe control.
add_executable(suzuki_spc suzuki_spc.cpp)
target_link_libraries(suzuki_spc PRIVATE akseq_core)
target_compile_options(suzuki_spc PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(suzuki_spc PRIVATE
  "AKSEQ_SD3_DIR=\"${CMAKE_SOURCE_DIR}/SD3SNES\""
  "AKSEQ_SMRPG_DIR=\"${CMAKE_SOURCE_DIR}/SMRPGSNES\""
  "AKSEQ_FF5_DIR=\"${CMAKE_SOURCE_DIR}/FF5SNES\"")
add_test(NAME suzuki_spc COMMAND suzuki_spc)
set_tests_properties(suzuki_spc PROPERTIES SKIP_RETURN_CODE 3)

add_executable(lufia_spc lufia_spc.cpp)
target_link_libraries(lufia_spc PRIVATE akseq_core)
target_compile_options(lufia_spc PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(lufia_spc PRIVATE
  "AKSEQ_LUFIA1_DIR=\"${CMAKE_SOURCE_DIR}/Lufia1SNES\""
  "AKSEQ_LUFIA2_DIR=\"${CMAKE_SOURCE_DIR}/Lufia2SNES\"")
add_test(NAME lufia_spc COMMAND lufia_spc)
set_tests_properties(lufia_spc PROPERTIES SKIP_RETURN_CODE 3)

add_executable(mmx2_spc mmx2_spc.cpp)
target_link_libraries(mmx2_spc PRIVATE akseq_core)
target_compile_options(mmx2_spc PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(mmx2_spc PRIVATE
  "AKSEQ_MMX2_DIR=\"${CMAKE_SOURCE_DIR}/MMX2SNES\"")
add_test(NAME mmx2_spc COMMAND mmx2_spc)
set_tests_properties(mmx2_spc PROPERTIES SKIP_RETURN_CODE 3)

# MEGA MAN X1 -- the same Capcom SNES "V3" engine at its earlier addresses (docs/238).
add_executable(mmx1_spc mmx1_spc.cpp)
target_link_libraries(mmx1_spc PRIVATE akseq_core)
target_compile_options(mmx1_spc PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(mmx1_spc PRIVATE
  "AKSEQ_MMX1_DIR=\"${CMAKE_SOURCE_DIR}/MMX1SNES\"")
add_test(NAME mmx1_spc COMMAND mmx1_spc)
set_tests_properties(mmx1_spc PROPERTIES SKIP_RETURN_CODE 3)

# KONAMI SNES V1-V6 (Contra III / Castlevania: Dracula X, docs/252).
add_executable(konami_spc konami_spc.cpp)
target_link_libraries(konami_spc PRIVATE akseq_core)
target_compile_options(konami_spc PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(konami_spc PRIVATE
  "AKSEQ_KONAMI_DIR=\"${CMAKE_SOURCE_DIR}/KonamiSNES\"")
add_test(NAME konami_spc COMMAND konami_spc)
set_tests_properties(konami_spc PROPERTIES SKIP_RETURN_CODE 3)

# SNESMOD (Impulse Tracker modules converted to S-DSP SPCs, docs/254).  Fixture-gated on the
# user's SNESMOD SPC corpus; the timer law and decoder checks run whenever it is present.
add_executable(snesmod_spc snesmod_spc.cpp)
target_link_libraries(snesmod_spc PRIVATE akseq_core)
target_compile_options(snesmod_spc PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(snesmod_spc PRIVATE
    "AKSEQ_SNESMOD_DIR=\"I:/music work/gen/boss\"")
add_test(NAME snesmod_spc COMMAND snesmod_spc)
set_tests_properties(snesmod_spc PROPERTIES SKIP_RETURN_CODE 3)

# KONAMI N-SPC (Super Castlevania IV / TMNT IV, docs/252).
add_executable(ninspc_konami ninspc_konami.cpp)
target_link_libraries(ninspc_konami PRIVATE akseq_core)
target_compile_options(ninspc_konami PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ninspc_konami PRIVATE
  "AKSEQ_KONAMI_DIR=\"${CMAKE_SOURCE_DIR}/KonamiSNES\"")
add_test(NAME ninspc_konami COMMAND ninspc_konami)
set_tests_properties(ninspc_konami PROPERTIES SKIP_RETURN_CODE 3)

# THE NEVERLAND EFFECT-LANE / TAB AUDIT GATE (2026-11-12, the user's "There are FF7 tabs in this driver
# too, crossfade? Sample Offset? ... some misfiring opcodes"): a Lufia document's `Event::opcode` is the
# Neverland driver's own byte, so short notes (0x80|note) and the F1/F2/F4/F6/F7 commands collided with
# the FF7 vocabulary. This pins the driver-aware derivation over the whole Lufia 1 + Lufia 2 corpus and the
# three synthetic pins, and the AKAO path's non-regression. SKIPs (exit 3) without the fixture folders.
add_executable(lufia_lanes_audit lufia_lanes_audit.cpp)
target_link_libraries(lufia_lanes_audit PRIVATE akseq_core)
target_compile_options(lufia_lanes_audit PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(lufia_lanes_audit PRIVATE
  "AKSEQ_LUFIA1_DIR=\"${CMAKE_SOURCE_DIR}/Lufia1SNES\""
  "AKSEQ_LUFIA2_DIR=\"${CMAKE_SOURCE_DIR}/Lufia2SNES\"")
add_test(NAME lufia_lanes_audit COMMAND lufia_lanes_audit)
set_tests_properties(lufia_lanes_audit PROPERTIES SKIP_RETURN_CODE 3)

# THE SUZUKI CORPUS AUDIT (the input-accuracy round's measurement instrument): per-mnemonic
# landings, early-stop causes, unroll/loop-end truncations and bridge drops over every fixture.
add_executable(suzuki_audit suzuki_audit.cpp)
target_link_libraries(suzuki_audit PRIVATE akseq_core)
target_compile_options(suzuki_audit PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(suzuki_audit PRIVATE
  "AKSEQ_SD3_DIR=\"${CMAKE_SOURCE_DIR}/SD3SNES\""
  "AKSEQ_SMRPG_DIR=\"${CMAKE_SOURCE_DIR}/SMRPGSNES\"")
add_test(NAME suzuki_audit COMMAND suzuki_audit)
set_tests_properties(suzuki_audit PROPERTIES SKIP_RETURN_CODE 3)

# THE SUZUKI HEADLESS RENDER PROBE: the whole input path (decode -> bank -> bridge -> Player)
# as a WAV, for the spcplay audio-oracle A/B. Fixture-gated like the gates above.
add_executable(suzuki_render_probe suzuki_render_probe.cpp)
target_link_libraries(suzuki_render_probe PRIVATE akseq_core)
target_compile_options(suzuki_render_probe PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(suzuki_render_probe PRIVATE
  "AKSEQ_SD3_DIR=\"${CMAKE_SOURCE_DIR}/SD3SNES\""
  "AKSEQ_SMRPG_DIR=\"${CMAKE_SOURCE_DIR}/SMRPGSNES\"")
add_test(NAME suzuki_render_probe COMMAND suzuki_render_probe ${CMAKE_BINARY_DIR}/render_out)
set_tests_properties(suzuki_render_probe PROPERTIES SKIP_RETURN_CODE 3)

# THE SUZUKI->IT SAMPLE CENSUS: the user's "only one sample outputting" — exports the same
# song from the BRIDGED model and the LANDED model and reports the sample count of each.
add_executable(suzuki_it_probe suzuki_it_probe.cpp)
target_link_libraries(suzuki_it_probe PRIVATE akseq_core)
target_compile_options(suzuki_it_probe PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(suzuki_it_probe PRIVATE
  "AKSEQ_SMRPG_DIR=\"${CMAKE_SOURCE_DIR}/SMRPGSNES\"")
add_test(NAME suzuki_it_probe COMMAND suzuki_it_probe)
set_tests_properties(suzuki_it_probe PROPERTIES SKIP_RETURN_CODE 3)

# THE FF5 INSTRUMENT / SAMPLE BANK. Answers the question the mapping modal rests on — how a `$EA`
# program number reaches a sample — and pins the three corrections this project made to its own
# reading of the FF5 bank: the directory's second field is a LOOP ADDRESS and not a length, the
# tables at $1A00/$1A80 index by the program number the driver stores unchanged as the SRCN, and a
# ROM sample loaded at two lengths is a byte PREFIX rather than a re-encode (so one cached decode
# per ROM sample is safe). Needs the FF5SNES fixtures, so it exits 3 and CTest reports SKIP without
# them — a skipped test is not a passing test (docs/04 4.5).
add_executable(ff5_bank ff5_bank.cpp)
target_link_libraries(ff5_bank PRIVATE akseq_core)
target_compile_options(ff5_bank PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff5_bank PRIVATE "AKSEQ_FF5_DIR=\"${CMAKE_SOURCE_DIR}/FF5SNES\"")
add_test(NAME ff5_bank COMMAND ff5_bank)
set_tests_properties(ff5_bank PROPERTIES SKIP_RETURN_CODE 3)

# EVERY CONVERTED COMMAND'S OPERAND WIDTH AGAINST THE TABLE THE DECODER WALKS BY. Two FF5 opcodes were once
# emitted one operand too wide and the whole suite stayed green: the stray byte became the next opcode, the track
# desynced from the first pitch slide onward, and the exported PSF was refused with UnknownOpcode. This check is at
# the OUTPUT level, after conversion, so a wrong width is caught however it was produced. Needs the fixtures.
add_executable(ff5_opcode_widths ff5_opcode_widths.cpp)
target_link_libraries(ff5_opcode_widths PRIVATE akseq_core)
target_compile_options(ff5_opcode_widths PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff5_opcode_widths PRIVATE "AKSEQ_FF5_DIR=\"${CMAKE_SOURCE_DIR}/FF5SNES\"")
add_test(NAME ff5_opcode_widths COMMAND ff5_opcode_widths)
set_tests_properties(ff5_opcode_widths PROPERTIES SKIP_RETURN_CODE 3)

# THE FF5 GM NUMBERS, READ BY THE APPLICATION'S OWN LOADER. `FF5SNES/instruments.json` carried -1 in
# every `gm_patch` until the round that filled them in, and a file of numbers is worth nothing if the
# reader does not read it -- this project already shipped a build where the GM fields showed -1
# because nothing loaded the file at all. So this test calls `loadInstrumentJson`, the same function
# ui/shell.cpp calls, and asserts what the model holds: the 40 named samples' numbers, the
# program-vs-percussion-note collisions (harp 46 is not Open Hi-Hat; flute 73 is not Short Guiro),
# and that the 358 stub entries are markers WITHOUT the drum flag. Fixture-gated: FF5SNES/ is not
# committed, so it exits 3 and CTest reports SKIP without the file.
add_executable(ff5_gm_json ff5_gm_json.cpp)
target_link_libraries(ff5_gm_json PRIVATE akseq_core)
target_compile_options(ff5_gm_json PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff5_gm_json PRIVATE "AKSEQ_FF5_DIR=\"${CMAKE_SOURCE_DIR}/FF5SNES\"")
add_test(NAME ff5_gm_json COMMAND ff5_gm_json)
set_tests_properties(ff5_gm_json PROPERTIES SKIP_RETURN_CODE 3)

# THE FF5 -> FF7 CONVERSION. The converter is what makes an FF5 song editable here, and until this
# existed it was verified only by a harness under `scratch/`, which is not in the build and so could
# not fail a gate. Asserts the properties that matter: the tick timeline is preserved EXACTLY (FF5's
# four extra lengths decompose rather than round), the result re-encodes, the held-note class $B4-$C2
# reaches the output as ties, and the two readings docs/44 leaves OPEN — the tie-vs-rest label and the
# $D6 interval scale — are REPORTED rather than presented as settled.
add_executable(ff5_convert ff5_convert.cpp)
target_link_libraries(ff5_convert PRIVATE akseq_core)
target_compile_options(ff5_convert PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff5_convert PRIVATE "AKSEQ_FF5_DIR=\"${CMAKE_SOURCE_DIR}/FF5SNES\"")
add_test(NAME ff5_convert COMMAND ff5_convert)
set_tests_properties(ff5_convert PROPERTIES SKIP_RETURN_CODE 3)

# The FF5 -> FF7 ADSR conversion tables. docs/46 section 5 measured them against Mesen 2 and the PSF SPU player,
# and the defect they replace was a RAW COPY that "inverts the musical envelope completely" -- so this pins the
# tables' PROPERTIES (attack ordering reversed, sustain level exact, every value inside its target field) rather
# than restating rows, and then checks a real song's emitted commands stay in range.
add_executable(ff5_adsr_conversion ff5_adsr_conversion.cpp)
target_link_libraries(ff5_adsr_conversion PRIVATE akseq_core)
target_compile_options(ff5_adsr_conversion PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff5_adsr_conversion PRIVATE "AKSEQ_FF5_DIR=\"${CMAKE_SOURCE_DIR}/FF5SNES\"")
# BUG #3: a song's channels are 16-bit offsets from the TRACK REGION (docs/49 section 3), so every channel a
# song declares must decode -- `105 Battle Theme` decoded two because six pointers sat below the region and
# `window + pointer` underflowed out of the song.
add_executable(ff6_channel_pointers ff6_channel_pointers.cpp)
target_link_libraries(ff6_channel_pointers PRIVATE akseq_core)
target_compile_options(ff6_channel_pointers PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME ff6_channel_pointers COMMAND ff6_channel_pointers)
set_tests_properties(ff6_channel_pointers PROPERTIES SKIP_RETURN_CODE 3)

# `$F5 LoopBreak` LEAVES ITS LOOP ON THE LOOP'S `count`-TH PASS. The old rule counted visits to the SITE,
# so it took the break on the first pass, skipped the music between the break and the `$E3`, and reached the
# track's `$F6` early -- which is the user's "sequences completely missing" and the shortening that the
# player then papered over by repeating the pass. The assertions are VGMTrans' own extraction of two songs,
# note for note, so this fails on the old walk.
add_executable(ff6_loop_break ff6_loop_break.cpp)
target_link_libraries(ff6_loop_break PRIVATE akseq_core)
target_compile_options(ff6_loop_break PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME ff6_loop_break COMMAND ff6_loop_break)
set_tests_properties(ff6_loop_break PROPERTIES SKIP_RETURN_CODE 3)

# BUG #1 (b): the corpus's loop structure -- every LoopStart closed, and a track whose own cycle is shorter
# than the song's repeating with 0xC9 LoopUntil.
add_executable(ff6_loop_structure ff6_loop_structure.cpp)
target_link_libraries(ff6_loop_structure PRIVATE akseq_core)
target_compile_options(ff6_loop_structure PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME ff6_loop_structure COMMAND ff6_loop_structure)
set_tests_properties(ff6_loop_structure PROPERTIES SKIP_RETURN_CODE 3)

# BUG #1: a looping song must keep making music, in phase, after the wrap -- the old end-of-song guard read the
# monotonic played clock, which a wrap does not rewind, so the second pass was pure silence.
add_executable(ff6_loop_player ff6_loop_player.cpp)
target_link_libraries(ff6_loop_player PRIVATE akseq_core)
target_compile_options(ff6_loop_player PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME ff6_loop_player COMMAND ff6_loop_player)
set_tests_properties(ff6_loop_player PROPERTIES SKIP_RETURN_CODE 3)

# THE IMPORTED SONG'S LOOP POINTS, SHOWN AND NOT FOLLOWED (docs/175 WP-H). Every `$E2`/`$E3` bracket,
# `$F5 LoopBreak` volta, `$F6` movement jump and CT `$FA CpuControlledJumpV2` exit in an FF6/CT snapshot
# becomes a named `Sequence::marker` (the name is the source opcode, so the Markers tab lists every loop
# marker with its opcode), and `PlayerOptions::followSongLoops` decides whether playback follows the song's
# own loop -- FALSE for an import, so the whole song plays once PAST the loop point, TRUE is the game's own
# loop management. Fixtures: CTSNES/102 Chrono Trigger.spc (+ Looped) and FF6SNES/3.15 - Ending theme #2
# fixed for TSSF.spc, 315a/315b; exits 3 (SKIP) without them.
add_executable(loop_markers loop_markers.cpp)
target_link_libraries(loop_markers PRIVATE akseq_core)
target_compile_options(loop_markers PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(loop_markers PRIVATE
  "AKSEQ_CTSNES_DIR=\"${CMAKE_SOURCE_DIR}/CTSNES\""
  "AKSEQ_FF6_DIR=\"${CMAKE_SOURCE_DIR}/FF6SNES\"")
add_test(NAME loop_markers COMMAND loop_markers)
set_tests_properties(loop_markers PROPERTIES SKIP_RETURN_CODE 3)

# BUG #4: the FF6 vibrato law, calibrated against the cartridge on two songs -- the rate scale (kFf6LfoStepHz
# was 15.4x too low) and the depth mapping (every common depth went to a flat FF7 20, three times too shallow).
add_executable(ff6_lfo_audit ff6_lfo_audit.cpp)
target_link_libraries(ff6_lfo_audit PRIVATE akseq_core)
target_compile_options(ff6_lfo_audit PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_executable(ff6_vibrato_law ff6_vibrato_law.cpp)
target_link_libraries(ff6_vibrato_law PRIVATE akseq_core)
target_compile_options(ff6_vibrato_law PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME ff6_vibrato_law COMMAND ff6_vibrato_law)
set_tests_properties(ff6_vibrato_law PROPERTIES SKIP_RETURN_CODE 3)
add_test(NAME ff6_lfo_audit COMMAND ff6_lfo_audit)
set_tests_properties(ff6_lfo_audit PROPERTIES SKIP_RETURN_CODE 3)
# THE MEASURED-LAW GATE (docs/82 section 3.1). Every constant the 2026-10-19 cartridge measurement fixed
# is pinned here at its fixture value: f = 102.63/raw[1] and its operand sweep, the amplitude law at C4
# and its pitch-relativity, the delay-in-ticks law, the surviving tick/tempo expression, and the
# triangle/sine/square shape policy. Source: scratch/lfo/measurements_2026-10-19.md.
add_executable(ff6_lfo_measured_law ff6_lfo_measured_law.cpp)
target_link_libraries(ff6_lfo_measured_law PRIVATE akseq_core)
target_compile_options(ff6_lfo_measured_law PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME ff6_lfo_measured_law COMMAND ff6_lfo_measured_law)
set_tests_properties(ff6_lfo_measured_law PROPERTIES SKIP_RETURN_CODE 3)
# THE LFO SWEEP FIXTURES' OWN GATE (docs/82 section 3.1). Runs the generator against the FF6 base
# snapshot: every fixture must export onto the unmodified base, carry the exact $C9 operands its name
# claims, and have its driver cursors rewound onto the new song. Needs the fixture, so a missing base
# is SKIP (3), never a pass.
add_test(NAME snes_lfo_sweeps COMMAND snes_lfo_sweeps
         --base "${CMAKE_SOURCE_DIR}/FF6SNES/316 The Prelude.spc"
         --out "${CMAKE_BINARY_DIR}/lfo_sweeps")
set_tests_properties(snes_lfo_sweeps PROPERTIES SKIP_RETURN_CODE 3)

# BUG #6: a pan/volume effect must be stamped at the tick the cartridge writes it, BEFORE a note at that tick.
# The converter used to order same-tick items by ROM address, which put a `$C7 PanFade` after the note it
# precedes and stamped it at the note's end (`The Fierce Battle` track 5, tick 240 -> 246).
add_executable(ff6_effect_order ff6_effect_order.cpp)
target_link_libraries(ff6_effect_order PRIVATE akseq_core)
target_compile_options(ff6_effect_order PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME ff6_effect_order COMMAND ff6_effect_order)
set_tests_properties(ff6_effect_order PROPERTIES SKIP_RETURN_CODE 3)

# THE FF6 COUNTERPART OF THE ADSR WORK, for the user's own case: the cartridge's per-SLOT envelope (ARAM
# `$1A80 + 2*program`, read from the snapshots by tools/make_ff6_slot_map.py) must reach the sequence at each
# program change, converted through the same docs/46 tables. Kefka's pizz is program 32 and its SNES SR is $15.
add_executable(ff6_slot_adsr ff6_slot_adsr.cpp)
target_link_libraries(ff6_slot_adsr PRIVATE akseq_core)
target_compile_options(ff6_slot_adsr PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME ff6_slot_adsr COMMAND ff6_slot_adsr)
set_tests_properties(ff6_slot_adsr PROPERTIES SKIP_RETURN_CODE 3)

# THE USER'S OTHER HALF OF THE ADSR REPORT: "the ADSR doesn't work" when a lone FF6 `.spc` is opened, while
# opening the FF6 ROM works. The `.spc` slot bank read the per-slot envelope page for CT ($1F80) and the V3
# fallback ($1AC0/$18C0) but NOT for FF6 ($1A80), so every FF6 note kept the neutral $FF/$E0 while the ROM
# route's converter applied the per-song table. This gate asserts the page and that table are the same data
# on all 77 fixtures, that every bank row carries the ROM route's converted pair, and that the Player's
# per-track ADSR fields change for Kefka's pizz. Fixture-backed: exits 3 (CTest SKIP) without FF6SNES/.
add_executable(ff6_spc_slot_envelopes ff6_spc_slot_envelopes.cpp)
target_link_libraries(ff6_spc_slot_envelopes PRIVATE akseq_core)
target_compile_options(ff6_spc_slot_envelopes PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff6_spc_slot_envelopes PRIVATE "AKSEQ_FF6_DIR=\"${CMAKE_SOURCE_DIR}/FF6SNES\"")
add_test(NAME ff6_spc_slot_envelopes COMMAND ff6_spc_slot_envelopes)
set_tests_properties(ff6_spc_slot_envelopes PROPERTIES SKIP_RETURN_CODE 3)

# WP-B (docs/175): the track list's sample names must be the library rows the snapshot's OWN directory
# loads. Measured on the pre-fix tree: the title join took the FF5 table first, so 9 of the 166 FF6
# fixtures carried the wrong game's names (106 Fanfare / 124 / 303 / 316 ...), and 14 more had no usable
# title at all (999 Train has an EMPTY ID666 title, 216 uh is `"??"`, and the union captures
# 314b/314c, 315b, 3.15, 999 Strong Wind join no single ROM song title), so their lists fell back to the
# FF7 catalogue. This gate names the cited fixtures' expected ordinals and checks, corpus-wide, that
# every loaded row's name IS that row's library name (content-keyed from the DIR page). Fixture-backed:
# exits 3 (CTest SKIP) when FF6SNES/ is absent.
add_executable(ff6_name_join ff6_name_join.cpp)
target_link_libraries(ff6_name_join PRIVATE akseq_core)
target_compile_options(ff6_name_join PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff6_name_join PRIVATE "AKSEQ_FF6_DIR=\"${CMAKE_SOURCE_DIR}/FF6SNES\"")
add_test(NAME ff6_name_join COMMAND ff6_name_join)
set_tests_properties(ff6_name_join PROPERTIES SKIP_RETURN_CODE 3)

# THE USER'S "the samples don't load correctly" HALF (2026-10-25): a lone FF5/FF6 `.spc` whose music samples sit
# behind a gap in ARAM built a slot bank holding ONLY the eight resident SFX slots, because the extractor took
# the single longest packed BRR chain. `program % articulationCount()` then played the wrong sample with no
# error (10/68 FF5 and 22/84 FF6 fixtures measured; FF5 "Pirates Ahoy!" and FF6 "The Phantom Forest" are the
# named cases). This gate recomputes each snapshot's valid DIR slots independently and asserts EVERY one resolves
# to its own row, and that no bank is the 8-row resident-only one. Fixture-backed: exits 3 (CTest SKIP) with no
# fixture directories.
add_executable(spc_slot_bank_completeness spc_slot_bank_completeness.cpp)
target_link_libraries(spc_slot_bank_completeness PRIVATE akseq_core)
target_compile_options(spc_slot_bank_completeness PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(spc_slot_bank_completeness PRIVATE
    "AKSEQ_FF5_DIR=\"${CMAKE_SOURCE_DIR}/FF5SNES\""
    "AKSEQ_FF6_DIR=\"${CMAKE_SOURCE_DIR}/FF6SNES\""
    "AKSEQ_CT_DIR=\"${CMAKE_SOURCE_DIR}/CTSNES\"")
add_test(NAME spc_slot_bank_completeness COMMAND spc_slot_bank_completeness)
set_tests_properties(spc_slot_bank_completeness PROPERTIES SKIP_RETURN_CODE 3)

add_test(NAME ff5_adsr_conversion COMMAND ff5_adsr_conversion)
set_tests_properties(ff5_adsr_conversion PROPERTIES SKIP_RETURN_CODE 3)

# THE FF5 ROM PATH. Opening an FF5 ROM is a deliverable and was verified only by a scratch/ harness, which
# cannot fail a gate. Most of the risk lives in the GENERATED table, so those checks run fixture-free and
# catch a stale or malformed table anywhere; only the decode checks need the ROM, and without it the test
# still runs the table assertions before reporting SKIP.
add_executable(ff5_rom ff5_rom.cpp)
target_link_libraries(ff5_rom PRIVATE akseq_core)
target_compile_options(ff5_rom PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff5_rom PRIVATE "AKSEQ_FF5_DIR=\"${CMAKE_SOURCE_DIR}/FF5SNES\"")
add_test(NAME ff5_rom COMMAND ff5_rom)
set_tests_properties(ff5_rom PROPERTIES SKIP_RETURN_CODE 3)

# THE IMPORT-DRIVER REGISTRY. FF4 and FF5 were two parallel paths with differently-named entry points, and
# the divergence produced real defects -- an FF5 ROM labelled an FF4 one, a mapping join wrong in five ways,
# a tempo law whose writer was not the reader's inverse. The schema makes them one path; this test is what
# holds it, and its most important assertions are the NEGATIVE ones: each probe must REFUSE the other game's
# image, because `akaoSnesDriverForRom` returns the first claim and a wrong claim would decode songs through
# the wrong codec.
add_executable(snes_import_driver snes_import_driver.cpp)
target_link_libraries(snes_import_driver PRIVATE akseq_core)
target_compile_options(snes_import_driver PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(snes_import_driver PRIVATE
    "AKSEQ_FF5_DIR=\"${CMAKE_SOURCE_DIR}/FF5SNES\""
    "AKSEQ_FF4_DIR=\"${CMAKE_SOURCE_DIR}/FF4SNES\""
    "AKSEQ_FF6_DIR=\"${CMAKE_SOURCE_DIR}/FF6SNES\"")
add_test(NAME snes_import_driver COMMAND snes_import_driver)
# THE WORKING DIRECTORY IS PART OF THE TEST, because a driver's `nameForRow` reads its names from a RELATIVE
# path -- `FF5SNES/instruments.json` -- exactly as the rest of the application does. Under `ctest` the
# process starts in the build directory, so the joins resolve to nothing and the name checks fail on a
# correct build. Verified: the same binary passes from the source root and failed from `build-ui`, which is
# how this was found rather than assumed.
set_tests_properties(snes_import_driver PROPERTIES SKIP_RETURN_CODE 3
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

# THE SAMPLE BANK OF A GAME THIS BUILD HAS NO LIBRARY FOR. The user's report: "non-FF music does load ... but
# the samples don't import". The fix is a STRUCTURAL extractor (packed u16-length BRR records) plus a bank built
# one-instrument-per-sample, so the gate is mostly fixture-free: it writes a synthetic cartridge and a synthetic
# .spc whose contents it knows, then calibrates the same scan against FF4 (22 instruments), FF6 (63 per-song
# records, docs/49 section 2.1) and Chrono Trigger (62 records, the non-FF fixture). Needs the chip layer for
# the bank builder, so it is registered only when that is built.
if(NOT AKSEQ_NO_CHIP)
  add_executable(snes_auto_bank snes_auto_bank.cpp)
  target_link_libraries(snes_auto_bank PRIVATE akseq_core)
  target_compile_options(snes_auto_bank PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
  target_compile_definitions(snes_auto_bank PRIVATE
      "AKSEQ_FF4_DIR=\"${CMAKE_SOURCE_DIR}/FF4SNES\""
      "AKSEQ_FF5_DIR=\"${CMAKE_SOURCE_DIR}/FF5SNES\""
      "AKSEQ_FF6_DIR=\"${CMAKE_SOURCE_DIR}/FF6SNES\"")
  add_test(NAME snes_auto_bank COMMAND snes_auto_bank)
  set_tests_properties(snes_auto_bank PROPERTIES SKIP_RETURN_CODE 3)

  # DRIVER-STREAMED SAMPLES (docs/94 section 6D4): the user's noise-instrument ruling -- "we do it like we
  # did the pulse width modulation ... when it converts to Playstation we use the sample, fair trade?" The
  # measured answer is a generated table (12 Mesen-captured fixtures, every PLAYED slot static, one
  # genuinely animated payload: CT's resident PWM pulse), and the feature is the generic animator plus the
  # export trade. The table section is fixture-free; the bank/animation/export sections need the .spc
  # fixtures; the Player A/B needs the user's reference audio (wave/noise2.wav) and skips without it.
  add_executable(streamed_samples streamed_samples.cpp)
  target_link_libraries(streamed_samples PRIVATE akseq_core)
  target_compile_options(streamed_samples PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
  target_compile_definitions(streamed_samples PRIVATE
      "AKSEQ_FF6_DIR=\"${CMAKE_SOURCE_DIR}/FF6SNES\""
      "AKSEQ_FF5_DIR=\"${CMAKE_SOURCE_DIR}/FF5SNES\""
      "AKSEQ_CT_DIR=\"${CMAKE_SOURCE_DIR}/CTSNES\""
      "AKSEQ_WAVE_DIR=\"${CMAKE_SOURCE_DIR}/wave\"")
  add_test(NAME streamed_samples COMMAND streamed_samples)
  set_tests_properties(streamed_samples PROPERTIES SKIP_RETURN_CODE 3)

  # THE MULTI-ZONE STREAMED-NOISE INSTRUMENT (docs/172 section 6): the plan's three pitch zones over
  # the shared bright recording. Entirely synthetic (the baked bright constants are committed), so it
  # has no fixture guard: the install, the zone algebra, the export bake's slide split + branch-target
  # remap, and the IT note-sample keyboard fold.
  add_executable(noise_key_zones noise_key_zones.cpp)
  target_link_libraries(noise_key_zones PRIVATE akseq_core)
  target_compile_options(noise_key_zones PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
  add_test(NAME noise_key_zones COMMAND noise_key_zones)
endif()

# How many SOURCE samples a voice consumes per second for a given pitch register and output rate. This
# is the measurement the choir's octave question needs and that audio cannot give: a chain of known
# length ending in END+Mute, and the frame count until the voice stops. Fixture-free.
add_executable(spu_pitch_rate spu_pitch_rate.cpp)
target_link_libraries(spu_pitch_rate PRIVATE akseq_core)
target_link_libraries(spu_pitch_rate PRIVATE akseq_chip_test_support)
target_compile_options(spu_pitch_rate PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME spu_pitch_rate COMMAND spu_pitch_rate)
add_executable(instrument_names instrument_names.cpp)
target_link_libraries(instrument_names PRIVATE akseq_core)
target_compile_options(instrument_names PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME instrument_names COMMAND instrument_names)

foreach(tgt psf_robustness unit_checks akao_encode edit_undo edit_shift song_layout score_layout loc_catalog encoding settings)
  if(MSVC)
    target_compile_options(${tgt} PRIVATE /W4 /permissive-)
  else()
    target_compile_options(${tgt} PRIVATE -Wall -Wextra -Wpedantic)
  endif()
endforeach()

# Neither gate needs fixtures, so they run everywhere.
# (The second registration of psf_robustness as `robustness_psf_container` is gone: gate_psf_robustness
# already runs the same binary, and two names for one executable is the T-01 duplicate.)
add_test(NAME unit_known_answers COMMAND unit_checks)
add_test(NAME edit_undo COMMAND edit_undo)
add_test(NAME edit_shift COMMAND edit_shift)
add_test(NAME song_layout COMMAND song_layout)
add_test(NAME score_layout COMMAND score_layout)
add_test(NAME loc_catalog COMMAND loc_catalog)
add_test(NAME encoding COMMAND encoding)
add_test(NAME settings COMMAND settings)

# THE SIGNAL AUDIT, RUN BY CTEST INSTEAD OF BY HAND. `tools/signal_audit.py` finds signals that are
# declared and emitted but never connected — a feature that looks finished and does nothing, which no test
# of the view can see, because a test of the view exercises the view (docs/29). It was a deliberate manual
# step, which is how such a signal survives to a release.
#
# HONEST DESCRIPTION OF WHAT IT IS WORTH: the tool exits 0 whatever it finds, so this gate cannot fail on an
# unconnected signal; what it guarantees is that the audit RUNS on every ctest and its numbers land in
# Testing/Temporary/LastTest.log, where a fourth unconnected signal is visible. It fails (rather than
# skipping) when no Python interpreter can be found, because an audit that cannot run must not read green.
# See tests/signal_audit.cmake for the measurements and the reasoning.
include(signal_audit.cmake)

# THE MCP TRANSPORT GATE (docs/47 §6 phase 1 item 1). It drives the REAL dispatch path in process — the only
# way to reach the dispatcher on the GUI thread without a second process — round-trips
# initialize/tools/list/akseq_status, drives load -> play -> pause -> seek -> stop and asserts the transport
# ADVANCED, and asserts the server is inert without the flag.
#
# IT BUILDS THE REAL SHELL, from `AKSEQ_UI_SOURCES` rather than a copy of the file list, because the seam
# reads the real MainWindow's sequence, Playback and masks: a gate against a stub would test the transport
# and nothing about the application, which is the failure docs/47 §2.4 exists to avoid. One list, two
# consumers, so the gate cannot come to build a different shell than the one that ships.
#
# IT NEEDS Qt AND IT NEEDS A FIXTURE, and both are handled honestly rather than by weakening the check:
# without Qt the gate is not built at all, and without the fixture it exits 3, which ctest reports as SKIP —
# a skipped gate is never a passing gate (docs/04 §4.5).
#
# THE SOCKET HALF IS NOT HERE. `tools/akseq_mcp_probe.py` drives a real client over a real port (readiness
# line, HTTP framing, inertness by an actual connect) and is run by `tools/akseq_mcp_probe.ps1`. A ctest case
# that opened a port would depend on a free port and could collide with a developer's running app, which is
# the flakiness this project has been bitten by.
find_package(Qt6 QUIET COMPONENTS Core Gui Widgets Svg PrintSupport)
if(Qt6_FOUND AND TARGET akseq-qt AND DEFINED AKSEQ_UI_SOURCES_ABS)
  add_executable(gate_mcp_transport gate_mcp_transport.cpp ${AKSEQ_UI_SOURCES_ABS})
  # AUTOMOC FOR THIS TARGET, and it is required rather than tidy: the shell's classes declare Q_OBJECT, and
  # the generated `metaObject`/`qt_metacall`/signal bodies exist only if something runs moc. `ui/CMakeLists.txt`
  # turns AUTOMOC on for its own directory, which does NOT reach this target in a sibling directory — MEASURED
  # as 129 unresolved externals (`QMetaObject`, `qt_metacall`, `noteStartMoved`, ...). Set on the TARGET so it
  # cannot leak into the other test targets.
  set_target_properties(gate_mcp_transport PROPERTIES AUTOMOC ON)
  target_include_directories(gate_mcp_transport PRIVATE ${CMAKE_SOURCE_DIR}/ui)
  target_link_libraries(gate_mcp_transport PRIVATE akseq_core Qt6::Core Qt6::Gui Qt6::Widgets)
  # THE SAME SVG RESOURCES THE PRODUCT EMBEDS. The gate compiles the real shell sources, and a shell whose
  # icons came from one resource set in the app and another (or none) in the gate would be exactly the
  # "gate that measures a different program" this project forbids. Top-level lists, one definition.
  if(AKSEQ_BUNDLED_FONT_FILES)
    qt6_add_resources(gate_mcp_transport "akseq_bundled_fonts"
      PREFIX "/fonts"
      BASE "${AKSEQ_BUNDLED_FONT_DIR}"
      FILES ${AKSEQ_BUNDLED_FONT_FILES})
  endif()
  if(TARGET Qt6::Svg)
    target_link_libraries(gate_mcp_transport PRIVATE Qt6::Svg)
    target_compile_definitions(gate_mcp_transport PRIVATE AKSEQ_HAS_QT_SVG=1)
    if(AKSEQ_SVG_ICON_FILES)
      qt6_add_resources(gate_mcp_transport "akseq_svg_icons"
        PREFIX "/icons"
        BASE "${AKSEQ_SVG_ICON_DIR}"
        FILES ${AKSEQ_SVG_ICON_FILES})
    endif()
    if(EXISTS "${AKSEQ_SVG_BACKGROUND_FILES}")
      qt6_add_resources(gate_mcp_transport "akseq_svg_background"
        PREFIX "/background"
        BASE "${CMAKE_SOURCE_DIR}/ui"
        FILES ${AKSEQ_SVG_BACKGROUND_FILES})
    endif()
  endif()
  # THE SCORE VIEW'S PRINT BUTTON uses Qt6::PrintSupport. The gate compiles the real shell, so it needs the
  # same module and compile definition the product gets (see ui/CMakeLists.txt) or it links a different
  # program than the one that ships.
  if(TARGET Qt6::PrintSupport)
    target_link_libraries(gate_mcp_transport PRIVATE Qt6::PrintSupport)
    target_compile_definitions(gate_mcp_transport PRIVATE AKSEQ_HAS_PRINT_SUPPORT=1)
  endif()
  if(WIN32)
    target_link_libraries(gate_mcp_transport PRIVATE ws2_32)
  endif()
  if(TARGET akseq_audio)
    target_link_libraries(gate_mcp_transport PRIVATE akseq_audio)
    target_compile_definitions(gate_mcp_transport PRIVATE AKSEQ_HAS_AUDIO=1)
  endif()
  if(MSVC)
    target_compile_options(gate_mcp_transport PRIVATE /W4 /permissive- /utf-8 /bigobj)
  else()
    target_compile_options(gate_mcp_transport PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME gate_mcp_transport
           COMMAND gate_mcp_transport "${AKSEQ_FIXTURE_DIR}/101 The Prelude.minipsf")
  set_tests_properties(gate_mcp_transport PROPERTIES SKIP_RETURN_CODE 3)
  # THE SAME QT RUNTIME DEPLOY THE PRODUCT GETS. This target links Qt6::Gui and Qt6::Widgets and is run by
  # ctest, so without the DLLs beside it the gate depends on the caller's PATH exactly as the app did --
  # and a gate that only passes from a developer's shell is the failure this project has recorded before.
  akseq_deploy_qt_runtime(gate_mcp_transport)
else()
  message(STATUS "gate_mcp_transport: skipped (Qt or the shell's source list is unavailable)")
endif()

# THE MIDI IMPORT'S ADOPTION GATE (docs/153 §153.11h). The user's 2026-11-03 report — a MIDI imported after a
# PSF played nothing and the sequence screen showed the PSF again — is a SESSION-ADOPTION defect, so it needs
# the real shell and a real sample bank, not a core test: the core importer had already produced the right
# model (21 tracks, 1685 notes, the file's 58 markers) and only the Player and the views were wrong.
#
# It builds the REAL SHELL exactly as gate_mcp_transport does, for the same reason: the adoption reads and
# writes MainWindow/Playback state, so a stub would measure nothing that ships. The fixture supplies the FF7
# sample bank; without it the gate exits 3 (ctest SKIP), never a pass.
find_package(Qt6 QUIET COMPONENTS Core Gui Widgets Svg PrintSupport)
if(Qt6_FOUND AND TARGET akseq-qt AND DEFINED AKSEQ_UI_SOURCES_ABS)
  add_executable(gate_midi_import gate_midi_import.cpp ${AKSEQ_UI_SOURCES_ABS})
  # AUTOMOC is required for the same reason gate_mcp_transport needs it: the shell's Q_OBJECT classes only get
  # their meta-object bodies if moc runs for THIS target (ui/CMakeLists.txt's AUTOMOC does not reach a sibling
  # directory).
  set_target_properties(gate_midi_import PROPERTIES AUTOMOC ON)
  target_include_directories(gate_midi_import PRIVATE ${CMAKE_SOURCE_DIR}/ui)
  target_link_libraries(gate_midi_import PRIVATE akseq_core Qt6::Core Qt6::Gui Qt6::Widgets)
  if(AKSEQ_BUNDLED_FONT_FILES)
    qt6_add_resources(gate_midi_import "akseq_bundled_fonts"
      PREFIX "/fonts"
      BASE "${AKSEQ_BUNDLED_FONT_DIR}"
      FILES ${AKSEQ_BUNDLED_FONT_FILES})
  endif()
  if(TARGET Qt6::Svg)
    target_link_libraries(gate_midi_import PRIVATE Qt6::Svg)
    target_compile_definitions(gate_midi_import PRIVATE AKSEQ_HAS_QT_SVG=1)
    if(AKSEQ_SVG_ICON_FILES)
      qt6_add_resources(gate_midi_import "akseq_svg_icons"
        PREFIX "/icons"
        BASE "${AKSEQ_SVG_ICON_DIR}"
        FILES ${AKSEQ_SVG_ICON_FILES})
    endif()
    if(EXISTS "${AKSEQ_SVG_BACKGROUND_FILES}")
      qt6_add_resources(gate_midi_import "akseq_svg_background"
        PREFIX "/background"
        BASE "${CMAKE_SOURCE_DIR}/ui"
        FILES ${AKSEQ_SVG_BACKGROUND_FILES})
    endif()
  endif()
  if(TARGET Qt6::PrintSupport)
    target_link_libraries(gate_midi_import PRIVATE Qt6::PrintSupport)
    target_compile_definitions(gate_midi_import PRIVATE AKSEQ_HAS_PRINT_SUPPORT=1)
  endif()
  if(WIN32)
    target_link_libraries(gate_midi_import PRIVATE ws2_32)
  endif()
  if(TARGET akseq_audio)
    target_link_libraries(gate_midi_import PRIVATE akseq_audio)
    target_compile_definitions(gate_midi_import PRIVATE AKSEQ_HAS_AUDIO=1)
  endif()
  if(MSVC)
    target_compile_options(gate_midi_import PRIVATE /W4 /permissive- /utf-8 /bigobj)
  else()
    target_compile_options(gate_midi_import PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME gate_midi_import
           COMMAND gate_midi_import "${AKSEQ_FIXTURE_DIR}/101 The Prelude.minipsf")
  set_tests_properties(gate_midi_import PROPERTIES SKIP_RETURN_CODE 3)
  akseq_deploy_qt_runtime(gate_midi_import)
else()
  message(STATUS "gate_midi_import: skipped (Qt or the shell's source list is unavailable)")
endif()

# gate_song_info — the Song Info pane follows the OUTPUT driver (2026-11-07, the user's SMRPG -> FF7
# report): the chip/architecture badges come from the registry's chip law on the driver IN FORCE, a
# driver change refreshes the pane on every path (the Change modal, onDriverChange, AND the check
# seam's plugin branch), and the reverb card's BODY follows the family switch, not just its title.
# [A] is fixture-free; [B] needs an SMRPGSNES/ .spc and skips cleanly without one, so the test runs
# from the source directory like the ROM gates do.
if(Qt6_FOUND AND TARGET akseq-qt AND DEFINED AKSEQ_UI_SOURCES_ABS)
  add_executable(gate_song_info gate_song_info.cpp ${AKSEQ_UI_SOURCES_ABS})
  set_target_properties(gate_song_info PROPERTIES AUTOMOC ON)
  target_include_directories(gate_song_info PRIVATE ${CMAKE_SOURCE_DIR}/ui)
  target_link_libraries(gate_song_info PRIVATE akseq_core Qt6::Core Qt6::Gui Qt6::Widgets)
  if(TARGET Qt6::Svg)
    target_link_libraries(gate_song_info PRIVATE Qt6::Svg)
    target_compile_definitions(gate_song_info PRIVATE AKSEQ_HAS_QT_SVG=1)
    if(AKSEQ_SVG_ICON_FILES)
      qt6_add_resources(gate_song_info "akseq_svg_icons"
        PREFIX "/icons"
        BASE "${AKSEQ_SVG_ICON_DIR}"
        FILES ${AKSEQ_SVG_ICON_FILES})
    endif()
    if(EXISTS "${AKSEQ_SVG_BACKGROUND_FILES}")
      qt6_add_resources(gate_song_info "akseq_svg_background"
        PREFIX "/background"
        BASE "${CMAKE_SOURCE_DIR}/ui"
        FILES ${AKSEQ_SVG_BACKGROUND_FILES})
    endif()
  endif()
  if(TARGET Qt6::PrintSupport)
    target_link_libraries(gate_song_info PRIVATE Qt6::PrintSupport)
    target_compile_definitions(gate_song_info PRIVATE AKSEQ_HAS_PRINT_SUPPORT=1)
  endif()
  if(WIN32)
    target_link_libraries(gate_song_info PRIVATE ws2_32)
  endif()
  if(TARGET akseq_audio)
    target_link_libraries(gate_song_info PRIVATE akseq_audio)
    target_compile_definitions(gate_song_info PRIVATE AKSEQ_HAS_AUDIO=1)
  endif()
  if(MSVC)
    target_compile_options(gate_song_info PRIVATE /W4 /permissive- /utf-8 /bigobj)
  else()
    target_compile_options(gate_song_info PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME gate_song_info COMMAND gate_song_info WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
  set_tests_properties(gate_song_info PROPERTIES SKIP_RETURN_CODE 3)
  akseq_deploy_qt_runtime(gate_song_info)
else()
  message(STATUS "gate_song_info: skipped (Qt or the shell's source list is unavailable)")
endif()

# Gate G2 (docs/04 4.2): decode -> re-encode must be byte-identical for every song. Needs the
# user-supplied fixtures, so it exits 3 when they are absent and CTest reports SKIP. A skipped
# gate is never a passing gate (docs/04 4.5).
add_test(NAME gate_g2_akao_roundtrip COMMAND akao_encode)
set_tests_properties(gate_g2_akao_roundtrip PROPERTIES SKIP_RETURN_CODE 3)

# Decoder byte-coverage gate. Over the whole fixture set it asserts two things that must hold:
# every byte reachable through the format's control flow decodes to an opcode with an established
# meaning, and the modelled coverage does not regress below a floor.
#
# It deliberately does NOT assert the gap is zero. Measured: the single-path walk determines
# 230,618 of 292,788 reachable bytes (78.8%), because it follows one arm of each conditional
# branch and code reachable only via 0xEF/0xF0/0xF1 destinations is never visited. That is a known
# limitation, and the honest gate asserts a floor rather than weakening the assertion until it
# passes. Raising the floor is how closing the gap gets locked in.
#
# Needs the user-supplied fixtures, so it exits 3 and CTest reports SKIP when they are absent.
add_test(NAME gate_decoder_coverage
         COMMAND $<TARGET_FILE:psfinfo> --coverage-gate "${AKSEQ_FIXTURE_DIR}")
set_tests_properties(gate_decoder_coverage PROPERTIES SKIP_RETURN_CODE 3)

# ---------------------------------------------------------------------------
# SPU quality and hardware features (Gaussian interpolation, 48 kHz output and oversampling, the noise
# generator and pitch modulation). Fixture-free: synthetic ADPCM blocks and synthetic sound RAM only,
# so they run everywhere and cannot silently skip. They link akseq_chip directly — the chip layer is a
# standalone library with no dependency on the rest of the core — so they build even when the player
# or the application is mid-edit.
# ---------------------------------------------------------------------------
if(NOT AKSEQ_NO_CHIP)
  foreach(spu_test spu_gauss spu_rate spu_hardware)
    add_executable(${spu_test} ${spu_test}.cpp)
    target_link_libraries(${spu_test} PRIVATE akseq_chip)
    # test_harness.h is the chip layer's own test harness (core/src/chip/test_harness.h). It is a
    # PRIVATE include directory of akseq_chip, so it is added here explicitly rather than copied —
    # there is exactly one harness for the whole chip layer, and these tests are chip-layer tests.
    target_link_libraries(${spu_test} PRIVATE akseq_chip_test_support)
    target_compile_options(${spu_test} PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
    add_test(NAME ${spu_test} COMMAND ${spu_test})
  endforeach()

  # The end-to-end check drives the real Player, so it links akseq_core rather than the chip alone. It
  # exists because the pitch metrics in tests/playback_window.cpp count zero crossings, which cannot
  # distinguish "the audio is wrong" from "the metric is counting aliasing"; this one uses
  # autocorrelation and validates the estimator on known sines first.
  add_executable(spu_frontend spu_frontend.cpp)
  target_link_libraries(spu_frontend PRIVATE akseq_core)
  target_link_libraries(spu_frontend PRIVATE akseq_chip_test_support)
  target_compile_options(spu_frontend PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
  add_test(NAME spu_frontend COMMAND spu_frontend)

  # The AKAO vibrato rate OPERAND is a code, not a frequency. Only code 1 is anchored — on the user's
  # two reference recordings of a real PSF SPU player — and codes 2..10 are not derived, so the test
  # records that too, including the non-monotonic seam the fallback creates.
  add_executable(vibrato_rate vibrato_rate.cpp)
  target_link_libraries(vibrato_rate PRIVATE akseq_core)
  target_link_libraries(vibrato_rate PRIVATE akseq_chip_test_support)
  target_compile_options(vibrato_rate PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
  add_test(NAME vibrato_rate COMMAND vibrato_rate)

  # The vibrato DELAY is counted from each note's key-on, not from the 0xB4's own frame, and a slur
  # keeps the LFO running. Measured against the user's recording of a real PSF SPU player; the header
  # of the file carries the table and says what it does NOT catch.
  add_executable(vibrato_note_delay vibrato_note_delay.cpp)
  target_link_libraries(vibrato_note_delay PRIVATE akseq_core)
  target_link_libraries(vibrato_note_delay PRIVATE akseq_chip_test_support)
  target_compile_options(vibrato_note_delay PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
  add_test(NAME vibrato_note_delay COMMAND vibrato_note_delay)

  # An ADSR register write must reach a SOUNDING note (2026-10-27: the Quiet Beach slot-2 ADSR, whose
  # sustain-rate command arrives 12 ticks after the note-on). Before the fix the edit was stored and only
  # applied at the next note-on, so the note held on the neutral envelope. The test asserts the level decays
  # after the edit and does not reset/retrigger.
  add_executable(adsr_sounding_note adsr_sounding_note.cpp)
  target_link_libraries(adsr_sounding_note PRIVATE akseq_core)
  target_link_libraries(adsr_sounding_note PRIVATE akseq_chip_test_support)
  target_compile_options(adsr_sounding_note PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
  add_test(NAME adsr_sounding_note COMMAND adsr_sounding_note)

  # Pause and resume: the app rings out for 3 s (which ADVANCES the render) and then seeks back to the
  # pause tick. This drives that exact sequence on the real Player and pins the position and the rate.
  add_executable(pause_resume pause_resume.cpp)
  target_link_libraries(pause_resume PRIVATE akseq_core)
  target_link_libraries(pause_resume PRIVATE akseq_chip_test_support)
  target_compile_options(pause_resume PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
  add_test(NAME pause_resume COMMAND pause_resume)

  # The reverb bypass used to be read once per render() call, so a song's own 0xC2 inside the call
  # re-enabled the reverb and the bypass did nothing. Rendered BOTH ways - one call and 512-frame
  # chunks - because the audit's first probe used a single call and drew the wrong conclusion from it.
  add_executable(reverb_bypass reverb_bypass.cpp)
  target_link_libraries(reverb_bypass PRIVATE akseq_core)
  target_link_libraries(reverb_bypass PRIVATE akseq_chip_test_support)
  target_compile_options(reverb_bypass PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
  add_test(NAME reverb_bypass COMMAND reverb_bypass)

  # Mute/solo: what a mask does to a note that is ALREADY sounding. The app's mask and hit-test are
  # verified elsewhere; this measures the player half, where the mask is consulted per NoteOn cue.
  add_executable(mute_solo mute_solo.cpp)
  target_link_libraries(mute_solo PRIVATE akseq_core)
  target_link_libraries(mute_solo PRIVATE akseq_chip_test_support)
  target_compile_options(mute_solo PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
  add_test(NAME mute_solo COMMAND mute_solo)

  # The 0xF4 overlay voice: a track that sounds on TWO chip voices. 104 Anxious Heart is the only song in
  # the FF7 set that uses the opcode, on five string tracks (docs/21, docs/22 item 2.1). This covers the
  # allocation policy and the 24-voice budget; it does NOT cover the second voice SOUNDING, which needs a
  # bank carrying two articulations with real sample data - see the file's own header before reading a
  # green run as proof that the strip lights up.
  add_executable(overlay_voice overlay_voice.cpp)
  target_link_libraries(overlay_voice PRIVATE akseq_core)
  target_compile_options(overlay_voice PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
  add_test(NAME overlay_voice COMMAND overlay_voice)

  # THE 0xF8 ALTERNATE VOICE: alternating successive notes between primary and alternate voices
  # so release tails can ring out without note-stealing cuts. Tifa's Theme Track 0 (flute).
  add_executable(alternate_voice alternate_voice.cpp)
  target_link_libraries(alternate_voice PRIVATE akseq_core)
  target_compile_options(alternate_voice PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
  add_test(NAME alternate_voice COMMAND alternate_voice)

  # WHAT END-WITHOUT-REPEAT DOES TO A VOICE, on the real One-Winged Angel bank: the flag census over the
  # bytes the Player uploads, and the same articulation driven through the production voice pipeline so
  # the looped swell (art 42, END flag 0x03) is still sounding after its loop has wrapped while the
  # one-shot (art 53, END flag 0x01) is muted. It exists because a census taken 0xDF000 bytes early
  # (image +0x1010 is the SPU destination, not the section) reported END 3351 / START 3020 / "art 42
  # muted at block 0". Needs the fixtures, so it exits 3 and CTest reports SKIP when they are absent.
  add_executable(spu_loop_flags spu_loop_flags.cpp)
  target_link_libraries(spu_loop_flags PRIVATE akseq_core)
  target_link_libraries(spu_loop_flags PRIVATE akseq_chip_test_support)
  target_compile_definitions(spu_loop_flags PRIVATE "AKSEQ_FIXTURE_DIR=\"${AKSEQ_FIXTURE_DIR}\"")
  target_compile_options(spu_loop_flags PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
  add_test(NAME spu_loop_flags COMMAND spu_loop_flags)
  set_tests_properties(spu_loop_flags PROPERTIES SKIP_RETURN_CODE 3)
endif()

add_executable(test_akao_snes test_akao_snes.cpp)
target_link_libraries(test_akao_snes PRIVATE akseq_core)
target_compile_options(test_akao_snes PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME test_akao_snes COMMAND test_akao_snes)
# The FF4 .spc acceptance exits 3 ("NOT RUN") when the gitignored fixtures are absent; ctest must report
# that as a SKIP, not a FAILURE (docs/04 4.5 - the same law ff6_slur_windows and ff5_slot_map follow).
set_tests_properties(test_akao_snes PROPERTIES SKIP_RETURN_CODE 3)

# The Final Fantasy (NES, 1987) music decoder (docs/36). Fixture-free: the driver's own tables
# are verbatim constants asserted against the document, and every stream in the walk tests is
# assembled inside the test, so it runs on any machine.
add_executable(nes_ff1 nes_ff1.cpp)
target_link_libraries(nes_ff1 PRIVATE akseq_core)
target_compile_options(nes_ff1 PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME nes_ff1 COMMAND nes_ff1)

# The Final Fantasy II (NES, 1988) music decoder (docs/37). Fixture-free for the same reason:
# Quantam's envelope dumps and the Main Theme's loop shape are rebuilt inside the test.
add_executable(nes_ff2 nes_ff2.cpp)
target_link_libraries(nes_ff2 PRIVATE akseq_core)
target_compile_options(nes_ff2 PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME nes_ff2 COMMAND nes_ff2)

# The Final Fantasy III (NES, 1990) music decoder (docs/38). Fixture-free like its siblings.
add_executable(nes_ff3 nes_ff3.cpp)
target_link_libraries(nes_ff3 PRIVATE akseq_core)
target_compile_options(nes_ff3 PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME nes_ff3 COMMAND nes_ff3)

# The NES (2A03) sample-bank synthesis: the waveform laws, the tuning gate and the synthesized kick
# (docs/40 Phase 2, docs/39 §3.1 and §5). Fixture-free.
add_executable(nes_bank nes_bank.cpp)
target_link_libraries(nes_bank PRIVATE akseq_core)
target_compile_options(nes_bank PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME nes_bank COMMAND nes_bank)

# The NES import's driver registry (docs/40 Phase 1): where FF1/FF2/FF3's tables live in the ROMs,
# cross-checked against the decoders' own accessors and the documents' quoted file offsets.
add_executable(nes_drivers nes_drivers.cpp)
target_link_libraries(nes_drivers PRIVATE akseq_core)
target_compile_options(nes_drivers PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME nes_drivers COMMAND nes_drivers)

# FF1 landing in the document model (docs/40 §3's hub commitment): loops as edges, master ticks,
# source bytes preserved, and the tally. Fixture-free.
add_executable(nes_hub nes_hub.cpp)
target_link_libraries(nes_hub PRIVATE akseq_core)
target_compile_options(nes_hub PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME nes_hub COMMAND nes_hub)

# The model -> target codec: an imported NES sequence becomes the AKAO byte stream the existing
# player reads (docs/40 §3, docs/39 §6.3/§7). Fixture-free.
add_executable(nes_to_akao nes_to_akao.cpp)
target_link_libraries(nes_to_akao PRIVATE akseq_core)
target_compile_options(nes_to_akao PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME nes_to_akao COMMAND nes_to_akao)

# DIAGNOSTIC, not a test and not registered with ctest: prints the NES bank the importer builds,
# record by record, so an export's articulation table can be compared against the bank that produced
# it. Built on demand (ninja -C build-nes nes_export_diag).
add_executable(nes_export_diag nes_export_diag.cpp)
target_link_libraries(nes_export_diag PRIVATE akseq_core)
target_compile_options(nes_export_diag PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)

# THE VOLUME MACRO THROUGH THE EXPORT AND BACK. Decodes a real FF1/FF2/FF3 song, lays the model out,
# encodes it with the exact function `--export-psf` calls, decodes the bytes again and compares the
# expression trajectory the DRIVER will produce against the model's, tick by tick. This is the
# measurement behind the user's "I expect the PSF output conversion in FF7's driver to sound near
# identical ... we need to spend extra time and care on the volume macros". The ROMs are fixtures (D9)
# and are never committed, so the test SKIPS without them rather than passing on nothing.
add_executable(nes_volume nes_volume.cpp)
target_link_libraries(nes_volume PRIVATE akseq_core)
target_compile_options(nes_volume PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
# THE ROMS LIVE IN THE SOURCE TREE, not beside the build, so the directory is compiled in rather than
# guessed from the working directory - otherwise `ctest` runs from `build-ui` and the test silently
# SKIPS, which is a green result that measured nothing.
target_compile_definitions(nes_volume PRIVATE "AKSEQ_NES_DIR=\"${CMAKE_SOURCE_DIR}/FF123NES\"")
add_test(NAME nes_volume COMMAND nes_volume)
set_tests_properties(nes_volume PROPERTIES SKIP_RETURN_CODE 3)

# TRILLS AND PULSE VOICES, model against export. Every note of every FF1/2/3 song is matched to the note
# the encoder's own bytes decode back to, so a lost, merged or displaced fast note is a number rather
# than an impression; and every program the import emits must be a voice's own number (16 * voice), the
# key the mapper and the FF123 default transpose table are addressed by. Fixtures only (D9), so it
# SKIPS without the ROMs. This is the measurement behind "things like trills (really fast notes) and
# pulse settings are correct, I'm hearing a couple instances where they are not".
add_executable(nes_notes nes_notes.cpp)
target_link_libraries(nes_notes PRIVATE akseq_core)
target_compile_options(nes_notes PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(nes_notes PRIVATE "AKSEQ_NES_DIR=\"${CMAKE_SOURCE_DIR}/FF123NES\"")
add_test(NAME nes_notes COMMAND nes_notes)
set_tests_properties(nes_notes PROPERTIES SKIP_RETURN_CODE 3)

# THE VOLUME AUDIT (docs/67): measure, compare, report. It asserts nothing - every number in it is a
# measurement to be read, and a threshold invented for a CI machine would be a number nobody can defend -
# but it is registered with CTest so the exact command in docs/67 runs the binary the next round builds.
add_executable(nes_volume_audit nes_volume_audit.cpp)
target_link_libraries(nes_volume_audit PRIVATE akseq_core)
target_compile_options(nes_volume_audit PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(nes_volume_audit PRIVATE "AKSEQ_NES_DIR=\"${CMAKE_SOURCE_DIR}/FF123NES\"")
# AUDIT 04 T-04: this was registered as `add_test(nes_volume_audit COMMAND nes_volume_audit --scale)`,
# but the binary is a DIAGNOSTIC: it prints an audit and asserts nothing, so the test could never fail and
# its green tick meant nothing. It stays as a target for humans; it is no longer a ctest.


# DIAGNOSTIC, not a test: one FF3 song, every fact a fix round needs - the hub's and the conversion's
# tallies, each track's program / vibrato arms / pitch slides / expression writes / loop bytes, and (with
# --adsr) the fitted articulation ADSR and its measured miss. Built on demand:
#   ninja -C build-ui nes_ff3_diag
#   build-ui/tests/nes_ff3_diag.exe 4 --tracks --adsr
add_executable(nes_ff3_diag nes_ff3_diag.cpp)
target_link_libraries(nes_ff3_diag PRIVATE akseq_core)
target_compile_options(nes_ff3_diag PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(nes_ff3_diag PRIVATE "AKSEQ_NES_DIR=\"${CMAKE_SOURCE_DIR}/FF123NES\"")

# FF3's ONSET GRACE NOTES (the 1-tick notes and the 2-tick runs a phrase slurs out of - "Elia, the
# Maiden of Water" opens notes with them) must survive all three stages: the walk, the hub the app
# plays, and the AKAO target. No-argument run is the gate; `--dump <song> <track> [from to]` and
# `--census <song>` print the three stages for a fix round. The ROM is a fixture and is never
# committed, so a missing file SKIPS (exit 3).
add_executable(nes_ff3_grace nes_ff3_grace.cpp)
target_link_libraries(nes_ff3_grace PRIVATE akseq_core)
target_compile_options(nes_ff3_grace PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(nes_ff3_grace PRIVATE "AKSEQ_NES_DIR=\"${CMAKE_SOURCE_DIR}/FF123NES\"")
add_test(NAME nes_ff3_grace COMMAND nes_ff3_grace)
set_tests_properties(nes_ff3_grace PROPERTIES SKIP_RETURN_CODE 3)

# FF3's SONG NAMES are an assignment - the ROM stores none - and 22 of the 65 rows were named from a
# PLAYLIST. The gate pins the keyed source's 65 header and channel addresses against the ROM's own
# pointer tables, checks that the product decode lands the channels those headers name (the kick on
# four tracks, identical music on every shared stream), and pins the 23 corrected rows by literal
# string. `--facts` prints the evidence table. The ROM is a fixture and is never committed, so a
# missing file SKIPS the ROM half (exit 3).
add_executable(nes_song_names nes_song_names.cpp)
target_link_libraries(nes_song_names PRIVATE akseq_core)
target_compile_options(nes_song_names PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(nes_song_names PRIVATE "AKSEQ_NES_DIR=\"${CMAKE_SOURCE_DIR}/FF123NES\"")
add_test(NAME nes_song_names COMMAND nes_song_names)
set_tests_properties(nes_song_names PROPERTIES SKIP_RETURN_CODE 3)

# DIAGNOSTIC, not a test: the full 39-voice bank the exporter splices, with the key whose driver pitch is
# unity per articulation - the measurement behind the noise rate and the kick pitch.
add_executable(nes_noise_diag nes_noise_diag.cpp)
target_link_libraries(nes_noise_diag PRIVATE akseq_core)
target_compile_options(nes_noise_diag PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)

# DIAGNOSTIC: the FF3 volume envelopes' per-frame trajectories, for the "envelopes are too fast" report.
add_executable(nes_env_diag nes_env_diag.cpp)
target_link_libraries(nes_env_diag PRIVATE akseq_core)
target_compile_options(nes_env_diag PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)

# DIAGNOSTIC, not a test: every song of the three real NES ROMs, counted for pitch slides - the FF3 `$F8`
# sweep commands, the hub's landed `PitchSlide` events and the codec's emitted `0xA4`s. The ROMs are
# copyrighted fixtures and are never committed, so the paths are arguments and a missing file SKIPS that
# game (docs/56). Built on demand (ninja -C build-nes nes_slide_diag).
add_executable(nes_slide_diag nes_slide_diag.cpp)
target_link_libraries(nes_slide_diag PRIVATE akseq_core)
target_compile_options(nes_slide_diag PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)

# DIAGNOSTIC, not a test: every melodic note of the three real NES ROMs that sits ABOVE the register
# reach of the synthesized bank — the measurement behind the octave-up sample variants and the baked
# program changes. The ROMs are copyrighted fixtures and are never committed, so a missing path SKIPS
# that game (docs/56's convention). Built on demand (ninja -C build-ui nes_high_diag).
add_executable(nes_high_diag nes_high_diag.cpp)
target_link_libraries(nes_high_diag PRIVATE akseq_core)
target_compile_options(nes_high_diag PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)

# `0xA4` IS A DELTA. docs/21 17.1 measures the driver accumulating its operand (the `318` siren's
# `+7 +5 -4` lands on +7.00, +12.00, +8.00 semitones) and a note-on clearing it, so the player must
# accumulate and the NES codec must emit differences. Fixture-free: both streams are built in the test.
add_executable(pitch_slide_semantics pitch_slide_semantics.cpp)
target_link_libraries(pitch_slide_semantics PRIVATE akseq_core)
target_compile_options(pitch_slide_semantics PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME pitch_slide_semantics COMMAND pitch_slide_semantics)

# The iNES reader: which Final Fantasy a ROM is, and one song decoded out of it.
add_executable(nes_rom nes_rom.cpp)
target_link_libraries(nes_rom PRIVATE akseq_core)
target_compile_options(nes_rom PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME nes_rom COMMAND nes_rom)

# THE OPCODE-WIDTH GATE. The FF6 converter emitted THIRTEEN wrong FF7 opcodes out of twenty-three, two of
# them wrong by OPERAND WIDTH -- and a width error desyncs every event after it in the track, because the
# decoder consumes operands by the table's widths. All thirteen passed the full suite, the PSF oracle's
# `akaoDetected` check and playback; what caught them was comparing against the table by hand. This test
# makes that comparison permanent: every opcode the FF6 conversion emits must be one the table knows, with
# exactly the operand width the table gives it. Needs the ROM, so it exits 3 and CTest SKIPs.
add_executable(ff6_opcode_widths ff6_opcode_widths.cpp)
target_link_libraries(ff6_opcode_widths PRIVATE akseq_core)
target_compile_options(ff6_opcode_widths PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff6_opcode_widths PRIVATE "AKSEQ_FF6_DIR=\"${CMAKE_SOURCE_DIR}/FF6SNES\"")
add_test(NAME ff6_opcode_widths COMMAND ff6_opcode_widths)
set_tests_properties(ff6_opcode_widths PROPERTIES SKIP_RETURN_CODE 3)

# THE TWO FF6 REPORTS OF 2026-10-14, PINNED AT THE LEVEL THE USER HEARD THEM.
#   1. "why Gau's theme in FF6's samples are completely out of tune" -- the bank gave all 71 articulations
#      unity key 72 while the cartridge pitches each instrument from its own ARAM `$1A00` word; "118 Gau"'s
#      seven instruments span THIRTEEN semitones (75, 71, 63, 76, 69, 76, 69), so `nguit2` played 9 semitones
#      sharp and `cello` 3 flat. The gate asserts the bank's tuning equals the cartridge's own word through the
#      driver's own law, for the song AND for all 71 rows, and compares our pitch register against the
#      cartridge's pitch-table formula rather than against our own table -- so the flat-72 bank AND a bank
#      built on the wrong base key both fail.
#   2. "the volume fade outs with the nylon guitar ... are being missed" -- `$C5 (fadeLength, target)` was
#      emitted to FF7's `0xA9` as `(target, length)`, so `$C5 (C0, 00)` (fade to silence over 192 ticks)
#      became `0xA9 {00, C0}`: length 0, target 64 -- a no-op. Every fade-OUT in the game was inaudible. The
#      gate compares the source's fade multisets against the emitted ones on all 77 songs, and fails on any
#      emitted fade with a zero length, which is that defect's signature.
# Needs the ROM, so it exits 3 and CTest reports SKIP without it.
add_executable(ff6_tuning ff6_tuning.cpp)
target_link_libraries(ff6_tuning PRIVATE akseq_core)
target_compile_options(ff6_tuning PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff6_tuning PRIVATE "AKSEQ_FF6_DIR=\"${CMAKE_SOURCE_DIR}/FF6SNES\"")
add_test(NAME ff6_tuning COMMAND ff6_tuning)
set_tests_properties(ff6_tuning PROPERTIES SKIP_RETURN_CODE 3)

# THE EXACT FF6 LOOP, ON THE BUILT BANK. The user's loop report -- the loop "starts before an actual original
# loop point" and "on an odd part of the waveform", and the strings "clicking when they play" -- is answered
# here STRUCTURALLY rather than with another seam statistic, because the project's seam statistic called the
# old flute loop clean (0.22x) while a listener could see it clicking. It asserts, per row: both ends of the
# loop on the PSX's 28-sample grid; no material dropped (`storedSamples/storedRate == sourceSamples/32000`);
# the bank's stored rate, loop offset and length EQUAL a `planExactLoop` re-run from the ROM; the flute's exact
# 1344-byte / 76-block / 7-copy geometry; the strings row is ONE source body at the cartridge's own loop start,
# stored at 56000 Hz (the period-menu variant that spliced it on a 50-sample "period" measured 6.1x the body's
# own step at 52.6% of peak and is what the user heard); and finally the flute rendered through the REAL SPU
# voice, where the wrap step must be the step the cartridge's own loop makes at the same join -- the one
# quantity a phase slip moves and an amplitude threshold cannot see. Needs the ROM, so it exits 3 and CTest
# reports SKIP without it.
add_executable(ff6_loops ff6_loops.cpp)
target_link_libraries(ff6_loops PRIVATE akseq_core)
target_compile_options(ff6_loops PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff6_loops PRIVATE "AKSEQ_FF6_DIR=\"${CMAKE_SOURCE_DIR}/FF6SNES\"")
add_test(NAME ff6_loops COMMAND ff6_loops)
set_tests_properties(ff6_loops PROPERTIES SKIP_RETURN_CODE 3)

# THE SCOPE OF WHAT A ROM IMPORT BUILDS, AND THE QUALITY OF THE LOOPS IN IT. The user's report was that
# "imported roms are only importing sample libraries from the songs that are opened, and NOT for the entire
# game" -- measured before the fix, FF5's bank held 9-15 articulations against a 40-row library while FF6's
# held all 71 for every song, so the FF5 half was real and the FF6 half was not. And "sample loops are
# clicking" -- measured as the wrap step of the bank's own decoded PCM against the waveform's own median
# step: 10 of 28 FF5 looped articulations and 21 of 44 FF6 ones were at or above 4x, against 2 of 25 and 3 of
# 43 on the CARTRIDGE's own BRR over the same rows. This gate pins both, per song and against the cartridge:
# every song's bank must hold the whole library's bytes and at least the library's row count (a slot with a
# different tuning appends a COPY, which shares bytes -- hence two assertions, not one), and the bank may add
# at most four clicking loops over what the source material already has. Reverting the whole-library change
# fails the first (9-15 rows); reverting the seam fix fails the second (10 vs a bound of 6). Needs the ROMs,
# so it exits 3 and CTest reports SKIP without them -- a skipped check is not a passing one.
add_executable(snes_library_scope snes_library_scope.cpp)
target_link_libraries(snes_library_scope PRIVATE akseq_core)
target_compile_options(snes_library_scope PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(snes_library_scope PRIVATE
    "AKSEQ_FF5_DIR=\"${CMAKE_SOURCE_DIR}/FF5SNES\""
    "AKSEQ_FF6_DIR=\"${CMAKE_SOURCE_DIR}/FF6SNES\"")
add_test(NAME snes_library_scope COMMAND snes_library_scope)
set_tests_properties(snes_library_scope PROPERTIES SKIP_RETURN_CODE 3)

# EVERY CONVERTED FF5 SONG'S ENCODED BYTES, WALKED BY THE DECODER'S OWN TABLE. `ff5_opcode_widths` checks the
# MODEL against the table the encoder uses, which is why it cannot see a stream the READER cannot walk; this
# one encodes each song with the export's own encoder and walks the result from the model's `Track::offset`
# with `opcodeInfo`, failing on the first unknown opcode.
#
# ITS HONEST LIMIT, stated in the file and here: it covers the IN-MEMORY half only. The FILE half is why it
# exists -- 25 of 67 FF5 exports re-walk as `UnknownOpcode: track N: opcode 0xFF` at image `+0x1C0010` while
# the same songs' in-memory bytes walk clean (docs/44 11.3) -- so a green run here means the encoder is not the
# cause, NOT that the exports are walkable. The file-level check is the next increment on that defect.
add_executable(ff5_walkable_export ff5_walkable_export.cpp)
target_link_libraries(ff5_walkable_export PRIVATE akseq_core)
target_compile_options(ff5_walkable_export PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff5_walkable_export PRIVATE "AKSEQ_FF5_DIR=\"${CMAKE_SOURCE_DIR}/FF5SNES\"")
add_test(NAME ff5_walkable_export COMMAND ff5_walkable_export)
# THE WORKING DIRECTORY IS PART OF THE TEST, and this bit on the first run: the test opens the ROM by a
# RELATIVE path (`FF5SNES/Final Fantasy V (Japan).sfc`), ctest starts it in the build directory, and the check
# therefore reported SKIP on a machine that has the ROM. Measured: registering it without this line made it
# `***Skipped` while `FF5SNES/` was present. Same reason `snes_import_driver` sets it.
set_tests_properties(ff5_walkable_export PROPERTIES SKIP_RETURN_CODE 3)

# THE FF8 (VERSION_3_1) INPUT DRIVER. Fixture-backed: opens 102 field by field, renders it through the
# real Player and a synthesized bank, then opens every FF8PSF document. Exits 3 (SKIP) without the
# fixture set, like every other fixture-backed test here.
add_executable(ff8_import ff8_import.cpp)
target_link_libraries(ff8_import PRIVATE akseq_core)
target_compile_options(ff8_import PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff8_import PRIVATE "AKSEQ_FF8_DIR=\"${CMAKE_SOURCE_DIR}/FF8PSF\"")
add_test(NAME ff8_import COMMAND ff8_import)
set_tests_properties(ff8_import PROPERTIES SKIP_RETURN_CODE 3)

# THE PARASITE EVE (AKAO VERSION_2) INPUT DRIVER. A synthetic in-memory image pins the 0x20-byte header,
# the 0xFC sub-opcode map, the key-split rows and the six-byte drum kit without any fixture; the
# fixture section opens every PE_PSF document, asserts the `pe` driver claims it, and renders it through
# the real Player. Exits 3 (SKIP) without the fixture set, like ff8_import/ff9_import.
add_executable(pe_import pe_import.cpp)
target_link_libraries(pe_import PRIVATE akseq_core)
target_compile_options(pe_import PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(pe_import PRIVATE "AKSEQ_PE_DIR=\"${CMAKE_SOURCE_DIR}/PE_PSF\"")
add_test(NAME pe_import COMMAND pe_import)
set_tests_properties(pe_import PROPERTIES SKIP_RETURN_CODE 3)

# THE FF8 RESIDENT SOUND LIBRARY — the mapping modal's target bank for the ff8 OUTPUT driver when the
# loaded song came from another game. The local library cache keeps the user's ff8.psflib (driver base,
# no overlay), so `importFf8` cannot build a target bank; `buildFf8ResidentBank` builds one from the two
# resident AKAO collections. Pins the row/tuning contracts and the row->row program map the modal's
# OUTPUT audition resolves. Fixture-gated on FF8PSF/ and exits 3 (SKIP) without it.
add_executable(ff8_library ff8_library.cpp)
target_link_libraries(ff8_library PRIVATE akseq_core)
target_compile_options(ff8_library PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff8_library PRIVATE "AKSEQ_FF8_DIR=\"${CMAKE_SOURCE_DIR}/FF8PSF\"")
add_test(NAME ff8_library COMMAND ff8_library)
set_tests_properties(ff8_library PROPERTIES SKIP_RETURN_CODE 3)

# THE PER-OUTPUT-DRIVER TARGET SOUND LIBRARY — the mapping modal's OUTPUT column for EVERY registered
# output driver (Impulse Tracker excepted, the user's stated exception). Enumerates the registry and asserts
# each driver resolves a playable bank from this tree's cache/fixtures, and that a data-less driver is a
# NAMED refusal rather than an FF7 listing. This test compiles the resolver directly (it is Qt-free), so
# the core-only link is enough. Exits 3 (SKIP) when the fixture root is absent.
add_executable(target_library target_library.cpp ${CMAKE_SOURCE_DIR}/ui/target_library.cpp)
target_include_directories(target_library PRIVATE ${CMAKE_SOURCE_DIR}/ui)
target_link_libraries(target_library PRIVATE akseq_core)
target_compile_options(target_library PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(target_library PRIVATE
    "AKSEQ_TARGET_LIBRARY_ROOT=\"${CMAKE_SOURCE_DIR}\"")
add_test(NAME target_library COMMAND target_library)
set_tests_properties(target_library PROPERTIES SKIP_RETURN_CODE 3 TIMEOUT 600)

# THE FF9 (VERSION_3_2) INPUT DRIVER. Fixture-backed: opens 105 field by field (including a 2-second
# render), then every FF9PSF document, the 32-track/32-art corner documents, and the corpus-wide
# sound-library census of docs/75. Exits 3 (SKIP) without the fixture set, like ff8_import.
add_executable(ff9_import ff9_import.cpp)
target_link_libraries(ff9_import PRIVATE akseq_core)
target_compile_options(ff9_import PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff9_import PRIVATE "AKSEQ_FF9_DIR=\"${CMAKE_SOURCE_DIR}/FF9PSF\"")
add_test(NAME ff9_import COMMAND ff9_import)
set_tests_properties(ff9_import PROPERTIES SKIP_RETURN_CODE 3)

# THE PLAYSTATION NON-AKAO INPUT DRIVERS (2026-10-20). Two music systems that are NOT AKAO and that the
# research round measured end to end (docs/100-105):
#   * Sony PSY-Q `libsnd` SEQ+VAB — FF5 PSX (FFAPSX/FF5 + ff5.psflib) and FF Origins FF1 (FF12PSF/1xx),
#     docs/100/101;
#   * the TOSE "SNTp" engine — FF6 PSX (FFAPSX/FF6 + ff6.psflib) and Chrono Trigger PSX (CTPSX, which
#     needs the real ct.psflib beside the songs; tests say so rather than shipping a fixture), docs/102/103.
# Both are fixture-backed and exit 3 (CTest SKIP) without their directories, like ff8_import/ff9_import.
add_executable(ps1seq_import ps1seq_import.cpp)
target_link_libraries(ps1seq_import PRIVATE akseq_core)
target_compile_options(ps1seq_import PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ps1seq_import PRIVATE
    "AKSEQ_FF5PSX_DIR=\"${CMAKE_SOURCE_DIR}/FFAPSX/FF5\""
    "AKSEQ_FF1PSX_DIR=\"${CMAKE_SOURCE_DIR}/FF12PSF\"")
add_test(NAME ps1seq_import COMMAND ps1seq_import)
set_tests_properties(ps1seq_import PROPERTIES SKIP_RETURN_CODE 3)

add_executable(sntp_import sntp_import.cpp)
target_link_libraries(sntp_import PRIVATE akseq_core)
target_compile_options(sntp_import PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(sntp_import PRIVATE
    "AKSEQ_FF6PSX_DIR=\"${CMAKE_SOURCE_DIR}/FFAPSX/FF6\""
    "AKSEQ_CTPSX_DIR=\"${CMAKE_SOURCE_DIR}/CTPSX\"")
add_test(NAME sntp_import COMMAND sntp_import)
set_tests_properties(sntp_import PROPERTIES SKIP_RETURN_CODE 3)

# THE XENOGEARS SMD/WDS INPUT DRIVER (docs/118, 2026-10-21). Fixture-free synthetic image + the 46-file
# census + the measured-law assertions + a render. Fixture-backed like ff8/ff9/ps1seq: exit 3 (CTest SKIP)
# when XGPSX/ is absent.
add_executable(xg_import xg_import.cpp)
target_link_libraries(xg_import PRIVATE akseq_core)
target_compile_options(xg_import PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(xg_import PRIVATE
    "AKSEQ_XGPSX_DIR=\"${CMAKE_SOURCE_DIR}/XGPSX\"")
add_test(NAME xg_import COMMAND xg_import)
set_tests_properties(xg_import PROPERTIES SKIP_RETURN_CODE 3)

# XENOGEARS -> FF9 VERSION_3_2: the user's default-target instruction for source-only PlayStation systems,
# proven as a chain (import -> ff9 writer -> importFf9 -> per-track note identity). Fixture-backed.
add_executable(xg_to_ff9_conversion xg_to_ff9_conversion.cpp)
target_link_libraries(xg_to_ff9_conversion PRIVATE akseq_core)
target_compile_options(xg_to_ff9_conversion PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(xg_to_ff9_conversion PRIVATE
    "AKSEQ_XGPSX_DIR=\"${CMAKE_SOURCE_DIR}/XGPSX\"")
add_test(NAME xg_to_ff9_conversion COMMAND xg_to_ff9_conversion)
set_tests_properties(xg_to_ff9_conversion PROPERTIES SKIP_RETURN_CODE 3)

# THE USER'S DEFAULT CONVERSION TARGET, PROVEN END TO END (docs/104 §6.3): a real FF5 PSX / FF6 PSX /
# FF1 Origins / CT PSX document imports, the FF9 VERSION_3_2 output driver encodes it, and the project's
# own FF9 importer reads the result back as a real FF9 document (notes, tempo, collection). This is the
# chain the app's open-then-export path runs; the writer's own strict layout tests are v3_encode's.
# Fixture-backed (source sets + FF9PSF absent = SKIP).
add_executable(psx_to_ff9_conversion psx_to_ff9_conversion.cpp)
target_link_libraries(psx_to_ff9_conversion PRIVATE akseq_core)
target_compile_options(psx_to_ff9_conversion PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(psx_to_ff9_conversion PRIVATE "AKSEQ_SOURCE_DIR=\"${CMAKE_SOURCE_DIR}\"")
add_test(NAME psx_to_ff9_conversion COMMAND psx_to_ff9_conversion)
set_tests_properties(psx_to_ff9_conversion PROPERTIES SKIP_RETURN_CODE 3)

# THE FF7-MODEL -> FF8/FF9 EFFECT MAP (docs/83 Section 5, docs/77). Table-driven and FIXTURE-FREE: one
# track carries one event of every class (identity, relocated, converted, explicit-length, dropped) and
# the test asserts the reported counts, the target opcodes/operands and the exact tempo rescale. A
# mapping is the thing an export silently loses music through, so it is checked per event class rather
# than by exporting a song and listening.
add_executable(akao_effect_map akao_effect_map.cpp)
target_link_libraries(akao_effect_map PRIVATE akseq_core)
target_compile_options(akao_effect_map PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME akao_effect_map COMMAND akao_effect_map)

# THE FF8/FF9 SEQUENCE + COLLECTION ENCODER (docs/83 Section 6). The structural half is FIXTURE-FREE:
# a synthetic Sequence + AkaoBank is mapped, encoded through the REAL `ff8`/`ff9` output drivers, and the
# FF8 descriptor/collection layout, the track pointer table, the art records and the sample payload are
# asserted byte by byte; both encoders then round-trip through importFf8/importFf9 on a synthetic driver
# base, so the notes, programs, tempo and samples are proven to survive.
#
# THE FIXTURE HALF repeats the round trip on the user's OWN container as the driver base (ff8.psflib for
# FF8; the first 0xF0000 text bytes of an FF9 document for FF9) and exits 3 (CTest SKIP) without them,
# like the other fixture-backed tests. The fixture-free checks run FIRST and can fail before the skip, so
# CI still exercises the encoder.
add_executable(v3_encode v3_encode.cpp)
target_link_libraries(v3_encode PRIVATE akseq_core)
target_compile_options(v3_encode PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(v3_encode PRIVATE
    "AKSEQ_FF8_DIR=\"${CMAKE_SOURCE_DIR}/FF8PSF\""
    "AKSEQ_FF9_DIR=\"${CMAKE_SOURCE_DIR}/FF9PSF\"")
add_test(NAME v3_encode COMMAND v3_encode)
set_tests_properties(v3_encode PROPERTIES SKIP_RETURN_CODE 3)

# THE FF7 PSF EXPORT'S OWN GATE. The user's report - "FF7 PSF exports are not working (the PSF stream is
# corrupted and doesn't play music)" - was a file that made register writes but reported akaoDetected=0 to
# the PSF-SPU-Player, because the players only scan track 1's first 128 bytes for the initial-state trio
# (FD time signature, FE measure, E8 tempo) and a lane-consolidated FF8/FF9 conversion had moved the tempo
# to a later track. This converts those exact documents (FF9 412/415/416, FF8 303/402/412 Overture), runs
# the REAL export functions (`layoutImageLessSequence` then `encode`), wraps the result in a real PSF1
# container, parses it back (CRC included) and asserts from the exported program that track 1 passes the
# players' rule - plus the controls (FF9 105/131/205/409/119, FF8 102) are not rewritten.
#
# It does not need the external PSF-SPU-Player checkout: the detector's early-format rule is replicated in
# the test, byte for byte. Fixture-backed, so it exits 3 (CTest SKIP) without FF8PSF/ or FF9PSF/.
add_executable(ff7_export ff7_export.cpp)
target_link_libraries(ff7_export PRIVATE akseq_core)
target_compile_options(ff7_export PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff7_export PRIVATE
    "AKSEQ_FF8_DIR=\"${CMAKE_SOURCE_DIR}/FF8PSF\""
    "AKSEQ_FF9_DIR=\"${CMAKE_SOURCE_DIR}/FF9PSF\"")
add_test(NAME ff7_export COMMAND ff7_export)
set_tests_properties(ff7_export PROPERTIES SKIP_RETURN_CODE 3)


# THE DRIVER PLUGIN CONTRACT (docs/83 Section 2). Built-in input/output drivers register through the
# same public API a third-party plugin uses; this test asserts registry contents, detection order,
# adapter-vs-direct-importer equivalence on real fixtures, and duplicate-id refusal. AKSEQ_SOURCE_DIR
# finds the fixture sets without hard-coding this checkout's path.
add_executable(plugin_registry plugin_registry.cpp)
target_link_libraries(plugin_registry PRIVATE akseq_core)
target_compile_options(plugin_registry PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(plugin_registry PRIVATE "AKSEQ_SOURCE_DIR=\"${CMAKE_SOURCE_DIR}\"")
add_test(NAME plugin_registry COMMAND plugin_registry)
set_tests_properties(plugin_registry PROPERTIES SKIP_RETURN_CODE 3)

# AUDIT 04 T-14: the FF6 tests below used to rely on WORKING_DIRECTORY "" to turn their
# relative "FF6SNES/..." path into a fixture. Give them the directory CMake actually knows instead, so the
# tests do not depend on the process CWD at all.
foreach(ff6test ff6_channel_pointers ff6_loop_break ff6_loop_structure ff6_loop_player ff6_vibrato_law
                  ff6_effect_order ff6_slot_adsr ff6_lfo_audit ff6_lfo_measured_law)
  target_compile_definitions(${ff6test} PRIVATE "AKSEQ_FF6_DIR=\"${CMAKE_SOURCE_DIR}/FF6SNES\"")
endforeach()

# THE OUTPUT-DRIVER CONTAINER WRITER (docs/83 Section 6): Overlay -> MiniPSF at VMA 0x80100000, TextImage ->
# self-contained PSF around the user's own driver base. The test builds its own synthetic template, so it
# needs no fixtures; it pins the PS-X EXE text address, the `_lib` tag, the base||tail layout and the two
# refusals (SequenceBlock, Overlay without a library).
add_executable(psf_writer psf_writer.cpp)
target_link_libraries(psf_writer PRIVATE akseq_core)
target_compile_definitions(psf_writer PRIVATE "AKSEQ_FF7PSF_DIR=\"${CMAKE_SOURCE_DIR}/FF7PSF\""
                                              "AKSEQ_FF8_DIR=\"${CMAKE_SOURCE_DIR}/FF8PSF\""
                                              "AKSEQ_FF9_DIR=\"${CMAKE_SOURCE_DIR}/FF9PSF\"")
target_compile_options(psf_writer PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME psf_writer COMMAND psf_writer)

# THE DYNAMIC CHANNEL-PRIORITY ALLOCATOR (docs/83 Section 3): lowest free voice, else steal the smallest live
# ENVX, else drop; a released voice stays allocated until its envelope reaches zero, which is what makes the
# channel assignment stagger across notes and lets ADSR releases ring. The test pins the rule order, the
# no-KOFF steal, the stagger, the drop counter, the FF9 reserved cursor and OneToOne byte-equality.
add_executable(player_dynamic_alloc player_dynamic_alloc.cpp)
target_link_libraries(player_dynamic_alloc PRIVATE akseq_core)
target_compile_options(player_dynamic_alloc PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME player_dynamic_alloc COMMAND player_dynamic_alloc)

# THE FF6 SPC OUTPUT DRIVER AND ITS SNAPSHOT READER (docs/87 Section 1/6). The exported `.spc` must be
# the user's unedited snapshot with the song's bytes replaced, so this gate decodes a real ROM song,
# exports it into the matching real snapshot, reads the exported bytes back with the ARAM reader added
# for that purpose, and compares notes/tempo plus the byte-identity of every region the writer must not
# touch. It also carries the FF7 -> FF6 conversion regression (a looped FF7 song exported onto a real
# FF6 snapshot; the model's `0xEE` jump loop is what the V4 stream carries as `$F6`). Fixture-backed:
# exits 3 (CTest SKIP) when FF6SNES/ is absent, and the FF7 section is skipped when FF7PSF/ is.
add_executable(ff6_spc_export ff6_spc_export.cpp)
target_link_libraries(ff6_spc_export PRIVATE akseq_core)
target_compile_options(ff6_spc_export PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff6_spc_export PRIVATE "AKSEQ_FF6_DIR=\"${CMAKE_SOURCE_DIR}/FF6SNES\"" "AKSEQ_FF7_DIR=\"${CMAKE_SOURCE_DIR}/FF7PSF\"" "AKSEQ_SOURCE_DIR=\"${CMAKE_SOURCE_DIR}\"")
add_test(NAME ff6_spc_export COMMAND ff6_spc_export)
set_tests_properties(ff6_spc_export PROPERTIES SKIP_RETURN_CODE 3)

# THE CT (V4-CT) OUTPUT DRIVER GATE (docs/94 section 9). The user's decision was to write Chrono Trigger
# songs for CT's OWN unmodified driver (its pan effect, `$F120` kit, PWM instrument and `$1F00`/`$1F80`
# tables exist only there), so the `ct` target is a first-class output driver: this gate exports a real CT
# `.spc` through the registered driver into that same snapshot, re-decodes the exported bytes and compares
# the model event for event, bounds the byte diff to the V4 header + song region, proves the driver image /
# sample directory / `$1F00`/`$1F80`/`$F120` tables are the base's byte for byte, checks the used/available
# memory report and its named refusal, and refuses an FF6 base by name. Fixture-gated: the same-game section
# exits 3 (CTest SKIP) when CTSNES/ is absent; the supplied-base, registry, percussion, memory and
# wrong-variant sections run with no fixture at all.
add_executable(ct_spc_export ct_spc_export.cpp)
target_link_libraries(ct_spc_export PRIVATE akseq_core)
target_compile_options(ct_spc_export PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ct_spc_export PRIVATE "AKSEQ_CTSNES_DIR=\"${CMAKE_SOURCE_DIR}/CTSNES\"")
add_test(NAME ct_spc_export COMMAND ct_spc_export)
set_tests_properties(ct_spc_export PROPERTIES SKIP_RETURN_CODE 3)

# THE DRIVER-FIT GATE for FF4/FF5/FF6 PLAYBACK BAKING (docs/88 section 9). The user named FF7 999 Unused as the
# conversion fixture and asked that a chosen SNES driver sound like that game: drums baked as sequences, slurs
# as pitch shifts, legato dropped, tremolo as volume where the driver has no LFO, and FF4's ADSR folded to GAIN
# with only the release override left. The bake's per-rule tests check the rules; this gate checks the END
# PRODUCT with that song: after `bakeForTargetDriver` each target's model contains NONE of the opcodes its rule
# file documents as unconvertible, the conversions above are present when the source contained their input, the
# bake is deterministic, and the editing model is not mutated. It exits 3 (SKIP) without FF7PSF/999 Unused.
add_executable(driver_fit driver_fit.cpp)
target_link_libraries(driver_fit PRIVATE akseq_core)
target_compile_options(driver_fit PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(driver_fit PRIVATE "AKSEQ_FF7_DIR=\"${CMAKE_SOURCE_DIR}/FF7PSF\"" "AKSEQ_FF4_DIR=\"${CMAKE_SOURCE_DIR}/FF4SNES\"")
add_test(NAME driver_fit COMMAND driver_fit)
set_tests_properties(driver_fit PROPERTIES SKIP_RETURN_CODE 3)

# THE TRACK CONSOLIDATION (docs/87 Section 3): the export modal's "consolidate the tracks as best it can"
# option for a target with fewer channels than the song has tracks. Fixture-free by design — the test builds
# tracks with known sounding spans, so it can assert the EXACT surviving ticks and keys, the per-source-track
# drop counts, the destination's-writer-wins control rule, the copied ties and determinism.
add_executable(track_consolidate track_consolidate.cpp)
target_link_libraries(track_consolidate PRIVATE akseq_core)
target_compile_options(track_consolidate PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME track_consolidate COMMAND track_consolidate)

# THE SNES S-DSP ECHO UNIT (docs/87 Section 4). The user, 2026-10-18: "All UI elements that mention
# 'Reverb' should turn into 'Echo' ... We will have to start supporting SNES echo too in place of
# reverb." This pins the hardware arithmetic on synthetic impulses (delay = EDL*512 at 32 kHz, FIR tap
# order and shape, the EFB/128 decay law, stability at EFB=127, EVOL=0 and FLG silence) and then the
# Player integration: a Sequence that carries `snesEcho` must render an audible, decaying echo tail, and
# a present-but-silent model (EVOL=0, or FLG write-enable clear) must be byte-identical to no effect.
# Fixture-free, so it can never silently skip.
add_executable(snes_echo snes_echo.cpp)
target_link_libraries(snes_echo PRIVATE akseq_core)
target_compile_options(snes_echo PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(snes_echo PRIVATE "AKSEQ_FF4_DIR=\"${CMAKE_SOURCE_DIR}/FF4SNES\"" "AKSEQ_FF5_DIR=\"${CMAKE_SOURCE_DIR}/FF5SNES\"" "AKSEQ_FF6_DIR=\"${CMAKE_SOURCE_DIR}/FF6SNES\"")
add_test(NAME snes_echo COMMAND snes_echo)

# THE FF4 (AKAO SNES V1) .spc OUTPUT ENCODER. The round-trip gate of docs/87 Section 6: a real FF4
# snapshot is decoded with the project's own importer, its model is exported back into the SAME snapshot
# through exportSnesSpc("ff4", ...), and the exported bytes are re-decoded and compared on track count,
# note count, every note's (tick, key, audible span) and the tempo. It also pins the ADSR -> GAIN bake
# against the MEASURED S-DSP GAIN table in docs/45 Section 2 (with a mutation control that fails if the
# bake is absent or wrong), the driver/sample-bank preservation, the S-DSP echo registers, and the
# by-name refusal of a different SNES driver. Needs FF4SNES/, so it exits 3 and CTest reports SKIP
# without it - a skipped test is not a passing test (docs/04 Section 4.5).
add_executable(ff4_spc_export ff4_spc_export.cpp)
target_link_libraries(ff4_spc_export PRIVATE akseq_core)
target_link_libraries(ff4_spc_export PRIVATE akseq_chip_test_support)
target_compile_options(ff4_spc_export PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff4_spc_export PRIVATE "AKSEQ_FF4_DIR=\"${CMAKE_SOURCE_DIR}/FF4SNES\"")
add_test(NAME ff4_spc_export COMMAND ff4_spc_export)
set_tests_properties(ff4_spc_export PROPERTIES SKIP_RETURN_CODE 3)

# AN INDIVIDUAL FF4 `.spc`, WITH ITS SAMPLES FROM THE SNAPSHOT ITSELF (docs/108). The open path used to
# refuse a lone FF4 snapshot because the cartridge's sample table is not there; the driver's own runtime
# (start, loop) record table at ARAM $1F00 is. This test decodes a real snapshot, builds the bank from
# that table, and -- when the FF4 cartridge fixture is present -- proves the record order is the song's
# sample-manifest order by matching each record's BRR bytes to the cartridge's sample table.
add_executable(ff4_bank_render_probe ff4_bank_render_probe.cpp)
target_link_libraries(ff4_bank_render_probe PRIVATE akseq_core)
target_compile_options(ff4_bank_render_probe PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff4_bank_render_probe PRIVATE "AKSEQ_FF4_DIR=\"${CMAKE_SOURCE_DIR}/FF4SNES\"")

add_executable(ff4_oracle_compare ff4_oracle_compare.cpp)
target_link_libraries(ff4_oracle_compare PRIVATE akseq_core)
target_compile_options(ff4_oracle_compare PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff4_oracle_compare PRIVATE "AKSEQ_FF4_DIR=\"${CMAKE_SOURCE_DIR}/FF4SNES\"")
add_test(NAME ff4_oracle_compare COMMAND ff4_oracle_compare)

# FF4/FF5 INDIVIDUAL .spc vs ROM ROUTE: note-for-note sample identity and sounding pitch (2026-11-08).
add_executable(snes_spc_route_audit snes_spc_route_audit.cpp)
target_link_libraries(snes_spc_route_audit PRIVATE akseq_core)
target_compile_options(snes_spc_route_audit PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(snes_spc_route_audit PRIVATE
  "AKSEQ_FF4_DIR=\"${CMAKE_SOURCE_DIR}/FF4SNES\"" "AKSEQ_FF5_DIR=\"${CMAKE_SOURCE_DIR}/FF5SNES\"")
add_test(NAME gate_snes_spc_route_audit COMMAND snes_spc_route_audit)

# THE SOUND-EFFECT ORACLE GATES: effect 02's duration and fade-in and effect 36's bend, against the
# numbers measured from the user's spcplay fixtures (the comment at the top of the file has them and
# the render lead-in convention). Fails on the pre-fix build: 158 BPM plays effect 02 in 1.80 s, the
# dropped 0xDC envelope has no attack, and the old register endpoint wrapped to the wrong octave.
add_executable(ff4_sfx_oracle ff4_sfx_oracle.cpp)
target_link_libraries(ff4_sfx_oracle PRIVATE akseq_core)
target_compile_options(ff4_sfx_oracle PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff4_sfx_oracle PRIVATE "AKSEQ_FF4_DIR=\"${CMAKE_SOURCE_DIR}/FF4SNES\"")
add_test(NAME ff4_sfx_oracle COMMAND ff4_sfx_oracle)
set_tests_properties(ff4_sfx_oracle PROPERTIES SKIP_RETURN_CODE 3)

  # THE TEST'S STACK IS A PROPERTY OF THIS TEST, NOT OF THE PRODUCT. `main()` in playback_window.cpp is one
  # 2,600-line function holding roughly fifty `Player` objects in a single frame, and each Player is ~23 KB
  # (the chip's own state). MSVC allocates a function's frame up front, so the default 1 MB stack is crossed
  # part-way through the test: exit 0xC00000FD with no printed output, which reads like a product crash and is
  # not one (measured 2026-10-28: the crash moved between sections as instrumentation changed the frame).
  # The product never constructs a Player on the stack -- the UI holds it by value in the shell, once -- so
  # raising this test's stack changes nothing shipped.
  if(MSVC)
    target_link_options(playback_window PRIVATE /STACK:8388608)
  endif()

# CT whole-set render probe (scratch tool, 2026-10-28): every resident sound effect decoded from the
# ROM and rendered through the app's effect path, for the audio comparison against the 183 oracle
# captures. Not a ctest — it writes ~180 WAVs into scratch/ct_audit/all.
add_executable(ct_bank_render_probe ct_bank_render_probe.cpp)
target_link_libraries(ct_bank_render_probe PRIVATE akseq_core)
target_compile_options(ct_bank_render_probe PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ct_bank_render_probe PRIVATE "AKSEQ_CT_DIR=\"${CMAKE_SOURCE_DIR}/CTSNES\"")

# CT effect event dump (scratch tool, 2026-10-28): decode named effects (hex ids on the command line)
# and print every event plus the envelope-related model facts.
add_executable(ct_sfx_dump ct_sfx_dump.cpp)
target_link_libraries(ct_sfx_dump PRIVATE akseq_core)
target_compile_options(ct_sfx_dump PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ct_sfx_dump PRIVATE "AKSEQ_CT_DIR=\"${CMAKE_SOURCE_DIR}/CTSNES\"")

# FF5/FF6/CT effect clamp census (scratch tool, 2026-10-28): notes the old 0x3FFF wrap threshold moved.
add_executable(ff56_sfx_census ff56_sfx_census.cpp)
target_link_libraries(ff56_sfx_census PRIVATE akseq_core)
target_compile_options(ff56_sfx_census PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)

# THE CT SOUND-EFFECT GATE (2026-10-28): the effect player's measured echo constant, the sustain MODE
# that travels with the rate, and effect 03's oracle-measured decay/length. SKIPs without the ROM.
add_executable(ct_sfx_oracle ct_sfx_oracle.cpp)
target_link_libraries(ct_sfx_oracle PRIVATE akseq_core)
target_compile_options(ct_sfx_oracle PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ct_sfx_oracle PRIVATE "AKSEQ_CT_DIR=\"${CMAKE_SOURCE_DIR}/CTSNES\"")
add_test(NAME ct_sfx_oracle COMMAND ct_sfx_oracle)
set_tests_properties(ct_sfx_oracle PROPERTIES SKIP_RETURN_CODE 3)

add_executable(ff4_spc_import ff4_spc_import.cpp)
target_link_libraries(ff4_spc_import PRIVATE akseq_core)
target_compile_options(ff4_spc_import PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff4_spc_import PRIVATE "AKSEQ_FF4_DIR=\"${CMAKE_SOURCE_DIR}/FF4SNES\"")
add_test(NAME ff4_spc_import COMMAND ff4_spc_import)
set_tests_properties(ff4_spc_import PROPERTIES SKIP_RETURN_CODE 3)

# WHAT AN FF4 `.spc` ACTUALLY PLAYS (2026-11-21, three user reports in one): the bank's rows must
# resolve to the cartridge's own samples by CONTENT and carry the catalogue's names, the SESSION and the
# PREVIEW shapes of `buildSdspSession` must render byte-identical PCM from one snapshot, and the plan's
# S-DSP echo must actually emit wet energy when it says it is enabled. `gate_song_info` [P] compares
# plan counts and the echo LABEL; this compares the samples, the audio and the wet signal.
add_executable(ff4_snapshot_bank ff4_snapshot_bank.cpp)
target_link_libraries(ff4_snapshot_bank PRIVATE akseq_core)
target_compile_options(ff4_snapshot_bank PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff4_snapshot_bank PRIVATE "AKSEQ_FF4_DIR=\"${CMAKE_SOURCE_DIR}/FF4SNES\"")
add_test(NAME ff4_snapshot_bank COMMAND ff4_snapshot_bank)
set_tests_properties(ff4_snapshot_bank PROPERTIES SKIP_RETURN_CODE 3 TIMEOUT 600)

# THE FF4 "OUT OF MEMORY" EXPORT REGRESSION (user report, 2026-10-19). A long/edited song must re-export by
# placing its track streams in the base snapshot's free ARAM spans instead of refusing, with every sample and
# the driver image byte-identical. Fixture-free: the supplied base is compiled in and the song is synthesised.
add_executable(ff4_free_space ff4_free_space.cpp)
target_link_libraries(ff4_free_space PRIVATE akseq_core)
target_compile_options(ff4_free_space PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME ff4_free_space COMMAND ff4_free_space)

# THE IMPORTED-SNES ARAM FIGURE: the source BRR bytes, not the encoded PSX copies (user report, 2026-10-19).
# Fixture-gated on the FF4 ROM; exits 3 without it.
add_executable(ff4_sample_bytes ff4_sample_bytes.cpp)
target_link_libraries(ff4_sample_bytes PRIVATE akseq_core)
target_compile_options(ff4_sample_bytes PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff4_sample_bytes PRIVATE "AKSEQ_FF4_DIR=\"${CMAKE_SOURCE_DIR}/FF4SNES\"")
add_test(NAME ff4_sample_bytes COMMAND ff4_sample_bytes)
set_tests_properties(ff4_sample_bytes PROPERTIES SKIP_RETURN_CODE 3)

# THE CROSS-SNES SAMPLE TRANSPLANT (the 2026-10-19 conversion rule: a song converted between FF4/FF5/FF6 keeps
# the SOURCE game's sample set, and an unmodified sample keeps its ORIGINAL BRR bytes - no decode/re-encode).
# The fixture-free half proves the mechanism on the compiled-in supplied bases (FF6 snapshot -> FF4 base, the
# bank route -> FF6 base, budget/slot refusals, and the untouched same-game export); the real-cartridge half
# exports an FF6 song to FF4 and an FF4 song to FF6 through the driver REGISTRY and compares every used sample
# against the source image's bytes, then re-imports through the target driver's decoder. The cartridge half
# prints a skip line when FF4SNES/ or FF6SNES/ is absent; the rest still runs, so this is not SKIP-gated.
add_executable(snes_sample_transplant snes_sample_transplant.cpp)
target_link_libraries(snes_sample_transplant PRIVATE akseq_core)
target_compile_options(snes_sample_transplant PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(snes_sample_transplant PRIVATE
    "AKSEQ_FF4_DIR=\"${CMAKE_SOURCE_DIR}/FF4SNES\""
    "AKSEQ_FF5_DIR=\"${CMAKE_SOURCE_DIR}/FF5SNES\""
    "AKSEQ_FF6_DIR=\"${CMAKE_SOURCE_DIR}/FF6SNES\""
    "AKSEQ_FF7_DIR=\"${CMAKE_SOURCE_DIR}/FF7PSF\""
    "AKSEQ_SOURCE_DIR=\"${CMAKE_SOURCE_DIR}\"")
add_test(NAME snes_sample_transplant COMMAND snes_sample_transplant)
# The real-cartridge sections are the acceptance surface and are gitignored; without them the binary now
# exits 3, so a fixtureless clone is a SKIP rather than a vacuous PASS (docs/04 4.5).
set_tests_properties(snes_sample_transplant PROPERTIES SKIP_RETURN_CODE 3)

# THE PS1 -> SNES CONVERT EXPORT (the user's 2026-10-19 rule): a PlayStation source's USED samples - and only
# those - are decoded from PSX ADPCM, resampled to the S-DSP's 32 kHz, encoded as BRR into the supplied target
# driver's own `.spc`, with the target DIR re-pointed, every other assignable slot zeroed and a program map
# the writer turns into its operands. The FF7 fixture's `0xEC` drum kit becomes named bank rows, the model is
# baked for ff4/ff5/ff6, and each file is re-decoded with that driver's own decoder. Needs FF7PSF/; exits 3
# (CTest SKIP) without it - a skipped gate is not a passing gate.
add_executable(ps1_sample_transcode ps1_sample_transcode.cpp)
target_link_libraries(ps1_sample_transcode PRIVATE akseq_core)
target_compile_options(ps1_sample_transcode PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ps1_sample_transcode PRIVATE "AKSEQ_FF7_DIR=\"${CMAKE_SOURCE_DIR}/FF7PSF\"")
add_test(NAME ps1_sample_transcode COMMAND ps1_sample_transcode)
set_tests_properties(ps1_sample_transcode PROPERTIES SKIP_RETURN_CODE 3)

# THE FF5 (AKAO SNES V3) .spc OUTPUT ENCODER (docs/87 Section 6, the round brief's acceptance list).
# Four real snapshots (Ahead on our Way, The Battle, The Silent Beyond, A New Origin) are decoded with the
# project's own importer, exported back into the SAME snapshot through exportSnesSpc("ff5", ...), and the
# exported bytes are re-decoded and compared on non-empty track count, total note count, every note's
# key/tick/duration and the head tempo (1%). The file must still probe as FF5 and be exactly one .spc, and
# every ARAM byte outside the song's own region (driver image, tables, sample bank, DSP registers, PC) must
# be byte-identical to the base - the "follow the unedited driver" rule. It also checks that an EDITED
# model carries (a transposed track, an edited tempo including the snapshot's dp $7D, an edited
# SnesEchoState and writeEchoState=false), that maxTracks drops by count, that export is deterministic, and
# the by-name refusals. Notes are asserted > 0 on both sides, so an encoder that writes nothing cannot pass.
# Needs FF5SNES/, so it exits 3 and CTest reports SKIP without it - a skipped test is not a passing test.
add_executable(ff5_spc_export ff5_spc_export.cpp)
target_link_libraries(ff5_spc_export PRIVATE akseq_core)
target_compile_options(ff5_spc_export PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff5_spc_export PRIVATE "AKSEQ_FF5_DIR=\"${CMAKE_SOURCE_DIR}/FF5SNES\"")
add_test(NAME ff5_spc_export COMMAND ff5_spc_export)
set_tests_properties(ff5_spc_export PROPERTIES SKIP_RETURN_CODE 3)

# THE PS1 REVERB -> FF4/FF5/FF6 HARDCODED ECHO CONVERSION (the user, 2026-10-18: "just like there's a
# conversion from Echo to Reverb, so must there be a Reverb to Echo conversion (for each game)").
# Section [1] is fixture-free and pins the routing/volume/maximum-depth/fallback rules and each target's
# measured hardcoded registers (docs/31, docs/44 5.2.1, docs/50 9.2-9.3); section [2] exports a synthetic
# PS1-shaped model onto real FF4/FF5/FF6 user snapshots and asserts the CONVERTED DSP block is written
# (not the base's unrelated registers), that the report names the conversion, and that the in-stream
# EchoVolume command carries the converted volume ($D4/$F5/$F2 read back as 0xEA depth 10240). The export
# half exits 3 (CTest SKIP) when no fixture set is visible - a skipped gate is never a passing gate.
add_executable(reverb_to_echo reverb_to_echo.cpp)
target_link_libraries(reverb_to_echo PRIVATE akseq_core)
target_compile_options(reverb_to_echo PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(reverb_to_echo PRIVATE
    "AKSEQ_FF4_DIR=\"${CMAKE_SOURCE_DIR}/FF4SNES\""
    "AKSEQ_FF5_DIR=\"${CMAKE_SOURCE_DIR}/FF5SNES\""
    "AKSEQ_FF6_DIR=\"${CMAKE_SOURCE_DIR}/FF6SNES\"")
add_test(NAME reverb_to_echo COMMAND reverb_to_echo)
set_tests_properties(reverb_to_echo PROPERTIES SKIP_RETURN_CODE 3)

# THE THREE SNES OUTPUT DRIVERS THROUGH THEIR OWN INTERFACE (docs/87 Section 6) - the Lead's integration
# gate. The per-driver tests above exercise each encoder; this one drives `driver::outputDriverById(id)
# ->encode()` EXACTLY as the shell does (registry lookup, OutputRequest with the user's unedited .spc as
# the base, OutputForm::SpcSnapshot) and re-imports each driver's output through the same decoder the app
# uses. It asserts what no single-driver test can: all three ids are registered, all three demand a driver
# base, all three write the container the shell expects, the base's PC survives (the file follows the
# unedited driver), and no base is refused. Fixture-backed on all three sets, so it exits 3 and SKIPs when
# they are absent (a skipped gate is not a passing gate).
add_executable(spc_output_driver spc_output_driver.cpp)
target_link_libraries(spc_output_driver PRIVATE akseq_core)
target_compile_options(spc_output_driver PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(spc_output_driver PRIVATE "AKSEQ_SOURCE_DIR=\"${CMAKE_SOURCE_DIR}\"")
add_test(NAME spc_output_driver COMMAND spc_output_driver)
set_tests_properties(spc_output_driver PROPERTIES SKIP_RETURN_CODE 3)

# "IMPORT FROM INPUT" (docs/87 mapping round): one source sample copied into a target bank as a new
# articulation - the bank-rewriting API behind the mapping modal's new dropdown choice. Fixture-free: both
# banks are synthesized with the project's own encoder, so it proves the section/address/program-map/loop
# rewrites, the extent rule and the refusals on any machine.
add_executable(akao_bank_import akao_bank_import.cpp)
target_link_libraries(akao_bank_import PRIVATE akseq_core)
target_compile_options(akao_bank_import PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME akao_bank_import COMMAND akao_bank_import)


# THE TARGET-DRIVER BAKE, FF6 (core/include/akseq/play/target_bake.h; the user's 2026-10-18 driver-fidelity
# report). Fixture-free: the model and the target bank are synthesized, so the test pins FF6's rules
# (ADSR/slur/tremolo KEPT unlike FF4/FF5, legato dropped and named, drum-mode hits baked as
# ProgramChange + note on the bank's percussion rows, V4-inexpressible classes dropped and counted),
# the no-mutation/determinism invariants and the non-SNES/same-game bail-outs on any machine. The other
# two drivers own their own files and tests; this target is FF6's and nothing else's.
add_executable(target_bake_ff6 target_bake_ff6.cpp)
target_link_libraries(target_bake_ff6 PRIVATE akseq_core)
target_compile_options(target_bake_ff6 PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME target_bake_ff6 COMMAND target_bake_ff6)

# THE TARGET-DRIVER BAKE, FF5 (core/include/akseq/play/target_bake.h; the user's 2026-10-18 driver-fidelity
# report). FRESH-FREE: the FF7-shaped model and the target bank are synthesized, so the test runs on every
# machine and cannot silently skip. It pins FF5's rules: ADSR per-note overrides KEPT (and, when the FF4 rule
# file is linked, the FF4 bake FOLDS them - the asserted difference that makes "sound like the selected
# driver" real), slur spans rewritten as the PitchSlide + held-note figure (0xCC/0xCD gone), legato dropped
# and named, tremolo KEPT (V3 has $D9/$DA), drum-mode hits baked as ProgramChange + Note pairs on the target
# bank's percussion rows with the melodic program restored after the kit, every V3-inexpressible class
# dropped/counted/named, no input mutation, determinism, and the non-SNES/unknown/same-game bail-outs. This
# is its own target on purpose: the FF4/FF6 rules each own a file and a test, so the three workstreams never
# edit one test file concurrently.
add_executable(target_bake_ff5 target_bake_ff5.cpp)
target_link_libraries(target_bake_ff5 PRIVATE akseq_core)
target_compile_options(target_bake_ff5 PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME target_bake_ff5 COMMAND target_bake_ff5)
# THE TARGET-DRIVER BAKE: the shared rules and the FF4 rules (2026-10-18, the user's "ALL selected drivers
# must change the way the sequencer plays"). Fixture-FREE: a synthetic FF7-shaped model carrying ADSR
# overrides, a slur span, a legato pair, a tremolo span and a drum kit is baked for ff4, and the checks are
# the contract's report fields plus the baked sequence/bank itself (classes gone, target replacements
# present, kit program restored, input untouched, deterministic). The target still carries
# SKIP_RETURN_CODE 3 per the round's convention for rule tests; it never returns it - there is nothing to
# skip without fixtures.
add_executable(target_bake target_bake.cpp)
target_link_libraries(target_bake PRIVATE akseq_core)
target_link_libraries(target_bake PRIVATE akseq_chip_test_support)
target_compile_options(target_bake PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME target_bake COMMAND target_bake)
set_tests_properties(target_bake PROPERTIES SKIP_RETURN_CODE 3)

# THE ENVELOPE DIRECTION CONVERSIONS (the user's 2026-10-19 requirement: "convert the ADSR to GAIN when
# converting from FF5 or higher to FF4. Also remember to convert from GAIN to ADSR when converting from FF4 to
# other drivers"). The ADSR -> GAIN direction is the FF4-target bake, asserted to be NAMED. The GAIN -> ADSR
# direction is the new one: an FF4 source's bank-carried GAIN envelope is written as the FF5/FF6 target's own
# ADSR field commands after every program change, verified against the source bank with a MUTATION CONTROL (a
# changed bank field changes exactly that command), and re-imported from the exported .spc through the target
# decoder. Fixture-gated on the three cartridges; exits 3 (CTest SKIP) without them.
add_executable(target_bake_gain_to_adsr target_bake_gain_to_adsr.cpp)
target_link_libraries(target_bake_gain_to_adsr PRIVATE akseq_core)
target_compile_options(target_bake_gain_to_adsr PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(target_bake_gain_to_adsr PRIVATE
    "AKSEQ_FF4_DIR=\"${CMAKE_SOURCE_DIR}/FF4SNES\""
    "AKSEQ_FF5_DIR=\"${CMAKE_SOURCE_DIR}/FF5SNES\""
    "AKSEQ_FF6_DIR=\"${CMAKE_SOURCE_DIR}/FF6SNES\"")
add_test(NAME target_bake_gain_to_adsr COMMAND target_bake_gain_to_adsr)
set_tests_properties(target_bake_gain_to_adsr PROPERTIES SKIP_RETURN_CODE 3)

# THE HEX VIEWER'S DATA MODEL (core/include/akseq/hexdoc/hex_document.h). FIXTURE-FREE: every
# input (a hand-built AKAO image, a serialized PSF, a synthetic .spc/iNES/SNES image) is built in
# the test, so a machine with no FF7PSF/FF5SNES still runs it. It is a GATE on the user's request
# that a clicked hex number is explained: every byte of every document must resolve to a non-empty
# explanation, a decoded event's opcode must name its track and tick, and a note's key/duration
# must be the decoder's. No Qt, no colour, no filesystem fixtures.
add_executable(hex_document hex_document.cpp)
target_link_libraries(hex_document PRIVATE akseq_core)
target_compile_options(hex_document PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME hex_document COMMAND hex_document)

# THE BRR ENCODER (core/include/akseq/play/akao_bank.h): `decodeBrr`'s inverse, the missing half of the
# PS1 -> SNES transcode. The user's requirement is that an FF7 bank's PS1 SPU-ADPCM samples reach the SNES
# driver as BRR; this pins the codec that does it: silence, full scale, a 440 Hz tone, a square, deterministic
# noise, odd-length padding, the loop flags read back through `decodeBrr`, determinism, the real
# decodeSpuAdpcm -> resamplePcm(44100->32000) -> encodeBrr chain, and a MUTATION CONTROL that proves the
# closed-loop filter/range search is what buys the measured SNR. Fixture-FREE: every signal is synthesized
# in the test, so it runs everywhere and cannot silently skip. Every SNR floor is printed beside the figure
# that justified it.
add_executable(brr_encode brr_encode.cpp)
target_link_libraries(brr_encode PRIVATE akseq_core)
target_link_libraries(brr_encode PRIVATE akseq_chip_test_support)
target_compile_options(brr_encode PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME brr_encode COMMAND brr_encode)

# THE SNES <-> PLAYSTATION ENVELOPE CONVERSION TABLE MATRIX (core/include/akseq/codec/snes/
# snes_conversion_table.h; the user's 2026-10-19 requirement that every driver read ONE table instead of
# hardcoding the fits). FIXTURE-FREE: only the matrix's compile-time tables and the in-memory SPU envelope
# model, so it runs on every machine and cannot silently skip. It pins the measured sustain-rate anchors, the
# sustain fit's documented non-monotone shape and its 24/25 collision, the exact inverse round trips for the
# driver's reachable rates, the decay-field fit plus its inverse re-derived from the measured laws here, the
# docs/46 tables being RE-EXPORTED rather than copied, the PS1-ADSR -> GAIN-RATE reduction with its attack/
# sustain-floor flags and a single-field mutation control, and the cross-module drift-catcher: the FF4 bank
# builder's stored sustain-rate field and mode must equal the matrix's entries for every documented FF4
# instrument.
add_executable(conversion_table conversion_table.cpp)
target_link_libraries(conversion_table PRIVATE akseq_core)
target_link_libraries(conversion_table PRIVATE akseq_chip_test_support)
target_compile_options(conversion_table PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME conversion_table COMMAND conversion_table)

# THE V4 DRIVER'S `$C8` PITCH-TARGET ARITHMETIC (docs/94 section 6C2). Fixture-free: 21 hard-coded
# interpreter-vs-hardware expected values covering the routine's three branches plus the measured Lavos
# anchors (5056 / 64256 / 50432), so the test cannot pass on the old ratio-only model.
add_executable(snes_pitch_target snes_pitch_target.cpp)
target_link_libraries(snes_pitch_target PRIVATE akseq_core)
target_compile_options(snes_pitch_target PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME snes_pitch_target COMMAND snes_pitch_target)

# CHRONO TRIGGER'S MODIFIED AKAO SNES V4 DRIVER (docs/94). The variant's shared tables, its four changed
# commands and names, the CT tempo law, and the CT command meanings are fixture-free (a synthetic snapshot
# is built in memory for both variants, including the FF6 control). The retail CT `.spc` set and cartridge
# are used when present: 102 Chrono Trigger.spc must decode to the 8 tracks / 820 notes / 4656 ticks that
# VGMTrans v1.3 measures on the same file, its slot-keyed bank must key PROGRAM == SLOT with the snapshot's
# own tuning, the ROM song whose region is byte-identical to that snapshot must agree exactly, and every CT
# `.spc` in the tree must decode. Without the fixtures the test still passes and says what it skipped.
add_executable(ct_snes ct_snes.cpp)
target_link_libraries(ct_snes PRIVATE akseq_core)
target_compile_options(ct_snes PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ct_snes PRIVATE "AKSEQ_CTSNES_DIR=\"${CMAKE_SOURCE_DIR}/CTSNES\"")
add_test(NAME ct_snes COMMAND ct_snes)
# Without the gitignored CTSNES retail fixtures the cartridge-facing sections never run; the binary now
# exits 3 so a fixtureless clone is a SKIP rather than a vacuous PASS (docs/04 4.5).
set_tests_properties(ct_snes PROPERTIES SKIP_RETURN_CODE 3)

# CHRONO TRIGGER'S RESIDENT PWM PULSE PITCH (docs/175 WP-I). The row's trim is the S-DSP trace's
# +77 cents; the row is stored at 56,000 Hz and played at 44,100-Hz semantics, so the trim must ALSO
# carry the stored-rate fold every other articulation carries. Measured 2026-11-12 against the spcplay
# oracle as a constant -405..-416 cents before the fold. Fixture-gated on CTSNES/ and exits 3 without it.
add_executable(ct_pwm_pitch ct_pwm_pitch.cpp)
target_link_libraries(ct_pwm_pitch PRIVATE akseq_core)
target_compile_options(ct_pwm_pitch PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ct_pwm_pitch PRIVATE "AKSEQ_CTSNES_DIR=\"${CMAKE_SOURCE_DIR}/CTSNES\"")
add_test(NAME ct_pwm_pitch COMMAND ct_pwm_pitch)
set_tests_properties(ct_pwm_pitch PROPERTIES SKIP_RETURN_CODE 3)

add_executable(pwm_ui_settings pwm_ui_settings.cpp)
target_link_libraries(pwm_ui_settings PRIVATE akseq_core)
target_compile_options(pwm_ui_settings PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME pwm_ui_settings COMMAND pwm_ui_settings)

# NINTENDO DS / NITRO SOUND (2026-10-21, docs/121): the 2SF + SDAT/SSEQ/SBNK/SWAR input family. The
# corpus measurement: the container's mapping law (the mini2sf u16 IS the INFO/SEQ record index; FF4's
# empty record slots are exactly its missing indices), the SDAT/SSEQ decode census of all 724 sequences
# against the research numbers, the SBNK/SWAR census, the effect mapping's traps (ADSR inversion and field
# widths, the velocity bake, the squared level law, the dry reverb), a real Player render, and an
# FF9 export -> re-import -> render round trip. Fixture-gated on DS/ and exits 3 (SKIP) without it, like
# ff8_import/ff9_import/xg_import; the `psf_2sf` gate covers the container half.
add_executable(nds_import nds_import.cpp)
target_link_libraries(nds_import PRIVATE akseq_core)
target_compile_options(nds_import PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(nds_import PRIVATE "AKSEQ_DS_DIR=\"${CMAKE_SOURCE_DIR}/DS\"")
add_test(NAME nds_import COMMAND nds_import)
set_tests_properties(nds_import PROPERTIES SKIP_RETURN_CODE 3)

# THE SOUND-EFFECT COLLECTIONS (2026-10-22, docs/124): the second tab of every ROM/ISO Song List. One test per
# source family, fixture-gated and exits 3 (SKIP) while its workstream is in flight, so the suite cannot be
# green over a feature that does not exist yet. Each replaces its SKIP with per-device counts, data addresses,
# decode assertions and the music-list invariance check (see the header comment of each file).
add_executable(nes_sfx nes_sfx.cpp)
target_link_libraries(nes_sfx PRIVATE akseq_core)
target_compile_options(nes_sfx PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(nes_sfx PRIVATE "AKSEQ_FF123NES_DIR=\"${CMAKE_SOURCE_DIR}/FF123NES\"")
add_test(NAME nes_sfx COMMAND nes_sfx)
set_tests_properties(nes_sfx PROPERTIES SKIP_RETURN_CODE 3)

add_executable(snes_sfx snes_sfx.cpp)
target_link_libraries(snes_sfx PRIVATE akseq_core)
target_compile_options(snes_sfx PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(snes_sfx PRIVATE
  "AKSEQ_FF4SNES_DIR=\"${CMAKE_SOURCE_DIR}/FF4SNES\""
  "AKSEQ_FF5SNES_DIR=\"${CMAKE_SOURCE_DIR}/FF5SNES\""
  "AKSEQ_FF6SNES_DIR=\"${CMAKE_SOURCE_DIR}/FF6SNES\""
  "AKSEQ_CTSNES_DIR=\"${CMAKE_SOURCE_DIR}/CTSNES\"")
add_test(NAME snes_sfx COMMAND snes_sfx)
set_tests_properties(snes_sfx PROPERTIES SKIP_RETURN_CODE 3)

# THE RESIDENT SFX SAMPLE LOOPS (docs/131): Chrono Trigger's nine oracle-measured resident rows against
# the cartridge, the resident-SFX bank's base rows / loops / whole-sample loops / octave copies for CT, and
# the loop-at-start regression checks for FF4/FF5/FF6 (the old `loopOffset != 0` rule turns them one-shot
# although every cartridge END block says END=1 LOOP=1). Needs the four SNES fixtures; exits 3 (SKIP) without
# them, like snes_sfx.
add_executable(ct_sfx_samples ct_sfx_samples.cpp)
target_link_libraries(ct_sfx_samples PRIVATE akseq_core)
target_compile_options(ct_sfx_samples PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ct_sfx_samples PRIVATE
  "AKSEQ_CTSNES_DIR=\"${CMAKE_SOURCE_DIR}/CTSNES\""
  "AKSEQ_FF4SNES_DIR=\"${CMAKE_SOURCE_DIR}/FF4SNES\""
  "AKSEQ_FF5SNES_DIR=\"${CMAKE_SOURCE_DIR}/FF5SNES\""
  "AKSEQ_FF6SNES_DIR=\"${CMAKE_SOURCE_DIR}/FF6SNES\"")
add_test(NAME ct_sfx_samples COMMAND ct_sfx_samples)
set_tests_properties(ct_sfx_samples PROPERTIES SKIP_RETURN_CODE 3)

# THE N-SPC FIXTURE GATE (docs/132 section 6): the user's ActRaiser1and2/ set, 19 + 15 snapshots.
# Super Mario World has no fixture in this tree; the smw profile is covered by the negative
# (refusal) checks only, and every fixture assertion about it SKIPs until one lands.
add_executable(ninspc_spc ninspc_spc.cpp)
target_link_libraries(ninspc_spc PRIVATE akseq_core)
target_compile_options(ninspc_spc PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ninspc_spc PRIVATE
  "AKSEQ_ACTRAISER_DIR=\"${CMAKE_SOURCE_DIR}/ActRaiser1and2\""
  # THE USER'S SUPER MARIO WORLD RIP SET (2026-10-23). An absolute path because the set lives on
  # the user's music drive; absent, the corpus SKIPs in the log rather than failing.
  "AKSEQ_SMW_DIR=\"I:/music work/spc/smw\""
  # THE SMW CARTRIDGE (2026-10-24, docs/132 section 9): the ROM fixture for the cartridge route.
  "AKSEQ_SMW_ROM=\"${CMAKE_SOURCE_DIR}/SMW/Super Mario World (USA).sfc\"")
add_test(NAME ninspc_spc COMMAND ninspc_spc)
set_tests_properties(ninspc_spc PROPERTIES SKIP_RETURN_CODE 3)

# THE N-SPC CARTRIDGE GATES (2026-10-25, docs/132 §9): the user's request "make the N-SPC drivers
# be able to load music and sound effects from the roms". Three gates, each fixture-gated on the
# user's own set and each exiting 3 (SKIP) while its reader is in flight, so the suite cannot be
# green over a feature that does not exist yet.
#
# ActRaiser / ActRaiser 2 MUSIC from the cartridge: probe, the fixtures' song table, every song
# assembled from the ROM alone and decoded, and parity against the fixture snapshot's own decode.
add_executable(ninspc_actr_rom ninspc_actr_rom.cpp)
target_link_libraries(ninspc_actr_rom PRIVATE akseq_core)
target_compile_options(ninspc_actr_rom PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ninspc_actr_rom PRIVATE
  "AKSEQ_ACTRAISER_DIR=\"${CMAKE_SOURCE_DIR}/ActRaiser1and2\"")
add_test(NAME ninspc_actr_rom COMMAND ninspc_actr_rom)
set_tests_properties(ninspc_actr_rom PROPERTIES SKIP_RETURN_CODE 3)

# Super Mario World SOUND EFFECTS from the cartridge: both sequence sets, walked lengths, every
# effect assembled and decoded, the music list's invariance, and the foreign-image refusal.
add_executable(ninspc_smw_sfx ninspc_smw_sfx.cpp)
target_link_libraries(ninspc_smw_sfx PRIVATE akseq_core)
target_compile_options(ninspc_smw_sfx PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ninspc_smw_sfx PRIVATE
  "AKSEQ_SMW_ROM=\"${CMAKE_SOURCE_DIR}/SMW/Super Mario World (USA).sfc\"")
add_test(NAME ninspc_smw_sfx COMMAND ninspc_smw_sfx)
set_tests_properties(ninspc_smw_sfx PROPERTIES SKIP_RETURN_CODE 3)

# The Legend of Zelda: A Link to the Past MUSIC (33 songs) and SOUND EFFECTS (148 streams) from
# the cartridge through the shared N-SPC façade, plus S-DSP bank and .spc export roundtrip checks.
add_executable(ninspc_alttp_rom ninspc_alttp_rom.cpp)
target_link_libraries(ninspc_alttp_rom PRIVATE akseq_core)
target_compile_options(ninspc_alttp_rom PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ninspc_alttp_rom PRIVATE
  "AKSEQ_ALTTP_ROM=\"${CMAKE_SOURCE_DIR}/ZeldaLTTPSNES/Legend of Zelda, The - A Link to the Past (USA).sfc\"")
add_test(NAME ninspc_alttp_rom COMMAND ninspc_alttp_rom)
set_tests_properties(ninspc_alttp_rom PROPERTIES SKIP_RETURN_CODE 3)

# ActRaiser / ActRaiser 2 SOUND EFFECTS from the cartridge: each image's own collection, walked
# lengths, every effect assembled and decoded, and the truncated-image refusal.
add_executable(ninspc_actr_sfx ninspc_actr_sfx.cpp)
target_link_libraries(ninspc_actr_sfx PRIVATE akseq_core)
target_compile_options(ninspc_actr_sfx PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ninspc_actr_sfx PRIVATE
  "AKSEQ_ACTRAISER_DIR=\"${CMAKE_SOURCE_DIR}/ActRaiser1and2\"")
add_test(NAME ninspc_actr_sfx COMMAND ninspc_actr_sfx)
set_tests_properties(ninspc_actr_sfx PROPERTIES SKIP_RETURN_CODE 3)

# THE N-SPC CARTRIDGE FAÇADE GATE: the user's request as one acceptance test — probe each of the
# three cartridges through the ONE surface the shell calls, list its music and sound effects, build
# and decode EVERY row from the cartridge alone, and prove the music list is invariant to the effect
# reader. The per-family gates above test the readers; this tests that the application's view of them
# is coherent, which is where a row index or a game identification can disagree with a family.
add_executable(ninspc_cart ninspc_cart.cpp)
target_link_libraries(ninspc_cart PRIVATE akseq_core)
target_compile_options(ninspc_cart PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ninspc_cart PRIVATE
  "AKSEQ_ACTRAISER_DIR=\"${CMAKE_SOURCE_DIR}/ActRaiser1and2\""
  "AKSEQ_SMW_ROM=\"${CMAKE_SOURCE_DIR}/SMW/Super Mario World (USA).sfc\"")
add_test(NAME ninspc_cart COMMAND ninspc_cart)
set_tests_properties(ninspc_cart PROPERTIES SKIP_RETURN_CODE 3)

# THE N-SPC AUDIT GATES (2026-10-25, the user's audit round): the reported defects pinned to the
# format rather than to a lane view — decode opcode maps vs the VGMTrans reference
# (`ninspc_decode_audit`), the playback bridge's note/tempo/pitch/echo/marker laws against the
# hardware oracle and the measured fixtures (`ninspc_convert_audit`), the driver-aware effect-lane/
# tab derivation that stops FF7 tabs appearing on N-SPC songs (`ninspc_lanes_audit`), and the Super
# Mario World cartridge's samples/repetition plus Super Mario All-Stars loading
# (`ninspc_smw_rom_audit`). Each SKIPs (exit 3) until its workstream lands, so the suite cannot be
# green over an audit that has not run.
add_executable(ninspc_decode_audit ninspc_decode_audit.cpp)
target_link_libraries(ninspc_decode_audit PRIVATE akseq_core)
target_compile_options(ninspc_decode_audit PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ninspc_decode_audit PRIVATE
  "AKSEQ_ACTRAISER_DIR=\"${CMAKE_SOURCE_DIR}/ActRaiser1and2\""
  "AKSEQ_SMW_DIR=\"${CMAKE_SOURCE_DIR}/SMW\""
  "AKSEQ_SMW_ROM=\"${CMAKE_SOURCE_DIR}/SMW/Super Mario World (USA).sfc\"")
add_test(NAME ninspc_decode_audit COMMAND ninspc_decode_audit)
set_tests_properties(ninspc_decode_audit PROPERTIES SKIP_RETURN_CODE 3)

add_executable(ninspc_convert_audit ninspc_convert_audit.cpp)
target_link_libraries(ninspc_convert_audit PRIVATE akseq_core)
target_compile_options(ninspc_convert_audit PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ninspc_convert_audit PRIVATE
  "AKSEQ_ACTRAISER_DIR=\"${CMAKE_SOURCE_DIR}/ActRaiser1and2\""
  "AKSEQ_SMW_DIR=\"${CMAKE_SOURCE_DIR}/SMW\""
  "AKSEQ_SMW_ROM=\"${CMAKE_SOURCE_DIR}/SMW/Super Mario World (USA).sfc\""
  "AKSEQ_NSPC_AUDIT_DIR=\"${CMAKE_SOURCE_DIR}/scratch/nspcaudit\"")
add_test(NAME ninspc_convert_audit COMMAND ninspc_convert_audit)
set_tests_properties(ninspc_convert_audit PROPERTIES SKIP_RETURN_CODE 3)

# SMW + FF4 DRUM ENVELOPE ACCURACY (2027-01-02, the user's "some of them sound like an ADSR is
# playing on them"): SMW's GAIN-mode drum records are direct CONSTANT levels (bit 7 clear), not rates;
# FF4's 0xDC-end GAIN decay is exponential, projected as an exponential hub sustain decay, not a linear
# ADSR ramp. Both pinned on the real fixtures and the app's own S-DSP session render.
add_executable(snes_drum_envelopes snes_drum_envelopes.cpp)
target_link_libraries(snes_drum_envelopes PRIVATE akseq_core)
target_compile_options(snes_drum_envelopes PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(snes_drum_envelopes PRIVATE
  "AKSEQ_SMW_DIR=\"${CMAKE_SOURCE_DIR}/SMW\""
  "AKSEQ_FF4_DIR=\"${CMAKE_SOURCE_DIR}/FF4SNES\"")
add_test(NAME snes_drum_envelopes COMMAND snes_drum_envelopes)
set_tests_properties(snes_drum_envelopes PROPERTIES SKIP_RETURN_CODE 3)

add_executable(ninspc_lanes_audit ninspc_lanes_audit.cpp)
target_link_libraries(ninspc_lanes_audit PRIVATE akseq_core)
target_compile_options(ninspc_lanes_audit PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ninspc_lanes_audit PRIVATE
  "AKSEQ_ACTRAISER_DIR=\"${CMAKE_SOURCE_DIR}/ActRaiser1and2\""
  "AKSEQ_SMW_DIR=\"${CMAKE_SOURCE_DIR}/SMW\""
  "AKSEQ_SMW_ROM=\"${CMAKE_SOURCE_DIR}/SMW/Super Mario World (USA).sfc\"")
add_test(NAME ninspc_lanes_audit COMMAND ninspc_lanes_audit)
set_tests_properties(ninspc_lanes_audit PROPERTIES SKIP_RETURN_CODE 3)

add_executable(ninspc_smw_rom_audit ninspc_smw_rom_audit.cpp)
target_link_libraries(ninspc_smw_rom_audit PRIVATE akseq_core)
target_compile_options(ninspc_smw_rom_audit PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ninspc_smw_rom_audit PRIVATE
  "AKSEQ_SMW_DIR=\"${CMAKE_SOURCE_DIR}/SMW\""
  "AKSEQ_SMW_ROM=\"${CMAKE_SOURCE_DIR}/SMW/Super Mario World (USA).sfc\""
  "AKSEQ_SMAS_ROM=\"${CMAKE_SOURCE_DIR}/SMW/Super Mario All-Stars (USA).sfc\"")
add_test(NAME ninspc_smw_rom_audit COMMAND ninspc_smw_rom_audit)
set_tests_properties(ninspc_smw_rom_audit PROPERTIES SKIP_RETURN_CODE 3)

# THE N-SPC LFO / VIBRATO GATE (2026-10-25 audit round, the user's "I am hearing issues with vibrato
# too"): vibrato (pitch) and tremolo (volume) laws against Mesen 2 MCP hardware captures of the S-DSP
# PITCH/VOL registers, and against the app's own playback for the same song.
add_executable(ninspc_vibrato_audit ninspc_vibrato_audit.cpp)
target_link_libraries(ninspc_vibrato_audit PRIVATE akseq_core)
target_compile_options(ninspc_vibrato_audit PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ninspc_vibrato_audit PRIVATE
  "AKSEQ_ACTRAISER_DIR=\"${CMAKE_SOURCE_DIR}/ActRaiser1and2\""
  "AKSEQ_SMW_DIR=\"${CMAKE_SOURCE_DIR}/SMW\""
  "AKSEQ_SMW_ROM=\"${CMAKE_SOURCE_DIR}/SMW/Super Mario World (USA).sfc\"")
add_test(NAME ninspc_vibrato_audit COMMAND ninspc_vibrato_audit)
set_tests_properties(ninspc_vibrato_audit PROPERTIES SKIP_RETURN_CODE 3)

# FF7 ON A DISC IMAGE (2026-10-22, docs/124): ISO9660 (2048- and raw-2352 forms), FF7 identification from the
# disc's own SOUND/INSTR content, AKAO discovery/dedupe/title parity, decode parity against FF7PSF/, and the
# playback image whose 0x801d0000 slot + INSTR tables make `AkaoBank::find` work. Builds its own synthetic
# discs from the gitignored FF7PSF/ fixture; exits 3 (SKIP) without it.
add_executable(ff7_iso ff7_iso.cpp)
target_link_libraries(ff7_iso PRIVATE akseq_core)
target_compile_options(ff7_iso PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff7_iso PRIVATE "AKSEQ_FF7PSF_DIR=\"${CMAKE_SOURCE_DIR}/FF7PSF\"")
add_test(NAME ff7_iso COMMAND ff7_iso)
set_tests_properties(ff7_iso PROPERTIES SKIP_RETURN_CODE 3 TIMEOUT 300)

# THE SNTp GAMES ON A DISC IMAGE (codec/psx/sntp_iso.h, 2026-10-25, the user: "I really don't think our ISO
# support should only work on FF7"): against the user's Chrono Trigger PSX disc image this pins the probe, the
# overlay scan (158 unique sequences from 199 blocks, 75 titled by sequence SHA-256), the payload identified
# by content (SND/CHRONO.VB, 407,584 B), the one embedded SNES cartridge (ROM.BIN, 4 MB, HiROM Japan, valid
# checksum), and decode of titled + untitled rows through the ordinary PSX importer (with the user's sample
# names). Fixture-backed: exits 3 (SKIP) when CTPSX/iso is absent.
add_executable(sntp_iso sntp_iso.cpp)
target_link_libraries(sntp_iso PRIVATE akseq_core)
target_compile_options(sntp_iso PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(sntp_iso PRIVATE "AKSEQ_CTPSX_ISO_DIR=\"${CMAKE_SOURCE_DIR}/CTPSX/iso\"")
add_test(NAME sntp_iso COMMAND sntp_iso)
set_tests_properties(sntp_iso PROPERTIES SKIP_RETURN_CODE 3 TIMEOUT 300)

# THE DISC STREAM SURVEY (codec/psx/disc_streams.h, 2026-11-15, docs/201): every family signature over the
# whole image, files AND the user-data space outside them. Fixture-free synthetic disc (AKAO V1_0 in a
# file, AKAO V3.x in a gap, SNTp overlay, complete Sony SEQ+VAB pack) plus the FF7 LZSS-carrier regression
# (a retail-shaped .DAT with data after its stream). The three retail discs are measured when present
# (FF7: full soundtrack; Chrono Cross: AKAO V3 streams instead of a refusal; Chrono Trigger: SNTp intact).
add_executable(psx_disc_streams psx_disc_streams.cpp)
target_link_libraries(psx_disc_streams PRIVATE akseq_core)
target_compile_options(psx_disc_streams PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(psx_disc_streams PRIVATE
    "AKSEQ_FF7_DISC_DIR=\"${CMAKE_SOURCE_DIR}/FF7PSF/disc\""
    "AKSEQ_CCPSX_DIR=\"${CMAKE_SOURCE_DIR}/CCPSX\""
    "AKSEQ_CTPSX_ISO_DIR=\"${CMAKE_SOURCE_DIR}/CTPSX/iso\"")
add_test(NAME psx_disc_streams COMMAND psx_disc_streams)
set_tests_properties(psx_disc_streams PROPERTIES TIMEOUT 600)

# THE SNES NOISE CLOCK (2026-10-22, docs/128): the user's report that FF4's noise clock did not match CT's.
# Pins the 0x80|NCK encoding for all four drivers (FF4 V1 / FF5 V3 were bare operands the Player read as a
# PSX clock), the write-side inverse used by the SPC writers, the per-game decoded-corpus event/raw pins for
# music AND sound effects, and an FF4 import -> export -> import round trip. Fixture-gated on the SNES ROM
# sets; exits 3 (SKIP) without them.
add_executable(snes_noise_clock snes_noise_clock.cpp)
target_link_libraries(snes_noise_clock PRIVATE akseq_core)
target_compile_options(snes_noise_clock PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(snes_noise_clock PRIVATE
  "AKSEQ_FF4SNES_DIR=\"${CMAKE_SOURCE_DIR}/FF4SNES\""
  "AKSEQ_FF5SNES_DIR=\"${CMAKE_SOURCE_DIR}/FF5SNES\""
  "AKSEQ_FF6SNES_DIR=\"${CMAKE_SOURCE_DIR}/FF6SNES\""
  "AKSEQ_CTSNES_DIR=\"${CMAKE_SOURCE_DIR}/CTSNES\"")
add_test(NAME snes_noise_clock COMMAND snes_noise_clock)
set_tests_properties(snes_noise_clock PROPERTIES SKIP_RETURN_CODE 3)

# THE FF4 SOUND-EFFECT .spc EXPORT (2026-10-22, docs/129): the user's emulator-test artifacts. Pins
# ROM -> driver effect list/decode -> app-supplied base -> exportSnesSpc -> decodeSpcToFf7 for all 126
# effects, including the extreme-pitch effect 52 (model key 191) the pitch investigation is about.
add_executable(ff4_sfx_spc_export ff4_sfx_spc_export.cpp)
target_link_libraries(ff4_sfx_spc_export PRIVATE akseq_core)
target_compile_options(ff4_sfx_spc_export PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(ff4_sfx_spc_export PRIVATE "AKSEQ_FF4SNES_DIR=\"${CMAKE_SOURCE_DIR}/FF4SNES\"")
add_test(NAME ff4_sfx_spc_export COMMAND ff4_sfx_spc_export)
set_tests_properties(ff4_sfx_spc_export PROPERTIES SKIP_RETURN_CODE 3)

# RADICAL DREAMERS (2026-10-24, docs/137). AKAO SNES V4 with the `BSGAME` minor version: the `.spc`
# decoder/probe, the headerless-cartridge route (music list + SFX table), the native `rd` `.spc` writer and
# the BSGAME -> FF7 conversion/PSF path. All corpus sections are fixture-gated on `RDSNES/` (the user's 24
# snapshots + ROM, gitignored) and exit 3 (SKIP) without it; the table/semantic pins are fixture-free.
add_executable(rd_snes rd_snes.cpp)
target_link_libraries(rd_snes PRIVATE akseq_core)
target_compile_options(rd_snes PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(rd_snes PRIVATE "AKSEQ_RD_DIR=\"${CMAKE_SOURCE_DIR}/RDSNES\"")
add_test(NAME rd_snes COMMAND rd_snes)
set_tests_properties(rd_snes PROPERTIES SKIP_RETURN_CODE 3)

add_executable(rd_rom rd_rom.cpp)
target_link_libraries(rd_rom PRIVATE akseq_core)
target_compile_options(rd_rom PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(rd_rom PRIVATE "AKSEQ_RD_DIR=\"${CMAKE_SOURCE_DIR}/RDSNES\"")
add_test(NAME rd_rom COMMAND rd_rom)
set_tests_properties(rd_rom PROPERTIES SKIP_RETURN_CODE 3)

add_executable(rd_spc_export rd_spc_export.cpp)
target_link_libraries(rd_spc_export PRIVATE akseq_core)
target_compile_options(rd_spc_export PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(rd_spc_export PRIVATE "AKSEQ_RD_DIR=\"${CMAKE_SOURCE_DIR}/RDSNES\"")
add_test(NAME rd_spc_export COMMAND rd_spc_export)
set_tests_properties(rd_spc_export PROPERTIES SKIP_RETURN_CODE 3)

add_executable(rd_convert rd_convert.cpp)
target_link_libraries(rd_convert PRIVATE akseq_core)
target_compile_options(rd_convert PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(rd_convert PRIVATE "AKSEQ_RD_DIR=\"${CMAKE_SOURCE_DIR}/RDSNES\"")
add_test(NAME rd_convert COMMAND rd_convert)
set_tests_properties(rd_convert PROPERTIES SKIP_RETURN_CODE 3)

# ---------------------------------------------------------------------------------------------------
# IMPULSE TRACKER (.it) — the user's 2026-10-24 request: input AND output driver, 64 tracks, LFOs,
# envelopes baked into the sequence, samples+instruments in their lists, a per-note Velocity tab.
# Four targets, one per codec file: the container reader, the bank build, the import and the writer.
#
# FIXTURES ARE THE USER'S MUSIC DRIVE, NEVER COMMITTED (dossier D9): `AKSEQ_IT_DIR` points at
# `I:/music work`, where the 469-module corpus lives. Every corpus section exits 3 (CTest SKIP) when the
# drive is absent, so the suite stays runnable on a box without the user's music; the synthetic
# spec-derived cases in each target are fixture-free and always run.
# ---------------------------------------------------------------------------------------------------
foreach(it_target it_module it_bank it_import it_write)
  add_executable(${it_target} ${it_target}.cpp)
  target_link_libraries(${it_target} PRIVATE akseq_core)
  target_compile_options(${it_target} PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
  target_compile_definitions(${it_target} PRIVATE
    "AKSEQ_IT_DIR=\"I:/music work\""
    "AKSEQ_IT_SCRATCH=\"${CMAKE_CURRENT_BINARY_DIR}/it_scratch\""
    "AKSEQ_FF7PSF_DIR=\"${CMAKE_SOURCE_DIR}/FF7PSF\""
    "AKSEQ_SOURCE_DIR=\"${CMAKE_SOURCE_DIR}\"")
  add_test(NAME ${it_target} COMMAND ${it_target})
  set_tests_properties(${it_target} PROPERTIES SKIP_RETURN_CODE 3)
endforeach()

# Sustain-decay calibration probe (scratch tool, 2026-10-28): FF7 sustain rate -> measured half-life.
add_executable(sustain_tau_probe sustain_tau_probe.cpp)
target_link_libraries(sustain_tau_probe PRIVATE akseq_core)
target_compile_options(sustain_tau_probe PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
target_compile_definitions(sustain_tau_probe PRIVATE "AKSEQ_CT_DIR=\"${CMAKE_SOURCE_DIR}/CTSNES\"")

# ---------------------------------------------------------------------------------------------------
# NINTENDO 64 / "Audioseq" MUSIC MACRO LANGUAGE, 2026-11-08, docs/165-170. Synthetic, fixture-free targets
# the whole way (CI-runnable on a clone with no game data): the per-ABI opcode tables, the sequence walker
# and the VADPCM decoder. Each begins as an honest SKIP stub (exit 3) that the matching increment replaces;
# a stub is never a vacuous PASS (docs/04 section 4.5 rule). The importer/bank/ROM targets join this block
# as their modules land (docs/168 N2-N5), with AKSEQ_N64_DIR for the user's real fixtures.
# ---------------------------------------------------------------------------------------------------
foreach(n64_target n64_abi n64_seq n64_vadpcm n64_import n64_rom n64_set n64_soundfont n64_write n64_bank
                    n64_locate n64_sfx n64_output n64_playback n64_reverb n64_usf n64_oot_bugs n64_conker
                    n64_goldeneye n64_banjo n64_banjo2 n64_dk64 n64_musyx)
  add_executable(${n64_target} ${n64_target}.cpp)
  target_link_libraries(${n64_target} PRIVATE akseq_core)
  target_compile_options(${n64_target} PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
  add_test(NAME ${n64_target} COMMAND ${n64_target})
  set_tests_properties(${n64_target} PROPERTIES SKIP_RETURN_CODE 3)
endforeach()

# CONKER'S OWN AL AUX BUS (2026-11-28): the two delay networks `n_alFxNew` builds from the ROM's 66-int blocks,
# from the decompiled `n_reverb.c`. Fixture-free.
add_executable(conker_aux_bus conker_aux_bus.cpp)
target_link_libraries(conker_aux_bus PRIVATE akseq_core)
target_compile_options(conker_aux_bus PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME conker_aux_bus COMMAND conker_aux_bus)

# THE RESONANT LOW-PASS LAW (2026-11-28, the user's "the filters aren't even working"): measured as a filter,
# by its frequency response, not by asserting its own coefficients back. Fixture-free (header-only module).
add_executable(resonant_filter resonant_filter.cpp)
target_link_libraries(resonant_filter PRIVATE akseq_core)
target_compile_options(resonant_filter PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME resonant_filter COMMAND resonant_filter)

# THE N64 ROM OPEN ROUTE'S STRUCTURAL DISPATCH (2026-11-12, docs/178). This one test compiles the header-only
# `ui/n64_preview.h` (the route the shell itself calls), because the claim under test is a UI-route law: a
# cartridge whose header names a game this build has never seen must still open when its ROM carries one of the
# two known audio systems. Kept out of the foreach above only because it needs the `ui/` include directory.
add_executable(n64_dispatch n64_dispatch.cpp)
target_link_libraries(n64_dispatch PRIVATE akseq_core)
target_include_directories(n64_dispatch PRIVATE ${CMAKE_SOURCE_DIR}/ui)
target_compile_options(n64_dispatch PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME n64_dispatch COMMAND n64_dispatch)
set_tests_properties(n64_dispatch PROPERTIES SKIP_RETURN_CODE 3)

# GAMECUBE / WII JAUDIO (2026-11-14): the synthetic half builds the GameCube FST/Yaz0/RARC/TGC/BAA/ADPCM4
# bytes, the set image and the BMS fixture in the test itself, so it runs in CI with no game data; the corpus
# half is fixture-gated by AKSEQ_GC_* environment variables and exits 3 (CTest SKIP) when they are absent.
add_executable(gc_codec gc_codec.cpp)
target_link_libraries(gc_codec PRIVATE akseq_core)
target_compile_options(gc_codec PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME gc_codec COMMAND gc_codec)
set_tests_properties(gc_codec PROPERTIES SKIP_RETURN_CODE 3)

# THE GAMECUBE INPUT DRIVER CONTRACT (docs/194/195): registration, structural GCJ1 claim, catalogue, and the
# hub-first import + funnel adoption. The corpus half is fixture-gated on AKSEQ_GC_SET_DIR and exits 3 = SKIP.
add_executable(gc_driver gc_driver.cpp)
target_link_libraries(gc_driver PRIVATE akseq_core)
target_compile_options(gc_driver PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME gc_driver COMMAND gc_driver)
set_tests_properties(gc_driver PROPERTIES SKIP_RETURN_CODE 3)

# THE GAMECUBE DSP ENGINE (docs/189 P5): the renderer behind the new GC output driver. Synthetic material, so it
# runs with no game data; it pins the explicit sample-id resolution, audible output, voice-pool cap and determinism.
add_executable(gc_engine gc_engine.cpp)
target_link_libraries(gc_engine PRIVATE akseq_core)
target_compile_options(gc_engine PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME gc_engine COMMAND gc_engine)

add_executable(driver_repository driver_repository.cpp)
target_link_libraries(driver_repository PRIVATE akseq_core)
target_compile_options(driver_repository PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME driver_repository COMMAND driver_repository)

# WIIWARE WAD (2026-11-14, docs/196): the container, its TMD content table, the U8 archives inside the
# .app contents, the BRSAR (Wii JAudio2) audio archive and the encrypted-content path. Synthetic fixtures
# are built in the test; the corpus half is gated on AKSEQ_WAD_MM9 (and AKSEQ_WAD_COMMON_KEY for the
# decryption/audio half) and exits 3 = CTest SKIP without them.
#
add_executable(wad_codec wad_codec.cpp)
target_link_libraries(wad_codec PRIVATE akseq_core)
target_compile_options(wad_codec PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME wad_codec COMMAND wad_codec)
set_tests_properties(wad_codec PROPERTIES SKIP_RETURN_CODE 3)

# WII JAUDIO2 RSEQ (2026-11-14, docs/197): synthetic checks always; the fixture half compares the decoder
# against the user's SMF exports under AKSEQ_MM9_MIDI_DIR (defaults to I:\music work\mm9_sequences) and the
# extracted RSEQ bodies under AKSEQ_MM9_BRSAR_DIR (defaults to scratch/mm9/brsar). Exit 3 = SKIP.
add_executable(mm9_rseq mm9_rseq.cpp)
target_link_libraries(mm9_rseq PRIVATE akseq_core)
target_compile_options(mm9_rseq PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME mm9_rseq COMMAND mm9_rseq)
set_tests_properties(mm9_rseq PROPERTIES SKIP_RETURN_CODE 3)

# WII JAUDIO2 BANK (2026-11-14, docs/197): RBNK/RWSD/RWAR -> PCM + instrument map; synthetic always,
# fixture-gated on AKSEQ_MM9_BANK_DIR / AKSEQ_MM9_ORACLE_DIR (defaults scratch/mm9/brsar and the user's
# I:\music work\mm9_sequences). Exit 3 = SKIP.
add_executable(mm9_bank mm9_bank.cpp)
target_link_libraries(mm9_bank PRIVATE akseq_core)
target_compile_options(mm9_bank PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME mm9_bank COMMAND mm9_bank)
set_tests_properties(mm9_bank PROPERTIES SKIP_RETURN_CODE 3)

# MM9 integration (2026-11-14, docs/197): decrypted ShowMiiWads folder -> BRSAR -> hub -> GC DSP engine.
# Synthetic always; fixture-gated on AKSEQ_MM9_APP_DIR (exit 3 = SKIP).
add_executable(mm9_import mm9_import.cpp)
target_link_libraries(mm9_import PRIVATE akseq_core)
target_compile_definitions(mm9_import PRIVATE _CRT_SECURE_NO_WARNINGS)
target_compile_options(mm9_import PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME mm9_import COMMAND mm9_import)
set_tests_properties(mm9_import PROPERTIES SKIP_RETURN_CODE 3)

# THE EXPORT-FIDELITY GATE (docs/229 §229.4, docs/230): exports go FROM the central format and must not invent a
# musical decision the source already made. Fixture-free by design, so it runs everywhere.
add_executable(export_fidelity export_fidelity.cpp)
target_link_libraries(export_fidelity PRIVATE akseq_core)
target_compile_options(export_fidelity PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME export_fidelity COMMAND export_fidelity)

add_executable(gc_bake_roundtrip gc_bake_roundtrip.cpp)
target_link_libraries(gc_bake_roundtrip PRIVATE akseq_core)
target_compile_options(gc_bake_roundtrip PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME gc_bake_roundtrip COMMAND gc_bake_roundtrip)

add_executable(archive_reader archive_reader.cpp)
target_link_libraries(archive_reader PRIVATE akseq_core)
target_compile_options(archive_reader PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME archive_reader COMMAND archive_reader)

add_executable(music_editing_bughunt music_editing_bughunt.cpp)
target_link_libraries(music_editing_bughunt PRIVATE akseq_core)
target_compile_options(music_editing_bughunt PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive-,-Wall -Wextra -Wpedantic>)
add_test(NAME gate_music_editing_bughunt COMMAND music_editing_bughunt)

find_package(Qt6 QUIET COMPONENTS Core Gui Widgets Svg)
# INSTRUMENT-BANK EXPORT: saved GM placements + duplicate-safe bank moves, SF2 preset table, SFZ split
# files + WAV loops, and chipsynth SFC sample/channel/ADSR/LFO structure. Fixture-free synthetic PCM.
add_executable(instrument_export instrument_export.cpp)
target_link_libraries(instrument_export PRIVATE akseq_core)
target_compile_options(instrument_export PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive- /utf-8,-Wall -Wextra -Wpedantic>)
target_compile_definitions(instrument_export PRIVATE "AKSEQ_SOURCE_DIR=\"${CMAKE_SOURCE_DIR}\"")
add_test(NAME instrument_export COMMAND instrument_export)
set_tests_properties(instrument_export PROPERTIES TIMEOUT 60)

if(Qt6_FOUND AND TARGET akseq-qt)
  add_executable(gate_ui_hscroll
    gate_ui_hscroll.cpp
    ${CMAKE_SOURCE_DIR}/ui/piano_roll_view.h
    ${CMAKE_SOURCE_DIR}/ui/piano_roll_view.cpp
    ${CMAKE_SOURCE_DIR}/ui/arrangement_view.h
    ${CMAKE_SOURCE_DIR}/ui/arrangement_view.cpp
    ${CMAKE_SOURCE_DIR}/ui/effect_rack_view.h
    ${CMAKE_SOURCE_DIR}/ui/effect_rack_view.cpp
    ${CMAKE_SOURCE_DIR}/ui/cakewalk_zoom_widget.h
    ${CMAKE_SOURCE_DIR}/ui/cakewalk_zoom_widget.cpp
    ${CMAKE_SOURCE_DIR}/ui/knob.h
    ${CMAKE_SOURCE_DIR}/ui/knob.cpp
    ${CMAKE_SOURCE_DIR}/ui/lfo_picker.h
    ${CMAKE_SOURCE_DIR}/ui/lfo_picker.cpp
    ${CMAKE_SOURCE_DIR}/ui/svg_icons.h
    ${CMAKE_SOURCE_DIR}/ui/svg_icons.cpp
    ${CMAKE_SOURCE_DIR}/ui/theme.h
    ${CMAKE_SOURCE_DIR}/ui/theme.cpp)
  set_target_properties(gate_ui_hscroll PROPERTIES AUTOMOC ON)
  target_include_directories(gate_ui_hscroll PRIVATE ${CMAKE_SOURCE_DIR}/ui)
  target_link_libraries(gate_ui_hscroll PRIVATE akseq_core Qt6::Core Qt6::Gui Qt6::Widgets)
  if(TARGET Qt6::Svg)
    target_link_libraries(gate_ui_hscroll PRIVATE Qt6::Svg)
    target_compile_definitions(gate_ui_hscroll PRIVATE AKSEQ_HAS_QT_SVG=1)
  endif()
  target_compile_options(gate_ui_hscroll PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive- /utf-8 /bigobj,-Wall -Wextra -Wpedantic>)
  add_test(NAME gate_ui_hscroll COMMAND gate_ui_hscroll)
  set_tests_properties(gate_ui_hscroll PROPERTIES TIMEOUT 30)
  akseq_deploy_qt_runtime(gate_ui_hscroll)

  add_executable(gate_song_list_sort
    gate_song_list_sort.cpp
    ${CMAKE_SOURCE_DIR}/ui/song_list_sort.h
    ${CMAKE_SOURCE_DIR}/ui/song_list_dialog.h
    ${CMAKE_SOURCE_DIR}/ui/song_list_dialog.cpp
    ${CMAKE_SOURCE_DIR}/ui/song_list_pane.h
    ${CMAKE_SOURCE_DIR}/ui/song_list_pane.cpp
    ${CMAKE_SOURCE_DIR}/ui/io_dialogs.h
    ${CMAKE_SOURCE_DIR}/ui/io_dialogs.cpp
    ${CMAKE_SOURCE_DIR}/ui/midi_import_dialog.h
    ${CMAKE_SOURCE_DIR}/ui/midi_import_dialog.cpp
    ${CMAKE_SOURCE_DIR}/ui/library_cache_prompt.h
    ${CMAKE_SOURCE_DIR}/ui/library_cache_prompt.cpp
    ${CMAKE_SOURCE_DIR}/ui/loading_progress.h
    ${CMAKE_SOURCE_DIR}/ui/loading_progress.cpp
    ${CMAKE_SOURCE_DIR}/ui/playback.h
    ${CMAKE_SOURCE_DIR}/ui/playback.cpp
    ${CMAKE_SOURCE_DIR}/ui/metronome.h
    ${CMAKE_SOURCE_DIR}/ui/svg_icons.h
    ${CMAKE_SOURCE_DIR}/ui/svg_icons.cpp
    ${CMAKE_SOURCE_DIR}/ui/icons.h
    ${CMAKE_SOURCE_DIR}/ui/icons.cpp
    ${CMAKE_SOURCE_DIR}/ui/theme.h
    ${CMAKE_SOURCE_DIR}/ui/theme.cpp
    ${CMAKE_SOURCE_DIR}/ui/transport_button.h)
  set_target_properties(gate_song_list_sort PROPERTIES AUTOMOC ON)
  target_include_directories(gate_song_list_sort PRIVATE ${CMAKE_SOURCE_DIR}/ui)
  target_link_libraries(gate_song_list_sort PRIVATE akseq_core Qt6::Core Qt6::Gui Qt6::Widgets)
  if(TARGET akseq_audio)
    target_link_libraries(gate_song_list_sort PRIVATE akseq_audio)
    target_compile_definitions(gate_song_list_sort PRIVATE AKSEQ_HAS_AUDIO=1)
  endif()
  if(TARGET Qt6::Svg)
    target_link_libraries(gate_song_list_sort PRIVATE Qt6::Svg)
    target_compile_definitions(gate_song_list_sort PRIVATE AKSEQ_HAS_QT_SVG=1)
  endif()
  target_compile_options(gate_song_list_sort PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive- /utf-8 /bigobj,-Wall -Wextra -Wpedantic>)
  add_test(NAME gate_song_list_sort COMMAND gate_song_list_sort)
  set_tests_properties(gate_song_list_sort PROPERTIES TIMEOUT 30)
  akseq_deploy_qt_runtime(gate_song_list_sort)

  add_executable(gate_export_dialog
    gate_export_dialog.cpp
    ${CMAKE_SOURCE_DIR}/ui/export_dialog.h
    ${CMAKE_SOURCE_DIR}/ui/export_dialog.cpp
    ${CMAKE_SOURCE_DIR}/ui/aram_pane.h
    ${CMAKE_SOURCE_DIR}/ui/aram_pane.cpp
    ${CMAKE_SOURCE_DIR}/ui/icons.h
    ${CMAKE_SOURCE_DIR}/ui/icons.cpp
    ${CMAKE_SOURCE_DIR}/ui/svg_icons.h
    ${CMAKE_SOURCE_DIR}/ui/svg_icons.cpp
    ${CMAKE_SOURCE_DIR}/ui/theme.h
    ${CMAKE_SOURCE_DIR}/ui/theme.cpp)
  set_target_properties(gate_export_dialog PROPERTIES AUTOMOC ON)
  target_include_directories(gate_export_dialog PRIVATE ${CMAKE_SOURCE_DIR}/ui)
  target_link_libraries(gate_export_dialog PRIVATE akseq_core Qt6::Core Qt6::Gui Qt6::Widgets)
  if(TARGET Qt6::Svg)
    target_link_libraries(gate_export_dialog PRIVATE Qt6::Svg)
    target_compile_definitions(gate_export_dialog PRIVATE AKSEQ_HAS_QT_SVG=1)
  endif()
  target_compile_options(gate_export_dialog PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive- /utf-8 /bigobj,-Wall -Wextra -Wpedantic>)
  add_test(NAME gate_export_dialog COMMAND gate_export_dialog)
  set_tests_properties(gate_export_dialog PROPERTIES TIMEOUT 30)
  akseq_deploy_qt_runtime(gate_export_dialog)

  # The instrument export modal: fixed frame and every control's geometry across all formats, plus
  # visual screenshots for bank/individual and the Japanese catalog.  No file picker or export side effect.
  add_executable(gate_instrument_export_dialog
    gate_instrument_export_dialog.cpp
    ${CMAKE_SOURCE_DIR}/ui/instrument_export_dialog.h
    ${CMAKE_SOURCE_DIR}/ui/instrument_export_dialog.cpp
    ${CMAKE_SOURCE_DIR}/ui/theme.h
    ${CMAKE_SOURCE_DIR}/ui/theme.cpp)
  set_target_properties(gate_instrument_export_dialog PROPERTIES AUTOMOC ON)
  target_include_directories(gate_instrument_export_dialog PRIVATE ${CMAKE_SOURCE_DIR}/ui)
  target_link_libraries(gate_instrument_export_dialog PRIVATE akseq_core Qt6::Core Qt6::Gui Qt6::Widgets)
  target_compile_definitions(gate_instrument_export_dialog PRIVATE "AKSEQ_SOURCE_DIR=\"${CMAKE_SOURCE_DIR}\"")
  target_compile_options(gate_instrument_export_dialog PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive- /utf-8 /bigobj,-Wall -Wextra -Wpedantic>)
  add_test(NAME gate_instrument_export_dialog COMMAND gate_instrument_export_dialog)
  set_tests_properties(gate_instrument_export_dialog PROPERTIES TIMEOUT 40)
  akseq_deploy_qt_runtime(gate_instrument_export_dialog)
endif()

# GENESIS / MEGA DRIVE: the VGM/VGZ command flattener (including n-bit
# compressed PWM data blocks) and the TFI operator exchange.  Fixture-free
# synthetics always run; the four real Sonic-family captures are optional so
# this gate is safe on a checkout without the user's fixtures.
add_executable(genesis_vgm genesis_vgm.cpp)
target_link_libraries(genesis_vgm PRIVATE akseq_core)
target_compile_options(genesis_vgm PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive- /utf-8,-Wall -Wextra -Wpedantic>)
target_compile_definitions(genesis_vgm PRIVATE "AKSEQ_SONIC_DIR=\"${CMAKE_SOURCE_DIR}/Sonic123Gen\"")
add_test(NAME genesis_vgm COMMAND genesis_vgm)
set_tests_properties(genesis_vgm PROPERTIES TIMEOUT 120)

add_executable(genesis_render genesis_render.cpp)
target_link_libraries(genesis_render PRIVATE akseq_core)
target_compile_options(genesis_render PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive- /utf-8,-Wall -Wextra -Wpedantic>)
target_compile_definitions(genesis_render PRIVATE "AKSEQ_SONIC_DIR=\"${CMAKE_SOURCE_DIR}/Sonic123Gen\"")
add_test(NAME genesis_render COMMAND genesis_render)
set_tests_properties(genesis_render PROPERTIES TIMEOUT 120)

add_executable(sample_to_fm sample_to_fm.cpp)
target_link_libraries(sample_to_fm PRIVATE akseq_core)
target_compile_options(sample_to_fm PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive- /utf-8,-Wall -Wextra -Wpedantic>)
target_compile_definitions(sample_to_fm PRIVATE "AKSEQ_SONIC_DIR=\"${CMAKE_SOURCE_DIR}/Sonic123Gen\"")
add_test(NAME sample_to_fm COMMAND sample_to_fm)
set_tests_properties(sample_to_fm PROPERTIES TIMEOUT 120)

# Samples-to-FM / Genesis routing regressions: one-shot DAC loop policy, 8-track
# FM+PSG allocation without dropped notes, explicit track routing, PSG instrument
# envelope, and the 90% YM2612 hard-pan threshold.
add_executable(genesis_routing genesis_routing.cpp)
target_link_libraries(genesis_routing PRIVATE akseq_core)
target_compile_options(genesis_routing PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive- /utf-8,-Wall -Wextra -Wpedantic>)
add_test(NAME genesis_routing COMMAND genesis_routing)
set_tests_properties(genesis_routing PROPERTIES TIMEOUT 120)

add_executable(bank_instrument_model bank_instrument_model.cpp)
target_link_libraries(bank_instrument_model PRIVATE akseq_core)
target_compile_options(bank_instrument_model PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive- /utf-8,-Wall -Wextra -Wpedantic>)
add_test(NAME bank_instrument_model COMMAND bank_instrument_model)
set_tests_properties(bank_instrument_model PROPERTIES TIMEOUT 60)

add_executable(sor_driver sor_driver.cpp)
target_link_libraries(sor_driver PRIVATE akseq_core)
target_compile_options(sor_driver PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive- /utf-8,-Wall -Wextra -Wpedantic>)
target_compile_definitions(sor_driver PRIVATE "AKSEQ_SOR_DIR=\"${CMAKE_SOURCE_DIR}/SoR123\"")
add_test(NAME sor_driver COMMAND sor_driver)
set_tests_properties(sor_driver PROPERTIES TIMEOUT 120)

add_executable(security_audit_tests security_audit_tests.cpp)
target_link_libraries(security_audit_tests PRIVATE akseq_core ${AKSEQ_ZLIB_TARGET})
target_compile_options(security_audit_tests PRIVATE $<IF:$<BOOL:${MSVC}>,/W4 /permissive- /utf-8,-Wall -Wextra -Wpedantic>)
add_test(NAME security_audit COMMAND security_audit_tests)
set_tests_properties(security_audit PROPERTIES TIMEOUT 30)
