// Akao Sequencer -- Mega Man X1 (Capcom SNES "V3") `.spc` / ROM reader.
//
// The laws are the shared Capcom V3 laws in `capcom_track_decoder.h`; this file carries the
// cartridge's own addresses, its 43-row shared bank, the resident SFX table and the ROM
// block scan (docs/238). The decoder is the same one MMX2 uses, so the two drivers cannot
// drift apart on note length, key offset, slur or repeat semantics.

#include "akseq/codec/snes/mmx1_spc.h"

#include "capcom_track_decoder.h"
#include "mmx1_rom_per_song_banks.h"

#include "akseq/codec/snes/snes_spc.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>

namespace akseq::codec::snes {
namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;

// ---- the geometry (docs/238 §238.2, measured on the USA Rev 1 image) -----------------
constexpr std::uint16_t kSeqHeader = 0x0DB0;
constexpr std::uint16_t kInstrTable = 0x47AC;
constexpr std::uint16_t kDirBase = 0x4700;
constexpr std::uint16_t kDirPage = 0x47;
constexpr std::uint16_t kBrrBase = 0x48AE;
constexpr int kInstrRows = 43;
constexpr std::uint16_t kSfxTable = 0x1C02;
constexpr std::uint16_t kSfxBank = 0x1C00;
constexpr std::uint32_t kDirEntryBytes = 4;
constexpr std::uint32_t kDirWindowBytes = kInstrRows * kDirEntryBytes;  // 172

// The driver-image anchors (VGMTrans's CapcomSnes patterns; docs/237 §237.3). The BGM
// pattern starts one byte BEFORE the loader's `call` because the MMX1 image carries the
// preceding `ret`; byte 5 is the high half of the address constant and byte 8 the low half.
constexpr std::array<std::uint8_t, 16> kPtnBgmAddress = {
    0x6F, 0x3F, 0xEF, 0x06, 0x8F, 0x0D, 0xA1, 0x8F, 0xAF, 0xA0, 0x3F, 0x82, 0x05, 0x8D, 0x00, 0xDD};
constexpr std::array<std::uint8_t, 16> kMaskBgmAddress = {
    1, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 1, 1};
constexpr std::array<std::uint8_t, 16> kPtnDspInit = {
    0x8D, 0x03, 0xF6, 0x63, 0x04, 0xC5, 0xF2, 0x00,
    0xF6, 0x66, 0x04, 0xC5, 0xF3, 0x00, 0xFE, 0xF2};
constexpr std::array<std::uint8_t, 16> kMaskDspInit = {
    1, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 1};

// THE CARTRIDGE'S SONG NAMES, from the SPC rip that ships beside the ROM. Every one of the
// 33 scanned blocks matches exactly one snapshot's 16-byte header, so the names are the
// rip's own track titles, not a positional guess. Two snapshots alias an existing block
// ("Dr. Light" = Chill Penguin's block, "Test Track" = Title Screen's), so the first name
// in alphabetical SPC order wins. The table is evidence-based (the header IS the block's
// identity); a revised image with a different block order simply reports structural names.
struct Mmx1NamedSong {
  std::array<std::uint8_t, 16> header;
  const char* name;
};
constexpr Mmx1NamedSong kMmx1NamedSongs[] = {
    {{0x0D, 0xC0, 0x0E, 0x10, 0x0E, 0x56, 0x0E, 0x9D, 0x0E, 0xB3, 0x0E, 0xC9, 0x0F, 0x13, 0x0F, 0x14}, "Capcom Logo"},
    {{0x0D, 0xC0, 0x0F, 0x99, 0x10, 0x88, 0x11, 0x6A, 0x12, 0x51, 0x13, 0xAC, 0x14, 0x54, 0x15, 0x50}, "Intro Stage"},
    {{0x0D, 0xC0, 0x0F, 0x11, 0x0F, 0xAD, 0x10, 0x94, 0x11, 0x40, 0x12, 0xAF, 0x13, 0x7D, 0x14, 0x49}, "Sting Chameleon"},
    {{0x0D, 0xC0, 0x0F, 0x8F, 0x10, 0x4D, 0x11, 0x81, 0x12, 0x05, 0x13, 0x4A, 0x13, 0x75, 0x14, 0x58}, "Launch Octopus"},
    {{0x0D, 0xC0, 0x10, 0x02, 0x10, 0xAC, 0x11, 0xA3, 0x13, 0xC2, 0x18, 0x0D, 0x19, 0xDC, 0x1A, 0x84}, "Armored Armadillo"},
    {{0x0D, 0xC0, 0x0F, 0x0A, 0x10, 0x31, 0x11, 0x85, 0x12, 0xEC, 0x14, 0xFA, 0x15, 0x03, 0x16, 0xB8}, "Flame Mammoth"},
    {{0x0D, 0xC0, 0x0F, 0x39, 0x10, 0x6F, 0x12, 0x18, 0x13, 0x5C, 0x14, 0xBD, 0x15, 0x81, 0x16, 0x46}, "Boomer Kuwanger"},
    {{0x0D, 0xC0, 0x0F, 0x32, 0x10, 0x77, 0x12, 0x5C, 0x13, 0xA9, 0x14, 0x71, 0x15, 0x13, 0x15, 0x93}, "Chill Penguin"},
    {{0x0D, 0xC0, 0x10, 0x0B, 0x11, 0x44, 0x11, 0xE3, 0x13, 0x73, 0x14, 0xA3, 0x16, 0x63, 0x17, 0x5E}, "Spark Mandrill"},
    {{0x0D, 0xC0, 0x0E, 0x7A, 0x0F, 0x24, 0x0F, 0xFA, 0x10, 0xAA, 0x11, 0x0A, 0x11, 0xB3, 0x12, 0x4E}, "Storm Eagle"},
    {{0x0D, 0xC0, 0x0E, 0xB7, 0x0F, 0x4A, 0x10, 0x23, 0x11, 0x1B, 0x11, 0x94, 0x12, 0x6F, 0x13, 0x02}, "Sigma Fortress 1"},
    {{0x0D, 0xC0, 0x0F, 0x78, 0x10, 0x27, 0x10, 0xFA, 0x11, 0x87, 0x11, 0xFF, 0x12, 0x89, 0x13, 0xFB}, "Sigma Fortress 2"},
    {{0x0D, 0xC0, 0x0E, 0x47, 0x0E, 0x50, 0x0E, 0x68, 0x0E, 0xD7, 0x0F, 0x67, 0x0F, 0xF6, 0x10, 0x8A}, "Sigma Fortress 3"},
    {{0x0D, 0xC0, 0x0D, 0xF4, 0x0E, 0x15, 0x0E, 0x3E, 0x0E, 0x6A, 0x0E, 0x72, 0x0E, 0x7A, 0x0E, 0xA5}, "Sigma Intro 2"},
    {{0x0D, 0xC0, 0x0E, 0xB0, 0x0F, 0x28, 0x0F, 0xD5, 0x10, 0x45, 0x10, 0xC9, 0x11, 0xAC, 0x12, 0xC2}, "Boss Battle"},
    {{0x0D, 0xC0, 0x0E, 0x77, 0x0F, 0x1E, 0x10, 0x09, 0x10, 0xEE, 0x11, 0x7F, 0x12, 0x11, 0x12, 0xB2}, "Title Screen"},
    {{0x0D, 0xC0, 0x0E, 0x28, 0x0E, 0x33, 0x0E, 0x5D, 0x0E, 0xD7, 0x0F, 0x13, 0x0F, 0x1D, 0x0F, 0x29}, "Stage Select 1"},
    {{0x0D, 0xC0, 0x0E, 0x1E, 0x0E, 0x5D, 0x0E, 0xB2, 0x0E, 0xF9, 0x0F, 0x7D, 0x0F, 0xF8, 0x10, 0x51}, "Boss Defeated"},
    {{0x0D, 0xC0, 0x0E, 0x0E, 0x0E, 0x52, 0x0E, 0x89, 0x0E, 0xC9, 0x0E, 0xF2, 0x0F, 0x19, 0x0F, 0x5D}, "Stage Intro"},
    {{0x0D, 0xC0, 0x0D, 0xDD, 0x0D, 0xF3, 0x0E, 0x09, 0x0E, 0x1D, 0x0E, 0x24, 0x0E, 0x85, 0x0E, 0x8C}, "Sigma Intro 1"},
    {{0x0D, 0xC0, 0x0E, 0x43, 0x0E, 0x70, 0x0E, 0xA7, 0x0E, 0xBF, 0x0E, 0xE8, 0x0F, 0x13, 0x0F, 0x39}, "Sigma Boss Battle"},
    {{0x0D, 0xC0, 0x0E, 0xBD, 0x0E, 0xC3, 0x0E, 0xFE, 0x0F, 0x4D, 0x0F, 0x68, 0x0F, 0x8B, 0x0F, 0x93}, "Zero 1"},
    {{0x0D, 0xC0, 0x0E, 0x7A, 0x0E, 0xCB, 0x0F, 0x2C, 0x0F, 0x70, 0x0F, 0xA7, 0x0F, 0xB5, 0x10, 0x41}, "Zero 2"},
    {{0x0D, 0xC0, 0x0E, 0x1E, 0x0E, 0x2A, 0x0E, 0x6C, 0x0E, 0x99, 0x0E, 0xD7, 0x0E, 0xF1, 0x0E, 0xFE}, "Weapon Screen"},
    {{0x0D, 0xC0, 0x0E, 0x40, 0x0F, 0x93, 0x10, 0x47, 0x10, 0xE1, 0x11, 0x91, 0x11, 0xC0, 0x11, 0xCC}, "Password Screen"},
    {{0x0D, 0xC0, 0x0E, 0x04, 0x0E, 0x59, 0x0E, 0x9B, 0x0E, 0xE2, 0x0F, 0x43, 0x0F, 0x4D, 0x0F, 0x58}, "Stage Select 2"},
    {{0x0D, 0xC0, 0x0E, 0x7D, 0x0E, 0x85, 0x0E, 0xE4, 0x0F, 0x7C, 0x0F, 0xBF, 0x0F, 0xF2, 0x10, 0x37}, "Sigma Battle"},
    {{0x0D, 0xC0, 0x0E, 0x3F, 0x0E, 0x59, 0x0E, 0x78, 0x0E, 0xA0, 0x0E, 0xF9, 0x0F, 0x31, 0x0F, 0x3A}, "Sigma Battle 2"},
    {{0x0D, 0xC0, 0x0E, 0xD4, 0x0F, 0x50, 0x10, 0x37, 0x10, 0xB5, 0x12, 0x0A, 0x13, 0x62, 0x14, 0x7E}, "Ending"},
    {{0x0D, 0xC0, 0x0D, 0xFD, 0x0E, 0x35, 0x0E, 0x3D, 0x0E, 0xA8, 0x0F, 0xED, 0x0F, 0xF7, 0x10, 0x3C}, "Castings"},
    {{0x0D, 0xC0, 0x0E, 0x1B, 0x0E, 0x8F, 0x0E, 0xC8, 0x0E, 0xEE, 0x0F, 0x07, 0x0F, 0x20, 0x0F, 0x38}, "Boss Intro"},
    {{0x0D, 0xC0, 0x0D, 0xF5, 0x0E, 0x0C, 0x0E, 0x15, 0x0E, 0x36, 0x0E, 0x52, 0x0E, 0x72, 0x0E, 0x7B}, "Stigma Defeated"},
    {{0x0D, 0xC0, 0x0E, 0xC1, 0x10, 0x11, 0x11, 0x08, 0x11, 0x6F, 0x11, 0xD5, 0x13, 0x25, 0x13, 0xDF}, "Credits"},
};


[[nodiscard]] std::uint16_t rd16le(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}

[[nodiscard]] std::uint16_t rd16be(const std::uint8_t* p) noexcept {
  return detail::rd16be(p);
}

// A note/rest/command stream is valid when every present track reaches its end, its
// backward goto or the repeat-state spin guard (the same acceptance MMX2 uses).
struct DecodeSummary {
  bool allTerminated = true;
  int presentTracks = 0;
  int notes = 0;
  int loopTracks = 0;
  bool anyCycle = false;
};

[[nodiscard]] DecodeSummary decodeSummary(std::span<const std::uint8_t> aram,
                                          std::uint16_t header) {
  DecodeSummary summary;
  for (int t = 0; t < 8; ++t) {
    const std::uint16_t ptr = rd16be(&aram[static_cast<std::size_t>(header + t * 2)]);
    if (ptr == 0) continue;
    ++summary.presentTracks;
    Track track;
    track.offset = ptr;
    detail::CapcomTrackDecoder d;
    d.aram = aram;
    d.dst = &track;
    detail::decodeCapcomTrack(d);
    if (!d.reachedEnd && !d.reachedLoop && !d.hitCycle && !d.hitGuard) {
      summary.allTerminated = false;
    }
    if (d.reachedLoop) ++summary.loopTracks;
    if (d.hitCycle) summary.anyCycle = true;
    for (const Event& ev : track.events) {
      if (ev.category == Category::Note) ++summary.notes;
    }
  }
  return summary;
}

// THE LANDED MODEL. `header` is where the eight track pointers live; `dirPage` is the
// DSP DIR page. The instrument table and bank geometry are the MMX1 constants.
[[nodiscard]] base::Result<Mmx1Song> decodeAt(std::span<const std::uint8_t> aram,
                                              std::uint16_t header, std::uint8_t dirPage,
                                              std::span<const std::uint8_t> dsp) {
  base::Result<Mmx1Song> result;
  Mmx1Song song;
  song.sequence.driver = akseq::codec::akao::SourceDriver::CapcomSnes;
  song.sequence.ppqn = detail::kPpqn;
  song.sequence.offset = header;
  song.probe.bgmHeaderAram = static_cast<std::uint16_t>(header - 1);
  song.probe.seqHeaderAram = header;
  song.probe.instrTableAram = kInstrTable;
  song.probe.dirPage = dirPage;
  if (const char* name = mmx1SongNameForHeader(
          std::span<const std::uint8_t>(aram.data() + header, 16))) {
    song.songName = name;
  }

  const std::uint32_t dirBase = static_cast<std::uint32_t>(dirPage) << 8;

  // ---- instrument table: 43 rows, slots kept so the program number IS the row ----
  bool anyValidInstrument = false;
  for (int i = 0; i < kInstrRows; ++i) {
    const std::uint32_t at = kInstrTable + static_cast<std::uint32_t>(i) * 6;
    if (at + 6 > aram.size()) break;
    Mmx1Song::Instrument ins;
    ins.srcn = aram[at];
    ins.adsr1 = aram[at + 1];
    ins.adsr2 = aram[at + 2];
    ins.gain = aram[at + 3];
    ins.pitch = rd16be(&aram[at + 4]);
    const auto blankByte = [](std::uint8_t v) { return v == 0x00 || v == 0xFF; };
    const bool blank = blankByte(ins.srcn) && blankByte(ins.adsr1) && blankByte(ins.adsr2) &&
                       blankByte(ins.gain) && blankByte(aram[at + 4]) && blankByte(aram[at + 5]);
    bool valid = !blank && ins.srcn < 0x80 && !(ins.adsr1 == 0 && ins.gain == 0);
    if (valid && dirBase + ins.srcn * 4 + 4 <= aram.size()) {
      const std::uint16_t s = rd16le(&aram[dirBase + ins.srcn * 4]);
      const std::uint16_t l = rd16le(&aram[dirBase + ins.srcn * 4 + 2]);
      if (s < 0x0100 || s > l || ((l - s) % 9 != 0)) valid = false;
    }
    ins.valid = valid;
    anyValidInstrument = anyValidInstrument || valid;
    song.instruments.push_back(ins);
  }
  if (!anyValidInstrument) {
    result.error.code = base::Code::NoSequence;
    result.error.detail = "no instrument rows at $" + std::to_string(kInstrTable);
    return result;
  }

  // ---- tracks ----
  for (int t = 0; t < 8; ++t) {
    const std::uint32_t at = static_cast<std::uint32_t>(header) + static_cast<std::uint32_t>(t) * 2;
    if (at + 2 > aram.size()) break;
    const std::uint16_t ptr = rd16be(&aram[at]);
    Track track;
    track.offset = ptr;
    song.sequence.tracks.push_back(std::move(track));
    if (ptr == 0) {
      song.trackLoopStartTick.push_back(-1);
      song.trackLoopEndTick.push_back(-1);
      continue;
    }
    detail::CapcomTrackDecoder d;
    d.aram = aram;
    d.dst = &song.sequence.tracks.back();
    detail::decodeCapcomTrack(d);
    if (!d.reachedEnd && !d.reachedLoop && !d.hitCycle && !d.hitGuard) {
      result.error.code = base::Code::TrackOutOfRange;
      result.error.detail = "track " + std::to_string(t) + " never reached end or loop (corrupt?)";
      return result;
    }
    if (d.hitGuard) {
      song.report.push_back("track " + std::to_string(t) +
                            ": bounded by the event guard (the stream neither ends nor repeats a "
                            "recorded state)");
    }
    if (d.hitCycle) {
      song.report.push_back("track " + std::to_string(t) + ": repeat-slot state repeats (pc $" +
                            std::to_string(d.cyclePc) + "); unfolded to tick " +
                            std::to_string(d.cycleTick) + " and truncated");
      Track& tr = song.sequence.tracks[static_cast<std::size_t>(t)];
      std::vector<Event> kept;
      kept.reserve(tr.events.size());
      for (Event& ev : tr.events) {
        if (ev.tick < d.cycleTick) kept.push_back(std::move(ev));
      }
      tr.events = std::move(kept);
    }
    Track& tr2 = song.sequence.tracks[static_cast<std::size_t>(t)];
    std::int32_t trackEnd = 0;
    for (const Event& ev : tr2.events) {
      trackEnd = std::max(trackEnd, ev.tick + std::max(0, ev.duration));
    }
    tr2.endTick = trackEnd;
    song.trackLoopStartTick.push_back(d.loopStartTick);
    song.trackLoopEndTick.push_back(d.reachedLoop ? d.loopEndTick : -1);
    if (d.loopStartTick >= 0 && song.loopStartTick < 0) {
      song.loopStartTick = d.loopStartTick;
      song.loopEndTick = d.loopEndTick;
    }
  }

  // The song loop as timeline markers, the same contract as the MMX2 reader (see
  // mmx2_spc.cpp): the landed model carries the driver's own bytes, so the loop lives in
  // `markers`; the playback bridge inserts the 0xC8/0xC9 pair into the playback copy.
  if (song.loopStartTick >= 0 && song.loopEndTick > song.loopStartTick) {
    char desc[120];
    std::snprintf(desc, sizeof(desc), "the driver's $16 goto returns to tick %d",
                  static_cast<int>(song.loopStartTick));
    song.sequence.markers.push_back(
        akseq::codec::akao::SequenceMarker{song.loopStartTick, "Loop Start", desc});
    std::snprintf(desc, sizeof(desc), "the backward $16 goto at tick %d closes the loop",
                  static_cast<int>(song.loopEndTick));
    song.sequence.markers.push_back(
        akseq::codec::akao::SequenceMarker{song.loopEndTick, "Loop End", desc});
  }

  // ---- song-wide $0A GlobalTranspose, key clamp <= 96 (the driver's own $07DD law) ----
  struct GlobalTransposePoint {
    std::int32_t tick = 0;
    int track = 0;
    int value = 0;
  };
  std::vector<GlobalTransposePoint> globalTransposes;
  for (int t = 0; t < static_cast<int>(song.sequence.tracks.size()); ++t) {
    for (const Event& ev : song.sequence.tracks[static_cast<std::size_t>(t)].events) {
      if (ev.opcode == 0x0A && ev.operandBytes >= 1) {
        globalTransposes.push_back(
            {ev.tick, t, static_cast<int>(static_cast<std::int8_t>(ev.raw[0]))});
      }
    }
  }
  std::sort(globalTransposes.begin(), globalTransposes.end(),
            [](const GlobalTransposePoint& a, const GlobalTransposePoint& b) {
              return a.tick != b.tick ? a.tick < b.tick : a.track < b.track;
            });
  for (Track& tr : song.sequence.tracks) {
    for (Event& ev : tr.events) {
      if (ev.category != Category::Note) continue;
      int gt = 0;
      for (const GlobalTransposePoint& pt : globalTransposes) {
        if (pt.tick <= ev.tick) {
          gt = pt.value;
        } else {
          break;
        }
      }
      ev.key = std::min(ev.key + gt, 96);
    }
  }

  // ---- per-track tempo normalization (multi-track SFX carry independent accumulators) ----
  {
    std::array<std::uint16_t, 8> tick0Tempo{};
    std::uint16_t refTempo = 0;
    std::set<std::uint16_t> distinctTick0Tempos;
    for (std::size_t t = 0; t < song.sequence.tracks.size() && t < 8; ++t) {
      for (const Event& ev : song.sequence.tracks[t].events) {
        if (ev.tick > 0) break;
        if (ev.category == Category::Tempo && ev.opcode == 0x05 && ev.operandBytes >= 2 &&
            ev.operand > 0) {
          const std::uint16_t val = static_cast<std::uint16_t>(ev.operand);
          tick0Tempo[t] = val;
          distinctTick0Tempos.insert(val);
          if (refTempo == 0) refTempo = val;
          break;
        }
      }
    }
    if (distinctTick0Tempos.size() > 1 && refTempo > 0) {
      for (std::size_t t = 0; t < song.sequence.tracks.size() && t < 8; ++t) {
        const std::uint16_t trInitTempo = tick0Tempo[t];
        if (trInitTempo == 0) continue;
        bool hasDifferentTempo = (trInitTempo != refTempo);
        if (!hasDifferentTempo) {
          for (const Event& ev : song.sequence.tracks[t].events) {
            if (ev.category == Category::Tempo && ev.opcode == 0x05 && ev.operand != refTempo) {
              hasDifferentTempo = true;
              break;
            }
          }
        }
        if (!hasDifferentTempo) continue;
        Track& tr = song.sequence.tracks[t];
        std::vector<Event> rescaled;
        rescaled.reserve(tr.events.size());
        double accumScaled = 0.0;
        std::int32_t prevRawTick = 0;
        std::uint16_t activeTempo = trInitTempo;
        for (Event& ev : tr.events) {
          const double scale = static_cast<double>(refTempo) /
                               static_cast<double>(std::max<std::uint16_t>(activeTempo, 1));
          accumScaled += static_cast<double>(ev.tick - prevRawTick) * scale;
          prevRawTick = ev.tick;
          if (ev.category == Category::Tempo && ev.opcode == 0x05 && ev.operandBytes >= 2 &&
              ev.operand > 0) {
            activeTempo = static_cast<std::uint16_t>(ev.operand);
            continue;
          }
          const std::int32_t scaledTick = static_cast<std::int32_t>(std::llround(accumScaled));
          if (ev.duration > 0) {
            const double endScaled = accumScaled + static_cast<double>(ev.duration) * scale;
            const std::int32_t scaledDur = std::max<std::int32_t>(
                1, static_cast<std::int32_t>(std::llround(endScaled)) - scaledTick);
            ev.duration = scaledDur;
            ev.deltaTime = scaledDur;
          }
          ev.tick = scaledTick;
          rescaled.push_back(std::move(ev));
        }
        tr.events = std::move(rescaled);
        std::int32_t endT = 0;
        for (const Event& ev : tr.events) {
          endT = std::max(endT, ev.tick + std::max(0, ev.duration));
        }
        tr.endTick = endT;
      }
    }
  }

  // ---- head tempo ----
  std::uint16_t headTempo = 0;
  for (const Track& tr : song.sequence.tracks) {
    for (const Event& ev : tr.events) {
      if (ev.category == Category::Tempo && ev.opcode == 0x05 && ev.operandBytes >= 2) {
        headTempo = static_cast<std::uint16_t>(ev.operand);
        break;
      }
    }
    if (headTempo != 0) break;
  }
  if (headTempo == 0) headTempo = detail::kDefaultTempoField;
  song.headTempoFieldHi = static_cast<std::uint8_t>(headTempo >> 8);
  song.headTempoFieldLo = static_cast<std::uint8_t>(headTempo & 0xFF);
  song.headBpm = mmx1BpmFor(headTempo);

  for (const Track& tr : song.sequence.tracks) {
    for (const Event& ev : tr.events) {
      if (ev.category == Category::Note) ++song.sequence.noteCount;
      const std::int32_t end = ev.tick + std::max(0, ev.duration);
      if (end > static_cast<std::int32_t>(song.sequence.length)) {
        song.sequence.length = static_cast<std::uint32_t>(end);
      }
    }
  }

  // ---- echo: boot state, then the snapshot's own DSP registers when present ----
  song.sequence.snesEcho.present = true;
  song.sequence.snesEcho.enabled = true;
  song.sequence.snesEcho.volume = 88;
  song.sequence.snesEcho.volumeSplit = true;
  song.sequence.snesEcho.volumeLeft = -80;
  song.sequence.snesEcho.volumeRight = 80;
  song.sequence.snesEcho.mainVolume = 0x70;
  song.sequence.snesEcho.delay = 2;
  song.sequence.snesEcho.feedback = 0x3C;
  song.sequence.snesEcho.routingMask = 0xFF;
  {
    static constexpr std::uint8_t kFir[8] = {0x34, 0x33, 0x00, 0xD9, 0xE5, 0x01, 0xFC, 0xEB};
    for (int i = 0; i < 8; ++i) song.sequence.snesEcho.fir[static_cast<std::size_t>(i)] = kFir[i];
  }
  song.sequence.snesEcho.source = "MMX1 driver boot (EVOL $B0/$50, MVOL $70)";
  if (dsp.size() > 0x7D) {
    akseq::codec::akao::SnesEchoState& echo = song.sequence.snesEcho;
    echo.enabled = (dsp[0x6C] & 0x20) == 0;
    echo.delay = static_cast<std::uint8_t>(dsp[0x7D] & 0x0F);
    echo.feedback = dsp[0x0D];
    echo.mainVolume = static_cast<std::uint8_t>(dsp[0x0C] & 0x7F);
    echo.routingMask = 0xFF;
    for (int i = 0; i < 8; ++i) echo.fir[static_cast<std::size_t>(i)] = dsp[0x0F + i * 0x10];
    const std::int8_t evolLeft = static_cast<std::int8_t>(dsp[0x00]);
    const std::int8_t evolRight = static_cast<std::int8_t>(dsp[0x10]);
    echo.volumeSplit = true;
    if (evolLeft == 0 && evolRight == 0) {
      echo.volumeLeft = -80;
      echo.volumeRight = 80;
    } else {
      echo.volumeLeft = evolLeft;
      echo.volumeRight = evolRight;
    }
    echo.volume = static_cast<std::uint8_t>(
        std::max<int>(88, std::max(std::abs(static_cast<int>(echo.volumeLeft)),
                                   std::abs(static_cast<int>(echo.volumeRight)))));
    echo.source = "MMX1 snapshot DSP state (EDL/EFB/ESA/FIR/EVOL/MVOL/EON)";
  }

  song.report.push_back(
      "portamento ($0D) drives the slur/legato glide; the hub carries it as a pitch slide");
  song.report.push_back("velocity is constant 127: the driver has no velocity events");
  result.value = std::move(song);
  return result;
}

}  // namespace

Mmx1Probe probeMmx1Spc(std::span<const std::uint8_t> aram, std::span<const std::uint8_t> dsp) {
  Mmx1Probe probe;
  if (aram.size() < 0x10000) {
    probe.reason = "ARAM image is smaller than 64 KiB";
    return probe;
  }
  bool foundBgm = false;
  for (std::size_t i = 0x02B8; i + 16 < aram.size(); ++i) {
    bool ok = true;
    for (int k = 0; k < 16; ++k) {
      if (kMaskBgmAddress[k] == 1 && aram[i + k] != kPtnBgmAddress[k]) {
        ok = false;
        break;
      }
    }
    if (ok) {
      probe.bgmHeaderAram = static_cast<std::uint16_t>((aram[i + 5] << 8) | aram[i + 8]);
      foundBgm = true;
      break;
    }
  }
  if (!foundBgm) {
    probe.reason = "no Capcom SNES V3 BGM-address anchor in the driver image";
    return probe;
  }
  probe.seqHeaderAram = static_cast<std::uint16_t>(probe.bgmHeaderAram + 1);
  if (probe.bgmHeaderAram != 0x0DAF) {
    probe.reason = "Capcom SNES V3 anchor present, but not Mega Man X1's ($0DAF)";
    return probe;
  }

  for (std::size_t i = 0x02B8; i + 16 < aram.size(); ++i) {
    bool ok = true;
    for (int k = 0; k < 16; ++k) {
      if (kMaskDspInit[k] == 1 && aram[i + k] != kPtnDspInit[k]) {
        ok = false;
        break;
      }
    }
    if (ok) {
      const std::uint16_t regList = static_cast<std::uint16_t>(aram[i + 3] | (aram[i + 4] << 8));
      const std::uint16_t valList = static_cast<std::uint16_t>(aram[i + 9] | (aram[i + 10] << 8));
      const std::uint8_t count = aram[i + 1];
      for (int k = 0; k < count; ++k) {
        const std::uint16_t ra = static_cast<std::uint16_t>(regList + 1 + k);
        const std::uint16_t va = static_cast<std::uint16_t>(valList + 1 + k);
        if (ra < aram.size() && va < aram.size() && aram[ra] == 0x5D) {
          probe.dirPage = static_cast<std::uint16_t>(aram[va] & 0xFF);
        }
      }
      break;
    }
  }
  if (dsp.size() >= 0x80 && dsp[0x5D] != 0) probe.dirPage = dsp[0x5D];
  probe.instrTableAram = kInstrTable;
  probe.isMmx1 = true;
  return probe;
}


const char* mmx1SongNameForHeader(std::span<const std::uint8_t> header) noexcept {
  if (header.size() < 16) return nullptr;
  for (const Mmx1NamedSong& row : kMmx1NamedSongs) {
    if (std::equal(row.header.begin(), row.header.end(), header.begin())) return row.name;
  }
  return nullptr;
}

base::Result<Mmx1Song> decodeMmx1Aram(std::span<const std::uint8_t> aram, std::uint8_t dirPage) {
  if (aram.size() < 0x10000) {
    base::Result<Mmx1Song> result;
    result.error.code = base::Code::TooSmall;
    result.error.detail = "ARAM image is smaller than 64 KiB";
    return result;
  }
  return decodeAt(aram, kSeqHeader, dirPage, {});
}

base::Result<Mmx1Song> decodeMmx1Spc(std::span<const std::uint8_t> spcBytes) {
  const auto parsed = SpcSnapshot::fromBytes(spcBytes);
  base::Result<Mmx1Song> result;
  if (!parsed.ok()) {
    result.error = parsed.error;
    return result;
  }
  const std::span<const std::uint8_t> aram = parsed.value.aram();
  const Mmx1Probe probe = probeMmx1Spc(aram, parsed.value.dsp());
  if (!probe.isMmx1) {
    result.error.code = base::Code::NoSequence;
    result.error.detail = probe.reason;
    return result;
  }
  return decodeAt(aram, probe.seqHeaderAram, static_cast<std::uint8_t>(probe.dirPage),
                  parsed.value.dsp());
}

// ---------------------------------------------------------------------------
// THE CARTRIDGE SCAN (docs/238 §238.3)
// ---------------------------------------------------------------------------
base::Result<std::vector<Mmx1RomSong>> scanMmx1RomSongs(std::span<const std::uint8_t> romBytes) {
  std::vector<Mmx1RomSong> out;
  base::Result<std::vector<Mmx1RomSong>> result;
  if (romBytes.size() < 0x60000) {
    result.error.code = base::Code::TooSmall;
    result.error.detail = "ROM image too small";
    return result;
  }
  constexpr std::uint32_t kWindowLo = 0x050000;  // bank $8A
  constexpr std::uint32_t kWindowHi = 0x05FFFF;  // end of bank $8B
  const std::uint32_t hi = std::min<std::uint32_t>(
      kWindowHi, static_cast<std::uint32_t>(romBytes.size()) - 0x1000);

  std::vector<std::uint8_t> aramBuf(0x10000, 0);
  const std::span<std::uint8_t> aram(aramBuf);
  std::vector<std::array<std::uint8_t, 16>> seenHeaders;
  std::uint32_t i = kWindowLo;
  while (i + 16 < hi) {
    bool shaped = true;
    std::uint16_t previous = 0;
    for (int t = 0; t < 8; ++t) {
      const std::uint16_t p = rd16be(&romBytes[i + static_cast<std::uint32_t>(t) * 2]);
      if (p == 0 || p < kSeqHeader + 0x10 || p >= kSfxBank ||
          (t != 0 && p < previous)) {
        shaped = false;
        break;
      }
      previous = p;
    }
    if (!shaped || rd16be(&romBytes[i]) != kSeqHeader + 0x10) {
      ++i;
      continue;
    }
    std::fill(aramBuf.begin(), aramBuf.end(), static_cast<std::uint8_t>(0));
    const std::uint32_t span =
        std::min<std::uint32_t>(0x1400, static_cast<std::uint32_t>(romBytes.size()) - i);
    std::copy_n(romBytes.begin() + static_cast<std::ptrdiff_t>(i), span,
                aramBuf.begin() + kSeqHeader);
    const DecodeSummary summary = decodeSummary(aram, kSeqHeader);
    // A real block carries all eight pointers, every track terminates, and the song has
    // real music. The decoy header runs at $8B:C6B3 (pointers $0DC0..$0DC7) decodes to
    // END bytes and fails the note count.
    if (summary.allTerminated && summary.presentTracks == 8 && summary.notes >= 20) {
      std::array<std::uint8_t, 16> header{};
      for (int k = 0; k < 16; ++k) header[static_cast<std::size_t>(k)] = romBytes[i + k];
      if (std::find(seenHeaders.begin(), seenHeaders.end(), header) != seenHeaders.end()) {
        ++i;
        continue;
      }
      seenHeaders.push_back(header);
      Mmx1RomSong row;
      row.fileOffset = i;
      const std::uint32_t bank = 0x80 + i / 0x8000;
      row.snesAddress = (bank << 16) | (0x8000 + (i % 0x8000));
      // The loop flag is the first track's loop point; a block whose tracks all end is a
      // one-shot (the title/logo jingles in this cartridge still loop, but keep the fact).
      {
        Track track;
        track.offset = rd16be(&aramBuf[kSeqHeader]);
        detail::CapcomTrackDecoder d;
        d.aram = aram;
        d.dst = &track;
        detail::decodeCapcomTrack(d);
        row.loops = d.reachedLoop;
      }
      out.push_back(row);
      i += 16;
      continue;
    }
    ++i;
  }
  if (out.empty()) {
    result.error.code = base::Code::NoSequence;
    result.error.detail = "no Mega Man X1 song blocks in banks $8A-$8B";
    return result;
  }
  result.value = std::move(out);
  return result;
}

// ---------------------------------------------------------------------------
// THE PACKED BANK (docs/238 §238.3)
// ---------------------------------------------------------------------------
namespace {

[[nodiscard]] bool rowValid(const std::uint8_t* row) noexcept {
  const std::uint8_t srcn = row[0];
  const std::uint8_t adsr1 = row[1];
  const std::uint8_t gain = row[3];
  return srcn < 0x80 && (adsr1 != 0 || gain != 0);
}

[[nodiscard]] bool dirEntryValid(const std::uint8_t* e) noexcept {
  const std::uint16_t start = rd16le(e);
  const std::uint16_t loop = rd16le(e + 2);
  if (start < kBrrBase || start > 0xEFFF) return false;
  if (loop < start || loop > 0xEFFF) return false;
  return (loop - start) % 9 == 0;
}

}  // namespace

Mmx1RomBank locateMmx1RomBank(std::span<const std::uint8_t> romBytes) {
  Mmx1RomBank out;
  const std::uint32_t size = static_cast<std::uint32_t>(romBytes.size());
  const std::uint32_t instrBytes = kInstrRows * 6;
  if (size < kDirWindowBytes + instrBytes + 0x100) {
    out.why = "the image is too small to carry the packed bank";
    return out;
  }
  // The rows are the anchor: 43 valid 6-byte rows, the 172-byte DIR window immediately
  // before them, and BRR data after whose loop blocks carry the S-DSP LOOP flag.
  for (std::uint32_t o = kDirWindowBytes + 0x10; o + instrBytes + 0x40 < size; ++o) {
    bool rowsOk = true;
    const std::uint8_t* rows = &romBytes[o];
    for (int r = 0; r < kInstrRows && rowsOk; ++r) {
      if (!rowValid(rows + r * 6)) rowsOk = false;
    }
    if (!rowsOk) continue;
    const std::uint8_t* dir = &romBytes[o - kDirWindowBytes];
    bool dirOk = true;
    // MMX1's DIR is NOT monotonic: entries 37-41 alias earlier samples, and entry 42 is a
    // one-shot at $B817, so only the geometry (entry 0 at $48AE) and each entry's own
    // BRR validity are required. A non-decreasing check rejected the real bank outright.
    for (int e = 0; e < kInstrRows && dirOk; ++e) {
      const std::uint8_t* ent = dir + e * 4;
      if (!dirEntryValid(ent)) {
        dirOk = false;
        break;
      }
      if (e == 0 && rd16le(ent) != kBrrBase) dirOk = false;
    }
    if (!dirOk) continue;
    std::uint16_t maxLoop = 0;
    for (int e = 0; e < kInstrRows; ++e) {
      maxLoop = std::max(maxLoop, rd16le(dir + e * 4 + 2));
    }
    if (maxLoop <= kBrrBase) continue;
    // THE REAL BANK'S SAMPLE SPAN. The cartridge's BRR runs from $48AE to $B817 (~28 KiB);
    // a truncated structural lookalike later in the image has only a few hundred bytes and
    // would build a bank with missing samples, so the span is part of the identity test.
    if (static_cast<std::uint32_t>(maxLoop) - kBrrBase < 0x4000u) continue;
    for (std::uint32_t pad = 0; pad <= 32; pad += 2) {
      const std::uint32_t brr = o + instrBytes + pad;
      const std::uint32_t span = static_cast<std::uint32_t>(maxLoop) - kBrrBase;
      if (brr + span + 9 >= size) break;
      bool loopFlagsOk = true;
      for (int e = 0; e < kInstrRows && loopFlagsOk; ++e) {
        const std::uint16_t start = rd16le(dir + e * 4);
        const std::uint16_t loop = rd16le(dir + e * 4 + 2);
        if (loop == start) continue;
        const std::uint32_t at = brr + (loop - kBrrBase);
        if ((romBytes[at] & 0x02) == 0) loopFlagsOk = false;
      }
      if (!loopFlagsOk) continue;
      // The actual span: walk every sample to its END block (a one-shot still has blocks
      // after maxLoop; the DIR's last loop is not necessarily the last sample end).
      std::uint32_t fullSpan = span;
      for (int e = 0; e < kInstrRows; ++e) {
        const std::uint16_t start = rd16le(dir + e * 4);
        const std::uint32_t pos0 = static_cast<std::uint32_t>(start) - kBrrBase;
        std::uint32_t pos = pos0;
        while (brr + pos + 9 <= size && kBrrBase + pos + 9 <= 0xF000u) {
          const std::uint8_t hdr = romBytes[brr + pos];
          pos += 9;
          if ((hdr & 0x01) != 0) break;
          if (pos > 0x10000u) break;
        }
        fullSpan = std::max(fullSpan, pos);
      }
      out.found = true;
      out.dirRomOffset = o - kDirWindowBytes;
      out.dirEntries = kInstrRows;
      out.instrRomOffset = o;
      out.brrRomOffset = brr;
      out.brrBytes = fullSpan;
      return out;
    }
  }
  out.why =
      "no packed bank block matched (43 valid instrument rows with the measured 172-byte DIR "
      "window before them and loop-flagged BRR after them)";
  return out;
}

base::Result<std::vector<std::uint8_t>> mmx1RomBankAramImage(
    std::span<const std::uint8_t> romBytes, const Mmx1RomBank& bank) {
  base::Result<std::vector<std::uint8_t>> result;
  if (!bank.found) {
    result.error.code = base::Code::NoSequence;
    result.error.detail = "the ROM's packed bank was not located: " + bank.why;
    return result;
  }
  std::vector<std::uint8_t> image(0x10000, 0);
  const std::uint32_t dirBytes = bank.dirEntries * kDirEntryBytes;
  const std::uint32_t instrBytes = kInstrRows * 6;
  if (bank.dirRomOffset + dirBytes > romBytes.size() ||
      bank.instrRomOffset + instrBytes > romBytes.size() ||
      bank.brrRomOffset + bank.brrBytes > romBytes.size()) {
    result.error.code = base::Code::TrackOutOfRange;
    result.error.detail = "a located bank region runs past the ROM end";
    return result;
  }
  std::copy_n(romBytes.begin() + bank.dirRomOffset, dirBytes, image.begin() + kDirBase);
  std::copy_n(romBytes.begin() + bank.instrRomOffset, instrBytes, image.begin() + kInstrTable);
  std::copy_n(romBytes.begin() + bank.brrRomOffset, bank.brrBytes, image.begin() + kBrrBase);
  result.value = std::move(image);
  return result;
}

// ---------------------------------------------------------------------------
// THE BOOTABLE / DECODABLE SNAPSHOT
// ---------------------------------------------------------------------------
namespace {

// The S-DSP block a music snapshot carries. The ROM does not store it — the game's sound
// init writes it from the 65816 side — so the route carries the measured boot constants:
// DIR $47, MVOL $70, EDL $02, EFB $3C, ESA $F0, echo on, the canonical FIR set, EVOL
// $B0/$50. `decodeAt` overrides these from the song's own DSP state when a real snapshot
// supplies one; for the synthesised image these are the neutral starting values.
// THE PROBE ANCHORS. `openSpcBytes` probes a synthesized image before decoding it, and
// `probeMmx1Spc` looks for the driver's own `MOV $A0,#$AF` / `MOV $A1,#$0D` pair and the
// DSP-init table. A ROM image does not carry the driver, so the synthesised snapshot writes
// those bytes at their measured ARAM addresses (the same trick MMX2's synth uses).
void writeProbeAnchors(std::span<std::uint8_t> aram) {
  if (aram.size() < 0x10000) return;
  std::copy(kPtnBgmAddress.begin(), kPtnBgmAddress.end(), aram.begin() + 0x059F);
  std::copy(kPtnDspInit.begin(), kPtnDspInit.end(), aram.begin() + 0x0451);
  // The DSP-init table the probe reads next to the pattern: regs $0463/$0466, values
  // $0466/$0469. The interleaved layout is the driver's own; y=3 reads reg $5D = $47.
  aram[0x0463] = 0x0A;
  aram[0x0464] = 0x2D;
  aram[0x0465] = 0x3D;
  aram[0x0466] = 0x5D;
  aram[0x0467] = 0x00;
  aram[0x0468] = 0x00;
  aram[0x0469] = static_cast<std::uint8_t>(kDirPage);
}

// THE PER-SONG TAIL (DIR slots 30-35). The shared packed bank has placeholders there; the
// song uploads its own six rows, six DIR entries and the samples they point at. The table
// is generated from the 35 snapshots (mmx1_rom_per_song_banks.h); this overlay is what makes
// the ROM route's toms play the real samples instead of the placeholder tone.
void applyPerSongTail(std::span<const std::uint8_t> romBytes, std::uint32_t headerFileOffset,
                      std::span<std::uint8_t> aram) {
  if (headerFileOffset + 16 > romBytes.size() || aram.size() < 0x10000) return;
  const std::uint8_t* header = romBytes.data() + headerFileOffset;
  for (const detail::Mmx1PerSongBank& song : detail::kMmx1PerSongBanks) {
    if (!std::equal(song.header.begin(), song.header.end(), header)) continue;
    for (int i = 0; i < 6; ++i) {
      const detail::Mmx1PerSongSlot& slot = song.slots[static_cast<std::size_t>(i)];
      const std::uint32_t rowAt = kInstrTable + (30u + static_cast<std::uint32_t>(i)) * 6u;
      std::copy(slot.row.begin(), slot.row.end(), aram.begin() + rowAt);
      const std::uint32_t dirAt = kDirBase + (30u + static_cast<std::uint32_t>(i)) * 4u;
      aram[dirAt] = static_cast<std::uint8_t>(slot.aramStart & 0xFF);
      aram[dirAt + 1] = static_cast<std::uint8_t>(slot.aramStart >> 8);
      aram[dirAt + 2] = static_cast<std::uint8_t>(slot.aramLoop & 0xFF);
      aram[dirAt + 3] = static_cast<std::uint8_t>(slot.aramLoop >> 8);
      if (slot.romOffset != 0 && slot.length != 0 &&
          static_cast<std::uint64_t>(slot.romOffset) + slot.length <= romBytes.size() &&
          static_cast<std::uint64_t>(slot.aramStart) + slot.length <= aram.size()) {
        std::copy_n(romBytes.begin() + slot.romOffset, slot.length, aram.begin() + slot.aramStart);
      }
    }
    return;
  }
}

void writeBootDsp(std::span<std::uint8_t> dsp) {
  if (dsp.size() < 0x80) return;
  dsp[0x0C] = 0x70;
  dsp[0x1C] = 0x70;
  dsp[0x00] = 0xB0;
  dsp[0x10] = 0x50;
  dsp[0x0D] = 0x3C;
  dsp[0x7D] = 0x02;
  dsp[0x6D] = 0xF0;
  dsp[0x6C] = 0x00;
  dsp[0x5D] = static_cast<std::uint8_t>(kDirPage);
  dsp[0x4D] = 0xFF;
  static constexpr std::uint8_t kFir[8] = {0x34, 0x33, 0x00, 0xD9, 0xE5, 0x01, 0xFC, 0xEB};
  for (int i = 0; i < 8; ++i) dsp[0x0F + i * 0x10] = kFir[i];
}

[[nodiscard]] std::vector<std::uint8_t> makeSpcHeader(std::uint16_t pc, std::uint8_t sp) {
  std::vector<std::uint8_t> spc(0x10180, 0);
  static constexpr char kMagic[] = "SNES-SPC700 Sound File Data v0.30";
  std::copy_n(kMagic, sizeof(kMagic) - 1, spc.begin());
  spc[0x21] = 0x1A;
  spc[0x22] = 0x1A;
  spc[0x23] = 0x1A;
  spc[0x24] = 0x1E;
  spc[0x25] = static_cast<std::uint8_t>(pc & 0xFF);
  spc[0x26] = static_cast<std::uint8_t>(pc >> 8);
  spc[0x27] = 0;  // A
  spc[0x28] = 0;  // X
  spc[0x29] = 0;  // Y
  spc[0x2A] = 0x02;
  spc[0x2B] = sp;
  return spc;
}

}  // namespace

base::Result<std::vector<std::uint8_t>> buildMmx1RomSongSpc(
    std::span<const std::uint8_t> romBytes, std::uint32_t headerFileOffset) {
  const Mmx1RomBank bank = locateMmx1RomBank(romBytes);
  if (!bank.found) {
    base::Result<std::vector<std::uint8_t>> result;
    result.error.code = base::Code::NoSequence;
    result.error.detail = "the cartridge's shared sample bank was not located: " + bank.why;
    return result;
  }
  return buildMmx1RomSongSpc(romBytes, headerFileOffset, bank);
}

base::Result<std::vector<std::uint8_t>> buildMmx1RomSongSpc(
    std::span<const std::uint8_t> romBytes, std::uint32_t headerFileOffset,
    const Mmx1RomBank& bank) {
  base::Result<std::vector<std::uint8_t>> result;
  if (headerFileOffset + 16 > romBytes.size()) {
    result.error.code = base::Code::TrackOutOfRange;
    result.error.detail = "song block past the ROM end";
    return result;
  }
  auto image = mmx1RomBankAramImage(romBytes, bank);
  if (!image.ok()) {
    result.error = image.error;
    return result;
  }
  std::vector<std::uint8_t> spc = makeSpcHeader(0x02C0, 0xEF);
  const std::span<std::uint8_t> aram(spc.data() + 0x100, 0x10000);
  std::copy(image.value.begin(), image.value.end(), aram.begin());

  // The song's upload block starts WITH the eight track pointers; copy to $0DB0.
  const std::uint32_t span =
      std::min<std::uint32_t>(0x1400, static_cast<std::uint32_t>(romBytes.size()) -
                                         headerFileOffset);
  std::copy_n(romBytes.begin() + static_cast<std::ptrdiff_t>(headerFileOffset), span,
              aram.begin() + kSeqHeader);
  applyPerSongTail(romBytes, headerFileOffset, aram);
  writeProbeAnchors(aram);
  writeBootDsp(std::span<std::uint8_t>(spc.data() + 0x10100, 0x80));
  result.value = std::move(spc);
  return result;
}

// ---------------------------------------------------------------------------
// THE RESIDENT SFX BANK (docs/238 §238.4)
// ---------------------------------------------------------------------------
namespace {

// The common tail: bank image, resident bank, synthetic header, anchors, DSP.
[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildSfxImage(
    std::span<const std::uint8_t> romBytes, const Mmx1RomSfxBlock& block,
    std::uint32_t tableRom, const Mmx1RomBank& bank) {
  base::Result<std::vector<std::uint8_t>> result;
  if (!bank.found) {
    result.error.code = base::Code::NoSequence;
    result.error.detail = "the cartridge's shared sample bank was not located: " + bank.why;
    return result;
  }
  auto bankImage = mmx1RomBankAramImage(romBytes, bank);
  if (!bankImage.ok()) {
    result.error = bankImage.error;
    return result;
  }
  if (tableRom < (kSfxTable - kSfxBank)) {
    result.error.code = base::Code::TrackOutOfRange;
    result.error.detail = "the resident SFX bank's ROM base is invalid";
    return result;
  }
  const std::uint32_t bankBytes = 0x4700u - kSfxBank;
  if (tableRom + (kSfxBank - kSfxTable) + bankBytes > romBytes.size()) {
    result.error.code = base::Code::TrackOutOfRange;
    result.error.detail = "the resident SFX bank runs past the ROM end";
    return result;
  }
  std::vector<std::uint8_t> spc = makeSpcHeader(0x02C0, 0xEF);
  const std::span<std::uint8_t> aram(spc.data() + 0x100, 0x10000);
  std::copy(bankImage.value.begin(), bankImage.value.end(), aram.begin());
  std::copy_n(romBytes.begin() + tableRom - (kSfxTable - kSfxBank), bankBytes,
              aram.begin() + kSfxBank);

  // A synthetic eight-pointer header at $0DB0 so the ordinary music decode reads the
  // effect. The block's first byte is its priority, not a track pointer.
  for (int t = 0; t < 8; ++t) {
    aram[kSeqHeader + t * 2] = romBytes[block.romOffset + 1 + t * 2];
    aram[kSeqHeader + t * 2 + 1] = romBytes[block.romOffset + 2 + t * 2];
  }
  writeProbeAnchors(aram);
  writeBootDsp(std::span<std::uint8_t>(spc.data() + 0x10100, 0x80));
  result.value = std::move(spc);
  return result;
}

// Locate the block and the resident bank's ROM base (the table is at ARAM $1C02, so the
// base is block.romOffset - (aramBase - $1C02)).
[[nodiscard]] bool findSfxBlock(std::span<const std::uint8_t> romBytes, std::uint32_t aramBase,
                                Mmx1RomSfxBlock* block, std::uint32_t* tableRom,
                                std::string* why) {
  const auto blocks = locateMmx1RomSfx(romBytes);
  if (!blocks.ok()) {
    *why = blocks.error.detail;
    return false;
  }
  for (const Mmx1RomSfxBlock& b : blocks.value) {
    if (b.aramBase == aramBase) {
      *block = b;
      *tableRom = b.romOffset - (b.aramBase - kSfxTable);
      return true;
    }
  }
  *why = "no resident SFX block at ARAM $" + std::to_string(aramBase);
  return false;
}

}  // namespace

base::Result<std::vector<Mmx1RomSfxBlock>> locateMmx1RomSfx(
    std::span<const std::uint8_t> romBytes) {
  base::Result<std::vector<Mmx1RomSfxBlock>> result;
  const std::uint32_t size = static_cast<std::uint32_t>(romBytes.size());
  if (size < 0x60000) {
    result.error.code = base::Code::TooSmall;
    result.error.detail = "ROM image too small for the resident SFX bank";
    return result;
  }
  // Find the table: a run of strictly increasing big-endian 16-bit pointers in
  // [$1D00, $4700] whose first entry is zero and which is long enough to be the real bank.
  std::uint32_t bestAt = 0;
  std::uint32_t bestLen = 0;
  const std::uint32_t scanLo = 0x048000;
  const std::uint32_t scanHi = std::min<std::uint32_t>(size - 8, 0x05F000);
  for (std::uint32_t o = scanLo; o + 16 < scanHi; ++o) {
    if (rd16be(&romBytes[o]) != 0) continue;
    std::uint32_t len = 0;
    std::uint16_t prev = 0;
    while (o + (len + 1) * 2 + 1 < size) {
      const std::uint16_t v = rd16be(&romBytes[o + (len + 1) * 2]);
      if (v < kSfxBank + 0x100 || v > 0x4700 || v <= prev) break;
      prev = v;
      ++len;
    }
    if (len > bestLen) {
      bestLen = len;
      bestAt = o;
    }
  }
  if (bestLen < 64) {
    result.error.code = base::Code::NoSequence;
    result.error.detail = "no resident SFX pointer table matched";
    return result;
  }
  std::vector<Mmx1RomSfxBlock> out;
  for (std::uint32_t k = 1; k <= bestLen; ++k) {
    const std::uint16_t aramBase = rd16be(&romBytes[bestAt + k * 2]);
    const std::uint32_t romOffset =
        bestAt + (static_cast<std::uint32_t>(aramBase) - kSfxTable);
    if (romOffset + 17 > size) break;
    bool shaped = true;
    for (int t = 0; t < 8; ++t) {
      const std::uint16_t p = rd16be(&romBytes[romOffset + 1 + t * 2]);
      if (p == 0x1717) continue;
      if (p < kSfxBank || p > 0x4700) {
        shaped = false;
        break;
      }
    }
    if (!shaped) continue;
    Mmx1RomSfxBlock block;
    block.aramBase = aramBase;
    block.romOffset = romOffset;
    block.priority = romBytes[romOffset];
    out.push_back(block);
  }
  if (out.empty()) {
    result.error.code = base::Code::NoSequence;
    result.error.detail = "the resident SFX table is present but no block is shaped";
    return result;
  }
  result.value = std::move(out);
  return result;
}

base::Result<std::vector<std::uint8_t>> buildMmx1RomSfxSpc(
    std::span<const std::uint8_t> romBytes, std::uint32_t aramBase) {
  const Mmx1RomBank bank = locateMmx1RomBank(romBytes);
  if (!bank.found) {
    base::Result<std::vector<std::uint8_t>> result;
    result.error.code = base::Code::NoSequence;
    result.error.detail = "the cartridge's shared sample bank was not located: " + bank.why;
    return result;
  }
  return buildMmx1RomSfxSpc(romBytes, aramBase, bank);
}

base::Result<std::vector<std::uint8_t>> buildMmx1RomSfxSpc(
    std::span<const std::uint8_t> romBytes, std::uint32_t aramBase, const Mmx1RomBank& bank) {
  base::Result<std::vector<std::uint8_t>> result;
  Mmx1RomSfxBlock block;
  std::uint32_t tableRom = 0;
  std::string why;
  if (!findSfxBlock(romBytes, aramBase, &block, &tableRom, &why)) {
    result.error.code = base::Code::NoSequence;
    result.error.detail = why;
    return result;
  }
  return buildSfxImage(romBytes, block, tableRom, bank);
}


}  // namespace akseq::codec::snes
