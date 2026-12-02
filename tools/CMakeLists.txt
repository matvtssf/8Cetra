add_executable(psfinfo psfinfo/main.cpp)
target_link_libraries(psfinfo PRIVATE akseq_core)

# ff5tempo - the FF5 tempo census: the operand the decoder recovers per ROM song, whether it was
# RECOVERED or DEFAULTED, and the BPM/period the converter emits. Exists because the user reports
# FF5 tempo as inconsistent and the two candidate causes (a per-song fallback vs a uniform scale
# error) are told apart by exactly these columns.
add_executable(ff5tempo ff5tempo/main.cpp)
# std::fopen is correct here and the C4996 deprecation is MSVC's opinion about a portable C API, not a
# defect: this tool reads a ROM and writes nothing, so there is no overflow to guard. Silenced for THIS target
# only, with the reason, rather than project-wide where it would hide a real fopen_s case later.
target_compile_definitions(ff5tempo PRIVATE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(ff5tempo PRIVATE akseq_core)

# ff4import - a Super Famicom .spc snapshot plus a Final Fantasy VII .minipsf container in, a FF7 PSF
# playing FF4 music out. Kept separate from psfinfo because psfinfo only ever answers questions about a
# file that already exists, while this one produces a new artifact by combining two sources.
add_executable(ff4import ff4import/main.cpp)
target_link_libraries(ff4import PRIVATE akseq_core)

# ff6census - decode every FF6 ROM song and print four counts per song beside the committed research
# census. The comparison is over 77 songs, so it is a measurement before it is an assertion: this prints
# WHICH song and WHICH column disagreed, where a test could only say that one of them did.
add_executable(ff6census ff6census/main.cpp)
target_link_libraries(ff6census PRIVATE akseq_core)

# snes_lfo_sweeps - one-note LFO fixtures for the FF4/FF5/FF6 output drivers. Exports a synthetic
# one-note song with a vibrato through the real driver onto the user's own unmodified .spc snapshot,
# patches the driver-opcode operands to an exact grid (the exporter's own inverse law is what is under
# test, so it must not choose them), and verifies the written bytes before saving. docs/82 section 3.
add_executable(snes_lfo_sweeps lfo_oracle/snes_lfo_sweeps.cpp)
target_link_libraries(snes_lfo_sweeps PRIVATE akseq_core)

# ff6_spc_dump - decoded FF6 .spc events with ticks, so a DSP trace's wall times have a time base.
add_executable(ff6_spc_dump lfo_oracle/ff6_spc_dump.cpp)
target_link_libraries(ff6_spc_dump PRIVATE akseq_core)

# ittool - Impulse Tracker (.it) report: container, import census, export, round trip and corpus sweep
# (docs/138). There is no IT player on this machine, so the user's own 469-module corpus plus
# write->read->import round trips are the measurement; this tool prints WHICH file/column disagreed, which
# a test can only report as "one of them did".
add_executable(ittool ittool/main.cpp)
target_link_libraries(ittool PRIVATE akseq_core)


if(MSVC)
  target_compile_options(psfinfo PRIVATE /W4 /permissive-)
  target_compile_options(ff4import PRIVATE /W4 /permissive-)
  target_compile_options(ff5tempo PRIVATE /W4 /permissive-)
  target_compile_options(ff6census PRIVATE /W4 /permissive-)
  target_compile_options(snes_lfo_sweeps PRIVATE /W4 /permissive-)
  target_compile_options(ff6_spc_dump PRIVATE /W4 /permissive-)
  target_compile_options(ittool PRIVATE /W4 /permissive-)
else()
  target_compile_options(psfinfo PRIVATE -Wall -Wextra -Wpedantic)
  target_compile_options(ff4import PRIVATE -Wall -Wextra -Wpedantic)
  target_compile_options(ff5tempo PRIVATE -Wall -Wextra -Wpedantic)
  target_compile_options(ff6census PRIVATE -Wall -Wextra -Wpedantic)
  target_compile_options(snes_lfo_sweeps PRIVATE -Wall -Wextra -Wpedantic)
  target_compile_options(ff6_spc_dump PRIVATE -Wall -Wextra -Wpedantic)
  target_compile_options(ittool PRIVATE -Wall -Wextra -Wpedantic)
endif()

# gc_bake_probe - GC hub material -> PSX bake -> decode round trip, per sample (IT-driver corruption hunt).
add_executable(gc_bake_probe gc_bake_probe/main.cpp)
target_link_libraries(gc_bake_probe PRIVATE akseq_core)
