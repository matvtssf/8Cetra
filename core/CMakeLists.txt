# The chip layer (SPU voices, ADPCM, envelope, mixing, pitch) is a real dependency of the core now:
# `src/play/player.cpp` drives it. The option therefore has to be declared before the source list,
# because without the chip layer the player cannot be built at all.
#
# It exists so a concurrently-edited chip layer can be excluded while someone works on the rest of
# the tree, or so a headless build can skip it. Excluding it drops the player too, and the chip
# tests with it.
option(AKSEQ_NO_CHIP "Build without the chip layer and the player that drives it" OFF)

set(AKSEQ_CORE_SOURCES
  src/base/sha256.cpp
  src/psf/psf_file.cpp
  # THE DRIVER PLUGIN CONTRACT (docs/83): the registry plus the built-in input/output drivers. The
  # built-ins register through the same API a third-party plugin uses, so the contract is exercised by
  # the project's own tests (docs/84).
  src/driver/registry.cpp
  src/driver/driver_repository.cpp
  # THE HUB CARRIER'S FILLER (docs/189 item A): projects an ImportedSong into hub::HubScore so every adoption funnel
  # can carry the one central format without re-implementing the projection.
  src/driver/import_hub.cpp
  src/driver/builtin_inputs.cpp
  src/driver/builtin_outputs.cpp
  src/driver/genesis_drivers.cpp
  # THE PSF CONTAINER WRITER for driver output (docs/83 Section 6): a driver returns bytes plus a
  # declared form; this turns that into a MiniPSF (Overlay) or a self-contained PSF (TextImage,
  # around the user's own driver base). Separate from the drivers, which never do file I/O.
  src/driver/psf_writer.cpp
  # GENESIS / MEGA DRIVE: VGM/VGZ flattening, TFI instrument exchange, the
  # Genesis-family hub import and the high-quality YM2612/PSG/RF5C164/PWM
  # output renderer (docs/250, docs/251).
  src/codec/genesis/vgm.cpp
  src/codec/genesis/tfi.cpp
  src/codec/genesis/genesis_import.cpp
  src/codec/genesis/genesis_export.cpp
  src/codec/genesis/fm_cycle_fit.cpp
  src/codec/genesis/sample_to_fm.cpp
  src/codec/genesis/cda_import.cpp
  src/codec/genesis/fm_bake.cpp
  src/codec/genesis/smps68k.cpp
  src/codec/genesis/stream_import.cpp
  src/codec/genesis/sonic1_driver.cpp
  src/codec/genesis/sonic2_driver.cpp
  src/codec/genesis/sonic3_driver.cpp
  src/codec/genesis/sonic_chaotix_driver.cpp
  src/codec/genesis/sonic_cd_pcm_driver.cpp
  src/codec/genesis/sonic_cd_fm_driver.cpp
  src/codec/genesis/sor1_driver.cpp
  src/codec/genesis/sor2_driver.cpp
  src/codec/genesis/sor3_driver.cpp
  src/codec/genesis/m68k/m68k_decode.cpp
  src/codec/genesis/m68k/m68k_interp.cpp
  src/codec/genesis/z80/z80.cpp
  src/play/genesis_renderer.cpp
  src/codec/akao/akao_seq.cpp
  src/codec/akao/akao_ff8_import.cpp
  src/codec/akao/akao_ff9_import.cpp
  # PARASITE EVE (AKAO PS1 VERSION_2): the 0x20-byte sequence header, the 0xFC sub-opcode map, the
  # six-byte drum-kit records and the key-split instruments (docs/235).
  src/codec/akao/akao_pe_import.cpp
  src/codec/akao/akao_encode.cpp
  # THE FF7-MODEL -> V3.x EFFECT MAP and the shared FF8/FF9 sequence + collection writer (docs/83
  # Sections 5-6). The map lives in its own module so it can be tested event-by-event and reused by any
  # output driver; the writer is shared because V3_1 and V3_2 differ only in the container form.
  src/codec/akao/akao_effect_map.cpp
  src/codec/akao/akao_v3_encode.cpp
  # THE MEASURED V3_2 BASE CAPABILITY RULE (docs/109 Section 7): which command families and LFO forms a
  # given FF9 driver base actually executes/renders, so a converted song's modulation is either translated
  # to an audible form, dropped with a named diagnostic, or the export is refused for a dead command.
  # The per-document data is a generated table (akao_v3_capability_table.inc).
  src/codec/akao/akao_v3_capabilities.cpp
  # THE INSTRUMENT-DEFAULT BAKE: writes FF8/FF9 per-record/per-region effects into the AKAO stream as the
  # target driver's own commands. The FF8/FF9 importers call it per note; the decoded-sequence path is
  # `bakeInstrumentModel`. See config/instrument_standard.h for the driver table it obeys.
  src/codec/akao/akao_instrument_bake.cpp
  # BRINGING A MANY-TRACK SONG DOWN TO A TARGET'S CHANNEL COUNT (docs/87 Section 3): the export modal's
  # "consolidate the tracks as best it can" option. A pure model transform with a per-source-track report,
  # so what an 8-voice target cannot hold is counted and named rather than silently truncated.
  src/codec/akao/akao_track_consolidate.cpp
  src/emu/mips.cpp
  src/emu/machine.cpp
  src/view/piano_roll.cpp
  src/view/song_layout.cpp
  # THE SCORE (sheet music) LAYOUT AND THE CANONICAL EFFECT -> PAGE PROJECTION (docs/149). Qt-free, so the
  # engraver's musical facts can be asserted headlessly: measures, ties, beams, rests, clefs, systems, and
  # the three-register effect annotations the page draws. The Qt view only paints them.
  src/view/score.cpp
  src/view/score_effects.cpp
  src/edit/song_edit.cpp
  # EFFECT-TAB EDITING FOR SOURCE-BYTE DOCUMENTS (docs/158 §158.8): delete/add a tab in the dialect's own command
  # vocabulary (the EON route for reverb; cloned measured commands for vibrato/tremolo/pitch).
  src/edit/source_effects.cpp
  # NOTE EDITING FOR SOURCE-BYTE DOCUMENTS (docs/158; the owner's 2026-11-07 ruling that imported music is always
  # editable as the output music): model-field note operations for N-SPC/Suzuki/NES documents, whose events are not
  # AKAO bytes. The source image stays the native anchor; the same-driver writer re-encodes from these fields.
  src/edit/source_notes.cpp
  # CONTROL-EVENT EDITING FOR SOURCE-BYTE DOCUMENTS (2026-11-20 input-driver audit): the effect rack's node
  # drags/values/deletes and the mixer's inserts edit the dialect's own model events instead of being refused by
  # the AKAO byte editor. Every non-AKAO driver routes here (the old refusal is retired).
  src/edit/source_control.cpp
  src/edit/undo.cpp
  src/edit/loop_regions.cpp
  src/edit/slur_spans.cpp
  src/edit/volume_lane.cpp
  # THE TYPED BREAKDOWN OF THE VOLUME LANE (docs/91): channel-volume sets, expression sets, expression
  # ramps, and the derived default/cut knots, plus the registry of what each kind is. Pure model, so the Qt
  # Volume page and the tests classify a node the same way.
  src/edit/level_nodes.cpp
  # THE DRIVER'S TEMPO CAPABILITY (docs/92): the BPM range each output family's tempo field can
  # encode, for the Tempo tab's range line. Small and pure, so a test can pin every row against the
  # codec law it summarizes.
  src/edit/tempo_range.cpp
  # THE MODULATION TABS' TYPED NODES (docs/93): the canonical node model for Pan/Panbrello,
  # Tremolo, Vibrato and Pitch, shared by the Qt view and the tests.
  src/edit/effect_nodes.cpp
  src/edit/effect_lanes.cpp
  src/mml/mml.cpp
  # THE HEX VIEWER'S DATA MODEL (akseq/hexdoc/hex_document.h): bytes plus the meaning of every byte
  # for the MML tab's hex pane. Format knowledge lives here rather than in the widget, so a test
  # can assert what a click says without a QApplication; the widget only paints `regions`/`notes`.
  src/hexdoc/hex_document.cpp
  src/loc/loc.cpp
  src/text/encoding.cpp
  src/config/settings.cpp
  src/config/instrument_names.cpp
  # WHERE THE PER-GAME INSTRUMENT DEFINITIONS LIVE (config/instrument_catalog.h): one `instruments/`
  # folder keyed by the game id the content detectors emit, searched beside the executable and up the
  # working directory. It is what lets a published build carry names and GM numbers instead of requiring
  # the repository's game folders, and it keeps the pre-migration paths as a fallback.
  src/config/instrument_catalog.cpp
  src/config/instrument_model.cpp
  # THE INSTRUMENT STANDARD'S DRIVER TABLE (config/instrument_standard.h): the "selection tool" that says
  # where each per-instrument effect lives for each output driver. Always compiled; it depends on nothing
  # but the driver registry.
  src/config/instrument_standard.cpp
  # THE MIDI-IMPORT TARGET CAPABILITY TABLE (config/target_effects.h, docs/151 §151.2 / docs/120 H0): what
  # each output target can carry per effect family, plus the operand laws the import needs to derive a value.
  # Data only; the importer gates its native-effect choices on it.
  src/config/target_effects.cpp
  src/midi/midi_io.cpp
  src/midi/midi_import.cpp
  # THE MIDI IMPORT ANALYSIS PASS (docs/151 §151.2): parses the file (midi_smf.h) and reports channels,
  # calibration, tempo/meter/markers, loop points and the dropped-feature ledger for the import modal.
  # Conversion reads the same parse, so the report the user approves and the bytes written agree.
  src/midi/midi_analysis.cpp
  # THE SOURCE -> PHYSICAL -> TARGET CALIBRATION LAWS (midi_calibration.h, docs/151 §151.4): pitch-bend
  # cents from the file's RPN 0, CC1 cents from RPN 5, and the target's LFO depth/rate/delay, pitch-slide
  # and tuning operands from the capability table's measured laws. Pure arithmetic, testable headless.
  src/midi/midi_calibration.cpp
  # THE MIDI IMPORT TRACK LAYOUT (midi_track_layout.h, docs/151 §151.5): voice-leading polyphony
  # splitting, the target's track/voice budget, temporal consolidation ("merge into tracks free at the
  # time") and the explicit steal/keep policies. Pure and deterministic; the converter builds from it.
  src/midi/midi_track_layout.cpp
  # THE MIDI AUTO-SLUR PLANNER (midi_slur.h): the conservative per-source-track law that decides which
  # imported MIDI parts become 0xCC SlurOn / 0xCD SlurOff spans (one sounding voice, legato overlaps
  # allowed, chords and held voices refused whole-track). Pure and deterministic; the converter emits the
  # two commands per run from it. The law's evidence lives in the header.
  src/midi/midi_slur.cpp
  # THE MIDI MODULATION DETECTOR (midi_modulation.h, docs/153 §153.3/§153.4): turns a CC 1 stream and
  # the channel's note spans into delay/constant/ramp/rate/depth facts. Shared by the analysis report and
  # the converter so what the modal shows and what is emitted cannot diverge.
  src/midi/midi_modulation.cpp
  # MIDI STRUCTURE HELPERS (midi_structure.h) and REPEATED-BAR FOLDING (midi_repeats.h, docs/153 §153.6):
  # loop-point conventions shared by analysis and conversion, and the bar-block folder that writes 0xC8/0xC9.
  src/midi/midi_structure.cpp
  src/midi/midi_repeats.cpp
  # THE MIDI PITCH GESTURE DETECTOR (midi_pitch.h, docs/153 §153.3): pitch-bend runs -> slides, so the
  # importer can write one length-carrying 0xA4 instead of a chain of instant steps. Shared by analysis and
  # conversion, like the modulation detector.
  src/midi/midi_pitch.cpp
  # THE HUB-NATIVE MIDI/SF2 EXPORT (export/hub_export.h, docs/205): the one plan both writers read, built from
  # the central hub document rather than from a per-driver bake, and the MIDI writer itself.
  src/export/hub_export.cpp
  # INSTRUMENT-BANK EXPORT (whole bank or one instrument): SoundFont 2, split SFZ + WAV, chipsynth SFC.
  src/export/instrument_export.cpp
  src/sf2/sf2_export.cpp
  # SOUNDFONT IMPORT AS A SOUND LIBRARY (docs/153 §153.7): the RIFF/sfbk reader and the editable
  # InstrumentModel build. PCM is kept as 16-bit mono; the report names every approximation.
  src/sf2/sf2_import.cpp
  # .8CT PROJECT FILE (docs/155): the self-contained editable save.
  src/project/project_file.cpp
  src/project/recovery.cpp
  # THE PSX ENVELOPE IN PHYSICAL UNITS (docs/156 increment 2): ADSR operand -> seconds through the
  # shipping SPU model, for the neutral hub's envelope projection.
  src/play/psx_envelope_law.cpp
  # THE NEUTRAL HUB SCHEMA v0 (docs/154, docs/156 increment 3): the physical-unit score plus its
  # deterministic JSON writer and strict reader, with a minimal JSON subset kept internal to the module.
  src/hub/hub_score.cpp
  src/hub/document.cpp
  src/hub/psx_realize.cpp
  src/hub/adsr_time_law.cpp
  src/hub/akao_effect_bake.cpp
  src/hub/lufia_projection.cpp
  src/hub/json_lite.cpp
  # THE AKAO-MODEL -> HUB ADAPTERS (docs/156 increments 4-5): one shared projection walk behind the PSX and
  # SNES entry points, so the two families cannot drift on what a note/timing point is.
  src/hub/akao_projection.cpp
  # THE HUB PLANNER (docs/156 increment 6): capability-driven family decisions, the named fidelity ledger,
  # and the checker that proves the ledger accounts for every lane difference.
  src/hub/planner.cpp
  # THE MIDI-IMPORT -> HUB ADAPTER (docs/156 increment 7): analysis facts + converted model + SF2 identity.
  src/hub/midi_projection.cpp
  # HUB ADSR SECONDS -> PSX ADSR FIELDS (docs/156 increment 8): the H3c inverse through the measured law.
  src/hub/envelope_projection.cpp
  # CROSS-SYSTEM UNIFIED ADSR MATRIX (FF4 GAIN / SNES S-DSP / PSX SPU / NDS Nitro / GC-Wii JAudio / N64).
  src/hub/envelope_matrix.cpp
  # MULTI-SAMPLE SEQUENCE BAKING: splits multi-region/drum instruments for single-sample targets.
  src/hub/multisample_bake.cpp
  # TARGET ADAPTATION / DOWNGRADE ENGINE: polyphonic chord handling, track downmix, sample/RAM fit.
  src/hub/adaptation.cpp
  # HUB SAMPLE-LIBRARY BUDGETS (docs/156 increment 9): target memory rows + transcode footprint estimate.
  src/hub/bank_budget.cpp
  # THE IMPULSE TRACKER IMPORT -> HUB ADAPTER (docs/156 increment 10): converted model, REAL velocity side
  # table, IT bank identities, and the importer's stats/diagnostics kept named.
  src/hub/it_projection.cpp
  # HUB STRUCTURE PROJECTION (docs/156 increment 11): peak polyphony, track/voice budgets, loop demand.
  src/hub/structure.cpp
  # HUB0 PROJECT PAYLOAD (docs/156 increment 12): deterministic hub JSON regeneration from a project's model.
  src/hub/project_hub.cpp
  # THE SOURCE-BYTE FAMILIES -> HUB ADAPTER (docs/158 Phase 1): N-SPC (SMW/ActRaiser) and Suzuki (SD3/SMRPG)
  # documents carry their own driver's opcodes; this projects them into the neutral hub with their family
  # tempo law, driver-aware effect lanes, captured S-DSP echo, transcoded bank and the named not-projected lanes.
  src/hub/source_byte_projection.cpp
  # THE HUB EDIT PRIMITIVES (docs/158 Phase 2, docs/159 §159.3.1): bounds-checked, target-independent edits on a
  # HubScore (notes, level lanes, typed lanes, echo) plus the native-anchor staleness rule; the editor migration
  # calls these instead of each shell handler growing its own bounds logic.
  src/hub/editor.cpp
  # THE SAME-DRIVER EFFECT BAKE (docs/158 Phase 2, docs/159 §159.3.2): reconciles the hub's volume/pan/reverb-send
  # and echo state back into an N-SPC/Suzuki document's own effect commands. Deletion-only for now; an unedited
  # projection must bake to no change (insertion/value sync are the next increments).
  src/hub/source_byte_effect_bake.cpp
  src/codec/snes/akao_snes_v1.cpp
  # THE IMPORT-DRIVER SCHEMA: one registry, so a new SNES input driver is added by implementing the
  # interface and adding an entry, rather than by editing a chain of `if`s across the shell.
  src/codec/snes/akao_snes_import_driver.cpp
  src/codec/snes/akao_snes_v3.cpp
  src/codec/snes/akao_snes_v3_convert.cpp
    src/codec/snes/akao_snes_v3_rom.cpp
    src/codec/snes/snescart_rom.cpp
src/codec/snes/ff5_rom_songs_data.cpp
  # THE FF6 (AKAO SNES V4) PATH. Three sources where FF5 has four, and the difference is the point: FF6's
  # songs are IN the ROM with their own V4 headers, so there is no `.spc` to synthesise and no snapshot
  # loader or snapshot converter to keep in step with the ROM one.
  src/codec/snes/akao_snes_v4.cpp
  src/codec/snes/akao_snes_v4_rom.cpp
  src/codec/snes/akao_snes_v4_convert.cpp
  # RADICAL DREAMERS' HEADERLESS CARTRIDGE (2026-10-24, docs/137). AKAO SNES V4 with the `BSGAME`
  # minor version: its own driver fingerprint, its own song table and its SFX table, found structurally
  # because the image has no SNES header. Read-only with respect to the FF6/CT paths above.
  src/codec/snes/akao_snes_rd_rom.cpp
  # THE SNAPSHOT'S OWN GAME STATE (docs/175 WP-J). A `.spc` is a live APU, not only a song: this module
  # reads the captured per-track cursors and S-DSP voice state, detects a CT EFFECT capture from the
  # resident effect bank + the driver's effect id/cursors + the silenced music voices, and decodes that
  # effect from the snapshot's own bank (the same synthetic machine state docs/130 section 5 built from
  # the ROM). Read-only with respect to every other SNES path.
  src/codec/snes/ct_snapshot_capture.cpp
  # The FF6 library's NAMES, read at run time from the manifest the user's namer writes. Kept out of the
  # generated table on purpose -- see the header: the table is facts, the names are the user's.
  src/codec/snes/ff6_sample_names.cpp
  # THE USER'S CHRONO TRIGGER SAMPLE NAMES (CTSNES/sample_library.json), joined to a loaded
  # sample by the sha256 of its BRR stream. Written by tools/name_ct_samples.py, read at
  # run time so a name typed while the app runs shows up on the next import.
  src/codec/snes/ct_sample_names.cpp
  src/codec/snes/akao_snes_v5_bank.cpp
  # THE SAMPLE BANK OF A GAME THIS BUILD HAS NO LIBRARY FOR. Found by the packed-record structure every
  # AKAO-era cartridge shares, so a V4 image that is not FF6 (Chrono Trigger here) can still import its
  # own samples instead of playing the FF7 bank. See `snes_brr_bank.h`.
  src/codec/snes/snes_brr_bank.cpp
  # THE CARTRIDGE'S OWN NAME (2026-11-16): the internal header's 21-byte title, read from whichever of the
  # LoROM/HiROM header windows actually validates on the image. The Song List's GAME row is the source's own
  # name, and this is the SNES source's. See `snes_cart_header.h`.
  src/codec/snes/snes_cart_header.cpp
  # THE SNES OUTPUT WRITERS (the FF4/FF5/FF6 output drivers, 2026-10-18). `snes_spc.cpp` is the .spc
  # container and the dispatch; the three `*_spc_encode.cpp` files are each driver's encoder, kept apart so
  # each can be reviewed against its own reference document (docs/24, docs/44, docs/49) and so one
  # driver's defects cannot hide inside another's file.
  src/codec/snes/snes_spc.cpp
  src/codec/snes/ff4_spc_encode.cpp
  src/codec/snes/ff4_sfx_raw_spc.cpp
  src/codec/snes/ff5_spc_encode.cpp
  src/codec/snes/ff6_spc_encode.cpp
  # RADICAL DREAMERS' NATIVE `.spc` WRITER (the `rd` output driver, docs/137). AKAO SNES V4-BSGAME: it
  # writes the DT/BSGAME command table and event map into a base RD snapshot's own song region and keeps
  # the driver, tables and sample bank byte-identical -- FF6's writer cannot express this profile.
  src/codec/snes/rd_spc_encode.cpp
  src/codec/snes/ninspc_rom.cpp
  # THE N-SPC CARTRIDGE READERS (2026-10-25, docs/132 §9): Super Mario World's music already reads
  # from its cartridge here; these four files add the rest of the family's ROM routes — ActRaiser /
  # ActRaiser 2 music (`ninspc_actr_rom`), the sound-effect readers for both Quintet games and
  # for SMW (`ninspc_actr_sfx`, `ninspc_smw_sfx`), and the ONE façade (`ninspc_cart`) the shell
  # asks. Each assembles the ARAM image the driver would run and hands it to the ONE `.spc` reader,
  # so bank/bridge/playback stay single-sourced.
  src/codec/snes/ninspc_actr_rom.cpp
  src/codec/snes/ninspc_actr_sfx.cpp
  src/codec/snes/ninspc_alttp_rom.cpp
  src/codec/snes/ninspc_cart.cpp
  src/codec/snes/ninspc_konami_rom.cpp
  # SUPER MARIO ALL-STARS (2026-10-25 audit round): the other Nintendo N-SPC build of the same
  # family — the user's "Super Mario All-Stars: not even loading or working". Its own probe, music
  # table and per-song assembly; the decode is the shared Earlier path.
  src/codec/snes/ninspc_smas_rom.cpp
  src/codec/snes/ninspc_smw_sfx.cpp
  src/codec/snes/ninspc_spc.cpp
  src/codec/snes/ninspc_spc_encode.cpp
  src/codec/snes/ninspc_to_akao.cpp
  src/codec/snes/sd2_suzuki_spc_encode.cpp
  src/codec/snes/suzuki_spc.cpp
  src/codec/snes/suzuki_spc_encode.cpp
  src/codec/snes/suzuki_to_akao.cpp
  src/codec/snes/lufia_spc.cpp
  src/codec/snes/lufia_spc_encode.cpp
  src/codec/snes/mmx2_spc.cpp
  src/codec/snes/mmx1_spc.cpp
  src/codec/snes/mmx2_to_akao.cpp
  src/codec/snes/konami_lzss.cpp
  src/codec/snes/konami_spc.cpp
  src/codec/snes/konami_to_akao.cpp
  src/codec/snes/snesmod_spc.cpp
  src/codec/snes/snesmod_to_akao.cpp
  src/codec/snes/lufia_rom.cpp
  src/codec/snes/lufia_to_akao.cpp
  # THE DRIVER BASE THE APPLICATION SUPPLIES ITSELF (2026-10-18, the user's "why aren't we supplying it for
  # them?"). The embedded full snapshots are generated headers; this source is the one translation unit that
  # pays their ~1.2 MB of byte initialisers, and `suppliedSnesExportBase` is the whole public surface.
  src/codec/snes/snes_export_base.cpp
  # THE PS1 REVERB -> THE TARGET'S HARDCODED S-DSP ECHO CONVERSION (2026-10-18, the user's "just like
  # there's a conversion from Echo to Reverb, so must there be a Reverb to Echo conversion"). The three
  # encoders call it when the model is a PlayStation source; see `reverb_to_echo.h` for the rules and the
  # doc conflicts it records.
  src/codec/snes/reverb_to_echo.cpp
  src/codec/nes/nes_ff1.cpp
  src/codec/nes/nes_ff2.cpp
  src/codec/nes/nes_ff3.cpp
  src/codec/nes/nes_bank.cpp
  src/codec/nes/nes_hub.cpp
  src/codec/nes/nes_to_akao.cpp
  src/codec/nes/nes_rom.cpp
  # THE NES ENGINES' SOUND EFFECTS (docs/124, 2026-10-22): the second tab of a ROM's Song List. Detection
  # and decode per engine; the result type is the music import's own `NesRomSong`, so an effect opens through
  # the same shell path a song does.
  src/codec/nes/nes_sfx.cpp
  # THE PLAYSTATION NON-AKAO INPUT DRIVERS (2026-10-20). Two unrelated music systems are imported
  # through one shared support module (bounded image view + synthesized AKAO bank): Sony PSY-Q
  # `libsnd` SEQ+VAB (FF5 PSX, FF Origins FF1, docs/100/101) and the TOSE "SNTp" engine (FF6 PSX,
  # Chrono Trigger PSX, docs/102/103). The conversion laws are docs/104.
  src/codec/psx/psx_common.cpp
  src/codec/psx/sony_seq_import.cpp
  src/codec/psx/sntp_import.cpp
  # THE USER'S PSX SAMPLE-BODY NAMES (docs/111 section 7): the SNTp importer hashes each copied body
  # and joins it onto instruments/<game>.sample_names.json, the manifests tools/name_psx_samples.py
  # writes. Content-addressed, like the CT/FF6 sample-library names; a miss keeps the placeholder.
  src/codec/psx/psx_sample_names.cpp
  # THE SHARED DISC LAYER (disc_image.h): ISO9660 walk, 2048-byte and raw-2352 sectors, `.cue` resolution.
  # Extracted from ff7_iso.cpp so every ISO detector (FF7, the SNTp games, embedded cartridges) walks the
  # same filesystem instead of each writing its own reader.
  src/codec/psx/disc_image.cpp
  # FF7 ON A DISC IMAGE (docs/124, 2026-10-22): FF7 identification, AKAO sequence discovery, and the playback
  # image assembled from the disc's own SOUND/INSTR tables. Built on the shared disc layer above.
  src/codec/psx/ff7_iso.cpp
  # SNTp SONGS ON A DISC IMAGE (2026-10-25, the user: "I really don't think our ISO support should only work
  # on FF7"): the SNTp overlays on the shared disc layer, named by sequence SHA-256 (the generated title
  # table), the sample payload identified by content, embedded SNES cartridges listed on a full header, and
  # the flattened image the PSX importer already reads assembled at decode time.
  src/codec/psx/sntp_iso.cpp
  # THE DISC STREAM SURVEY (2026-11-15, docs/201): every family signature the build knows, scanned over
  # the whole image (ISO9660 files AND the user-data space outside them). This is what turns "this disc is
  # not a disc this build can read" into "here is what it carries": AKAO V1_0 / V3_x anywhere, Sony
  # SEQ+VAB packs, and SNTp overlays outside the game the SNTp scanner expects. Detection only -- the
  # per-family scanners keep ownership of their own catalogues and decodes.
  src/codec/psx/disc_streams.cpp
  # THE FFX / SQUARE PS2 INPUT DRIVER (docs/123): BGM event walk + WD bank, pure function of the
  # two minipsf2 member spans (the container half lives in src/psf/psf_file.cpp).
  src/codec/ps2/square_ps2_import.cpp
  # THE FFX / SQUARE PS2 OUTPUT WRITER (docs/122 §122.2.8, the user's 2026-10-21 decision): model
  # -> BGM + WD + PSF2 container; the driver binary stays user-supplied (ffx.psf2lib beside the export).
  src/codec/ps2/square_ps2_export.cpp
  # SQUARE SMD/WDS (Xenogears, the engine VGMTrans calls FFT), 2026-10-21. The reference is
  # docs/118-smd-wds-fft-engine.md: the SMD sequence bank, the WDS sample banks, and the measured
  # effect laws that convert the source into the FF7-shaped model.
  src/codec/smd/smd_import.cpp
  # NINTENDO DS / NITRO SOUND (2SF + SDAT/SSEQ/SBNK/SWAR), 2026-10-21, docs/120. Four files, one family:
  # the SDAT archive (`nds_sdat`), the SSEQ sequence decoder (`nds_seq`), the SBNK/SWAR -> PlayStation
  # sample transcode (`nds_bank`) and the model mapping that ties them together (`nds_import`). The PSF
  # container's 2SF half lives in src/psf/psf_file.cpp (version 0x24).
  src/codec/nds/nds_sdat.cpp
  src/codec/nds/nds_seq.cpp
  src/codec/nds/nds_bank.cpp
  src/codec/nds/nds_import.cpp
  # NINTENDO 64 / "Audioseq" MUSIC MACRO LANGUAGE, 2026-11-08, docs/165-170. The first-generation EAD N64
  # engine: three files to start — the per-ABI opcode tables (`mml_abi`), the neutral sequence walker
  # (`mml_seq`) and the VADPCM sample decoder (`vadpcm`). The bank transcode, ROM/set locator and importer
  # follow docs/168's increments; the playback path reuses the PSX SPU model exactly as the NDS/SNES/NES
  # imports do, so no chip code is added here.
  src/codec/n64/mml_abi.cpp
  src/codec/n64/mml_seq.cpp
  src/codec/n64/vadpcm.cpp
  src/codec/n64/n64_import.cpp
  src/codec/n64/n64_rom.cpp
  src/codec/n64/n64_set.cpp
  src/codec/n64/n64_soundfont.cpp
  src/codec/n64/n64_seq_write.cpp
  src/codec/n64/n64_bank.cpp
  src/codec/n64/n64_locate.cpp
  src/codec/n64/n64_usf.cpp
  src/codec/n64/n64_sfx.cpp
  src/codec/n64/n64_output.cpp
  src/codec/n64/musyx.cpp
  src/codec/n64/conker_format.cpp
  src/codec/n64/conker_write.cpp
  src/codec/n64/conker_import.cpp
  src/codec/n64/goldeneye_format.cpp
  src/codec/n64/banjo_format.cpp
  src/codec/n64/banjo_tooie_format.cpp
  src/codec/n64/dk64_format.cpp
  # GAMECUBE / WII JSYSTEM "JAudio" (2026-11-14). The measured formats and driver plan are docs/194/195; the
  # codec is a pure function of bytes: the container chain (GameCube FST, Yaz0, JKRArchive, TGC embedded disc
  # images), the BMS sequence bytecode, the BAA audio archive (sound table, WSYS wave systems, IBNK v1/v2 banks)
  # with GC ADPCM4 decoding, the input-side hub material (samples kept in their source encoding, docs/189
  # D189-4), the PS1-fallback output bake, the GCJ1 set image + extracted-tree loader, and the BMS -> HubScore
  # input projection. CMake/tests registration was deferred while a shared-file claim held these files.
  src/codec/gc/gc_container.cpp
  src/codec/gc/gc_stream.cpp
  src/codec/gc/gc_jai.cpp
  src/codec/gc/gc_jai_seq.cpp
  src/codec/gc/gc_jai_song.cpp
  src/codec/gc/gc_bms.cpp
  src/codec/gc/gc_audio_archive.cpp
  src/codec/gc/gc_hub_material.cpp
  src/codec/gc/gc_bake_to_psx.cpp
  src/codec/gc/gc_disc_image.cpp
  src/codec/gc/gc_set.cpp
  src/codec/gc/gc_import.cpp
  # WIIWARE WAD (2026-11-14, docs/196): container/TMD/U8/BRSAR discovery. It is a codec like the GC family but a
  # DIFFERENT generation of JAudio (BRSAR/RSEQ/RBNK, not BMS/BAA), so it stays its own module until a Wii importer
  # exists.
  src/codec/wad/wad.cpp
  # WII JAUDIO2 RSEQ (2026-11-14, docs/197): the MM9 sequence decoder, oracle-exact against the SMF exports.
  src/codec/wii/rseq.cpp
  # WII JAUDIO2 sample side (2026-11-14, docs/197): RBNK/RWSD/RWAR, PCM8/PCM16/ADPCM4 and the hub material.
  src/codec/wii/rbnk.cpp
  src/codec/wii/rwsd.cpp
  # WII JAUDIO2 INPUT->HUB (2026-11-14, docs/197): BRSAR/RSEQ + bank -> HubScore + PCM, and the WJ2S envelope.
  src/codec/wii/wii_import.cpp
  src/play/n64_reverb.cpp
  src/play/timeline_expand.cpp
)

if(NOT AKSEQ_NO_CHIP)
  list(APPEND AKSEQ_CORE_SOURCES src/play/player.cpp src/play/akao_bank.cpp src/play/loop_alignment.cpp
       src/play/snes_auto_bank.cpp src/play/snes_sample_transplant.cpp src/play/song_drum_bank.cpp
       src/play/streamed_sample_animation.cpp
       src/play/ps1_sample_transcode.cpp
       src/play/bank_instrument_model.cpp
    src/play/hub_schedule.cpp
    src/play/sdsp_engine.cpp
    src/play/software_mixer_renderer.cpp
    src/play/bank_pcm_material.cpp
 src/play/gc_engine.cpp
  src/play/gc_stream_song.cpp
    src/play/spu2_renderer.cpp
    src/play/n64_renderer.cpp
    src/play/nes_apu_renderer.cpp
  src/play/renderer.cpp
  # THE ONE SESSION BUILD (2026-11-15, the user's "preview and sequencer should be exactly the same"): the plan every
  # engine consumes and the native S-DSP engine built from the snapshot material, shared by the loaded session, the
  # Song List preview and the diagnostic probe so the three cannot drift apart.
  src/play/session_build.cpp)
  # THE TARGET-DRIVER BAKE (2026-10-18): the loaded model is always the FF7-shaped editing model; choosing
  # FF4/FF5/FF6 as the output driver bakes the model + bank into that driver's own expectations
  # (play/target_bake.h). `target_bake.cpp` is the dispatcher and the rules shared by the three SNES
  # writers; each driver's own file fills in that driver's rules. The FF5/FF6 files are owned by their own
  # writers and are picked up automatically when they exist, so no agent has to race another on this list -
  # and the dispatcher only calls them when CMake saw them (AKSEQ_BAKE_HAVE_*).
  list(APPEND AKSEQ_CORE_SOURCES src/play/target_bake.cpp src/play/target_bake_ff4.cpp)
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/play/target_bake_ff5.cpp")
    list(APPEND AKSEQ_CORE_SOURCES src/play/target_bake_ff5.cpp)
  endif()
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/play/target_bake_ff6.cpp")
    list(APPEND AKSEQ_CORE_SOURCES src/play/target_bake_ff6.cpp)
  endif()
endif()

add_library(akseq_core STATIC ${AKSEQ_CORE_SOURCES})

# The dispatcher's call sites for the two rule files another writer owns are compiled only when the file is
# in the source list above, so a checkout that has this writer's files but not theirs still links.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/play/target_bake_ff5.cpp")
  target_compile_definitions(akseq_core PRIVATE AKSEQ_BAKE_HAVE_FF5=1)
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/play/target_bake_ff6.cpp")
  target_compile_definitions(akseq_core PRIVATE AKSEQ_BAKE_HAVE_FF6=1)
endif()

# THE LOCALE TABLE IS GENERATED, AND IT MUST NOT BE ABLE TO GO STALE.
#
# It was a manual `locgen` step until an edit to `help.keys.2` sat un-generated for two and a half
# hours and `loc_catalog` caught it by failing. A generated file that nothing rebuilds is a trap: the
# source of truth and the compiled string drift apart, and the only thing that notices is a test.
#
# locgen refuses to emit anything when en and ja disagree about their key set, so a missing Japanese
# string stops the build rather than falling back to English silently (docs/07 L-1). Depending on both
# .txt files means editing either one rebuilds the header.
set(AKSEQ_LOCALES_DIR "${CMAKE_SOURCE_DIR}/locales")
# AUDIT 04 B-05: THE GENERATED CATALOG IS A BUILD PRODUCT, NOT A SOURCE FILE. It used to be written into
# core/include and checked in, so every build dirtied git, two concurrent builds raced on one file, and a
# `git checkout` could replace it under a compiling TU. It is emitted into this build tree now and the
# source/include path is gone; the build always regenerates it from locales/*.txt before compiling loc.cpp.
set(AKSEQ_LOC_CATALOG "${CMAKE_CURRENT_BINARY_DIR}/include/akseq/loc/loc_catalog_generated.h")
# AND THE OLD PATH MUST NOT COME BACK AS A STALE COPY THAT SILENTLY WINS. The compile lines search
# `core/include` BEFORE this build tree's include directory, so a leftover copy there shadows the generated
# table: every locale edit is silently ignored, and only `loc_catalog` notices. (2026-11-11: the effect-rack tab
# still said "Velocity (Materia)" after the catalog was renamed, because a stale 22:28 header sat in the source
# tree and won the include search.) The file is gitignored, so a clean checkout has none; refuse to build a
# stale catalog rather than ship one.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/include/akseq/loc/loc_catalog_generated.h")
  message(FATAL_ERROR
    "A stale generated locale catalog exists in the source tree: "
    "${CMAKE_CURRENT_SOURCE_DIR}/include/akseq/loc/loc_catalog_generated.h. "
    "The build generates this into the build tree and the source-tree copy SHADOWS it, so locale edits would be "
    "silently ignored. Delete or move that file (it is a build product, not source) and reconfigure.")
endif()
add_executable(locgen "${CMAKE_SOURCE_DIR}/tools/locgen/main.cpp")
if(MSVC)
  target_compile_options(locgen PRIVATE /W4 /permissive-)
else()
  target_compile_options(locgen PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_custom_command(
  OUTPUT "${AKSEQ_LOC_CATALOG}"
  COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/include/akseq/loc"
  COMMAND locgen "${AKSEQ_LOCALES_DIR}" "${AKSEQ_LOC_CATALOG}"
  DEPENDS locgen "${AKSEQ_LOCALES_DIR}/en.txt" "${AKSEQ_LOCALES_DIR}/ja.txt"
  COMMENT "locgen: locales -> ${AKSEQ_LOC_CATALOG}"
  VERBATIM)
add_custom_target(akseq_loc_catalog DEPENDS "${AKSEQ_LOC_CATALOG}")
add_dependencies(akseq_core akseq_loc_catalog)

target_include_directories(akseq_core PUBLIC include "${CMAKE_CURRENT_BINARY_DIR}/include")
# The generated catalog contains UTF-8 Japanese. Without /utf-8 MSVC would read it in the host code
# page and mangle it, which is exactly the class of bug docs/07 exists to prevent.
#
# AUDIT 04 B-02: /utf-8 is an MSVC flag. It used to be set unconditionally, so a GCC/Clang configure of
# core/ failed with "unrecognized command-line option '/utf-8'". The non-MSVC branch below already exists
# for the warnings; the UTF-8 option belongs inside the same guard.
if(MSVC)
  target_compile_options(akseq_core PUBLIC /utf-8)
endif()
target_compile_features(akseq_core PUBLIC cxx_std_20)
target_link_libraries(akseq_core PRIVATE ${AKSEQ_ZLIB_TARGET} ${AKSEQ_ZSTD_TARGET})

if(MSVC)
  # /we4062 turns C4062 - "enumerator not handled in switch" - into an ERROR. It is NOT part of /W4,
  # which is how a new CueKind went missing from one of the three switches that dispatch cues and
  # silently did nothing at all (docs/11 11.17). A cue that is emitted and never applied produces no
  # warning, no wrong number and no crash: the only thing that can see it is a test that measures the
  # audio, and only once one exists. Making the compiler say so is cheaper than remembering.
  target_compile_options(akseq_core PRIVATE /W4 /permissive- /we4062)
else()
  # -Wswitch is already part of -Wall; this makes it binding rather than advisory.
  target_compile_options(akseq_core PRIVATE -Wall -Wextra -Wpedantic -Werror=switch)
endif()

if(NOT AKSEQ_NO_CHIP)
  add_subdirectory(src/chip)
  # The player is part of akseq_core and calls into the SPU engine, so the dependency is PUBLIC:
  # anything linking akseq_core and using the player needs akseq_chip's objects too.
  target_link_libraries(akseq_core PUBLIC akseq_chip)
else()
  # Tell the code, not just the build, that the player is absent.
  #
  # This was the missing half of the escape hatch. Skipping the chip and player SOURCES left every
  # caller of akseq::play still compiled, so a -DAKSEQ_NO_CHIP=ON tree failed to link psfinfo and
  # the app — which defeats the point of an escape hatch: it is supposed to keep the tree usable
  # when one layer is broken, not to move the breakage from a build error to a link error.
  #
  # PUBLIC because tools/ and app/ consume akseq_core and must see it too.
  target_compile_definitions(akseq_core PUBLIC AKSEQ_NO_CHIP=1)
  message(STATUS "akseq: AKSEQ_NO_CHIP is ON - the chip, the player and their callers are excluded")
endif()

# =====================================================================================================
# IMPULSE TRACKER (.it) — THE USER'S 2026-10-24 REQUEST (docs/138): an input AND output driver, 64 tracks,
# LFOs, volume/pitch envelopes baked into the sequence, samples and instruments in their lists, a per-note
# Velocity tab, no reverb. Five files, the Nintendo-DS split: the container reader (`it_module`), the
# sample/instrument build (`it_bank`), the model mapping (`it_import`), the output writer (`it_write`) and
# the two plugin adapters (`it_drivers`).
#
# WHY `target_sources` HERE AND NOT IN `AKSEQ_CORE_SOURCES` ABOVE: this checkout is shared by several
# agents, and the source list above is edited by other workstreams at the same time (the SNES cart-route
# sources were in flight while this landed). Appending our five sources at the END keeps this round's change
# a pure addition that cannot conflict with, or sweep in, another agent's in-flight lines; the target exists
# by this point, so `target_sources` is the ordinary CMake way to extend it.
target_sources(akseq_core PRIVATE
  src/codec/it/it_module.cpp
  src/codec/it/it_bank.cpp
  src/codec/it/it_filter.cpp
  src/codec/it/it_import.cpp
  src/codec/it/it_write.cpp
  src/driver/it_drivers.cpp
)

# =====================================================================================================
# THE SELF-UPDATER (docs/146): feed parsing, the WinHTTP download, ZIP staging, the in-place swap and its
# rollback. Appended with `target_sources` for the same reason the Impulse Tracker block above is: the big
# source list at the top of this file is edited by other workstreams at the same time, and an append cannot
# conflict with, or sweep in, another agent's in-flight lines.
#
# `src/update/zip_reader.cpp` is the archive half; it compiles only when present, so a checkout that has the
# updater's other files but not that one still configures (the same rule `target_bake_ff5.cpp` follows). The
# caller's includes are guarded by the update module's own build notes, and the installer refuses an update it
# cannot verify rather than half-installing it.
# =====================================================================================================
set(AKSEQ_UPDATE_SOURCES
  src/update/json.cpp
  src/update/update_feed.cpp
  src/update/http_client.cpp
  src/update/update_state.cpp
  src/update/update_install.cpp
)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/update/zip_reader.cpp")
  list(APPEND AKSEQ_UPDATE_SOURCES src/update/zip_reader.cpp)
  target_compile_definitions(akseq_core PRIVATE AKSEQ_HAVE_UPDATE_ZIP=1)
endif()
target_sources(akseq_core PRIVATE ${AKSEQ_UPDATE_SOURCES})
if(WIN32)
  # WinHTTP is the updater's network client. PUBLIC for the same reason akseq_chip's link is: anything linking
  # akseq_core and reaching the update module (the shell, the update test binary) needs the import library, and
  # a second declaration in each consumer is how one of them ends up without it.
  target_link_libraries(akseq_core PUBLIC winhttp)
endif()

# =====================================================================================================
# RSN / RAR / ZIP ARCHIVE READER (user request, 2026-12-14): extracts SPC albums and zipped song sets.
# =====================================================================================================
target_sources(akseq_core PRIVATE src/archive/archive_reader.cpp)
target_link_libraries(akseq_core PRIVATE ${AKSEQ_UNRAR_TARGET})

# =====================================================================================================
# CONKER'S STREAMED MP3 VOICES (2026-12-14): bank 0x16's streams are MPEG-2 Layer III with embedded
# cue records; dr_mp3 is vendored (public domain / MIT-0) and the Conker walker strips the records.
# =====================================================================================================
target_sources(akseq_core PRIVATE src/codec/n64/conker_mp3.cpp)
target_include_directories(akseq_core PRIVATE "${CMAKE_SOURCE_DIR}/third_party/dr_mp3")
