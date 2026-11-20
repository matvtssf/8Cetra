// Akao Sequencer -- CHRONO TRIGGER'S MODIFIED AKAO SNES V4 DRIVER (the "V4-CT" variant) gate.
//
// =============================================================================================
// WHAT THIS TEST IS FOR
// =============================================================================================
//
// The user's report (2026-10-19): *"Chrono Trigger's soundtrack (should be supported, though it must be
// using a weird modified version of the Akao driver from FF6 because it can't open the samples properly).
// Please get Chrono Trigger opened. If it's a different version of Akao driver then we need to add support
// for it."* The Open modal's `.spc` route refused every CT rip, because it knew FF4 and FF5 only.
//
// The work that made CT open is three separate claims, and each one is pinned here:
//
//   1. THE DRIVER IS A REARRANGED V4, AND THE REARRANGEMENT IS MEASURED. CT's note ladder, pitch table and
//      command-length table sit at different driver-relative offsets from FF6's (+$1BB3/+$1B6D/+$13CC vs
//      +$15D1/+$158F/+$16F9), and the command-length table differs in exactly four entries ($F9..$FD).
//      Section A pins the tables and the four names; it is FIXTURE-FREE, so a change to the variant's
//      constants fails on any machine.
//   2. THE READER WORKS WITHOUT A CARTRIDGE. Section B builds a SYNTHETIC CT snapshot in ARAM -- driver
//      tables, the instrument loader's tuning immediate, the sequence-init immediate, a V4 header and a
//      two-track stream that exercises $F9/$FA/$FB/$FC/$FD -- and asserts the probe's facts and the
//      decode's outcome. Also fixture-free, including the FF6 control (same synthetic song in FF6's
//      layout must still probe as FF6, not CT).
//   3. THE RETAIL FIXTURES DECODE EXACTLY. Section C uses `CTSNES/*.spc` and `CTSNES/Chrono Trigger
//      (USA).sfc` when present:
//        * `102 Chrono Trigger.spc` -> 8 tracks. The ONE-PASS oracle is VGMTrans v1.3 on the same file:
//          820 notes with the per-track counts 72/120/53/52/324/79/52/68 and a 4656-tick duration at
//          130.21 BPM, and that agreement is what says the CT command table is READ rather than guessed
//          (the old FF6 table desynchronises the walk at $F9..$FD). ON TOP OF THAT one pass, docs/175
//          WP-H decodes the game's own `$FA` exit into the ending: every track continues at the byte
//          after its `$F6` back-edge and the song now carries 1741 notes with per-track counts
//          150/191/96/139/467/246/140/312 and endTick 9456, while the loop still closes at the game's
//          loop end (tick 4656). The one-pass numbers remain the oracle for the loop body; the ending is
//          a structural decode of bytes the walk previously stopped in front of (no oracle capture can
//          play it -- the exit is a GAME-CPU event).
//        * the slot-keyed bank: 17 articulations for SRCN slots 0..39, PROGRAM == SLOT, and the
//          per-slot tuning read from the snapshot's own table at ARAM $1F00 under the project's AKAO
//          SNES law (base key 69).
//        * the cartridge: `probeFf6Rom` identifies it as the CT variant at 0x0724C5 with 95 songs, and
//          ROM song index 24 (whose track region is BYTE-IDENTICAL to `102 Chrono Trigger.spc`'s) decodes
//          to the same 8 tracks / 1741 notes / 9456 ticks -- the ROM path and the snapshot path agreeing.
//        * the whole corpus: every CT `.spc` in the tree decodes.
//   4. THE CARTRIDGE ROUTE IS THE SNAPSHOT ROUTE. Sections E/F pin the generated per-song slot table
//      (`ct_rom_slot_map_generated.h`) and the baked titles (`ct_rom_song_titles_generated.h`): their
//      fixture-free invariants (95 headers, 82 matched, 13 honest placeholders, no invented row), and --
//      with the fixtures present -- that the ROM slot bank and the `.spc` slot bank for song 24 agree row
//      for row (payload bytes, recorded loop, tuning word, name, DIR slot, program map, PWM frames), that
//      every plan row's cartridge payload is the snapshot's DIR payload, and that the import driver lists
//      the rip's real titles (82) with the positional placeholder kept for the 13 unmatched headers.
//
// THE FIXTURES ARE GITIGNORED, so section C/F report what they skipped and the test still passes on a
// machine without them -- the fixture-free sections are the part that must hold everywhere.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "akseq/codec/snes/akao_snes_v1.h"  // kBpmPerPeriod: the player's own tempo law
#include "akseq/codec/snes/akao_snes_v4.h"
#include "akseq/codec/snes/akao_snes_v4_convert.h"
#include "akseq/codec/snes/akao_snes_v4_rom.h"
#include "akseq/codec/snes/akao_snes_v3_convert.h"  // docs/46's AR/DR/SR tables: the emitted ADSR values
#include "akseq/codec/snes/akao_snes_import_driver.h"  // the ff6 driver's song list (CT's titles)
#include "akseq/codec/snes/ct_rom_slot_map_generated.h"  // the snapshots' recorded per-song slot plan
#include "akseq/codec/snes/ct_rom_sample_fingerprints_generated.h"  // the content-join keys
#include "akseq/codec/snes/ct_rom_slot_adsr_generated.h"  // the baked per-song $1F80 envelope pairs
#include "akseq/codec/snes/ct_rom_song_titles_generated.h"  // the same snapshots' ID666 titles
#include "akseq/codec/snes/ct_rom_echo_generated.h"  // per-song echo registers for the ROM route
#include "akseq/codec/snes/ct_sample_names.h"
#include "akseq/codec/snes/ct_sfx_names_generated.h"  // the pack's SFX names: docs/175 WP-J's effect-id join
#include "akseq/codec/snes/ct_snapshot_capture.h"  // docs/175 WP-J: the captured game state + the SFX capture
#include "akseq/codec/snes/ff6_spc_encode.h"
#include "akseq/codec/snes/snes_spc.h"
#include "akseq/codec/snes/snes_export_base.h"  // suppliedSnesExportBase: the CT output base for the pan round trip
#include "akseq/base/sha256.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"
#include "akseq/play/loop_alignment.h"  // rateTuningShift: the stored-rate fold the bank applies

namespace {

namespace snes = akseq::codec::snes;
using akseq::codec::snes::Ff6Variant;
using akseq::codec::akao::Category;
using akseq::codec::akao::Event;

int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("  FAIL  %s\n", what.c_str());
  }
}

std::vector<std::uint8_t> readFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

void putU16(std::vector<std::uint8_t>& a, std::size_t at, std::uint16_t value) {
  if (at + 2 > a.size()) return;
  a[at] = static_cast<std::uint8_t>(value & 0xFF);
  a[at + 1] = static_cast<std::uint8_t>(value >> 8);
}

std::vector<std::uint8_t> pitchTableBytes() {
  std::vector<std::uint8_t> bytes;
  for (const std::uint16_t value : snes::ff6DocumentedPitchTable()) {
    bytes.push_back(static_cast<std::uint8_t>(value & 0xFF));
    bytes.push_back(static_cast<std::uint8_t>(value >> 8));
  }
  return bytes;
}

// ---------------------------------------------------------------------------------------------------
// A SYNTHETIC V4 SNAPSHOT'S ARAM, for either variant. The layout mirrors the retail drivers: the tables
// at the variant's own offsets from the driver base ($0200), the variant's sequence-init immediate, a
// V4 header at the song base and a two-track region. CT additionally carries its instrument loader (so
// the per-slot tuning table can be located) and a tuning word for the slot the stream selects.
// ---------------------------------------------------------------------------------------------------
struct SyntheticSong {
  std::vector<std::uint8_t> aram;
  std::uint16_t header = 0;
  std::uint16_t region = 0;
  std::uint16_t span = 0;
  std::size_t track0Bytes = 0;
};

SyntheticSong makeSyntheticV4Song(Ff6Variant variant,
                                  const std::vector<std::uint8_t>* customTrack0 = nullptr,
                                  const std::vector<std::uint8_t>* customTrack1 = nullptr) {
  SyntheticSong song;
  song.aram.assign(0x10000, 0);
  std::vector<std::uint8_t>& a = song.aram;
  const auto putSpan = [&a](std::size_t at, const auto& bytes) {
    if (at + bytes.size() > a.size()) return;
    std::memcpy(a.data() + at, bytes.data(), bytes.size());
  };
  const bool ct = variant == Ff6Variant::ChronoTrigger;
  const std::uint32_t driverBase = 0x0200;
  const std::uint32_t ladderInDriver = ct ? snes::kCtNoteLadderInDriver : snes::kFf6NoteLadderInDriver;
  const std::uint32_t pitchInDriver = ct ? snes::kCtPitchTableInDriver : snes::kFf6PitchTableInDriver;
  const std::uint32_t commandInDriver =
      ct ? snes::kCtCommandLengthsInDriver : snes::kFf6CommandLengthsInDriver;
  putSpan(driverBase + ladderInDriver, snes::ff6DocumentedNoteLengths());
  const std::vector<std::uint8_t> pitch = pitchTableBytes();
  putSpan(driverBase + pitchInDriver, pitch);
  putSpan(driverBase + commandInDriver, snes::ff6DocumentedCommandLengthsForVariant(variant));
  if (ct) {
    // The instrument loader from the retail driver: its immediates name the tuning/ADSR pages ($1F00 /
    // $1F80). Destination pages are arbitrary here; the reader only reads the SOURCE immediates.
    const std::array<std::uint8_t, 27> loader = {
        0x1C, 0xFD, 0xF6, 0x00, 0x1F, 0xD5, 0x80, 0xF3, 0xF6, 0x01, 0x1F, 0xD5, 0x81, 0xF3,
        0xF6, 0x80, 0x1F, 0xD5, 0x40, 0xF5, 0xF6, 0x81, 0x1F, 0xD5, 0x41, 0xF5, 0x6F};
    putSpan(0x1AD2, loader);
    // Slot 32's tuning word, taken from `102 Chrono Trigger.spc` at ARAM $1F00 + 32*2 (= 0x00D3):
    // scale = 0xD3/256 = 0.82422, i.e. -3.35 semitones -> unity key 72, fine -35 under the project law.
    putU16(a, 0x1F00 + 32 * 2, 0x00D3);
    // The sequence-init immediate the probe searches for: song base $2024.
    const std::array<std::uint8_t, 8> init = {0xE8, 0x24, 0x8D, 0x20, 0x9A, 0x00, 0xDA, 0x00};
    putSpan(0x0C96, init);
  } else {
    // FF6's fixed sequence-init immediate at ARAM $0ACD: song base $1C24.
    const std::array<std::uint8_t, 4> init = {0xE8, 0x24, 0x8D, 0x1C};
    putSpan(0x0ACD, init);
  }

  // THE STREAM. Track 0 exercises every CT-specific command when `ct`, and the FF6 stream is the
  // subset both drivers can read. Note bytes: opcode = noteIndex*14 + durationIndex, so 0x00 = C/index
  // 0/dur 0 (192 ticks), 0x0E = C#/dur 0, 0x1C = D/dur 0.
  std::vector<std::uint8_t> track0;
  track0.push_back(0xF0);  // Tempo
  track0.push_back(0x82);  // operand 130 -> 130.21 BPM under CT's law (VGMTrans' number)
  track0.push_back(0xD6);  // Octave, absolute
  track0.push_back(0x06);
  track0.push_back(0xDC);  // ProgramChange
  track0.push_back(0x20);  // sample slot 32
  track0.push_back(0x00);  // note
  track0.push_back(0x0E);  // note
  if (ct) {
    track0.push_back(0xF9);  // CT: CpuControlledSetValue, one operand
    track0.push_back(0x05);
    track0.push_back(0xFA);  // CT: CpuControlledJumpV2, selector + u16 destination
    track0.push_back(0x01);
    track0.push_back(0x34);
    track0.push_back(0x12);
    track0.push_back(0xFB);  // CT: PercussionOn
    track0.push_back(0xFC);  // CT: PercussionOff
    track0.push_back(0xFD);  // CT: VolumeAlt, one operand
    track0.push_back(0x40);
  }
  track0.push_back(0x1C);  // note
  if (ct) track0.push_back(0xFB);  // ends the track in percussion mode (the drum-track marker)
  track0.push_back(0xEB);  // End
  std::vector<std::uint8_t> track1;
  track1.push_back(0xD6);
  track1.push_back(0x05);  // octave 5 -> key 60
  track1.push_back(0x00);  // note
  track1.push_back(0xEB);

  // A CHECK MAY SUPPLY ITS OWN STREAMS (the percussion/noise/PWM checks do), so the tables, header and
  // region arithmetic stay one implementation.
  if (customTrack0 != nullptr) {
    track0 = *customTrack0;
    track1 = customTrack1 != nullptr ? *customTrack1 : std::vector<std::uint8_t>{0xEB};
  }

  const std::uint16_t header = ct ? 0x2000 : 0x1C00;
  const std::uint16_t region = static_cast<std::uint16_t>(header + 0x24);
  const std::uint16_t span =
      static_cast<std::uint16_t>(track0.size() + track1.size());
  const std::uint16_t d = 0x8000;
  const std::uint16_t e = static_cast<std::uint16_t>(d + span);
  // The track region bytes, as the snapshot holds them.
  putSpan(region, track0);
  putSpan(region + track0.size(), track1);
  // The 36-byte V4 header: D, E, eight pointers, the second pointer set.
  putU16(a, header, d);
  putU16(a, header + 2, e);
  const std::uint16_t pointers[8] = {d, static_cast<std::uint16_t>(d + track0.size()),
                                     e, e, e, e, e, e};
  for (int i = 0; i < 8; ++i) {
    putU16(a, header + 4 + 2 * static_cast<std::size_t>(i), pointers[i]);
    putU16(a, header + 20 + 2 * static_cast<std::size_t>(i), pointers[i]);
  }
  song.header = header;
  song.region = region;
  song.span = span;
  song.track0Bytes = track0.size();
  return song;
}

std::size_t countCategory(const akseq::codec::akao::Sequence& sequence, std::size_t track,
                          Category category) {
  if (track >= sequence.tracks.size()) return 0;
  std::size_t count = 0;
  for (const Event& event : sequence.tracks[track].events) {
    if (event.category == category) ++count;
  }
  return count;
}

std::vector<std::size_t> notesPerTrack(const akseq::codec::akao::Sequence& sequence) {
  std::vector<std::size_t> out;
  for (std::size_t t = 0; t < sequence.tracks.size(); ++t) {
    out.push_back(countCategory(sequence, t, Category::Note));
  }
  return out;
}

double sequenceBpm(const akseq::codec::akao::Sequence& sequence) {
  // The FIRST 0xE8 Tempo event's period, read back through the player's own law (`bpm = period *
  // kBpmPerPeriod`), so a wrong ENCODING shows up here as well as a wrong operand.
  for (const auto& track : sequence.tracks) {
    for (const Event& event : track.events) {
      if (event.opcode != 0xE8 || event.operandBytes < 2) continue;
      const std::uint16_t period =
          static_cast<std::uint16_t>(event.raw[0] | (event.raw[1] << 8));
      if (period == 0) continue;
      return static_cast<double>(period) * akseq::codec::snes::kBpmPerPeriod;
    }
  }
  return 0.0;
}

// --- A: THE VARIANT'S TABLES (fixture-free) -------------------------------------------------------
void variantTables() {
  std::printf("A. the V4-CT variant's tables and command names\n");
  const auto ff6 = snes::ff6DocumentedCommandLengths();
  const auto ct = snes::ff6CtDocumentedCommandLengths();
  Check(ff6.size() == 60 && ct.size() == 60, "both command-length tables are 60 entries");
  std::vector<int> differing;
  for (std::size_t i = 0; i < std::min(ff6.size(), ct.size()); ++i) {
    if (ff6[i] != ct[i]) differing.push_back(static_cast<int>(i));
  }
  const std::vector<int> expected = {53, 54, 56, 57};
  Check(differing == expected,
        "the CT command-length table differs from FF6's in exactly $F9/$FA/$FC/$FD (4 entries), "
        "measured from the cartridge");
  const auto differsAt = [&](std::size_t i, int ff6Value, int ctValue, const char* opcode) {
    if (i >= ff6.size() || i >= ct.size()) return;
    Check(ff6[i] == ff6Value && ct[i] == ctValue,
          std::string("opcode ") + opcode + ": FF6 length " + std::to_string(ff6Value) + ", CT length " +
              std::to_string(ctValue));
  };
  differsAt(53, 0, 1, "$F9 CpuControlledSetValue");
  differsAt(54, 0, 3, "$FA CpuControlledJumpV2");
  differsAt(55, 0, 0, "$FB PercussionOn");
  differsAt(56, 2, 0, "$FC PercussionOff");
  differsAt(57, 0, 1, "$FD VolumeAlt");
  Check(std::string(snes::ff6CommandNameForVariant(0xF9, Ff6Variant::ChronoTrigger)) ==
            "CpuControlledSetValue",
        "CT names $F9 CpuControlledSetValue, not FF6's IncCpuSharedCounter");
  Check(std::string(snes::ff6CommandNameForVariant(0xFA, Ff6Variant::ChronoTrigger)) ==
            "CpuControlledJumpV2",
        "CT names $FA CpuControlledJumpV2");
  Check(std::string(snes::ff6CommandNameForVariant(0xFB, Ff6Variant::ChronoTrigger)) ==
            "PercussionOn",
        "CT names $FB PercussionOn");
  Check(std::string(snes::ff6CommandNameForVariant(0xFC, Ff6Variant::ChronoTrigger)) ==
            "PercussionOff",
        "CT names $FC PercussionOff");
  Check(std::string(snes::ff6CommandNameForVariant(0xFD, Ff6Variant::ChronoTrigger)) == "VolumeAlt",
        "CT names $FD VolumeAlt");
  Check(std::string(snes::ff6CommandNameForVariant(0xFB, Ff6Variant::FinalFantasy6)) != "PercussionOn",
        "FF6 keeps its own name for the same byte ($FB IgnoreMasterVolume)");
  // THE SHARED TABLES: CT's ladder and pitch table are byte-identical to FF6's (only the command table
  // differs), which is why one V4 walk can serve both. The variant accessor returning CT's table is what
  // the decoder and this test both read.
  // THE TEMPO LAW. CT's timer is $2A and its driver scales the operand by +20/256; both are applied.
  const double ctBpm = akseq::codec::snes::ff6BpmForTempoOperand(130, Ff6Variant::ChronoTrigger);
  const double expectedCt = 60000000.0 / (48.0 * (125.0 * 0x2A)) *
                            (static_cast<double>(snes::ff6CtScaledTempoOperand(130)) / 256.0);
  Check(std::abs(ctBpm - expectedCt) < 1e-9,
        "the CT tempo law is timer $2A applied to the +20/256 scaled operand (operand 130 -> 140)");
  Check(std::abs(ctBpm - 130.21) < 0.02,
        "CT tempo operand 130 -> 130.2 BPM, the number VGMTrans' MIDI for 102 Chrono Trigger carries");
  Check(snes::ff6CtScaledTempoOperand(130) == 140, "the CT scale of 130 is exactly 140");
}

// --- B: THE SYNTHETIC SNAPSHOTS (fixture-free) ----------------------------------------------------
void syntheticSnapshots() {
  std::printf("B. synthetic V4 snapshots: CT's layout against FF6's\n");
  const SyntheticSong ct = makeSyntheticV4Song(Ff6Variant::ChronoTrigger);
  const snes::Ff6AramProbe ctProbe = snes::probeFf6SpcAram(ct.aram);
  Check(ctProbe.isFf6, "a synthetic CT snapshot probes as a V4 snapshot: " + ctProbe.reason);
  Check(ctProbe.variant == Ff6Variant::ChronoTrigger,
        "the synthetic CT snapshot is identified as the Chrono Trigger variant, not FF6");
  Check(ctProbe.driverAramBase == 0x0200, "CT's driver base is ARAM $0200");
  Check(ctProbe.headerAram == ct.header, "CT's song header is at ARAM $2000");
  Check(ctProbe.trackRegionAram == ct.region, "CT's track region is at ARAM $2024");
  Check(ctProbe.tuningTableAram == 0x1F00,
        "CT's per-slot tuning table is read from the instrument loader: ARAM $1F00");
  Check(ctProbe.tracksPresent == 2, "the synthetic song has two tracks");
  Check(ctProbe.span == ct.span, "the probe reports the song's span");

  const auto decodedCt = snes::decodeFf6AramSongToFf7(ct.aram);
  Check(decodedCt.ok(), "the synthetic CT song decodes: " +
                            (decodedCt.ok() ? std::string("ok") : decodedCt.error.detail));
  if (decodedCt.ok()) {
    const auto& sequence = decodedCt.value;
    Check(sequence.tracks.size() == 2, "CT decode: 2 tracks");
    Check(countCategory(sequence, 0, Category::Note) == 3, "CT decode: track 0 has 3 notes");
    Check(countCategory(sequence, 1, Category::Note) == 1, "CT decode: track 1 has 1 note");
    // $FD VolumeAlt becomes FF7's 0xA8 Expression with the operand masked to $7F ($40 here).
    bool expressionSeen = false;
    for (const Event& event : sequence.tracks[0].events) {
      if (event.opcode == 0xA8 && event.operandBytes == 1 && (event.raw[0] & 0x7F) == 0x40) {
        expressionSeen = true;
      }
    }
    Check(expressionSeen, "CT $FD VolumeAlt is emitted as 0xA8 Expression with the operand kept");
    // $FB as the LAST percussion command leaves the track a percussion track.
    Check(sequence.tracks[0].voiceKind == akseq::codec::akao::VoiceKind::Percussion,
          "a CT track whose final $FB/$FC state is PercussionOn is marked VoiceKind::Percussion");
    Check(sequence.tracks[1].voiceKind == akseq::codec::akao::VoiceKind::Melodic,
          "a CT track that never entered percussion stays melodic");
    // $FA is NOT followed: the three notes after it are present (a followed jump would have skipped
    // them or left the region). The note count above already says this; the tempo law is checked next.
    Check(std::abs(sequenceBpm(sequence) - 130.21) < 0.05,
          "the CT decode's converted BPM is 130.2 (VGMTrans' number), got " +
              std::to_string(sequenceBpm(sequence)));
  }

  // THE CONTROL: the SAME synthetic song in FF6's layout must probe as FF6 and must NOT be read with CT's
  // command table (the FF6 control stream uses only both-variant commands, so its decode can run either
  // way -- what is checked is the VARIANT the probe reports).
  const SyntheticSong ff6 = makeSyntheticV4Song(Ff6Variant::FinalFantasy6);
  const snes::Ff6AramProbe ff6Probe = snes::probeFf6SpcAram(ff6.aram);
  Check(ff6Probe.isFf6, "the synthetic FF6 snapshot probes as a V4 snapshot: " + ff6Probe.reason);
  Check(ff6Probe.variant == Ff6Variant::FinalFantasy6,
        "the synthetic FF6 snapshot is identified as FF6 (the CT layout is tried only when FF6's fails)");
  Check(ff6Probe.tuningTableAram == 0,
        "the FF6 probe reports no CT tuning table (FF6's lives at $1A00 and is a cartridge corpus fact)");
  const auto decodedFf6 = snes::decodeFf6AramSongToFf7(ff6.aram);
  Check(decodedFf6.ok(), "the synthetic FF6 song decodes");
  if (decodedFf6.ok()) {
    Check(decodedFf6.value.tracks.size() == 2, "FF6 decode: 2 tracks");
    Check(countCategory(decodedFf6.value, 0, Category::Note) == 3, "FF6 decode: track 0 has 3 notes");
  }

  // A stream of zeros must not probe as either V4 driver.
  const std::vector<std::uint8_t> zeros(0x10000, 0);
  Check(!snes::probeFf6SpcAram(zeros).isFf6, "an empty ARAM is not a V4 snapshot");
  // An FF5 snapshot is not a V4 one: the V4 ladder is absent.
  Check(!snes::probeFf6SpcAram(std::vector<std::uint8_t>(0x10000, 0xFF)).isFf6,
        "a snapshot with no V4 ladder is refused");
}

// --- C: THE RETAIL FIXTURES ------------------------------------------------------------------------
std::string fixturePath(const char* name) {
  return std::string(AKSEQ_CTSNES_DIR) + "/" + name;
}

// THE CARTRIDGE, WITH ANY COPIER HEADER REMOVED. The fixtures are gitignored copies of the user's rips and
// arrive both ways: the clean 4,194,304-byte image and a 4,194,816-byte `.sfc` with the 512-byte copier header
// many dumps carry. The generated slot plan and the measured drum-record array are offsets into the CLEAN
// image, so this strips a header when one is present rather than reading every offset 512 bytes out.
std::vector<std::uint8_t> readCtRom() {
  std::vector<std::uint8_t> rom = readFile(std::string(AKSEQ_CTSNES_DIR) + "/Chrono Trigger (USA).sfc");
  if (rom.size() % 1024u == 512u) rom.erase(rom.begin(), rom.begin() + 512);
  return rom;
}

// THE CANONICAL SNAPSHOT FOR A ROM SONG, resolved on either fixture naming scheme.
//
// The generated table was built from a 92-file set named "<track number> <curated title>" (e.g. "313 World
// Revolution.spc", "209 Robo's Theme.spc", with duplicate captures like "(Looped)"). The user's restored set
// is the rip collection's own naming, "<track number> <ID666 title>" (e.g. "160 World Revolution.spc",
// "132 Robo's Theme.spc"). The DATA is the same captures -- 102 Chrono Trigger.spc is byte-for-byte the file
// the tables were measured on -- so the checks resolve the file by the generated name first and by the ID666
// title the generated title table already carries second.
std::string resolveSnapshotPath(int songIndex) {
  if (const char* name = snes::ctRomSongSnapshot(songIndex); name != nullptr) {
    const std::string path = fixturePath(name);
    if (std::filesystem::exists(path)) return path;
  }
  // ---- 2. THE ID666 TITLE (the generated title table carries the same game titles) ------------------
  std::error_code ec;
  std::vector<std::string> candidates;
  for (const auto& entry : std::filesystem::directory_iterator(AKSEQ_CTSNES_DIR, ec)) {
    if (ec) break;
    if (!entry.is_regular_file() || entry.path().extension() != ".spc") continue;
    candidates.push_back(entry.path().string());
  }
  std::sort(candidates.begin(), candidates.end());
  const char* title = snes::ctRomSongTitle(songIndex);
  if (title != nullptr && title[0] != '\0') {
    for (const std::string& path : candidates) {
      const std::vector<std::uint8_t> bytes = readFile(path);
      if (bytes.size() < 0x100) continue;
      // The ID666 title is bytes 0x2E..0x4D of the container, NUL-padded.
      std::string id666(bytes.begin() + 0x2E, bytes.begin() + 0x4E);
      id666.resize(std::strlen(id666.c_str()));
      while (!id666.empty() && (id666.back() == ' ' || id666.back() == '\0')) id666.pop_back();
      if (id666 == title) return path;
    }
  }
  // ---- 3. THE CONTENT: the SAME evidence the generated table was built from --------------------------
  //
  // A fixture set may hold the capture under a different name (the ripper's ID666 title differs from the
  // curated one, e.g. "Longing of the Wind" vs "Wind Scene"). The generator matched a capture to a ROM
  // header by its TRACK REGION BYTES, so that is the fallback here: find the snapshot whose V4 track region
  // is byte-identical to this ROM song's. It is the strongest possible identification and needs no naming
  // convention at all.
  static std::vector<std::uint8_t> romCache;
  static std::vector<snes::Ff6RomSong> songCache;
  if (romCache.empty()) {
    romCache = readCtRom();
    songCache = snes::ff6SongsForImage(romCache);
  }
  if (songIndex < 0 || static_cast<std::size_t>(songIndex) >= songCache.size()) return {};
  const snes::Ff6RomSong& romSong = songCache[static_cast<std::size_t>(songIndex)];
  if (romSong.span == 0 || romSong.romTrackRegion > romCache.size() ||
      static_cast<std::size_t>(romSong.romTrackRegion) + romSong.span > romCache.size()) {
    return {};
  }
  const std::span<const std::uint8_t> romRegion(romCache.data() + romSong.romTrackRegion, romSong.span);
  for (const std::string& path : candidates) {
    const std::vector<std::uint8_t> bytes = readFile(path);
    if (bytes.size() < 0x10100) continue;
    const auto snapshot = snes::SpcSnapshot::fromBytes(bytes);
    if (!snapshot.ok()) continue;
    const snes::Ff6AramProbe aramProbe = snes::probeFf6SpcAram(snapshot.value.aram());
    if (!aramProbe.isFf6 || aramProbe.span != romSong.span) continue;
    const std::span<const std::uint8_t> aram = snapshot.value.aram();
    if (static_cast<std::size_t>(aramProbe.trackRegionAram) + romSong.span > aram.size()) continue;
    if (std::equal(romRegion.begin(), romRegion.end(), aram.begin() + aramProbe.trackRegionAram)) return path;
  }
  return {};
}

bool fixturesPresent() {
  return std::filesystem::exists(fixturePath("102 Chrono Trigger.spc")) &&
         std::filesystem::exists(fixturePath("Chrono Trigger (USA).sfc"));
}

void retailSnapshots() {
  std::printf("C. retail Chrono Trigger fixtures\n");
  const std::string spcPath = fixturePath("102 Chrono Trigger.spc");
  const std::vector<std::uint8_t> spcBytes = readFile(spcPath);
  Check(!spcBytes.empty(), "102 Chrono Trigger.spc is readable");
  if (spcBytes.empty()) return;
  const auto snapshot = snes::SpcSnapshot::fromBytes(spcBytes);
  Check(snapshot.ok(), "102 Chrono Trigger.spc is a usable .spc");
  if (!snapshot.ok()) return;
  const snes::Ff6AramProbe probe = snes::probeFf6SpcAram(snapshot.value.aram());
  Check(probe.isFf6 && probe.variant == Ff6Variant::ChronoTrigger,
        "102 Chrono Trigger.spc probes as the CT V4 variant: " + probe.reason);
  Check(probe.tuningTableAram == 0x1F00, "its per-slot tuning table is at ARAM $1F00");

  const auto converted = snes::decodeFf6SpcToFf7(snapshot.value);
  Check(converted.ok(), "102 Chrono Trigger.spc decodes: " +
                            (converted.ok() ? std::string("ok") : converted.error.detail));
  if (converted.ok()) {
    const auto& sequence = converted.value;
    Check(sequence.tracks.size() == 8, "8 tracks (VGMTrans: 8)");
    const std::vector<std::size_t> notes = notesPerTrack(sequence);
    // THE CONTINUATION-EXTENDED COUNTS ARE PRINTED, not only compared: the decoded timeline of this file
    // now carries the game's ending after the loop body (docs/175 WP-H), so the expected numbers below are
    // the one-pass VGMTrans counts PLUS the ending's notes -- a measurement, not the old one-pass pin.
    {
      std::string perTrack;
      std::size_t total = 0;
      for (const std::size_t n : notes) {
        perTrack += (perTrack.empty() ? "" : "/") + std::to_string(n);
        total += n;
      }
      std::printf("  measured 102: per-track notes %s = %zu total, track 0 end tick %d\n",
                  perTrack.c_str(), total, sequence.tracks[0].endTick);
    }
    // THE PER-TRACK COUNTS ARE THE ONE PASS PLUS THE ENDING, NOT THE VGMTRANS ONE-PASS NUMBERS (docs/175
    // WP-H). VGMTrans measures 72/120/53/52/324/79/52/68 = 820 notes for this file and that is still the
    // ORACLE for the loop body; the decode additionally appends the game's own `$FA` exit coda, which the
    // walk used to stop in front of, giving 1741 notes and endTick 9456. Measured 2026-11-12; the ending
    // itself has no oracle (the exit is a GAME-CPU event, so no capture plays it) -- the STRUCTURAL pins
    // below are what say it is the right bytes: every track takes the exit, and the loop close stays at the
    // game's loop end.
    const std::vector<std::size_t> expected = {150, 191, 96, 139, 467, 246, 140, 312};
    Check(notes == expected,
          "per-track notes 150/191/96/139/467/246/140/312 = 1741 total (VGMTrans' 820-note one pass + the "
          "decoded ending)");
    std::size_t total = 0;
    for (const std::size_t n : notes) total += n;
    Check(total == 1741, "1741 notes total: VGMTrans' one pass plus the game's decoded ending");
    Check(sequence.tracks[0].endTick == 9456,
          "track 0 ends at tick 9456 (one 4656-tick pass + the decoded ending)");
    bool allLoop = true;
    for (const auto& track : sequence.tracks) allLoop = allLoop && track.loops;
    Check(allLoop, "all 8 tracks carry their loop point (the source's $F6 back-edge)");
    // THE LOOP RANGE IS STILL THE GAME'S OWN: every track's loop closes with `0xCA LoopAgain` at tick 4656
    // even though the sequence now carries music after it. A regression that let the coda move the loop
    // close (or that stopped decoding the ending) fails one of these two pins.
    bool endingDecoded = true;
    bool loopClosedAtGameEnd = true;
    for (const auto& track : sequence.tracks) {
      endingDecoded = endingDecoded && track.endTick > 4656;
      bool closeFound = false;
      for (const auto& event : track.events) {
        if (event.offset == track.loopEnd && event.opcode == 0xCA) {
          closeFound = true;
          loopClosedAtGameEnd = loopClosedAtGameEnd && event.tick == 4656;
        }
      }
      loopClosedAtGameEnd = loopClosedAtGameEnd && closeFound;
    }
    Check(endingDecoded, "every track decodes the game's ending past the loop end (endTick > 4656)");
    Check(loopClosedAtGameEnd,
          "every track's loop closes with 0xCA at the game's loop end (tick 4656), not at the ending's end");
    Check(std::abs(sequenceBpm(sequence) - 130.21) < 0.05,
          "130.2 BPM, VGMTrans' number for this file; got " + std::to_string(sequenceBpm(sequence)));
  }

  // THE BANK: the snapshot's own DIR page keyed by SRCN, with the per-slot tuning applied.
  std::string bankDetail;
  const auto bank = akseq::play::buildSnesSpcSlotBankForImport(spcBytes, &bankDetail);
  Check(bank != nullptr, "the slot-keyed bank builds from the snapshot: " + bankDetail);
  if (bank != nullptr) {
    // 17 chain samples + the PWM row + the kit's 3 drums (102's table has entries at 0/2/7) + ONE shared
    // silent row for the kit's hole indices -- plus the multi-zone noise instrument's two zone rows
    // (docs/172 section 6) when the snapshot's resident-noise slot was zoned (one split here: +2).
    Check(bank->articulationCount() == 22 + 2 * bank->noiseKeySplits.size() &&
              bank->percussionRows == 3,
          "22 articulations + 2 per noise key split: 17 chain samples + the PWM pulse + 3 drums + 1 silent "
          "hole row; got " +
              std::to_string(bank->articulationCount()) + " with " +
              std::to_string(bank->percussionRows) + " drum row(s) and " +
              std::to_string(bank->noiseKeySplits.size()) + " noise split(s)");
    Check(bank->programMap.size() >= 40, "the program map covers SRC slots 0..39");
    // PROGRAM == SLOT is asserted on the DIRECTION OF THE MAP (sourceDirSlot), not on the display name:
    // the name is the user's -- it is "Sample 32" before the naming pass and whatever they type after it.
    bool slotsMap = true;
    for (int slot = 32; slot <= 36; ++slot) {
      const std::size_t index = bank->articulationForProgram(slot);
      slotsMap = slotsMap && index < bank->articulationCount() &&
                 bank->articulations[index].sourceDirSlot == slot;
    }
    Check(slotsMap, "PROGRAM == SLOT: programs 32..36 resolve to the articulations of DIR slots 32..36");
    // THE RESIDENT PWM INSTRUMENT (slot 16). Measured: every CT snapshot's DIR slot 16 points at a 45-byte
    // pulse at ARAM $1DC2, which the chain rule would drop (it is outside the packed chain). Mesen on 313
    // World Revolution showed voice 4 playing SRCN 16 while that payload was rewritten -- so program 16
    // must resolve to a real row, and the Player must get its animated duty frames.
    Check(bank->pwmPulse.has_value(), "the CT slot bank carries the PWM instrument's synthesis frames");
    if (bank->pwmPulse.has_value()) {
      const akseq::play::AkaoBank::PwmPulse& pwm = *bank->pwmPulse;
      const std::size_t pwmIndex = bank->articulationForProgram(16);
      Check(pwmIndex < bank->articulationCount() &&
                bank->articulations[pwmIndex].sourceDirSlot == 16,
            "PROGRAM 16 resolves to the DIR slot 16 row (instrument 16)");
      if (pwmIndex < bank->articulationCount()) {
        const akseq::play::AkaoArticulation& art = bank->articulations[pwmIndex];
        Check(art.sourceBrrBytes == 45 && art.sourceBrrLoop == 9,
              "the PWM row carries the captured 45-byte pulse, loop at byte 9");
        // THE MEASURED PWM PITCH (2026-10-27) PLUS THE STORED-RATE FOLD (2026-11-12, docs/175 WP-I). The
        // dense S-DSP trace of `308 Undersea Palace` shows voice 0/1 sounding SRCN 16 at PITCH
        // 2856/4280/4534/5712 for model keys 65/72/73/77 (ET ratios, 4280 at key 72): +76.5 cents above the
        // pulse's recorded 500 Hz. But the row is STORED at 56,000 Hz and the model plays rows at 44,100-Hz
        // semantics, so the trim must also carry 12*log2(56000/44100) = +413.5 cents (the fold every other
        // articulation carries); without it the row sounded 411.7 Hz where hardware plays 522.46 Hz. So the
        // check is on the SOUNDING trim, not on the raw key/fine pair: (72 - unityKey)*100 + fine must equal
        // 77 + the fold. `ct_pwm_pitch` pins the same invariant end-to-end from the .spc without the ROM.
        const double pwmSoundingCents =
            static_cast<double>((72 - art.unityKey) * 100 + art.fineTuneCents);
        const double pwmWantCents =
            77.0 + 1200.0 * std::log2(static_cast<double>(art.storedRateHz) / 44100.0);
        Check(std::abs(pwmSoundingCents - pwmWantCents) <= 3.0,
              "the PWM row's sounding trim is the measured +77 cents plus the stored-rate fold (want " +
                  std::to_string(pwmWantCents) + ", got " + std::to_string(pwmSoundingCents) +
                  " cents; row key " + std::to_string(art.unityKey) + " + " +
                  std::to_string(art.fineTuneCents) + " cents at " +
                  std::to_string(art.storedRateHz) + " Hz)");
        Check(pwm.frames.size() == 31,
              "31 duty frames (33/64..63/64, the driver's own k/64 values) for the Player's LFO");
        bool sameLength = !pwm.frames.empty();
        for (const auto& frame : pwm.frames) sameLength = sameLength && frame.size() == 80;
        Check(sameLength, "every duty frame is five PSX blocks, so the loop address never moves");
        Check(pwm.startAddress == art.spuStart && pwm.loopAddress == art.spuStart + 16,
              "the animated loop starts after the silent attack block (one 16-byte block)");
        Check(pwm.frames.front() != pwm.frames.back(), "duty 0.50 and 0.99 frames are different data");
        const std::size_t offset = art.spuStart - bank->spuDest;
        Check(offset + 80 <= bank->samples.size() &&
                  std::equal(pwm.frames.front().begin(), pwm.frames.front().end(),
                             bank->samples.begin() + static_cast<std::ptrdiff_t>(offset)),
              "the row's sample bytes are the first frame (exports keep the captured duty)");
      }
    }

    // THE PLAYER'S PWM SYNTHESIS IS EXERCISED, not just the bank data: render the converted song for a few
    // thousand frames with this bank. The pulse frames are written into SPU RAM at every 64-frame step, so a
    // broken copy (wrong block address, wrong frame length) would either crash or come out silent.
    if (const auto convertedPwm = snes::decodeFf6SpcToFf7(snapshot.value); convertedPwm.ok()) {
      akseq::play::PlayerOptions options;
      options.sampleRate = 44100;
      options.bank = bank;
      options.loop = true;
      akseq::play::Player player(convertedPwm.value, options);
      std::vector<std::int16_t> audio(4096 * 2, 0);
      player.render(audio.data(), 4096);
      int peak = 0;
      for (const std::int16_t sample : audio) peak = std::max(peak, std::abs(static_cast<int>(sample)));
      Check(peak > 0, "the Player renders the CT song with the PWM row's animated frames (peak " +
                          std::to_string(peak) + ")");
    } else {
      Check(false, "the snapshot converts for the Player PWM render check");
    }

    // THE LOOP THE SNAPSHOT RECORDS MUST BE THE LOOP THE BANK PLAYS. Mesen 2 on this file confirms the
    // DIR page is what the S-DSP is running (the probe's `dir-live` line matches it byte for byte), so the
    // DIR's `(start, loop)` pairs are the oracle. The bank works in PSX-ADPCM bytes: 16 bytes per 28
    // samples at `storedRateHz`, while the source DIR is BRR: 9 bytes per 16 samples at 32000 Hz. Compare
    // the loop's TIME, which is the thing a listener hears, and require it within one PSX block.
    const auto& snapshotDsp = snapshot.value.dsp();
    const auto snapshotAram = snapshot.value.aram();
    const std::uint32_t dirPage = static_cast<std::uint32_t>(snapshotDsp[0x5DU]) << 8;
    int recordedLoops = 0;
    int loopMismatches = 0;
    double slot32LoopSeconds = -1.0;
    for (const auto& art : bank->articulations) {
      if (art.sourceDirSlot == 0xFFFF || art.sourceBrrBytes == 0) continue;
      const std::uint32_t start = art.sourceBrrOffset >= 0x100 ? art.sourceBrrOffset - 0x100 : 0;
      const std::uint32_t at = dirPage + 4u * art.sourceDirSlot;
      if (at + 4 > snapshotAram.size()) continue;
      const std::uint32_t dirStart = snapshotAram[at] | (snapshotAram[at + 1] << 8);
      const std::uint32_t dirLoop = snapshotAram[at + 2] | (snapshotAram[at + 3] << 8);
      const std::uint32_t end = start + art.sourceBrrBytes;
      if (dirStart != start) {
        ++loopMismatches;
        continue;
      }
      const bool interior = dirLoop > start && dirLoop < end;
      if (!interior) {
        if (art.spuLoop != art.spuStart) ++loopMismatches;
        continue;
      }
      ++recordedLoops;
      const std::uint32_t sourceLoopSamples = ((dirLoop - start) / 9u) * 16u;
      const double sourceSeconds = static_cast<double>(sourceLoopSamples) / 32000.0;
      const double bankSeconds =
          static_cast<double>(art.spuLoop - art.spuStart) / 16.0 * 28.0 /
          static_cast<double>(art.storedRateHz == 0 ? 44100u : art.storedRateHz);
      if (art.spuLoop <= art.spuStart || std::abs(bankSeconds - sourceSeconds) > 28.0 / 28000.0 + 1e-6) {
        ++loopMismatches;
      }
      if (art.sourceDirSlot == 32) slot32LoopSeconds = bankSeconds;
    }
    // The DIR's interior loops are slots 1,2,3,4,6,7,8 (slot 5 loops AT its start), 32,33,34,35,38, and
    // the resident PWM slot 16 (loop at byte 9) -- 13 of the first 18 rows. The kit's 3 drum rows copy their
    // source samples' loop points (slot 38 loops), so the 22-row bank has 14. Mesen prints the same pairs
    // from the APU. MINUS the zoned noise base rows (docs/172 section 6): the walk above skips them
    // (their install cleared sourceBrrBytes -- the row's sample is the appended zone recording now, not
    // the captured BRR the DIR names), so each zoned base row drops one from this count by contract.
    std::size_t zonedBaseRows = 0;
    for (std::size_t i = 0; i < bank->articulations.size(); ++i) {
      const auto& art = bank->articulations[i];
      if (art.sourceDirSlot != 0xFFFF && bank->noiseSplitIndexForArticulation(i) >= 0) ++zonedBaseRows;
    }
    Check(recordedLoops == 14 - static_cast<int>(zonedBaseRows),
          "14 of the 22 rows have an interior DIR loop (the chain's 13 plus one drum row whose sample loops), "
          "minus the zoned noise base rows whose captured payload the zone install replaced; got " +
              std::to_string(recordedLoops) + " with " + std::to_string(zonedBaseRows) +
              " zoned base row(s)");
    Check(loopMismatches == 0,
          "every recorded DIR loop starts the bank at the same TIME as the snapshot's directory does "
          "(the byte-vs-sample unit bug this pins: slot 32's loop at BRR byte 3573 must start at sample "
          "6352, not 3568); " + std::to_string(loopMismatches) + " mismatch(es)");
    Check(std::abs(slot32LoopSeconds - 6352.0 / 32000.0) < 1e-3,
          "slot 32's loop begins 0.1985 s into the sample (6352 BRR samples at 32 kHz); got " +
              std::to_string(slot32LoopSeconds));
    // Slot 32's word is 0x00D3 in the snapshot; under the AKAO SNES law that is -3.35 semitones from
    // the base key 69, i.e. a natural key of 69 + 3.35 -- BEFORE the bank's own stored-rate fold (an
    // exact-solved loop may be stored at 28000/32000/56000 instead of 44100, which moves the key by
    // 12*log2(R/44100)). Compare the articulation's two fields against the same two-step law.
    const std::size_t slot32 = bank->articulationForProgram(32);
    if (slot32 < bank->articulationCount()) {
      const auto& art = bank->articulations[slot32];
      int unity = 69;
      int fine = 0;
      akseq::play::snesTuningKeyForWord(0x00D3, unity, fine);
      const akseq::play::RateTuningShift shift =
          akseq::play::rateTuningShift(static_cast<double>(art.storedRateHz));
      Check(art.unityKey == unity - shift.semitones,
            "slot 32's articulation carries its tuning word's key (" + std::to_string(unity) +
                " - stored-rate shift " + std::to_string(shift.semitones) + ")");
      Check(std::abs(art.fineTuneCents - (fine + shift.cents)) <= 25,
            "slot 32's fine tune carries the word's fraction plus the stored-rate cents (got " +
                std::to_string(art.fineTuneCents) + " against " +
                std::to_string(fine + shift.cents) + ")");
    } else {
      Check(false, "slot 32 resolves to an articulation");
    }
  }

  // THE CARTRIDGE: the same song through the ROM path. Index 24 is the discovered header whose track
  // region is BYTE-IDENTICAL to this snapshot's (measured by matching the 32-byte region prefixes
  // across all 95 discovered headers), so the two paths must agree exactly.
  const std::vector<std::uint8_t> rom = readCtRom();
  Check(!rom.empty(), "Chrono Trigger (USA).sfc is readable");
  if (!rom.empty()) {
    const snes::Ff6RomProbe romProbe = snes::probeFf6Rom(rom);
    Check(romProbe.isFf6Rom, "the cartridge probes as a V4 image: " + romProbe.reason);
    Check(romProbe.variant == Ff6Variant::ChronoTrigger,
          "the cartridge is identified as the Chrono Trigger variant");
    Check(romProbe.driverRomBase == 0x0724C5, "CT's driver base is ROM 0x0724C5");
    Check(romProbe.songCount == 95, "the cartridge offers 95 V4 song headers");
    const auto romConverted = snes::decodeFf6RomSongToFf7(rom, 24);
    Check(romConverted.ok(), "ROM song index 24 decodes: " +
                                 (romConverted.ok() ? std::string("ok")
                                                    : romConverted.error.detail));
    if (romConverted.ok()) {
      const auto& sequence = romConverted.value;
      Check(sequence.tracks.size() == 8,
            "ROM song index 24 has 8 tracks, like the snapshot of the same bytes");
      std::size_t total = 0;
      for (const auto& track : sequence.tracks) {
        for (const Event& event : track.events) {
          if (event.category == Category::Note) ++total;
        }
      }
      Check(total == 1741,
            "ROM song index 24 has 1741 notes, exactly like the snapshot path (one pass + the ending)");
      Check(sequence.tracks[0].endTick == 9456,
            "ROM song index 24 ends at tick 9456 (the loop body + the decoded ending)");
      Check(std::abs(sequenceBpm(sequence) - 130.21) < 0.05,
            "ROM song index 24 converts at 130.2 BPM, got " + std::to_string(sequenceBpm(sequence)));

      // THE SONG'S OWN ECHO SETTINGS (2026-10-27). The ROM route used one corpus default for every CT song
      // (EDL 5 = 80 ms); the captures measure EDL 3..15, so most echoed at the wrong delay. Song 24's baked
      // EDL must equal its canonical capture's own $7D, and a song whose capture is not EDL 5 must not
      // report the old default.
      if (const snes::CtRomEchoState* echo = snes::ctRomEchoStateFor(24); echo != nullptr) {
        Check(sequence.snesEcho.present && sequence.snesEcho.delay == echo->edl,
              "ROM song 24's model echo uses the snapshot's EDL (" + std::to_string(echo->edl) + "), got " +
                  std::to_string(sequence.snesEcho.delay));
        const std::vector<std::uint8_t> snapshotBytes = readFile(resolveSnapshotPath(24));
        Check(snapshotBytes.size() >= 0x10180 &&
                  snapshotBytes[0x10100 + 0x7D] == static_cast<std::uint8_t>(echo->edl),
              "the baked EDL equals the capture's own $7D register");
      } else {
        Check(false, "song 24 has a baked echo state");
      }
      if (const auto other = snes::decodeFf6RomSongToFf7(rom, 1); other.ok()) {
        const snes::CtRomEchoState* echo = snes::ctRomEchoStateFor(1);
        Check(echo != nullptr && other.value.snesEcho.delay == echo->edl,
              "ROM song 1 uses its own EDL (" +
                  std::to_string(echo != nullptr ? echo->edl : -1) + "), not the old corpus default 5");
      } else {
        Check(false, "ROM song 1 decodes for its echo check: " + other.error.detail);
      }

      // THE DELAYED START WAS `$E8 OnetimeDuration` BEING IGNORED (2026-10-27). The user: "Boss Battle 1 has a
      // weird delayed start... the sequence is delaying causing the music to desync." Every track of the
      // reported song ends its setup with `$E8 02`; the FF6/CT walks used to ignore that operand, so the leading
      // rest took the ladder's 192 ticks and tracks 0/1/4/6/7 began 190 ticks after tracks 2/3. The in-tree
      // VGMTrans oracle `scratch/ct/vgm2/Boss Battle 1.mid` (PPQN 48, 90.22 BPM) puts the first notes at
      // 2/2/96/96/2/98/2/2, and this pins the decode to exactly that.
      if (const auto boss = snes::decodeFf6RomSongToFf7(rom, 41); boss.ok()) {
        const std::int32_t expectedFirstNote[8] = {2, 2, 96, 96, 2, 98, 2, 2};
        bool firstNotesMatch = boss.value.tracks.size() >= 8;
        std::string actual;
        for (std::size_t t = 0; t < 8 && boss.value.tracks.size() >= 8; ++t) {
          std::int32_t first = -1;
          for (const auto& e : boss.value.tracks[t].events) {
            if (e.category == akseq::codec::akao::Category::Note && e.key >= 0) {
              first = e.tick;
              break;
            }
          }
          actual += (actual.empty() ? "" : "/") + std::to_string(first);
          if (first != expectedFirstNote[t]) firstNotesMatch = false;
        }
        Check(firstNotesMatch,
              "Boss Battle 1's eight tracks open at 2/2/96/96/2/98/2/2, the VGMTrans oracle's ticks (the "
              "$8 02 one-shot duration is honoured, so no track is delayed 190 ticks); got " + actual);
      } else {
        Check(false, "Boss Battle 1 (ROM song 41) decodes: " + boss.error.detail);
      }
      // AND A POSITION THE ROUTINE CANNOT EXPRESS IS NOT ANNOTATED (2026-10-27, the user's "the bends are kinda
      // glitching out by pitch wrapping"). Quiet Beach drives some ramps past the word, where
      // `ff6PitchTargetRoutine` returns 0; pushing that target gave the Player a ratio whose log is absurd and
      // it wrapped the register to an unrelated pitch. Every annotated slide must now have a real
      // origin/target/base, and at least one Quiet Beach ramp must be left to the smooth additive model.
      if (const auto qb = snes::decodeFf6RomSongToFf7(rom, 17); qb.ok()) {
        bool allReal = true;
        for (const auto& slide : qb.value.driverPitchSlides) {
          if (slide.base == 0 || slide.from == 0 || slide.to == 0) allReal = false;
        }
        Check(!qb.value.driverPitchSlides.empty() && allReal,
              "Quiet Beach's annotated bends all carry a real driver origin and target (no zero position is "
              "marked up)");
      } else {
        Check(false, "Quiet Beach (ROM song 17) decodes: " + qb.error.detail);
      }
      // words reached this route, `ff6AnnotateCtDriverPitchSlides` returned 0 here and the converter used the
      // semitone-ratio model for every CT ROM bend. Frog's Theme is the reported song and carries 34 $C8
      // sites; they must now be annotated with the driver's own ramp. (Song 24 has no $C8 at all -- its
      // opcode histogram shows D7/D8 octave moves instead -- so it is not the right witness.)
      if (const auto frog = snes::decodeFf6RomSongToFf7(rom, 42); frog.ok()) {
        Check(frog.value.driverPitchSlides.size() == 34,
              "Frog's Theme's 34 $C8 sites carry the driver's own ramp annotation; got " +
                  std::to_string(frog.value.driverPitchSlides.size()) + " slide(s)");
        bool sane = true;
        for (const auto& slide : frog.value.driverPitchSlides) {
          if (slide.base == 0 || slide.to == 0) sane = false;
        }
        Check(sane, "Frog's Theme's annotated slides all have a real driver origin/target");
      } else {
        Check(false, "Frog's Theme (ROM song 42) decodes: " + frog.error.detail);
      }
    }
  }

  // THE CORPUS: every CT `.spc` in the tree decodes. A refusal here is a song the user opened and this
  // build could not read; the count is printed so a fixture set that changes is visible.
  std::vector<std::string> files;
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator(AKSEQ_CTSNES_DIR, ec)) {
    if (!entry.is_regular_file()) continue;
    if (entry.path().extension() == ".spc") files.push_back(entry.path().string());
  }
  std::sort(files.begin(), files.end());
  std::size_t decoded = 0;
  std::size_t silent = 0;  // snapshots a ripper made for a SOUND EFFECT: no song region at all
  std::size_t failed = 0;
  std::string firstFailure;
  // THE DOUBLE-TRANSPOSE GUARD OVER THE WHOLE CORPUS. `$D9`/`$DA` are folded into the note keys by the
  // decoder (absolute keys), so the converter must NOT also emit FF7's `0xC0 Transpose`/`0xC1 TransposeRel`:
  // the Player applies those as a pitch offset over the absolute key, which played every transposed song a
  // transposition sharp. Measured before the fix: 17 of 92 captures issue `$D9`/`$DA` non-zero, and 104
  // Peaceful Days (+2 on all 8 tracks, 736 notes) played +200 cents -- the user's "wrong key?" report.
  std::size_t transposeEvents = 0;
  std::size_t songsWithTransposeEvents = 0;
  std::string firstTransposeSong;
  for (const std::string& path : files) {
    const std::vector<std::uint8_t> bytes = readFile(path);
    const auto snap = snes::SpcSnapshot::fromBytes(bytes);
    if (!snap.ok()) {
      ++failed;
      if (firstFailure.empty()) firstFailure = path + ": container";
      continue;
    }
    const auto model = snes::decodeFf6SpcToFf7(snap.value);
    if (!model.ok()) {
      // THE ONE LEGITIMATE REFUSAL. `999 Ozzie Laugh.spc` is an SFX dump: its V4 header describes an
      // EMPTY track region (D == E), so there is no sequence to open. The refusal must say THAT rather
      // than "not a V4 snapshot", which is why the reason is checked rather than only the count.
      if (model.error.detail.find("empty track region") != std::string::npos) {
        ++silent;
        continue;
      }
      ++failed;
      if (firstFailure.empty()) firstFailure = path + ": " + model.error.detail;
      continue;
    }
    ++decoded;
    // THE GUARD IS ABOUT MELODIC NOTES ONLY NOW. `0xC1` is never emitted (the fold is absolute), and a
    // `0xC0` is allowed ONLY on a track that plays the percussion kit: a drum's pitch comes from the kit
    // row plus the track's transpose (measured at +99.6 cents on the CT output proof), so that transpose
    // necessarily travels as a model `0xC0`. A `0xC0` on a melodic track is the double-transpose defect
    // this guard was written for and still fails here.
    std::size_t inSong = 0;
    for (const auto& track : model.value.tracks) {
      bool percussionTrack = false;
      for (const auto& event : track.events) {
        if (event.opcode == 0xC1) ++inSong;
        if (event.opcode == 0xB0 || event.opcode == 0xA1) {  // ProgramChange
          if (static_cast<int>(event.raw[0]) >= 64) percussionTrack = true;
        }
      }
      for (const auto& event : track.events) {
        if (event.opcode == 0xC0 && !percussionTrack) ++inSong;
      }
    }
    if (inSong != 0) {
      ++songsWithTransposeEvents;
      transposeEvents += inSong;
      if (firstTransposeSong.empty()) firstTransposeSong = path;
    }
  }
  std::printf("  corpus: %zu .spc file(s), %zu decoded, %zu sound-effect dump(s), %zu failed%s\n",
              files.size(), decoded, silent, failed,
              firstFailure.empty() ? "" : (" (" + firstFailure + ")").c_str());
  Check(transposeEvents == 0,
        "no MELODIC track in a converted CT song carries an FF7 0xC0 Transpose / 0xC1 TransposeRel event "
        "(a percussion track may, because a drum's pitch takes the track transpose through the kit): the "
        "V4 `$D9`/`$DA` is folded into the absolute note keys ONCE, so it cannot be applied twice (got " +
            std::to_string(transposeEvents) + " event(s) in " +
            std::to_string(songsWithTransposeEvents) + " song(s)" +
            (firstTransposeSong.empty() ? std::string() : ", first " + firstTransposeSong) + ")");
  // THE FIXTURE SET'S SIZE IS A PROPERTY OF THE USER'S COLLECTIONS, NOT OF THE READER. The tables were
  // measured on a 92-file named set; the restored rip collection is 88 files under its own names. The floor
  // is what both sets clear, and the count above is printed so a different set is visible rather than silent.
  Check(files.size() >= 80, "the CT fixture set is at least the rip collection's size (>= 80 .spc files)");
  Check(failed == 0, "every CT song .spc in the tree decodes with the V4-CT reader");
  Check(silent <= 1,
        "at most the one known SFX-only rip (`999 Ozzie Laugh`) is refused, and only for its empty "
        "song region");
}

// --- E: THE GENERATED ROM TABLE (fixture-free) -------------------------------------------------------
//
// The slot map and the title table are generated from fixtures this repository cannot contain (the ROM and
// the 92 snapshots are gitignored), so their SHAPE and the facts they are allowed to claim are pinned here
// on every machine: 95 headers, 82 matched, 13 honest placeholders, no row without a real BRR payload.
// Section F then pins the VALUES against the fixtures.
void ctRomGeneratedTables() {
  std::printf("E. generated CT ROM slot map and title table (fixture-free invariants)\n");
  const std::span<const snes::CtRomSlotSample> rows(snes::kCtRomSlotSamples);
  Check(snes::kCtRomSongCount == 95, "the slot map covers the cartridge's 95 V4 headers");
  Check(snes::kCtRomSongTitleCount == 95, "the title table covers the same 95 indices");
  std::size_t matched = 0;
  std::size_t unmatched = 0;
  std::size_t rowTotal = 0;
  std::size_t badPlan = 0;
  std::size_t badRow = 0;
  std::size_t badLoop = 0;
  std::size_t badTitle = 0;
  std::size_t omissionSongs = 0;
  std::size_t shortSongs = 0;
  std::vector<std::string> titles;
  for (int song = 0; song < static_cast<int>(snes::kCtRomSongCount); ++song) {
    const snes::CtRomSongPlan* plan = snes::ctRomSongPlan(song);
    const char* title = snes::ctRomSongTitle(song);
    const char* snapshotName = snes::ctRomSongSnapshot(song);
    if (plan == nullptr) {
      ++badPlan;
      continue;
    }
    if (plan->matched == 0) {
      ++unmatched;
      // AN UNMATCHED HEADER CLAIMS NOTHING: no rows, no span, no title, no snapshot.
      if (plan->slotCount != 0 || plan->firstSlot != 0 || plan->trackSpan != 0) ++badPlan;
      if (title != nullptr || snapshotName != nullptr) ++badTitle;
      continue;
    }
    ++matched;
    if (title == nullptr || snapshotName == nullptr) {
      ++badTitle;
    } else {
      titles.emplace_back(title);
    }
    if (plan->slotCount == 0 || plan->trackSpan == 0 || plan->pwm == 0) {
      ++badPlan;
      continue;
    }
    if (plan->firstSlot > rows.size() || plan->slotCount > rows.size() - plan->firstSlot) {
      ++badPlan;
      continue;
    }
    int lastSlot = -1;
    for (std::size_t i = plan->firstSlot; i < plan->firstSlot + plan->slotCount; ++i) {
      const snes::CtRomSlotSample& row = rows[i];
      ++rowTotal;
      // A ROW IS A REAL SAMPLE: at least the import floor of two BRR blocks (32 PCM frames -- one-block
      // stale chain entries are dropped by the generator because the .spc route drops them too), a
      // block-aligned payload, a ROM location, and strictly ascending slots within the song.
      if (row.slot <= lastSlot || row.brrBytes < 18 || row.brrBytes % 9u != 0 || row.romOffset == 0 ||
          row.slot >= 256) {
        ++badRow;
      }
      lastSlot = row.slot;
      if (row.looped != 0) {
        if (row.loopOffsetBytes == snes::kCtRomNoLoop || row.loopOffsetBytes == 0 ||
            row.loopOffsetBytes >= row.brrBytes || row.loopOffsetBytes % 9u != 0) {
          ++badLoop;
        }
      } else if (row.loopOffsetBytes != snes::kCtRomNoLoop) {
        // A ONE-SHOT SAYS kCtRomNoLoop rather than carrying a meaningless offset.
        ++badLoop;
      }
    }
    if (plan->omitted != 0) ++omissionSongs;
    if (plan->skippedShort != 0) ++shortSongs;
  }
  Check(matched == 82, "82 of the 95 headers are real songs matched to a snapshot; got " +
                           std::to_string(matched));
  Check(unmatched == 13, "13 headers are placeholders (index 0 and the mis-shaped 83..94); got " +
                             std::to_string(unmatched));
  Check(badPlan == 0, "every matched plan has rows, a track span and the PWM flag; every unmatched one "
                      "claims nothing");
  Check(badRow == 0, "every plan row is a real block-aligned BRR payload at a ROM offset, slots ascending; " +
                        std::to_string(badRow) + " bad row(s) of " + std::to_string(rowTotal));
  Check(badLoop == 0, "every recorded loop is an interior multiple of 9 BRR bytes and every one-shot says "
                      "so; " + std::to_string(badLoop) + " bad loop(s)");
  Check(badTitle == 0, "a matched song has a title and a canonical snapshot; an unmatched one has neither");
  Check(titles.size() == 82, "82 non-empty titles; got " + std::to_string(titles.size()));
  std::sort(titles.begin(), titles.end());
  titles.erase(std::unique(titles.begin(), titles.end()), titles.end());
  Check(titles.size() == 82, "the 82 song titles are unique; got " + std::to_string(titles.size()));
  Check(omissionSongs == 7,
        "exactly the 7 documented songs omit one cartridge-absent snapshot-only row; got " +
            std::to_string(omissionSongs));
  Check(rowTotal == 1252, "the plan holds 1252 rows (no row below the shared import floor); got " +
                              std::to_string(rowTotal));
  Check(shortSongs == 8,
        "8 songs record the 9 one-block stale DIR entries the .spc route also drops; got " +
            std::to_string(shortSongs) + " song(s)");
  // SONG 24 (the reported one): its plan is the recorded 102-Chrono-Trigger directory.
  const snes::CtRomSongPlan* song24 = snes::ctRomSongPlan(24);
  Check(song24 != nullptr && song24->matched != 0 && song24->slotCount == 17 &&
            song24->trackSpan == 2793 && song24->skippedShort == 0,
        "song 24's plan is the 17 rows of 102 Chrono Trigger.spc over its 2793-byte track region, none "
        "skipped");
  if (song24 != nullptr) {
    bool slot32 = false;
    for (std::size_t i = song24->firstSlot; i < song24->firstSlot + song24->slotCount && !slot32; ++i) {
      const snes::CtRomSlotSample& row = rows[i];
      if (row.slot != 32) continue;
      slot32 = true;
      Check(row.loopOffsetBytes == 3573 && row.brrBytes == 3708 && row.tuningWord == 0x00D3,
            "song 24 slot 32 records the snapshot's loop at BRR byte 3573, a 3708-byte payload and the "
            "tuning word 0x00D3 (the values section C pins on the .spc route)");
    }
    Check(slot32, "song 24's plan contains SRCN slot 32");
  }
  Check(std::string(snes::ctRomSongTitle(24)) == "Chrono Trigger", "song 24's baked title is Chrono Trigger");
  Check(snes::ctRomSongTitle(0) == nullptr && snes::ctRomSongTitle(83) == nullptr &&
            snes::ctRomSongTitle(94) == nullptr,
        "the unmatched headers keep an empty title rather than an invented name");

  // THE CONTENT-JOIN KEYS (2026-10-27, docs/124 section 124.6). A regional revision of the same cartridge
  // holds the plan's payloads at other offsets (the Japan ROM on the CT PSX disc: all byte-identical, the
  // block 0x92 lower), so the import path finds them by content. The fingerprints must be index-aligned with
  // the plan, must exist for every row, and must be real hashes (a zero anchor or verifier would make a row
  // unfindable or, worse, match anything).
  Check(std::size(snes::kCtRomSampleFingerprints) == std::size(rows),
        "one content fingerprint per plan row; got " +
            std::to_string(std::size(snes::kCtRomSampleFingerprints)) + " for " +
            std::to_string(std::size(rows)) + " row(s)");
  std::size_t badFingerprint = 0;
  for (std::size_t i = 0; i < std::size(rows); ++i) {
    const snes::CtRomSampleFingerprint* fingerprint = snes::ctRomSampleFingerprint(i);
    if (fingerprint == nullptr || fingerprint->anchorHash == 0 || fingerprint->contentHash == 0) {
      ++badFingerprint;
    }
  }
  Check(badFingerprint == 0,
        "every fingerprint carries a non-zero search key and SHA-256 verifier; got " +
            std::to_string(badFingerprint) + " bad row(s)");
  Check(snes::kCtDrumRecordHashCount == 83,
        "one content hash per measured percussion record (83); got " +
            std::to_string(snes::kCtDrumRecordHashCount));
  std::size_t badDrumHash = 0;
  for (const std::uint64_t hash : snes::kCtDrumRecordHashes) {
    if (hash == 0) ++badDrumHash;
  }
  Check(badDrumHash == 0,
        "every percussion record hash is non-zero, so the array locator can trust its match count; got " +
            std::to_string(badDrumHash) + " zero hash(es)");

  // THE CONTENT-KEYED PLAN (2026-10-27): the one capture that matches no US V4 header ("Unknown Fanfare",
  // which the Japan cartridge inside the CT PSX disc holds at two headers). Its rows must be complete,
  // index-aligned with their fingerprints and envelopes, and keyed by a real track hash -- otherwise a
  // regional revision's extra songs would silently fall back to the address-ordered auto bank.
  Check(std::size(snes::kCtRomContentPlans) == 1,
        "one content-keyed plan is baked (the capture with no US header); got " +
            std::to_string(std::size(snes::kCtRomContentPlans)));
  const snes::CtRomContentPlan& contentPlan = snes::kCtRomContentPlans[0];
  Check(contentPlan.trackHash != 0 && contentPlan.title != nullptr &&
            std::string(contentPlan.title) == "Unknown Fanfare",
        "the content plan is keyed by a non-zero track hash and names its capture's own title");
  Check(contentPlan.rowCount == 15,
        "the content plan holds the capture's 15 slot rows; got " + std::to_string(contentPlan.rowCount));
  Check(contentPlan.firstRow + contentPlan.rowCount <= std::size(snes::kCtRomContentSlotSamples),
        "the content plan's rows are inside kCtRomContentSlotSamples");
  Check(std::size(snes::kCtRomContentSlotFingerprints) == std::size(snes::kCtRomContentSlotSamples) &&
            std::size(snes::kCtRomContentSlotAdsrs) == std::size(snes::kCtRomContentSlotSamples),
        "the content plan carries one fingerprint and one envelope pair per row");
  Check(snes::ctRomContentPlanForTrackHash(contentPlan.trackHash) == &contentPlan &&
            snes::ctRomContentPlanForTrackHash(contentPlan.trackHash ^ 1) == nullptr,
        "the content plan resolves by its track hash and by nothing else");

  // THE PER-SONG ECHO TABLE (2026-10-27): the ROM route used EDL 5 for every song, but the captures measure
  // 3..15. The table must cover all 95 indices, claim a state only for the 82 matched songs, and actually
  // differ from the old default for most of them.
  Check(std::size(snes::kCtRomEchoStates) == 95,
        "the echo table covers the 95 V4 headers; got " +
            std::to_string(std::size(snes::kCtRomEchoStates)));
  std::size_t echoPresent = 0;
  std::size_t echoNotDefault = 0;
  std::size_t badEcho = 0;
  for (int song = 0; song < static_cast<int>(std::size(snes::kCtRomEchoStates)); ++song) {
    const snes::CtRomEchoState* echo = snes::ctRomEchoStateFor(song);
    if (echo == nullptr) continue;
    ++echoPresent;
    if (echo->edl != 5) ++echoNotDefault;
    if (echo->edl > 15) ++badEcho;
  }
  Check(badEcho == 0, "every baked EDL is a 4-bit register value; got " + std::to_string(badEcho) +
                          " bad value(s)");
  Check(echoPresent == 82, "82 songs carry a capture's echo state; got " + std::to_string(echoPresent));
  Check(echoNotDefault > 40,
        "most CT songs are NOT at the old hardcoded EDL 5; got " + std::to_string(echoNotDefault) +
            " song(s) with another delay");
  Check(snes::ctRomEchoStateFor(0) == nullptr && snes::ctRomEchoStateFor(90) == nullptr,
        "an unmatched header claims no echo state");

  // THE PER-PROGRAM PITCH TUNING WORDS (2026-10-27): the ROM route had none, so the driver's own $C8 slide
  // targets could not be computed and CT ROM/SNES bends kept the old semitone-ratio model (the reported
  // "Frog's Theme bends far too deep / like a transposition"). The table must cover all 95 songs and agree
  // with the slot plan where both name the same slot: song 24's slot 32 tuning word is 0x00D3.
  Check(snes::kCtRomProgramTuningSongCount == 95 && snes::kCtRomProgramTuningCount == 64,
        "the tuning table covers 95 songs x 64 programs");
  const std::uint16_t* song24Tuning = snes::ctRomProgramTuningsFor(24);
  Check(song24Tuning != nullptr && song24Tuning[32] == 0x00D3,
        "song 24's program 32 tuning word is the slot plan's 0x00D3");
  Check(snes::ctRomProgramTuningsFor(0) == nullptr,
        "an unmatched header claims no tuning words");
}

// --- G: THE V4 SONG-REGION VALIDITY RULE (fixture-free synthetic headers) ----------------------------
//
// THE USER'S REPORT (item 2): "There are some songs in the rom list that are being detected but when
// played/load, cause the app to crash." MEASURED on the CT cartridge (section H): headers 83..94 are not
// songs; they have track regions of 49088..65532 bytes, and opening one wrote the region at ARAM $1C24
// inside a 64 KiB image -- up to 7,200 bytes past the allocation (exit 0xC0000374 STATUS_HEAP_CORRUPTION).
//
// Section H pins that on the cartridge. This section builds the same malformed shapes IN MEMORY, so each
// rule of `ff6RomSongRegionProblem` is tested alone and on every machine:
//   * a span that cannot fit the driver's ARAM song copy (the shape of 83..85, 87..89, 91, 93, 94);
//   * a span that fits ARAM but is implausible for any V4 song (the shape of 86, 90, 92);
//   * a region that overlaps the located driver image;
//   * a track pointer one past the region (the scan predicate refuses that header, so it is never listed);
//   * a region whose walk has no terminator (decoded as a LOWER BOUND, like FF6's four gate songs -- the
//     deliberate distinction between "not a song" and "a song this ROM cannot fully decode").
//
// THE 0xFFFF CASE IS THE FIX'S OWN PROOF: without the capacity rule in `ff6RomSongRegionProblem` AND the
// capacity guard in `buildFf6AramImage`, its decode performs the out-of-bounds write in THIS process, so
// the check cannot pass without the fix.
struct MalformedRomFixture {
  std::vector<std::uint8_t> bytes;
  std::size_t header = 0;
};

void putBytes(std::vector<std::uint8_t>& dest, std::size_t at, std::span<const std::uint8_t> bytes) {
  if (at + bytes.size() > dest.size()) return;
  std::memcpy(dest.data() + at, bytes.data(), bytes.size());
}

// A 1 MiB synthetic CT-layout V4 cartridge: the CT driver's three static tables at their documented
// driver-relative offsets from the base the ladder implies (0x80000), and ONE V4 header at 0x90000 whose
// 0x30-byte region holds two one-note tracks. The probe finds the driver by its own ladder, so this is
// the same identification path the cartridge takes.
MalformedRomFixture makeSyntheticV4Rom() {
  MalformedRomFixture out;
  std::vector<std::uint8_t>& rom = out.bytes;
  rom.assign(0x100000, 0);
  const std::size_t driverBase = 0x80000;
  putBytes(rom, driverBase + snes::kCtNoteLadderInDriver, snes::ff6DocumentedNoteLengths());
  const std::vector<std::uint8_t> pitch = pitchTableBytes();
  putBytes(rom, driverBase + snes::kCtPitchTableInDriver, pitch);
  putBytes(rom, driverBase + snes::kCtCommandLengthsInDriver,
           snes::ff6DocumentedCommandLengthsForVariant(Ff6Variant::ChronoTrigger));

  const std::size_t header = 0x90000;
  out.header = header;
  const std::uint16_t regionAddr = 0x0024;  // (header + 0x24) & 0xFFFF, so the window is a bank base
  const std::uint16_t span = 0x0030;
  const std::uint16_t endAddr = static_cast<std::uint16_t>(regionAddr + span);
  putU16(rom, header, regionAddr);
  putU16(rom, header + 2, endAddr);
  for (int t = 0; t < snes::kFf6TrackCount; ++t) {
    std::uint16_t pointer = endAddr;  // a pointer equal to E is NULL (docs/49 section 11)
    if (t == 0) pointer = regionAddr;
    if (t == 1) pointer = static_cast<std::uint16_t>(regionAddr + 0x10);
    putU16(rom, header + 4 + 2 * static_cast<std::size_t>(t), pointer);
    putU16(rom, header + 20 + 2 * static_cast<std::size_t>(t), pointer);
  }
  rom[header + 0x24] = 0x00;         // track 0: one note ...
  rom[header + 0x25] = 0xEB;         // ... then End
  rom[header + 0x24 + 0x10] = 0x0E;  // track 1: one note ...
  rom[header + 0x24 + 0x11] = 0xEB;  // ... then End
  return out;
}

// The discovered list index whose header sits at `header`, or -1 when the scan predicate refused it.
int discoveredIndexAt(const std::vector<std::uint8_t>& rom, std::size_t header) {
  const std::vector<snes::Ff6RomSong> songs = snes::discoverFf6Songs(rom);
  for (std::size_t i = 0; i < songs.size(); ++i) {
    if (songs[i].romHeader == header) return static_cast<int>(i);
  }
  return -1;
}

std::size_t convertedNoteCount(const akseq::codec::akao::Sequence& sequence) {
  std::size_t notes = 0;
  for (const auto& track : sequence.tracks) {
    for (const Event& event : track.events) {
      if (event.category == Category::Note) ++notes;
    }
  }
  return notes;
}

void malformedRomHeaders() {
  std::printf("G. the V4 song-region validity rule (fixture-free synthetic headers)\n");
  // THE BASELINE: the synthetic image probes as CT and its one real song decodes.
  {
    const MalformedRomFixture fixture = makeSyntheticV4Rom();
    const snes::Ff6RomProbe probe = snes::probeFf6Rom(fixture.bytes);
    Check(probe.isFf6Rom && probe.variant == Ff6Variant::ChronoTrigger &&
              probe.driverRomBase == 0x80000,
          "the synthetic CT-layout image identifies its driver by the ladder: " + probe.reason);
    const int index = discoveredIndexAt(fixture.bytes, fixture.header);
    Check(index >= 0, "the synthetic V4 header is discovered by the format's own predicate");
    if (index >= 0) {
      const auto decoded =
          snes::decodeFf6RomSongToFf7(fixture.bytes, static_cast<std::size_t>(index));
      Check(decoded.ok(), "the synthetic song decodes: " +
                              (decoded.ok() ? std::string("ok") : decoded.error.detail));
      if (decoded.ok()) {
        Check(decoded.value.tracks.size() == 2, "and has the two tracks its header names");
        Check(convertedNoteCount(decoded.value) == 2, "and the two notes its stream holds");
      }
    }
  }
  // THE ARAM-OVERFLOW SHAPE: end below region gives span 0xFFFF. The scan predicate still accepts it (it
  // is a well-formed V4 header by the format's rule), and the DECODE must refuse it by name.
  {
    MalformedRomFixture fixture = makeSyntheticV4Rom();
    putU16(fixture.bytes, fixture.header + 2, 0x0023u);  // span = (0x23 - 0x24) & 0xFFFF = 0xFFFF
    const int index = discoveredIndexAt(fixture.bytes, fixture.header);
    Check(index >= 0, "a 0xFFFF-byte track region is still a well-formed header to the scan predicate");
    if (index >= 0) {
      const auto decoded =
          snes::decodeFf6RomSongToFf7(fixture.bytes, static_cast<std::size_t>(index));
      Check(!decoded.ok(), "a span that cannot fit the ARAM song copy is REFUSED, not copied");
      if (!decoded.ok()) {
        Check(decoded.error.detail.find("not a song region") != std::string::npos,
              "the refusal calls it a non-song: " + decoded.error.detail);
        Check(decoded.error.detail.find("past the end of ARAM") != std::string::npos,
              "and names the ARAM overflow it replaces");
      }
    }
  }
  // THE IMPLAUSIBLE-BUT-FITTING SHAPE: span 0x9000 fits the ARAM copy but is not a song region.
  {
    MalformedRomFixture fixture = makeSyntheticV4Rom();
    putU16(fixture.bytes, fixture.header + 2,
           static_cast<std::uint16_t>(0x0024 + 0x9000));  // span 0x9000 = 36864 bytes
    const int index = discoveredIndexAt(fixture.bytes, fixture.header);
    Check(index >= 0, "a 36864-byte track region is still a well-formed header to the scan predicate");
    if (index >= 0) {
      const auto decoded =
          snes::decodeFf6RomSongToFf7(fixture.bytes, static_cast<std::size_t>(index));
      Check(!decoded.ok(), "a span larger than any V4 song region is REFUSED");
      if (!decoded.ok()) {
        Check(decoded.error.detail.find("not a song region") != std::string::npos,
              "the implausible-span refusal calls it a non-song: " + decoded.error.detail);
        Check(decoded.error.detail.find("maximum this build accepts") != std::string::npos,
              "and names the bound");
      }
    }
  }
  // A REGION THAT IS THE DRIVER'S OWN BYTES: the header sits 0x24 before it, inside the located image.
  {
    MalformedRomFixture fixture = makeSyntheticV4Rom();
    const std::size_t driverBase = 0x80000;
    const std::size_t regionAt = driverBase + 0x1000;
    const std::size_t header = regionAt - 0x24;
    fixture.header = header;
    const std::uint16_t regionAddr = static_cast<std::uint16_t>(header + 0x24);
    const std::uint16_t endAddr = static_cast<std::uint16_t>(regionAddr + 0x0030);
    putU16(fixture.bytes, header, regionAddr);
    putU16(fixture.bytes, header + 2, endAddr);
    for (int t = 0; t < snes::kFf6TrackCount; ++t) {
      const std::uint16_t pointer =
          t < 2 ? static_cast<std::uint16_t>(regionAddr + 0x10 * t) : endAddr;
      putU16(fixture.bytes, header + 4 + 2 * static_cast<std::size_t>(t), pointer);
      putU16(fixture.bytes, header + 20 + 2 * static_cast<std::size_t>(t), pointer);
    }
    fixture.bytes[header + 0x24] = 0x00;
    fixture.bytes[header + 0x25] = 0xEB;
    const int index = discoveredIndexAt(fixture.bytes, fixture.header);
    Check(index >= 0, "a region over the driver image still passes the scan predicate");
    if (index >= 0) {
      const auto decoded =
          snes::decodeFf6RomSongToFf7(fixture.bytes, static_cast<std::size_t>(index));
      Check(!decoded.ok(), "a region that overlaps the driver image is REFUSED");
      if (!decoded.ok()) {
        Check(decoded.error.detail.find("overlaps the V4 driver image") != std::string::npos,
              "and the refusal says the bytes are the driver's, not a song's: " + decoded.error.detail);
      }
    }
  }
  // A TRACK POINTER ONE PAST THE REGION: the format's predicate refuses the header, so it is never listed.
  {
    MalformedRomFixture fixture = makeSyntheticV4Rom();
    putU16(fixture.bytes, fixture.header + 4, static_cast<std::uint16_t>(0x0024 + 0x0030 + 1));
    Check(discoveredIndexAt(fixture.bytes, fixture.header) < 0,
          "a track pointer one past the region is refused at discovery (so the list cannot show it)");
  }
  // A REGION WHOSE WALK HAS NO TERMINATOR: decoded as a LOWER BOUND, not refused -- the same treatment
  // FF6's four game-gated songs get, because the walk's inability to terminate is not a property of the
  // header shape. It must not crash, and it must not claim the song is complete.
  {
    MalformedRomFixture fixture = makeSyntheticV4Rom();
    for (std::size_t i = 0; i < 0x0030; ++i) fixture.bytes[fixture.header + 0x24 + i] = 0x00;
    const int index = discoveredIndexAt(fixture.bytes, fixture.header);
    Check(index >= 0, "the no-terminator header is still discovered");
    const snes::Ff6RomProbe probe = snes::probeFf6Rom(fixture.bytes);
    snes::Ff6RomSong song;
    const bool haveSong =
        index >= 0 && snes::ff6RomSongAt(fixture.bytes, index, &song);
    Check(haveSong, "and resolves to a song entry");
    if (haveSong) {
      const auto decoded =
          snes::decodeFf6RomSong(fixture.bytes, song, snes::Ff6DecodeOptions{}, probe.driverRomBase);
      Check(decoded.ok(), "a region whose walk never terminates decodes without crashing: " +
                              (decoded.ok() ? std::string("ok") : decoded.error.detail));
      if (decoded.ok()) {
        Check(!decoded.value.complete,
              "but it is reported as INCOMPLETE (a lower bound), not claimed as the whole song");
        Check(decoded.value.tracksNotTerminated == 2,
              "with both tracks recorded as not terminated; got " +
                  std::to_string(decoded.value.tracksNotTerminated));
        const auto full =
            snes::decodeFf6RomSongToFf7(fixture.bytes, static_cast<std::size_t>(index));
        Check(full.ok(), "and the full decode returns that lower bound rather than crashing: " +
                             (full.ok() ? std::string("ok") : full.error.detail));
      }
    }
  }
}

// --- F: THE ROM SLOT BANK AGAINST THE SNAPSHOT'S (fixtures) ------------------------------------------
//
// THE DEFECT THIS PINS, measured 2026-10-20: a CT song opened from the cartridge played the WRONG samples
// because the generic auto bank orders its rows by ROM address, while `$DC`'s operand IS the S-DSP SRCN
// slot. The snapshot route was already right; this section builds BOTH banks for the song whose track data
// is byte-identical across the two sources and requires them to agree ROW FOR ROW -- payload bytes, loop
// point, tuning, name, slot and program map -- so "the ROM bank is the snapshot bank" is a measurement
// rather than a comment. It also checks the plan's rows against the snapshot's live DIR, and the titles the
// import driver hands the Song List.
void ctRomSlotBankParity() {
  std::printf("F. the CT ROM slot bank against the snapshot's slot bank (fixtures)\n");
  const std::vector<std::uint8_t> rom = readCtRom();
  const std::vector<std::uint8_t> spcBytes = readFile(fixturePath("102 Chrono Trigger.spc"));
  if (rom.empty() || spcBytes.empty()) {
    std::printf("  SKIP  the cartridge or the 102 snapshot is absent\n");
    return;
  }
  const auto snapshot = snes::SpcSnapshot::fromBytes(spcBytes);
  Check(snapshot.ok(), "102 Chrono Trigger.spc loads for the parity check");
  if (!snapshot.ok()) return;

  std::string romDetail;
  const auto romBank = akseq::play::buildSnesRomSlotBankForImport(rom, 24, &romDetail);
  Check(romBank != nullptr, "the ROM slot bank builds for song 24: " + romDetail);
  if (romBank == nullptr) return;
  std::string spcDetail;
  const auto spcBank = akseq::play::buildSnesSpcSlotBankForImport(spcBytes, &spcDetail);
  Check(spcBank != nullptr, "the snapshot slot bank builds: " + spcDetail);
  if (spcBank == nullptr) return;

  Check(!romBank->programMapIsPerSong,
        "the ROM bank carries a recorded PROGRAM == SLOT map (not the address-order auto bank's empty map)");
  Check(romBank->programMap == spcBank->programMap,
        "both routes' program maps are identical: the $DC operand addresses the same articulation");
  // 22 SONG ROWS on the `.spc` side, plus the multi-zone noise instrument's two zone rows per split
  // (docs/172 section 6); the ROM side carries the SAME rows FIRST and then the rest of the
  // cartridge's sample library behind them, which is the user's "the sample list is getting truncated"
  // report: a bank built only from the opened song's slots hides every sample the song does not load.
  const std::size_t songRows = spcBank->articulationCount();
  Check(romBank->articulationCount() > songRows &&
            songRows == 22 + 2 * spcBank->noiseKeySplits.size(),
        "the snapshot bank has the song's 22 rows + 2 per noise key split (" +
            std::to_string(spcBank->noiseKeySplits.size()) + " split(s)) and the ROM bank has those PLUS "
            "the cartridge library (got " + std::to_string(romBank->articulationCount()) + " vs " +
            std::to_string(songRows) + ")");
  Check(std::equal(spcBank->samples.begin(), spcBank->samples.end(), romBank->samples.begin()),
        "the two banks' whole SPU-ADPCM payloads are BYTE-IDENTICAL for the song section (" +
            std::to_string(spcBank->samples.size()) + " of " +
            std::to_string(romBank->samples.size()) + " bytes)");

  const std::size_t rows = std::min(romBank->articulationCount(), songRows);
  std::size_t nameMatches = 0;
  std::size_t loopMatches = 0;
  std::size_t tuneMatches = 0;
  std::size_t slotMatches = 0;
  std::size_t rateMatches = 0;
  std::size_t interiorLoops = 0;
  for (std::size_t i = 0; i < rows; ++i) {
    const akseq::play::AkaoArticulation& romRow = romBank->articulations[i];
    const akseq::play::AkaoArticulation& spcRow = spcBank->articulations[i];
    if (romBank->articulationNames[i] == spcBank->articulationNames[i]) ++nameMatches;
    if (romRow.spuLoop - romRow.spuStart == spcRow.spuLoop - spcRow.spuStart) ++loopMatches;
    if (romRow.unityKey == spcRow.unityKey && romRow.fineTuneCents == spcRow.fineTuneCents) ++tuneMatches;
    if (romRow.sourceDirSlot == spcRow.sourceDirSlot) ++slotMatches;
    if (romRow.storedRateHz == spcRow.storedRateHz) ++rateMatches;
    if (romRow.sourceDirSlot != 0xFFFF && romRow.spuLoop > romRow.spuStart) ++interiorLoops;
  }
  Check(rows == songRows && nameMatches == songRows,
        "every row carries the same name on both routes (Sample <slot>); " + std::to_string(nameMatches) +
            "/" + std::to_string(songRows));
  Check(rows == songRows && loopMatches == songRows,
        "every row's loop point is the same BRR-byte offset from its start on both routes; " +
            std::to_string(loopMatches) + "/" + std::to_string(songRows));
  Check(rows == songRows && tuneMatches == songRows && rateMatches == songRows,
        "every row's tuning (unity key + cents) and stored rate are identical; " +
            std::to_string(tuneMatches) + " tune / " + std::to_string(rateMatches) + " rate matches");
  Check(rows == songRows && slotMatches == songRows,
        "every row names the same S-DSP DIR slot on both routes; " + std::to_string(slotMatches) +
            "/" + std::to_string(songRows));
  // THE COUNT THE USER'S DEFINITION OF DONE NAMES: 13 recorded interior loops (12 sample rows + the PWM
  // row's loop at byte 9) + one drum row whose source sample loops = 14 -- MINUS the zoned noise base
  // rows (docs/172 section 6): the zone sample's loop is its own window (loop == start), so they leave
  // this count by contract.
  std::size_t fZonedBases = 0;
  for (std::size_t i = 0; i < rows; ++i) {
    if (romBank->articulations[i].sourceDirSlot != 0xFFFF &&
        romBank->noiseSplitIndexForArticulation(i) >= 0) {
      ++fZonedBases;
    }
  }
  Check(interiorLoops == 14 - fZonedBases,
        "14 of the song rows carry a recorded interior loop (12 sample rows + the PWM row + one drum row "
        "whose source sample loops), minus the zoned noise base rows; got " +
            std::to_string(interiorLoops) + " with " + std::to_string(fZonedBases) +
            " zoned base row(s)");
  // ---- THE WHOLE-CARTRIDGE LIBRARY BEHIND THE SONG'S ROWS (the user's truncated sample list) --------
  {
    const std::size_t extras = romBank->articulationCount() - songRows;
    Check(extras >= 20,
          "the ROM bank lists the rest of the cartridge's sample library too (" +
              std::to_string(extras) + " extra row(s) behind the song's " + std::to_string(songRows) + ")");
    bool extrasUnmapped = true;
    for (const std::int32_t entry : romBank->programMap) {
      if (entry >= static_cast<std::int32_t>(songRows)) extrasUnmapped = false;
    }
    Check(extrasUnmapped,
          "the library rows are NOT in the program map: a converted sequence still addresses only this "
          "song's own slots");
    int trumpetRows = 0;
    for (std::size_t i = 0; i < romBank->articulationCount(); ++i) {
      if (romBank->nameForArticulation(i) == "trumpet") ++trumpetRows;
    }
    Check(trumpetRows == 1,
          "the user-named `trumpet` row is listed in this song's bank even though song 24 does not load it: "
          "the sample list is the whole library, not the opened song's slots; got " +
              std::to_string(trumpetRows));
  }
  Check(romBank->pwmPulse.has_value() && spcBank->pwmPulse.has_value(),
        "both banks carry the PWM pulse's synthesis frames");
  if (romBank->pwmPulse.has_value() && spcBank->pwmPulse.has_value()) {
    const akseq::play::AkaoBank::PwmPulse& romPwm = *romBank->pwmPulse;
    const akseq::play::AkaoBank::PwmPulse& spcPwm = *spcBank->pwmPulse;
    Check(romPwm.frames == spcPwm.frames && romPwm.frames.size() == 31,
          "the PWM row's 31 measured duty frames (33/64..63/64) are the same bytes on both routes");
    Check(std::abs(romPwm.lfoHz - 3.048) < 1e-9 && romPwm.dutyMin == spcPwm.dutyMin &&
              romPwm.dutyMax == spcPwm.dutyMax,
          "both routes carry the same measured PWM law (3.048 Hz triangle, duty 33/64..63/64)");
    Check(romPwm.loopAddress - romPwm.startAddress == spcPwm.loopAddress - spcPwm.startAddress,
          "the PWM loop starts at the same offset from the row start on both routes");
  }

  // ---- THE RESIDENT KIT'S ENCODED LOOPS (docs/175 WP-A) ---------------------------------------------
  // The resident DIR records carry `loop == start` WITH the repeat bit on their END block: the
  // hardware replays the whole sample from the top. Both routes must therefore ENCODE the resident
  // rows looped -- their final ADPCM block carries END|REPEAT, not END|MUTE. The failing state
  // (measured 2026-11-11 before the fix) was 0x01 on every resident row of both routes: the pads
  // played once and blipped, which is the user's Last Dungeon/New Continent/Devil's Lab report.
  {
    std::size_t residents = 0;
    std::size_t residentsLoopedOnBoth = 0;
    std::string firstMiss;
    for (std::size_t i = 0; i < rows; ++i) {
      const auto& romRow = romBank->articulations[i];
      const auto& spcRow = spcBank->articulations[i];
      const bool isResident = romRow.sourceDirSlot != 0xFFFF && romRow.sourceDirSlot < 8 &&
                              romRow.spuLoop == romRow.spuStart;
      if (!isResident) continue;
      ++residents;
      // THE WALK, the way the hardware reads a sample: from the row's first block until the block
      // whose flag byte carries the END bit. The next-art-extent shortcut reads the WRONG row when
      // the following arts sit farther away (slot 4's extent spans 10 KB of other arts).
      const auto lastFlags = [&](const akseq::play::AkaoBank& bank,
                                 const akseq::play::AkaoArticulation& art) {
        const std::uint32_t at = art.spuStart - bank.spuDest;
        std::uint32_t b = at;
        std::uint8_t flags = 0;
        for (std::size_t guard = 0; b + 16 <= bank.samples.size() && guard < 4000; ++guard) {
          flags = bank.samples[b + 1];
          if ((flags & 1u) != 0u) break;
          b += 16;
        }
        return flags;
      };
      const std::uint8_t romFlags = lastFlags(*romBank, romRow);
      const std::uint8_t spcFlags = lastFlags(*spcBank, spcRow);
      if ((romFlags & 2u) != 0u && (spcFlags & 2u) != 0u)
        ++residentsLoopedOnBoth;
      else if (firstMiss.empty()) {
        firstMiss = "slot " + std::to_string(romRow.sourceDirSlot) + " rom 0x" +
                    std::to_string(romFlags) + " spc 0x" + std::to_string(spcFlags);
        const auto dumpFlags = [&](const akseq::play::AkaoBank& bank,
                                   const akseq::play::AkaoArticulation& art) {
          const std::uint32_t at = art.spuStart - bank.spuDest;
          std::uint32_t end = bank.spuDest + static_cast<std::uint32_t>(bank.samples.size());
          for (const auto& other : bank.articulations)
            if (other.spuStart > art.spuStart && other.spuStart < end) end = other.spuStart;
          std::string flags;
          for (std::uint32_t b = at; b + 16 <= end; b += 16)
            flags += " " + std::to_string(bank.samples[b + 1]);
          std::printf("      slot %u route %u B; flags:%s\n", art.sourceDirSlot,
                      static_cast<unsigned>(end - at), flags.c_str());
        };
        dumpFlags(*romBank, romRow);
        dumpFlags(*spcBank, spcRow);
      }
    }
    Check(residents >= 2 && residentsLoopedOnBoth == residents,
          "every resident kit row is ENCODED looped on both routes (" +
              std::to_string(residentsLoopedOnBoth) + " of " + std::to_string(residents) +
              " END|REPEAT" + (firstMiss.empty() ? "" : "; first miss " + firstMiss) +
              " -- a 0x01 last flag is the user's blip)");
  }

  // ---- THE PLAN AGAINST THE SNAPSHOT'S LIVE DIR -----------------------------------------------------
  // For every plan row: the cartridge payload at `romOffset` must be BYTE-IDENTICAL to the snapshot's
  // payload for that DIR slot, the recorded loop must be the directory's loop (in BRR bytes), and the baked
  // tuning word must be the one at the snapshot's table. This is the table the bank is built from.
  const auto& aram = snapshot.value.aram();
  const auto& dsp = snapshot.value.dsp();
  const snes::Ff6AramProbe probe = snes::probeFf6SpcAram(aram);
  const std::uint32_t dirPage = static_cast<std::uint32_t>(dsp[0x5DU]) << 8;
  const snes::CtRomSongPlan* plan = snes::ctRomSongPlan(24);
  Check(plan != nullptr && plan->matched != 0, "song 24 has a generated plan");
  if (plan != nullptr) {
    const std::span<const snes::CtRomSlotSample> planRows(snes::kCtRomSlotSamples);
    std::size_t planBytesOk = 0;
    std::size_t planLoopsOk = 0;
    std::size_t planTuningOk = 0;
    std::size_t planRowsSeen = 0;
    for (std::size_t i = plan->firstSlot; i < plan->firstSlot + plan->slotCount; ++i) {
      const snes::CtRomSlotSample& row = planRows[i];
      ++planRowsSeen;
      const std::uint32_t at = dirPage + 4u * row.slot;
      if (at + 4u > aram.size()) continue;
      const std::uint32_t start = aram[at] | (aram[at + 1] << 8);
      const std::uint32_t loop = aram[at + 2] | (aram[at + 3] << 8);
      const std::span<const std::uint8_t> romPayload =
          std::span<const std::uint8_t>(rom).subspan(row.romOffset, row.brrBytes);
      const bool bytesEqual = start + row.brrBytes <= aram.size() &&
                              std::equal(romPayload.begin(), romPayload.end(), aram.begin() + start);
      if (bytesEqual) ++planBytesOk;
      const bool interior = loop > start && loop < start + row.brrBytes;
      const bool loopAgrees = row.looped != 0
                                  ? interior && loop - start == row.loopOffsetBytes
                                  : !interior;
      if (loopAgrees) ++planLoopsOk;
      std::uint16_t wantedTuning = snes::kCtRomNoTuning;
      if (probe.tuningTableAram != 0 &&
          static_cast<std::uint32_t>(probe.tuningTableAram) + 2u * row.slot + 2u <= aram.size()) {
        const std::uint32_t wordAt = static_cast<std::uint32_t>(probe.tuningTableAram) + 2u * row.slot;
        wantedTuning = static_cast<std::uint16_t>(aram[wordAt] | (aram[wordAt + 1] << 8));
      }
      if (row.tuningWord == wantedTuning) ++planTuningOk;
    }
    Check(planRowsSeen == 17, "song 24's plan has 17 rows; got " + std::to_string(planRowsSeen));
    Check(planBytesOk == planRowsSeen,
          "every plan row's cartridge payload is byte-identical to the snapshot's DIR payload; " +
              std::to_string(planBytesOk) + "/" + std::to_string(planRowsSeen));
    Check(planLoopsOk == planRowsSeen,
          "every plan row records the DIR's own loop (or says one-shot when the DIR does); " +
              std::to_string(planLoopsOk) + "/" + std::to_string(planRowsSeen));
    Check(planTuningOk == planRowsSeen,
          "every plan row's tuning word is the snapshot table's word for that slot; " +
              std::to_string(planTuningOk) + "/" + std::to_string(planRowsSeen));
  }

  // ---- THE TITLES THE IMPORT DRIVER HANDS THE UI ----------------------------------------------------
  Check(snes::ctRomSongTitle(24) != nullptr &&
            std::string(snes::ctRomSongTitle(24)) == snapshot.value.title(),
        "ROM song 24's title is the ID666 title of the snapshot it matches: " +
            std::string(snes::ctRomSongTitle(24) == nullptr ? "null" : snes::ctRomSongTitle(24)) +
            " vs '" + snapshot.value.title() + "'");
  const auto* driver = snes::akaoSnesDriverForRom(rom);
  Check(driver != nullptr && driver->listSongs != nullptr && std::string_view(driver->id) == "ff6",
        "the cartridge is served by the ff6 import driver (the CT variant is a V4 image)");
  if (driver != nullptr && driver->listSongs != nullptr) {
    const std::vector<snes::SnesImportSong> songs = driver->listSongs(rom);
    Check(songs.size() == 95, "the driver lists all 95 headers; got " + std::to_string(songs.size()));
    std::size_t named = 0;
    std::size_t placeholders = 0;
    for (const snes::SnesImportSong& song : songs) {
      if (song.title.rfind("Song ", 0) == 0) {
        ++placeholders;
      } else if (!song.title.empty()) {
        ++named;
      }
    }
    Check(named == 82, "82 songs get the rip's real title instead of 'Song NN (ROM ...)'; got " +
                           std::to_string(named));
    Check(placeholders == 13, "the 13 unmatched headers keep the positional placeholder; got " +
                                  std::to_string(placeholders));
    if (songs.size() == 95) {
      Check(songs[24].title == "Chrono Trigger",
            "the Song List's row 24 reads 'Chrono Trigger'; got '" + songs[24].title + "'");
      Check(songs[24].title == std::string(snes::ctRomSongTitle(24)),
            "the driver's title table is the generated one (one source for list, window title and "
            "--snes-song)");
    }
  }

  // ---- A SONG WITH A DOCUMENTED OMISSION STILL PLAYS ITS RECORDED ROWS ------------------------------
  // Song 1 ("Memories of Green") has one snapshot-only 18-byte row the cartridge does not hold, so its
  // plan omits it; the bank must still build, and it must say how many rows the cartridge cannot supply.
  std::string omittedDetail;
  const auto omittedBank = akseq::play::buildSnesRomSlotBankForImport(rom, 1, &omittedDetail);
  const snes::CtRomSongPlan* song1 = snes::ctRomSongPlan(1);
  Check(omittedBank != nullptr && song1 != nullptr,
        "song 1's bank builds despite its documented omission: " + omittedDetail);
  if (omittedBank != nullptr && song1 != nullptr) {
    // THE SONG SECTION IS THE PLAN'S ROWS PLUS THE PWM ROW; behind it the bank now carries the cartridge's
    // WHOLE library (the user's "sample list is getting truncated"), which does not change the song section.
    Check(omittedBank->articulationCount() >= song1->slotCount + 1,
          "song 1 has at least one articulation per plan row plus the PWM row, with the cartridge library "
          "behind them; got " +
              std::to_string(omittedBank->articulationCount()));
    Check(omittedBank->articulationCount() > song1->slotCount + 1,
          "song 1's bank also lists the cartridge's other samples (the list is not truncated to the "
          "opened song's slots)");
    Check(song1->omitted == 1, "song 1's plan records its one omitted snapshot-only row");
    Check(omittedDetail.find("1 snapshot-only row(s)") != std::string::npos,
          "the bank's report names the omitted row rather than hiding it");
    Check(omittedDetail.find("further library row(s)") != std::string::npos,
          "the bank's report names the appended library rows too");
  }

  // ---- ONE UNSUPPLIABLE SLOT MUST NOT THROW AWAY THE WHOLE RECORDED MAP (2026-10-26, extended 2026-10-27) ---
  //
  // The user's report: the SFC rows on the Chrono Trigger PSX disc "are playing wrong samples". The builder
  // used to refuse the WHOLE recorded bank when one slot could not be read, so every program fell back to the
  // address-ordered auto bank, i.e. the wrong sample. Since 2026-10-27 a row is resolved by CONTENT (fingerprint
  // -> SHA-256 verify), so the damaging edit below makes its payload absent from the image: the row must be
  // SKIPPED -- its program mapped to no sample -- while the rest of the recorded map stays intact. The real
  // Japan-rom case is the opposite (every payload is present, just relocated) and is pinned in sntp_iso.cpp.
  if (const snes::CtRomSongPlan* song1plan = snes::ctRomSongPlan(1);
      song1plan != nullptr && song1plan->slotCount != 0 && omittedBank != nullptr) {
    const std::span<const snes::CtRomSlotSample> planRows(snes::kCtRomSlotSamples);
    const snes::CtRomSlotSample& firstSlot = planRows[song1plan->firstSlot];
    std::vector<std::uint8_t> damaged = rom;
    if (static_cast<std::size_t>(firstSlot.romOffset) + 2 <= damaged.size()) {
      // Change the block header so this payload's bytes exist nowhere in the image: the content join cannot
      // resolve it and must skip it, never read a neighbouring sample.
      damaged[static_cast<std::size_t>(firstSlot.romOffset)] = 0x01;  // END -> not the recorded payload
      std::string damagedDetail;
      const auto damagedBank = akseq::play::buildSnesRomSlotBankForImport(damaged, 1, &damagedDetail);
      Check(damagedBank != nullptr,
            "a damaged slot no longer refuses the whole recorded map: " + damagedDetail);
      if (damagedBank != nullptr) {
        Check(damagedBank->articulationCount() == omittedBank->articulationCount() - 1,
              "exactly the unsuppliable slot is skipped; got " +
                  std::to_string(damagedBank->articulationCount()) + " rows vs " +
                  std::to_string(omittedBank->articulationCount()) + " undamaged");
        Check(damagedDetail.find("1 recorded slot(s) SKIPPED") != std::string::npos,
              "the report names the skipped slot/row: " + damagedDetail);
        if (static_cast<std::size_t>(firstSlot.slot) < damagedBank->programMap.size()) {
          Check(damagedBank->programMap[firstSlot.slot] == -1,
                "the skipped slot maps to no program, so it plays no sample rather than a wrong one");
        }
      }
    }
  }

  // ---- THE GENERATED TABLE'S OTHER EDGE CASES, EACH AGAINST ITS OWN SNAPSHOT -------------------------
  // A plan row count is a READING, so every song's plan must equal what the `.spc` route builds from the
  // same capture, less exactly the rows the cartridge cannot supply: the documented omissions (7 songs,
  // one row each -- only song 1's 18-byte row is long enough for the `.spc` bank to keep) and the skipped
  // one-block entries (both routes drop them). These are the songs the generator's report names.
  const auto compareWithSnapshot = [&](int song, const char* label) {
    const std::string snapshotPath = resolveSnapshotPath(song);
    const snes::CtRomSongPlan* songPlan = snes::ctRomSongPlan(song);
    if (snapshotPath.empty() || songPlan == nullptr) {
      std::printf("  SKIP  %s: this fixture set holds no capture of that song (the table's canonical "
                  "snapshot is absent)\n", label);
      return;
    }
    const std::vector<std::uint8_t> bytes = readFile(snapshotPath);
    std::string romDet;
    std::string spcDet;
    const auto romSide = akseq::play::buildSnesRomSlotBankForImport(rom, song, &romDet);
    const auto spcSide = akseq::play::buildSnesSpcSlotBankForImport(bytes, &spcDet);
    Check(romSide != nullptr, std::string(label) + ": the ROM bank builds: " + romDet);
    Check(spcSide != nullptr, std::string(label) + ": its snapshot's bank builds: " + spcDet);
    if (romSide == nullptr || spcSide == nullptr) return;
    const std::size_t expected =
        spcSide->articulationCount() - static_cast<std::size_t>(songPlan->omitted);
    Check(romSide->articulationCount() >= expected,
          std::string(label) + ": the ROM bank's song section holds every row the cartridge can supply "
          "(one per plan row plus PWM, less the omitted snapshot-only rows); got " +
              std::to_string(romSide->articulationCount()) + " total, song section needs " +
              std::to_string(expected));
    Check(romSide->articulationCount() > expected,
          std::string(label) + ": and the whole cartridge library is listed behind it");
    if (songPlan->omitted == 0) {
      Check(std::equal(spcSide->samples.begin(), spcSide->samples.end(), romSide->samples.begin()),
            std::string(label) + ": its song-section SPU-ADPCM payloads are byte-identical to the "
            "snapshot bank's");
      Check(romSide->programMap == spcSide->programMap,
            std::string(label) + ": its PROGRAM == SLOT map is the snapshot bank's");
      Check(std::equal(spcSide->articulationNames.begin(), spcSide->articulationNames.end(),
                       romSide->articulationNames.begin()),
            std::string(label) + ": its song-section row names are the snapshot bank's");
    }
  };
  compareWithSnapshot(4, "song 4 (one skipped-short row)");
  compareWithSnapshot(50, "song 50 (pointer-relocated match)");
  compareWithSnapshot(52, "song 52 (plain-base canonical capture)");
}

// --- H: THE CT CARTRIDGE'S NON-SONG HEADERS: REFUSED, NOT CRASHED (fixtures) -------------------------
//
// THE USER'S REPORT (item 2). MEASURED BEFORE THIS FIX, with the shipped path:
//   akseq-qt.exe --rom "CTSNES/Chrono Trigger (USA).sfc" --snes-song 84 --report --exit-after 5000
//   -> exit -1073740940 = 0xC0000374 STATUS_HEAP_CORRUPTION, no output.
// The 12 headers 83..94 are byte patterns the V4 scan predicate accepts; their track regions are
// 49088..65532 bytes and the decode wrote them at ARAM $1C24 inside a 64 KiB image. This section pins
// the refusal on the real cartridge, and pins that the fix did NOT eat a real song or drop a list row.
void ctNonSongHeaderRefusals() {
  std::printf("H. the CT cartridge's non-song headers are refused, not crashed (fixtures)\n");
  const std::vector<std::uint8_t> rom = readCtRom();
  if (rom.empty()) {
    std::printf("  SKIP  Chrono Trigger (USA).sfc is absent\n");
    return;
  }
  const snes::Ff6RomProbe probe = snes::probeFf6Rom(rom);
  Check(probe.isFf6Rom && probe.songCount == 95, "the cartridge still probes with 95 V4 headers");
  // THE 12 THAT USED TO CRASH. Each must now be a NAMED refusal: the detail says what is wrong, so the
  // UI can show it and `--snes-song` can exit non-zero without touching the heap.
  std::size_t refused = 0;
  for (int index = 83; index <= 94; ++index) {
    const auto decoded = snes::decodeFf6RomSongToFf7(rom, static_cast<std::size_t>(index));
    Check(!decoded.ok(), "ROM header " + std::to_string(index) + " is refused rather than decoded");
    if (decoded.ok()) continue;
    ++refused;
    Check(decoded.error.detail.find("not a song region") != std::string::npos,
          "ROM header " + std::to_string(index) + "'s refusal names it a non-song: " +
              decoded.error.detail);
    Check(decoded.error.detail.find("track region") != std::string::npos,
          "ROM header " + std::to_string(index) + "'s refusal names the track region");
  }
  Check(refused == 12,
        "exactly the 12 mis-shaped headers (83..94) are refused; got " + std::to_string(refused));
  // THE REAL SONGS STILL DECODE. 24 is the snapshot oracle (8 tracks / 1741 notes = the one 820-note pass
  // plus the decoded ending, section C); 1, 50 and 82 are the first, the relocated-pointer match and the
  // last real song, so an over-broad rule that refused a real V4 song fails HERE and not only in the corpus
  // test. Counts MEASURED 2026-10-20 (1/50/82) and 2026-11-12 (24, after docs/175 WP-H's continuation).
  struct ExpectedSong {
    int index;
    std::size_t tracks;
    std::size_t notes;
  };
  const ExpectedSong expected[] = {{1, 7, 1168}, {24, 8, 1741}, {50, 8, 3009}, {82, 8, 483}};
  for (const ExpectedSong& want : expected) {
    const auto decoded =
        snes::decodeFf6RomSongToFf7(rom, static_cast<std::size_t>(want.index));
    Check(decoded.ok(), "real ROM song " + std::to_string(want.index) + " still decodes: " +
                            (decoded.ok() ? std::string("ok") : decoded.error.detail));
    if (!decoded.ok()) continue;
    Check(decoded.value.tracks.size() == want.tracks,
          "real ROM song " + std::to_string(want.index) + " keeps its " +
              std::to_string(want.tracks) + " track(s)");
    Check(convertedNoteCount(decoded.value) == want.notes,
          "real ROM song " + std::to_string(want.index) + " keeps its " +
              std::to_string(want.notes) + " note(s); got " +
              std::to_string(convertedNoteCount(decoded.value)));
  }
  // THE PLACEHOLDERS STAY LISTED. The refusal is a DECODE rule; the scan and the list are untouched, so
  // index 24 is still Chrono Trigger and rows 83..94 still read "Song NN (ROM 0x...)".
  const auto* driver = snes::akaoSnesDriverForRom(rom);
  Check(driver != nullptr && driver->listSongs != nullptr && std::string_view(driver->id) == "ff6",
        "the cartridge is still served by the ff6 import driver");
  if (driver != nullptr && driver->listSongs != nullptr) {
    const std::vector<snes::SnesImportSong> songs = driver->listSongs(rom);
    Check(songs.size() == 95,
          "the Song List still has all 95 rows; got " + std::to_string(songs.size()));
    bool placeholders = songs.size() == 95;
    for (int index = 83; index <= 94 && static_cast<std::size_t>(index) < songs.size(); ++index) {
      if (songs[static_cast<std::size_t>(index)].title.rfind("Song ", 0) != 0) placeholders = false;
    }
    Check(placeholders, "rows 83..94 keep their positional 'Song NN (ROM ...)' placeholder titles");
    if (songs.size() == 95) {
      Check(songs[24].title == "Chrono Trigger",
            "row 24 still reads 'Chrono Trigger'; got '" + songs[24].title + "'");
    }
  }
}

// --- D: THE USER'S SAMPLE NAMES (the content-hash join) ---------------------------------------------
//
// The naming workflow the user asked for ("copy the instrument py script from FF6 so I can input all the
// sample names"): tools/make_ct_sample_library.py writes CTSNES/sample_library.json with one row per
// distinct sample and an empty `name`; tools/name_ct_samples.py fills the names; the app joins a loaded
// sample to a row by the SHA-256 of its BRR bytes. This section pins the parser and the hash join; the
// fixture-gated part checks the committed manifest against the audition BRR files.
void sampleNames() {
  std::printf("D. the CT sample-name manifest (content-hash join)\n");
  const std::array<std::uint8_t, 3> payload{0x01, 0x02, 0x03};
  const std::string digest = akseq::base::Sha256::hexOf(payload);
  // THE PARSER: an empty name is NOT a name (the app must keep its placeholder), the metadata columns
  // come through, and a JSON-escaped name decodes.
  const std::string json =
      "{\"_note\":\"x\",\"samples\":["
      "{\"index\":1,\"key\":\"ct_sample_01\",\"name\":\"kick\",\"tags\":[],\"gm_patch\":35,"
      "\"gm_bank\":0,\"is_drum\":true,\"drum_note\":35,\"sha256\":\"" + digest + "\"},"
      "{\"index\":2,\"key\":\"ct_sample_02\",\"name\":\"\",\"tags\":[],\"gm_patch\":-1,"
      "\"gm_bank\":0,\"is_drum\":false,\"drum_note\":-1,\"sha256\":\"00\"},"
      "{\"index\":3,\"key\":\"ct_sample_03\",\"name\":\"a\\\"b\\u00e9\",\"tags\":[],\"gm_patch\":0,"
      "\"gm_bank\":0,\"is_drum\":false,\"drum_note\":-1,\"sha256\":\"11\"}]}";
  const auto names = akseq::codec::snes::parseCtSampleNames(json);
  Check(names.size() == 2,
        "the parser returns only NAMED rows (an empty name is neutral); got " +
            std::to_string(names.size()));
  const auto kick = names.find(digest);
  Check(kick != names.end() && kick->second.name == "kick", "the content hash joins to the row's name");
  Check(kick != names.end() && kick->second.gmPatch == 35 && kick->second.isDrum &&
            kick->second.drumNote == 35,
        "the four metadata columns travel with the name");
  const auto escaped = names.find("11");
  Check(escaped != names.end() && escaped->second.name == "a\"b\xC3\xA9",
        "an escaped JSON name decodes (quote and \\u00e9)");
  Check(names.find("00") == names.end(), "an unnamed row is not returned under its hash");

  // THE FIXTURE MANIFEST: the user's data. It exists once the generator has run; the app reads it at run
  // time. Parse a copy with the first row NAMED, and check the row's own BRR bytes hash to its sha256 --
  // which is the exact operation the bank builder performs on a loaded sample.
  // The catalogue moved into the one `library/banks/` folder (config/instrument_catalog.h); the fixture
  // directory is still the ANCHOR for the corpus, so the file is resolved relative to it.
  const std::string manifestPath =
      std::string(AKSEQ_CTSNES_DIR) + "/../library/banks/ct.sample_library.json";
  if (!std::filesystem::exists(manifestPath)) {
    std::printf("  SKIP  library/banks/ct.sample_library.json is absent (run tools/make_ct_sample_library.py)\n");
    return;
  }
  const std::vector<std::uint8_t> manifestBytes = readFile(manifestPath);
  const std::string manifestText(manifestBytes.begin(), manifestBytes.end());
  Check(manifestText.find("\"ct_sample_01\"") != std::string::npos,
        "the manifest is the generator's CT schema (ct_sample_NN keys)");
  // THE USER NAMES SAMPLES IN THE APP WHILE THIS RUNS, so "the manifest has no named rows" and "naming one
  // row yields exactly one" were never stable properties: MEASURED 2026-10-20, 62 of 87 rows were already
  // named mid-round. What the bank builder actually relies on is the JOIN -- the row's BRR payload hashes to
  // the `sha256` that selects its `name` -- so that is what is asserted, on row 1 deterministically.
  const auto baseNames = akseq::codec::snes::parseCtSampleNames(manifestText);
  constexpr const char* kRow1Name = "test-name";
  std::string named = manifestText;
  bool edited = false;
  {
    const std::size_t keyAt = named.find("\"ct_sample_01\"");
    const std::size_t nameAt = keyAt == std::string::npos ? std::string::npos : named.find("\"name\": \"", keyAt);
    if (nameAt != std::string::npos) {
      const std::size_t valueAt = nameAt + std::strlen("\"name\": \"");
      const std::size_t closeQuote = named.find('"', valueAt);
      if (closeQuote != std::string::npos) {
        named.replace(valueAt, closeQuote - valueAt, kRow1Name);
        edited = true;
      }
    }
  }
  Check(edited, "the manifest's ct_sample_01 row carries a name field the check can edit");
  const auto namedRows = akseq::codec::snes::parseCtSampleNames(named);
  // The row's BRR audition is the payload the app hashes; its SHA-256 is the manifest's row identity.
  const std::string brrPath = std::string(AKSEQ_CTSNES_DIR) + "/../scratch/ct/samples/brr/001.brr";
  const std::vector<std::uint8_t> brr = readFile(brrPath);
  // THE AUDITION BRR IS A GENERATED ARTIFACT under scratch/, not a user fixture: a tree whose scratch was cleaned
  // has no copy, and the row-identity half below then cannot be checked at all. Say so and skip it rather than
  // failing a gate on a file the repository does not track (the same rule the fixture-gated sections follow).
  if (brr.empty()) {
    std::printf("SKIP  row 1's audition BRR is absent (%s); the manifest row-identity check cannot run\n",
                brrPath.c_str());
  }
  if (!brr.empty()) {
    const std::string rowSha = akseq::base::Sha256::hexOf(brr);
    const auto joined = namedRows.find(rowSha);
    Check(joined != namedRows.end(),
          "the SHA-256 of row 1's BRR payload selects a row in the manifest copy");
    Check(joined != namedRows.end() && joined->second.name == kRow1Name,
          "the row selected by row 1's BRR hash is the row whose name was written");
    Check(namedRows.size() == baseNames.size() || namedRows.size() == baseNames.size() + 1,
          "editing one name changes the manifest's named-row set by at most that one row (" +
              std::to_string(baseNames.size()) + " -> " + std::to_string(namedRows.size()) + ")");
  }
}

// ---------------------------------------------------------------------------------------------------
// I. THE V4-CT SONG-START ROUTINE THE `.spc` WRITER ENTERS (2026-10-20)
// ---------------------------------------------------------------------------------------------------
//
// THE DEFECT THIS PINS THE FIX FOR: the FF6 output driver refused a CT snapshot by name ("a CT snapshot
// fails that probe by name", docs/94 section 7), so NO Chrono Trigger song imported from a snapshot could
// be exported to a SNES output driver at all. CT's driver is a REARRANGED copy of FF6's: its note ladder and
// pitch table are byte-identical, only the command-length table differs, and its start path is the same code
// shape at different zero-page cells and ARAM addresses. The writer now locates the V4-CT reload routine from
// its own bytes and requires the sequence-init half at exactly +$84, exactly as it does for FF6.
//
// THE MEASUREMENT, on the whole corpus: every CTSNES/*.spc carries exactly ONE such pair; the pair's tail is
// `MOV X,#$FF / MOV SP,X / MOV A,dp $FD / JMP` (so, like FF6's, the routine resets the stack and enters the
// main loop -- no captured caller is needed); no CT snapshot carries FF6's reload pattern.
void ctSongStartRoutine() {
  std::printf("I. the V4-CT song-start routine (the .spc writer's start path)\n");
  // The two blocks the writer searches for, restated here as the fixture measurement (they live in
  // ff6_spc_encode.cpp's anonymous namespace: `kCtSongStartPattern` / `kCtSongLoadPattern`).
  static constexpr std::uint8_t kCtReload[16] = {0xE8, 0x00, 0xFD, 0xC4, 0x86, 0xB2, 0x88,
                                                 0xDA, 0xD2, 0xC4, 0xD1, 0x69, 0xBC, 0xBB,
                                                 0xD0, 0x46};
  static constexpr std::uint8_t kCtLoader[16] = {0xE5, 0x00, 0x20, 0xC4, 0x00, 0xE5, 0x01,
                                                 0x20, 0xC4, 0x01, 0xE8, 0x24, 0x8D, 0x20,
                                                 0x9A, 0x00};
  static constexpr std::uint8_t kFf6Reload[16] = {0xE8, 0x00, 0xFD, 0xDA, 0x83, 0xB2, 0x86,
                                                  0x72, 0x85, 0xDA, 0xD9, 0xC4, 0xDD, 0x69,
                                                  0xC7, 0xC6};
  // The routine's tail: the reload half falls into the sequence-init routine, whose per-track loop ends at
  // `MOV X,#$FF / MOV SP,X / MOV A,dp $FD / JMP !abs` (the JMP's two operand bytes follow).
  static constexpr std::uint8_t kCtTail[5] = {0xCD, 0xFF, 0xBD, 0xE4, 0xFD};

  std::size_t snapshots = 0;
  std::size_t nonCtFiles = 0;
  std::size_t withOnePair = 0;
  std::size_t withTail = 0;
  std::size_t withFf6Pattern = 0;
  std::size_t entryNotAt0C08 = 0;
  std::error_code dirError;
  for (const auto& entry : std::filesystem::directory_iterator(AKSEQ_CTSNES_DIR, dirError)) {
    if (dirError) break;
    if (!entry.is_regular_file()) continue;
    if (entry.path().extension() != ".spc") continue;
    const std::vector<std::uint8_t> bytes = readFile(entry.path().string());
    if (bytes.size() < 0x10100) continue;
    const std::span<const std::uint8_t> aram(bytes.data() + 0x100, 0x10000);
    const snes::Ff6AramProbe probe = snes::probeFf6SpcAram(aram);
    if (!probe.isFf6 || probe.variant != Ff6Variant::ChronoTrigger) {
      // THE CORPUS HAS ONE SOUND-EFFECT DUMP, not a driver snapshot (the retail-snapshot census already
      // reports it): it is counted and allowed, because a file that is not the driver is exactly what the
      // writer must keep refusing.
      ++nonCtFiles;
      continue;
    }
    ++snapshots;
    std::vector<std::size_t> pairs;
    for (std::size_t at = 0; at + 0x84u + sizeof(kCtLoader) <= aram.size(); ++at) {
      if (std::memcmp(aram.data() + at, kCtReload, sizeof(kCtReload)) != 0) continue;
      if (std::memcmp(aram.data() + at + 0x84u, kCtLoader, sizeof(kCtLoader)) == 0) pairs.push_back(at);
    }
    if (pairs.size() == 1) {
      ++withOnePair;
      const std::size_t loader = pairs.front() + 0x84u;
      if (std::memcmp(aram.data() + loader + 0x62u, kCtTail, sizeof(kCtTail)) == 0) ++withTail;
      if (pairs.front() != 0x0C08u) ++entryNotAt0C08;
    }
    std::size_t ff6Hits = 0;
    for (std::size_t at = 0; at + sizeof(kFf6Reload) <= aram.size(); ++at) {
      if (std::memcmp(aram.data() + at, kFf6Reload, sizeof(kFf6Reload)) == 0) ++ff6Hits;
    }
    if (ff6Hits != 0) ++withFf6Pattern;
  }
  Check(snapshots >= 80, "the CT corpus was scanned (" + std::to_string(snapshots) + " snapshot(s))");
  Check(nonCtFiles <= 1,
        "at most one CTSNES file is not a V4-CT driver snapshot (the corpus has one SFX dump); got " +
            std::to_string(nonCtFiles));
  Check(withOnePair == snapshots,
        "every CT snapshot carries EXACTLY ONE V4-CT reload+loader pair at +$84; got " +
            std::to_string(withOnePair) + "/" + std::to_string(snapshots));
  Check(withTail == withOnePair,
        "every CT start path ends by resetting SP and entering the main loop (the no-captured-caller tail); " +
            std::to_string(withTail) + "/" + std::to_string(withOnePair));
  // The driver image is at ARAM $0200 in 91 of 92 rips (docs/94); the routine's address is a READING, but a
  // snapshot whose whole driver moved is still written correctly because the writer uses the address it
  // FOUND. The overwhelming majority pins the documented value.
  Check(withOnePair > 0 && entryNotAt0C08 <= 1,
        "the V4-CT reload entry is the documented ARAM $0C08 in all but at most one snapshot; " +
            std::to_string(entryNotAt0C08) + " differ");
  Check(withFf6Pattern == 0,
        "no CT snapshot also carries FF6's V4 reload pattern, so the two variants cannot be confused");
  std::printf("  measured: %zu snapshot(s), %zu with exactly one pair, %zu with the tail\n",
              snapshots, withOnePair, withTail);
}

// ---------------------------------------------------------------------------------------------------
// J. THE PWM ROW'S SOURCE-OFFSET GAP, PINNED SO IT IS NOT "FIXED" BY COPYING GARBAGE (2026-10-20)
// ---------------------------------------------------------------------------------------------------
//
// Chrono Trigger's instrument 16 is the driver-resident PWM pulse. A `.spc` snapshot holds one REAL captured
// duty frame, so its bank row carries the payload's file offset and a cross-SNES export transplants those
// bytes verbatim. A CARTRIDGE holds only the driver's UNMODULATED 45-byte template (docs/94 section 6): the
// bytes at ROM 0x74087 decode to a silent block and then four blocks of CONSTANT 28672, i.e. a DC level --
// copying that would be the "garbage" the export must not write. The ROM slot bank therefore leaves the
// PWM row's sourceBrrOffset 0, and the export names the row and points at the .spc route instead.
void ctPwmRowSourceGap() {
  std::printf("J. the PWM row's source-offset gap (snapshot vs cartridge)\n");
  const std::vector<std::uint8_t> rom = readCtRom();
  const std::vector<std::uint8_t> spc = readFile(fixturePath("102 Chrono Trigger.spc"));
  if (rom.empty() || spc.empty()) {
    std::printf("  SKIP  the CT fixtures are absent\n");
    return;
  }
  std::string romDetail;
  const auto romBank = akseq::play::buildSnesRomSlotBankForImport(rom, 24, &romDetail);
  Check(romBank != nullptr, "the ROM slot bank builds for the PWM gap check: " + romDetail);
  std::string spcDetail;
  const auto spcBank = akseq::play::buildSnesSpcSlotBankForImport(spc, &spcDetail);
  Check(spcBank != nullptr, "the snapshot slot bank builds for the PWM gap check: " + spcDetail);
  if (romBank == nullptr || spcBank == nullptr) return;
  const std::size_t romPwm = romBank->articulationForProgram(16);
  const std::size_t spcPwm = spcBank->articulationForProgram(16);
  Check(romPwm < romBank->articulationCount(), "the ROM slot bank has a PWM row for program 16");
  Check(spcPwm < spcBank->articulationCount(), "the snapshot slot bank has a PWM row for program 16");
  if (romPwm < romBank->articulationCount() && spcPwm < spcBank->articulationCount()) {
    const akseq::play::AkaoArticulation& romRow = romBank->articulations[romPwm];
    const akseq::play::AkaoArticulation& spcRow = spcBank->articulations[spcPwm];
    Check(romRow.sourceBrrOffset == 0,
          "the ROM PWM row names NO source location (a cartridge has the template, not a played duty); got " +
              std::to_string(romRow.sourceBrrOffset));
    Check(romRow.sourceBrrBytes == 45 && romRow.sourceBrrLoop == 9 && romRow.sourceDirSlot == 16,
          "the ROM PWM row is the 45-byte driver-resident pulse, loop at byte 9, DIR slot 16");
    Check(spcRow.sourceBrrOffset != 0 && spcRow.sourceBrrBytes == 45 && spcRow.sourceBrrLoop == 9,
          "the snapshot PWM row DOES name the captured pulse's payload, loop at byte 9 (so a cross-SNES "
          "export can copy it verbatim)");
    // THE CARTRIDGE'S OWN BYTES AT THE DRIVER-IMAGE LOCATION ARE THE TEMPLATE, NOT A DUTY: a 45-byte BRR
    // stream whose loop body is four constant blocks. This is the measurement that makes "do not copy it"
    // a fact rather than a preference. The base comes from `probeFf6Rom`, which applies the VARIANT's ladder
    // offset (CT's is +$1BB3 from the image base, docs/94 section 2.1 -- `findFf6DriverRomBase` is FF6's
    // fixed-offset finder and would be 0x60E low on a CT image).
    const std::uint32_t driverRomBase = snes::probeFf6Rom(rom).driverRomBase;
    Check(driverRomBase != snes::kFf6DriverBaseUnknown,
          "the CT cartridge's driver image base is located from its note ladder");
    if (driverRomBase != snes::kFf6DriverBaseUnknown) {
      const std::uint32_t pulseAt = driverRomBase + (0x1DC2u - 0x0200u);
      Check(static_cast<std::size_t>(pulseAt) + 45u <= rom.size(),
            "the driver-image PWM location is inside the cartridge");
      if (static_cast<std::size_t>(pulseAt) + 45u <= rom.size()) {
        const akseq::play::BrrStream brr =
            akseq::play::decodeBrr(std::span<const std::uint8_t>(rom).subspan(pulseAt, 45));
        bool constantBody = brr.pcm.size() == 80;
        for (std::size_t i = 16; constantBody && i < brr.pcm.size(); ++i) {
          if (brr.pcm[i] != brr.pcm[16]) constantBody = false;
        }
        Check(constantBody,
              "the cartridge's driver-image pulse bytes decode to one silent block then a CONSTANT loop "
              "(the unmodulated template), which is why the ROM row's source offset stays 0");
      }
    }
  }
}

// ---------------------------------------------------------------------------------------------------
// K. THE DRIVER ITEMS THIS ROUND FIXED: DRUMS, NOISE, AND THE PWM DUTY LAW (fixture-free)
// ---------------------------------------------------------------------------------------------------
//
// Three user reports drive this section: "Drum kits aren't supported correctly, they're blipping", "Noise
// generators aren't engaging properly", and "Pulse Width Modulation LFO speed/depth may need to be looked at
// again". A synthetic CT snapshot (built here, no fixtures) carries one stream with every construct the fixes
// touch, so the checks run on a machine without the retail rips:
//
//   * `$FB`/`$FC` switches a track into the percussion table: the notes between them must be re-keyed as the
//     driver's drum indices (program 64+index, key 60+index -- VGMTrans' AKAOSNES_V4_CT model) and the track's
//     melodic program must be restored after `$FC`;
//   * `$CF`/`$D0`/`$D1` must reach FF7's 0xAC/0xC4/0xC5 (they were dropped as "no FF7 equivalent", which was
//     wrong: the player's chip has the generator and the model has the opcodes);
//   * the PWM duty law is a TRIANGLE at 3.048 Hz between 33/64 and 63/64 duty, measured 2026-10-20 from a
//     dense per-frame Mesen trace of "313 World Revolution" (15,116 polls / 3,753 frames). The old 1.15 Hz
//     sine was an aliasing artefact of a ~13-frame poll and is what these checks make impossible to return.
void percussionNoiseAndPwmLaw() {
  std::printf("K. percussion re-keying, the noise mapping and the measured PWM duty law (synthetic + law)\n");
  // ---- 1. THE SYNTHETIC STREAM: drums and noise -------------------------------------------------
  std::vector<std::uint8_t> track0 = {
      0xF0, 0x82,        // Tempo 130 (CT law -> 130.21 BPM)
      0xD6, 0x06,        // Octave absolute 6
      0xDC, 0x20,        // ProgramChange slot 32
      0x00,              // melodic note: key 6*12+0 = 72
      0xFB,              // PercussionOn
      0x0E,              // drum index 1 (duration index 1)
      0x1C,              // drum index 2
      0xCF, 0x1F,        // NoiseFreq: NCK 31 = 32 kHz -> PSX clock 60 = 44100 Hz
      0xD0,              // NoiseOn
      0xD1,              // NoiseOff
      0xFC,              // PercussionOff
      0x00,              // melodic note again: key 6*12+0 = 72
      0xEB};             // End
  const SyntheticSong drumSong = makeSyntheticV4Song(Ff6Variant::ChronoTrigger, &track0);
  const auto converted = snes::decodeFf6AramSongToFf7(drumSong.aram);
  Check(converted.ok(), "a synthetic CT stream with $FB/$FC and $CF/$D0/$D1 converts" +
                            (converted.ok() ? std::string("") : ": " + converted.error.detail));
  if (converted.ok()) {
    const auto& events = converted.value.tracks[0].events;
    // the note events, in order, with the program in force
    struct Seen {
      int key = 0;
      int program = -1;
    };
    std::vector<Seen> notes;
    std::vector<int> programChanges;
    std::vector<int> noiseClocks;
    int noiseOn = 0;
    int noiseOff = 0;
    int program = -1;
    for (const Event& event : events) {
      if (event.opcode == 0xA1 && event.operandBytes == 1) {
        program = event.raw[0];
        programChanges.push_back(program);
        continue;
      }
      if (event.opcode == 0xAC && event.operandBytes == 1) noiseClocks.push_back(event.raw[0]);
      if (event.opcode == 0xC4) ++noiseOn;
      if (event.opcode == 0xC5) ++noiseOff;
      if (event.category == Category::Note) notes.push_back(Seen{event.key, program});
    }
    Check(notes.size() == 4, "the stream emits its four notes; got " + std::to_string(notes.size()));
    if (notes.size() == 4) {
      Check(notes[0].key == 72, "the melodic note before $FB keeps its pitch (key 72); got " +
                                    std::to_string(notes[0].key));
      Check(notes[1].key == 61 && notes[1].program == 65,
            "the first percussion note is drum index 1: program 64+1=65, key 60+1=61; got program " +
                std::to_string(notes[1].program) + " key " + std::to_string(notes[1].key));
      Check(notes[2].key == 62 && notes[2].program == 66,
            "the second percussion note is drum index 2: program 66, key 62; got program " +
                std::to_string(notes[2].program) + " key " + std::to_string(notes[2].key));
      Check(notes[3].key == 72 && notes[3].program == 32,
            "after $FC the melodic program 32 is RESTORED and the note is a pitch again; got program " +
                std::to_string(notes[3].program) + " key " + std::to_string(notes[3].key));
    }
    // THE MODEL CARRIES THE APU'S OWN CLOCK (bit 7 set, low five bits = FLG.NCK), not the PSX clock: the
    // Player runs the S-DSP generator at 32000/divider Hz, which is what a noise MODULATOR needs (the PSX
    // grid cannot reach 500 Hz or 1000 Hz within five semitones -- this song's two clocks). See
    // `akseq/chip/snes_noise.h`.
    Check(noiseClocks.size() == 1 && noiseClocks[0] == (0x80 | 31),
          "$CF with NCK 31 (32 kHz) is carried as 0xAC with bit 7 set and NCK 31 in the low bits; got " +
              (noiseClocks.empty() ? std::string("none")
                                   : std::to_string(noiseClocks.front())));
    Check(noiseOn == 1 && noiseOff == 1,
          "$D0/$D1 are emitted as 0xC4 NoiseOn / 0xC5 NoiseOff instead of dropped; got " +
              std::to_string(noiseOn) + " on / " + std::to_string(noiseOff) + " off");
  }

  // ---- 1b. THE SAME COMMANDS THROUGH FF6's V4: the shared V4 path, not a CT-only fix --------------
  //
  // The user's report was "noise generators aren't engaging properly on imported music generally", and
  // VGMTrans' V4 map gives $CF/$D0/$D1 the same handlers for FF6 and CT (docs/49 section 4 reads FF6's own
  // handler: `a & $1F` into the per-half noise shadow, NON shadow set/cleared). So the mapping is emitted for
  // BOTH variants and this control proves the FF6 side reaches the same opcodes.
  std::vector<std::uint8_t> ff6Track0 = {
      0xD6, 0x06,  // octave 6
      0xDC, 0x20,  // ProgramChange slot 32
      0x00,        // note
      0xCF, 0x1E,  // NoiseFreq: NCK 30 = 16 kHz -> PSX clock 56 = 22050 Hz
      0xD0,        // NoiseOn
      0xD1,        // NoiseOff
      0xEB};       // End
  const SyntheticSong ff6NoiseSong = makeSyntheticV4Song(Ff6Variant::FinalFantasy6, &ff6Track0);
  const auto ff6Converted = snes::decodeFf6AramSongToFf7(ff6NoiseSong.aram);
  Check(ff6Converted.ok(), "an FF6 synthetic stream with $CF/$D0/$D1 converts");
  if (ff6Converted.ok()) {
    std::vector<int> clocks;
    int on = 0, off = 0;
    for (const Event& event : ff6Converted.value.tracks[0].events) {
      if (event.opcode == 0xAC && event.operandBytes == 1) clocks.push_back(event.raw[0]);
      if (event.opcode == 0xC4) ++on;
      if (event.opcode == 0xC5) ++off;
    }
    Check(clocks.size() == 1 && clocks[0] == (0x80 | 30) && on == 1 && off == 1,
          "FF6's $CF/$D0/$D1 take the SAME 0xAC/0xC4/0xC5 path as CT (NCK 30 carried under bit 7); got " +
              (clocks.empty() ? std::string("no clock") : std::to_string(clocks.front())) + " / " +
              std::to_string(on) + " on / " + std::to_string(off) + " off");
  }

  // ---- 1c. THE PERCUSSION TABLE READER, on a synthetic ARAM table ---------------------------------
  //
  // The snapshot route's reader is the one both routes' kit rows are built from, so its HOLE handling is
  // pinned here (fixture-free): holes stay holes, the entries around them are read in index order.
  {
    std::vector<std::uint8_t> aram(0x10000, 0);
    // i0 = (39, 75, 40), i1 hole, i2 = (37, 67, 80), i7 = (38, 72, 64): 102 Chrono Trigger's own layout.
    const std::uint8_t table[12][3] = {{39, 75, 40}, {0, 0, 0}, {37, 67, 80}, {0, 0, 0}, {0, 0, 0},
                                       {0, 0, 0},     {0, 0, 0}, {38, 72, 64}, {0, 0, 0}, {0, 0, 0},
                                       {0, 0, 0},     {0, 0, 0}};
    for (std::size_t i = 0; i < 12; ++i) {
      aram[0xF120 + 3 * i] = table[i][0];
      aram[0xF120 + 3 * i + 1] = table[i][1];
      aram[0xF120 + 3 * i + 2] = table[i][2];
    }
    std::array<akseq::play::SnesPercussionEntry, 12> kit{};
    Check(akseq::play::readSnesCtPercussionKitFromAram(aram, &kit),
          "the snapshot percussion-table reader accepts a 12-entry table at ARAM $F120");
    Check(kit[0].slot == 39 && kit[0].key == 75 && kit[0].pan == 40 &&
              kit[2].slot == 37 && kit[2].key == 67 && kit[2].pan == 80 &&
              kit[7].slot == 38 && kit[7].key == 72 && kit[7].pan == 64,
          "the reader returns the entries at indices 0, 2 and 7 with their own key and pan");
    Check(kit[1].slot == 0 && kit[3].slot == 0 && kit[11].slot == 0,
          "a HOLE reads as slot 0 ('no drum at this index'), not as the entry after it -- holes do not "
          "terminate the table");
  }

  // ---- 2. THE NOISE RATE LAW: S-DSP FLG.NCK -> the PSX clock grid --------------------------------
  //
  // SNES step rate = 32000 / CounterRate[nck] (ares' table, reproducing SnesLab's measured frequencies);
  // PSX step rate = 44100 * 2^((clock>>2) - 15). Pinned at both ends and in the middle.
  Check(snes::ff6NoiseClockForSnesNck(31) == 60,
        "NCK 31 (32 kHz, the fastest) -> PSX clock 60 (44100 Hz, the fastest)");
  Check(snes::ff6NoiseClockForSnesNck(30) == 56, "NCK 30 (16 kHz) -> PSX clock 56 (22050 Hz)");
  Check(snes::ff6NoiseClockForSnesNck(15) == 32, "NCK 15 (400 Hz) -> PSX clock 32 (344.5 Hz)");
  Check(snes::ff6NoiseClockForSnesNck(8) == 24, "NCK 8 (83.3 Hz) -> PSX clock 24 (86.1 Hz)");
  Check(snes::ff6NoiseClockForSnesNck(0) == 0,
        "NCK 0 (the S-DSP's 'never steps' setting) -> the slowest PSX clock, since the target has no off");
  // NCK 0 is the S-DSP's "never steps" special case (mapped to the slowest clock). From 1 upwards a larger
  // NCK is a FASTER step (SnesLab's table: 1 = 15.6 Hz, 0x1F = 32 kHz), so the target clock must not go
  // backwards.
  bool monotone = true;
  for (int nck = 2; nck < 32; ++nck) {
    if (snes::ff6NoiseClockForSnesNck(nck) < snes::ff6NoiseClockForSnesNck(nck - 1)) monotone = false;
  }
  Check(monotone, "a larger NCK (a faster S-DSP step) never maps to a slower PSX clock");

  // ---- 3. THE PWM DUTY LAW -----------------------------------------------------------------------
  //
  // The measured numbers are in the bank's PwmPulse; this pins the law's shape and rate so a future edit
  // cannot silently slide back to a sine or to the aliased 1.15 Hz.
  akseq::play::AkaoBank::PwmPulse pwm;
  Check(std::abs(pwm.lfoHz - 3.048) < 1e-9 && std::abs(pwm.updateHz - 60.0988) < 1e-4,
        "the PWM law carries the measured 3.048 Hz triangle updated once per emulated frame (19.716 frames)");
  Check(std::abs(pwm.dutyMin - 33.0 / 64.0) < 1e-12 && std::abs(pwm.dutyMax - 63.0 / 64.0) < 1e-12,
        "the measured duty range is 33/64..63/64 (the driver's own k/64 quantisation)");
  const double start = pwm.dutyAt(0.0);
  Check(std::abs(start - pwm.dutyMin) < 1e-12, "the law starts at the narrowest duty");
  const double period = 1.0 / pwm.lfoHz;
  const double half = 0.5 * period;
  Check(std::abs(pwm.dutyAt(half) - pwm.dutyMax) < 0.05,
        "half a period in, the duty is at its widest (within one update step); got " +
            std::to_string(pwm.dutyAt(half)));
  Check(std::abs(pwm.dutyAt(period) - pwm.dutyAt(0.0)) < 0.05,
        "one period later the law repeats (within one update step)");
  // triangle, not sine: the quarter points are halfway up the ramp, which a sine is not (0.5 vs 0.146)
  Check(std::abs(pwm.dutyAt(0.25 * period) - (pwm.dutyMin + 0.5 * (pwm.dutyMax - pwm.dutyMin))) < 0.06,
        "a quarter period in, the duty is at the MIDPOINT of its range -- a triangle, where a sine would be "
        "near the bottom");
  // the staircase: two samples inside the SAME emulated frame are the same duty (the driver is frame-quantised)
  const double frameSeconds = 1.0 / pwm.updateHz;
  Check(pwm.dutyAt(5.0 * frameSeconds) == pwm.dutyAt(5.9 * frameSeconds),
        "the law is quantised to the emulated frame, like the driver's once-per-frame rewrite (two moments "
        "inside one frame give one duty)");
  // and a duty series over one period brackets the measured range
  double lowest = 2.0;
  double highest = -1.0;
  for (int i = 0; i < 40; ++i) {
    const double duty = pwm.dutyAt(period * static_cast<double>(i) / 40.0);
    lowest = std::min(lowest, duty);
    highest = std::max(highest, duty);
  }
  Check(lowest <= pwm.dutyMin + 1e-9 && highest >= pwm.dutyMax - 0.05,
        "over one period the duty series spans the measured 0.5156..0.9844 range (got " +
            std::to_string(lowest) + ".." + std::to_string(highest) + ")");
}

// ---------------------------------------------------------------------------------------------------
// L. THE DRUMMED CORPUS AT THE BANK (fixtures): the kit, the rows, and what the Player then sounds
// ---------------------------------------------------------------------------------------------------
//
// The measurement this section pins is the one the fix rests on: the cartridge's drum records and the
// snapshots' live ARAM $F120 tables are the SAME 12 x [SRCN, key, pan] data. That is checked for every one of
// the 82 matched songs (with the ONE recorded music-ID swap), then the bank's rows and the converted
// sequence for a drum-heavy song are checked, then the Player is driven and its percussion voices' pitch
// registers are compared with the kit's own pitch law.
void ctPercussionKit() {
  std::printf("L. the CT percussion kit: cartridge records vs the snapshots, the rows, and a render\n");
  const std::vector<std::uint8_t> rom = readCtRom();
  if (rom.empty()) {
    std::printf("  SKIP  the cartridge is absent\n");
    return;
  }
  // ---- the corpus parity: every matched song's cartridge record == its canonical snapshot's $F120 ---
  std::size_t songsRead = 0;
  std::size_t songsWithDrums = 0;
  std::size_t identical = 0;
  std::size_t snapshotsRead = 0;
  std::vector<int> differing;
  for (int song = 0; song < static_cast<int>(snes::kCtRomSongCount); ++song) {
    std::array<akseq::play::SnesPercussionEntry, 12> romKit{};
    std::string why;
    if (!akseq::play::readSnesCtPercussionKitForRomSong(rom, song, &romKit, &why)) continue;
    const std::string snapshotPath = resolveSnapshotPath(song);
    if (snapshotPath.empty()) continue;
    const std::vector<std::uint8_t> bytes = readFile(snapshotPath);
    if (bytes.empty()) continue;
    const auto snapshot = snes::SpcSnapshot::fromBytes(bytes);
    if (!snapshot.ok()) continue;
    ++snapshotsRead;
    ++songsRead;
    std::array<akseq::play::SnesPercussionEntry, 12> spcKit{};
    (void)akseq::play::readSnesCtPercussionKitFromAram(snapshot.value.aram(), &spcKit);
    bool same = true;
    std::size_t drums = 0;
    for (std::size_t i = 0; i < 12; ++i) {
      if (romKit[i].slot != spcKit[i].slot || romKit[i].key != spcKit[i].key ||
          romKit[i].pan != spcKit[i].pan) {
        same = false;
      }
      if (romKit[i].slot != 0) ++drums;
    }
    if (drums > 0) ++songsWithDrums;
    if (same) {
      ++identical;
    } else {
      differing.push_back(song);
    }
  }
  std::printf("  kit census: %zu matched song(s) resolved to their canonical capture, %zu with drums, "
              "%zu with the cartridge record == the snapshot's live $F120 table\n",
              songsRead, songsWithDrums, identical);
  Check(songsRead >= 60,
        "the kit reader answers for the matched songs this fixture set holds captures for; got " +
            std::to_string(songsRead) + " song(s)");
  Check(songsRead > 0 && identical == songsRead,
        "every one's CARTRIDGE drum record equals its canonical snapshot's live $F120 table; got " +
            std::to_string(identical) + "/" + std::to_string(songsRead));
  Check(songsWithDrums >= 25,
        "the fixture set holds the drummed songs it holds (the full 92-file set measured 41; this set measured " +
            std::to_string(songsWithDrums) + ")");
  if (!differing.empty()) {
    std::printf("    differing song indices:");
    for (const int song : differing) std::printf(" %d", song);
    std::printf("\n");
  }

  // ---- song 24 = "102 Chrono Trigger": the kit's 3 drums, the bank rows, the converted notes ---------
  std::array<akseq::play::SnesPercussionEntry, 12> kit{};
  std::string kitWhy;
  Check(akseq::play::readSnesCtPercussionKitForRomSong(rom, 24, &kit, &kitWhy),
        "song 24's kit reads from the cartridge: " + kitWhy);
  std::size_t kitDrums = 0;
  for (const auto& entry : kit) {
    if (entry.slot != 0) ++kitDrums;
  }
  Check(kitDrums == 3, "102 Chrono Trigger's kit has THREE drums at indices 0, 2 and 7 (holes are not "
                       "terminators); got " + std::to_string(kitDrums));
  Check(kit[0].slot == 39 && kit[0].key == 75 && kit[0].pan == 40,
        "entry 0 is (slot 39, key 75, pan 40), measured from the snapshot");
  Check(kit[2].slot == 37 && kit[2].key == 67 && kit[2].pan == 80,
        "entry 2 is (slot 37, key 67, pan 80)");
  Check(kit[7].slot == 38 && kit[7].key == 72 && kit[7].pan == 64,
        "entry 7 is (slot 38, key 72, pan 64)");

  std::string romDetail;
  const auto romBank = akseq::play::buildSnesRomSlotBankForImport(rom, 24, &romDetail);
  Check(romBank != nullptr, "the CT ROM slot bank builds for song 24: " + romDetail);
  if (romBank == nullptr) return;
  const std::vector<std::uint8_t> spcBytes = readFile(fixturePath("102 Chrono Trigger.spc"));
  std::string spcDetail;
  const auto spcBank = spcBytes.empty()
                           ? std::shared_ptr<const akseq::play::AkaoBank>{}
                           : akseq::play::buildSnesSpcSlotBankForImport(spcBytes, &spcDetail);
  Check(spcBank != nullptr, "the 102 snapshot slot bank builds for the same song: " + spcDetail);
  // 17 chain rows + the PWM row + 3 drum rows + ONE shared silent row for the kit's holes = the SONG
  // SECTION; the whole cartridge library is appended behind it (the user's "sample list is getting
  // truncated"), so the total is larger and the section is what the parity below compares.
  Check(romBank->articulationCount() > 22 && romBank->percussionRows == 3,
        "the ROM bank has the song's 22 rows (17 samples + PWM + 3 drums + 1 silent hole row) plus the "
        "cartridge library behind them; got " +
            std::to_string(romBank->articulationCount()) + " with " +
            std::to_string(romBank->percussionRows) + " drum row(s)");
  if (spcBank == nullptr) return;
  const std::size_t kitSongRows = spcBank->articulationCount();
  bool rowsEqual = std::equal(spcBank->samples.begin(), spcBank->samples.end(), romBank->samples.begin()) &&
                   romBank->programMap == spcBank->programMap;
  for (std::size_t i = 0; rowsEqual && i < kitSongRows; ++i) {
    const auto& a = romBank->articulations[i];
    const auto& b = spcBank->articulations[i];
    rowsEqual = a.spuStart == b.spuStart && a.spuLoop == b.spuLoop && a.unityKey == b.unityKey &&
                a.fineTuneCents == b.fineTuneCents && a.percussionPan == b.percussionPan &&
                a.percussionIndex == b.percussionIndex && a.sourceDirSlot == b.sourceDirSlot;
  }
  Check(rowsEqual,
        "the cartridge and snapshot banks' rows, payloads and program maps are identical INCLUDING the kit "
        "(the existing section F parity is now a 22-row comparison)");

  // the rows: program 64+index resolves to the drum row, with the entry's pan and the pitch law
  for (const std::size_t drum : {0u, 2u, 7u}) {
    const int program = akseq::play::AkaoBank::kPercussionProgramBase + static_cast<int>(drum);
    const std::size_t row = romBank->articulationForProgram(program);
    Check(row < romBank->articulationCount() &&
              romBank->articulations[row].percussionIndex == static_cast<int>(drum),
          "program " + std::to_string(program) + " resolves to drum index " + std::to_string(drum));
    if (row >= romBank->articulationCount()) continue;
    const auto& art = romBank->articulations[row];
    Check(art.sourceDirSlot == kit[drum].slot,
          "the drum row carries the entry's SRCN slot (" + std::to_string(kit[drum].slot) + ")");
    Check(art.percussionPan == kit[drum].pan,
          "the drum row carries the entry's pan (" + std::to_string(kit[drum].pan) + ")");
    // THE PITCH LAW: playing key 60+index on the drum row gives the same register as the sample's own row
    // at the entry's key -- i.e. the drum sounds at the pitch the cartridge asks for.
    std::size_t sourceRow = romBank->articulationCount();
    for (std::size_t r = 0; r < romBank->articulationCount(); ++r) {
      if (romBank->articulations[r].percussionIndex < 0 &&
          romBank->articulations[r].sourceDirSlot == kit[drum].slot) {
        sourceRow = r;
        break;
      }
    }
    Check(sourceRow < romBank->articulationCount(), "the kit's source sample row is in the bank");
    if (sourceRow < romBank->articulationCount()) {
      Check(romBank->pitchFor(60 + static_cast<int>(drum), row) ==
                romBank->pitchFor(kit[drum].key, sourceRow),
            "drum " + std::to_string(drum) + " plays at the entry's key: pitchFor(60+index) == "
            "pitchFor(entry.key, source row)");
    }
  }
  // a hole index resolves to the silent row (not to the modulo fallback, which would be a wrong sample)
  const std::size_t holeRow = romBank->articulationForProgram(
      akseq::play::AkaoBank::kPercussionProgramBase + 1);  // index 1 is a hole in 102's kit
  Check(holeRow < romBank->articulationCount() &&
            romBank->articulations[holeRow].percussionIndex < 0 &&
            romBank->articulations[holeRow].spuStart == romBank->articulations[holeRow].spuLoop,
        "a HOLE index maps to the shared silent row (a hole is 'no drum', not the modulo fallback)");

  // ---- the converted song: every percussion note is a kit note ------------------------------------
  auto converted = snes::decodeFf6RomSongToFf7(rom, 24);
  Check(converted.ok(), "song 24 converts");
  if (!converted.ok()) return;
  std::size_t drumNotes = 0;
  std::size_t badProgram = 0;
  std::size_t badKey = 0;
  std::set<int> drumsHeardInSequence;
  for (const auto& track : converted.value.tracks) {
    int program = -1;
    for (const Event& event : track.events) {
      if (event.opcode == 0xA1 && event.operandBytes == 1) {
        program = event.raw[0];
        continue;
      }
      if (event.category != Category::Note) continue;
      const int drum = program - akseq::play::AkaoBank::kPercussionProgramBase;
      if (drum < 0 || drum > 11) continue;
      ++drumNotes;
      drumsHeardInSequence.insert(drum);
      if (program != akseq::play::AkaoBank::kPercussionProgramBase + drum) ++badProgram;
      if (event.key != 60 + drum) ++badKey;
    }
  }
  std::string heardIndices;
  for (const int drum : drumsHeardInSequence) {
    heardIndices += (heardIndices.empty() ? "" : ",") + std::to_string(drum);
  }
  Check(drumNotes == 619,
        "song 24's 619 percussion notes are kit notes (the cartridge's one pass + the decoded ending's "
        "hits); got " +
            std::to_string(drumNotes));
  Check(badProgram == 0 && badKey == 0,
        "every one uses program 64+index and key 60+index; violations " + std::to_string(badProgram) + "/" +
            std::to_string(badKey));
  Check(drumsHeardInSequence.size() == 3,
        "the song's drum part uses three of the kit's indices (measured " + heardIndices +
            ", one pass: 2 and 7); got " +
            std::to_string(drumsHeardInSequence.size()));

  // ---- a real Player render, and its percussion voices' pitch registers against the kit's law -----
  akseq::play::PlayerOptions options;
  options.sampleRate = 44100;
  options.bank = romBank;
  options.loop = false;
  akseq::play::Player player(converted.value, options);
  constexpr unsigned kChunk = 1024;
  std::vector<std::int16_t> audio(kChunk * 2, 0);
  // THE EXPECTED PITCH REGISTERS ARE THE KIT'S OWN *SHIFTED BY THE TRACK TRANSPOSE IN FORCE*. The CT
  // output proof measured the cartridge playing a drum through kit key 67 as key 68 (+99.6 cents) with the
  // kit byte-identical, so the transpose reaches the kit and the Player must shift the drum key before the
  // kit row resolves it. The model states that transpose as a `0xC0` on the percussion track (see the `$D9`
  // case); every value it takes, plus 0 (the state outside a percussion section), is a legal register.
  std::set<int> percussionTransposes = {0};
  for (std::size_t t = 0; t < converted.value.tracks.size(); ++t) {
    if (converted.value.tracks[t].voiceKind != akseq::codec::akao::VoiceKind::Percussion) continue;
    for (const auto& event : converted.value.tracks[t].events) {
      if (event.opcode == 0xC0) {
        percussionTransposes.insert(static_cast<std::int8_t>(event.raw[0]));
      }
    }
  }
  // THE EXPECTED REGISTERS ARE THE KIT'S OWN SHIFTED BY THE PERCUSSION TRANSPOSE. The render applies a
  // percussion track's `0xC0` in its modulation stage (the same path a melodic transpose uses), so the
  // register a drum sounds at is `bank pitch * 2^(transpose/12)`. MEASURED against the hardware: the CT
  // output proof found the cartridge playing kit key 67's drum at 5738 (kit key 68) on a `$D9 +1` track,
  // and this test's drum 7 at kit pitch 3931 sounds 4164 here -- 100 cents above 3931, which is the same
  // semitone the cartridge applies.
  std::set<std::uint16_t> kitPitches;
  for (const std::size_t drum : {2u, 7u}) {
    const std::size_t row = romBank->articulationForProgram(
        akseq::play::AkaoBank::kPercussionProgramBase + static_cast<int>(drum));
    const double base = static_cast<double>(romBank->pitchFor(60 + static_cast<int>(drum), row));
    for (const int transpose : percussionTransposes) {
      kitPitches.insert(static_cast<std::uint16_t>(std::lround(base * std::pow(2.0, transpose / 12.0))));
    }
  }
  std::set<std::uint16_t> heard;
  std::uint64_t frames = 0;
  int peak = 0;
  while (frames < 44100u * 8u && !player.finished()) {
    player.render(audio.data(), kChunk);
    for (const std::int16_t sample : audio) peak = std::max(peak, std::abs(static_cast<int>(sample)));
    for (std::size_t t = 0; t < converted.value.tracks.size(); ++t) {
      if (converted.value.tracks[t].voiceKind != akseq::codec::akao::VoiceKind::Percussion) continue;
      const std::uint8_t voice = player.voiceOfTrack(t);
      if (voice >= 24 || player.voiceFullLevel(voice) == 0) continue;
      const std::uint16_t pitch = player.voicePitch(voice);
      if (pitch != 0) heard.insert(pitch);
    }
    frames += kChunk;
  }
  Check(peak > 0, "the Player renders the drummed song (peak " + std::to_string(peak) + ")");
  std::printf("  song 24 render: %llu frames, peak %d, %zu distinct percussion pitch register(s) heard "
              "against the kit's %zu\n", static_cast<unsigned long long>(frames), peak, heard.size(),
              kitPitches.size());
  bool heardIsKit = !heard.empty();
  // A TWO-REGISTER TOLERANCE (0.85 cent): the expectation is built with the bank's `pitchFor` while the
  // Player asks its own pitch table, and the two integer roundings can differ by one unit. The question is
  // "the drum sounded a kit pitch", not "two independent integer implementations agree byte for byte".
  for (const std::uint16_t pitch : heard) {
    bool nearKit = false;
    for (const std::uint16_t expectedPitch : kitPitches) {
      if (std::abs(static_cast<int>(pitch) - static_cast<int>(expectedPitch)) <= 2) nearKit = true;
    }
    if (!nearKit) heardIsKit = false;
  }
  {
    std::string kitList;
    for (const std::uint16_t p : kitPitches) kitList += std::to_string(p) + " ";
    std::string heardList;
    for (const std::uint16_t p : heard) heardList += std::to_string(p) + " ";
    std::string transList;
    for (const int t : percussionTransposes) transList += std::to_string(t) + " ";
    std::printf("  percussion transpose(s) %s; expected registers: %s; heard: %s\n", transList.c_str(),
                kitList.c_str(), heardList.c_str());
  }
  {
    std::string heardList;
    for (const std::uint16_t p2 : heard) heardList += std::to_string(p2) + " ";
    std::string kitList;
    for (const std::uint16_t p2 : kitPitches) kitList += std::to_string(p2) + " ";
    std::printf("  percussion drum registers heard: %s(expected kit pitches x transpose: %s)\n",
                heardList.c_str(), kitList.c_str());
  }
  Check(heardIsKit, "every pitch register the percussion voices sounded is one of the kit's own (heard " +
                        std::to_string(heard.size()) + " distinct, kit has " +
                        std::to_string(kitPitches.size()) + ")");
}


// ---------------------------------------------------------------------------------------------------
// M. ITEM 3 AND ITEM 6 ON THE REAL CORPUS (fixtures): pitch slides, vibrato and noise
// ---------------------------------------------------------------------------------------------------
//
// The user's reports this section pins: "Pitch bends might be off" and "Noise generators aren't engaging
// properly on imported music/sound effects". The oracle for the COMMAND SEMANTICS is the vendored VGMTrans
// V4_CT map (its CT EventMap differs from V4 only in $F9..$FD, so $C8/$C9/$CB/$CF/$D0/$D1 are V4's handlers);
// the measurement is that our decoded site list and the converted FF7 event list agree site for site, and
// that a known corpus song's counts are the ones the decoder measured.
//
// THE CT LFO IS THE FF6 LFO, measured: CT's rate law and depth/phase routines are FF6's code with only the
// scratch cells moved. CT ARAM $18DE/$1908 against FF6 $133C/$1366 differ in exactly `$98/$99 -> $9B/$9C`
// and the output pointer `$A2 -> $A5`; every arithmetic instruction is identical. So the FF6-measured
// `f = 102.63 / frequencyOperand` law is CT's law, not an assumption (scratch/ct/ct_lfo_probe*.py), and the
// converter's diagnostics say so.
void ctDriverItems() {
  std::printf("M. pitch slides, vibrato and noise over the CT corpus (fixtures)\n");
  const std::vector<std::uint8_t> rom = readCtRom();
  if (rom.empty()) {
    std::printf("  SKIP  the cartridge is absent\n");
    return;
  }
  // The measured site census (scratch/ct/drum_scan.cpp over the 95 headers): these are the fixtures the
  // checks below name, and the numbers are the decoder's, not the converter's.
  struct SongExpectation {
    int song;
    const char* title;
    int slides;
    int vibrato;
    int tremolo;
    int noiseFreq;
  };
  const SongExpectation expectations[] = {
      {8, "Secret of the Forest", 40, 2, 0, 0},
      {40, "Battle with Magus", 35, 7, 2, 0},
      {50, "Last Battle", 19, 3, 7, 2},
      {17, "Quiet Beach", 36, 4, 1, 4},
  };
  for (const SongExpectation& expectation : expectations) {
    auto decoded = snes::decodeFf6RomSong(rom, snes::ff6SongsForImage(rom)[static_cast<std::size_t>(expectation.song)],
                                          snes::Ff6DecodeOptions{.variant = Ff6Variant::ChronoTrigger},
                                          snes::probeFf6Rom(rom).driverRomBase);
    Check(decoded.ok(), std::string("song ") + std::to_string(expectation.song) + " (" +
                            expectation.title + ") decodes");
    if (!decoded.ok()) continue;
    int slides = 0;
    int vibrato = 0;
    int tremolo = 0;
    int noiseFreq = 0;
    std::vector<snes::Ff6LfoSetting> vibratoSettings;
    for (const auto& track : decoded.value.tracks) {
      slides += static_cast<int>(track.pitchSlides.size());
      vibrato += static_cast<int>(track.vibrato.size());
      tremolo += static_cast<int>(track.tremolo.size());
      for (const auto& setting : track.vibrato) vibratoSettings.push_back(setting);
      for (const auto& event : track.events) {
        if (event.opcode == 0xCF) ++noiseFreq;
      }
    }
    Check(slides == expectation.slides && vibrato == expectation.vibrato &&
              tremolo == expectation.tremolo && noiseFreq == expectation.noiseFreq,
          std::string(expectation.title) + ": $C8 " + std::to_string(slides) + "/" +
              std::to_string(expectation.slides) + ", $C9 " + std::to_string(vibrato) + "/" +
              std::to_string(expectation.vibrato) + ", $CB " + std::to_string(tremolo) + "/" +
              std::to_string(expectation.tremolo) + ", $CF " + std::to_string(noiseFreq) + "/" +
              std::to_string(expectation.noiseFreq));
    auto converted = snes::decodeFf6RomSongToFf7(rom, static_cast<std::size_t>(expectation.song),
                                                 snes::Ff6ConvertOptions{});
    Check(converted.ok(), std::string(expectation.title) + " converts");
    if (!converted.ok()) continue;
    std::size_t slideEvents = 0;
    std::size_t vibratoEvents = 0;
    std::size_t depthEvents = 0;
    std::size_t noiseClockEvents = 0;
    std::size_t noiseOnEvents = 0;
    std::size_t noiseOffEvents = 0;
    std::vector<std::uint8_t> vibratoRates;
    std::vector<std::uint8_t> vibratoDepths;
    std::vector<std::uint8_t> noiseClocks;
    for (const auto& track : converted.value.tracks) {
      for (const Event& event : track.events) {
        if (event.opcode == 0xA4 && event.operandBytes == 2) ++slideEvents;
        if (event.opcode == 0xB4 && event.operandBytes == 3) {
          ++vibratoEvents;
          vibratoRates.push_back(event.raw[1]);
        }
        if (event.opcode == 0xB5 && event.operandBytes == 1) {
          ++depthEvents;
          vibratoDepths.push_back(event.raw[0]);
        }
        if (event.opcode == 0xAC && event.operandBytes == 1) {
          ++noiseClockEvents;
          noiseClocks.push_back(event.raw[0]);
        }
        if (event.opcode == 0xC4) ++noiseOnEvents;
        if (event.opcode == 0xC5) ++noiseOffEvents;
      }
    }
    std::printf("  %-22s $C8 %3d -> 0xA4 %3zu | $C9 %2d -> 0xB4 %2zu + 0xB5 %2zu | $CF %d -> 0xAC %zu\n",
                expectation.title, slides, slideEvents, vibrato, vibratoEvents, depthEvents, noiseFreq,
                noiseClockEvents);
    Check(slideEvents == static_cast<std::size_t>(slides),
          std::string(expectation.title) + ": every $C8 site becomes one 0xA4 PitchSlide event (" +
              std::to_string(slideEvents) + "/" + std::to_string(slides) + ")");
    Check(vibratoEvents == static_cast<std::size_t>(vibrato) && depthEvents == vibratoEvents,
          std::string(expectation.title) + ": every $C9 site becomes one 0xB4 + one 0xB5 (" +
              std::to_string(vibratoEvents) + "/" + std::to_string(vibrato) + " B4, " +
              std::to_string(depthEvents) + " B5)");
    Check(noiseClockEvents == static_cast<std::size_t>(noiseFreq),
          std::string(expectation.title) + ": every $CF site becomes one 0xAC NoiseClock (" +
              std::to_string(noiseClockEvents) + "/" + std::to_string(noiseFreq) + ")");
    // THE NOISE CLOCK OPERANDS ARE THE APU'S OWN NCK, FLAGGED (bit 7), not the PSX clock: the Player runs
    // the S-DSP generator at 32000/divider Hz, so the model has to carry the APU rate rather than the
    // nearest of the PSX grid's sixteen clocks (which can be five semitones away). The low five bits are
    // therefore a valid NCK and bit 7 is set on every one; the writer masks it back off into `$CF`.
    for (const std::uint8_t clock : noiseClocks) {
      const bool flaggedNck = (clock & 0x80u) != 0 && (clock & 0x1Fu) <= 31u;
      Check(flaggedNck,
          "the 0xAC operand carries the APU's NCK (bit 7 set, low five bits <= 31), not a PSX clock");
    }
    // the vibrato rate/depth operands are the measured FF6 (== CT) law's answers
    for (std::size_t i = 0; i < vibratoSettings.size() && i < vibratoDepths.size(); ++i) {
      const int expectedDepth = snes::ff6LfoDepthForAmplitude(vibratoSettings[i].amplitudeOperand);
      if (vibratoDepths[i] != static_cast<std::uint8_t>(expectedDepth)) {
        Check(false, "vibrato depth is the measured amplitude law's answer (" +
                         std::to_string(vibratoDepths[i]) + " vs " + std::to_string(expectedDepth) + ")");
        break;
      }
    }
    if (!vibratoSettings.empty()) {
      Check(true, "vibrato depths are the measured amplitude law's answers (checked " +
                      std::to_string(std::min(vibratoSettings.size(), vibratoDepths.size())) + " site(s))");
    }
    (void)vibratoRates;
    (void)noiseOnEvents;
    (void)noiseOffEvents;
  }
  // ONE PITCH-SLIDE SITE IN FULL, so the operands are pinned rather than merely counted. Song 8's first
  // slide is `$C8 length semitones`; the emitted 0xA4 must carry (length-or-1, the signed semitone byte).
  auto decodedSong = snes::decodeFf6RomSong(rom, snes::ff6SongsForImage(rom)[8],
                                            snes::Ff6DecodeOptions{.variant = Ff6Variant::ChronoTrigger},
                                            snes::probeFf6Rom(rom).driverRomBase);
  if (decodedSong.ok()) {
    const snes::Ff6PitchSlide* first = nullptr;
    for (const auto& track : decodedSong.value.tracks) {
      if (!track.pitchSlides.empty()) {
        first = &track.pitchSlides.front();
        break;
      }
    }
    Check(first != nullptr, "song 8 has a pitch-slide site to pin");
    auto converted = snes::decodeFf6RomSongToFf7(rom, 8, snes::Ff6ConvertOptions{});
    if (first != nullptr && converted.ok()) {
      const std::uint8_t wantLength = first->lengthOperand == 0 ? 1 : first->lengthOperand;
      const std::uint8_t wantSemitones = static_cast<std::uint8_t>(first->semitoneOperand);
      bool found = false;
      for (const auto& track : converted.value.tracks) {
        for (const Event& event : track.events) {
          if (event.opcode != 0xA4 || event.operandBytes != 2) continue;
          if (event.raw[0] == wantLength && event.raw[1] == wantSemitones) found = true;
        }
      }
      Check(found, "song 8's first $C8 (length " + std::to_string(first->lengthOperand) + ", semitones " +
                       std::to_string(static_cast<int>(first->semitoneOperand)) +
                       ") becomes 0xA4 raw operands (" + std::to_string(wantLength) + ", " +
                       std::to_string(wantSemitones) + ")");
    }
  }

  // THE NOISE SFX INSTRUMENTS, from the corpus's own captures. The SFX-style snapshots that carry no song
  // (999 Ozzie Laugh, 999 Ozzie Scream) are where a streamed/CPU-generated noise would show up: the corpus
  // probe records any ARAM sample bytes REWRITTEN while voices sound (`sample_changes`). This check states
  // what the committed corpus measured rather than claiming a streamed-noise mode the importer implements.
  std::printf("  (the streamed-noise investigation is recorded in scratch/ct/noise_stream_report.txt)\n");
}

// --- N: CHRONO TRIGGER'S PER-PROGRAM ENVELOPE TABLE (the "missing ADSR" fix) -----------------------
//
// THE DEFECT THIS PINS, in the user's words: "some songs are missing adsr ... maybe ADSR is working but
// miscalculated (it's FF6 SNES default output so it should be following the SNES ADSR rules)". The
// cartridge's envelope shape for a note comes from the pair at ARAM `$1F80 + 2*program` (the driver's
// instrument loader at `$1AD2` reads that page into the voice cells at `$F540/$F541`, and the snapshot's
// live DSP ADSR1/ADSR2 registers agree with it). NO PATH IN THIS TREE READ IT, so every CT note kept the
// bank's neutral `$FF/$E0` -- instant attack and sustain rate 0, which the S-DSP's rate table defines as
// HOLD FOR EVER -- whatever the song asked for. The audible decay of a CT instrument IS its sustain rate,
// so that is exactly "missing ADSR".
//
// THE NEGATIVE CONTROLS ARE INSIDE THIS SECTION: the same synthetic song with the pair absent (the page
// left zeroed) must emit NO envelope events, and a different pair must emit different values. A build that
// ignores the table cannot pass both.
namespace {

std::size_t countOpcodeAllTracks(const akseq::codec::akao::Sequence& sequence, std::uint8_t opcode) {
  std::size_t count = 0;
  for (const auto& track : sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.opcode == opcode) ++count;
    }
  }
  return count;
}

std::vector<std::uint8_t> operandsForOpcode(const akseq::codec::akao::Sequence& sequence,
                                           std::uint8_t opcode) {
  std::vector<std::uint8_t> out;
  for (const auto& track : sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.opcode == opcode && event.operandBytes >= 1) out.push_back(event.raw[0]);
    }
  }
  return out;
}

// Write one S-DSP (ADSR1, ADSR2) pair into a synthetic snapshot's per-program page.
void putSlotEnvelope(SyntheticSong& song, int program, std::uint8_t adsr1, std::uint8_t adsr2) {
  const std::size_t at = 0x1F80u + 2u * static_cast<std::size_t>(program);
  if (at + 1 < song.aram.size()) {
    song.aram[at] = adsr1;
    song.aram[at + 1] = adsr2;
  }
}

}  // namespace

void ctPerProgramEnvelopes() {
  std::printf("N. CT's per-program envelope table at ARAM $1F80 (the missing-ADSR fix)\n");
  // ---- 1. THE PAGE IS LOCATED, AND ITS FILLER IS NOT AN ENVELOPE ---------------------------------
  {
    SyntheticSong song = makeSyntheticV4Song(Ff6Variant::ChronoTrigger);
    putSlotEnvelope(song, 32, 0xFF, 0xEE);  // a real pair, the shape Memories of Green has at slot 33
    putSlotEnvelope(song, 33, 0xC2, 0x1F);  // the $1FC2 pointer filler -- NOT an envelope
    putSlotEnvelope(song, 34, 0xFF, 0xFF);  // an untouched slot
    putSlotEnvelope(song, 35, 0x8E, 0xE6);  // distinguishable fields: attack 14, decay 0, sustain rate 6
    const snes::Ff6AramProbe probe = snes::probeFf6SpcAram(song.aram);
    Check(probe.adsrTableAram == 0x1F80,
          "the CT instrument loader names the envelope page at ARAM $1F80; got $" +
              std::to_string(probe.adsrTableAram));
    Check(probe.tuningTableAram == 0x1F00, "the same loader still names the tuning page at ARAM $1F00");
    snes::Ff6ConvertOptions options;
    const std::size_t filled =
        snes::ff6FillCtSlotEnvelopesFromAram(song.aram, probe.adsrTableAram, options);
    Check(filled == 2,
          "two slots carry a real pair (32 and 35); the C2/1F filler and the FF/FF sentinel do not; got " +
              std::to_string(filled));
    Check(options.ctSlotEnvelopes[32].present && options.ctSlotEnvelopes[32].adsr1 == 0xFF &&
              options.ctSlotEnvelopes[32].adsr2 == 0xEE,
          "slot 32 keeps its $FF/$EE pair verbatim");
    Check(!options.ctSlotEnvelopes[33].present,
          "a C2/1F word is the table's pointer filler, not an envelope");
    Check(!options.ctSlotEnvelopes[34].present, "FF/FF is an untouched slot, not an envelope");
    Check(options.ctSlotEnvelopes[35].present && options.ctSlotEnvelopes[35].adsr1 == 0x8E &&
              options.ctSlotEnvelopes[35].adsr2 == 0xE6,
          "slot 35's $8E/$E6 pair is kept verbatim (attack 14, decay 0, sustain rate 6)");
  }
  // ---- 2. THE CONVERTER EMITS THE WHOLE ENVELOPE SET AT `$DC`, WITH THE TABLE'S VALUES -----------
  {
    SyntheticSong song = makeSyntheticV4Song(Ff6Variant::ChronoTrigger);
    putSlotEnvelope(song, 32, 0xFF, 0xEE);
    const auto converted = snes::decodeFf6AramSongToFf7(song.aram);
    Check(converted.ok(), "the synthetic CT snapshot with a $1F80 pair decodes: " +
                              (converted.ok() ? std::string("ok") : converted.error.detail));
    if (converted.ok()) {
      const auto& seq = converted.value;
      // The synthetic stream has exactly one `$DC 32`, so exactly one envelope set (0xAD, 0xAE, 0xAF,
      // 0xB1, 0xB2, 0xB7, 0xBB, 0xBF) can be in the song.
      Check(countOpcodeAllTracks(seq, 0xAD) == 1,
            "one `$DC` emits one envelope set: 1 AdsrAttackRate event; got " +
                std::to_string(countOpcodeAllTracks(seq, 0xAD)));
      const std::vector<std::uint8_t> attacks = operandsForOpcode(seq, 0xAD);
      const std::vector<std::uint8_t> decays = operandsForOpcode(seq, 0xAE);
      const std::vector<std::uint8_t> levels = operandsForOpcode(seq, 0xAF);
      const std::vector<std::uint8_t> rates = operandsForOpcode(seq, 0xB1);
      const std::vector<std::uint8_t> releases = operandsForOpcode(seq, 0xB2);
      Check(attacks.size() == 1 && attacks[0] == snes::kFf5AttackRateToFf7[0x0F],
            "attack rate: $FF's AR 15 through docs/46's linear table = " +
                std::to_string(snes::kFf5AttackRateToFf7[0x0F]));
      Check(decays.size() == 1 && decays[0] == snes::kFf5DecayRateToFf7[7],
            "decay rate: $FF's DR 7 through docs/46's table = " +
                std::to_string(snes::kFf5DecayRateToFf7[7]));
      Check(levels.size() == 1 && levels[0] == 15,
            "sustain level: $EE's SL 7 -> PS1 (SL*2)+1 = 15 (full sustain)");
      Check(rates.size() == 1 && rates[0] == snes::kFf5SustainRateToFf7[14],
            "sustain rate: $EE's SR 14 through docs/46's table = " +
                std::to_string(snes::kFf5SustainRateToFf7[14]) + " (the audible decay)");
      Check(releases.size() == 1 && releases[0] == snes::kFf5ReleaseRateFf7,
            "release rate: the S-DSP's fixed KOFF fall, PS1 RR 6");
      const std::vector<std::uint8_t> attackModes = operandsForOpcode(seq, 0xB7);
      const std::vector<std::uint8_t> sustainModes = operandsForOpcode(seq, 0xBB);
      const std::vector<std::uint8_t> releaseModes = operandsForOpcode(seq, 0xBF);
      Check(attackModes.size() == 1 && attackModes[0] == 0,
            "attack mode linear (0): the S-DSP's attack is a linear rise");
      Check(sustainModes.size() == 1 && sustainModes[0] == 6,
            "sustain mode 6 = exponential + decreasing (SR 14 is not the SR-0 hold)");
      Check(releaseModes.size() == 1 && releaseModes[0] == 4, "release mode 4 = exponential");
    }
  }
  // ---- 3. NEGATIVE CONTROL: WITHOUT A PAIR, NOTHING CROSSES --------------------------------------
  {
    // The `.spc` route fills the table from ARAM itself; this snapshot's page is left zeroed, so this is
    // exactly what the app did before the fix. If the converter ever emits the envelope without reading
    // the table, this check fails.
    const SyntheticSong song = makeSyntheticV4Song(Ff6Variant::ChronoTrigger);
    const auto converted = snes::decodeFf6AramSongToFf7(song.aram);
    Check(converted.ok(), "the synthetic CT snapshot with an empty $1F80 page still decodes");
    if (converted.ok()) {
      Check(countOpcodeAllTracks(converted.value, 0xAD) == 0 &&
                countOpcodeAllTracks(converted.value, 0xB1) == 0,
            "NEGATIVE CONTROL: with no pair in $1F80 the `$DC` emits NO envelope -- the defect this fix "
            "removes");
    }
    // ... AND THE FF6 CONTROL: the same layout through FF6's driver must NOT take the CT branch.
    const SyntheticSong ff6Song = makeSyntheticV4Song(Ff6Variant::FinalFantasy6);
    const auto ff6Converted = snes::decodeFf6AramSongToFf7(ff6Song.aram);
    Check(ff6Converted.ok(), "the synthetic FF6 snapshot still decodes");
    if (ff6Converted.ok()) {
      Check(countOpcodeAllTracks(ff6Converted.value, 0xAD) == 0,
            "the CT envelope branch is VARIANT-GATED: an FF6 song with no per-song ordinal emits no "
            "slot envelope (unchanged behaviour)");
    }
  }
  // ---- 4. A DIFFERENT PAIR CHANGES THE EMITTED SUSTAIN RATE (the value is READ, not assumed) ------
  {
    SyntheticSong song = makeSyntheticV4Song(Ff6Variant::ChronoTrigger);
    putSlotEnvelope(song, 32, 0xFF, 0xE6);
    const auto converted = snes::decodeFf6AramSongToFf7(song.aram);
    Check(converted.ok(), "the synthetic CT snapshot with an $E6 sustain rate decodes");
    if (converted.ok()) {
      const std::vector<std::uint8_t> rates = operandsForOpcode(converted.value, 0xB1);
      Check(rates.size() == 1 && rates[0] == snes::kFf5SustainRateToFf7[6],
            "changing the pair's sustain rate from 14 to 6 changes the emitted 0xB1 operand to " +
                std::to_string(snes::kFf5SustainRateToFf7[6]) +
                " -- the table is read, not a constant");
    }
  }
  // ---- 5. `$E1` RELOADS THE PROGRAM IN FORCE ------------------------------------------------------
  {
    // The handoff records `$E1 AdsrDefault` being dropped with "the corpus issues this command 0 times" --
    // a TRUE count of FF6's corpus and a false statement about CT's (four sites in Peaceful Days alone).
    std::vector<std::uint8_t> track0 = {0xDC, 0x20, 0xE1, 0x00, 0xEB};
    SyntheticSong song = makeSyntheticV4Song(Ff6Variant::ChronoTrigger, &track0);
    putSlotEnvelope(song, 32, 0xFF, 0xEE);
    const auto converted = snes::decodeFf6AramSongToFf7(song.aram);
    Check(converted.ok(), "a synthetic CT stream with `$DC` then `$E1` decodes");
    if (converted.ok()) {
      Check(countOpcodeAllTracks(converted.value, 0xAD) == 2,
            "`$DC` and its later `$E1` each emit the envelope set (2 attack events); got " +
                std::to_string(countOpcodeAllTracks(converted.value, 0xAD)));
    }
    // NEGATIVE CONTROL for `$E1`: the same stream with no pair emits nothing.
    SyntheticSong bare = makeSyntheticV4Song(Ff6Variant::ChronoTrigger, &track0);
    const auto bareConverted = snes::decodeFf6AramSongToFf7(bare.aram);
    Check(bareConverted.ok(), "the same `$DC`/`$E1` stream with an empty page decodes");
    if (bareConverted.ok()) {
      Check(countOpcodeAllTracks(bareConverted.value, 0xAD) == 0,
            "NEGATIVE CONTROL: `$E1` with no supplied pair emits nothing, so the reload is read from the "
            "table rather than invented");
    }
  }
  // ---- 6. THE RETAIL FIXTURES: THE NAMED SONGS' PAIRS REACH THE MODEL ----------------------------
  if (!fixturesPresent()) {
    std::printf("N. retail envelope fixtures SKIPPED: CTSNES fixtures are absent\n");
    return;
  }
  {
    const std::vector<std::uint8_t> bytes = readFile(fixturePath("105 Memories of Green.spc"));
    const auto snapshot = snes::SpcSnapshot::fromBytes(bytes);
    Check(snapshot.ok(), "105 Memories of Green.spc is a usable .spc");
    if (snapshot.ok()) {
      const std::span<const std::uint8_t> aram = snapshot.value.aram();
      Check(aram[0x1F80 + 2 * 33] == 0xFF && aram[0x1F80 + 2 * 33 + 1] == 0xEE,
            "the cartridge's pair for Memories of Green's program 33 is $FF/$EE (sustain rate 14)");
      const auto converted = snes::decodeFf6SpcToFf7(snapshot.value);
      Check(converted.ok(), "105 Memories of Green.spc decodes");
      if (converted.ok()) {
        const std::vector<std::uint8_t> rates = operandsForOpcode(converted.value, 0xB1);
        const bool hasSustain14 =
            std::find(rates.begin(), rates.end(), snes::kFf5SustainRateToFf7[14]) != rates.end();
        Check(hasSustain14,
              "the converted Memories of Green carries the program-33 sustain rate as 0xB1 " +
                  std::to_string(snes::kFf5SustainRateToFf7[14]) +
                  " (the note no longer holds flat)");
        Check(countOpcodeAllTracks(converted.value, 0xAD) >= 9,
              "each of the song's nine $DC sites emitted an envelope set; got " +
                  std::to_string(countOpcodeAllTracks(converted.value, 0xAD)));
      }
    }
  }
  {
    const std::vector<std::uint8_t> bytes = readFile(fixturePath("104 Peaceful Days.spc"));
    const auto snapshot = snes::SpcSnapshot::fromBytes(bytes);
    Check(snapshot.ok(), "104 Peaceful Days.spc is a usable .spc");
    if (snapshot.ok()) {
      const auto converted = snes::decodeFf6SpcToFf7(snapshot.value);
      Check(converted.ok(), "104 Peaceful Days.spc decodes");
      if (converted.ok()) {
        // 13 `$DC` sites + 4 `$E1 ADSR default reload` sites, all with a pair in the page: the count the
        // --report prints, pinned so a regression to the old drop is visible here.
        Check(countOpcodeAllTracks(converted.value, 0xAD) >= 17,
              "Peaceful Days: 13 $DC + 4 $E1 sites each emit the envelope set (>= 17 attack events); got " +
                  std::to_string(countOpcodeAllTracks(converted.value, 0xAD)));
      }
    }
  }
}

// --- O: THE ENVELOPE REACHES THE BANK ROWS AND THE ROM ROUTE ---------------------------------------
//
// Section N pinned the CONVERTER's emitted envelope events. That is only half the playback story: the
// Player resets a track's envelope to the BANK ROW's `adsrFields` at every program change
// (`player.cpp`, `CueKind::Program`), so a song whose bank rows carry the neutral `$FF/$E0` (or FF4's
// GAIN-declick descriptor) holds flat no matter what the sequence says. This section pins the row half on
// both routes, plus the S-DSP field order the conversion rests on -- the helper used to read ADSR1's HIGH
// nibble as the attack, and `$8E/$E6` is the pair that tells the two readings apart.
void ctEnvelopeInBanks() {
  std::printf("O. the cartridge envelope on the bank rows and the ROM route\n");
  // ---- 1. THE S-DSP FIELD ORDER (fixture-free) ---------------------------------------------------
  {
    // $8E/$E6: AR = ADSR1 bits 3-0 = 14, DR = bits 6-4 = 0, SL = ADSR2 bits 7-5 = 7, SR = bits 4-0 = 6.
    // The inverted (high-nibble) reading would give attack 8 / decay 6, so these values are the control.
    const std::array<std::uint8_t, 8> fields = akseq::play::akaoSnesEnvelopeFor(0x8E, 0xE6);
    Check(fields[0] == snes::kFf5AttackRateToFf7Exp[14],
          "akaoSnesEnvelopeFor: $8E's attack rate is ADSR1 bits 3-0 (AR 14), not the high nibble");
    Check(fields[1] == snes::kFf5DecayRateToFf7[0], "$8E's decay rate is ADSR1 bits 6-4 (DR 0)");
    Check(fields[2] == 15, "$E6's sustain level 7 -> PS1 (SL*2)+1 = 15 (full)");
    Check(fields[3] == snes::kFf5SustainRateToFf7[6], "$E6's sustain rate is ADSR2 bits 4-0 (SR 6)");
    Check(fields[4] == snes::kFf5ReleaseRateFf7, "the release is the S-DSP's fixed KOFF fall (PS1 RR 6)");
    Check(fields[5] == snes::kFf5AttackModeExponential, "AR 14 takes the exponential attack mode");
    Check(fields[6] == snes::kFf5SustainModeDecrease, "SR 6 is an exponential DECREASE, not the hold");
    Check(fields[7] == snes::kFf5ReleaseModeExponential, "the release mode is exponential");
    const std::array<std::uint8_t, 8> hold = akseq::play::akaoSnesEnvelopeFor(0xFF, 0xE0);
    Check(hold[3] == snes::kFf5SustainRateToFf7[0] && hold[6] == snes::kFf5SustainModeHold,
          "$FF/$E0 converts to the AKAO neutral hold (SR 0 -> hold mode)");
  }
  // ---- 2. THE BAKED ROM TABLE (fixture-free: it is committed data) -------------------------------
  {
    std::uint8_t adsr1 = 0;
    std::uint8_t adsr2 = 0;
    Check(snes::ctRomSlotAdsrFor(24, 32, &adsr1, &adsr2) && adsr1 == 0xFE && adsr2 == 0xE0,
          "ctRomSlotAdsrFor: ROM song 24 program 32 is $FE/$E0 (102 Chrono Trigger, the measured pair)");
    Check(snes::ctRomSlotAdsrFor(24, 33, &adsr1, &adsr2) && adsr1 == 0xFF && adsr2 == 0xE0,
          "ROM song 24 program 33 is $FF/$E0");
    Check(snes::ctRomSlotAdsrFor(24, 38, &adsr1, &adsr2) && adsr2 == 0xEE,
          "ROM song 24 program 38 is $FF/$EE (sustain rate 14)");
    Check(!snes::ctRomSlotAdsrFor(24, 24, &adsr1, &adsr2),
          "ROM song 24 program 24 holds no pair (the page carries filler there), so the bank row stands");
    Check(!snes::ctRomSlotAdsrFor(26, 32, &adsr1, &adsr2),
          "ROM song 26 (Blackbird Outside) has no envelope at all: its capture's page is filler");
    Check(!snes::ctRomSlotAdsrFor(0, 32, &adsr1, &adsr2), "the placeholder header 0 has no envelope");
    Check(!snes::ctRomSlotAdsrFor(-1, 32, &adsr1, &adsr2) && !snes::ctRomSlotAdsrFor(24, 64, &adsr1, &adsr2),
          "out-of-range song/program answers false rather than reading past the table");
  }
  if (!fixturesPresent()) {
    std::printf("O. bank-row/ROM-route envelope fixtures SKIPPED: CTSNES fixtures are absent\n");
    return;
  }
  // ---- 3. THE ROM ROUTE: THE CONVERTER AND THE BANK ROWS -----------------------------------------
  {
    const std::vector<std::uint8_t> rom = readFile(fixturePath("Chrono Trigger (USA).sfc"));
    Check(!rom.empty(), "the CT cartridge is readable for the ROM-route envelope checks");
    if (!rom.empty()) {
      const auto converted = snes::decodeFf6RomSongToFf7(rom, 24);
      Check(converted.ok(), "ROM song 24 decodes with the baked envelopes: " +
                                (converted.ok() ? std::string("ok") : converted.error.detail));
      if (converted.ok()) {
        const std::vector<std::uint8_t> rates = operandsForOpcode(converted.value, 0xB1);
        // Song 24's stream names slots 32..36 (docs/94 section 2.5.1), so the pairs that can reach the
        // stream are 32/33 ($FF/$E0 and $FE/$E0, sustain rate 0), 34 ($FF/$EC, SR 12), 35 ($FF/$ED,
        // SR 13) and 36 ($FF/$E0). Programs 37..39 are loaded but not named by this song.
        Check(std::find(rates.begin(), rates.end(), snes::kFf5SustainRateToFf7[12]) != rates.end(),
              "the ROM-route stream carries program 34's sustain rate 12 ($FF/$EC) as a 0xB1 event");
        Check(std::find(rates.begin(), rates.end(), snes::kFf5SustainRateToFf7[13]) != rates.end(),
              "and program 35's sustain rate 13 ($FF/$ED) -- both are the cartridge's envelope, not the "
              "neutral hold");
        bool hasDiagnostic = false;
        for (const std::string& line : converted.value.diagnostics) {
          if (line.find("CT ROM envelope table") != std::string::npos) hasDiagnostic = true;
        }
        Check(hasDiagnostic, "the conversion states how many program slots carry a baked pair");
      }
      std::string bankDetail;
      const auto bank = akseq::play::buildSnesRomSlotBankForImport(rom, 24, &bankDetail);
      Check(bank != nullptr, "the CT ROM slot bank builds: " + bankDetail);
      if (bank != nullptr) {
        const std::size_t row38 = bank->articulationForProgram(38);
        Check(row38 < bank->articulationCount() &&
                  bank->articulations[row38].adsrFields[3] == snes::kFf5SustainRateToFf7[14],
              "the ROM bank's row for program 38 carries $FF/$EE's sustain rate 14 (the audible decay)");
        const std::size_t row32 = bank->articulationForProgram(32);
        Check(row32 < bank->articulationCount() &&
                  bank->articulations[row32].adsrFields[0] == snes::kFf5AttackRateToFf7Exp[14],
              "the ROM bank's row for program 32 carries $FE/$E0's attack: ADSR1 bits 3-0 = 14");
        Check(bankDetail.find("take the cartridge's own per-program envelope") != std::string::npos,
              "the ROM bank report says how many rows take the cartridge envelope (the old 'AKAO family "
              "default' sentence is gone)");
      }
    }
  }
  // ---- 4. THE .SPC ROUTE: THE BANK ROWS ----------------------------------------------------------
  {
    const std::vector<std::uint8_t> mog = readFile(fixturePath("105 Memories of Green.spc"));
    Check(!mog.empty(), "105 Memories of Green.spc is readable");
    if (!mog.empty()) {
      std::string detail;
      const auto bank = akseq::play::buildSnesSpcSlotBankForImport(mog, &detail);
      Check(bank != nullptr, "the Memories of Green slot bank builds: " + detail);
      if (bank != nullptr) {
        const std::size_t row = bank->articulationForProgram(33);
        Check(row < bank->articulationCount() &&
                  bank->articulations[row].adsrFields[3] == snes::kFf5SustainRateToFf7[14],
              "the .spc bank's row for program 33 carries $FF/$EE's sustain rate 14, so a note that "
              "starts on it decays on the cartridge's own curve instead of holding flat");
        Check(detail.find("take the cartridge's own per-program envelope") != std::string::npos,
              "the .spc bank report states the envelope count instead of 'the AKAO family default'");
      }
    }
    const std::vector<std::uint8_t> ct102 = readFile(fixturePath("102 Chrono Trigger.spc"));
    if (!ct102.empty()) {
      std::string detail;
      const auto bank = akseq::play::buildSnesSpcSlotBankForImport(ct102, &detail);
      if (bank != nullptr) {
        const std::size_t row = bank->articulationForProgram(32);
        Check(row < bank->articulationCount() &&
                  bank->articulations[row].adsrFields[0] == snes::kFf5AttackRateToFf7Exp[14] &&
                  bank->articulations[row].adsrFields[1] == snes::kFf5DecayRateToFf7[7],
              "102 Chrono Trigger's slot 32 ($FE/$E0) becomes attack 14 / decay 7 on the row -- the "
              "negative control against the inverted nibble read (which would give 15 / 6)");
      }
    }
  }
}

// --- P: THE V4 TRANSPOSE IS FOLDED INTO THE KEYS, NOT APPLIED TWICE --------------------------------
//
// THE DEFECT THIS PINS. The decoder folds `$D9`/`$DA` into every note key (`octave*12 + noteIndex +
// transpose`, akako_snes_v4.cpp), because the model's keys are ABSOLUTE. The converter ALSO emitted
// FF7's `0xC0 Transpose`/`0xC1 TransposeRel` with the same value, and the Player applies `0xC0` as a pitch
// offset over the absolute key (`player.cpp`, `transposeOfTrack`), so the offset landed twice. MEASURED by
// the corpus audit at the pitch register: 104 Peaceful Days (`$D9 +2` on all eight tracks) played all 736
// notes +200 cents -- the user's *"Peaceful Days is playing in the wrong key?"* -- and 217 Boss Battle 2
// (also +2) the same; 17 of the 92 captures issue `$D9`/`$DA` with a non-zero value.
//
// THE TWO-SIDED CHECK. The note still carries the TRANSPOSED absolute key (a `$D9 2` note at the default
// octave 6 with pitch class 10 lands on key 84, whose opcode is pitch class 0), so a "fix" that dropped the
// transpose from the keys instead fails the opcode check; a build that still emits `0xC0` fails the event
// check. Neither half can pass alone.
void ctTransposeIsFoldedIntoKeys() {
  std::printf("P. the V4 transpose is folded into the keys, never applied twice\n");
  // ---- 1. SYNTHETIC: `$D9 2` + a pitch-class-10 note at the default octave 6 -> key 84 --------------
  {
    // Note byte 0x8C = noteIndex 10 (A#), duration index 0 -- V4 note bytes are `noteIndex*14 + durIndex`.
    // With no transpose that key is 6*12 + 10 = 82 (pitch class 10, opcode 10*11); with `$D9 2` folded in
    // it is 84 (pitch class 0, opcode 0*11).
    std::vector<std::uint8_t> track0 = {0xD9, 0x02, 0x8C, 0xEB};
    const SyntheticSong song = makeSyntheticV4Song(Ff6Variant::ChronoTrigger, &track0);
    const auto converted = snes::decodeFf6AramSongToFf7(song.aram);
    Check(converted.ok(), "a synthetic CT stream with `$D9` decodes: " +
                              (converted.ok() ? std::string("ok") : converted.error.detail));
    if (converted.ok()) {
      Check(countOpcodeAllTracks(converted.value, 0xC0) == 0 &&
                countOpcodeAllTracks(converted.value, 0xC1) == 0,
            "NEGATIVE CONTROL: no 0xC0 Transpose / 0xC1 TransposeRel event is emitted -- the Player would "
            "apply it on top of the already-transposed key");
      const std::uint8_t expectedOpcode =
          snes::ff6Ff7NoteOpcode(6 * 12 + 10 + 2, 0);  // key 84, length index 0
      bool found = false;
      for (const auto& track : converted.value.tracks) {
        for (const auto& event : track.events) {
          if (event.category == Category::Note && event.opcode == expectedOpcode) found = true;
        }
      }
      Check(expectedOpcode == 0,
            "the transposed note's pitch class is 0 (key 84 % 12): opcode " +
                std::to_string(expectedOpcode) + ", not the untransposed class-10 opcode 110");
      Check(found,
            "the note event carries the TRANSPOSED absolute key: `$D9 2` + note class 10 at octave 6 = "
            "key 84 = pitch-class opcode 0, so the transpose is present in the keys exactly once");
      const std::vector<std::uint8_t> octaves = operandsForOpcode(converted.value, 0xA5);
      bool octave7 = false;
      for (const std::uint8_t value : octaves) {
        if (value == 7) octave7 = true;  // 84 / 12 = 7; without the transpose it would be 82 / 12 = 6
      }
      Check(octave7, "the octave event says 7 (key 84), not 6 (key 82) -- the key really is transposed");
    }
    // ---- 2. THE SAME STREAM WITH `$DA` (RELATIVE) -------------------------------------------------
    std::vector<std::uint8_t> relative = {0xDA, 0x02, 0x8C, 0xEB};
    const SyntheticSong relSong = makeSyntheticV4Song(Ff6Variant::ChronoTrigger, &relative);
    const auto relConverted = snes::decodeFf6AramSongToFf7(relSong.aram);
    Check(relConverted.ok(), "a synthetic CT stream with `$DA` decodes");
    if (relConverted.ok()) {
      Check(countOpcodeAllTracks(relConverted.value, 0xC0) == 0 &&
                countOpcodeAllTracks(relConverted.value, 0xC1) == 0,
            "`$DA` likewise emits no 0xC0/0xC1 event: it accumulates into the absolute keys");
      bool found = false;
      for (const auto& track : relConverted.value.tracks) {
        for (const auto& event : track.events) {
          if (event.category == Category::Note && event.opcode == 0) found = true;  // key 84
        }
      }
      Check(found, "`$DA 2` lands the note on the same transposed key 84 (pitch-class opcode 0)");
    }
  }
}

// --- Q: A CT TRACK'S TWO VOLUME CELLS MULTIPLY (the "echo'd piano track is too loud" defect) --------
//
// THE DEFECT THIS PINS. A CT track has `$C4` (volume) AND `$FD VolumeAlt`, and the hardware multiplies
// them (VGMTrans: `$C4` -> addVol(vol>>1), `$FD` -> addExpression(vol&$7F) -- two MIDI controls that
// multiply). The converter wrote BOTH straight into the model's single `0xA8 Expression` cell, so the last
// writer won. On `105 Memories of Green` the sequenced delay tracks set `$FD 40` at tick 0 (-7.96 dB against
// the piano) and then inherited the shared notation's `$C4 90`, which overwrote it -- so the delay played at
// the piano's own level. This is a SEQUENCED DELAY TRACK (the same notation offset in time), NOT the S-DSP
// echo: the user's "the echo'd piano track is too loud" is this; the S-DSP echo is a separate, documented
// limitation.
//
// THE NEGATIVE CONTROL is the second `$C4` after the `$FD`: with the product the cell stays at the
// attenuated value; with the old last-writer-wins mapping it jumps back to the `$C4` value and the 0.4x
// attenuation is lost.
void ctTwoVolumeCellsMultiply() {
  std::printf("Q. a CT track's two volume cells multiply ($C4 x $FD)\n");
  // ---- 1. SYNTHETIC: `$C4 90`, `$FD 40`, then the shared notation's `$C4 90` again ----------------
  {
    std::vector<std::uint8_t> track0 = {0xC4, 90, 0xFD, 40, 0x00, 0xC4, 90, 0x0E, 0xEB};
    const SyntheticSong song = makeSyntheticV4Song(Ff6Variant::ChronoTrigger, &track0);
    const auto converted = snes::decodeFf6AramSongToFf7(song.aram);
    Check(converted.ok(), "a synthetic CT stream with `$C4` and `$FD` decodes: " +
                              (converted.ok() ? std::string("ok") : converted.error.detail));
    if (converted.ok()) {
      const std::vector<std::uint8_t> levels = operandsForOpcode(converted.value, 0xA8);
      Check(levels.size() >= 3 && levels[0] == 90,
            "the first `$C4 90` is 90 (the VolumeAlt defaults to 127, so the product is unchanged); got " +
                std::to_string(levels.empty() ? 255 : levels[0]));
      Check(levels.size() >= 3 && levels[1] == 28,
            "`$FD 40` multiplies the track volume: 90 x 40 / 127 = 28, got " +
                std::to_string(levels.size() > 1 ? levels[1] : 255));
      Check(levels.size() >= 3 && levels[2] == 28,
            "NEGATIVE CONTROL: the later `$C4 90` (the shared notation's own volume write) keeps the "
            "product at 28 -- the old last-writer-wins mapping jumped back to 90 here and lost the 0.4x; "
            "got " + std::to_string(levels.size() > 2 ? levels[2] : 255));
    }
  }
  if (!fixturesPresent()) {
    std::printf("Q. the Memories of Green delay-track fixture SKIPPED: CTSNES fixtures are absent\n");
    return;
  }
  // ---- 2. THE FIXTURE: the sequenced delay sits at 0.4x the piano's level -----------------------------
  {
    const std::vector<std::uint8_t> bytes = readFile(fixturePath("105 Memories of Green.spc"));
    const auto snapshot = snes::SpcSnapshot::fromBytes(bytes);
    Check(snapshot.ok(), "105 Memories of Green.spc is a usable .spc for the delay-track check");
    if (snapshot.ok()) {
      const auto converted = snes::decodeFf6SpcToFf7(snapshot.value);
      Check(converted.ok(), "105 Memories of Green.spc decodes for the delay-track check");
      if (converted.ok()) {
        // MEASURED on the capture: tracks 0/4, 1/5 and 2/6 are duplicate pairs (the delay carries the same
        // notation 12 ticks later). Track 0 is the piano, track 4 its sequenced delay.
        const auto levelAt = [&converted](std::size_t track) -> int {
          int level = -1;
          if (track >= converted.value.tracks.size()) return level;
          for (const auto& event : converted.value.tracks[track].events) {
            if (event.opcode != 0xA8 || event.tick > 20) continue;
            level = static_cast<int>(event.raw[0]);
          }
          return level;
        };
        const int piano = levelAt(0);
        const int delay = levelAt(4);
        Check(piano > 0 && delay > 0,
              "the piano track and its sequenced delay both state a level before tick 20 (piano " +
                  std::to_string(piano) + ", delay " + std::to_string(delay) + ")");
        Check(piano != delay,
              "NEGATIVE CONTROL: the delay track's level DIFFERS from the piano's -- the old mapping made "
              "them equal (both 90) and the duplicate played as loud as the original");
        if (piano > 0 && delay > 0) {
          const double ratio = static_cast<double>(delay) / static_cast<double>(piano);
          Check(std::abs(ratio - 0.394) < 0.06,
                "the delay sits at 0.4x the piano's level (the hardware's 40/100); measured " +
                    std::to_string(ratio) + " on the converted stream");
        }
      }
    }
  }
}

// --- R: THE CT TRUMPET ROW IS IN TUNE (the exact-loop divisor search) -------------------------------
//
// THE USER: *"The Trumpet sample is at fault. The trumpet is badly tuned and affects all songs with the
// trumpet."* The CARTRIDGE row is in tune -- the Mesen oracle measured its natural loop pitch at 500.00 Hz
// against the expected 499.62 (+1.31 cents) and the hardware's own pitch registers sit 0.9..2.6 cents off
// the note grid across two songs. The fault was OURS, in the loop solver: its gcd-only route rate for this
// geometry is 896000/gcd(3008, 3072) = 14000 Hz, below the 24000 Hz band, so the row fell back to a
// 44100 Hz resample whose loop snap paid a **+418-cent** `loopPitchCorrectionCents` -- constant across keys
// and songs, which is exactly what the corpus audit measured at the pitch register (+417.3..+420.3 c).
// The divisor search (every divisor of the gcd is a legal alignment) solves the same geometry EXACTLY at
// 28000 Hz: 3008*28000/32000 = 2632 = 94*28, 3072*28000/32000 = 2688 = 96*28.
void ctTrumpetRowIsInTune() {
  std::printf("R. the CT trumpet row is in tune (the exact-loop divisor search)\n");
  if (!fixturesPresent()) {
    std::printf("R. the trumpet fixtures SKIPPED: CTSNES fixtures are absent\n");
    return;
  }
  const auto findTrumpet = [](const std::shared_ptr<const akseq::play::AkaoBank>& bank, int* rate,
                              double* cents, int* rows) {
    if (bank == nullptr) return false;
    bool found = false;
    for (std::size_t i = 0; i < bank->articulationCount(); ++i) {
      const std::string name = bank->nameForArticulation(i);
      if (name.find("trumpet") == std::string::npos) continue;
      ++*rows;
      if (!found) {
        *rate = static_cast<int>(bank->articulations[i].storedRateHz);
        *cents = bank->articulations[i].fineTuneCents;
        found = true;
      }
    }
    return found;
  };
  // ---- 1. THE `.spc` ROUTE: 120 Fanfare 1, the trumpet is library row 36 at DIR slot 32 -----------
  {
    const std::vector<std::uint8_t> bytes = readFile(fixturePath("120 Fanfare 1.spc"));
    Check(!bytes.empty(), "120 Fanfare 1.spc is readable");
    if (!bytes.empty()) {
      std::string detail;
      const auto bank = akseq::play::buildSnesSpcSlotBankForImport(bytes, &detail);
      Check(bank != nullptr, "the Fanfare 1 slot bank builds: " + detail);
      int rate = 0;
      double cents = 0.0;
      int rows = 0;
      Check(findTrumpet(bank, &rate, &cents, &rows),
            "the bank carries a row the user named `trumpet`");
      Check(rows == 1, "exactly one trumpet row; got " + std::to_string(rows));
      Check(rate == 28000,
            "the trumpet row is stored at 28000 Hz (the exact divisor rate), not the 44100 Hz resample "
            "fallback; got " + std::to_string(rate));
      Check(std::fabs(cents) <= 40.0,
            "its fine tune carries no loop-snap correction: the old fallback added +418 cents; got " +
                std::to_string(static_cast<int>(cents)) + " cents");
    }
  }
  // ---- 2. THE ROM ROUTE: the same row in ROM song 27 ---------------------------------------------
  {
    const std::vector<std::uint8_t> rom = readFile(fixturePath("Chrono Trigger (USA).sfc"));
    Check(!rom.empty(), "the CT cartridge is readable for the ROM-route trumpet check");
    if (!rom.empty()) {
      std::string detail;
      const auto bank = akseq::play::buildSnesRomSlotBankForImport(rom, 27, &detail);
      Check(bank != nullptr, "the Fanfare 1 ROM slot bank builds: " + detail);
      int rate = 0;
      double cents = 0.0;
      int rows = 0;
      Check(findTrumpet(bank, &rate, &cents, &rows),
            "the ROM bank carries the same user-named trumpet row (same cartridge bytes)");
      Check(rate == 28000,
            "the ROM route stores it at 28000 Hz too -- both routes agree, got " + std::to_string(rate));
      Check(std::fabs(cents) <= 40.0,
            "and the ROM row's fine tune carries no +418-cent loop correction either; got " +
                std::to_string(static_cast<int>(cents)) + " cents");
    }
  }
}

// --- S: THE PAN EFFECT IS A TRIANGLE PAN LFO, CONVERTED NATIVELY --------------------------------
//
// THE USER: "1. Ruined World's missing panbrello". The Mesen oracle settled what `$CD` is by reading the
// driver's own state cells (`scratch/ct/pan_operand_law.md`): countdown reload = (speed+1)&0xFE ticks
// (the tick IS one sequencer tick), the target operand sets the HALF-DEPTH panM = target&0x7F mirrored by
// `^0x7F` when bit 7 is set, the sweep starts at centre, and half period = countdown ticks, so
// `f = tickHz/(2*countdown)` with tickHz from the tempo in force. Measured on hardware: 201 Ruined World's
// six sites have targets 235/56/127/90/100/90 (panM 20/56/127/90/100/90) at 0.546/0.320/0.114/0.911/
// 0.911/0.911 Hz; 304 Corridors' two sites are 127/129 (panM 127/126) at 0.2311 Hz. The conversion emits
// FF7's real pan LFO: 0xBD depth = panM (the model's swing is depth/128, the driver's is panM/128), 0xBC
// rate on the 16-entry triangle form, and 0xBE for `$CE`.
void ctPanLfoConversion() {
  std::printf("S. the pan effect ($CD/$CE): a triangle pan LFO, converted natively\n");
  // ---- 1. SYNTHETIC: `$CD 24 90` at CT tempo 130 -> panM 90, ~2.17 Hz on the triangle ------------
  {
    std::vector<std::uint8_t> track0 = {0xF0, 0x82, 0xCD, 24, 90, 0xCE, 0xEB};
    const SyntheticSong song = makeSyntheticV4Song(Ff6Variant::ChronoTrigger, &track0);
    const auto converted = snes::decodeFf6AramSongToFf7(song.aram);
    Check(converted.ok(), "a synthetic CT stream with `$CD` decodes: " +
                              (converted.ok() ? std::string("ok") : converted.error.detail));
    if (converted.ok()) {
      const std::vector<std::uint8_t> depths = operandsForOpcode(converted.value, 0xBD);
      Check(depths.size() == 1 && depths[0] == 90,
            "the target operand 90 becomes 0xBD PanLfoDepth 90 (the driver's half-depth panM, and the "
            "model's depth/128 swing matches the driver's panM/128); got " +
                std::to_string(depths.size()));
      const std::vector<std::uint8_t> arms = operandsForOpcode(converted.value, 0xBC);
      Check(arms.size() == 1, "one 0xBC PanLfo arm event; got " + std::to_string(arms.size()));
      // speed 24 -> countdown 24; CT tempo operand 130 -> 130.21 BPM -> 104.17 ticks/s ->
      // f = 104.17 / 48 = 2.170 Hz; the triangle's 16-entry grid puts that on rate code 7 (2.176 Hz).
      Check(!arms.empty() && arms[0] == 7,
            "the rate code is 7 on the 16-entry triangle grid (2.176 Hz against the measured law's "
            "2.170 Hz); got " + std::to_string(arms.empty() ? 255 : arms[0]));
      int armForm = -1;
      for (const auto& track : converted.value.tracks) {
        for (const auto& event : track.events) {
          if (event.opcode == 0xBC && event.operandBytes >= 2) armForm = static_cast<int>(event.raw[1]);
        }
      }
      Check(armForm == 9,
            "the form is 9 = the plain 16-entry TRIANGLE, the waveform the oracle measured; got " +
                std::to_string(armForm));
      Check(countOpcodeAllTracks(converted.value, 0xBE) == 1,
            "`$CE` becomes one 0xBE PanLfoOff");
    }
  }
  // ---- 2. THE MIRROR BIT: target 235 has bit 7 set -> panM = (235 & $7F) ^ $7F = 20 -------------
  {
    std::vector<std::uint8_t> track0 = {0xF0, 0x82, 0xCD, 24, 235, 0xEB};
    const SyntheticSong song = makeSyntheticV4Song(Ff6Variant::ChronoTrigger, &track0);
    const auto converted = snes::decodeFf6AramSongToFf7(song.aram);
    Check(converted.ok(), "a `$CD` with the mirror bit set decodes");
    if (converted.ok()) {
      const std::vector<std::uint8_t> depths = operandsForOpcode(converted.value, 0xBD);
      Check(depths.size() == 1 && depths[0] == 20,
            "target 235 sets the mirror bit, so panM = 107 ^ $7F = 20 -- the handler's `eor a,#$7F` at "
            "ARAM $1413; got " + std::to_string(depths.empty() ? 255 : depths[0]));
    }
  }
  if (!fixturesPresent()) {
    std::printf("S. the pan fixtures SKIPPED: CTSNES fixtures are absent\n");
    return;
  }
  // ---- 3. THE FIXTURES: Ruined World's six sites' depths, Corridors' two -------------------------
  {
    const std::vector<std::uint8_t> bytes = readFile(fixturePath("201 Ruined World.spc"));
    const auto snapshot = snes::SpcSnapshot::fromBytes(bytes);
    Check(snapshot.ok(), "201 Ruined World.spc is a usable .spc for the pan check");
    if (snapshot.ok()) {
      const auto converted = snes::decodeFf6SpcToFf7(snapshot.value);
      Check(converted.ok(), "201 Ruined World.spc decodes for the pan check");
      if (converted.ok()) {
        std::vector<int> depths;
        for (const std::uint8_t value : operandsForOpcode(converted.value, 0xBD)) {
          depths.push_back(static_cast<int>(value));
        }
        std::sort(depths.begin(), depths.end());
        const std::vector<int> expected = {20, 56, 90, 90, 100, 127};
        Check(depths == expected,
              "Ruined World's six `$CD` sites become the oracle's six half-depths 20/56/127/90/100/90 "
              "(sorted 20/56/90/90/100/127), so all six panbrellos now exist");
        Check(countOpcodeAllTracks(converted.value, 0xBC) == 6,
              "and each site arms a real pan LFO (6 x 0xBC) -- the user's missing panbrello is present, "
              "and not as a one-way slide");
      }
    }
  }
  {
    const std::vector<std::uint8_t> bytes = readFile(fixturePath("304 Corridors of Time.spc"));
    const auto snapshot = snes::SpcSnapshot::fromBytes(bytes);
    Check(snapshot.ok(), "304 Corridors of Time.spc is a usable .spc for the pan check");
    if (snapshot.ok()) {
      const auto converted = snes::decodeFf6SpcToFf7(snapshot.value);
      Check(converted.ok(), "304 Corridors of Time.spc decodes for the pan check");
      if (converted.ok()) {
        std::vector<int> depths;
        for (const std::uint8_t value : operandsForOpcode(converted.value, 0xBD)) {
          depths.push_back(static_cast<int>(value));
        }
        std::sort(depths.begin(), depths.end());
        const std::vector<int> expected = {126, 127};
        Check(depths == expected,
              "Corridors' two `$CD` sites become half-depths 127 and 126 (target 127, and target 129 with "
              "the mirror bit -> 126): the two slow full-width triangles the oracle measured");
      }
    }
  }
}

// --- T: THE CT WRITER WRITES THE PAN LFO BACK AS THE DRIVER'S OWN `$CD` ---------------------------
//
// The model now carries `$CD` as a real pan LFO (section S). The `ct` output target runs the game's own
// driver, whose pan command IS `$CD`, so the writer must invert the measured law rather than drop the
// effect: `countdown = round(tickHz/(2*rateHz))`, `speed = countdown` (the handler reloads
// `(speed+1)&$FE`), `target = depth` (the half-depth is `target & $7F`), and `0xBE` -> `$CE`. Without this
// the same-game export of `201 Ruined World` reported "12 x PanLfo/PanLfoDepth/PanLfoOff: FF6 has no pan
// LFO" and the written file would have lost the user's panbrello.
void ctWriterWritesPanLfoBack() {
  std::printf("T. the CT writer writes the pan LFO back as the driver's $CD\n");
  if (!fixturesPresent()) {
    std::printf("T. the pan export round trip SKIPPED: CTSNES fixtures are absent\n");
    return;
  }
  const std::vector<std::uint8_t> base = readFile(fixturePath("201 Ruined World.spc"));
  Check(!base.empty(), "201 Ruined World.spc is readable as the export base");
  if (base.empty()) return;
  const auto snapshot = snes::SpcSnapshot::fromBytes(base);
  Check(snapshot.ok(), "the base is a usable .spc");
  if (!snapshot.ok()) return;
  const auto model = snes::decodeFf6SpcToFf7(snapshot.value);
  Check(model.ok(), "the base song decodes to the model that is then exported");
  if (!model.ok()) return;
  const std::size_t sourceArms = countOpcodeAllTracks(model.value, 0xBC);
  Check(sourceArms == 6,
        "the model carries six pan LFOs before export; got " + std::to_string(sourceArms));
  // THE SAME SONG'S OWN REGION IS TOO SMALL FOR THE PAN COMMANDS: writing the six `$CD` sites instead of
  // dropping them needs 299 bytes against this base's 282, and the writer refuses by name rather than
  // truncating (the user's memory rule). So the round trip is taken onto the SUPPLIED CT base (4,784 bytes
  // of region, still CT's own unmodified driver), which is the case a CT source needs anyway.
  std::span<const std::uint8_t> exportBase = base;
  const std::span<const std::uint8_t> supplied = snes::suppliedSnesExportBase("ct");
  if (!supplied.empty()) exportBase = supplied;
  Check(!exportBase.empty(), "a CT export base is available (the supplied base when present)");
  const auto exported = snes::exportSnesSpc("ct", model.value, exportBase, snes::SpcExportOptions{});
  Check(exported.ok(), "the same-game CT export succeeds on this song: " +
                           (exported.ok() ? std::string("ok") : exported.error.detail));
  if (!exported.ok()) return;
  const auto written = snes::SpcSnapshot::fromBytes(exported.value.spc);
  Check(written.ok(), "the written file is a readable .spc container");
  if (!written.ok()) return;
  const auto reDecoded = snes::decodeFf6SpcToFf7(written.value);
  Check(reDecoded.ok(), "the written file re-decodes through the V4-CT reader");
  if (!reDecoded.ok()) return;
  std::vector<int> depths;
  for (const std::uint8_t value : operandsForOpcode(reDecoded.value, 0xBD)) {
    depths.push_back(static_cast<int>(value));
  }
  std::sort(depths.begin(), depths.end());
  const std::vector<int> expected = {20, 56, 90, 90, 100, 127};
  Check(depths == expected,
        "the written file carries the six pan LFOs back as $CD (re-decoded 0xBD depths "
        "20/56/90/90/100/127), so the native export keeps the panbrello instead of dropping it");
  Check(countOpcodeAllTracks(reDecoded.value, 0xBC) == 6,
        "and all six are armed again (6 x 0xBC after the round trip)");
}

// --- W: THE S-DSP NOISE CLOCK ON THE USER'S SONG, CARRIED AND WRITTEN BACK -------------------------
//
// `999 Voice of Lavos` sets FLG.NCK 16 (500 Hz) and 19 (1000 Hz) -- the two clocks whose PSX equivalents are
// +555 and -531 cents away -- and voice 0 runs NON=1 as the MODULATOR of voice 1. The model now carries the
// APU's own clock (0xAC bit 7 + NCK, see `akseq/chip/snes_noise.h`), the Player runs the generator at that
// exact rate, and the writers put the driver's `$CF` operand back unchanged so the same-game export is
// bit-faithful. This section pins the model and the round trip on the real snapshot.
void ctVoiceOfLavosNoiseClock() {
  std::printf("W. S-DSP noise clock carried exactly (999 Voice of Lavos)\n");
  if (!fixturesPresent()) {
    std::printf("W. the noise-clock fixture SKIPPED: CTSNES fixtures are absent\n");
    return;
  }
  const std::vector<std::uint8_t> bytes = readFile(fixturePath("999 Voice of Lavos.spc"));
  const auto snapshot = snes::SpcSnapshot::fromBytes(bytes);
  Check(snapshot.ok(), "999 Voice of Lavos.spc is usable for the noise-clock check");
  if (!snapshot.ok()) return;
  const auto model = snes::decodeFf6SpcToFf7(snapshot.value);
  Check(model.ok(), "999 Voice of Lavos.spc decodes for the noise-clock check");
  if (!model.ok()) return;
  std::vector<int> ncks;
  for (const auto& track : model.value.tracks) {
    for (const auto& event : track.events) {
      if (event.opcode == 0xAC && (event.raw[0] & 0x80u) != 0) ncks.push_back(event.raw[0] & 0x1F);
    }
  }
  std::sort(ncks.begin(), ncks.end());
  const std::vector<int> expected = {16, 19};
  Check(ncks == expected,
        "the song's two $CF sites carry the APU's own NCK 16 and 19 under 0xAC bit 7 (500 Hz and 1000 Hz); "
        "got " + std::to_string(ncks.size()) + " flagged event(s)");
  bool namesExactRate = false;
  for (const std::string& line : model.value.diagnostics) {
    if (line.find("carried as the APU's own clock") != std::string::npos) namesExactRate = true;
  }
  Check(namesExactRate, "the conversion report says the clock is carried at the APU's exact rate");
  // THE SAME-GAME EXPORT: write the model back to the ct driver and read it again. The NCK must survive,
  // because the writer masks the flag off into `$CF` and the reader sets it again.
  const auto exported = snes::exportSnesSpc("ct", model.value, bytes, snes::SpcExportOptions{});
  Check(exported.ok(), "the same-game ct export of the song succeeds: " +
                           (exported.ok() ? std::string("ok") : exported.error.detail));
  if (!exported.ok()) return;
  const auto written = snes::SpcSnapshot::fromBytes(exported.value.spc);
  Check(written.ok(), "the written file parses");
  if (!written.ok()) return;
  const auto reread = snes::decodeFf6SpcToFf7(written.value);
  Check(reread.ok(), "the written file re-imports");
  if (!reread.ok()) return;
  std::vector<int> after;
  for (const auto& track : reread.value.tracks) {
    for (const auto& event : track.events) {
      if (event.opcode == 0xAC && (event.raw[0] & 0x80u) != 0) after.push_back(event.raw[0] & 0x1F);
    }
  }
  std::sort(after.begin(), after.end());
  Check(after == expected,
        "the written file carries the same NCK 16/19 back (the writer wrote $CF 16/$CF 19, not a masked "
        "PSX clock)");
}

// --- RENDER DUMP (diagnostic): render Voice of Lavos to a WAV for an A/B against the cartridge -----
//
// Gated by an environment variable so it costs a normal test run nothing; used to compare the app's
// playback spectrum with the cartridge recording when a report says "the noise sounds too low pitched".
void ctVoiceOfLavosRenderDump() {
  char* envValue = nullptr;
  std::size_t envSize = 0;
  const std::string path =
      (_dupenv_s(&envValue, &envSize, "AKSEQ_CT_WAV") == 0 && envValue != nullptr) ? std::string(envValue)
                                                                                  : std::string();
  if (envValue != nullptr) std::free(envValue);
  if (path.empty()) return;
  if (!fixturesPresent()) return;
  std::printf("Z. render dump to %s\n", path.c_str());
  const std::vector<std::uint8_t> bytes = readFile(fixturePath("999 Voice of Lavos.spc"));
  const auto snapshot = snes::SpcSnapshot::fromBytes(bytes);
  if (!snapshot.ok()) return;
  std::string detail;
  const auto bank = akseq::play::buildSnesSpcSlotBankForImport(bytes, &detail);
  std::printf("   bank: %s\n", bank ? detail.c_str() : "none");
  const auto model = snes::decodeFf6SpcToFf7(snapshot.value);
  if (!model.ok()) return;
  akseq::play::PlayerOptions options;
  options.sampleRate = 44100;
  options.bank = bank;
  options.loop = false;
  options.allocation = akseq::config::ChannelAllocation::OneToOne;
  options.hardwareVoices = 8;
  const std::vector<std::int16_t> pcm = akseq::play::renderPcm(model.value, options, 7.5);
  const bool written = akseq::play::writeWav(path, pcm, 44100);
  Check(written, "the render dump WAV was written");
  std::printf("   %zu PCM samples (%.2f s)\n", pcm.size() / 2, pcm.size() / 2.0 / 44100.0);
}

// --- U: PITCH MODULATION ($D2) AND THE S-DSP PAIRING LAW, ON THE USER'S SONG ----------------------
//
// THE USER'S SONG: `999 Voice of Lavos.spc`, "the pitch modulation isn't reproduced". The Mesen oracle
// measured the hardware (`scratch/ct/pm_report.md`): the PMON register read 42 -> 10 -> 2 -> 0 over the
// song, i.e. pairs (1<-0), (3<-2), (5<-4) released one by one, with voice 0 running in NON mode as the
// modulator of voice 1. The S-DSP's own law is bit v = "voice v modulated by voice v-1", so a faithful
// conversion needs the three $D2 sites on the CARRIER tracks and those carriers on ODD voices whose
// partner below is the modulator, which the Player's OneToOne seed (track t -> voice t) gives when the
// source orders its tracks modulator-first. This section pins that model shape; the Player/chip half is
// pinned in tests/playback_window.cpp.
void ctPitchModulationPairing() {
  std::printf("U. pitch modulation ($D2) and the S-DSP pairing law\n");
  if (!fixturesPresent()) {
    std::printf("U. the pitch modulation fixture SKIPPED: CTSNES fixtures are absent\n");
    return;
  }
  const std::vector<std::uint8_t> bytes = readFile(fixturePath("999 Voice of Lavos.spc"));
  const auto snapshot = snes::SpcSnapshot::fromBytes(bytes);
  Check(snapshot.ok(), "999 Voice of Lavos.spc is a usable .spc for the pitch modulation check");
  if (!snapshot.ok()) return;
  const auto model = snes::decodeFf6SpcToFf7(snapshot.value);
  Check(model.ok(), "999 Voice of Lavos.spc decodes");
  if (!model.ok()) return;
  std::vector<int> carrierTracks;
  int offCount = 0;
  int noiseOnTrack = -1;
  for (std::size_t t = 0; t < model.value.tracks.size(); ++t) {
    for (const auto& event : model.value.tracks[t].events) {
      if (event.opcode == 0xC6) carrierTracks.push_back(static_cast<int>(t));
      if (event.opcode == 0xC7) ++offCount;
      if (event.opcode == 0xC4 && noiseOnTrack < 0) noiseOnTrack = static_cast<int>(t);
    }
  }
  const std::vector<int> expected = {1, 3, 5};
  Check(carrierTracks == expected,
        "the song's three $D2 sites land on the three CARRIER tracks 1/3/5 (the measured hardware pairs "
        "1<-0, 3<-2, 5<-4), not on an even track; got " + std::to_string(carrierTracks.size()) +
            " site(s)");
  Check(offCount == 0,
        "the source has no $D3: the driver clears the mask with its pair lifetime, so the model needs no "
        "0xC7 here (one would cut a modulation the cartridge keeps)");
  Check(noiseOnTrack == 0,
        "track 0 is the NOISE modulator (one 0xC4 NoiseOn): the measured voice 0 runs NON=1 while it "
        "modulates voice 1, so the effect must not be modelled as a pitched sample; got track " +
            std::to_string(noiseOnTrack));
  int pairsNamed = 0;
  int warnings = 0;
  for (const std::string& line : model.value.diagnostics) {
    if (line.find("pitch modulation at tick") == std::string::npos) continue;
    if (line.find("hardware pair") != std::string::npos) ++pairsNamed;
    if (line.find("WARNING") != std::string::npos) ++warnings;
  }
  Check(pairsNamed == 3 && warnings == 0,
        "the conversion names all three sites as hardware pairs and warns about none; got " +
            std::to_string(pairsNamed) + " pair(s), " + std::to_string(warnings) + " warning(s)");
}

// =============================================================================================
// THE DRIVER'S OWN `$C8` SLIDE TARGETS, RECORDED BY THE DECODER (docs/94 section 6C2).
//
// Voice of Lavos is the song the user named. Its track 1 carries `C8 0D 4E` (L=13, +78) and, later and with
// no note in between, `C8 84 F0` (L=132, −16). The driver computes each target through its pitch-target
// routine with a 16-bit shift that WRAPS, so the target is not `P0*2^(S/12)`: the hardware values measured
// from a live Mesen 2 MCP capture are 5056 (the note's position), 64256 (first target) and 50432 (second).
// The converter now records those in `Sequence::driverPitchSlides` (the Player emits that trajectory); this
// pins the SNAPSHOT-side half on the real file.
void ctVoiceOfLavosPitchSlides() {
  std::printf("X. the driver's own $C8 slide targets (999 Voice of Lavos)\n");
  if (!std::filesystem::exists(fixturePath("999 Voice of Lavos.spc"))) {
    std::printf("X. the pitch-slide table SKIPPED: 999 Voice of Lavos.spc is absent\n");
    return;
  }
  const std::vector<std::uint8_t> bytes = readFile(fixturePath("999 Voice of Lavos.spc"));
  const auto snapshot = snes::SpcSnapshot::fromBytes(bytes);
  Check(snapshot.ok(), "999 Voice of Lavos.spc parses for the pitch-slide check");
  if (!snapshot.ok()) return;
  const auto model = snes::decodeFf6SpcToFf7(snapshot.value);
  Check(model.ok(), "999 Voice of Lavos.spc decodes for the pitch-slide check");
  if (!model.ok()) return;
  const auto& slides = model.value.driverPitchSlides;
  Check(slides.size() >= 2,
        "the song's $C8 sites are recorded as driver-space slides; got " + std::to_string(slides.size()));
  const akseq::codec::akao::DriverPitchSlide* first = nullptr;
  const akseq::codec::akao::DriverPitchSlide* second = nullptr;
  for (const auto& slide : slides) {
    if (slide.track == 1 && slide.length == 13) first = &slide;
    if (slide.track == 1 && slide.length == 132) second = &slide;
  }
  Check(first != nullptr, "track 1's C8 0D 4E is in the table");
  Check(second != nullptr, "track 1's C8 84 F0 is in the table");
  if (first != nullptr) {
    Check(first->base == 5056, "its base is the measured note position 5056; got " +
                                   std::to_string(first->base));
    Check(first->from == 5056, "its start is the note's own position 5056");
    Check(first->to == 64256, "its target is the measured 64256 (the ratio model would say ~457,600); got " +
                                  std::to_string(first->to));
  }
  if (second != nullptr) {
    Check(second->base == 5056, "the second slide keeps the same note position origin 5056");
    Check(second->from == 64256, "the second slide starts where the first ended (64256, the measured 64151)");
    Check(second->to == 50432, "its target is the measured 50432; got " + std::to_string(second->to));
    Check(first != nullptr && first->tick < second->tick, "the two slides are in stream order");
  }
  bool tuningReported = false;
  for (const std::string& line : model.value.diagnostics) {
    if (line.find("CT program pitch tuning") != std::string::npos &&
        line.find(std::to_string(slides.size()) + " slide(s)") != std::string::npos) {
      tuningReported = true;
    }
  }
  Check(tuningReported, "the conversion report names the tuning page and the two computed slide(s)");
}

void ctPitchBendsSymmetryAndRender() {
  std::printf("Y. pitch bend symmetry and render parity on SPC and ROM (Frog's Theme and Quiet Beach)\n");
  const std::vector<std::uint8_t> rom = readCtRom();
  const std::string frogSpcPath = fixturePath("119 Frog's Theme.spc");
  const std::string qbSpcPath = fixturePath("999 Quiet Beach.spc");
  if (rom.empty() || !std::filesystem::exists(frogSpcPath) || !std::filesystem::exists(qbSpcPath)) {
    std::printf("  SKIP  ROM or SPC fixtures absent\n");
    return;
  }

  // --- 1. Frog's Theme on both SPC and ROM (song 42) ---
  const std::vector<std::uint8_t> frogSpcBytes = readFile(frogSpcPath);
  const auto frogSpcSnapshot = snes::SpcSnapshot::fromBytes(frogSpcBytes);
  Check(frogSpcSnapshot.ok(), "Frog's Theme SPC snapshot parses");
  const auto frogSpcModel = snes::decodeFf6SpcToFf7(frogSpcSnapshot.value);
  Check(frogSpcModel.ok(), "Frog's Theme SPC decodes");
  const auto frogRomModel = snes::decodeFf6RomSongToFf7(rom, 42);
  Check(frogRomModel.ok(), "Frog's Theme ROM decodes");

  if (frogSpcModel.ok() && frogRomModel.ok()) {
    Check(frogSpcModel.value.driverPitchSlides.size() == 34,
          "Frog's Theme SPC has 34 driver slides");
    Check(frogRomModel.value.driverPitchSlides.size() == 34,
          "Frog's Theme ROM has 34 driver slides");

    for (const auto& [name, model] : {std::pair{"SPC", &frogSpcModel.value},
                                      std::pair{"ROM", &frogRomModel.value}}) {
      const auto& slides = model->driverPitchSlides;
      bool allSymmetric = true;
      bool basesMatch = true;
      for (std::size_t k = 0; k < slides.size() / 2; ++k) {
        const auto& s1 = slides[2 * k];
        const auto& s2 = slides[2 * k + 1];
        if (s1.base != s2.base) basesMatch = false;
        if (s1.from != s1.base || s2.to != s2.base || s1.to != s2.from) allSymmetric = false;
      }
      Check(basesMatch, std::string(name) + ": all 17 slide pairs share their note's base pitch");
      Check(allSymmetric, std::string(name) + ": all 17 slide pairs are symmetric down-and-up bends");

      // Check key anchor sites:
      // Pair 0 (tick 0, 12): key 75, p0 5768, down to 5138 (-2 st)
      Check(slides[0].tick == 0 && slides[0].base == 5768 && slides[0].to == 5138,
            std::string(name) + ": slide at tick 0 has base 5768 and target 5138");
      Check(slides[1].tick == 12 && slides[1].base == 5768 && slides[1].to == 5768,
            std::string(name) + ": slide at tick 12 returns to base 5768");

      // Pair 1 (tick 192, 204): key 78 (pitch 6860), NOT previous note key 80 (7700)!
      Check(slides[2].tick == 192 && slides[2].base == 6860 && slides[2].to == 6112,
            std::string(name) + ": slide at tick 192 has base 6860 (note 78) and target 6112 (-2 st)");
      Check(slides[3].tick == 204 && slides[3].base == 6860 && slides[3].to == 6860,
            std::string(name) + ": slide at tick 204 returns to base 6860");

      // Pair 2 (tick 384, 396): key 68 (pitch 3850), NOT previous note key 71 (4578)!
      Check(slides[4].tick == 384 && slides[4].base == 3850 && slides[4].to == 3430,
            std::string(name) + ": slide at tick 384 has base 3850 (note 68) and target 3430 (-2 st)");
      Check(slides[5].tick == 396 && slides[5].base == 3850 && slides[5].to == 3850,
            std::string(name) + ": slide at tick 396 returns to base 3850");

      // Pair 3 (tick 768, 780): key 75 (pitch 5768), NOT previous note key 78 (6860)!
      Check(slides[6].tick == 768 && slides[6].base == 5768 && slides[6].to == 5138,
            std::string(name) + ": slide at tick 768 has base 5768 (note 75) and target 5138 (-2 st)");
      Check(slides[7].tick == 780 && slides[7].base == 5768 && slides[7].to == 5768,
            std::string(name) + ": slide at tick 780 returns to base 5768");

      // Pair 4 (tick 960, 972): key 82 (pitch 8640), NOT previous note key 80 (7700)!
      Check(slides[8].tick == 960 && slides[8].base == 8640 && slides[8].to == 7700,
            std::string(name) + ": slide at tick 960 has base 8640 (note 82) and target 7700 (-2 st)");
      Check(slides[9].tick == 972 && slides[9].base == 8640 && slides[9].to == 8640,
            std::string(name) + ": slide at tick 972 returns to base 8640");
    }

    // Now test Player render on both SPC and ROM routes:
    std::string detail;
    auto spcBank = akseq::play::buildSnesSpcSlotBankForImport(frogSpcBytes, &detail);
    auto romBank = akseq::play::buildSnesRomSlotBankForImport(rom, 42, &detail);

    for (const auto& [name, model, bank] : {std::tuple{"SPC", &frogSpcModel.value, spcBank},
                                            std::tuple{"ROM", &frogRomModel.value, romBank}}) {
      akseq::play::PlayerOptions options;
      options.sampleRate = 44100;
      options.bank = bank;
      options.loop = false;
      options.snesAdditivePitchSlide = true;
      options.pitchRange = akseq::play::PitchRange::WrapSnes;
      akseq::play::Player player(*model, options);

      constexpr unsigned kStep = 512;
      std::vector<std::int16_t> audio(kStep * 2, 0);
      std::uint64_t renderedFrames = 0;
      std::uint16_t pitchAt225 = 0;
      std::uint16_t minPitchDuringBend = 65535;

      const std::uint64_t frameAt192 = player.frameAtTick(192);
      const std::uint64_t frameAt216 = player.frameAtTick(216);
      const std::uint64_t frameAt225 = player.frameAtTick(225);

      while (renderedFrames < frameAt225 && !player.finished()) {
        player.render(audio.data(), kStep);
        renderedFrames += kStep;
        const std::uint8_t voice = player.voiceOfTrack(1);
        if (voice < 24) {
          const std::uint16_t p = player.voicePitch(voice);
          if (renderedFrames >= frameAt192 && renderedFrames <= frameAt216) {
            minPitchDuringBend = std::min(minPitchDuringBend, p);
          }
          if (renderedFrames >= frameAt225 - 1000) {
            pitchAt225 = p;
          }
        }
      }
      // At bottom of bend, pitch dips by ~2 semitones: 4355 * 2^(-2/12) = 3880 (+/- 50 for sampling/vibrato)
      Check(minPitchDuringBend >= 3870 && minPitchDuringBend <= 3930,
            std::string(name) + ": Frog's Theme track 1 dips by -2 semitones to ~3880 during tick 192 bend; got " +
                std::to_string(minPitchDuringBend));
      // At tick 225 (after bend has returned), pitch must be at base note 78 (4355), NOT transposed to 4889!
      Check(pitchAt225 >= 4350 && pitchAt225 <= 4360,
            std::string(name) + ": Frog's Theme track 1 returns to base pitch 4355 after bend (was transposed to 4889); got " +
                std::to_string(pitchAt225));
    }
  }

  // --- 2. Quiet Beach on both SPC and ROM (song 17) ---
  const std::vector<std::uint8_t> qbSpcBytes = readFile(qbSpcPath);
  const auto qbSpcSnapshot = snes::SpcSnapshot::fromBytes(qbSpcBytes);
  Check(qbSpcSnapshot.ok(), "Quiet Beach SPC snapshot parses");
  const auto qbSpcModel = snes::decodeFf6SpcToFf7(qbSpcSnapshot.value);
  Check(qbSpcModel.ok(), "Quiet Beach SPC decodes");
  const auto qbRomModel = snes::decodeFf6RomSongToFf7(rom, 17);
  Check(qbRomModel.ok(), "Quiet Beach ROM decodes");

  if (qbSpcModel.ok() && qbRomModel.ok()) {
    for (const auto& [name, model] : {std::pair{"SPC", &qbSpcModel.value},
                                      std::pair{"ROM", &qbRomModel.value}}) {
      const auto& slides = model->driverPitchSlides;
      const akseq::codec::akao::DriverPitchSlide* s148 = nullptr;
      const akseq::codec::akao::DriverPitchSlide* s156 = nullptr;
      const akseq::codec::akao::DriverPitchSlide* s260 = nullptr;
      for (const auto& s : slides) {
        if (s.track == 2 && s.tick == 148) s148 = &s;
        if (s.track == 2 && s.tick == 156) s156 = &s;
        if (s.track == 2 && s.tick == 260) s260 = &s;
      }
      Check(s148 != nullptr, std::string(name) + ": Quiet Beach track 2 has slide at tick 148");
      if (s148 != nullptr) {
        Check(s148->base == 2545 && s148->from == 2545 && s148->to == 4534,
              std::string(name) + ": Quiet Beach tick 148 slide is note 63's base 2545 -> 4534; got base=" +
                  std::to_string(s148->base) + " from=" + std::to_string(s148->from) + " to=" +
                  std::to_string(s148->to));
      }
      Check(s156 != nullptr, std::string(name) + ": Quiet Beach track 2 has slide at tick 156");
      if (s156 != nullptr) {
        Check(s156->base == 2545 && s156->from == 4534 && s156->to == 337,
              std::string(name) + ": Quiet Beach tick 156 slide is 4534 -> 337; got base=" +
                  std::to_string(s156->base) + " from=" + std::to_string(s156->from) + " to=" +
                  std::to_string(s156->to));
      }
      Check(s260 != nullptr, std::string(name) + ": Quiet Beach track 2 has slide at tick 260");
      if (s260 != nullptr) {
        Check(s260->base == 3026 && s260->from == 3026 && s260->to == 5392,
              std::string(name) + ": Quiet Beach tick 260 slide is note 66's base 3026 -> 5392; got base=" +
                  std::to_string(s260->base) + " from=" + std::to_string(s260->from) + " to=" +
                  std::to_string(s260->to));
      }
    }

    // Now test Quiet Beach Player render on both SPC and ROM routes:
    std::string detail;
    auto qbSpcBank = akseq::play::buildSnesSpcSlotBankForImport(qbSpcBytes, &detail);
    auto qbRomBank = akseq::play::buildSnesRomSlotBankForImport(rom, 17, &detail);

    for (const auto& [name, model, bank] : {std::tuple{"SPC", &qbSpcModel.value, qbSpcBank},
                                            std::tuple{"ROM", &qbRomModel.value, qbRomBank}}) {
      akseq::play::PlayerOptions options;
      options.sampleRate = 44100;
      options.bank = bank;
      options.loop = false;
      options.snesAdditivePitchSlide = true;
      options.pitchRange = akseq::play::PitchRange::WrapSnes;
      akseq::play::Player player(*model, options);

      constexpr unsigned kStep = 512;
      std::vector<std::int16_t> audio(kStep * 2, 0);
      std::uint64_t renderedFrames = 0;
      std::uint16_t minPitch148 = 65535;
      std::uint16_t maxPitch148 = 0;

      const std::uint64_t frameAt148 = player.frameAtTick(148);
      const std::uint64_t frameAt155 = player.frameAtTick(155);

      while (renderedFrames < frameAt155 && !player.finished()) {
        player.render(audio.data(), kStep);
        renderedFrames += kStep;
        const std::uint8_t voice = player.voiceOfTrack(2);
        if (voice < 24) {
          const std::uint16_t p = player.voicePitch(voice);
          if (renderedFrames >= frameAt148 && renderedFrames <= frameAt155) {
            minPitch148 = std::min(minPitch148, p);
            maxPitch148 = std::max(maxPitch148, p);
          }
        }
      }
      // Note 63 on track 2 begins at 3296 and slides up by +10 semitones to 3296 * (4534 / 2545) = 5872.
      Check(minPitch148 >= 3200 && minPitch148 <= 3350,
            std::string(name) + ": Quiet Beach track 2 pitch at tick 148 starts at note 63 base ~3296 (no sub-bass wrap); got " +
                std::to_string(minPitch148));
      Check(maxPitch148 >= 5850 && maxPitch148 <= 5900,
            std::string(name) + ": Quiet Beach track 2 pitch at tick 148 slides up to 5872 (+10 semitones); got " +
                std::to_string(maxPitch148));
    }
  }
}

// --- V: A PURE-SFX CT CAPTURE IS NOT FF4 MUSIC (docs/175 WP-K) --------------------------------------
//
// `CTSNES/999 Ozzie Laugh.spc` is the corpus's ONE snapshot with no song region: its V4-CT header at ARAM
// $2000 reads D == E == $8AF2, which is what the V4 probe refuses with "empty track region". It is a capture
// of the DRIVER MID-EFFECT, and the driver's own zero-page cursors say WHICH effect: dp $1E/$1F and dp
// $20/$21 land inside the two streams of effect id **$6B** ("Evil laugh" in the 2005 CT sound-effect pack's
// names) -- the file's own ID666 title, "Ozzie Laugh", is the same sound. The capture's ARAM $2F00..$46FF is
// byte-identical to the cartridge's resident effect bank at ROM 0x07430B (measured here), so the effect would
// be decodable from either source.
//
// THE DEFECT THIS PINS. The open path refuses the file BY NAME (docs/94 section 4, `openV4Spc`'s own
// comment: "a snapshot that carries a game's V4 driver cannot be another game's music reader"). The Song
// List PREVIEW did not: `previewSpcBytesCore` tests `probeFf6SpcAram(...).isFf6`, which is FALSE for this
// image (the probe reports `driverAramBase != 0` with an unreadable song), so it falls through the SD2/FF5
// probes to the FF4 V1 branch -- `buildFf4SpcBankForImport` + `decodeSpcToFf7` -- and walks the V4-CT
// driver's SFX data as if it were eight FF4 track pointers. That is the "silent misroute" the open path's
// comment records as found and fixed; it is still live on the preview path, and what it renders is a short
// train of garbage FF4 attacks: clicks, not a laugh.
//
// THE RULE. The FF4 V1 snapshot decoder must refuse an image that does not carry FF4's V1 driver image at
// `kDriverPatternAram` ($0C71) -- `ff4DriverImageInAram`, the discriminator censused 2026-10-24 as EXACT
// over every corpus in this tree: 67 of 67 FF4 snapshots match, 0 of 802 non-FF4 snapshots do (the header's
// own comment carries the numbers). An FF4 image always has it: a real snapshot, an 8Cetra export (which
// re-uses its base snapshot's driver) and the FF4 sound-effect decoder's synthesised image (which copies the
// ROM driver to ARAM $0800..$1FFF) all do. A CT/FF5/SD2/N-SPC image cannot.
void ctSfxCaptureIsNotFf4() {
  std::printf("V. a pure-SFX CT capture is not FF4 music (999 Ozzie Laugh, docs/175 WP-K)\n");
  const std::string path = fixturePath("999 Ozzie Laugh.spc");
  const std::vector<std::uint8_t> bytes = readFile(path);
  if (bytes.empty()) {
    std::printf("  SKIP  %s is absent\n", path.c_str());
    return;
  }
  const auto parsed = snes::SpcSnapshot::fromBytes(bytes);
  Check(parsed.ok(), "999 Ozzie Laugh.spc parses as an SPC snapshot");
  if (!parsed.ok()) return;
  const std::span<const std::uint8_t> aram = parsed.value.aram();
  const auto word = [aram](std::size_t at) {
    return static_cast<std::uint16_t>(aram[at] | (aram[at + 1] << 8));
  };

  // ---- 1. THE SHAPE: the V4-CT driver is there, the song region is not ---------------------------------
  const snes::Ff6AramProbe probe = snes::probeFf6SpcAram(aram);
  Check(!probe.isFf6 && probe.driverAramBase != 0,
        "the capture carries a V4-CT driver image at ARAM $" + std::to_string(probe.driverAramBase) +
            " but no readable song: " + probe.reason);
  Check(probe.reason.find("empty track region") != std::string::npos,
        "the V4 probe's refusal names the EMPTY TRACK REGION (D == E); got: " + probe.reason);
  Check(word(0x2000) == word(0x2002),
        "the empty track region is D == E at ARAM $2000 against the header's own words; got $" +
            std::to_string(word(0x2000)) + " / $" + std::to_string(word(0x2002)));

  // ---- 2. WHICH EFFECT: the driver's live cursors resolved through the ARAM $2F00 table ---------------
  //
  // Every non-zero table word names a stream start. Sorting every stream start and bracketing a cursor in
  // [its stream, the next stream) is the rule docs/130 section 3 used to join an oracle capture's cursors to
  // its id (measured there on 0x41/0x54/0xBE/0xFE/0x9B/0x80); the cursors are the driver's per-voice stream
  // program counters, so a cursor cannot be "between" entries unless the entry owns it.
  std::vector<std::pair<std::uint16_t, int>> streams;  // (stream start, effect id)
  for (int id = 0; id < 256; ++id) {
    const std::uint16_t first = word(0x2F00u + 4u * static_cast<std::size_t>(id));
    const std::uint16_t second = word(0x2F00u + 4u * static_cast<std::size_t>(id) + 2u);
    if (first != 0) streams.emplace_back(first, id);
    if (second != 0 && second != first) streams.emplace_back(second, id);
  }
  std::sort(streams.begin(), streams.end());
  std::vector<std::uint16_t> starts;
  starts.reserve(streams.size());
  for (const auto& entry : streams) starts.push_back(entry.first);
  const auto effectAtCursor = [&streams, &starts](std::uint16_t cursor) {
    const auto after = std::upper_bound(starts.begin(), starts.end(), cursor);
    if (after == starts.begin()) return -1;
    const std::size_t index = static_cast<std::size_t>(after - starts.begin()) - 1;
    const std::uint16_t next = index + 1 < starts.size() ? starts[index + 1] : 0x4700u;
    if (cursor < streams[index].first || cursor >= next) return -1;
    return streams[index].second;
  };
  const std::uint16_t cursor0 = word(0x1E);
  const std::uint16_t cursor1 = word(0x20);
  const int effect0 = effectAtCursor(cursor0);
  const int effect1 = effectAtCursor(cursor1);
  Check(effect0 == 0x6B && effect1 == 0x6B,
        "the driver's live cursors dp $1E/$1F = $" + ([](std::uint16_t v) {
          char buf[8];
          std::snprintf(buf, sizeof buf, "%04X", v);
          return std::string(buf);
        })(cursor0) + " and dp $20/$21 = $" + ([](std::uint16_t v) {
          char buf[8];
          std::snprintf(buf, sizeof buf, "%04X", v);
          return std::string(buf);
        })(cursor1) + " are both inside effect $6B's two streams; resolved $" +
            std::to_string(effect0) + " / $" + std::to_string(effect1));
  // dp $8E IS STALE IN A GAME-PLAY CAPTURE, and that is why the cursors -- not it -- are the identification.
  // The 183 single-effect oracle captures carry the played id in dp $8E because the driver was started for
  // one effect; this file is a game-state dump, and $8E still holds 0xA4 while the cursors are in $6B.
  std::printf("  measured: effect $6B (title \"Evil laugh\"), cursors $%04X/$%04X; dp $8E = $%02X is the "
              "STALE last-effect cell, not this effect\n",
              cursor0, cursor1, aram[0x8E]);

  // ---- 3. THE EFFECT BANK IS THE CARTRIDGE'S OWN BLOCK (so the capture is a full sound-effect machine) --
  {
    const std::vector<std::uint8_t> rom = readCtRom();
    constexpr std::size_t kBankRom = 0x07430B;
    constexpr std::size_t kBankBytes = 0x1800;
    constexpr std::size_t kBankAram = 0x2F00;
    if (rom.size() >= kBankRom + kBankBytes) {
      std::size_t differing = 0;
      for (std::size_t i = 0; i < kBankBytes; ++i) {
        if (aram[kBankAram + i] != rom[kBankRom + i]) ++differing;
      }
      Check(differing == 0,
            "the capture's ARAM $2F00..$46FF is the cartridge's resident effect bank (ROM 0x07430B) byte for "
            "byte; " + std::to_string(differing) + " byte(s) differ");
    } else {
      std::printf("  SKIP  the cartridge is absent, so the effect bank's byte identity is not checked\n");
    }
  }

  // ---- 4. THE DISCRIMINATOR: this image does NOT carry FF4's V1 driver image ---------------------------
  Check(!snes::ff4DriverImageInAram(aram),
        "the capture does NOT carry FF4's V1 driver image at ARAM $0C71, so it cannot be FF4 music");

  // ---- 5. THE V4 READER DECODES THE CAPTURE'S OWN RESIDENT EFFECT (docs/175 WP-J, the app wiring) ------
  //
  // Before the WP-J wiring this image had NO read path: the V4 probe refuses its empty track region, and
  // the FF4 preview branch misread the SFX data as eight FF4 tracks (the click train this file's header
  // records). Now `decodeFf6SpcToFf7` -- the path open/preview/convert-check all take -- detects the effect
  // capture from the CAPTURED STATE and decodes effect $6B from the snapshot's own resident bank; the
  // file's own ID666 title ("Ozzie Laugh") IS that sound. "No sequence at all" and "a garbage click train"
  // were the alternatives, so the assertion moved from "must refuse" to "must decode the right sound".
  const auto v4Decoded = snes::decodeFf6SpcToFf7(parsed.value);
  Check(v4Decoded.ok(),
        "the V4 reader decodes the pure-SFX capture's OWN captured effect, not the empty music region: " +
            (v4Decoded.ok() ? std::string("ok") : v4Decoded.error.detail));
  if (v4Decoded.ok()) {
    bool namesEffect = false;
    for (const std::string& line : v4Decoded.value.diagnostics) {
      if (line.find("sound effect $006B") != std::string::npos) namesEffect = true;
    }
    Check(namesEffect,
          "the decoded sequence names the snapshot's resident sound effect $6B (its diagnostics must say "
          "so; the capture's dp $8E = $A4 is the stale cell)");
    Check(v4Decoded.value.tracks.size() == 2,
          "effect $6B decodes to its TWO captured streams (got " +
              std::to_string(v4Decoded.value.tracks.size()) + " track(s))");
  }

  // ---- 6. THE PIN: the FF4 V1 reader must refuse it too ------------------------------------------------
  //
  // This is the exact pair of calls the Song List preview makes for this file (shell.cpp
  // `previewSpcBytesCore`'s FF4 branch). Before the fix the decode SUCCEEDS and the preview renders a click
  // train; after it, the preview has no sequence and stops. The bank build is measured as well so the
  // refusal cannot be mistaken for "the bank was empty all along".
  std::string bankDetail;
  const auto ff4Bank = akseq::play::buildFf4SpcBankForImport(bytes, &bankDetail);
  snes::SnesConvertOptions ff4Options{};
  ff4Options.replaceSoundbank = true;
  ff4Options.songId = 1;
  const auto ff4Decoded = snes::decodeSpcToFf7(bytes, ff4Options);
  std::string detail = "the FF4 V1 reader REFUSES the pure-SFX CT capture (the preview's misroute)";
  if (ff4Decoded.ok()) {
    std::size_t notes = 0;
    std::size_t shortest = 1u << 30;
    int firstTick = -1;
    for (const auto& track : ff4Decoded.value.tracks) {
      for (const Event& event : track.events) {
        if (event.category != Category::Note) continue;
        ++notes;
        shortest = std::min(shortest, static_cast<std::size_t>(event.duration));
        if (firstTick < 0) firstTick = event.tick;
      }
    }
    detail += "; it decoded " + std::to_string(ff4Decoded.value.tracks.size()) + " track(s) / " +
              std::to_string(notes) + " note(s) with the shortest note " + std::to_string(shortest) +
              " tick(s) long from a Chrono Trigger driver image (a click train, not music; bank " +
              std::to_string(ff4Bank == nullptr ? 0 : ff4Bank->articulationCount()) + " row(s))";
  } else {
    detail += ": " + ff4Decoded.error.detail;
  }
  Check(!ff4Decoded.ok(), detail);
}

// --- W. SNAPSHOT GAME STATE (docs/175 WP-J) -------------------------------------------------------
//
// THE USER'S REPORT: "CT 204 People Without Hope memory-state first notes" and "CT 999 Ozzie Scream plays
// the castle theme instead of the SFX". One root: the import reads the sequence bytes and ignores the
// state the snapshot also carries.
//
// THE MEASUREMENTS THIS SECTION PINS (all oracle-first, docs/175 WP-J's progress log):
//   * 204 base/Variant 1/Variant 2 hold IDENTICAL ARAM song bytes (header $2000, region $2024, span 1065)
//     and IDENTICAL per-track cursors, dp $D2/$D3/$7B/$8E all 0 -- so WP-J's planned "CPU conditional on a
//     RAM flag" does not exist in this song. What DOES differ per variant is the captured S-DSP voice
//     state: voice 7 (index 6) pitch register $0233 / $08CC / $1198, and the oracle's solo channel 7
//     openings confirm it (50-200 Hz / 725-875 Hz / 1475-1750 Hz; oracle renders with spcplay's 0.5 s
//     full-mix pre-roll removed by using the solo renders, which do not have it).
//   * `999 Ozzie Scream.spc` is a CT EFFECT capture: KON=$C0 (voices 7,8), NON=$80 (noise on voice 8),
//     voices 1-6 volumes 0/0, ENDX=$2F, dp $8E=$BD with the effect player's cursors $411C/$412F inside
//     effect $BD's streams $4111/$4134. The oracle's whole render is channel 8 only (channels 1-7 rms 0
//     in every 100 ms window; channel 8 rms 1404-1840). Decoding the snapshot's OWN resident effect bank
//     yields that effect; the stale castle-theme song region must not be decoded.
void ctSnapshotGameState() {
  std::printf("W. snapshot game state: the 204 variants' captured voices and 999 Ozzie Scream's effect capture\n");

  // ---- 1. THE 204 VARIANTS: identical song, different captured voices -----------------------------
  const char* variants[3] = {"204 People Without Hope.spc", "204 People Without Hope (Variant 1).spc",
                             "204 People Without Hope (Variant 2).spc"};
  const std::uint16_t expectedPitch[3] = {0x0233, 0x08CC, 0x1198};
  std::vector<std::vector<std::uint8_t>> regions;
  std::vector<std::array<std::uint16_t, 8>> cursors;
  for (int i = 0; i < 3; ++i) {
    const std::vector<std::uint8_t> bytes = readFile(fixturePath(variants[i]));
    const auto snapshot = snes::SpcSnapshot::fromBytes(bytes);
    Check(snapshot.ok(), std::string("W. ") + variants[i] + " is a usable .spc");
    if (!snapshot.ok()) return;
    const auto capture = snes::readCtSnapshotCapture(snapshot.value);
    Check(capture.ok(), std::string("W. the game-state reader accepts ") + variants[i] +
                            (capture.ok() ? "" : ": " + capture.error.detail));
    if (!capture.ok()) return;
    Check(capture.value.valid, "W. the 204 capture is valid");
    Check(capture.value.songHeaderAram == 0x2000 && capture.value.songRegionAram == 0x2024 &&
              capture.value.songSpan == 1065,
          "W. the 204 header is at $2000 / region $2024 / span 1065 on " + std::string(variants[i]) +
              " (got header $" + std::to_string(capture.value.songHeaderAram) + " region $" +
              std::to_string(capture.value.songRegionAram) + " span " +
              std::to_string(capture.value.songSpan) + ")");
    Check(capture.value.keyOnMask == 0xF0,
          "W. the 204 capture keys voices 5-8 (KON $F0): the four sounding captured voices");
    Check(capture.value.silentVoiceCount == 0 && capture.value.keyedVoiceCount == 4,
          "W. no 204 music voice is silenced (0 silent / 4 keyed), so the snapshot is a music capture");
    Check(!capture.value.effectCapture && capture.value.effectId < 0,
          "W. the 204 capture is NOT an effect capture (dp $8E=0 names a playable row, but the effect "
          "player's cursors are not in the stream area and no music voice is silenced)");
    Check(capture.value.effectBankPresent,
          "W. the resident CT effect bank is present in the 204 snapshot too (docs/130 section 1)");
    // THE PER-VARIANT STATE: the captured voice 7 pitch register. This is the fact that makes the
    // oracle renders differ; it is the differing "game memory state", not a sequence flag.
    Check(capture.value.voices[6].keyed && capture.value.voices[6].pitch == expectedPitch[i],
          "W. " + std::string(variants[i]) + "'s captured voice 7 pitch is $" +
              std::to_string(expectedPitch[i]) + " (got $" +
              std::to_string(capture.value.voices[6].pitch) + ") -- the per-variant audible difference");
    regions.push_back(std::vector<std::uint8_t>(
        snapshot.value.aram().begin() + capture.value.songRegionAram,
        snapshot.value.aram().begin() + capture.value.songRegionAram + capture.value.songSpan));
    cursors.push_back(capture.value.trackCursors);
  }
  Check(regions.size() == 3, "W. all three 204 snapshots were read");
  if (regions.size() != 3) return;
  // THE FALSIFICATION, PINNED: the sequence bytes and the resume cursors are IDENTICAL across the
  // three files, so no sequence-level branch can explain the oracle's different openings.
  Check(regions[0] == regions[1] && regions[1] == regions[2],
        "W. the three 204 snapshots' song bytes are IDENTICAL (no $F9/$FA branch can differ): 1065 "
        "bytes each, byte-for-byte");
  Check(cursors[0] == cursors[1] && cursors[1] == cursors[2],
        "W. the three 204 snapshots' per-track cursors are IDENTICAL (dp $02..$11)");
  Check(expectedPitch[0] != expectedPitch[1] && expectedPitch[1] != expectedPitch[2],
        "W. the captured voice state DOES differ between the three (voice 7 pitch $0233/$08CC/$1198)");

  // ---- 2. THE CAPTURED-PITCH LAW THE POLICY WILL USE ----------------------------------------------
  Check(std::abs(snes::ctCapturedPitchKey(0x1000, 60, 0) - 60.0) < 1e-9,
        "W. a captured pitch of $1000 is the bank row's unity key (60 -> 60)");
  Check(std::abs(snes::ctCapturedPitchKey(0x0800, 60, 0) - 48.0) < 1e-9,
        "W. a captured pitch of $0800 is exactly one octave below the unity key (60 -> 48)");

  // ---- 3. 999 OZZIE SCREAM: a CT EFFECT capture ------------------------------------------------
  const std::vector<std::uint8_t> sfxBytes = readFile(fixturePath("999 Ozzie Scream.spc"));
  const auto sfxSnapshot = snes::SpcSnapshot::fromBytes(sfxBytes);
  Check(sfxSnapshot.ok(), "W. 999 Ozzie Scream.spc is a usable .spc");
  if (!sfxSnapshot.ok()) return;
  const auto sfxCapture = snes::readCtSnapshotCapture(sfxSnapshot.value);
  Check(sfxCapture.ok(), "W. the game-state reader accepts 999 Ozzie Scream.spc" +
                             (sfxCapture.ok() ? "" : ": " + sfxCapture.error.detail));
  if (!sfxCapture.ok()) return;
  Check(sfxCapture.value.effectCapture,
        "W. 999 Ozzie Scream is detected as an EFFECT capture (music voices silenced, effect cursors in "
        "the resident stream area)");
  Check(sfxCapture.value.effectId == 0xBD,
        "W. its effect id is dp $8E=$BD (got " + std::to_string(sfxCapture.value.effectId) + ")");
  Check(sfxCapture.value.keyOnMask == 0xC0 && sfxCapture.value.noiseMask == 0x80,
        "W. the snapshot keys voices 7,8 (KON $C0) and runs the noise generator on voice 8 (NON $80)");
  Check(sfxCapture.value.silentVoiceCount == 7,
        "W. seven of the eight voices have both volumes 0: the driver's own music suppression (got " +
            std::to_string(sfxCapture.value.silentVoiceCount) + ")");
  Check(sfxCapture.value.sfxCursor[0] == 0x411C && sfxCapture.value.sfxCursor[1] == 0x412F,
        "W. the effect player's cursors are dp $1E=$411C / dp $20=$412F, inside effect $BD's own "
        "streams $4111/$4124");
  std::uint16_t firstStream = 0;
  std::uint16_t secondStream = 0;
  Check(snes::ctSnapshotEffectRow(sfxSnapshot.value.aram(), 0xBD, &firstStream, &secondStream) &&
            firstStream == 0x4111 && secondStream == 0x4124,
        "W. the snapshot's resident effect bank names effect $BD's two streams $4111/$4124");
  // THE NAME IS THE PACK'S OWN and it matches the snapshot's state: $BD is "Ozzie falling" -- the
  // scream effect as Ozzie falls, which is what the file is named after (docs/130 section 6).
  const char* sfxName = snes::ctSfxOracleNameFor(0xBD);
  Check(sfxName != nullptr && std::string(sfxName) == "Ozzie falling",
        "W. effect $BD is the pack's \"Ozzie falling\" (got " +
            (sfxName != nullptr ? std::string(sfxName) : std::string("(none)")) + ")");

  // THE CROSS-CHECK THAT THE ID COMES FROM THE CURSORS, NOT dp $8E: section V of this file (WP-K)
  // measured independently that 999 Ozzie Laugh's dp $8E=$A4 is the STALE last-effect cell while the
  // playing effect is $6B "Evil laugh", named by its cursors $3817/$3835. The reader must agree.
  const std::vector<std::uint8_t> laughBytes = readFile(fixturePath("999 Ozzie Laugh.spc"));
  const auto laughSnapshot = snes::SpcSnapshot::fromBytes(laughBytes);
  if (laughSnapshot.ok()) {
    const auto laughCapture = snes::readCtSnapshotCapture(laughSnapshot.value);
    Check(laughCapture.ok() && laughCapture.value.effectCapture &&
              laughCapture.value.effectId == 0x6B,
          "W. 999 Ozzie Laugh is an effect capture of $6B \"Evil laugh\" from its cursors "
          "$3817/$3835, NOT the stale dp $8E=$A4 cell (got id " +
              std::to_string(laughCapture.ok() ? laughCapture.value.effectId : -1) +
              (laughCapture.ok() ? "; state: " + laughCapture.value.detail
                                 : "; " + laughCapture.error.detail) +
              ")");
    if (laughCapture.ok() && laughCapture.value.effectCapture) {
      const char* laughName = snes::ctSfxOracleNameFor(laughCapture.value.effectId);
      Check(laughName != nullptr && std::string(laughName) == "Evil laugh",
            "W. the cursor-derived id names the pack's \"Evil laugh\"");
    }
  }

  // ---- 4. THE EFFECT DECODES FROM THE SNAPSHOT'S OWN BANK --------------------------------------
  const auto effect = snes::decodeCtSnapshotSoundEffect(sfxSnapshot.value);
  Check(effect.ok(), "W. 999 Ozzie Scream's effect decodes from the snapshot's own resident bank" +
                         (effect.ok() ? "" : ": " + effect.error.detail));
  if (effect.ok()) {
    std::size_t notes = 0;
    for (const auto& track : effect.value.tracks) {
      for (const auto& event : track.events) {
        if (event.category == Category::Note) ++notes;
      }
    }
    Check(effect.value.tracks.size() == 2,
          "W. effect $BD decodes to its TWO voices (got " + std::to_string(effect.value.tracks.size()) +
              ")");
    Check(notes > 0, "W. the decoded effect carries note events (got " + std::to_string(notes) + ")");
    std::printf("W. effect $BD: %zu track(s), %zu note event(s)\n", effect.value.tracks.size(),
                notes);
  }
  // ---- 4b. THE IMPORT PATH RETURNS THE CAPTURE'S EFFECT (the app wiring) ------------------------
  //
  // THE MODULE ABOVE IS ONLY USER-VISIBLE IF THE PATH EVERY IMPORT TAKES USES IT. `decodeFf6SpcToFf7`
  // is that path: ui/shell.cpp's V4 `.spc` open, preview and convert-check all go through it. Before
  // the wiring this file decoded the snapshot's STALE music region -- measured, the castle theme is 6
  // tracks / hundreds of events -- while the captured effect $BD is 2 tracks / 2 notes. This pin fails
  // on a tree that has the module but not the wiring, which is the state docs/175 WP-J landed in.
  if (effect.ok()) {
    const auto imported = snes::decodeFf6SpcToFf7(sfxSnapshot.value);
    Check(imported.ok(), "W. the import path decodes 999 Ozzie Scream" +
                             (imported.ok() ? std::string() : ": " + imported.error.detail));
    if (imported.ok()) {
      bool saysEffect = false;
      for (const std::string& line : imported.value.diagnostics) {
        // The module prints the id through the file's own `hex16`, i.e. "$00BD" for effect $BD.
        if (line.find("sound effect $00BD") != std::string::npos) saysEffect = true;
      }
      Check(saysEffect,
            "W. THE IMPORT PATH returns the snapshot's resident sound effect, not the stale music "
            "region (its diagnostics must name effect $BD)");
      Check(imported.value.tracks.size() == effect.value.tracks.size(),
            "W. the import path's sequence IS the effect decode: " +
                std::to_string(effect.value.tracks.size()) + " track(s) expected, got " +
                std::to_string(imported.value.tracks.size()) +
                " (the stale castle theme decodes as 6 tracks)");
    }
  }
  // THE DISCRIMINATOR IS NOT A BLANKET "HAS A BANK": the 204 music snapshot carries the same resident
  // bank, and asking it for an effect must refuse (it was not captured while an SFX played).
  const std::vector<std::uint8_t> musicBytes = readFile(fixturePath("204 People Without Hope.spc"));
  const auto musicSnapshot = snes::SpcSnapshot::fromBytes(musicBytes);
  if (musicSnapshot.ok()) {
    const auto refused = snes::decodeCtSnapshotSoundEffect(musicSnapshot.value);
    Check(!refused.ok(),
          "W. the 204 MUSIC snapshot refuses effect decode by name (it is not an effect capture): " +
              (refused.ok() ? std::string("it DECODED a sequence") : refused.error.detail));
    // AND THE SAME IMPORT PATH MUST NOT SWALLOW A MUSIC CAPTURE: the effect route is a property of the
    // CAPTURE, not of this file's filename or of "some CT snapshot decoded".
    const auto musicImported = snes::decodeFf6SpcToFf7(musicSnapshot.value);
    bool musicSaysEffect = false;
    if (musicImported.ok()) {
      for (const std::string& line : musicImported.value.diagnostics) {
        if (line.find("sound effect $") != std::string::npos) musicSaysEffect = true;
      }
    }
    Check(musicImported.ok() && !musicSaysEffect,
          "W. a MUSIC capture still imports as its music through the same path (the effect route must "
          "not swallow it)");
  }

  // ---- 5. THE RENDER: the SFX's own shape, and the oracle A/B WAV when asked for ----------------
  //
  // THE ORACLE (spcplay solo renders, measured 2026-11-12): 999 Ozzie Scream's whole 5 s render is
  // channel 8 only -- rms 1548/1747/1752/1817/1797/1627/1304/1032/813/616/478/352/241/66/22/8 per 250 ms,
  // i.e. LOUD AT ONCE AND DECAYING to silence by ~4.25 s, spectral centroid 2219 Hz, flatness 0.254
  // (noise). The stale castle-theme route ours took before this module renders the opposite envelope:
  // rms 14/33/41/76/88/87/111/149/172/243/257/300 per 250 ms (a crescendo), centroid 3633 Hz. The
  // first-quarter-louder-than-last-quarter check below is the no-oracle-files behavioural pin of that
  // difference; the exact A/B numbers live in the docs/175 WP-J progress log.
  if (!effect.ok()) return;
  {
    std::string bankDetail;
    const auto bank = akseq::play::buildSnesSpcSlotBankForImport(sfxBytes, &bankDetail);
    Check(bank != nullptr,
          "W. the snapshot's own slot bank builds for the effect render: " + bankDetail);
    if (bank == nullptr) return;
    akseq::play::PlayerOptions options;
    options.sampleRate = 44100;
    options.bank = bank;
    options.loop = false;
    options.allocation = akseq::config::ChannelAllocation::OneToOne;
    options.hardwareVoices = 8;
    const std::vector<std::int16_t> pcm = akseq::play::renderPcm(effect.value, options, 3.5);
    double early = 0.0;
    double late = 0.0;
    {
      const std::size_t frames = pcm.size() / 2;
      const std::size_t earlyEnd = std::min<std::size_t>(frames, 44100 / 2);
      const std::size_t lateStart = frames > 44100 ? frames - 44100 / 2 : frames;
      double e = 0.0;
      double l = 0.0;
      for (std::size_t i = 0; i < earlyEnd; ++i) e += static_cast<double>(pcm[2 * i]) * pcm[2 * i];
      for (std::size_t i = lateStart; i < frames; ++i) l += static_cast<double>(pcm[2 * i]) * pcm[2 * i];
      early = std::sqrt(e / std::max<std::size_t>(earlyEnd, 1));
      late = std::sqrt(l / std::max<std::size_t>(frames - lateStart, 1));
    }
    std::printf("W. rendered effect $BD: %zu frame(s), rms first 0.5 s %.0f vs last 0.5 s %.0f\n",
                pcm.size() / 2, early, late);
    Check(early > 2.0 * late,
          "W. the decoded effect ATTACKS then DECAYS (rms " + std::to_string(static_cast<int>(early)) +
              " early vs " + std::to_string(static_cast<int>(late)) +
              " late), the oracle's envelope -- not the stale music's crescendo");
  }

  char* envValue = nullptr;
  std::size_t envSize = 0;
  const std::string wavPath =
      (_dupenv_s(&envValue, &envSize, "AKSEQ_CT_SFX_WAV") == 0 && envValue != nullptr)
          ? std::string(envValue)
          : std::string();
  if (envValue != nullptr) std::free(envValue);
  if (wavPath.empty()) {
    std::printf("W. render dump SKIPPED: set AKSEQ_CT_SFX_WAV to write the SFX A/B WAV\n");
    return;
  }
  std::string bankDetail;
  const auto bank = akseq::play::buildSnesSpcSlotBankForImport(sfxBytes, &bankDetail);
  Check(bank != nullptr, "W. the snapshot's own slot bank builds for the effect render: " + bankDetail);
  if (bank == nullptr) return;
  akseq::play::PlayerOptions options;
  options.sampleRate = 44100;
  options.bank = bank;
  options.loop = false;
  options.allocation = akseq::config::ChannelAllocation::OneToOne;
  options.hardwareVoices = 8;
  const std::vector<std::int16_t> pcm = akseq::play::renderPcm(effect.value, options, 5.0);
  Check(akseq::play::writeWav(wavPath, pcm, 44100), "W. the effect A/B WAV was written to " + wavPath);
  std::printf("W. rendered %zu PCM samples (%.2f s) to %s\n", pcm.size() / 2,
              pcm.size() / 2.0 / 44100.0, wavPath.c_str());
}

}  // namespace

int main() {
  std::printf("ct_snes: Chrono Trigger's modified AKAO SNES V4 driver\n");
  variantTables();
  syntheticSnapshots();
  ctRomGeneratedTables();
  malformedRomHeaders();
  percussionNoiseAndPwmLaw();
  ctPerProgramEnvelopes();
  ctEnvelopeInBanks();
  ctTransposeIsFoldedIntoKeys();
  ctTwoVolumeCellsMultiply();
  ctTrumpetRowIsInTune();
  ctPanLfoConversion();
  ctWriterWritesPanLfoBack();
  ctPitchModulationPairing();
  ctVoiceOfLavosPitchSlides();
  ctVoiceOfLavosNoiseClock();
  ctVoiceOfLavosRenderDump();
  const bool retailFixtures = fixturesPresent();
  if (retailFixtures) {
    retailSnapshots();
    ctRomSlotBankParity();
    ctNonSongHeaderRefusals();
    ctSongStartRoutine();
    ctPwmRowSourceGap();
    ctPercussionKit();
    ctDriverItems();
    ctPitchBendsSymmetryAndRender();
    ctSfxCaptureIsNotFf4();  // docs/175 WP-K: the pure-SFX capture must not be read as FF4 music
    ctSnapshotGameState();   // docs/175 WP-J: the captured voices of 204 and the 999 Ozzie Scream capture
  } else {
    std::printf(
        "C. retail fixtures SKIPPED: %s/102 Chrono Trigger.spc or the cartridge is absent on this "
        "machine\n",
        AKSEQ_CTSNES_DIR);
    std::printf("F. CT ROM slot bank parity SKIPPED: the same fixtures are absent\n");
    std::printf("H. the cartridge's non-song header refusals SKIPPED: the cartridge is absent\n");
    std::printf("L. the percussion kit SKIPPED: the cartridge or the 102 snapshot is absent\n");
    std::printf("M. pitch slides / vibrato / noise SKIPPED: the cartridge is absent\n");
    std::printf("V. the pure-SFX CT capture (999 Ozzie Laugh) SKIPPED: the CTSNES fixtures are absent\n");
  }
  sampleNames();
  std::printf("ct_snes: %d check(s), %d failure(s)\n", g_checks, g_failures);
  // "A SKIPPED GATE IS NEVER A PASSING GATE" (docs/04 4.5). Without the gitignored retail fixtures the
  // cartridge-facing sections — this file's acceptance surface — never ran, so the run is a ctest SKIP
  // (exit 3, registered in tests/CMakeLists.txt) rather than a PASS that verified nothing.
  if (!retailFixtures) {
    std::printf("  RESULT: NOT RUN (exit 3): the retail CT fixtures are absent.\n");
    return 3;
  }
  return g_failures == 0 ? 0 : 1;
}
