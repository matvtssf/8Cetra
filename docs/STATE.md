# STATE — where 8Cetra is right now

**This file is the current state** (through "Where the audit stands"); the dated round log that used to live
below that point — everything from "Where the output-driver round stands (started 2026-10-18)" down — was
moved verbatim to `docs/archive/STATE-round-log-through-2026-11-07.md` on 2026-11-07 and is evidence, not
current state. Long-form history lives in `docs/` and `docs/archive/`; the closed 2026-10-17 audit programme is
`docs/audits/07-fix-status.md`, and today's workspace record is
`docs/audits/09-workspace-cleanup-audit-2026-10-25.md` §12. If a document disagrees with this file about what is
current, this file wins; if it disagrees about a measurement, the measurement's own document wins.

**2026-12-31 (RELEASE 0.8.26 — SNESMOD SPC INPUT, SONIC CD FM, VGM PARITY):** Published `v0.8.26` =
`bde7d6eb`, notes `docs/releases/0.8.26.md`,
<https://github.com/matvtssf/8Cetra/releases/tag/v0.8.26>. The release ships the 18 commits since `v0.8.25`
(16 code commits plus the 0.8.25 release-record commit and this release prep): SNESMOD SPC input with the
49/49 corpus decoder, bank builder, hub projection, native S-DSP/bridged playback and Song List preview;
Sonic CD `MDINIT.MMD` 78 FM SFX sequence tracks; Genesis YM2612/PSG renderer calibration; VGM/VGZ input
parity with the original ROM/ISO drivers; cross-driver SNES and FF7→FF4 export/arrange parity;
Konami→PSF drums and Arrangement sample visibility; Add Effect Sample Offset/FF7 Sustaining; read-only
Genesis export refusal. The anonymous `releases/latest` returned `v0.8.26` (not draft, not prerelease) with
five assets and a body matching `docs/releases/0.8.26.md` (4,354 chars). Windows
`8Cetra-0.8.26-win64.zip` is 27,202,771 B, SHA-256
`17d6626bad6a282111bb092ffff710881cdbe592f4d040e190e74bfe6a5cbacb`, 61 entries / 60 files / 24 library
files, with a 59-entry `files.json` (9,814 B, SHA-256
`6b1ecd7e5fdcfa346ae0b5615401df0169baca43ce33edc7fe123c5b81883422`); macOS
`8Cetra-0.8.26-macos-x86_64.zip` is 33,821,542 B, SHA-256
`600da52f7b75a44464df0fcd87f2a310e136f1a73b20953508c1e33c3f147eb7`, 111 entries / 71 files / 24 library
files, no legacy `banks/` copy. The Windows package passed all isolated checks (import audit, launch +
screenshot, `--selftest-edit`, `--selftest-ui`, en/ja `--ui-strings` 497/497, instrument catalogue), reports
`8Cetra 0.8.26`, and its live update check prints `decision=up-to-date available=0.8.26` (exit 3). The macOS
bundle was built on the Ventura VM (12.7.6, x86_64, Apple Clang 14, Qt 6.7.3) from `bde7d6eb`: reconfigure
plus `cmake --build ~/build-mac --target akseq-qt` 330/330 targets, then `sh tools/package_mac_release.sh`:
binary and `Info.plist` 0.8.26, 497/497 UI strings in both locales, instrument catalogue PASS, zip `unzip -t`
clean; it was transferred over mac_bridge in 3 MB base64 chunks and matched the local hash. Full release
record in `docs/146-self-update.md` section 8; tag `v0.8.26` at `bde7d6eb`.

**2026-12-28 (RELEASE 0.8.25 — SNES SPC EXPORT AFTER ARRANGE TO DRIVER):** Published `v0.8.25` = `69f59e4a`,
notes `docs/releases/0.8.25.md`, <https://github.com/matvtssf/8Cetra/releases/tag/v0.8.25>. The release ships the
one code commit since v0.8.24 (`9d1adb8a`): fixing SNES SPC export after Arrange to Driver (FF4->FF6 and
cross-driver arrangements) by tracking target bank image provenance, populating unmapped used programs, clearing
stale source BRR/dir offsets on bank import, writing per-slot tuning/ADSR tables via `writeTargetSlotTables`,
skipping FF4 GAIN->ADSR bake for non-FF4 banks, and supporting supplied-base/transcode fallbacks with regression
tests in `testArrangedTargetBankExport()`. Windows users on 0.8.24 can update in-app via Help -> Check for Updates
(0.8.23 and earlier still need one manual Windows ZIP install). The anonymous `releases/latest` returned v0.8.25
with five assets; all five were downloaded again and matched both local files and GitHub's SHA-256 digests.
Windows `8Cetra-0.8.25-win64.zip` is 27,147,848 B, SHA-256
`a68e63d523e50b51905cda5fb6525cd7205d5e588eef990e9ec9ec2fa10e9a02`, 61 entries / 60 files / 24 library files,
with a 59-entry `files.json` (9,814 B, SHA-256
`f82ca47cb63bb49459ff0a9329cd87d02c2c54f42b1f7adef4cf2ffa7447ce2c`); macOS `8Cetra-0.8.25-macos-x86_64.zip` is
33,749,414 B, SHA-256 `f0bd91414683f20acaf8b649fae021c8d5ce203ce2fadd982465610583eb97c7`, 111 entries / 71 files /
24 library files, no legacy `banks/` copy. The Windows package passed all isolated checks (import audit, launch +
screenshot, `--selftest-edit`, `--selftest-ui`, en/ja `--ui-strings` 497/497, instrument catalogue), reports
`8Cetra 0.8.25`, and exported FF4 SPC -> FF6 Arrange to a 65,920 B `.spc` that reopened cleanly; the macOS bundle
built on the Ventura VM reports 0.8.25 (binary and `Info.plist`), 497/497 UI strings in both locales, its
instrument catalogue check passed and the zip passes `unzip -t`. The packaged Windows exe's live update check
prints `package=.../8Cetra-0.8.25-win64.zip` and `decision=up-to-date` (exit 3) while the live asset order still
lists macOS first. Full release record in `docs/146-self-update.md` section 8; tag `v0.8.25` at `69f59e4a`.

**2026-12-27 (RELEASE 0.8.24 — STREETS OF RAGE 1-3, GENESIS FIXES, WINDOWS UPDATER FIX):** Published `v0.8.24`
= `8d367970`, notes `docs/releases/0.8.24.md`, <https://github.com/matvtssf/8Cetra/releases/tag/v0.8.24>. The
release covers the 16 commits since v0.8.23: Streets of Rage 1-3 original-driver import with music/SFX catalogues,
full-song loops, software/hardware LFOs, driver pitch bends and YM2612 volume automation (SoR3 at its 60 Hz
cadence with 10 kHz DAC); Genesis SN76489 noise/period/level and mix-box fixes; SMPS slurs and fast SFX pitch
bends; YM2612 ADSR in the envelope matrix and PS1 SPU-ADPCM FM baking; per-song Genesis BPM estimation; and the
Windows updater fix that selects `-win64.zip` and pairs its exact `.sha256` even when GitHub lists the macOS
archive first. Because older updaters still read the first `.zip`, the release notes tell 0.8.23-and-earlier
Windows users to install 0.8.24 manually once. The anonymous `releases/latest` returned v0.8.24 with five assets;
all five were downloaded again and matched both local files and GitHub's SHA-256 digests. Windows
`8Cetra-0.8.24-win64.zip` is 27,146,202 B, SHA-256 `c87ed279f30fb21e71bd1df72cf5e8d96b8595f610c5b30a24d4aeb390fd5c9d`,
61 entries / 60 files / 24 library files, with a 59-entry `files.json` (9,814 B, SHA-256
`400f3c22fa495de9d6d5ee9b0fa309e7d595379c23cfa082f3da8385136d1c76`); macOS
`8Cetra-0.8.24-macos-x86_64.zip` is 33,747,956 B, SHA-256
`f0d3652b991eb4139eafc5b27d9db251f8153e8954ebc91e1ebb2700b7b8921d`, 111 entries / 71 files / 24 library files.
The Windows package passed the isolated import audit, launch + screenshot, `--selftest-edit`, `--selftest-ui`,
en/ja `--ui-strings` 497/497 and instrument catalogue; the macOS bundle built on the Ventura VM reports 0.8.24
(binary and `Info.plist`), 497/497 UI strings in both locales, its instrument catalogue check passed and the zip
passes `unzip -t`. The packaged Windows exe's live update check prints
`package=.../8Cetra-0.8.24-win64.zip` and `decision=up-to-date` while the live asset order still lists macOS
first. Full release record in `docs/146-self-update.md` section 8; tagging `v0.8.24` at `8d367970`.

**2026-12-27 (GENESIS SLURS, YM2612 MATRIX, SAMPLED CONVERSION, SFX PITCH BENDS):** Green Hill's SMPS
hold/slur retunes now survive import as slurred hub notes (per-source-channel FM/PSG rows fix the FM3/DAC slot
collision that truncated notes), the YM2612 envelope law is in the cross-system ADSR matrix
(`docs/214`), and Genesis FM rows bake into a real PS1 SPU-ADPCM bank for sampled targets. `--export-it` on the
Sonic 1 ROM wrote 38 samples / 5,463,074 B (33 baked FM samples, all non-silent); `--export-psf` to ff7 fitted
the 1,173,568 B bake to the 483,200 B host budget (18/38 articulations, ledger in the report) and wrote a
self-contained 717,260 B PSF that re-imports. Genesis importers are image-less (`length` no longer holds a tick
count). DAC/PWM rows audition in the Samples/Instruments tabs through `GenesisRenderer`. Sonic 1 SFX keep
their fast driver detune/modulation bends as slurred retunes (27/49 SFX; `0xA8` is 39 notes / 38 slurred, one
attack in the renderer); `docs/250` §250.9 and `docs/251` §251.14 record the measurements. Core tests:
`genesis_render` all checks passed, `envelope_matrix` 100/100.

**2026-12-27 (PSG NOISE TUNING):** the SN76489 noise LFSR was a 15-bit 0/1 LFSR and its
periodic mode toggled one bit per shift (a square at shift-rate/2). The Sega VDP PSG is a
16-bit register reset to 0x8000; white noise feeds back taps 0x0009 (bit 0 XOR bit 3) and
periodic noise rotates it (one pulse per 16 shifts). `testPsgNoiseTuning` measures the
rendered transition rate: NF0 periodic 7040.9 -> 882 transitions/s (about 880 expected on
the AKAO semitone grid), NF3 periodic 442.3 -> 55.28/s (tone-3 period 0x100). NF0..2
still store shift-rate/8 pitch and the renderer still applies the ×8 phase scale; the two
cancel. See docs/250 §250.10.

**2026-12-27 (PSG VOLUME/MIX):** GenesisRenderer squared every PSG/sample channel gain
(it copied `effectiveGain` into the per-sample smoothed envelope while also carrying it in
`leftGain`), turning the SN76489's 2 dB volume steps into 4 dB steps, and PSG used an
arbitrary 0.16 full-scale box against the YM2612's 14-bit full scale. The smoothed envelope
is now a 0..1 fade only, and `psgBox` is 4608/8192 = 0.5625 (one SN76489 channel at volume
0 against the YM2612's 14-bit clip; Picodrive's mix reference). `testPsgVolumeGain`:
volume-0 left peak 0.397748, volume-6/volume-0 = 0.251969 for both tone and noise. Green
Hill 4 s PSG/FM solo RMS = -5.4 dB (was -16.3 dB after only the double-gain fix), full-mix
RMS 0.3923 -> 0.4313, peak 1.0. See docs/250 §250.11.
Sonic 2 Song 2 (driver id 0x82) measured after the same fix: PSG/FM solo RMS 0.0619/0.2032
= 0.305 (-10.3 dB) over 4 s and 0.0953/0.1806 = 0.528 (-5.6 dB) over 8 s;
`testSonic2Song2PsgLevel` pins the 4 s ratio. The normal exe was relinked at 6:25 PM after
the user's old 17:51 session closed.

**2026-12-27 (SONIC 2 NOISE MAX RATE):** the Song 2 hi-hat still sounded very low pitched
because the driver writes tone-3 period 0 (`C0 00`) before noise control `E7`; on the Sega
VDP PSG period 0 is the maximum rate (Sonic 2's `zPSGFrequencies` deliberately uses it for
the noise hi-hat), while our importer's `0 -> 0x400` fallback gave 109.34 Hz. Period 0 now
maps to period 1 (111.86 kHz), every noise mode is stored at shift/8 (renderer ×8), and
the maximum-rate key clamps to 127. Song 2's noise notes are now 127.00;
`testPsgNoiseTuning` measures 22,140.5 transitions/s for NF3 period 0 (vs ~100/s before)
and still 55.28/s for period 0x100. `genesis_render` all checks passed.

**2026-12-27 (NOISE LEVEL TRIM):** after the tuning fix the user found Song 2's noise a
bit too loud. Max-rate noise shifts at ~100 kHz, above the output sample rate; the real
chip's band-limited RMS is sqrt(sampleRate/shiftRate) lower. psgSample now applies that
gain (0.663 at 44.1 kHz for key-127 max NF3): normal-rate noise left peak 0.397748,
max-rate 0.263673 (-3.6 dB). Song 2 PSG/FM solo RMS 4 s 0.305 -> 0.223 (-13.0 dB),
8 s 0.528 -> 0.395 (-8.1 dB); tones untouched. `testPsgNoiseTuning` pins the peaks and
ratio; `testSonic2Song2PsgLevel` still passes. Normal exe rebuilt at 6:44 PM.

**2026-12-27 (RELEASE 0.8.23 — MEGA DRIVE / 32X / SEGA CD, KONAMI SNES, DRUM EXPORT):** Published `v0.8.23`
(tag moved to `ebb24e2d` for the packaging fix below), notes `docs/releases/0.8.23.md`,
<https://github.com/matvtssf/8Cetra/releases/tag/v0.8.23>. The repository is public and the anonymous
`releases/latest` returned v0.8.23 with five assets; all five were downloaded again after the packaging replacement
and matched both the local files and GitHub's SHA-256 digest. Clean releases: Windows `8Cetra-0.8.23-win64.zip` is
27,072,729 B, SHA-256 `3fc19f9a081784bed74d6833db9f468bc8d0ec66aaf7bb1fcf040f40a7c2dfa9`, with 59 manifest entries;
macOS `8Cetra-0.8.23-macos-x86_64.zip` is 33,670,615 B, SHA-256
`a213ff409bbbf921aac7d4f509a8b0ddb24becf36ff3e9630fa06b9832210072`. The first upload's packages swept in gitignored
local fixtures under `library/` (14 game ROMs / 27.06 MB and PSF data in Windows; the Mac bundle also had a stale
second `library/` copy and a `banks/` copy). Commit `ebb24e2d` makes `tools/package_dist.ps1` copy only git-visible
library entries and reject non-project extensions, adds `tools/package_mac_release.sh` (extract `library/` from
`git archive HEAD`, one copy, no legacy `banks/`), and adds fixture gates to `tools/publish_release.ps1`; the five
v0.8.23 assets were replaced via the GitHub API. The clean packages have 24 library files each and no ROM/PSF
fixtures or legacy `banks/` copy; Windows is 60 files / 25.8 MB and the Mac zip 71 files / 32.1 MB. The About
dialog's description and Acknowledgements (and both READMEs) now include Mega Drive / Sega CD / 32X and credit the
Sonic Retro disassemblies, mstan's recompilations, ChaotixRecompiled's MIT 68000/Z80 interpreters and
SMPSPlay/VGMPlay; the README download block, docs index and user-visible `docs/driver-status.md` were updated.
The release covers the 25 commits since v0.8.22: original-driver Sonic 1/2/3/Chaotix/Sonic CD loads with true game
DAC/PWM/RF5C164 samples, SFX catalogues and full-song loops; VGM/VGZ import, FM instrument editor/bake and VGM
export; Konami SNES N-SPC and Contra III/Dracula X V1–V6 support (docs/252); grouped drum-record export and SFZ fixes
(45615ebb); FF6 preview-leak fix. Version/build number 0.8.23 (was 0.8.22); the packaged exe reports `8Cetra 0.8.23`.
Windows package self-checks (import audit, launch + screenshot, `--selftest-edit`, `--selftest-ui`, en/ja
`--ui-strings` 497/497, instrument catalogue) all PASS. macOS build on the Ventura VM: 324/324 targets, binary and
`Info.plist` 0.8.23, `--ui-strings` 497/497 both locales, instrument catalogue from the clean bundle PASS, expanded
About screenshot inspected, zip passes `unzip -t`. Full release record in `docs/146-self-update.md` section 8.

**2026-12-27 (MEGA DRIVE / 32X / SEGA CD ORIGINAL-DRIVER CORRECTION):** docs/250/251. Sonic 1 executes its
original 68k SMPS driver (`54efd1c0`), Sonic 2 its SAX-uploaded Z80 driver (`e82909a4`), Sonic 3 its literal Z80
Type 2 image (`1ecef9cf`), Chaotix its literal Z80 driver + companion block, and Sonic CD an ISO bank's original
SMPS-PCM 68k driver. Game loads use the game's own sequence, sample tables and sample bytes: Sonic 1 DAC
Kick/Snare/Timpani (Kosinski Z80 driver), Sonic 2's seven JMan samples via `zCurDAC`/`SavedDAC`, Sonic 3's banked
DAC records via `zDACIndex`, Chaotix's four PWM voices from the ROM `0x58000` table (with the 68k read-and-clear
of the `0x1BF7` mailbox), and Sonic CD's nine `SNCBNK*.BIN` banks (9/9 music, 70/70 real PCM SFX; blank/Unknown
rows omitted). The earlier per-write YM2612 DAC clips and the Chaotix mixed 22 kHz PWM stream are no longer
produced on game paths; VGM/VGZ remains an explicit import and test oracle only. The 32X VU budget is now 14
(6 FM + 4 PSG + 4 PWM). Sonic CD `.iso` is claimed before the PSX scanners, lists bank music + PCM SFX in the
modal, and previews both through the `segacd` engine (selftest `sonic-cd-iso music` / `sfx` PASS; headless ISO
open shows 7 tracks). Removed the `.wav` open-as-Stream route; WAV stays a Samples-tab sample import. Fixed the
"Sonic 1 is Final Fantasy 6" report (dialog carries its source path; regression `sonic-after-ff6`). Names that
are human-readable (Sonic 2 Kick/Snare/... and Sonic CD bank/stage labels) come from the decompilations, not ROM
strings; Sonic 3 and Sonic CD sample rows are numeric.

**2026-12-27 (GENESIS FULL-SONG LOOPS, 4/4 METER, SN76489 DECODE):** docs/250 §250.8 / docs/251 §251.13.
The Sonic loaders' 8 s preview / 12 s load caps (and 60 s importer guard) were what ended every song early;
music now has a 300 s detection budget.  Each of the five drivers exposes its music-track state (data
pointers, playback flags, stack pointer, loop counters/call stack) each frame; the shared `driver_loop.h`
stops at a full-state repeat and writes real loop markers.  Measured loops: Sonic 1 GHZ 14.45..91.25 s,
Sonic 2 id 0x81 23.72..65.07 s, Sonic 3 id 0x03 18.95..75.77 s, Chaotix Door Into Summer 67.33..134.67 s,
Sonic CD Palmtree 2.03..86.59 s; the test asserts end > 12 s and loop >= 20 s.  `Builder::finish` now
inserts `0xFD TimeSignature {48,4}` + `0xFE Measure {1,0}` at tick 0 (the drivers have no meter command).
The SN76489 capture's latch decode was wrong (volume writes became tone periods, channel-1 volumes became
noise control); it now uses the real latch map.  Noise NF 0..2 = clock/(512<<NF); NF3 follows tone 3
clock/(32*period); renderer phase scales 8 for stored NF0-2 and 1 for NF3, with tone-3 period retuning.
`testSn76489RegisterDecode` pins keys 69/69/81; the real Green Hill VGM now yields 5 FM + 3 PSG tracks;
Sonic 1 1 s = 5 tracks/31 notes, Sonic 2 4 s = 9/101, Sonic 3 2 s = 9/179, Chaotix 4 s = 10/259,
Sonic CD unchanged 5/15.  genesis_render all checks passed; headless Sonic 1 and Sonic CD opens show 4/4
and one loop region; all five families' modal SFX previews PASS in `--selftest-songlist-preview`.

**2026-12-26 (KONAMI SNES SUPPORT — N-SPC SCIV/TMNT IV + KONAMI SPC700 V1–V6 CONTRA III/DRACULA X):** docs/252. Added both Konami SNES SPC700 drivers: `konaminspc` expands the existing N-SPC reader (`NinSpcProfile::Konami`) for Super Castlevania IV (36 SPCs, 35 ROM songs, 109 resident SFX) and TMNT IV (42 SPCs, 29 unique ROM songs, 48 resident SFX), backed by byte-exact Konami LZSS decompression (`konami_lzss`); `konamisnes` (`SourceDriver::KonamiSnes`, `AkaoVersion::KonamiSnes`) adds Konami's proprietary V1–V6 SPC700 driver (`konami_spc`, `konami_to_akao`) for Contra III (V1: 15 SPCs, LoROM cartridge, 93 resident SFX) and Castlevania: Dracula X (V6: 20 SPCs, `(5,5,2)` opcode widths, 77 resident SFX). Both targets resolve to their own playback-only pending rows so no Konami session falls back to FF7.

**2026-12-20 (EFFECTS-DESTINATIONS CAPABILITY AUDIT - the owner: "fix the effects destination modal details (audit and update with actual driver capabilities). I'm noticing one n64 driver saying it plays through the FF7 driver which isn't true anymore"):** docs/247. The modal asked `canBakeFor()` ("can this build write AKAO VERSION_1_0 bake events?") and so told every other registered writer - N64, FF8, FF9, FF4/5/6/CT/RD, the SD2/Suzuki/Lufia/N-SPC families, FFX, IT - that it had "no output encoder - imported songs play through the FF7 stream". The verdict now comes from the output-writer registry: `native` / `encoded` / `playbackOnly` (gc, xgpsx, capcomv3 read-only) / `noEncoder` (the sentence names the real conversion target: ff1-3 -> ff7, PSX source-only + DS + FFT + PE -> ff9, smas -> smw, mmx1/2 -> capcomv3, supermetroid -> ff7). The table now names each driver's own storage (N64 MML volume/pan/reverb + soundfont bank envelope/key zones; IT instrument envelope/keyboard map; JAS/IBNK; WD region ADSR/keys; SBNK records; N-SPC/Suzuki slots) instead of FF7 model opcodes; `driverSupportsNativeMultisample` moved into config/driver.h and DS rows ff3ds/ctds now agree with ff4ds/nds; the modal's N64 capability line reads 16-24 virtual voices from the measured note pool. New `driver_capabilities` ctest (39-driver matrix, 0 failures) + `--selftest-ui` builds the real dialog and checks 39/39 application words; screenshots `scratch/shots/instdest-n64.png` (no FF7-stream sentence, NATIVE bank rows, 16-24 virtual voices). 20 historical docs carry a dated capability-audit banner; docs/81, docs/77/83/84/86/167/194/195, driver-status (PE -> FF9, XG -> xgpsx), README/README.ja and the docs index point at docs/247. Verified with `instrument_standard` (423 checks), `instrument_bake`, `target_effects`, `driver_registry`, `multisample_bake`, `--selftest-ui` and `--ui-strings` (en/ja).

**2026-11-28 (IMPULSE TRACKER CUTOFF/RESONANCE - the format/model half of the owner's "utilize those tabs for
importing/exporting cutoff/resonance"):** docs/221. `Zxx` is IT's MIDI-macro command, so the container now
decodes the 4,896-byte embedded macro block (153 x 32 fields) or constructs IT's default configuration
(`SF0 = F0F000z` cutoff, `Z80`-`Z8F` resonance in 16 steps), and the new evaluator resolves `SFx` selection,
`Z00`-`Z7F` parametered macros and `Z80`-`ZFF` fixed macros into cutoff/resonance/reset commands, including the
internal `F0F000xx`/`F0F001xx` messages and `FA`/`FC`/`FF`. The importer emits the model's `0xE1`/`0xE2`
events (owner's tester `rocksolid.it`: 15,977 Z sites -> 6,292 cutoff + 22 resonance; 11 IFC/IFR instruments,
2 filter envelopes, 36 instruments with their 25-point envelopes), `config::Instrument` carries IFC/IFR with
bit-7 "use this value" plus the three envelopes (pitch = cutoff mode), and the writer puts the Zxx cells, the
`Z80-ZFF` 1:1 macro block and the IMPI envelopes/filter back. Round-trip measured: counts identical,
`"Syn long Res"`'s 11-point filter envelope and its IFC/IFR survive. New **Cutoff** and **Resonance** effect
tabs (lanes in the tracker's 0..127 units), and an Instruments-tab Volume/Pan/Pitch node editor with CUTOFF
MODE and INITIAL FILTER. The AUDIO half landed concurrently in the other task's `98cf603f`/`d2e1915e`
(`play::ResonantFilter`, `SdspEngine` per-voice filter events, the central `hub::HubFilterPoint` lane, and
`projectPsxSequence` mapping these commands), so the model now feeds a filter that sounds; this round did not
re-render an IT module through the software mixer to measure that end of the chain. One real lane defect was
found and fixed: a resonance-only move (`Z8x`) was projected with `cutoffHz = 0`, which the engine reads as
the key-tracked corner on the note, so a resonance change retuned the filter; and a cutoff-only move reset the
lane's resonance to zero, so on a cutoff sweep the resonance never landed. The projection now carries the other
field forward on a partial move (`tests/psx_projection.cpp`; rocksolid's lane: 6,314 points, 1,756 with
resonance, 8 tracks), and the rocksolid round trip compares every cutoff/resonance value, not just counts.
Two further fixes in the same round: `SdspEngine::reset()` now clears the filter cursor and per-track state,
so a seek's pre-roll replays activation/resonance instead of starting from the old cursor; and
`projectPsxSequence` now projects the model's `0xD8` tuning (IT's E/F and volume-column pitch bends, previously
dropped by the hub) into zero-duration pitch slides for the sounding note and each later note, with 0xA4 ends
including the tuning. NNA work (docs/221 §7): `config::Instrument` carries NNA/DCT/DCA/fade-out, the
Instruments tab edits them for an IT model, the writer restores them, and the importer lets NNA 1 one-shot
notes (3,199 on rocksolid, including the 909 Crash) ring for their natural sample length instead of cutting
them at the next note; looped samples under NNA 1 stay cut and are named in the diagnostics. The cutoff
"crumpled paper" remains open: the software-mixer baseline (docs/221 §8) shows no sample-to-sample clicks
and NNA on/off identical; the roughness is the `ResonantFilter` receiving a coefficient set per IT cutoff
event with no sample-rate ramp, and that header is checked out by another agent's N64 claim. Open: the lane draws the
COMMANDED cutoff, not the cutoff-envelope-modulated value, an edited instrument envelope changes the exported
module rather than the already-baked per-tick automation until re-import, and the instrument's initial
IFC/IFR filter is stored/displayed/exported but not applied by playback (the lane starts at the first pattern
command).

**2026-11-21 (A TWILIGHT PRINCESS SONG CONVERTED TO IMPULSE TRACKER - user: "all the instrument names are using
FF7 instruments?? I thought we stopped making FF7 Akao the basis of the hub format? I also thought we fixed cross
platform conversions? The tempo for the music is slower etc too"):** docs/219. Two measured, unrelated faults,
neither of them in the IT writer. **Tempo:** TP `shop04.bms` (GC song 139) exported as `speed=1 tempo=203` =
**121.93 BPM** against a hub saying 128.00 - 5 % slow - because the GC/Wii display model states its tempo with a
16-bit AKAO period at the hub's 120 ppq, where that field saturates at 121.93 BPM, and the import clamped
silently. `exportItModule` now takes the session hub's own `realizePsxSequence` projection (48 ppq, the hub's
tempo map) when the document's tick base is not `akao::kPpqn` - the same realization the PSF writers have had
since docs/207 - so the module now reads `tempo=128` and runs its real 48.74 s; and the GC import COUNTS the
saturated tempo points instead of clamping them in silence (docs/217 §217.8's rule). **Names:** the `.it` never
had FF7 names - the session model did, because changing the output driver to Impulse Tracker ran
`rebuildInstrumentModelFromTargetManifest`, which rebuilds from the FF7 name seed plus the FF7 catalogue for
EVERY target, and `it` has no sound library at all by design. `targetHasSoundLibrary` is now the one home of that
exception and a loaded document's own instrument list (GC/Wii, N64, `.it`) survives a target change: measured
`INSTRUMENTS (128)` FF7 names before, `INSTRUMENTS (4)` `GC bank 11 program 0/190/7/120` after, with the guard
disabled to prove the check is not vacuous. New seam `--driver-change <id>` runs the Change button's own
`onDriverChange` AFTER the load - the pre-load `--output-driver` never took that path, which is why docs/206's
export audit could not see this. **Samples (the owner's same-day follow-up "samples are still wrong when
converted to IT"):** the tempo-correct module still had 4 samples, the lead instrument mapped 120 of 120 keys to
NO sample and 612 of the hub's 876 notes played a melodic slot transposed, because (a) the writer collected only
the articulations a PROGRAM event names, never the ones an exported instrument's key map names, (b) the
GameCube/Wii model numbers its samples by the hub's own list (684) against a 115-articulation bank, so it cannot
be joined to this bank at all and the shell now stops handing it over, (c) the bake publishes kit rows with
`percussionIndex` that the 64+key program region reaches only half of, so percussion now resolves by the bank's
own kit row at the row's unity pitch (sharing the bank route's instrument instead of duplicating it), and (d)
the polyphonic lane split, refused for the PSF route by a track-index-keyed bake, is ON for this writer: 739 ->
**876 of 876** notes. Measured after: 19 instruments / 17 samples / 876 note cells / 14 drums all at unity /
tempo 128; FF7 `101 The Prelude` -> IT still 159,856 bytes byte-for-byte. Open: in-session playback on a
model-reading target is still 121.93 BPM (the mixer reads the model, and the hub's sample ids cannot drive it);
the GC hub's loop reads `1766..1766` at 48 ppq, start equals end, so the module carries no `Bxx`.

**2026-11-20 (THE INPUT-DRIVER EDIT AUDIT - user: "cannot move: insertControlEventBytes: this document is written
in its source driver's own bytes, not AKAO's … every input driver should be checked for that error, fixed, and
then that error should be erradicated"):** docs/216. The refusal was the 2026-11-12 stop-gap that made every
source-byte document's effect rack read-only, and the gesture that produced it was a **Lufia** note drag:
`edit::isSourceByteDocument` listed N-SPC/Suzuki/NES by name and Lufia had been forgotten, so the pitch drag took
the AKAO branch into `insertControlEventBytes`. The predicate is now `driver != Akao`; the five AKAO byte
primitives and the note primitives DISPATCH to a new `edit/source_control` model-field layer (move/delete/
operand/replace/insert) and to `source_notes`' per-driver note-byte laws (N-SPC command byte, Suzuki
duration/note-index pair, Lufia's resolved key or `0x80|key` with the duration byte untouched, NES key-only); the
Lufia decoder fills `deltaTime`; the rack's insert/stroke and Insert ▸ Tempo/Metre route through the dialect
(N-SPC tempo law `BPM = 625*operand/256`); and the refusal sentence is deleted. The first real Lufia edit also
exposed a pre-existing use-after-free: `Playback::load` freed the native S-DSP engine before `stopAudio()` joined
the device thread — the engine teardown now happens after the join. Measured with `--selftest-ui` on Lufia II 101,
SMW 005, SD3 101, FF1 (NES) and FF7 101 against the old deployed binary: **zero refusal strings in every family**,
Lufia's real-mouse group drag PASSes (2 notes moved, ends held), and the pre-existing NES/AKAO drag results are
unchanged. Fixture-free coverage in `tests/source_notes.cpp` (five drivers × every gesture) and the inverted
`tests/lufia_spc.cpp` pin. Named residuals: NES's tick-authoritative drags, the Lufia bridge's missing model
binding (the Lufia note-drag check reports "not measured"; the group drag runs), and Lufia/Suzuki/NES effect-tab
add/delete capability limits.

**2026-11-18 21:35 (THE MODAL'S EFFECT PREVIEW, THE THIRD PATH - user: "I am still hearing looping sound
effects when I preview sound effects in the song list modal"):** docs/213's key-off worked for the opened effect,
but the modal preview still looped through three gaps: (1) `previewPlaySong` decided "is this an effect?" from
`songListPane_->activeKind()` - the MAIN window's tab, which stays Music while the modal's Effects tab is
auditioned - so the policy never ran; it now reads `selectedCatalogSong()`, which asks
`activeSongListDialog_` first. (2) the sandbox key-off required `sandboxRendererLoopEndTick_ >= 0`, but a Lufia
effect's plan has no loop marks (start/end -1), so the user's exact case skipped `releaseAll`; it now uses the
renderer's own length. (3) `setLooping`/`setFollowSongLoops` forwarded only to the session `player_`, never to
`sandboxPlayer_` (the Player-fallback preview); both forward under the sandbox mutex now. gate_song_info 150/150
including `[S]`; the modal itself cannot be driven headlessly (it execs), so this follow-up's evidence is the
three call-site facts. docs/213's follow-up section.

**2026-11-18 21:05 (SOUND EFFECTS ARE REALLY ONE-SHOT NOW - user: "you said sound effects were oneshot but when I
play lufia sound effects it loops"):** docs/212's loop-switch policy was necessary but not sufficient: the Lufia
effects carry NO loop marks (all 37 L1 + 143 L2 effect images decode `loop=[-1,-1]` and end with `end_track`),
but their instruments are **looped BRR samples**, so the sequence ended and the voice sustained for ever - the
engine's finish test needed `soundingVoiceCount()==0`. Measured on the open path: `playing=1 tick=14/14` at 1.2 s
and 3.2 s for Lufia 1 effect 0. FIX: `Playback::setSoundEffectOneShot` (set by `applySoundEffectPlaybackPolicy`,
cleared by every `load`) keys every voice off at the plan's end in the engine path and in the sandbox preview,
then finishes on the release tail. VERIFIED: new `gate_song_info [S]` check plays effect 0 through the shipping
path and reads `sfx-oneshot: length=14 finished=1 tick=14` (the old code answers `finished=0`); gate 150/150 PASS.
docs/213.

**2026-11-17 23:35 (SOUND EFFECTS ARE ONE-SHOT IN EVERY DRIVER - user: "make sound effects not loop for the lufia
drivers ... best if they don't loop in any drivers"):** the OPEN path already applied
`applySoundEffectPlaybackPolicy` (loop off + follow-song-loops off) for NES/N64/SNES effects, but two paths
escaped it: the Song List Effects tab preview (`previewPlaySong` builds its own sandbox Player / native engine
with `loop = true` and returns before the policy) and disc-image effects (`openIsoSong` never applied it).
`previewPlaySong` and `openIsoSong` are now wrappers around their existing bodies and apply the policy after ANY
branch when the row is a `SoundEffect`. No decoder/bank/engine change; loop marks stay visible, playback never
wraps. Compile-checked through the `gate_song_info` target (it builds the real shell); no behavioural run, at the
user's request during peak hours. docs/212.

**2026-11-17 23:20 (LUFIA 1 ROM ROUTE: THE DRUM KIT NOW UPLOADS - user: "crash cymbals aren't playing ... I
don't even see the sample in our load" on Journey's End):** the cartridges' synthesised image (`Lufia1`)
loaded the 64 sample-table slots into ARAM **in slot order**, so the cursor reached `$FF71` by slot 53 and the
kit's SRCN 54 (kick/snare) and 56..61 were dropped: Journey's End's bank had 39 rows and kit rows 0/1 mapped to
-1, while the matching `.spc` snapshot has 48 rows and all 11 kit rows. MEASURED across all 35 snapshots: the
game uploads its **music bank as slots 0..15 then 48..63** (DIR `$6200`/`$A04A`/`$A052`/`$E7E4` on every one;
15954+18330 bytes, byte-exact), leaving 16..47 to the SFX region. The ROM loader now prioritises the SRCNs the
song itself selects (its `$F7` programs and kit entries, from a preliminary decode), then that music bank, then
16..47 as space allows, with DIR `$FFFF` for anything that cannot fit (a named absence). VERIFIED:
`rom_all_songs` 37/37 L1 ROM songs with every selected instrument and every kit row mapped (Journey's End: 43
rows, 11/11 kit, note 36 -> SRCN 48, programs 17/18/21 present); the new `lufia_spc` pin fails on the old loader
(kit rows 0/1 = -1) and passes now; snapshot route unchanged (35 L1 + 63 L2 PASS). docs/211 records the layout
and the numbers.

**2026-11-17 23:05 (RECENT MENUS: ROM SONGS NOW RECORD, AND PACKAGING NO LONGER TOUCHES THE USER'S SETTINGS
- user: "any idea why the recent menus aren't being persistent? do they clear every time I close the app?"):**
the settings file/parser/writer round-trip correctly (measured), so the loss was at the RECORDING site. The
recent-song record lived at the END of `openSnesSong`, and six synthesised-image family branches (FF5, the N-SPC
cartridges, Suzuki/Snescart, **Lufia**, Radical Dreamers) return straight out of `openSpcBytes` before it - so
File > Open Recent held the ROM in Files and NOTHING in Songs, which reads as the lists clearing themselves.
Fixed: `openSnesSong` is a wrapper around `openSnesSongImpl` and records after ANY successful branch.
Second cause found: `tools/package_dist.ps1`'s packaged checks ran without `AKSEQ_SETTINGS_FILE`, so they read
and rewrote the machine's real `%APPDATA%\8Cetra\settings.txt`; on a machine whose history lived in the portable
`akseq-settings.txt` (sessions launched from the repository) that could CREATE an empty APPDATA file which then
shadowed it - the app resolves settings as the newest of its candidates, deliberately (one file per session).
Fixed in package_dist (each packaged check now points `AKSEQ_SETTINGS_FILE` inside the staging tree). VERIFIED:
`gate_song_info` 148/148 PASS with the new `[R]` check; the check FAILS on the old route (`song-calls=0
last=(none)`) and passes with `song-calls=1 kind=snes index=11 source=Lufia1SNES/…`; docs/210 records the files,
the timestamps and the rule.

**2026-11-17 22:20 (LUFIA `$F6` PITCH BENDS CLIMB AGAIN - user: "bends are not working well" on Lufia 1
"Battle #1"):** the Lufia adapter's mid-note bend target was `openNote.pitch - detuneSemitones + newDetune`,
i.e. it subtracted the CURRENT detune from a pitch that had been folded with the detune AT NOTE-ON. The first
step of a sweep was right and every later one fell back to the leaf pitch: "12 Battle #1" track 0's 9-step
0x71->0x7D scoop produced slide targets 62.995, 63.143, 62.991, 62.989, ... instead of 62.995, 63.296 ...
64.589, and the native engine held ~623 Hz while the spcplay solo swept 631 -> 678 Hz. Now the target is the
note's own key + newDetune (a per-track `openNoteDetune` records the offset the open note was folded with),
a `$F6` that re-asserts the offset in force emits no zero-delta slide, and a `$F6` that shares its tick with
the next KON leaves no stale slide for the new note (six such pairs in the L2 corpus). MEASURED after: the
post-sweep plateau matches spcplay to 0.1-0.5 cent; between steps the sweep follows within ~10 c, and at a
step boundary the measured one-tick (8.1 ms) slide length leaves a single-tick gap of up to that step's size
(the biggest, 0x7B->0x7D, is 48 c); whole-window mean -5.5 c (was -83 c, 3500 c max). VERIFIED: two new pins in
`tests/lufia_spc` fail on the reverted code (worst error 1.33 semitones; stale slide) and pass after;
`lufia_spc`/`lufia_lanes_audit`/`hub_planner` green; verify_area 99/100 (the one red is the pre-existing
`ct_snes` scratch-BRR red named below); `gate_song_info` Lufia section green. docs/209 records the law,
the before/after plan and the oracle numbers. The bridge (`lufia_to_akao.cpp`, the Player fallback) was
already absolute and needs no change.

**2026-11-17 01:20 (THE PERCUSSION SELECTION AND THE STUCK PITCH BEND FIXED - user: "some of the percussive
instruments in tp_shop.mid/sf2 are incorrect" and "the pitch bends aren't resetting either"):** (1) PERCUSSION:
every percussion track is on MIDI channel 10, so per-kit program changes (TP's two kits at programs 0 and 1) are
CHANNEL state - whichever kit changed program last decided the next note, and 308 of TP shop04's 612 drum hits
sounded through the wrong kit. The plan now merges every drum piece the song's notes use into ONE bank-128 preset
at program 0: a piece's identity is its zone (sample, ratio, level, pan, sounding pitch) so equal pieces share a
key, distinct pieces are renumbered from key 36 deterministically, each note states its piece's key, only hit
pieces are written, and a piece keeps the ADSR lane of its first hit as its zone envelope. Measured after: TP
612/612 hits at the hub's sample (13 pieces, keys 36..48, one channel-10 PC program 0), FF7 120 Still More
Fighting 509/509 (5 pieces), FF8 unaffected (no drums). (2) PITCH BEND: slides and wheel-mode vibrato were written
AFTER the notes and sorted into place later, so the notes' "only emit the bend if it changed" decision could not
see them - a note after a slide sounded the slide's last pitch. Every melodic note now restates its own bend at
its own tick, and a final bend to neutral one tick past the track's last event leaves the channel unbent; measured
0 of 264 (TP), 0 of 2469 (FF7), 0 of 958 (FF8) notes starting on a stale bend. VERIFIED: tests/hub_export 92/92
(new: two source kits → one preset and one channel-10 PC; no note starts on a stale bend), verify_area 24/24, the
hub/sf2/midi/gate subset 7/7, docs/205 §§205.1a/205.3/205.4/205.6a updated. The remaining named case is the Wii
input codec's refusal of stereo RWAR waves (docs/197), unchanged.

**2026-11-17 00:30 (THE MIDI/SF2 EXPORT IS HUB-NATIVE; Twilight Princess CORRECTED):** the user: "the output
midi/sf2 should not be baked from individual output drivers, but from the main central hub format ... Mid/sf2 output
should be its own target." Both files are now written from `hub::HubScore` through one `exporter::HubExportPlan`
(`core/src/export/hub_export.cpp` + the SF2 half in `sf2_export.cpp`), so the MIDI and the SF2 share one patch
number, one set of zones and one envelope. TWILIGHT PRINCESS, measured on shop04 (GC song 139) against the session's
own hub: the old MIDI sent channel-10 program 1 while the SF2 carried kits at 0 and 3 (the "wrong voice samples"),
and every kit zone used the sample's root so each piece was transposed by its key (the "octaves are off"); now 4
presets / 876 notes / 12 PCs, every PC resolves, 232 kit zones have `root == key`, the key and velocity multisets
equal the hub's, and each used hub instrument matches a preset zone-for-zone. Also fixed upstream: AKAO `0xEC` drum
kits were never projected (FF7 drum tracks exported as a piano; now a Drum instrument per kit, one zone per used
record at the record's own `relUnityKey`, and the PSF route calls `decodeDrumKits`), and `0xC0` transpose is folded
into the notes' sounding pitch (FF7 103 Mako Reactor: 5 events; before, those notes exported in the wrong key).
OPTIONS in a separate popup (no scrolling modal, per the user): vibrato as CC1 depth ramps with the delay fading in
and `freqModLFO` baked in Hz, or the LFO sampled into the pitch wheel; slurs bent on the sounding note; pitch slides;
a 1..96-semitone wheel range sent as RPN 0; ADSR baked as SF2 volume envelopes; hub velocity -> MIDI velocity; level
fades as CC11; the other lanes to GM controllers (CC7/10/11/91/1; pan-LFO as CC10), loop markers; persisted as
`midiSf2*` settings keys. The hub gained the facts it was losing: `pitch_ratio`, `slur`, `pan_lfo`. VERIFIED:
`tests/hub_export` 70/70, `verify_area` 10/10 (24/24 on the wider area run), the hub/sf2/midi/gate subset 25/25,
selftests_all 20/20, ui-strings en+ja, screenshots of both modals (no clipping, no scroll), and the SHIPPED binary
(`dist\8Cetra-01fdfa48-win64.zip`, SHA256 `AD774996…C7FE4A`) re-ran the TP comparison and FF7/FF8 exports. 14 source
families export a pair that parses and re-imports. FULL ctest 257/263 green with SIX pre-existing reds attributed by
commit, not by guess: `driver_fit` (docs/175 item 5, documented), `target_effects`/`target_library` (the GC output
driver registered in `5964bd81` without a capability/catalogue row), `gate_signal_audit` (`autoSlurChanged` from
`a99d83bb`), `gc_engine` AUX tail (the GC engine round) and `ct_snes`'s embedded driver-fit check. `docs/205` records
the laws and the before/after numbers.

**2026-11-15 22:00 (SNES: preview == sequencer, and why the sequencer was wrong):** the user's "preview also doesn't
play the same as sequenced ... we shouldn't be making a preview driver and an in-app-sequence driver" was the CAUSE
of the Lufia/SMRPG regression list, not a separate complaint. MEASURED: `Playback::load` handed the native S-DSP
engine the PS1 Player's BRIDGED AKAO copy for the N-SPC/Suzuki/Lufia families (the Player cannot walk those drivers),
while the Song List preview projects the native model — so the loaded song planned a different document than its own
preview. Before: Lufia II 101 session 342 notes/echo absent vs preview 404/echo enabled; Lufia I 01 1299/absent vs
1379/enabled; SMRPG 116 the session engine REFUSED and fell back to the PS1 Player (the bridged drum approximation is
the user's "sawtooth waves instead of drums"); SD3 101 echo absent vs enabled. LANDED (docs/204): ONE
`play::buildSessionPlan` + `buildSdspSession` (`core/src/play/session_build.cpp`) shared by the session, the preview
and the diagnostic probe (and `buildSessionPlan` by the N64/NES/mixer/SPU2 previews); `bridgedPlaybackCopy_` keeps a
bridge copy away from the native engine while a bake/velocity copy keeps its route; the preview's V4 decode and
`openV4Spc` are one function (`CTSNES/101 Presentiment` previewed NOTHING before — 223 notes now); the engine
summary/refusal are cleared per load (SMRPG used to describe SD3's plan after a refusal). VERIFIED: `gate_song_info`
PASS 145 with a new [P] section measuring session==preview on 10/10 SNES families (identical notes/DIR/BPM/echo, every
preview rendering audio), `session_build` 15/15, `--selftest-songlist-preview` PASS (ActRaiser/SMW engine previews
included), and 7/7 shell+unit gates green. Lufia's tie state machine and SMRPG's kit/echo findings are in docs/204
§4/§5 (two subagents worked the families in parallel). **FOLLOW-UP IN THE SAME ROUND (c27aea11, 83e7fc5c):** Lufia's
tie fold now uses the driver's own previous-segment law (154 spurious re-attacks on Journey's End alone; plan note
counts now equal the driver model), each kit row's ADSR and trigger key reach the engine, mid-note `$F6` retunes
project as slides (0 before), L2 percussion misses are silent like L1's, and **the Instruments pane is fixed: it read
the FF7 128-name catalogue for every bank-with-names session because `setBank` tested the PARAMETER after
`std::move`ing it into the owning handle — Lufia II now lists its 34 rows and SMRPG 101 its 38 (drum kit rows
included) with a populated key map, screenshot-verified**. The same commit fills `Sequence::noteCount` for the Lufia
decoder and the Song Info card's BPM from the session hub's tick-0 tempo (L2 101: "0 notes / 0.00 BPM" -> "450 notes /
120.48 BPM"). **FURTHER FOLLOW-UPS AFTER THE USER'S RETEST (57cf5f53, 09e7c5e3):** the user's "all missing drum kits"
on SMRPG's 101/102/107 was the **ROM route**: a synthesised cartridge image's zero page is a captured blob of the GAME's
state, so SMRPG song 0's runtime kit words read programs 133/9/231/16/... where the header says 68/61/62/53/... and the
bank built ONE drum row from twelve (the ROM's Instruments pane said 27 rows, the `.spc` rip 38). `buildSnescartSpcFromRom`
now replays the driver's loader copy from the header it already holds - the ROM route's pane reads INSTRUMENTS (38) with
Drum 0..11, screenshot-verified. Lufia II drum hits now carry the stream's `vel` operand (L1 keeps 1.0, proven), which is
the user's "missing the volume commands on drums" (L2 108: 425 hits; full mix within -1.3/-1.7 dB of the oracle). And the
Song Info DSP ECHO card reads the plan's echo (it said "OFF / EVOL 0" over a plan with echo ON: EDL 8, EFB 88, EVOL 43,
routing 0xFF), screenshot-verified. **N-SPC VIBRATO REMEASURED (`60a27d0e`):** the hub projection had depth 4.02x the
hardware (3.125 x depth cents p-p) and a fixed tick guess for the rate; at the law docs/132 §9.8.6 already records it
now plans 0.778 x depth at rate x ticks/s / 256 - ActRaiser 04 Fillmoa 312.5 -> 77.8 c p-p and 4.50 -> 5.49 Hz against
the hardware's 75.6 c / 5.464 Hz, Satan 93.4 c vs 93.1, SMW Title 49.8 c vs 46.4. Named and still open: the SMRPG ROM
route has no echo block (the per-song echo is the driver's song-start state; no corpus stream carries `$FC
EchoConfig`), and one drum row's sample slice differs between the synthesised image and the rip (cart-table data,
row 32: 2808 vs 1125 bytes) - the class behind "a couple of glitches in its drum kit". **FIXED (`0fbaac83`):**
measured from the RUNNING game with the Mesen 2 MCP (title theme: EDL 4 / EFB 106 / EVOL 9 / FLG 0 enabled /
MVOL 64-64, and the driver holds it at zero page $64..$66), the generated cart tables now carry each song's echo and
MVOL and the synthesis writes them into its DSP block - the ROM route's card reads "4 x 16 ms, ON, EDL 4, EFB 106,
EVOL 9, EON 0x31, FIR Flat" and the plan reports echo present (was all zeros). The kit slice is gap-bounded when the
BRR walk refuses (row 32: 1125 bytes, was 2808). Sound effects now play once (both loop switches off after any
effect load).

**2026-11-13 23:40 (FF4 GAIN IS PER INSTRUMENT — readout shipped, per-note tab rejected):** the answer to the
user's "can we get a gain tab and controls for it" is that FF4's GAIN rate is FIXED PER-INSTRUMENT calibration
data, not a song setting: the driver writes the instrument's canonical rate at note-on (`$02E1`; docs/45 §3
measured all 22 — strings/harp 3, guit/piano/cuica 17, flute/dbass/crash 13, bpianostr 10, the rest 0/hold),
note-off is fixed rate 17 unless `0xDD GainRelease` overrides it per track, and the per-note
`Sequence::driverExpressionDecays` the decoder records are the derived result (the routine that initialises
`$02E1` is unlocated, docs/27 §2/§5, so per-instrument GAIN is not authorable or exportable today). A GAIN
effects tab with per-note nodes/editing was built, **rejected by the owner before commit** ("I feel like it's
redundant having the gain node per note... I just don't want to lock this in if it's not right") and removed;
shipped instead (docs/193): a READ-ONLY per-instrument readout in the Instruments pane —
`AkaoArticulation::gainRate` (0xFF unknown, 0 = a real hold) filled by the FF4 bank builder,
`ff4InstrumentGainRate` + `ff4GainRateChipLawSilenceMs` (the chip law the codec's decay model already uses, so
readout and audio cannot quote different laws), the sentence `GAIN rate N · exponential decay · -60 dB about X s`
(plus a HOLD variant and a tooltip naming the docs/27 gap), en+ja keys, and `conversion_table` section [8]
(718/0: all 22 rates, readout↔ADSR grouping agreement, law times). The ROM/snapshot instrument bank carries the
rate; a lone `.spc` DIR-slot bank shows none (named limit). **Tree note:** another agent's commit `51483910`
swept the rejected `ui/shell.cpp` hunks into HEAD mid-work; this round's commit removes them again. Verification:
`conversion_table` 718/0, ui-strings 344/344 en+ja, on-screen readout on the FF4 ROM, full ctest **251/252** (the
only red is the documented pre-existing `driver_fit`; six `n64_*` tests SKIPPED), packaged
`dist\8Cetra-3f8af687-win64.zip` SHA256 `1A48B273…607C9469` and the PACKAGED exe verified on the same fixture
(same readout line + byte-identical screenshot + ui-strings PASS).

**2026-11-13 (overnight window): the central-format playback rework is IN PROGRESS.** The owner's 2026-11-12
direction — "everything outputting through a playstation layer is bad. because it should be using a central format
and then relaying to the output drivers which are not all playstation" — is design-of-record in
[docs/189](189-central-format-playback-design-2026-11-13.md), with docs/188 as the mechanism confirmation and
docs/158 §158.9 restating the hub decision. Landed and pushed so far: docs/189 + §158.9 (`82aabd1b`), **P0a**
`config::PlaybackProfile` + `runningPlaybackFor` declared-vs-running (`7758db30`), **P0b** the Song Info memory
card answering "whose number is this?" with the named PS1 SPU fallback (`ac157e94`), **P0c** the ARAM limit and
pane/report labels taken from the running playback engine (`65203ad9`), **P1a** the reverb/echo unit follows the
OUTPUT driver's profile (`72ba2e2f`), **P2a–P2e** hub schema v1 program timeline (`6bcd5e7d`),
`play::scheduleFromHub` target-neutral plan (`fbf9492e`), one `hub::projectDocument` family dispatch + corrected
HUB0 refusals (`8d3ee509`), and the gate-verified plan readback (`69aa76c6`), and **P3a–P3c-2** the first native
non-PSX renderer: `play::SdspEngine` over the central plan (`0fefcbcf`), its echo/pan/measured-GAIN-release/steal
stage (`b20118f7`), the measured-law `chip::SdspEnvelope` (`3cbecdda`) and the DIR/ARAM reader (`5d1953ad`).
The visible interim state is deliberate and named: an SFC/N64/IT target session shows the PS1 SPU **fallback's**
real 512 KiB labelled "PS1 SPU" with "declared: SNES S-DSP (renderer not built)" beside it until that engine's
renderer is selected by the session (the engine core now exists; wiring is P3c-3). **Verification 2026-11-13
15:00** at `b3759c4c`: ctest 249/250 (the one red is the pre-existing `driver_fit`, docs/175 item 5; two other
reds found and fixed: n64_playback's HUB0 contract and nine stale generated-header stamps), 20/20 selftests,
ui-strings 344/344 en+ja, and `tools/package_dist.ps1 -BuildDir build-ui` PASS (zero ui warnings; packaged
`dist\8Cetra` and `dist\8Cetra-b3759c4c-win64.zip`, SHA256 `E3DC91…6E5C`; the packaged exe verified directly —
ui-strings PASS and its Song Info screenshot byte-identical to the build tree's). **2026-11-13 16:40:** the native
S-DSP engine now sounds a REAL session document from a REAL `.spc` snapshot — `Playback` captures the snapshot's
ARAM/DIR at open and `MainWindow::sdspEngineReportForCheck` runs model → hub dispatch → plan → engine → PCM,
measured on the SMRPG fixture: 187 DIR samples, 188-note plan, 15 notes started, peak 3.79 (gate_song_info 28/28).
The projection now resolves program numbers to the source bank's row-order articulation id, and the engine sounds
its own DEFAULT instrument (counted) for a note that states no program — the SMRPG model carries none, so that rule
is what makes it audible. **2026-11-13 17:30:** that gain staging is fixed and measured — pan centre 0.5/0.5,
master volume on the dry sum, echo return after it, and output SATURATION at ±1: the real SMRPG plan's peak is now
**0.948617** (was 3.79447), and the loaded engine's PCM in the gate reads `4410 frame(s), peak 31083, rms 0.198959`.
`Playback::buildSdspEngine` builds the engine at the load funnel and `Playback::renderSdspForCheck` renders through
that same engine object; `gate_song_info` 29/29 PASS. **NOT YET AUDIBLE, named:** the live `renderForDevice` callback
still renders through the Player — the engine needs the transport (playhead, seek, rewind, stop tail, loop, VU, edit
reload) answered from its frame counter before it can be the audible path. **2026-11-13 18:30:** that wiring is
landed and checked — `renderForDevice` renders the engine when `AKSEQ_SDSP_RENDER` is set at load, `gate_song_info`
30/30 PASS with `sdsp callback: peak 24500, tick 19, tick after stop 0` (audible PCM, moving playhead, stop at zero).
Opt-in for named reasons: the VU strip still reads the Player, the loop brackets are not applied by the engine path,
and the declared-vs-running surfaces still say "fallback" because `runningPlaybackFor` is profile-based — those three
are P3c-3 part 3, which then flips the default ON with a screenshot. **2026-11-13 19:30:** part 3 is landed —
VU published from the engine's voices, loop brackets applied by the engine block, and `runningPlaybackForSession`
flips the declared S-DSP profile to the RUNNING unit when the engine built: the ARAM pane/Song Info now read
**"ARAM SNES S-DSP 57K / 64K (89%)"** and **"SNES S-DSP SAMPLE MEMORY (ARAM)" / "Allocation Budget (SNES S-DSP)"**
(screenshots `scratch/hub-rework/sdsp-running-aram.png`, `sdsp-running-songinfo.png` looked at). The engine path is
DEFAULT ON for S-DSP targets carrying snapshot material (`AKSEQ_SDSP_RENDER_OFF` opts out); PSX targets keep the
Player path, an engine path can never outlive its target, and `gate_song_info` 31/31 PASS, selftests 20/20 PASS.
Named gaps: no ring-out tail on pause/stop, linear interpolation (no Gaussian), no pitch modulation/noise, loop wrap
re-pre-rolls. **2026-11-13 20:30:** the ring-out tail is landed — `releaseAll` + a `kTailSeconds` engine tail makes
pause/stop a musical decay, the stop's rewind lands when the window closes, and a stop during a pause's ring-out
cancels it. `gate_song_info` 31/31 PASS (`sdsp callback: peak 24500, tick 19, pause tail peak 18600, tick after stop
0`), `hub_planner` 186/186, selftests 20/20. Packaged `dist\8Cetra-60e32fd3-win64.zip` SHA256 `D642867C…FFE4C`;
packaged exe verified (ui-strings PASS, Song Info screenshot byte-identical to the previous package's).
**2026-11-13 21:30:** the S-DSP **4-point Gaussian resampler** replaces linear interpolation: `chip::snes::SdspGaussian` with the documented 512-entry table (SnesLab "S-DSP/Gaussian Filter", attributed to fullsnes; values cross-checked in test: 0, 58, 370, 374, 969, 1305; kernel (255-p, 511-p, 256+p, p) over [i-1..i+2] >>11). Engine PCM peak 31083 -> 29711, callback peak 24500 -> 23433. `test_sdsp_gaussian` 14/14, `hub_planner` 186/186, `gate_song_info` 31/31, selftests 20/20. Named gap: the kernel is evaluated on the host clock at the fractional position, not the chip's 32 kHz sample pipeline. **2026-11-13 22:30:** PMON landed with the EXACT documented Gaussian arithmetic (fullsnes window [i-2..i+1], per-term SAR 10 + final SAR 1; pinned 199/299): PMON $2D bits 1..7 modulate voice v by v-1's OUTX, a note now prefers its own track's voice slot, the snapshot's 128 DSP registers ride in the session material, and the probe reports `pmon 0x00` for SMRPG (that song uses none; the feature is proven by the synthetic delta test). P3c-5 measured numbers corrected: PCM peak 28172 (rms 0.183), callback peak 22003. `test_sdsp_gaussian` 15/15, `hub_planner` 189/189, `gate_song_info` 31/31, selftests 20/20. **2026-11-13 23:30:** the S-DSP **shared noise generator** (NON/$3D + FLG NCK) is implemented per fullsnes (15-bit LFSR, documented rate table, NON voice replaces the sample while its BRR cursor keeps running); the snapshot's $3D and $6C low 5 bits ride in the session material. test_sdsp_noise 12/12, hub_planner 191/191, gate 31/31, selftests 20/20. Collision recorded: chip/snes_noise.h already existed as a DIFFERENT module (S-DSP↔PSX noise-clock conversion); this increment briefly clobbered it, restored it from HEAD and renamed its own generator to snes_dsp_noise.*. SMRPG measures an unchanged PCM - that snapshot routes no voice to noise. Named gap: host-clock kernel/noise stepping. Packaged `dist\8Cetra-dea36e5a-win64.zip` SHA256 `161379F1…38A2BAD`; packaged exe verified (ui-strings PASS, Song Info screenshot byte-identical). Full ctest 250/251: `driver_fit` (pre-existing) plus a ONE-OFF `target_library` SEGFAULT that PASSED on a standalone rerun (16.31 s) and did not reproduce. Packaged `dist\8Cetra-1fd64d3b-win64.zip` SHA256 `0D081F64…2B9300F`; packaged exe verified (ui-strings PASS, screenshot byte-identical). Full ctest 250/252: `driver_fit` plus one suite-only SEGFAULT (`spc_slot_bank_completeness`, passed standalone 36.51 s; previous run's one-off was `target_library`, also passed standalone) — recorded as an ENVIRONMENTAL flake under several agents' concurrent suites, not attributed to code without evidence. **2026-11-14 00:30:** the PSX **plan-equivalence audit** landed - on the native anchor the target-neutral plan must equal the Player's sequence note-for-note; measured on the FF7 fixture: 15/15 tracks, 286/286 notes matched, 0 tick/pitch/duration mismatch, validator PASS. Converted/bridged and engine-rendered sessions are refused by name. IT FOUND A REAL DEFECT: the check seam's driver switch changed labels but never reloaded playback, leaving the S-DSP engine rendering under an `ff7` target; fixed to do the same setPlaybackTarget+load as `onDriverChange`. gate_song_info 36/36, selftests 20/20. Full ctest 251/252 (only the pre-existing `driver_fit`); the earlier suite-only SEGFAULT flakes did not reproduce. Packaged `dist\8Cetra-a2e2c9da-win64.zip` SHA256 `5FAB2183…D72BF693`; packaged exe verified (ui-strings PASS, screenshot byte-identical). **2026-11-14 02:00:** the `play::Renderer` boundary (docs/189 P1) landed: `SdspRenderer` is the first adapter and Playback now holds the INTERFACE, so another engine is an adapter rather than an audio-path edit; the adapter is proven to render exactly the engine's PCM and counters (hub_planner 194/194, gate 37/37, selftests 20/20). Named: the Player/PS1 native-anchor path is deliberately not behind it yet. **Next: P4/P5 engines behind the boundary; the commission's A/B/C/E/F items.** **2026-11-14 03:20:** multi-family engine coverage landed with its honest boundary: the engine refuses BY NAME when a family's hub sample identities are not DIR slots — measured on the AKAO SNES families (`ff4` 873 / `ff5` 1600 planned notes, none resolve; the probe and surfaces report the declared S-DSP engine + PS1 fallback), while Suzuki/SMRPG stays active and sounds. gate_song_info 47/47, selftests 20/20. **2026-11-14 04:10:** that join LANDED, and with it EVERY S-DSP family sounds natively: `AkaoArticulation::sourceDirSlot` maps hub sample ordinals (bank rows) to DIR entries (`Playback::sdspSampleSources()`), and the SNES projection now resolves 0xA1 programs through the bank (`articulationForProgram`) instead of naming the raw operand. Measured: ff4 (873 planned notes), ff5 (1600), ff6, ct (223), rd (934) all ACTIVE with notes started / 0 missing / PCM non-silent / playbackFallback=0; Suzuki/SMRPG active; gate_song_info 67/67, selftests 20/20. Packaged `dist\8Cetra-76f87753-win64.zip` SHA256 `F52B0461…6114967F`; packaged exe verified AND LOOKED AT on the FF4 fixture ("ARAM SNES S-DSP 12K / 64K (19%)", "SNES S-DSP SAMPLE MEMORY (ARAM)", loop range Tick 0..6144). Full ctest 251/252 (only pre-existing driver_fit). **Window-close status (2026-11-14):** docs/189 §189.9 carries the per-item A–I table. Shipped: playback relays from the central plan for every S-DSP family (ff4/ff5/ff6/ct/rd/Suzuki all ACTIVE, gate 67/67), the P1 `play::Renderer` boundary, the PSX native-anchor plan-equivalence audit, and the packaged dist (`dist\8Cetra-76f87753-win64.zip`, verified on the packaged exe). NOT done, and not claimed: commission A (hub carrier in `ImportedSong`), B (hub-backed editor), C (writers baking from the hub), and P5 engines; E/F are partial as their tables say. Full ctest 251/252 — only the pre-existing `driver_fit` red; selftests 20/20; ui-strings 344/344. **2026-11-14 05:20 (follow-through):** the S-DSP engine is built AFTER the bank is finalised (it previously mapped hub sample ordinals through the wrong bank; CT measured silent for 1.2 s), the FF4 loop bracket is now asserted on the live block function (`sdsp loop: start 3072 end 6145 wrapped 1 tick 3079`), and a CT defect was found and then FIXED. gate_song_info 68/68, selftests 20/20. **2026-11-14 05:55: CT FIXED** - the root cause was cross-song engine-position CARRY-OVER: Playback pre-rolled the new engine to the PREVIOUS song's frame count on any load whose previous engine had been active, so CT started mid-song, consumed its early notes in the silent pre-roll, and measured as silence (its probe engine at frame 0 sounded). Fixed: carry the position only for a reload while the transport is PLAYING; a new open starts at zero. CT now asserts like every family (`peak 4408, rms 0.0155`), the gate's OPEN DEFECT branch is gone, gate 68/68, selftests 20/20. **2026-11-14 06:20:** the plan-equivalence audit now covers ALL THREE PS1 native anchors - ff7 15/15 tracks / 286 notes, ff8 26/26 / 958, ff9 8/8 / 776, all 0 tick/pitch/duration mismatches with the validator passing; converted sessions still refuse by name. gate_song_info 74/74, selftests 20/20. **2026-11-14 06:40:** item F evidence landed - `driver_registry` enumerates the real registries: the build registers **15 input drivers and 19 output drivers** (the commission's numbers), every one catalogued, and every output driver declares a named playback engine; a driver that registers without a catalogue row fails by id. Remaining for F: the per-writer hub projection/refusal table (part of the C migration). **2026-11-14 07:00:** writer contract coverage measured: every writer's `allocation()` agrees with its catalogue row (except FF7's documented release-alternation TODO, allowed by id) and every writer declares a documented engine - distribution psx 3, spu2 1, s-dsp 13, nes 0, n64 1, software 1; **two honest findings recorded: no writer declares the NES APU engine yet (P5), and FF7's writer implements OneToOne while its row states the real alternation law.** **2026-11-14 07:40 (item A STARTED):** the input contract now CARRIES the hub — `ImportedSong::hubScore`/`hubReport`/`hubProjectionAttempted`, filled by the one helper `driver::attachHubProjection`; the N64 adoption funnel fills it and `--selftest-n64` asserts it (measured: SM64 12 tracks / 76 notes, OoT 23 / 407, named projection gaps carried). Other shell-routed open paths, the editor half and all writers are still native; A is started, NOT complete. `check_driver_kit.py` OK; selftests 20/20; gate 74/74. **2026-11-14 08:15 (item A continued):** EVERY shell open route now carries the hub — the shell keeps a session projection refreshed from the common `refreshFromModel` funnel (signature-guarded, re-projects after edits), filled through `driver::projectToHub`; measured per route: ff7 15/286, ff8 26/958, ff9 8/776, ff4 8/873, ff5 8/1600, ff6 8/311, ct 8/223, rd 7/934, N64 12/76 + 23/407, and **Lufia refused by name**. The editor still edits the native model and no writer consumes the hub (B/C remain). gate 85/85, selftests 20/20. **2026-11-14 08:50 (item C, first consumer):** the hub planner's fidelity LEDGER is live for every open session — `sessionHubPlannerReportForCheck` runs `hub::planHubScore` against the SELECTED output driver and reports native/translated/baked/approximated/dropped per family/field with reasons and source values, plus `auditFidelityLedger`; measured ff4 6 / ff5 6 / ff6 5 / ct 5 / rd 5 entries all "audit complete", with named losses (meter map dropped, loop baked, bank budget INCOMPLETE with the missing encoding law). A gate check fails on an incomplete audit or a missing/false claim. The ledger is REPORTED, not consumed yet (no writer bakes from it; editor still native). gate 90/90, selftests 20/20; **full ctest 251/252 at this state** (only the pre-existing `driver_fit` red). docs/189 §189.9's A/C/F rows now carry the new truth (A input side filled, C first consumer live, F writer table measured). **2026-11-14 09:20 (item B first slice):** the docs/159 edit seam runs end to end on the open document - project -> `hub/editor` edit -> same-driver effect bake - and the gate asserts unedited=NO CHANGE / edited=native events changed (84 removed on volume-family deletion). It exposed and fixed a REAL defect: the bake read "hub has no reverb-send lane" as "lane deleted", so an UNEDITED SMRPG/Suzuki projection cleared the captured EON routing; the new differential overload with the unedited projection as base distinguishes deleted from unprojected, and the two-argument limitation is pinned by a test. gate 91/91, source_byte_effect_bake 23/23, selftests 20/20. NOT done: the effect-rack TABS are not wired to the seam yet. **2026-11-14 09:55 (item B rack wiring):** the SHIPPED effect-tab DELETE goes through the hub edit + differential bake for projected families (Volume/Pan/ReverbDepth) - `deleteEffectThroughHub` edits the hub lane, bakes the difference into the native source-byte commands with the unedited projection as base, installs the baked document and forces the carrier to re-project; every other family keeps the dialect path. Measured on SMRPG: "track 0 Volume inUse 1->0", carrier re-projected (8 tracks / 188 notes). gate 92/92, selftests 20/20. NOT done: effect ADD, value edits in an existing lane, undo recording HUB state; mixer/knob edits still native. **2026-11-14 10:15:** the session hub carrier can no longer go stale: its refresh signature now mixes the model revision (bumped in the single `applyModelChange` funnel), undo/redo depths and the song path, so a VALUE edit (no count change), an undo/redo or a document switch all force a re-projection; the hub-first effect delete already forced one. gate 92/92, selftests 20/20. **2026-11-14 10:45 (item E):** `.8CT` HUB0 is hub-first - written FROM the session hub carrier (`hubScoreToJson`) when one exists, and on load ADOPTED back as the session's hub document (`hubScoreFromJson`) with the carrier signature pinned so a refresh cannot overwrite it; the regenerator stays the fallback. Measured by `--selftest-project` on CT: HUB0 present 45840 bytes, round-trips byte-for-byte, parses to the carrier's track count, adopted session reports "hub: adopted from the project's HUB0 (authoritative)". selftests 20/20, gate 92/92; **full ctest re-run at this state: 251/252** (only the pre-existing driver_fit red). **2026-11-14 12:45:** final session verification with EVERY target rebuilt (the locale additions had left the `loc_catalog` TEST BINARY stale - it failed on `table 2080 vs en 2084` until the rebuild; recorded, and the test is green now): full ctest **251/252** (only the pre-existing driver_fit), gate 94/94, selftests 20/20, ui-strings PASS en+ja, zero ui warnings. docs/189 §189.9's A–I table is updated to the shipped truth. NOT done: unedited writer still exports the native anchor. **2026-11-14 11:10:** an ADOPTED HUB0 is now RECONCILED against the document's own projection after load (re-projects through `driver::projectToHub`, compares tracks/notes/control points; agreement is stated, a DIVERGENCE is named with both counts and says the stored hub stays authoritative until the next edit); `--selftest-project` pins the agreeing path. selftests 20/20, gate 92/92; **full ctest re-run at this state: 251/252** (only the pre-existing driver_fit red). **2026-11-14 12:45:** final session verification with EVERY target rebuilt (the locale additions had left the `loc_catalog` TEST BINARY stale - it failed on `table 2080 vs en 2084` until the rebuild; recorded, and the test is green now): full ctest **251/252** (only the pre-existing driver_fit), gate 94/94, selftests 20/20, ui-strings PASS en+ja, zero ui warnings. docs/189 §189.9's A–I table is updated to the shipped truth. **2026-11-14 12:25 (C evidence, ended-to-end):** the hub-first edit pipeline is proven on real bytes - unedited same-driver export round-trips the native anchor (`volume 65->65 notes 188->188` after re-opening the written file), the hub-first delete lowers native commands (`volume 48, notes-kept=1`), and the SAME-DRIVER export of the EDITED document is REFUSED BY NAME ("EDITED after import ... native re-encoder is PENDING (Phase C, docs/134)") - no fabricated bake. The gate pins this boundary. gate 94/94, selftests 20/20. **Next: the C writer step (native re-encoder for the source-byte families), or effect ADD through the hub.** **2026-11-14 11:55 (C/F evidence):** `driver_registry` plans a minimal hub score through `hub::planHubScore` for EVERY registered output driver and runs `auditFidelityLedger` on each — "hub planner coverage: 19 of 19 writer(s) plannable, 17 loss(es) named" — so the output half's contract is pinned for the full registry in a fixture-free ctest.
**2026-11-16 01:40 (TEST-POLICY CHANGE ON THE USER''S REQUEST):** The full ctest suite (253 programs, ~13 minutes, one core pegged plus fixture I/O on the shared tree) is now documented as the RELEASE gate only, not an iteration check - the user reported it irritates and crawls the machine. New `tools/verify_area.ps1 -Area hub|snes|preview|n64|nes|psx|audio|all-changed` runs only the tests covering the change (never builds, so it cannot fight a running ninja); `tools/verify_fast.ps1` stays the ~26 s smoke loop. AGENTS.md section 7 now carries this rule for every agent. The final release (dist/8Cetra-d04bad81, SHA256 49D1EF1E...FF9081) was verified with the fast suite (selftests 20/20 incl the engine preview, gate 139/139, unit 57/57, roundtrip 17/17, packaged exe checks) while the full suite was stopped at the user's request.**2026-11-16 01:25 (LAST TWO PREVIEW FALLBACKS CLOSED: FFX SPU2 + N-SPC SFX):** (1) The FFX preview kept the Player only because startSpu2PreviewEngine never copied the bank into Spu2RendererConfig (the engine decoded an EMPTY bank and refused) - with config.bank set the FFX row runs the measured SPU2 engine: engine=PS2 SPU2 (preview, 20 sample row(s), measured reverb), voices=8 polyphonic=1 spu2=1, balanced L/R, VU/effects engine-fed; preview surfaces now state the engine's own (non-S-DSP) pitch-law facts and reset per preview. (2) The N-SPC sound-effect preview kept the Player because the driver's fixed SFX tempo was bridge-only; the model now carries headTempoPeriod and the source-byte projection treats it as AUTHORITATIVE (replacing the SFX-gated stream tempo: 78.125 -> 157.043 in the pinned fixture), set by openNinSpcSpc for a standalone SFX and by the preview on its model copy; MEASURED songlist preview actr-sfx bpm=157.043 expected=157.043 PASS; source_byte_projection 56/56. So every native-engine family's Song List preview now runs the same plan+renderer as its session; the Player remains only for PS1/NDS sessions (whose declared engine IS the Player) and the named no-tempo fallback; SNES ROM-mode previews match their session, which also has no SPC snapshot material and therefore plays the Player. VERIFIED: --selftest-songlist-preview PASS; selftests_all 20/20; gate 139/139; unit 57/57; project_roundtrip 17/17; build clean, zero ui warnings. AWAITING: the full ctest + package of this increment (records follow).**2026-11-16 00:55 (LUFIA "JOURNEY'S END" CORRUPTION FIXED; PREVIEW NOW RUNS THE SAME ENGINE AS THE SEQUENCER):** The user's Journey's End report was a plan gap, not the pitch fix: the L1 header tempo (Timer-0) and the song's percussion table never reached the hub plan, so the native session played bpm 0 with 1593 unprogrammed percussion notes while the Player preview sounded right. FIXED by carrying the header facts on the canonical Sequence (headTempoPeriod + percussionMapping, project format v2) and projecting them: 4867 notes, bpm 169.489788, 1554 percussion matches with pan, 39 L1 misses SILENT like the driver, 0 unassigned notes, 48/48 bank rows; engine-vs-preview timeline match=1 (worst drift 1 frame); gate PASS 139; project_roundtrip 17/17. Then, on the user's direction ("the preview and sequencer music should be the same, we shouldn't be using the old engine"), the Song List preview was moved onto the SAME plan+renderer: Playback::playSandboxRenderer + a shared S-DSP material join (spc_material.h) and startSdspPreviewEngine for .spc rows (Lufia/N-SPC/Suzuki/SNES-AKAO, unbridged family models with their header facts), plus a generic plan+renderer factory for N64 RSP, NES APU, IT software mixer and FFX SPU2. Preview surfaces now report the ENGINE's measured facts (echo wet-return energy, engine pitch laws, engine-fed VU). VERIFIED: --selftest-songlist-preview PASS (engine paths named with DIR sample counts; actraiser echo audible=3860, actraiser2=11902; VU masks engine-fed), selftests_all 20/20, build clean. NAMED remaining preview gaps: FFX rows keep the Player because the preview's bare import bank is not decodable by the shared bank->PCM builder (session's does; engine refuses by name), SNES ROM-mode previews still build a Player from the ROM decode, and the N-SPC sound-effect row's fixed tempo is bridge-only data. Commits: 0fb18fa2 (Journey's End), 51483910 (S-DSP preview unification), 1dd0b860 (N64/NES/IT/FFX preview factory + named gaps).**2026-11-16 00:20 (USER FF4/LUFIA REPORT FIXED):** SNES pitch confirmed fixed by the user; two new reports were plan/material gaps in the native-engine route, not the pitch fix. (1) FF4 lost its GAIN envelope and note-off shape: AKAO V1 stores the per-note decay as Sequence::driverExpressionDecays; the Player APPLIED them but the hub projection only COUNTED them as a named gap, so the native S-DSP engine played defaults. FIXED: each cue is projected as a per-note HubAdsrLane (instant attack, decay from full to `to/from` over the note's span in seconds at the tempo in force, 8 ms key-off release); the hub report names them PROJECTED and a real-FF4 gate check fails if the projection is removed. (2) Lufia did not play correctly because the native engine's material is DIR ENTRIES while hub sample ids are BANK ROW ORDERS, and buildLufiaSpcBankForImport never set AkaoArticulation::sourceDirSlot -> every row used its own ordinal as a DIR slot. FIXED (sourceDirSlot = ins.srcn); MEASURED on the real Lufia II fixture: sdsp-material rows=34 dir-slotted=34 resolved=34 (before: dir-slotted=0), gate-asserted. (3) Lufia stop lag MEASURED on the shipped path: 1207 ms (a stop waited out the player's 1.2 s ring-out); FIXED: a stop now rings out for at most 250 ms (pause keeps 1.2 s), measured 255.4 ms, gate asserts <500 ms. VERIFIED: gate_song_info PASS 136; unit_known_answers 55/55; selftests 20/20; ui-strings 344/344 en+ja; zero ui warnings; full ctest + package follow. **2026-11-15 23:05 (LAST TWO NAMED ITEMS DONE: NATIVE SPU2 ENGINE LIVE; UNDO-OF-HUB-STATE FIXED):** (1) play::Spu2Renderer gives the PS2/FFX target its own engine: the session bank's PSX-ADPCM material through the shared bank_pcm_material builder (the software mixer now uses the same one), a 48-voice pool over two cores, and the MEASURED SPU2 reverb unit (chip::spu::Spu2Reverb, PCSX2 port, per-core configs) running the song's own Sequence::reverbType preset (the unit starts disabled and the Player enables it from the reverb-on command - the engine now enables the measured room explicitly, caught by a silent-wet-bus unit check). NAMED limits: core 1 configured but not fed (no per-core voice routing in the plan; docs/122), SPU2 ADSR tables not separately modelled (hub seconds envelope), no per-voice send. Real FFX PSF2 through the shipped path: declared="PS2 SPU2" running="PS2 SPU2" fallback=0 built=1 active=1, 20 bank samples decoded, 812/812 notes resolve, reverb preset 4 (measured core 0) with wet energy; unit_known_answers 55/55; gate PASS 133. (2) The undo-of-hub gate caught a REAL defect: undoEdit/redoEdit restored the native command but skipped the hub-carrier refresh, leaving the carrier on the edited value (undo=0: native 127 restored, hub still 0.5039). Fixed: both paths call refreshSessionHubProjection() after restoring the model; proven through the shipped undo: undo=1, native 127, hub-restored 1.0000, depth 3->2, and the gate fails if the refresh is removed. Docs/189 189.20 + 189.9 row D, docs/158, docs/README updated. **2026-11-15 21:45 (SNES NATIVE-S-DSP PITCH DEFECT FIXED AND AUDITED; N64 ENGINE LIVE):** the user reported every SNES song previewing correctly but importing "badly" (wrong notes/samples, sometimes wrong tempo, multi-second stop lag) while PSF/PSF2/N64 were fine. Root cause: the Song List preview runs the Player (PS1 core) but a loaded SNES session plays the native S-DSP renderer, and the N-SPC/Suzuki hub projection declared every S-DSP row as psx_adpcm @ 44100 Hz while the engine sounds the snapshot's BRR at its SOURCE rate -> sourceRate/hostRate made every SNES note ~5.7 semitones sharp and played every sample at the wrong rate. FIXED: the adapter now declares brr at articulation.storedRateHz (32000 fallback), and the S-DSP engine applies the row's fineTuneCents (previously dropped). TEMPO AUDITED: a new gate check compares the native engine's tick->frame map against the preview Player's on the same document - ff4/ff5/ff6/ct/rd/sd3/smrpg all match=1 with worst drift 1 frame, so the plan's tempo law equals the preview engine's. STOP LAG: the engine stop tail rendered the full 1.2 s window even after every voice released; it now ends as soon as soundingVoiceCount()==0. REGRESSION PINS: unit_known_answers requires a source-byte row to project as brr@32000 (old 44100 fails) and gate_song_info asserts the engine-vs-preview timeline per SNES family. Same change: **N64 ENGINE LIVE** - buildN64Bank keeps the VADPCM-decoded PCM (nativeSamples, parallel to the bank rows), N64Import/ImportedSong carry it, Playback::load hands it to the new play::N64Renderer (16-voice AL pool, play::N64Reverb AL aux bus via a new SdspEngine send tap); honest activation keeps kN64Playback.rendererBuilt=false so only an actually-active engine reports running. Real SM64 ROM: declared==running, fallback=0, 9 native samples, 76/76 notes resolve, SM64 preset 0 AL aux bus. VERIFIED: unit_known_answers 46/46; gate_song_info 130/130; full ctest 251/252 (only the documented pre-existing driver_fit, 720.49 s); selftests 20/20; ui-strings 344/344 en+ja; zero ui warnings; tools/verify_fast.ps1 added for the fast iteration loop (full ctest now only before packaging). **2026-11-15 17:00 (REMAINING-NAMED CLOSE-OUT - what is and is not done):** the named remainder is now: (a) Lufia `$F6` detune + Lufia II vibrato LFO -> DONE (2e5fe78a, measured laws, synthetic proofs); (b) hub-first in-lane value edits -> DONE (ea75dc3e, gate 119 then 121/121); (c) P5 software mixer -> DONE AND LIVE (7d33ff7c, real .it module declared==running, gate 121/121, package verified). STILL NAMED: the N64 RSP renderer is blocked on another ACTIVE agent's claimed `core/src/codec/n64` sources (AGENTS section 11 forbids editing a claimed file; the plan is in docs/189 189.17), and the native SPU2 renderer is not built because this tree has the measured SPU2 REVERB but no measured SPU2 voice/ADSR/rate core - shipping a PS1-voice engine labelled SPU2 would be the silent relabel D189-6 forbids (also in docs/189 189.17). Full bar at this close-out: build clean/zero ui warnings; ctest 251/252 (only the documented pre-existing driver_fit, 719.65 s); gate_song_info 121/121; unit_known_answers 44/44; selftests 20/20; ui-strings 344/344 en+ja; package verified. **2026-11-15 16:20 (P5 SOFTWARE MIXER LIVE):** play::SoftwareMixerRenderer lands behind play::Renderer for IT/NDS targets: it decodes the session bank's PSX-ADPCM (loop from the blocks' End|Repeat/Loop-Start FLAGS), schedules from the hub plan with the hub's seconds-based ADSR, mixes 64 voices, is deterministic/bounded, and names its limits (no reverb bus; module envelope/NNA not re-imported). kSoftwareMixerPlayback.rendererBuilt=true in the same change; Playback builds it from the session bank (named refusal when bankless) and the shell upgrades declared->running only when it is actually active. Real Awakening_edited.it through the shipped path: declared="software mixer" running="software mixer" fallback=0 built=1 active=1, 6 bank samples decoded, 495/495 notes resolve; unit_known_answers 44/44; gate_song_info PASS 121/121. Remaining P5: N64 RSP blocked on another agent's claimed codec/n64 files; native SPU2 not built (named). **2026-11-15 15:40 (IN-LANE VALUE EDIT HUB-FIRST):** the shipped effect-rack SetOperand action for AKAO level commands (0xA3 Volume / 0xA8 Expression / 0xAA Pan) now edits the HUB carrier (projection laws raw/127 and raw/63.5-1), bakes the command back with bakeAkaoLevelLanes under undo.label.rackValue, and adopts the edited hub so carrier and document agree. Proven through the shipped applyRackNodeEdit entry on the real FF7 document: hub-first=1 opcode=0xA3 tick=0 old=127 new=64 after=64 hub=0.5039 reverted=1 restored=127; gate_song_info PASS 119/119 (a build without the hub route would read stale hub=1.0 and fail, so the check discriminates). Other opcodes/families keep the native path. **2026-11-15 15:05 (LUFIA $F6 + LUFIA II LFO PROJECTED - last adapter gaps):** (1) $F6 detune: law is the tree's own bridge law (ratio = detune/0x80 -> 1200*log2(det/128) cents; detune 0 special-cased +12 semitones, which reconciles docs/179 with the probe), folded into following note pitches with the mid-note-retune limitation named; fixture-free lufia_spc proof: 0x88 -> +1.050 semitones, 0x00 -> +12. (2) Lufia II LFO measured with four controlled spcplay probes + a numpy autocorrelation tracker: rate = operand/8 Hz (16 -> 2.00 Hz, 8 -> ~1.0 Hz) and swing linear in master*vib-depth (96x64 -> 302.1 cents p-p; half either -> 143.7) fitted as master*depth/20.9 cents (+-5%); projected as HubVibrato points from $F0/$FF16/$FF18, tremolo NAMED (no hub volume-oscillation lane), half-sine waveform -> shape 0 named; fixture-free lufia_spc proof: rate 2.00 Hz, depth 294.0 cents. Verification: gate 118/118, lufia_spc + unit_known_answers pass. **2026-11-15 13:05 (LUFIA ADSR PROJECTED):** the Lufia ADSR gap is closed from measured facts: the driver writes S-DSP x5/x6 directly and the L2 handler disassembly gives the exact masks (AR=ADSR1 low nibble; DR=bits6-4+enable; SL=ADSR2 bits7-5; SR=bits4-0), so the bank now carries the raw driver bytes and the hub projection applies those masks per program/command, converting to hub seconds by simulating chip::SdspEnvelope at 32 kHz (attack/decay simulated; sustain level from SL; release = fixed 8 ms KOFF). L1 $0D/$0E buggy commands and GAIN-mode envelopes are skipped AND counted; $F6 detune and L2 LFO remain named gaps. Measured on the real Lufia II fixture: 20 envelope lane points; gate 118/118; lufia_spc green. **2026-11-15 12:05 (P5 NES ENGINE ACTIVE):** NES-source sessions now declare AND run their own 2A03 engine independently of the export target: config::sessionPlaybackProfileFor(targetId, sourceId) is the one answer (target names the engine, except a 2A03 source whose target is the PS1 fallback declares NES APU); Playback reads it in the engine-request predicate and buildSdspEngine, so an NES import builds NesApuRenderer from the hub plan while its export target stays ff7. rendererBuilt stays false and runningPlaybackForSession upgrades declared->running only when the renderer is active (a failed build still reports declared NES / running PS1 fallback=1). Measured on FF123NES/Final Fantasy (USA).nes: declared="NES 2A03 APU" running="NES 2A03 APU" fallback=0 built=1 active=1, plan 384 notes/3 tracks; gate 118/118. **2026-11-15 11:05 (P5 ACTIVATION GAP RECORDED):** the NES 2A03 renderer is built, tested and now selectable BY ENGINE at the Playback build funnel (declared NesApu -> NesApuRenderer from the hub plan; runningPlaybackForSession upgrades declared->running for both native engines only when active), and the app builds clean. BUT the gate proved no session can select the engine today: an NES import targets ff7 and ff1/2/3 are Future source-only rows, so no target declares NesApu; kNesApuPlayback.rendererBuilt stays FALSE (no declared-vs-running lie) and the gate asserts the honest state (NES row not selectable; no 2A03 claim while target is ff7), 119/119 checks. Also fixed two honesty defects found on the way: a stale Lufia adapter line claiming "NO writer yet" (writer is live) and the gate C-lufia assertion that passed on a substring accident while the carrier actually PROJECTS. Activation decision recorded in docs/189 189.14 (playback-capable NES target vs source-family routing). **2026-11-15 10:05 (P5: NES APU RENDERER BEHIND play::Renderer):** play::NesApuRenderer wraps the verified 2A03 core and consumes the target-neutral HubSchedule: melodic tracks -> pulse1/pulse2/triangle in plan order, first percussion track -> noise, further tracks dropped AND counted with named report lines; 2A03 pitch timers, velocity as constant volume, tempo-map frameAtTick/tickAtFrame, DC-blocked unipolar mix, status counters + voiceView. 12 new fixture-free synthetic-plan checks in unit_known_answers (33/33) cover configure/length/tick-frame round-trip/audible/bounded/dropped/report/voiceView/releaseAll. Named limits: no sweep/linear-counter, 11-bit pitch quantisation, block-exact gate, schema-v1 drum gap. Wiring into Playback for NES-declaring targets + declared-vs-running surface is the remaining P5 step. **2026-11-15 09:05 (P5 GROUNDWORK: NES APU CORE):** the first P5 engine's generator exists: chip::NesApu in the chip library - 2 pulse channels (duty/envelope/length), triangle, noise (LFSR + NTSC period table), the 240 Hz frame sequencer and the non-linear mixer, at 44.1 kHz from $4000-$4017. Nine fixture-free known-answer checks in unit_checks (21/21) pin the documented laws and caught two real mistakes: the frame sequencer must clock envelopes every step in 4-step mode (240 Hz, not once per four steps) and the frame clock must advance on fractional CPU time (truncated cycles made a 50 ms envelope decay 11 instead of 12 steps); a not-sounding triangle no longer leaves a DC term (exact-silence check). Named limits: sweep/linear-counter not applied; sub-CPU-cycle sampling truncation; this is a GENERATOR, not yet a play::Renderer adapter (NesApuRenderer + hub-plan wiring is next). **2026-11-15 08:10 (LUFIA WRITER LIVE - last writer family):** lufia1/lufia2 output drivers are real writers now. Unedited = byte-identical base snapshot (structural fingerprint); edited = measured Neverland re-encode (header bytes + instrument/percussion/FIR/sample tables kept; playlist pointers rewritten absolute L1 / relative L2; one linear section/track ending $FD + BE16(section)+$FF playlist; notes 4-byte; commands via operand width; loops skipped+written unrolled and named; data below $6100/first DIR; PC = probe.loadSongAram $16C3/$16B1/$356E). Core lufia_spc test passes both versions incl. the L2 law the test caught (playlist section pointers are relative too; absolute addresses had decoded a 119-note song as 3366). Gate 116/116: lufia1 1399/1399 notes key 52->53, lufia2 119/119 key 48->49, key-advanced=1. Named: hardware start not oracle-verified; loops unrolled. **2026-11-15 07:10 (SUZUKI RE-ENCODER LIVE):** an EDITED sd3/smrpg song now exports through the new `exportSuzukiSequence` (verbatim first, edited fallback) using the landed source-byte model via the new `OutputRequest::sourceByteSequence`; PC redirected at the measured song-load pattern+9 ($0394 SD3 / $03A4 SMRPG, byte-identical 79/79 + 103/103) with explicit registers; header $2000 rewritten in the version layout, kit/sample bank kept, loops unrolled (named). Gate: sd3 notes 49/49 key 58->59, smrpg notes 188/188 key 59->60, key-advanced=1, gate 114/114. Named separately: `edit::transposeSourceNotes` is AKAO-opcode-shaped and skips Suzuki note bytes below $80 (whole-song transpose gesture gap, queued). **2026-11-15 06:05 (verification at the current HEAD):** full ctest CLEAN **251/252** (only the pre-existing `driver_fit`; the earlier suite-only `spc_slot_bank_completeness` flake passed on re-run and is documented) after the SD2 writer, Lufia adapter and Lufia native-engine work; gate 110/110, hub_planner 239/239, project_roundtrip 17/17, selftests 20/20, ui-strings en+ja PASS, zero ui warnings. Latest packaged build dist/8Cetra-1723f79b verified on the packaged exe; docs/189 189.11 now holds the durable todo list (done / in progress / next in order). **2026-11-15 05:40 (LUFIA SOUNDS THROUGH ITS OWN ENGINE):** the Lufia session's declared S-DSP engine now RUNS the hub plan: gate B0z on the real Lufia1 fixture proves playbackEngine="SNES S-DSP" declared=... fallback=0 and the engine probe reports 21 DIR samples, plan 8 tracks/1399 notes, 12 notes started, peak 0.876, with 1162 notes resolving to instrument ids through the Lufia bank. Declared-vs-running agree. Gate 110/110, zero warnings. Named: the engine renders what the hub carries (ADSR/$F6 detune/L2 LFO gaps not heard, reported); Lufia writer still pending. **2026-11-15 05:10 (LUFIA ADAPTER LIVE):** the Lufia input adapter is live - `hub::projectLufiaSequence` reads the Neverland stream through its canonical events and the dialect-aware effect-lane walk (never the AKAO walk), carrying notes/programs via the same Lufia bank/tempo via the bridge law/level lanes ($F1->Expression, $F2->Pan, echo send)/decoded echo/loop/bank, and NAMING the gaps (ADSR, $F6 detune, L2 LFO, pending writer). Gate on real fixtures: Lufia1 8 tracks/1399 notes/19 controls; Lufia2 8/119/144 (both project); gate 109/109, selftests 20/20, zero warnings. The named refusal is gone. **2026-11-15 04:10 (SD2 WRITER LIVE - Phase C):** the SD2 driver's EDITED path is live: verbatim first (unchanged anchor), then fallback to the new `exportSd2SpcSequence` (FF5 V3 encoder with the SD2 variant: probe/tables profile Sd2, header $1A00, data $1A14, capacity from the base ESA echo page + first sample, start pair $0CF1/$0D76 from the measured probe; PC redirected there; the FF5 start-path flag patches are NOT applied and the report says so; labels rewritten FF5->SD2 + a limitation line). Gate B0y on the real SD2 fixture: transpose key 57->58, export, read the file back through the app's open path -> notes=1056/1056, first-key=58 (edited from 57); gate 105/105, selftests 20/20, full rebuild exit 0 (zero ui warnings). Named remaining: SD2 hardware start not oracle-verified here; Suzuki (sd3/smrpg) still refuses edited songs by name. **2026-11-15 03:30 (verification):** full ctest after the AKAO bake/ADD and SD2 probe work: first run 250/252 - `driver_fit` (pre-existing) plus a suite-only SEGFAULT on `spc_slot_bank_completeness`, which PASSES STANDALONE (36.7 s) and is the recorded flake class (same as target_library earlier); a SECOND full run came back CLEAN at **251/252** (only the pre-existing driver_fit), which confirms the SEGFAULT was the suite-only flake and not a code regression. **2026-11-15 03:00 (SD2 start pair resolved):** the last Phase C unknown is MEASURED: over all 69 SD2 fixtures the start-song body is at ARAM $0CF1 and its header-load loop at $0D76 (body+$0x85), with the CALL operand $061B and the $1A00 header (FF5: $0DA8/$0E47/+$0x9F, $0655, $1C00). New `codec::snes::probeSd2SongStart` finds the pair (or reports found=false with a reason); the shell SD2 readiness check calls it and the gate asserts "start-found=1 entry=0cf1 loader=0d76" on a real fixture (gate 104/104, zero warnings). All three Phase C unknowns (tables, song placement, start pair) are now measured; the remaining work is the writer itself (profile-aware placement + exportSd2SpcSequence + edited round-trip test). **2026-11-15 02:10 (AKAO ADD wired):** the shipped `addEffectToTrack` is now HUB-FIRST for AKAO-model documents (Volume/Pan/ReverbDepth -> hub point -> bakeAkaoLevelLanes -> document, native fallback otherwise), gate-verified on the real FF7 fixture: a hub-only volume point at tick 1 INSERTS 0xA3 raw 102 ("inserted=1 updated=5 free-tick=1 volume-raw=102 commands=2", gate 104/104). Wiring it found and fixed two quantization defects: the pan projection used (raw-64)/64 instead of the realization's raw/63.5-1 (raw-127 pan round-tripped as 126), and the bake's family match admitted 0xA9 for both Volume and Expression; the bake now skips no-op writes and matches by the realization's own opcode. The remaining 5 updated commands are a NAMED follow-up (projection normalization on first bake). source_byte_effect_bake 31/31, hub_planner 239/239, selftests 20/20, zero warnings. NOT done: in-lane value-edit gesture for AKAO docs. **2026-11-15 01:10 (AKAO bake + fade correction):** (1) the fade operand order was WRONG and is fixed: 0xA9/0xAB carry raw[0]=LENGTH, raw[1]=TARGET (the Player's own order); realize and projection both corrected, AKAO has no volume fade so a hub volume fade is written as 0xA9 ExpressionFade and NAMED approximated. (2) new `hub::bakeAkaoLevelLanes` reconciles AKAO-model level commands to hub lanes (INSERT for ADD, UPDATE value/length, REMOVE deleted) with the realization encoding and named refusals; source_byte_effect_bake gains its checks (30/30), hub_planner updated for the corrected fades (239/239), psx_projection 34/34, snes_projection 26/26, gate 103/103, selftests 20/20, zero warnings. NOT done: shell wiring of the bake into the AKAO ADD/value-edit gestures + gate check. **2026-11-15 00:10 (verification at this HEAD):** full ctest CLEAN run **251/252** (only the pre-existing driver_fit) after the note-duration-index fix and the P2b/infinite-loop/echo/envelope realization work; gate 103/103, hub_planner 239/239, project_roundtrip 17/17, selftests 20/20, loc_catalog checks PASS, ui-strings PASS en+ja, zero ui warnings; latest packaged build dist/8Cetra-5cf092fd verified on the packaged exe. **2026-11-14 23:40 (note duration index FIX):** root-caused the 960->1104 loop-close re-timing: the FF7 encoder derives an image-less note byte as keyClass*11 + (event.opcode % 11), i.e. the opcode low part IS the delta-table duration index, and realizePsxSequence wrote opcode=0 (duration index 0 = ONE TICK) - so realized notes played 1 tick and the clock did not advance, re-timing the 0xCA close. FIX: realized notes now pick the nearest delta-table entry and set opcode/duration/deltaTime accordingly; non-table hub durations are quantized, counted and named APPROXIMATED. The byte-level test now reproduces the loop close at EXACTLY tick 960 and its assertion was TIGHTENED to equality - the boundary is FIXED. hub_planner 239/239, full rebuild clean, gate 103/103, selftests 20/20. **2026-11-14 23:00 (loop bookkeeping + byte level):** realizePsxSequence now fills the image-less loop bookkeeping (Track::loops/loopPoint/loopEnd as INDEXES) so the FF7 writer layout agrees with the inline 0xC8/0xC9/0xCA events; a new byte-level test runs the realized infinite-loop model through layoutImageLessSequence -> akako::encode -> decode -> project and pins the written loop KIND as Infinite. It FOUND a named boundary: the decoded 0xCA close lands at tick 1104 instead of the model 960 (144-tick re-timing through the image-less layout/encoder), so the test asserts the kind and not the exact tick, and docs/189 records the discrepancy as a follow-up. hub_planner 239/239, full rebuild clean, gate 103/103, selftests 20/20. **2026-11-14 22:30 (infinite loops):** INFINITE loops are now realized by `realizePsxSequence` as the model's own 0xC8 LoopStart / 0xCA LoopAgain forever close (per track, report-named, no approximation), and the projection maps 0xCA back to HubLoopKind::Infinite. hub_planner asserts the events and the round trip (235/235); psx_projection 34/34, snes_projection 26/26, n64_playback 133 PASS, gate 103/103, selftests 20/20, zero warnings. Named remaining: byte-level export test of an infinite-loop hub edit. **2026-11-14 22:00 (P2b complete):** the TYPED lanes are now projected too (0xB4 vibrato with the measured 6.25/code rate law + 0xB5 depth, 0xA4 pitch slide with signed semitones on the last note, 0xAD/0xAE/0xAF/0xB2 ADSR + 0xB7 attack mode into HubAdsrLane), using ONE shared rate<->time law extracted to `hub/adsr_time_law` that `realizePsxSequence` now also calls (simulated `chip::spu::Ramp`, no drift possible). hub_planner round trip asserts vibrato/slide/envelope values (233/233); psx_projection 34/34, snes_projection 26/26, n64_playback 133 PASS (0-control exact report unchanged), gate 103/103, selftests 20/20, zero warnings. Named remaining: tremolo (no hub lane), typed modes beyond attack exp bit, sub-semitone slides. **2026-11-14 21:30 (P2b):** the AKAO projection now carries the LEVEL LANES - 0xA3/0xA8 volume/expression (raw/127), 0xAA pan ((raw-64)/64), 0xA9/0xAB fades with fadeTicks, 0xC2/0xC3 reverb send - in the same units the realization writes back; typed lanes stay NAMED not-projected, and a 0-control document keeps the exact old gap sentence (n64_playback exact report unchanged). hub_planner round trip asserts the level points survive (226/226); psx_projection 34/34, snes_projection 26/26, n64_playback 133 PASS, gate 103/103, selftests 20/20 (one transient selftest-ui FAIL then PASS on re-runs). **2026-11-14 21:00 (verification at session-end HEAD):** full ctest clean run **251/252** (only the pre-existing driver_fit) after the named-gap row and the SD2 measurements; gate 103/103, hub_planner 224/224, project_roundtrip 17/17, selftests 20/20, loc_catalog 14616 checks, ui-strings PASS en+ja, zero ui warnings. Latest packaged build dist/8Cetra-62d4f4c9 verified on the packaged exe. **2026-11-14 20:30 (Phase C measurement):** probed the real SD2 snapshot for the start-up routines the Phase C writer needs: the FF5 start-song body does NOT occur (start-bodies=0), but a header-load-loop-shaped block DOES at ARAM $0D76 with operand window 10 F5 01 1A (the 1A matches the measured $1A00 header candidate). Tables still resolve (lengths=15/widths=46 at $152C/$1484; tuning=8/adsr=8/slot-adsr=10). Remaining unknown narrowed to SD2's start-song body (distinct from FF5's), to be located by measurement or refused by name. Gate 103/103, zero ui warnings. **2026-11-14 20:05 (honest surface):** the Song Info Central Format (Hub) row now shows "N named gap(s)" (localized `song.hub.namedGaps`) whenever the hub realization reports approximations/not-realized facts, and the pane summary carries `hubGaps=`; gate 103/103 (SMRPG hubGaps=1, the S-DSP echo approximation), loc_catalog 14616 checks, selftests 20/20, zero ui warnings. **2026-11-14 19:40 (Phase C readiness):** measured on a real SD2 fixture through the shipping functions - `probeSd2Spc` isSd2, `locateFf5Tables(spc, Sd2)` resolves lengths=15/widths=46 ($152C/$1484), `readFf5InstrumentTables(spc, Sd2)` gives tuning=8/adsr=8/slot-adsr=10, and the two song-header candidates are measured (ARAM $1A00 0xAEAB,0xAEAB; $1C00 0x9375,0x9375). Gate gains check B0y (103/103). Next: profile-aware FF5 writer + exportSd2SpcSequence + edited round-trip test. **2026-11-14 19:00 (verification):** full ctest at this HEAD after the realization increments (level lanes, counted loop, typed lanes, envelope, echo) - **251/252**, the only red the pre-existing `driver_fit`; gate 100/100 (SMRPG realization named-drops 0), hub_planner 224/224, project_roundtrip 17/17, selftests 20/20, ui-strings PASS en+ja, zero ui warnings. README's central-format paragraph now says the WRITER half consumes the hub too and names the SPC Phase C re-encoder as the one writer gap. **2026-11-14 18:40 (C/D):** the S-DSP echo state is now realized as a NAMED PS1 reverb approximation using the measured law already in `chip/psx_reverb.h`: the preset comes from `psxReverbFromEchoDelay` (never invented), a 16-bit `0xEA ReverbDepth` carries the echo return level, and the report NAMES that the echo feedback/FIR have no PS1 equivalent. hub_planner asserts preset/depth/naming (224/224); the gate's SMRPG realization now reports named-drops 0 (echo/loop/typed/envelope all carried with named approximations), gate 100/100, selftests 20/20. Remaining named: infinite loops, the SPC writers' Phase C re-encoder. **2026-11-14 18:15 (C/D):** the ADSR envelope lane is now realized by `realizePsxSequence` as the four AKAO ADSR commands (0xAD attack rate, 0xAE decay rate, 0xAF sustain level, 0xB2 release rate) with each rate FIELD chosen by SIMULATING the chip's own `chip::spu::Ramp` generator (nearest segment time; attack honours the lane's exp/linear flag, decay exponential toward the hub's sustain level, release linear) and NAMED approximated (quantized fields, no mode command). hub_planner asserts the emitted events and that the chosen attack re-simulates near 0.01 s, sustain nibble 3 for 0.25 (219/219); gate 100/100, selftests 20/20. Remaining named: S-DSP echo state, infinite loops, the SPC writers' Phase C re-encoder. **2026-11-14 17:50 (verification):** full ctest at this HEAD: first run 249/252 with two suite-only SEGFAULTs (ff6_spc_slot_envelopes, ff6_name_join) that both PASS standalone (12.6 s / 27.3 s), and a second full run clean at **251/252** (only the pre-existing driver_fit) - the recorded suite-only flake class, not hidden. §189.9's C row now states the shipped truth (PS1 writers consume the hub realization; SPC writers' edited-document refusal is the named pending Phase C re-encoder). **2026-11-14 17:25 (C/D):** the TYPED lanes are realized as NAMED approximations - vibrato 0xB4 (delay, rate code from the measured 6.25/Hz law, shape) + 0xB5 depth, pitch slide 0xA4 with integer semitones relative to the preceding note; the FF7 depth law is pitch-relative and 0xA4 carries no cents, so both are APPROXIMATED (named) and counted, while the ADSR envelope lane stays NOT realized. hub_planner asserts the exact events (217/217), gate 100/100, selftests 20/20. **2026-11-14 17:00 (verification at this HEAD):** full ctest re-run after the hub-realization level-lane and counted-loop work, the hub-first edited export and SPC0 — **251/252**, the only red the long-pre-existing `driver_fit`; gate 100/100, hub_planner 214/214, project_roundtrip 17/17, selftests 20/20, ui-strings PASS en+ja, zero ui warnings.
Packaged (latest, 2026-11-28): `dist\8Cetra-c47933c3-win64.zip` SHA256 `2D0E2705…C97D4A` (docs/221:
resonance/seek/NNA, the live `akseq_mixer_render` MCP tool with `mute_mask` and `dropout_repairs`, the 2 ms
volume/expression ramp, source loop points/crossfade and the IT mixer's dropout/note-end repair). Verified in
isolation: launch + screenshot, `--selftest-edit` PASS, `--selftest-ui` PASS, `--ui-strings` en+ja 457/457,
catalogue; older zip pruned and the macOS release zips restored.
Packaged (older): `dist\8Cetra-d04bad81-win64.zip` SHA256 `49D1EF1E…FF9081` (ALL native-engine Song List previews now run their target engine: .spc S-DSP rows, N64 RSP, NES APU, IT software mixer, and - newly closed - FFX SPU2 (the wrapper had not copied the bank) and the N-SPC sound effect (fixed driver period now authoritative on the model, 157.043 BPM); Player only for PS1/NDS sessions and the named no-tempo fallback, and SNES ROM-mode previews match their session which also lacks SPC material; packaged exe verified: selftest-n64 PASS, project selftest PASS, --selftest-songlist-preview PASS incl FFX engine + actr-sfx 157.043, ui-strings PASS en+ja; release row: build clean/zero ui warnings, selftests 20/20, gate 139/139, unit 57/57, project_roundtrip 17/17; full ctest was stopped at the user's request after the counts already showed only the pre-existing driver_fit plus suite-only flakes that pass standalone (instrument_standard 359/359 standalone); earlier `dist\8Cetra-3f8af687-win64.zip` SHA256 `3624BDBB…D402F4E3` (Journey's End plan fix + preview now runs the sequence engine for .spc SNES rows; packaged exe verified: selftest-n64 PASS, project selftest PASS incl HUB0, --selftest-songlist-preview PASS with the S-DSP engine preview active and its measured echo/VU facts, ui-strings PASS en+ja; release row: build clean/zero ui warnings, selftests 20/20, unit 57/57, gate 139/139; full ctest 248-250/252 with only the pre-existing driver_fit red plus suite-only flakes (lufia/ninspc lane audits, spc_slot_bank_completeness, loc_catalog) that PASS standalone and in isolation, recorded in this file) (user FF4/Lufia report fixed: FF4 GAIN expression decays projected into per-note envelope lanes + engine decay mechanism unit-pinned; Lufia bank DIR-slot join rows=34 slotted=34 resolved=34; Lufia stop 1207ms -> 255-267ms; packaged exe selftest-n64 PASS, project selftest PASS incl. HUB0 reconciliation, ui-strings PASS en+ja); earlier `dist\8Cetra-92b7208d-win64.zip` SHA256 `6366B58E…2BC89` (last two named items: native SPU2 engine LIVE for FFX targets + undo-of-hub-state fixed; packaged exe selftest-n64 PASS, project selftest PASS incl. HUB0 reconciliation, ui-strings PASS en+ja; release row: unit 55/55, gate 133/133, selftests 20/20, full ctest 250/252 = the documented pre-existing driver_fit + a suite-only ff6_name_join SEGFAULT flake that passes standalone twice); earlier `dist\8Cetra-d6639c7c-win64.zip` SHA256 `E18D9C7C…F2171BE729` (SNES native-S-DSP pitch defect FIXED + tempo audited per family against the preview Player; N64 target runs its own engine with native VADPCM material and the AL aux bus; packaged exe selftest-n64 PASS, project selftest PASS incl. HUB0 reconciliation, ui-strings PASS en+ja); earlier `dist\8Cetra-7d33ff7c-win64.zip` SHA256 `129A82F9…29BE3` (SOFTWARE MIXER engine live for IT/NDS targets: a real .it module runs it with declared==running, 6 bank samples decoded, 495/495 notes resolve; packaged exe selftest-n64 PASS, project selftest PASS incl. HUB0 round-trip, ui-strings PASS en+ja); earlier `dist\8Cetra-0a4cd158-win64.zip` SHA256 `BE5CE0CA…B38C5` (Lufia ADSR lane projected; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-a88e2568-win64.zip` SHA256 `C1BAE21E…10719E6` (NES 2A03 engine active; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-081a71b3-win64.zip` SHA256 `8209B8F5…7035C298` (Lufia writer live; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-e987359b-win64.zip` SHA256 `E27EB5A7…5A4D42FF` (Suzuki re-encoder live; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-1723f79b-win64.zip` SHA256 `CA0A6262…02BF524` (Lufia native engine proven; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-aa79912b-win64.zip` SHA256 `43FFA482…D19E6176` (Lufia adapter live; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-645722dc-win64.zip` SHA256 `BFA244FD…38F9995` (SD2 re-encoder live; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-487ee16a-win64.zip` SHA256 `FE9383EE…F677CAB` (SD2 start pair measured; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-c979eb8e-win64.zip` SHA256 `28B04D0B…BAC994F0` (hub-first AKAO ADD; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-d8dc1a14-win64.zip` SHA256 `13E8693F…4BCBF738` (AKAO bake + fade-operand correction; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-5cf092fd-win64.zip` SHA256 `CF8FCA61…05BC5CD7` (note duration-index fix; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-2e58ccdb-win64.zip` SHA256 `631CD367…EF3AA1A2` (loop bookkeeping + byte-level check; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-ecdc41f8-win64.zip` SHA256 `60C2DB69…F5F9615C` (infinite-loop realization; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-a4a3fe12-win64.zip` SHA256 `CD7D9F2D…48C0A2F` (typed-lane projection; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-a9e79cab-win64.zip` SHA256 `EB7F63C1…378CB81` (level-lane projection; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-62d4f4c9-win64.zip` SHA256 `14143B26…FF345F0` (SD2 start-up measurement; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-b639f253-win64.zip` SHA256 `67635E08…D52FC86` (named gaps on the hub row; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-1e4a597f-win64.zip` SHA256 `B1B5D987…549771D` (SD2 Phase C readiness; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-801a5dd8-win64.zip` SHA256 `C256289C…B05E7D9B` (echo approximation; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-2c7871d7-win64.zip` SHA256 `8F327139…D1BF243BD` (envelope-lane realization; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-a16a8f9d-win64.zip` SHA256 `6F41D3C1…BD1E2C8CC` (typed-lane approximations; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-8aaedd37-win64.zip` SHA256 `8AEF724C…CFFAA092` (counted-loop realization; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-f49a5cf4-win64.zip` SHA256 `168F16C3…CE25C3B` (level-lane realization; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-1e1706cd-win64.zip` SHA256 `76AE520E…15DA522` (hub-first edited export; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-11079f8d-win64.zip` SHA256 `1BE71CB9…03DFC103` (SPC0 persistence; packaged exe selftest-project PASS incl. SPC0 checks); earlier `dist\8Cetra-d68639ad-win64.zip` SHA256 `CE366B5C…7C5C2221` (both-engine hub authority; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-2a55521e-win64.zip` SHA256 `6131E083…AE8F20D2` (hub-first playback; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-30ff192a-win64.zip` SHA256 `F23AC602…F9A7467A` (hub->AKAO-PSX realization; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-337ee803-win64.zip` SHA256 `8942C0B3…E952F0AC` (edited-export evidence; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-3e9d8a95-win64.zip` SHA256 `4C12636B…690D0295` (visible hub row; packaged exe screenshot looked at); earlier `dist\8Cetra-f5e9a217-win64.zip` SHA256 `EDF8DB53…C995EAE` (HUB0 reconciliation; packaged exe selftest-project PASS); earlier `dist\8Cetra-46a37614-win64.zip` SHA256 `0302F170…1E853D5D` (hub-first HUB0; packaged exe ran --selftest-project PASS); earlier `dist\8Cetra-77de1b39-win64.zip` SHA256 `6FFA901D…FE2EFE9` (carrier staleness fix; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-bf84ee55-win64.zip` SHA256 `744F04E4…C061F7A` (hub-first effect delete wiring; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-5bff54c6-win64.zip` SHA256 `7E891CDE…06BA079` (hub edit seam + differential bake fix; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-ff929357-win64.zip` SHA256 `E0B35E61…11097804` (live planner ledger; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-124581d5-win64.zip` SHA256 `8CB63FAB…0C148B2C` (session hub carrier every route; packaged exe selftest-n64 PASS); earlier `dist\8Cetra-243ba3e6-win64.zip` SHA256 `503DD18B…FD358137` (hub carrier; packaged exe ran `--selftest-n64` PASS asserting the carrier); earlier `dist\8Cetra-b2c2992e-win64.zip` SHA256 `3EC0C77A…7468B91` (CT cross-song carry-over fix; packaged exe verified and looked at on the CT fixture: "ARAM SNES S-DSP 42K / 64K (65%)"); earlier `dist\8Cetra-76f87753-win64.zip` and `dist\8Cetra-bf86503f-win64.zip`; the packaged exe verified directly (ui-strings
PASS, Song Info screenshot byte-identical to the build tree's, "ARAM SNES S-DSP 57K / 64K (89%)"); full ctest
249/250 with only the pre-existing `driver_fit` red.

Snapshot: **2026-11-17** (`git log` is authoritative for the commit). **v0.8.10 is tagged and published** (tag
`v0.8.10` = `3a9d04dc`; notes `docs/releases/0.8.10.md`; release
<https://github.com/matvtssf/8Cetra/releases/tag/v0.8.10>; archive `8Cetra-0.8.10-win64.zip`, 42.7 MB, sha256
`038afe2d…1a773460`; **519 commits since v0.8.9**, 2026-11-12 → 2026-11-17, docs/178–docs/207): **the central
format is the playback path** (docs/188/189 — one `hub::HubScore` per session and six native engines: S-DSP, NES
APU, N64 RSP, PS2 SPU2, the IT/NDS software mixer and the GC DSP; the PS1 Player is one engine among them, never
the silent default), **four new input families** (Lufia 1/2 docs/179–183, GameCube/Wii JAudio docs/194–195, Wii
JAudio2 / Mega Man 9 / WiiWare WAD docs/196–197, PSX disc streams docs/201), the **hub-native MIDI/SF2 export**
(docs/205), the **every-output-format export audit** (docs/206, which found and fixed the Mario 64 track-rush),
the **AKAO capability bake** (docs/207 plus `0760a288`, where the polyphonic split is written and tested but
behind a default-off flag because `bakeSourceByteEffects` refuses a track count that differs from the hub's), and
the SNES **preview == sequencer** round (docs/198/202/203/204, `gate_song_info` [P] 10/10 families). The version
stayed on the 0.8 line at the owner's explicit request on 2026-11-17 (*"we're not near a 1 yet"*). Gate before
release: full rebuild exit 0 with zero warnings from `ui/` and `core/`; full ctest **250 of 263** with the five
pre-existing reds (driver_fit, target_effects, target_library, ct_snes, gc_engine) and 8 fixture skips;
`selftests_all` **20/20**; `--ui-strings` **363/363** en+ja. Two `gate_` tests were fixed in `ac52696a` (the N64
gate had silently required the caller to export `AKSEQ_N64_ENGINE=1`, and `autoSlurChanged` was an unconnected
signal). The **GitHub release IS published**; the repository is still private, so in-app self-update stays dormant
(docs/146).

Snapshot: **2026-11-12** (`git log` is authoritative for the commit). **v0.8.9 is tagged and published** (tag
`v0.8.9` = `246ae7e4`; notes `docs/releases/0.8.9.md`; release
<https://github.com/matvtssf/8Cetra/releases/tag/v0.8.9>; archive `8Cetra-0.8.9-win64.zip`, 24.2 MB, sha256
`0f6e6e4d…a5f77` — also preserved in `scratch/release-zip-backups/`; 3 commits since v0.8.8): the **N64
input-driver audit round** (docs/176 — the six 2026-11-12 ear reports measured against the USF oracle: the
BYTES-route font-id recovery takes End Credits to font [33], 147/147 uses; the N64 bank's own instrument rows
replace the FF7 catalogue; one `.miniusf` opens one song; USF-rip titles name 105/109 ROM rows; the general
integer-block loop law takes End Credits A from 133 to 13 snapped uses (47 → 4 cent residual); the release
ladder matches the oracle at 0.6502 s vs 0.682–0.700 s; a stage timer and the cached companion-USF title scan
answer the loading-speed report; the USF-oracle MCP is registered live) and the **output-driver export /
local-library-cache round** (docs/177 — the six misrouted `.spc` writers now export, FFX keeps `.minipsf2`, FF8
copies its real `_lib` companion, the refused-CLI crash is gone, N-SPC same-system exports use the landed
decode, and all fifteen load-cache stores ask with the fuller-cache warning). The one red gate stays
`driver_fit` (FF4 EXPORT fallback drum naming, pre-existing since `e71107bb`; docs/175 item 5). The **GitHub
release IS published** — the first since 0.8.4 — using the machine's stored git credential; the repository is
still private so in-app self-update stays dormant (docs/146).

Snapshot: **2026-11-12** (`git log` is authoritative for the commit). **v0.8.8 is tagged** (tag `v0.8.8` =
`38d6b516`; notes `docs/releases/0.8.8.md`; archive `8Cetra-0.8.8-win64.zip`, 24.2 MB, sha256
`47a42473…56cc` — also preserved in `scratch/release-zip-backups/`; 101 commits since v0.8.7): the
**FF5/FF6/CT driver bug sweep is shipped** (docs/175 WPs A–K: resident-pad loops, FF6 names, `$DB` tuning,
FF5 vibrato depth ramp, the `$D6` 0.4× law falsified, Slam Shuffle noise takes, S-DSP MVOL echo + ROM-SFX
unity, loop markers + the Markers-tab follow-loops policy, CT 102's ending decoded and exported as a linear
pass, PWM pitch + editable PWM settings, CT captured state + Ozzie Scream's SFX, the Ozzie Laugh misroute,
and the FF5 noise rounds — residuals named in docs/175) and the **N64 user-report rounds continue**
(USF/miniUSF sets, sample mapping and pitch, loop seams, SFX, the engine-reverb simulation, the N64 driver,
the VU meter). The one red gate is `driver_fit` (FF4 EXPORT fallback drum naming, outside the sweep's list;
docs/175 item 5). **v0.8.8's GitHub release was never created** (that 06:00 publishing session had no token;
v0.8.9, the snapshot above, is the first GitHub release since 0.8.4, and the repository is still private so
in-app self-update stays dormant — docs/146).

**Post-0.8.7 N64 user-report round (2026-11-10, docs/171):** the three issues the user reported after
0.8.7 are fixed and verified. A folder of miniUSFs now opens as ONE source: `codec/n64/n64_usf` parses
the PSF-family sparse ROM + save state, the Songs tab lists the rip's tracks with their real tag titles,
and when the game's ROM sits beside the USFs its table-aligned set supplies the AudioTables/soundfont/
sample bank (SM64: 38 rows, Title Theme → sequence 2, bank 82/82 uses; OoT: 108 rows, Kokiri Forest
refused by name, Enter Ganondorf → sequence 35, bank 52/52 uses). The ROM "wrong samples" causes were
measured and fixed: the import emitted no `0xA1 ProgramChange` at all (every note played the default
articulation), and the loop-plan refusal silently dropped 39 of Title Theme's 82 program uses (564 of
4,008 notes had no instrument); the bake and the exact→block-snap→one-shot fallback now resolve 82/82
uses with 0 notes without a use and a measured 19.8 dB encoder SNR (the old "0.0 dB" was a >100 dB
sentinel), and the timbre balance now matches the USF oracle (centroid 1,335 vs 1,272 Hz). The N64
Songs tab previews and plays every row (the preview had no N64 branch) and opening a ROM brings the
list to the front. The SM64/Zelda64 engine reverb is a cleanroom software simulation
(`play/n64_reverb.h/.cpp`, decomp behaviour references only) wired into the Player's wet-send bus for
N64 sessions with solo/bypass semantics and its own gate. Verified: `n64_usf` 37 synthetic / 75 fixture
checks, `n64_playback` 116, `n64_reverb` 67, `n64_import`/`n64_bank` 520/361, real-fixture Songs-tab
screenshots, and the ui-strings catalogue. Commits: `eb61f7d7`, `dd311525`, `e3b8e23e`, `cdea4800`,
`3321847f`, `2ab1d122`, `ead8ed77`, `110097ea`, docs `ea258855`. The release package must be rebuilt
before the user sees these fixes (AGENTS §5). Open: the measured −12.04 dB Player volume-unity defect
(`player.cpp` uses the register word 0x3FFF as the chip's internal level; next playback increment,
rebaselines amplitude pins), drum attack character, Kokiri Forest's missing USF bytes (present in the
save-state RDRAM cache), MM unmeasured (no fixture).

**N64 sample-rate + song-list follow-up (2026-11-10, docs/171 §171.6):** the user's post-round reports
("all instruments and drums sound wrong", "I still don't get a song list", "Item Catch is Hyrule Field",
"sound effects truncated / non-voice effects missing") are fixed and oracle-verified. The tuning law is
now `unityKey = 39 + 12*log2(44100/storedRate)` with `fineTuneCents = (unityKey - unityKeyFull)*100` and
NO loop-residual fold into pitch; the dev oracle was extended with coded-ADPCM block bytes that byte-match
the ROM `.tbl`, identifying 1696/1696 blocks and letting per-note pitch be compared directly: current tree
23/23 and 82/82 associated notes within 1 cent (melodic median 0.29-0.37 c; drums 0.25-0.32 c; pre-fix
89.7 c). Drums play at the sample's natural pitch (percussion note/tie key 39, 1459 NOTE + 14 TIE events);
exact-grid route B is accepted only for a 32000 Hz source (native stored rates restored, no 28000 truncation).
Open > Folder recognises USF folders / ROM folders / extracted sets (38 SM64 rows, 108 Zelda rows measured),
and opening either an N64 ROM or a miniUSF folder now RAISES THE SONG-LIST PICKER (new
`SongListDialog::Mode::N64` over the same catalogue the Songs tab renders; the listed modal is photographed
for the 108-title Zelda set and the 35-row SM64 ROM). The first Folder interception used
`extractedN64SetRoot`, which returns any directory, so it briefly sent EVERY folder (FF7PSF included) to the
N64 loader; fixed with the single `ui::isN64SourceFolder` predicate and pinned both ways ("Folder: FF7PSF
stays on the PSF folder path"). The Songs-tab preview imports `N64SongEntry::sequenceIndex` instead of the
row (row 6 "08 Item Catch" -> sequence 34; `--selftest-n64` pins it). The Sound Effects tab now gates font
rows to their sample length (longest real row 5.4794 s: 48 -> 529 ticks; 108/177 rows were truncated before)
and enumerates Zelda64 sequence 0's seven per-bank CHAN dyntables (177 font + 1259 engine + 1 class = 1437
rows; SM64 unchanged 624). Verified: build zero warnings, ctest 238/238 with `AKSEQ_N64_DIR`, `--ui-strings`
345/345, n64_bank 366/0, n64_import 520/0, n64_playback 116/0 (renders re-pinned), n64_sfx 211/0 with
fixtures (171/0 synthetic-only), `--selftest-n64` PASS (folder predicate both sides, row->sequence, picker
request) and the GUI photographed (N64 picker for both the Zelda set and the SM64 ROM; PSF folder picker
unchanged). Commits `9dc2b888`, `1d1f0cae`, `f19f7d1b`, `30645936`, `1ab15cd7`; **`dist\8Cetra` rebuilt from
`1ab15cd7`** (`8Cetra-1ab15cd7-win64.zip`, sha256
`525e306e2fe001be6cc1087dc98097c59a624ac19ff7b28f8cc17058b92060ec`), and the packaged exe itself passes
`--selftest-n64` with the FF7PSF-stays-PSF line and the picker-request line. Package rebuilding required waiting for another
session's in-flight `tests/snes_spc_route_audit.cpp` edit; that file is left dirty (not ours). Open:
volume unity (−12.04 dB), drum attack character, model-vs-USF absolute timing/tempo (walker variation
branch), synthetic-wave base-key convention, MM's seq-0 layout (no engine rows; report says so).

**v0.8.6 is tagged** (tag `v0.8.6` =
`1cac866`; notes `docs/releases/0.8.6.md`; archive `8Cetra-0.8.6-win64.zip`, sha256
`478a0bcf…705cb` — also preserved in `scratch/release-zip-backups/`; 61 commits since v0.8.5): the
**neutral hub is the editor** (docs/158 decision, Phase 1 projection for N-SPC/Suzuki/NES, Phase 2
foundation), **imported source-byte songs are editable** (notes as the output music, effect rack tabs in
their own dialect), the **box-selection group drag**, **IT export following the Player's laws** (bank-ADSR
envelopes — since docs/229 §229.5 the hub's ADSR lane where the bank register is a bake's transparent pair —
slur law, fades, drums), the **Suzuki engines' measured driver laws** (the wrong-register echo
defect fixed; the S-DSP echo, not the PS1 reverb; pitch median +0.7 cents vs the cartridge),
**foreign→PS1/PS2 exports verified in the real player**, the **edit-while-playing seam**, the
**double-render fix** (song at 2× with a click every buffer), **MIDI patches through the output driver's GM
catalogue**, and the **Help ▸ Driver Status audit** with release-order driver lists. The GitHub release is
**not published** (no token in the publishing session; docs/146 records how). **v0.8.5 is tagged** (tag `v0.8.5` =
`1aca4f6`; notes `docs/releases/0.8.5.md`; archive `8Cetra-0.8.5-win64.zip`, sha256 `faaa8355…8e3e`; 50
commits since v0.8.4): **MIDI import 2.0** (analyse the file, offer the
optimisations, use each driver's own vibrato/pitch-slide/loop commands, per-source-track patches and inferred
slur, SF2 as a sound library; the reported silent-import and notes-cut-short defects fixed), the **`.8CT`
project file v1** with its optional `HUB0` hub chunk, the **neutral hub's H2** adapters/planner/fidelity
ledger, **"One Open"**, the **Score view** fixes, VU meters during a Song List preview, bundled fonts, and the
editor defect rounds. The GitHub release and its assets are **not published** (the publishing session had no
token); the tag and the verified package exist, and docs/146 records how to publish it. **v0.8.1 is released**
(tag `v0.8.1` =
`c404398`; notes `docs/releases/0.8.1.md`; artifacts in `dist/`; GitHub release published 2026-10-28 with the
zip, its `.sha256` and `files.json`). It carries **125 commits since v0.8.0**: the bilingual EN/JA audit, the
FF4 / Chrono Trigger / N-SPC / FF5 / FF6 sound-effect rounds, the Score tab, PlayStation disc images, and an
update dialog that renders the release's changelog as markdown. **v0.8.2 is released on 2026-10-28** (tag
`v0.8.2` = `86ecd3f`; notes `docs/releases/0.8.2.md`; archive
`8Cetra-0.8.2-win64.zip`, sha256 `7d8eddc3…cc95`): the PS2 VU strip's second row, Letter-ratio score pages with
a page indicator, and the Score view's Print button. **v0.8.3 was released and then WITHDRAWN the same day**
(GitHub release and tag `v0.8.3` deleted at the owner's request; record in `docs/releases/0.8.3.md`): its page
kept the Letter ratio but the SHEET grew to the tallest system — the owner measured *"more like 8 1/2 x 20"* —
and it added an in-app print preview modal, which the owner did not want (*"Windows 11 has a built in print
preview I wanted"*). **v0.8.4 replaces it (2026-10-28; tag `v0.8.4` = `f62e9da`, notes
`docs/releases/0.8.4.md`, archive `8Cetra-0.8.4-win64.zip`, sha256 `5cc08bd6…8961`)**: `fitContentToPage()`
draws the whole score through one uniform content scale so every sheet is exactly US Letter (a 16-part FF7
score is a miniature page at `scale=0.553`, a 2-3 staff song at `1.000`), and the Print button bakes the sheets
to a PDF and opens it in the system PDF viewer, whose preview and print path are the real ones;
`--score-print-pdf` verifies every page is 612 x 792 pt (8.5 x 11 in). The 2026-10-17 audit-fix programme is
**closed out**. The owner's instruction of 2026-10-25: **all feature rounds are closed — bug squashing only**
(the owner's 2026-11-03 orders for the MIDI import 2.0, `.8CT` and hub rounds superseded it for those rounds).

**The update feed is the PUBLIC repository's latest release, and this repository is private (the owner's choice
on 2026-10-28), so a shipped build's automatic check stays dormant** — the path is verified with
`--update-source` (docs/146); it starts working when the repository is made public. The release body is the
version's own `docs/releases/<version>.md` and the offer dialog shows it verbatim (markdown, 120 KB cap,
`AKSEQ_SHOT_NOTES_END` for the scroll-to-end capture).

Closed before the release: **SD2** (docs/133) and the **SuzukiSnes** family SD3/SMRPG (docs/134) land and play
(native `sd2`/`sd3`/`smrpg` writers remain Phase-C stubs, so those games never default to ff7), and
**FFX / PS2-SPU2** is executed (docs/144; round section at the end of this file). Nothing below is a work plan.

## The N64 import lands: app open route, Sound Effects tab, OoT locator, audible playback (2026-11-09, docs/165-170)

The family researched and specified on 2026-11-08 (next section) is now a **working input family**. Every
claim below was measured in this checkout.

**The in-app route.** Opening a `.z64/.n64/.v64` ROM or a file inside an extracted set builds the family's
loader set image (`ui/n64_preview.h`: SM64's ALSeqFile locator, the Zelda64 dmadata → Yaz0 → segment-tiling →
AudioTable locator, or the extracted-directory roles) and imports the chosen member through the registered
`n64` `InputKind::SetImage` driver. That needed one contract addition: `ImportOptions::sourceSlot`, because a
set image carries the whole game's sequence list and the caller must name the member. The Song List shows the
set in a new `Mode::N64` catalogue (badge, Music/Sound Effects tabs, [Active] marker), Song Info shows
NINTENDO 64 (AUDIOSEQ) / N64 MML (AUDIOSEQ), and the status bar names the file, tracks and notes. A title no
locator claims is refused BY NAME. The automatic first member is the first MUSIC one (SM64 member 1; the
census extraction's `.prg` programs are labelled; a ROM-located set is probed with the ABI walker because its
blobs are all `seq_<n>.aseq`). `--n64-rom [--n64-song N]` and `--selftest-n64` drive the same functions.

**Real-ROM evidence.** SM64 (USA, 8,388,608 B): locator ctl 97,856 B @0x57B720 (+64 pad), tbl 2,216,704 B
@0x593560 (+16 pad), sequences 114,112 B @0x7B0860 (35/35 decode), `gBankSetsData` 160 B @0x7CC620 (46
assignments); member 1 = 12 tracks / 76 notes, bank built (8 articulations, 85,760 PSX bytes after the
ragged-VADPCM fix); rendered through the real Player: peak 5015 (−16.30 dBFS), RMS −32.09, FNV
`0xDC0DA63D0DFD9A40`. OoT (USA Rev A, `.v64`-order, 33,554,432 B): dmadata 0x7430 (1510 entries, 1456
Yaz0), segments 117,328 / 325,264 / 4,590,288 / 1,064,688 B, AudioTables at code+0x102860/0x102C90/0x103380
+ the 448-byte font list, 109 real sequences, **109/109 import**; member 3 = 23 tracks / 407 notes, bank
built (8 articulations, 273,216 PSX bytes, ARAM fits); rendered: peak 8590 (−11.63 dBFS), RMS −26.64 dBFS,
FNV `0xE0971B276FC04421`. `psfinfo --n64-render` reproduces both (SM64 peak 6287 / RMS −37.7 dBFS; OoT ROM
peak 8590 / RMS −27.1, checksum `0x4102BE27FA7C23B9`) with a WAV and exit 0.

**Sound Effects tab (N7b).** `n64_sfx.h/.cpp` decodes ONE row to the same `N64Import` a song is. Zelda64 font
SFX lists become a real one-note document + one-articulation bank (measured retail rows 177: fonts 0/1 =
136+41); SM64 soundref entries decode the target channel script from sequence 0 through the ordinary walker
(624 offered, 623 decode, 1 named refusal — an IO/envelope-only script); the honest ENGINE-ONLY summary row
is kept with `verified = false`. The tab lists 625 SM64 rows / 178 OoT rows (measured + summary), and opening
an effect goes through the same adoption a song does.

**Four measured bank fixes (N2).** The Zelda64 bank half was compile-only; the synthetic OoT set and the real
fixtures found four defects, each fixed and pinned by `n64_bank` (107 → 330 checks): OoT EnvelopePoint file
offset was used as a vector index (offset 0 must be the engine default); fonts with NULL instrument slots
were refused by the parser (real OoT: 528 slots / 393 instruments, 30/38 fonts have null slots); SM64 `.ctl`
sample sizes are align2-padded and the decoder refused the ragged tail (199 real ragged records; whole frames
are now sliced — no frame refusals remain); the whole-set parser refused the extracted-set convention of ONE
Soundfont blob = whole Audiobank segment with many descriptor rows. A companion OoT ragged slice landed too
(real corpus: 712 sample headers, 322 ragged tails, 1,090,890 VADPCM frames). Named remainder: the
exact-loop-grid solver's rate-band refusals leave 61 of 97 program uses unresolved on OoT sequence 3, reported
by name in every import report; the SM64 US bank resolves 30/35 on sequence 1 and 43/82 on sequence 2.

**Test gates.** `n64_import` 496 checks (full-set built/degraded/refused shapes, driver-route equivalence,
deliberate breaks); `n64_bank` 330; `n64_locate` 119 with fixtures / 104 synthetic; `n64_sfx` 169 with
fixtures / 143 synthetic; `n64_playback` 110 with fixtures / 63 synthetic (hub projection seams + the real
renders above). `--ui-strings` 346/346 in en and ja. `--selftest-n64` PASSES with both real ROMs.
Screenshots looked at in `shots/n64-round/` (Song List / Sequencer / Song Info / SFX tabs for both games, and
the SM64 and OoT ROM sessions).

**Dated corrections landed in the references.** docs/165: `gBankSetsData`'s payload is **160 B** in a
256-byte allocated span (96 B padding), and the `.ctl`/`.tbl` asset lengths include **64/16 trailing pad
bytes** a record tiler must allow. docs/166: the §5 table-row counts vs §6.2's per-dialect arithmetic
(**OoT = 48+52+19 = 119** implemented commands, **MM = 49+61+21 = 131**; the reserved `0xC2` is a hole, not
a command); an inline bit-packed **layer index ≥ 4 folds back to layer 0**; **channel state persists across a
restart**; and the three real soundfont laws — the instrument pointer array is **inline**, a Sample
`loop == 0` is a **one-shot** (no AdpcmLoop record), and `Sample.size` is **ragged** (decode
`floor(size/9)` whole frames). Each correction is dated in place at the claim it contradicts.

**Named remainders for this family.** MM is code-complete but unmeasured (no MM cartridge in this checkout);
the 0xA1 ProgramChange bake into the tracks (N3's next step) is what will make the imported bank's programs
audible per track — today every track sounds the bank's program 0, so both SM64 playback checksums in
`n64_playback` are pinned to that state with the cause named in the source; the loop-grid rate-band refusals
above; USF sets remain a standalone-player format (the app lists them and says so); output-to-N64 is the
separate O1/O2 increment (docs/168 §168.11.4).

## N64 MML/Audioseq family researched and specified (2026-11-08, docs/165-170)

Research only — **no product code changed**. The first N64 input family is now documented and measured:
**docs/165** (SM64) and **docs/166** (OoT/MM) are byte-precise Audioseq/Music-Macro-Language references — ROM
locating, the four script contexts, every opcode with operand widths, bank/soundfont/VADPCM layouts with
synthetic decode test vectors, enumerated OoT-vs-MM-vs-SM64 deltas — and **docs/170** owns the census:
**SM64 35 sequences / 113,585 B / 37,715 distinct instructions / 0 unknown opcodes**, **OoT 109 real
sequences (110 table entries) / 325,264 B / 134,263 distinct instructions / 0 unknown opcodes**, plus bank,
sample and SFX inventories; the only anomaly is the documented seq-0 `dyntbl` `@bug`. **docs/167** is the
import design (decided: the canonical-model/NDS route, not a new SourceDriver; hub lane mapping with gaps
G1–G12; the bank transcode reusing `play::resamplePcm`/`encodeSpuAdpcm`/`planExactLoop`; SFX and N64-ROM
import designs; synthetic CI fixtures, no committed game data) and **docs/168** the phased plan (**N1 the
parser is the first increment**; whole family ≈11.5–13.5 rounds / ≈11,100–12,550 LOC; byte-exact re-encode is
not claimed, a source-bytes passthrough anchor is feasible). **docs/169** records the user-ordered USF dev
oracle: derselbst/lazyusf recompiled headless with MSVC, JSON state dumps and a 9-tool MCP stdio server
(HLE-vs-real-RSP fidelity r=0.997 SM64 / 0.99996 OoT Ganondorf); it is scratch-only, GPL, never committed or
linked into 8Cetra. The SGI `ALSeqPlayer` family and N64 Sound Tools/MusyX remain out of scope.

## Driver lists: release order, "<system> - <game>" (2026-11-08, docs/164)

The user: *"please reorder the output driver dropdown lists to match their release orders ... it would be nice
to have their system name before.. ie: SFC/SNES - Final Fantasy IV ... or PSX - Final Fantasy VII"*.
`config::kDrivers` is now grouped NES → SFC/SNES → PSX → PS2 → NDS → PC and release-ordered inside each group
(the Japanese first-release dates are comments beside the rows, never printed); every picker composes
`driverPickerLabel` ("SFC/SNES - FINAL FANTASY IV") from the new `driverSystemName` and the existing catalogue
title. One header (`ui/driver_picker.h`) supplies both the label and the writer ordering, so the New Song list,
the Song Info change modal, the Song List output-target list, the MIDI-import target list and the
instrument-destinations target list cannot drift. Preselection is by id (ff7), not row 0 — the first playable
row is now a Super Famicom game. The plugin registry's registration order is untouched, so the "lowest target"
fallback is still ff7. Two new compile-time checks make an unclassified or interleaved row a build error.
Verified: zero-warning build, ctest, `--selftest-ui` reads the four real combos in order, and the open popups
were photographed (`shots/driver-order/`, via the new inert `AKSEQ_SHOT_COMBO` capture hook). docs/164 has the
full date table and the evidence.

## The double-render regression — 2x speed and clicking (2026-11-08, docs/163)

The handover build shipped ONE extra render call per device callback: the Player advanced by 1024 frames for
every 512-frame buffer the device consumed, so the music ran at 2x and every buffer join was a 512-frame jump
(~86 clicks/s). The user heard it: *"everything is playing faster and clicking now.."* Every seam check passed
on that build — they compare the stream against itself, and a uniformly double-speed stream is self-consistent;
the tick advance was PRINTED but never asserted. FIXED (see docs/163 and git log): the duplicate render removed, and
`--selftest-edit-audio` now measures absolute playback speed (Player tick advance over 400 ms vs wall time and
the tempo in force; PASS 0.75–1.33x) and fails on anything else. FALSIFICATION: duplicated render deliberately
re-added prints `playback speed 2.03x ... FAIL` and exits 1; removed, 0.96–1.03x PASS. The FF9/FF8 crossfade
fallback's held-pad drop-out is real (0.00 on that fixture) and stays the named remainder in docs/162 §162.6 —
docs/162's earlier 0.68 row was an artefact of the 2x build and is corrected in place.

## The edit handover — an edit keeps the held notes sounding (2026-11-08, docs/162)

The user's follow-up to the click fix: *"there's no audio clicking but the entire playback stream goes silent
until the next notes play. Even when I'm changing notes... That needs to not happen it needs to stay playing."*
CAUSE: docs/161 never stopped the device, but the incoming Player's seek silences every voice — the notes are
scheduled from the edit frame, nothing is sounding — so the crossfade only removed the click, not the silence.
MEASURED on a sustained-strings fixture (Anxious Heart): worst 40 ms window after the edit = **0 of the 625**
pre-edit RMS, i.e. the pad dropped out until the next chord (a 500 ms average hid it at 1.4x, which is why the
metric is the worst short window). FIXED: `Player::handoverSoundingStateFrom(donor, frame)` primes the edited
schedule at the exact frame the outgoing Player reached and then MOVES the live state over — the chip (voices,
sample RAM, output stage, noise), the reverb/echo TAILS (keeping the incoming preset, so an edited reverb is
heard), the modulation phases, the pedal and the elapsed/loop clocks — with every large member swapped, so it is
allocation-free on the device thread. The callback renders the incoming Player from that state, so the stream
continues sample-for-sample and no crossfade window exists in the edit path; loads that are not model edits (a
driver/target change, a bank replacement, a different song) still crossfade, and dynamic-allocation (FF8/FF9) and
polyphonic (FFX) sessions fall back to it too. The same check now reads **242 of 625 (0.39)** on Anxious Heart and
1.07 / 0.66 on the other FF7 fixtures, 0.80–1.72 across the SNES/PS2/target paths, and the seam step is BELOW the
music's own steps (689 vs 3028). FALSIFICATION: with the handover forced off the check prints `worst 40 ms ...
0 (0.00 ...) FAIL` and exits 1. Files: `core/src/play/player.cpp`, `core/include/akseq/play/player.h`,
`core/include/akseq/chip/spu_reverb.h`, `core/include/akseq/chip/snes_echo.h`, `ui/playback.{h,cpp}`,
`ui/shell.cpp`, `tools/selftests_all.ps1`. Named remainder: a sustained FF9/FF8 pad at an edit still dips
(allocator state is not carried — docs/162 §162.6).

## The edit seam — a note or effect edit no longer cuts the song (2026-11-08, docs/161)

The user's report, verbatim: *"can you explain when a note or an effect is changed the entire song clicks?
can you fix that?"* CAUSE: every model edit funnels through `MainWindow::applyModelChange`, which reloaded the
Player through `Playback::load` — and that stopped the audio device and started it again. `stopAudio()` joins
the device thread mid-waveform (the click), the rebuild is a hole (19–31 ms measured), and the new Player began
with no voices and was then seeked and restarted, so the whole mix cut and came back on every edit and undo.
MEASURED on the pre-fix build with the new `--selftest-edit-audio` seam: the transport stopped the stream
**1** time during a note edit, the check's device saw a **512-frame (11.6 ms)** window with nothing to play,
the loudest sample cut was **2463/32767**, and the seam step was **1792–2344** against the music's own
**422–503** (4.2–4.7×). FIXED: `Playback::load` keeps the device running when the song is playing, builds the
incoming Player while the outgoing one still renders, and the device callback renders both, blends them across
one buffer (equal-gain crossfade) and swaps at the buffer boundary; the edit funnel reads
`Playback::lastLoadSeamless()` and skips its seek/restart, and re-pushes reverb bypass/solo (audit UI-07). The
same seam now measures the transport stopping the stream **0** times, a **0-frame** gap and a seam step of
**633 vs 422 (1.5×)**, and one edit through the machine's own WASAPI backend with 0 stops and playback still
running. Files: `ui/playback.{h,cpp}`, `ui/shell.{h,cpp}`, `ui/command_line.{h,cpp}`, `ui/main.cpp`,
`tools/selftests_all.ps1`. Named remainder: an edit while PAUSED still stops the device (the ring-out tail's
window) — docs/161 §161.6.

## MIDI patch catalogue — the output driver's GM numbers (2026-11-07, docs/160)

The user's report: *"the midi patches don't seem to match the instrument GM patch numbers used in the output
drivers"* — then, asked to pin it: *"FF7's driver has hard coded General MIDI instrument patch numbers in its
instruments json ... The imported MIDI should be trying to use those if they exist"*, plus *"the import
soundfont library option should be in the MIDI open modal shouldn't it?"*.

MEASURED: on a bare launch no song has ever loaded, so the shell's `instrumentModel_` was EMPTY when the
import ran; the modal showed `channel 1: program 57` and the converter wrote the file's raw GM numbers as
programs. The FF7 catalogue's GM numbers (`instruments/ff7.instruments.json`: 128 programs, **99 declare a GM
patch**, 55 distinct) were on disk and unused. **Fixed:** `MainWindow::midiPatchCatalogueModel()` resolves the
patch catalogue for the OUTPUT DRIVER and the import (loaded SoundFont → the target's program-indexed
catalogue → the session list → the standard GM numbering), both import routes report `state:
patch_catalogue=`, and the converter's patch report names the catalogue and counts the changes that found no
instrument. **The modal gained a Sound library row** (current instrument list / Import a SoundFont library… /
General MIDI numbers), which re-analyses the file when changed and hands the conversion the catalogue it
shows. Verified on `build-ui\ui\akseq-qt.exe` and the packaged `dist\8Cetra\8Cetra.exe`: bare-launch
`--import-midi scratch\cloudsmiles.mid` resolves **22/22 through the FF7 instrument catalogue** (GM 73 →
program 46 "flute"), the modal photograph reads `program 52 (piano)` / `33 (trombone)` / `35 (tuba)` /
`48 (clarinet)` where it read raw GM numbers, full ctest **222/222**, `--ui-strings` **343/343** in both
locales, selftests **17/17**, and `gate_midi_import` **PASS 94 checks** with its bare-launch scenario watched
FAILING (3 failures) under a reverted pre-fix catalogue. Record: **docs/160**.

## 0.8.1 — N-SPC audit round (2026-10-25; released 2026-10-28)

The user's N-SPC audit list (ActRaiser 1/2, Super Mario World, Super Mario All-Stars) is measured and fixed;
the full account is `docs/132-nsnes-input-output.md` **§9.8**, with every fix pinned by one of the six N-SPC
gates (`ninspc_decode_audit`, `ninspc_convert_audit`, `ninspc_lanes_audit`, `ninspc_smw_rom_audit`,
`ninspc_vibrato_audit` and the original five). Headlines, each hardware-measured with Mesen 2 as the oracle:
the **section-length law** was max-over-tracks instead of first-track-END, so songs ran 2–4x long and
repeated material ("sequences repeating themselves") — SMW Title 20304/1415 → **4968/662** (VGMTrans
per-track identical), ActRaiser Opening 7776/1224 → **6240/1208**; the **S-DSP echo register map** in the
decoder was wrong (EDL/EFB/EVOL read from the wrong registers) and the bridge sent echo per-track instead
of per-voice EON, masked EFB's sign and force-enabled on `$F8` — Opening now matches the captured registers
(EON `$7F`, EDL 2, EFB **-90**, EVOL 48); **pitch slides** `$F9/$F1/$F2` lost their delay and target law
(Opening had zero audible bend); **`$F4` tuning** was 24x too deep (Sky Palast's +3.9 cents played +93.75;
the user's "detune far too deep"); the **vibrato/tremolo LFO** was FF7's shape at the wrong delay/rate —
the measured S-DSP law now renders Fillmoa at 5.47 Hz / 77 cents vs hardware 5.46 Hz / 75.6 cents;
**SMW's samples** were a 768-byte truncated bank from a mis-offset copy and the wrong instrument-table
block — now 20 DIR / 28 440 BRR bytes byte-identical to the fixtures, bank 134 articulations / 252 240 bytes;
**SMW's song batches** were guessed by decode-acceptance, so 14/36 songs used the wrong upload batch;
**Super Mario All-Stars** now loads and plays through a new content-anchored reader + `NinSpcProfile::Smas`
(**95 songs listed, 92 decode with 92/92 cartridge-vs-rip parity**, 3 named `$FF` captures + 4 no-song
captures excluded by name); **SFX tempo** was the composer default the hardware SFX-gates — ActRaiser effects
now play at the driver's own MEASURED tick (**7.96 ms/unit = 157.04 BPM**, the live-gameplay median; a music-only scene reads 8.60 ms and the old 147.06 is superseded) and SMW effects state their engine tempo `$38`
(**136.72 BPM**), with the Song Info card showing the played rate ("why don't SFX show tempos?");
and the **driver-aware effect rack/Song Info** drop FF7's Crossfade and show the N-SPC echo card, Volume tab
and real loop markers. Music fidelity remains the user's own later audit by their instruction; named limits
(SMW loop-length hardware capture, FIR-index substitution, three All-Stars `$FF` captures, All-Stars SFX,
Suzuki's unmeasured pitch/echo policy) are
listed in §9.8.8.

## Unreleased — 0.8.1 (N-SPC follow-up: drums, fade direction, crash pitch, echo on ROM, 2026-10-25/26)

The user's post-package reports are fixed and pinned by `ninspc_convert_audit` [8]–[11] plus the decode
audit's percussion pins (`docs/132` **§9.8.9**, maintained since the audit round):
**ActRaiser 1 ROM channel-7 drums** played the trumpet because the percussion base is the song's own `$FA`
(the snapshot ARAM read was 0 in the cartridge route; now taken from the first `$FA`, `$CA`→row 17 /
`$CB`→row 18 on both routes); the **`$spc` crash octave** was the driver's 0x24 pitch class (48+slot
Standard / 36+slot Earlier, was 60+slot); the **ActRaiser 2 fade-in** was an expression fade from 127
(loud→quiet) where the hardware ramps the volume cell 22→60 (quiet→loud); the **crash cymbal's tuning** now
uses the driver's own pitch register `P=((pitchWord*$0217)>>8)` — Opening's crash row measures −15.16
semitones against the hardware `$06A9` relation (−15.17), previously natural rate (15 semitones sharp);
**SMW Star Road's hi-hat** plays its own 6-byte drum records (SRCN 6 / ADSR `$0E,$6A` / `$8C,$E0` — the
Mesen capture's exact drum-voice registers) instead of melodic row 1's glockenspiel, with the melodic table
bounded to its real 19 rows and the hi-hat pair 3.00 semitones apart matching hardware `$0EA1`/`$0C4E`; a
GAIN-mode rate-0 slot is a full-level hold with an instant attack (the SMW drum render peak 4 → 1161).
**Echo on the ROM route** is verified equal to the `.spc` route at the Player's echo unit
(`snesEcho[present,enabled,steps=74280,audible=65113,volume=48]` on both); the ROM report's "reverb cues:
none" line counts source `$C2` events and is not the Player's echo. Verified: zero-warning Release build,
**ctest 184/184**, `tools/selftests_all.ps1` **16/16**, all eleven N-SPC/effect gates green. **Still open:**
the ActRaiser SFX fixed tempo (measured ≈2.2× faster than the music tick — ≈4.8 ms/unit — but the absolute
timer-period read is not yet trustworthy, so the constant is unchanged and §9.8.9 says so).

**Song List preview (same follow-up, §9.8.9 items 7-9).** Two user reports were one path: the preview's
sandbox Player never applied the source's S-DSP law, so N-SPC rows auditioned with the PlayStation
defaults — **no echo** (the preview target predicate answered `None` for the `NinSpcSpc700` family) and
**standalone SFX at 126.95 BPM** (the preview did not set the bridge's `fixedTempoPeriod`, unlike the
open path's 157.04). Both are fixed in `previewSpcBytesCore`, which now calls the same
`applySourcePitchPolicy` the open path uses and takes a `standaloneSfx` flag from both cartridge call
sites; `--selftest-songlist-preview` pins them (ActRaiser rows report
`snesEcho[present,enabled,...,audible=54810,volume=48]`; an ActRaiser effect row reports
**bpm 157.04 = expected**; the constant moved to the live-gameplay measured tick). The emitted oracle `.spc` images are now BOOTABLE too — the container
header had PC=0 (silent in Mesen); the builder writes the fixture-measured execution state (PC `$0400`,
SP `$CF`) and `ninspc_actr_sfx` pins it.

## Unreleased — 0.8.1 (bilingual audit round, 2026-10-25)

`core/include/akseq/version.h` is bumped to **0.8.1**; the changelog entry is `docs/releases/0.8.1.md`
(publish with `tools/publish_release.ps1 -NotesFile docs/releases/0.8.1.md` once committed). A full EN/JA
localization audit fixed the **Song Info pane**, the **Driver Status / driver-change modals**, the **automation
lane labels / rack tabs / Add Effect names** and the rest of the UI text that bypassed the catalog (details:
`docs/98-locale-audit.md` Part III, including §20's effect-name follow-up). Catalogue: **1,713 → 1,853 keys**,
en/ja identical. New: the driver-status list is an **editable document** (`docs/driver-status.md`, shipped
beside `8Cetra.exe`; `package_dist.ps1` fails if it is missing). Verified: full Release build zero warnings,
**ctest 175/175**, `--ui-strings` **261/261** in `en` and `ja`, Japanese screenshots looked at (Song Info pane,
Driver Status, Open modal, Add Effect, automation lanes, rack). Still English by decision: preset names,
opcode/hex/notation tokens, the `ADSR` acronym, and diagnostic output.

## Released — 0.8.0 (2026-10-25)

Tag `v0.8.0` = commit `bd9cc1b`; release notes `docs/releases/0.8.0.md`. Artifacts: the portable folder
`dist/8Cetra/` (the app is `8Cetra.exe`, renamed from `akseq-qt.exe`) and `dist/8Cetra-0.8.0-win64.zip` +
`.sha256`; the dev package is `dist/8Cetra-bd9cc1b-win64.zip`. The binary is **unsigned** (one SmartScreen
warning) and there is **no installer** (portable folder). **Caveat:** `tools/package_dist.ps1` prunes every
older `8Cetra-*.zip`, including the release asset — copy it out before the next packaging run (audit 09
§3.1). Self-update: docs/146. Test registration at this snapshot: **173** in `build-ui` (`ctest -N`; a static
registration count, not a ctest run — `nes_volume`/`nes_notes` SKIP while `FF123NES/` is absent, and a skip is
not a pass).

Build-tree names other than `build-ui` in the log below (`build-lead`, `build-ctdrv`, `build-crash`,
`build-verify`, `build-mcp`, `build-check`) were session trees deleted on 2026-10-25 (audit 09 §12) — history,
not paths to use.

## What the product is

8Cetra is a sequencer and sound-driver tool for console and handheld game music: PlayStation AKAO/PSF
(FF7–FF9, FF5 PSX, FF Origins, FF6/Chrono Trigger PSX), Super Famicom AKAO and N-SPC (FF4–FF6, SMW,
ActRaiser, Lufia, SD2/Suzuki), NES 2A03 (FF1–FF3), Nintendo 64 Audioseq (SM64, OoT, MM), NDS/Nitro
2SF, PS2/SPU2 (FFX), GameCube/Wii JAudio input, and Impulse Tracker modules. The **8 is an octave
mark**, not a version. AKAO is one of the format families it reads, not the product's identity; the
PlayStation SPU is one output engine among several, and playback follows the selected driver.

## Where the code lives

| Path | What it is |
|---|---|
| `core/` | Portable engine: the codec families (PSF/AKAO, SNES, NES, N64, NDS, PS2, IT), the neutral hub, one playback engine per output driver, editing model, chip layer |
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

`git log` is authoritative for commits; `docs/audits/09-workspace-cleanup-audit-2026-10-25.md` §12 for the
workspace record. `07-fix-status.md` is the closed-out tracker for the 2026-10-17 audit round — every count in
it is that round's. As of this snapshot:

- Core findings: **all closed** (CORE-01…20; CORE-11's generated table now lives behind one data `.cpp`).
- UI: every finding closed, **UI-04's off-thread half included** (`f48db1c`) — the key-off render no longer
  holds the audio mutex.
- Tests/tools/build: the verification-honesty findings, packaging order, Qt-kit guard and repo hazards are
  closed; the remaining items are LOW/hygiene or deletion-only.
- Cleanup executed twice — 2026-10-17 (~5.6 GB) and **2026-10-25 (audit 09: +11.41 GiB free; repo 14,928.8 MiB
  / 41,237 files; one build tree; zero linked worktrees; zero junctions under `scratch/`)**. `scratch/` is
  retained as evidence (~13.1 GiB) but is pruned by class — do not cite a scratch path as durable; audit 09
  §12 records exactly what was removed.


## Round log: moved to the archive

Everything from "Where the output-driver round stands (started 2026-10-18)" down was a dated round log kept
as evidence, not current state. It now lives verbatim in `docs/archive/STATE-round-log-through-2026-11-07.md`;
its most recent entries:

- Round 2026-10-25 (later) — the N-SPC CARTRIDGE round: music AND sound effects from the ROMs
- Round 2026-10-25 (later) — Impulse Tracker folders: song-list rows and preview (docs/148)
- Instruments and drum kits from every input driver (2026-10-26, docs/150)
- Chrono Trigger PSX disc: the SNES rows play the right samples (2026-10-27, docs/124 section 124.6)
- Chrono Trigger SNES follow-up round: echo delay, Frog's Theme bends, Undersea PWM pitch (2026-10-27)

**N64 output-driver + OoT pitch + SFX round (2026-11-10, docs/171 §171.6):** the N64 config row is now `DriverStatus::Current`, so N64 sources target **N64 - NINTENDO 64 (AUDIOSEQ)** (16 channels, N64 MML) instead of falling back to PSX-FF7; the Song Info DSP REVERB card names the N64 AL aux-bus simulation and its song-derived preset (commit 1a881eb8, photographed). The OoT/Zelda64 music pitch anchor is unit 39 (oracle ABI2 extension: coded-ADPCM block capture; A = 39.00 median over 63 notes): the Zelda64 builder's hardcoded 60 made every OoT music note 2100 cents flat; anchor-39 measures 0.04 c median (commit ac862395, OoT render re-pinned). SM64 Sound Effects now decode each soundref row in its channel prologue (large-note context; notes 7,543 -> 3,356) and bake 0xA1 programs (0 -> 1,026 on 623 rows) (commit 5aaab843); font-SFX one-shots now use the source natural-pitch key 39 instead of the old 60 (Zelda voice effects were 21 semitones high; commit 1930fedc, pinned). Package rebuilt from `1930fedc`: `8Cetra-1930fedc-win64.zip`, sha256 `808cf3c677c3754895e1c789971740bc7de3aec5aabf5e953aa6309f1e58248b`; the packaged exe passes `--selftest-n64`. Still open: the high-note pitch-range extension (octave copies + ExtendSamples) and the reported sample-loop oddities - the measurement/patch agent was stopped for budget, so those are the next round's first items; OoT Title Theme (handwritten seq 1) still imports 0 tracks; OoT engine-script SFX context decode unmeasured.
