// Akao Sequencer - AKAO SNES V4 songs loaded FROM THE ROM. See the header for why this is shorter than
// FF5's.
//
// =============================================================================================
// WHAT THIS FILE USED TO BE, AND WHY THE PROBE CHANGED
// =============================================================================================
//
// `probeFf6Rom` used to require the cartridge's internal title to read `FINAL FANTASY 6`, and then to find
// the driver window at file 0x050710 and the note ladder at 0x051CE1. The title is a GAME NAME, not a fact
// about the music system: it refused a translated, renamed or differently-dumped image of the same game,
// and it refused every other cartridge carrying the same AKAO SNES V4 driver. The two addresses are facts
// about ONE cartridge, so a game whose driver is assembled somewhere else failed on them too.
//
// WHAT REPLACES IT. Two content tests, neither of which mentions a game:
//
//   * THE DRIVER'S OWN NOTE LADDER, searched for ANYWHERE in the image. It is fourteen bytes of a
//     distinctive non-monotone shape (docs/49 section 2.1), and MEASURED over the three SNES images in
//     this tree it occurs exactly ONCE in the FF6 image (0x051CE1) and not at all in FF4's or FF5's. The
//     place it is found IS the driver's base: every one of the driver's static tables sits at
//     `base + (aram - $0200)`, which is how the decode reads tables from a driver that is not at FF6's
//     address.
//   * THE V4 SONG HEADERS the format puts in the cartridge, found by the same predicate
//     `tools/make_ff6_rom_songs.py` used to build the generated table. A cartridge carrying this driver
//     carries songs in this shape; one that does not is refused rather than decoded into noise.
//
// The generated table stays, and is still the answer for the FF6 image itself: it holds the 77 TITLES and
// the verified flags that research established, and a discovered header has no title at all. Which of the
// two answers is decided by `ff6ImageIsTheGeneratedTable` -- by checking the image's bytes against the
// table, never by the image's name.

#include "akseq/codec/snes/akao_snes_v4_rom.h"
#include "akseq/codec/snes/ct_rom_slot_adsr_generated.h"  // the per-song $1F80 pairs for the ROM route
#include "akseq/codec/snes/ct_rom_echo_generated.h"        // the per-song echo registers for the ROM route
#include "akseq/codec/snes/akao_snes_v4_convert.h"        // Ff6ConvertOptions::ctSlotEnvelopes
#include "akseq/codec/snes/ff6_slot_map_generated.h"      // the per-song (program -> library row) join
#include "akseq/codec/snes/ff6_tuning_generated.h"        // the measured per-sample tuning word

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <string>

namespace akseq::codec::snes {
namespace {

template <class T>
base::Result<T> failed(base::Code code, std::string detail) {
  base::Result<T> r;
  r.error.code = code;
  r.error.detail = std::move(detail);
  return r;
}

// THE DRIVER'S NOTE LADDER, transcribed from docs/49 section 2.1 and used here as the driver's own
// fingerprint. It is a length table, so it is deliberately non-monotone: an image that merely happens to
// hold fourteen plausible byte values cannot match it by accident, and MEASURED it occurs once in the FF6
// image and nowhere in the FF4 or FF5 images.
constexpr std::array<std::uint8_t, 14> kNoteLadder{0xC0, 0x60, 0x40, 0x48, 0x30, 0x20,
                                                   0x24, 0x18, 0x10, 0x0C, 0x08, 0x06,
                                                   0x04, 0x03};

// THE V4 HEADER PREDICATE'S BOUNDS. `span >= 0x10` is the generated table's own rule; the window must be a
// 64 KiB ROM bank base because the header's first field is an address RELATIVE to the window the song was
// copied into.
constexpr std::uint32_t kV4MinSpan = 0x10;
constexpr std::uint32_t kV4HeaderBytes = 0x24;

std::uint16_t readU16(std::span<const std::uint8_t> bytes, std::size_t at) {
  return static_cast<std::uint16_t>(bytes[at] | (static_cast<std::uint16_t>(bytes[at + 1]) << 8));
}

// WHERE THE LADDER IS, or `npos`. One search, so the FF6 layout and the CT layout are derived from the
// same found position instead of two searches that could disagree.
[[nodiscard]] std::size_t noteLadderAt(std::span<const std::uint8_t> rom) {
  if (rom.size() < kNoteLadder.size()) return std::string::npos;
  const auto found = std::search(rom.begin(), rom.end(), kNoteLadder.begin(), kNoteLadder.end());
  if (found == rom.end()) return std::string::npos;
  return static_cast<std::size_t>(found - rom.begin());
}

// DO THIS IMAGE'S DRIVER TABLES SIT AT THE OFFSETS A VARIANT IMPLIES? The ladder's position fixes the
// driver's base; each variant's command-length and pitch tables then have a known offset from it. This is
// what turns "the ladder is here" into "the driver is this one", and it is measured content rather than
// geometry alone: both tables are compared against their documented bytes.
[[nodiscard]] bool variantTablesAt(std::span<const std::uint8_t> rom, std::size_t ladder,
                                   Ff6Variant variant) {
  namespace ct = akseq::codec::snes;
  const std::uint32_t ladderInDriver =
      variant == Ff6Variant::ChronoTrigger ? kCtNoteLadderInDriver : kFf6NoteLadderInDriver;
  const std::uint32_t commandInDriver =
      variant == Ff6Variant::ChronoTrigger ? kCtCommandLengthsInDriver : kFf6CommandLengthsInDriver;
  const std::uint32_t pitchInDriver =
      variant == Ff6Variant::ChronoTrigger ? kCtPitchTableInDriver : kFf6PitchTableInDriver;
  if (ladder < ladderInDriver) return false;
  const std::uint32_t base = static_cast<std::uint32_t>(ladder - ladderInDriver);
  const std::span<const std::uint8_t> commands =
      ff6DocumentedCommandLengthsForVariant(variant);
  const std::span<const std::uint16_t> pitch = ff6DocumentedPitchTable();
  if (static_cast<std::size_t>(base) + commandInDriver + commands.size() > rom.size()) return false;
  if (static_cast<std::size_t>(base) + pitchInDriver + 2 * pitch.size() > rom.size()) return false;
  if (!std::equal(commands.begin(), commands.end(),
                  rom.begin() + static_cast<std::ptrdiff_t>(base + commandInDriver))) {
    return false;
  }
  for (std::size_t i = 0; i < pitch.size(); ++i) {
    if (readU16(rom, static_cast<std::size_t>(base) + pitchInDriver + 2 * i) != pitch[i]) return false;
  }
  return true;
}

// ONE CANDIDATE HEADER, tested exactly as the generated table's own provenance note records: the header
// sits 0x24 bytes BEFORE the track region it describes, the window it is relative to is a bank base, every
// one of the eight track pointers is either the end address (this format's NULL) or inside the span, and
// the whole region fits in the image.
bool v4HeaderAt(std::span<const std::uint8_t> rom, std::size_t at, Ff6RomSong* out) {
  if (at + kV4HeaderBytes > rom.size()) return false;
  const std::uint32_t regionAddr = readU16(rom, at);
  const std::uint32_t endAddr = readU16(rom, at + 2);
  const std::uint32_t span = (endAddr - regionAddr) & 0xFFFFu;
  if (span < kV4MinSpan) return false;
  // `window = header + 0x24 - regionAddr`, computed signed because a region address larger than the header
  // offset would otherwise wrap: the song was copied INTO the window at that address, so the header is
  // `regionAddr` bytes into it.
  const std::int64_t window = static_cast<std::int64_t>(at) + kV4HeaderBytes -
                              static_cast<std::int64_t>(regionAddr);
  if (window <= 0 || (window & 0xFFFF) != 0) return false;
  if (static_cast<std::uint64_t>(window) + regionAddr + span > rom.size()) return false;

  int trackCount = 0;
  for (int t = 0; t < 8; ++t) {
    const std::uint32_t pointer = readU16(rom, at + 4 + 2 * static_cast<std::size_t>(t));
    if (pointer == endAddr) continue;  // a pointer equal to the end address is NULL, not invalid
    if (((pointer - regionAddr) & 0xFFFFu) >= span) return false;
    ++trackCount;
  }
  if (trackCount == 0) return false;

  if (out != nullptr) {
    Ff6RomSong song;
    // NO TITLE. The cartridge names none of its songs; the FF6 table's titles came from research and are
    // only attached when the image really is the FF6 one.
    song.title = "";
    song.romHeader = static_cast<std::uint32_t>(at);
    song.romTrackRegion = static_cast<std::uint32_t>(at) + kV4HeaderBytes;
    song.window = static_cast<std::uint32_t>(window);
    song.trackRegionAddr = static_cast<std::uint16_t>(regionAddr);
    song.endAddr = static_cast<std::uint16_t>(endAddr);
    song.span = static_cast<std::uint16_t>(span);
    song.trackCount = static_cast<std::uint8_t>(trackCount);
    // The V4 note-class assignment is the driver's, not the song's; `kFf6Index12IsTie` is where the
    // assumption is documented.
    song.index12IsTie = 1;
    *out = song;
  }
  return true;
}

// THE WHOLE-IMAGE SCAN. One byte at a time, because a V4 header can sit at an ODD offset (the generated
// table's provenance note records it as one of the four traps).
std::vector<Ff6RomSong> scanV4Songs(std::span<const std::uint8_t> rom) {
  std::vector<Ff6RomSong> out;
  if (rom.size() < kV4HeaderBytes) return out;
  for (std::size_t at = 0; at + kV4HeaderBytes <= rom.size(); ++at) {
    Ff6RomSong song;
    if (v4HeaderAt(rom, at, &song)) out.push_back(song);
  }
  return out;
}

}  // namespace

std::uint32_t findFf6DriverRomBase(std::span<const std::uint8_t> rom) {
  const std::size_t at = noteLadderAt(rom);
  if (at == std::string::npos) return kFf6DriverBaseUnknown;
  if (at < kFf6NoteLadderInDriver) return kFf6DriverBaseUnknown;
  return static_cast<std::uint32_t>(at - kFf6NoteLadderInDriver);
}

std::vector<Ff6RomSong> discoverFf6Songs(std::span<const std::uint8_t> rom) { return scanV4Songs(rom); }

namespace {

// IS THIS THE IMAGE THE GENERATED TABLE DESCRIBES? Asked as a question about BYTES, never about the
// cartridge's name: every one of the 77 entries must have its header, window, region address, end address
// and track region where the table says. A single entry out of place means the table's titles and offsets
// are not this image's, and the caller must fall back to what the image itself says.
bool ff6ImageIsTheGeneratedTable(std::span<const std::uint8_t> rom) {
  for (std::size_t i = 0; i < kFf6RomSongCount; ++i) {
    const Ff6RomSong& s = kFf6RomSongs[i];
    if (s.romTrackRegion != s.romHeader + kV4HeaderBytes) return false;
    if (static_cast<std::uint64_t>(s.romTrackRegion) + s.span > rom.size()) return false;
    if (readU16(rom, s.romHeader) != s.trackRegionAddr) return false;
    if (readU16(rom, s.romHeader + 2) != s.endAddr) return false;
    if (static_cast<std::uint32_t>(s.window) + s.trackRegionAddr != s.romTrackRegion) return false;
  }
  return true;
}

// The internal title, trimmed the way a cartridge pads it, purely so a caller can say what it found.
std::string reportTitle(std::span<const std::uint8_t> rom) {
  if (rom.size() < 0xFFC0 + 21) return {};
  std::string title(reinterpret_cast<const char*>(rom.data() + 0xFFC0), 21);
  const std::size_t nul = title.find('\0');
  if (nul != std::string::npos) title.resize(nul);
  while (!title.empty() && title.back() == ' ') title.pop_back();
  return title;
}

std::string hexAddress(std::uint32_t value) {
  char buf[16];
  std::snprintf(buf, sizeof buf, "%X", value);
  return std::string(buf);
}

}  // namespace

Ff6RomProbe probeFf6Rom(std::span<const std::uint8_t> rom) {
  Ff6RomProbe p;
  // The smallest thing that could hold this driver's window plus song windows is 1 MiB. A cheap gate
  // before any search runs.
  if (rom.size() < 0x100000) {
    p.reason = "not a 1 MB+ Super Famicom image";
    return p;
  }
  // REPORTED, NEVER TESTED. This used to be the gate.
  p.title = reportTitle(rom);

  // THE DRIVER'S OWN FINGERPRINT, searched for wherever it is. Finding it is what makes this a V4 image
  // this build can read: the decode needs the driver's static tables, and the ladder's position is how
  // they are located in an image that is not FF6.
  //
  // AND WHICH V4 DRIVER IT IS, from the TABLES' POSITIONS AND CONTENT, not from the cartridge's name.
  // FF6's driver keeps its pitch/command tables at +$158F/+$16F9 from the image base; Chrono Trigger's
  // rearranged driver keeps them at +$1B6D/+$13CC (measured, docs/94). Testing the documented bytes at
  // each candidate layout is what makes the answer a measurement: a false positive would need BOTH a
  // 24-byte pitch table and a 60-byte command table to be where the other driver puts them. When neither
  // layout matches, the old behaviour is kept -- base derived from FF6's offset, decode falls back to the
  // documented FF6 tables -- so a foreign V4 cartridge that this build has no variant for still lists and
  // decodes, with the tables it already fell back to.
  const std::size_t ladder = noteLadderAt(rom);
  if (ladder == std::string::npos) {
    p.reason = "the AKAO SNES V4 driver's note ladder is not in this image";
    return p;
  }
  if (variantTablesAt(rom, ladder, Ff6Variant::ChronoTrigger)) {
    p.variant = Ff6Variant::ChronoTrigger;
    p.driverRomBase = static_cast<std::uint32_t>(ladder - kCtNoteLadderInDriver);
  } else if (variantTablesAt(rom, ladder, Ff6Variant::FinalFantasy6)) {
    p.variant = Ff6Variant::FinalFantasy6;
    p.driverRomBase = static_cast<std::uint32_t>(ladder - kFf6NoteLadderInDriver);
  } else if (ladder >= kFf6NoteLadderInDriver) {
    p.variant = Ff6Variant::FinalFantasy6;
    p.driverRomBase = static_cast<std::uint32_t>(ladder - kFf6NoteLadderInDriver);
    p.reason = "the V4 note ladder is present at 0x" + hexAddress(static_cast<std::uint32_t>(ladder)) +
               ", but neither the FF6 nor the Chrono Trigger driver's static tables are where their "
               "layouts put them; the decode will use the documented FF6 tables";
  } else {
    p.reason = "the V4 note ladder is too near the start of the image to be a driver upload";
    return p;
  }

  // AND THE FORMAT'S OWN SONGS. A driver image with no song headers in the V4 shape is not something this
  // path can serve, and saying so is better than decoding whichever bytes follow.
  const std::vector<Ff6RomSong> songs = scanV4Songs(rom);
  p.songCount = songs.size();
  if (songs.empty()) {
    p.reason = "the AKAO SNES V4 driver is present at 0x" + hexAddress(p.driverRomBase) +
               ", but no V4 song header was found";
    return p;
  }

  p.isFf6Rom = true;
  p.tableMatches = ff6ImageIsTheGeneratedTable(rom);
  const std::string variantName = p.variant == Ff6Variant::ChronoTrigger ? "Chrono Trigger's modified V4"
                                                                          : "the AKAO SNES V4";
  p.reason = p.tableMatches
                 ? "the generated FF6 song table describes this image: " +
                       std::to_string(kFf6RomSongCount) + " songs at their proven offsets"
                 : std::string(variantName) + " driver is present at 0x" +
                       hexAddress(p.driverRomBase) + " and " + std::to_string(songs.size()) +
                       " song header(s) were found by the format's own predicate";
  return p;
}

std::vector<Ff6RomSong> ff6SongsForImage(std::span<const std::uint8_t> rom, bool* isGeneratedTable) {
  std::vector<Ff6RomSong> out;
  const Ff6RomProbe probe = probeFf6Rom(rom);
  if (!probe.isFf6Rom) {
    if (isGeneratedTable != nullptr) *isGeneratedTable = false;
    return out;
  }
  if (isGeneratedTable != nullptr) *isGeneratedTable = probe.tableMatches;
  if (probe.tableMatches) {
    // THE TABLE'S OWN 77, with the research titles and the verified flags, because the bytes proved this
    // is the image it was built from.
    out.assign(kFf6RomSongs, kFf6RomSongs + kFf6RomSongCount);
    return out;
  }
  return scanV4Songs(rom);
}

bool ff6RomSongAt(std::span<const std::uint8_t> rom, int index, Ff6RomSong* out) {
  if (index < 0 || out == nullptr) return false;
  const std::vector<Ff6RomSong> songs = ff6SongsForImage(rom);
  if (static_cast<std::size_t>(index) >= songs.size()) return false;
  *out = songs[static_cast<std::size_t>(index)];
  return true;
}

bool ff6RomSongIsComplete(std::size_t songIndex) noexcept {
  if (songIndex >= kFf6RomSongCount) return false;
  return kFf6RomSongs[songIndex].trackCount > 0;
}

base::Result<akseq::codec::akao::Sequence> decodeFf6RomSongToFf7(
    std::span<const std::uint8_t> rom, std::size_t songIndex, const Ff6ConvertOptions& options) {
  // THE DRIVER, AND WHERE ITS TABLES ARE. The probe is the authority for both, and it is asked once here
  // rather than the caller being trusted to have asked it.
  const Ff6RomProbe probe = probeFf6Rom(rom);
  if (!probe.isFf6Rom) {
    return failed<akseq::codec::akao::Sequence>(base::Code::BadSignature,
                                               "not an AKAO SNES V4 image this build can read: " +
                                                   probe.reason);
  }
  Ff6RomSong song;
  if (!ff6RomSongAt(rom, static_cast<int>(songIndex), &song)) {
    return failed<akseq::codec::akao::Sequence>(
        base::Code::TrackOutOfRange,
        "song index " + std::to_string(songIndex) + " is outside the " +
            std::to_string(probe.songCount) + " this image offers");
  }
  Ff6DecodeOptions decodeOptions;
  decodeOptions.cpuJumpBranch = options.cpuJumpBranch;
  // CT 102'S GAME EXIT INTO THE BRIDGE AND ENDING (docs/175 WP-H). The SAME policy as the `.spc` route
  // (`ff6_spc_encode.cpp`): a CT song decodes the coda its own `$FA` exit lands on, after the loop body,
  // so the cartridge and snapshot routes agree on the song's shape. The decoder only takes it where an
  // exit lands exactly on the byte after that track's `$F6` back-edge, so FF6/BSGAME decodes are
  // unchanged and only a CT song with that measured shape grows.
  decodeOptions.ctContinuation = probe.variant == Ff6Variant::ChronoTrigger;
  decodeOptions.ff6Continuation =
      (probe.variant == Ff6Variant::FinalFantasy6 && options.cpuJumpBranch == 0);
  // THE VARIANT THE PROBE ESTABLISHED, so the walk uses the right command table and opcode meanings.
  decodeOptions.variant = probe.variant;
  auto decoded = decodeFf6RomSong(rom, song, decodeOptions, probe.driverRomBase);
  if (!decoded.ok()) {
    return failed<akseq::codec::akao::Sequence>(decoded.error.code, decoded.error.detail);
  }
  // THE SONG ID TRAVELS INTO THE SEQUENCE, so an exported PSF does not carry id 0 -- which does not play.
  // It is the song's ORDINAL in the list this image offers, which for the FF6 image is the same number the
  // table uses.
  Ff6ConvertOptions effective = options;
  if (effective.songId == 1 && songIndex != 0) {
    effective.songId = static_cast<int>(songIndex) + 1;
  }
  // AND THE SONG'S OWN ORDINAL, which keys the per-song tables (`ff6_slot_map_generated.h`): the slot map
  // the bank builder uses AND the cartridge's per-program envelope, which the converter emits at each
  // program change. Without it a program change carried no ADSR at all.
  //
  // A CT SONG HAS NO ROW IN THAT TABLE. `kFf6SlotMap` is FF6's per-song sample-slot table, measured from
  // FF6's cartridges; an index into it would name an FF6 song's slots for a Chrono Trigger song. The
  // converter treats -1 as "no per-song envelope" -- so the variant clears it rather than borrowing FF6's.
  effective.songOrdinal = probe.variant == Ff6Variant::ChronoTrigger ? -1 : static_cast<int>(songIndex);
  // ---- AND FOR CHRONO TRIGGER, THE CARTRIDGE'S PER-PROGRAM ENVELOPE PAIRS --------------------------
  //
  // The pair per program (ARAM `$1F80 + 2*program` in the song's canonical capture) is the envelope the
  // hardware started the note with, and the `.spc` route reads it from the snapshot it loaded. This route
  // has no ARAM, so the pairs are baked per ROM song by `tools/make_ct_slot_adsr.py` from the same
  // canonical-capture join the slot map uses; without them every ROM-route CT note kept the bank's neutral
  // `$FF/$E0` -- sustain rate 0, hold for ever -- which is the reported "missing ADSR". The converter's
  // `$DC`/`$E1` branches turn each pair into the full 0xAD/0xAE/0xAF/0xB1/0xB2 + mode set.
  std::size_t ctSlotEnvelopes = 0;
  if (probe.variant == Ff6Variant::ChronoTrigger) {
    const int romSong = static_cast<int>(songIndex);
    for (std::size_t slot = 0; slot < effective.ctSlotEnvelopes.size(); ++slot) {
      std::uint8_t adsr1 = 0;
      std::uint8_t adsr2 = 0;
      if (!ctRomSlotAdsrFor(romSong, static_cast<int>(slot), &adsr1, &adsr2)) continue;
      effective.ctSlotEnvelopes[slot].adsr1 = adsr1;
      effective.ctSlotEnvelopes[slot].adsr2 = adsr2;
      effective.ctSlotEnvelopes[slot].present = true;
      ++ctSlotEnvelopes;
    }
    // AND THE SONG'S OWN ECHO STATE, from the same canonical capture's DSP block.
    if (const CtRomEchoState* echo = ctRomEchoStateFor(romSong); echo != nullptr) {
      effective.ctRomEcho = *echo;
      effective.haveCtRomEcho = true;
      // The PSX-target reverb preset is chosen from this delay, so it follows the song too.
      effective.echoDelayMs = static_cast<double>(echo->edl) * 16.0;
    }
    // AND THE DRIVER'S PER-PROGRAM PITCH TUNING WORDS (ARAM $1F00). They are what
    // `ff6AnnotateCtDriverPitchSlides` needs to compute the driver's own `$C8` slide targets; without them
    // the ROM route skipped the annotation and used the old semitone-ratio model -- the reported
    // "Frog's Theme bends are far too deep / like a transposition".
    if (const std::uint16_t* words = ctRomProgramTuningsFor(romSong); words != nullptr) {
      for (std::size_t program = 0; program < effective.ctProgramTuning.size(); ++program) {
        effective.ctProgramTuning[program] = words[program];
      }
      effective.haveCtProgramTuning = true;
    }
  }
  // ---- AND FINAL FANTASY VI'S PER-PROGRAM TUNING WORDS, from the measured per-song slot map -----------
  //
  // THE CONVERTER NEEDS THE WORD because FF6's `$DB Tuning` is register-proportional: the driver adds the
  // operand to the pitch register's TUNING-WORD LOW BYTE before the multiply, so the cents depend on the
  // program's own word (see `ff6TuningCentsForWord`). MEASURED on FF6SNES/206 Spinach Rag: program 32's
  // word $60B0 makes tracks 4-7's `$DB 2` +19.53 cents of real detune -- the doubled piano lines' chorus;
  // the superseded unity model called it +0.05 cents and dropped the command.
  //
  // WHERE IT COMES FROM, AND WHY NOT THE ROM. The `$1A00` page is runtime state the APU builds; MEASURED,
  // it occurs ZERO times in the 3 MiB image (docs/49 section 14.5am), so the cartridge cannot supply it.
  // The two generated tables below ARE the snapshots' answer, and both already have their own provenance
  // and gates: `kFf6SlotMap` is the per-song join measured from 166 captures' own directories ("which
  // library sample did program n hold in THIS song"), and `ff6SampleTuningWord` is the per-sample word
  // the same corpus proves is a property of the sample. Joining them is therefore a reading of the
  // oracle, not a second model. A program the song does not load (or one above the slot map's span) keeps
  // `$FFFF`, the driver's own unity sentinel.
  if (probe.variant == Ff6Variant::FinalFantasy6 && songIndex < kFf6SlotMapRows) {
    effective.ff6ProgramTuning.fill(static_cast<std::uint16_t>(0xFFFF));
    for (std::size_t program = 0; program < kFf6CtSlotCount && program < kFf6SlotSpan; ++program) {
      const std::int16_t row = kFf6SlotMap[songIndex][program];
      if (row < 1) continue;
      effective.ff6ProgramTuning[program] = ff6SampleTuningWord(static_cast<std::size_t>(row - 1));
    }
    effective.haveFf6ProgramTuning = true;
  }
  auto converted = convertFf6SongToFf7(decoded.value, effective);
  if (converted.ok() && probe.variant == Ff6Variant::ChronoTrigger) {
    // THE DRIVER'S OWN $C8 SLIDE TARGETS, exactly as the `.spc` route does it (ff6_spc_encode.cpp): after
    // conversion, annotate each slide with the driver's measured pitch-engine positions. This needs the
    // $1F00 tuning words above; without them the call returns 0 and the semitone-ratio model stood in.
    const std::size_t ctPitchSlides = ff6AnnotateCtDriverPitchSlides(converted.value, effective);
    if (effective.haveCtProgramTuning) {
      converted.value.diagnostics.push_back(
          "CT ROM pitch slides: " + std::to_string(ctPitchSlides) +
          " slide(s) annotated with the driver's own $C8 ramp (targets computed by the measured pitch "
          "routine from the capture's ARAM $1F00 tuning words), so they are not the old semitone-ratio "
          "approximation");
    }
    converted.value.diagnostics.push_back(
        "CT ROM envelope table: " + std::to_string(ctSlotEnvelopes) +
        " program slot(s) for ROM song " + std::to_string(songIndex) +
        " carry the cartridge's own (ADSR1, ADSR2) pair, baked from the song's canonical capture's "
        "ARAM $1F80; each $DC/$E1 for such a program emits the full envelope set through the docs/46 "
        "tables, and the seven 999 ambient captures whose page is filler emit nothing (the bank row's "
        "envelope stands)");
    // THE SONG'S OWN ECHO SETTINGS (2026-10-27). The converter used corpus defaults (EDL 5 = 80 ms) for
    // every CT song; the captures measure EDL 3..15, so most songs echoed at the wrong delay. The table is
    // the canonical capture's live DSP registers, baked by tools/make_ct_rom_echo.py.
    if (const CtRomEchoState* echo = ctRomEchoStateFor(static_cast<int>(songIndex)); echo != nullptr) {
      char line[260];
      std::snprintf(line, sizeof line,
                    "CT ROM echo: EDL %u (%u ms), EFB %u, EVOL %u, EON 0x%02X from the song's canonical "
                    "snapshot's own DSP registers",
                    static_cast<unsigned>(echo->edl), static_cast<unsigned>(echo->edl) * 16u,
                    static_cast<unsigned>(echo->feedback), static_cast<unsigned>(echo->volume),
                    static_cast<unsigned>(echo->routingMask));
      converted.value.diagnostics.push_back(line);
    }
  }
  return converted;
}

}  // namespace akseq::codec::snes
