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
//        * `102 Chrono Trigger.spc` -> 8 tracks, 820 notes with the per-track counts
//          72/120/53/52/324/79/52/68 and endTick 4656. THE ORACLE is VGMTrans v1.3 on the same file:
//          the same 8 tracks, the same 820 notes, the same per-track counts and the same 4656-tick
//          duration at 130.21 BPM. That agreement is what says the CT command table is READ rather than
//          guessed -- the old FF6 table desynchronises the walk at $F9..$FD.
//        * the slot-keyed bank: 17 articulations for SRCN slots 0..39, PROGRAM == SLOT, and the
//          per-slot tuning read from the snapshot's own table at ARAM $1F00 under the project's AKAO
//          SNES law (base key 69).
//        * the cartridge: `probeFf6Rom` identifies it as the CT variant at 0x0724C5 with 95 songs, and
//          ROM song index 24 (whose track region is BYTE-IDENTICAL to `102 Chrono Trigger.spc`'s) decodes
//          to the same 8 tracks / 820 notes / 4656 ticks -- the ROM path and the snapshot path agreeing.
//        * the whole corpus: every CT `.spc` in the tree decodes.
//
// THE FIXTURES ARE GITIGNORED, so section C reports what it skipped and the test still passes on a
// machine without them -- the fixture-free sections are the part that must hold everywhere.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>

#include "akseq/codec/snes/akao_snes_v1.h"  // kBpmPerPeriod: the player's own tempo law
#include "akseq/codec/snes/akao_snes_v4.h"
#include "akseq/codec/snes/akao_snes_v4_convert.h"
#include "akseq/codec/snes/akao_snes_v4_rom.h"
#include "akseq/codec/snes/ct_sample_names.h"
#include "akseq/codec/snes/ff6_spc_encode.h"
#include "akseq/codec/snes/snes_spc.h"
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

SyntheticSong makeSyntheticV4Song(Ff6Variant variant) {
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
    const std::vector<std::size_t> expected = {72, 120, 53, 52, 324, 79, 52, 68};
    Check(notes == expected,
          "per-track notes 72/120/53/52/324/79/52/68 = 820 total (VGMTrans' own per-track counts)");
    std::size_t total = 0;
    for (const std::size_t n : notes) total += n;
    Check(total == 820, "820 notes total, the number VGMTrans exports for the same file");
    Check(sequence.tracks[0].endTick == 4656, "track 0 ends at tick 4656 (VGMTrans' duration)");
    bool allLoop = true;
    for (const auto& track : sequence.tracks) allLoop = allLoop && track.loops;
    Check(allLoop, "all 8 tracks carry their loop point (the source's $F6 back-edge)");
    Check(std::abs(sequenceBpm(sequence) - 130.21) < 0.05,
          "130.2 BPM, VGMTrans' number for this file; got " + std::to_string(sequenceBpm(sequence)));
  }

  // THE BANK: the snapshot's own DIR page keyed by SRCN, with the per-slot tuning applied.
  std::string bankDetail;
  const auto bank = akseq::play::buildSnesSpcSlotBankForImport(spcBytes, &bankDetail);
  Check(bank != nullptr, "the slot-keyed bank builds from the snapshot: " + bankDetail);
  if (bank != nullptr) {
    Check(bank->articulationCount() == 18,
          "18 articulations: the 17 chain samples plus the driver-resident PWM pulse at slot 16");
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
        Check(pwm.frames.size() == 33, "33 duty frames (0.50..0.99) for the Player's LFO");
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
    // the resident PWM slot 16 (loop at byte 9) -- 13 of the 18 rows. Mesen prints the same pairs from the APU.
    Check(recordedLoops == 13,
          "13 of the 18 rows have an interior DIR loop (slots 1-4,6-8,32-35,38 and the PWM slot 16); "
          "got " + std::to_string(recordedLoops));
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
  const std::vector<std::uint8_t> rom = readFile(fixturePath("Chrono Trigger (USA).sfc"));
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
      Check(total == 820, "ROM song index 24 has 820 notes, exactly like the snapshot path");
      Check(sequence.tracks[0].endTick == 4656, "ROM song index 24 ends at tick 4656");
      Check(std::abs(sequenceBpm(sequence) - 130.21) < 0.05,
            "ROM song index 24 converts at 130.2 BPM, got " + std::to_string(sequenceBpm(sequence)));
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
  }
  std::printf("  corpus: %zu .spc file(s), %zu decoded, %zu sound-effect dump(s), %zu failed%s\n",
              files.size(), decoded, silent, failed,
              firstFailure.empty() ? "" : (" (" + firstFailure + ")").c_str());
  Check(files.size() >= 90, "the CT fixture set is the expected size (>= 90 .spc files)");
  Check(failed == 0, "every CT song .spc in the tree decodes with the V4-CT reader");
  Check(silent <= 1,
        "at most the one known SFX-only rip (`999 Ozzie Laugh`) is refused, and only for its empty "
        "song region");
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
  const std::string manifestPath = fixturePath("sample_library.json");
  if (!std::filesystem::exists(manifestPath)) {
    std::printf("  SKIP  CTSNES/sample_library.json is absent (run tools/make_ct_sample_library.py)\n");
    return;
  }
  const std::vector<std::uint8_t> manifestBytes = readFile(manifestPath);
  const std::string manifestText(manifestBytes.begin(), manifestBytes.end());
  Check(manifestText.find("\"ct_sample_01\"") != std::string::npos,
        "the manifest is the generator's CT schema (ct_sample_NN keys)");
  const std::string named = [&] {
    std::string copy = manifestText;
    const std::size_t at = copy.find("\"name\": \"\"");
    if (at != std::string::npos) copy.replace(at, std::strlen("\"name\": \"\""), "\"name\": \"test-name\"");
    return copy;
  }();
  const auto namedRows = akseq::codec::snes::parseCtSampleNames(named);
  Check(namedRows.size() == 1, "naming one row in a copy yields exactly one named entry");
  if (namedRows.size() == 1) {
    const std::string rowSha = namedRows.begin()->first;
    // The row's BRR audition is the payload the app hashes. Read it, hash it, and compare to the row's
    // recorded sha256 -- the join the bank builder relies on.
    const std::string brrPath = std::string(AKSEQ_CTSNES_DIR) + "/../scratch/ct/samples/brr/001.brr";
    const std::vector<std::uint8_t> brr = readFile(brrPath);
    Check(!brr.empty(), "row 1's audition BRR exists");
    if (!brr.empty()) {
      Check(akseq::base::Sha256::hexOf(brr) == rowSha,
            "the SHA-256 of row 1's BRR payload is the manifest's row identity");
    }
  }
}

}  // namespace

int main() {
  std::printf("ct_snes: Chrono Trigger's modified AKAO SNES V4 driver\n");
  variantTables();
  syntheticSnapshots();
  if (fixturesPresent()) {
    retailSnapshots();
  } else {
    std::printf(
        "C. retail fixtures SKIPPED: %s/102 Chrono Trigger.spc or the cartridge is absent on this "
        "machine\n",
        AKSEQ_CTSNES_DIR);
  }
  sampleNames();
  std::printf("ct_snes: %d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
