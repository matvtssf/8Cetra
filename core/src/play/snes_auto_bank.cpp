// Akao Sequencer -- THE SAMPLE BANK OF A GAME THIS BUILD HAS NO LIBRARY FOR.
//
// THE REPORT THIS ANSWERS, verbatim: *"we removed the gates that stopped non FF music from being loaded, and
// non-FF music does load, but we have an issue where the samples don't import. We need to add a function where
// if a game is imported but there's no instrument.json for it, that it should just replace the sample and the
// instrument libraries with its own samples and make instruments from it automatically."* And then, on what to
// do without per-game knowledge: *"just list the samples like they are in the samples/instruments and keep the
// destination samples listed so users can manually assign if they wish"*.
//
// WHY THE EXISTING BUILDERS CANNOT SERVE THIS. `buildFf4BankForImport`, `buildFf5BankForImport` and
// `buildFf6BankForImport` are per-cartridge: each reads a sample table that RESEARCH produced for one game
// (FF4's pointer table, `ff5_sample_library_generated.h`, `ff6_sample_library_generated.h` plus the per-song
// slot map). A foreign V4 image -- Chrono Trigger in this tree -- has the driver, its songs and its samples,
// but none of those tables. So `akaoSnesBankForImport` refuses by name and the import falls back to the FF7
// bank: the user hears PlayStation samples and every track row reads "Sine Wave Mid".
//
// WHAT THIS BUILDER DOES INSTEAD, in the order it differs from the per-game builders:
//
//   1. THE SAMPLES COME FROM THE IMAGE'S OWN PACKED RECORDS. `codec::snes::extractSnesBrrBankFromRom` /
//      `FromSpc` locate them by structure (see `snes_brr_bank.h` for the format and the calibration:
//      FF4 22/22, FF6 63/63, CT 62, all measured). No manifest, no game name, no address knowledge.
//   2. ONE ARTICULATION PER SAMPLE, named `Sample NN` -- literally what the sample is, because inventing a
//      name is a claim. The instrument list and the sample list then show the game's own samples (the
//      InstrumentPanel rebuilds its model from the loaded bank's articulation count and names), which is the
//      "replace the sample and the instrument libraries with its own samples" half of the request.
//   3. NO PROGRAM -> SAMPLE MAP. `$DC ProgramChange`'s operand is an SRCN whose meaning is built at run time
//      by the game's loader -- docs/49 section 14.5ao measured that this assignment is NOT in FF6's cartridge
//      in five encodings, and a foreign game is worse off: this build has no snapshot of it. So the bank
//      leaves `programMap` empty and the player's own rule (`program % articulationCount()`) applies. The
//      mapping modal still lists the song's programs -- now labelled with the sample their audition actually
//      plays -- and the FF7 catalogue on the right, so a user can map manually. Presenting a guessed map as
//      though it were the game's would be the failure shape this file's siblings exist to avoid.
//   4. THE ENVELOPE IS THE AKAO FAMILY'S NEUTRAL ONE (ADSR1 $FF / ADSR2 $E0). It is not a per-game leak: FF6's
//      cartridge holds exactly `FF E0` as its per-program default at ROM 0x05203A (docs/49 section 14.5au), and
//      FF4's driver writes the same pair at note-on. Per-program envelopes are runtime state this route cannot
//      read, and saying so in the report is better than a table of guesses.
//   5. THE TUNING IS THE DEFAULT UNITY KEY. Not one of the game's per-sample tuning words: those live in the
//      same runtime tables (FF6's `$1A00`, FF5's per-slot words). Melodic intervals are therefore right and the
//      absolute pitch of a given instrument may be off by a few semitones; the mapping modal's transpose column
//      is the user's correction.
//
// THE LOOP START IS THE ONE PLACE THIS BUILDER GUESSES, AND IT SAYS SO. A packed record carries the BRR bytes
// and nothing else; whether the sample loops is the END block's flag (read here), but WHERE it loops is the DSP
// directory's loop address, built by the game's loader (FF4 keeps it in a separate ROM table this build knows;
// a foreign game's is not identified). Measured on CT: its looped records set the loop flag on EVERY block, so
// the flags cannot discriminate a loop point either. `chooseUnrecordedLoopStart` picks a start in the sustained
// latter part of the sample, refined by the wrap step, and the report states the count of rows whose loop point
// was chosen rather than read. On the `.spc` route the directory DOES record it and no choice is made.

#include "akseq/play/akao_bank.h"

#include <cmath>

#include "akseq/chip/snes_gain.h"
#include "akseq/chip/snes_sdsp_envelope.h"
#include "akseq/chip/spu_adpcm.h"
#include "akseq/chip/spu_rate.h"
#include "akseq/codec/snes/ff5_rom_songs_generated.h"
#include "akseq/codec/snes/ff5_slot_map_generated.h"
#include "akseq/codec/snes/ff6_rom_songs_generated.h"
#include "akseq/codec/snes/ff6_sample_content_ids_generated.h"  // the DIR-walk content key (WP-B)
#include "akseq/codec/snes/ff6_snapshot_song.h"  // ID666 title -> ROM ordinal, strictly (WP-B)
#include "akseq/codec/snes/ff6_slot_map_generated.h"
#include "akseq/codec/snes/snes_brr_bank.h"
#include "akseq/codec/snes/ct_sample_names.h"  // the user's CT names, joined on the BRR content hash
#include "akseq/codec/snes/ct_rom_slot_map_generated.h"  // the snapshots' recorded per-song DIR slot plans
#include "akseq/codec/snes/ct_rom_sample_fingerprints_generated.h"  // the content-join keys for a moved image
#include "akseq/codec/snes/ct_rom_song_titles_generated.h"  // the matched snapshot's name, for the report line
#include "akseq/codec/snes/ct_rom_slot_adsr_generated.h"  // the per-song $1F80 pairs for the ROM slot bank
#include "akseq/codec/snes/ff6_spc_encode.h"  // probeFf6SpcAram: the snapshot's variant + per-slot tuning table
#include "akseq/codec/snes/akao_snes_v4_convert.h"  // ff6CtSlotEnvelopePresent: CT's per-program envelope rule
#include "akseq/codec/snes/akao_snes_v4_rom.h"  // probeFf6Rom: is this image Chrono Trigger's V4-CT?
#include "akseq/play/streamed_sample_animation.h"  // the reference recording as one long looping sample
#include "akseq/codec/snes/akao_snes_v1.h"       // probeSnesRom (FF4 identity)
#include "akseq/codec/snes/akao_snes_v3.h"       // probeSd2Spc / probeFf5Spc: the slot bank's V3 tuning fallback
#include "akseq/codec/snes/akao_snes_v3_rom.h"   // probeFf5Rom (FF5 identity)
#include "akseq/codec/snes/ff6_sample_library_generated.h"  // the eight resident rows
#include "akseq/codec/snes/ct_sfx_samples_generated.h"  // CT's nine resident SFX rows (the oracle-measured set)
#include "akseq/codec/snes/konami_to_akao.h"
#include "akseq/codec/snes/snes_sample_names_generated.h"
#include "akseq/codec/snes/snes_spc.h"
#include "akseq/codec/snes/streamed_samples_generated.h"  // the Mesen capture: per-fixture streamed-sample evidence
#include "akseq/play/loop_alignment.h"
#include "akseq/play/streamed_sample_animation.h"
#include "akseq/base/sha256.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <span>
#include <string_view>
#include <string>
#include <vector>

namespace akseq::play {
namespace {

constexpr double kAutoSourceRate = static_cast<double>(chip::spu::kSpuNativeRate);  // 44100
constexpr double kAutoCartridgeRate = 32000.0;  // the S-DSP's own rate
// $2000 is the section the FF5 and FF6 builders use, chosen so a replacement cannot silently overwrite the
// FF7 image's own samples. The generic bank is a replacement too, so it uses the same address.
constexpr std::uint32_t kAutoBankSpuDest = 0x2000;
// The same rate band and extension bound the per-game builders use. The band is a quality/memory choice, not a
// taste: a BRR loop start and length are multiples of 16, so the exact grid's reachable rates are 28000 and
// 56000 in this band (derivation in loop_alignment.h).
constexpr double kAutoLoopRateMin = 24000.0;
constexpr double kAutoLoopRateMax = 60000.0;
constexpr std::size_t kAutoLoopMaxCopies = 40;
// A decoded sample shorter than this is not an instrument; the per-game builders use the same floor (32 PCM
// frames = two BRR blocks).
constexpr std::size_t kAutoMinPcmSamples = 32;
// The loop start a record does not carry is chosen from this part of the sample onward. A third of the way in
// is after any plausible attack and still leaves a long sustained region to loop.
constexpr std::size_t kAutoLoopSearchNumerator = 3;
// The shortest chosen loop body, in source samples (~64 ms at 32 kHz). A shorter body loops too fast to sound
// like a held note -- the failure the FF4 flute's two-block loop produced (docs/24 section 1.2).
constexpr std::size_t kAutoMinLoopBody = 2048;

// ---- CONTENT-JOIN PRIMITIVES (docs/124 section 124.6) ---------------------------------------------
// The CT slot plan's payload offsets are US-cartridge addresses; a regional revision holds the same bytes at
// other addresses. The baked fingerprints in `ct_rom_sample_fingerprints_generated.h` are the key: FNV-1a 64
// over the first 16 bytes is the search key, SHA-256[0..7] is the verifier. These live in the first anonymous
// namespace because both the percussion-array locator (above the slot bank) and the payload search use them.
namespace snes = akseq::codec::snes;
constexpr std::size_t kCtDrumRecordBytes = 36;
// Of the 83 measured percussion records the Japan revision on the CT PSX disc keeps 81 identical; the
// shape-valid lookalike table that image also contains keeps none.
constexpr std::size_t kCtDrumRecordHashMinMatches = 40;

[[nodiscard]] std::uint64_t loadLe64(const std::uint8_t* bytes) noexcept {
  std::uint64_t value = 0;
  for (int i = 7; i >= 0; --i) value = (value << 8) | bytes[i];
  return value;
}

[[nodiscard]] std::string hexText(std::uint64_t value) {
  std::string text;
  const char digits[] = "0123456789ABCDEF";
  do {
    text.insert(text.begin(), digits[value & 0xF]);
    value >>= 4;
  } while (value != 0);
  return text;
}

[[nodiscard]] std::uint64_t fnv1a64(std::span<const std::uint8_t> bytes) noexcept {
  std::uint64_t value = 0xCBF29CE484222325ULL;
  for (const std::uint8_t byte : bytes) {
    value ^= byte;
    value *= 0x100000001B3ULL;
  }
  return value;
}

[[nodiscard]] std::uint64_t contentHashAt(std::span<const std::uint8_t> image, std::size_t offset,
                                         std::size_t length) {
  if (offset > image.size() || length > image.size() - offset) return 0;
  base::Sha256 hash;
  hash.update(image.subspan(offset, length));
  const std::array<std::uint8_t, 32> digest = hash.finish();
  return loadLe64(digest.data());
}


// =============================================================================
// THE LOOP START NO CARTRIDGE RECORD STORES
// =============================================================================
//
// Measured on the images this tree holds, and each fact rules out a shortcut:
//   * THE BRR LOOP FLAG IS NOT A LOOP POINT. FF4's ten looped instruments set bit 1 on EVERY block (docs/24
//     section 12's own measurement, and the ROM's loop table gives their real offsets: sample 1 -> +27 bytes,
//     sample 7 -> +369). CT's looped records do the same. So "the first flagged block" would be block 0 for
//     every looped sample, i.e. looping the attack -- the exact defect that turned FF4's flute into a 46 Hz
//     pulse train (docs/24).
//   * THE SAMPLE'S OWN LENGTH IS NO HELP EITHER: a 0.4 s string sample looped whole re-attacks five times a
//     second.
// So the start is CHOSEN, from the sustained latter part, and the choice is a seam search in the source domain:
// the candidate whose wrap step is smallest RELATIVE TO THE MATERIAL'S OWN step wins. That normalisation is the
// reusable part -- an absolute step threshold passes quiet material and fails loud material, and this project
// has already been wrong once by reading a wrap step as an absolute number (docs/49 section 17).
//
// A candidate must also carry real material: `suffixPeak[start]` at least a quarter of the sample's own peak.
// Without that the minimum wrap step is trivially found in a fade-out tail, and the loop would sustain silence.
std::size_t chooseUnrecordedLoopStart(std::span<const std::int16_t> pcm) {
  const std::size_t total = pcm.size();
  if (total < kAutoMinLoopBody + 2 * kPsxSamplesPerBlock) return 0;
  const std::size_t first = ((total / kAutoLoopSearchNumerator + 15u) / 16u) * 16u;
  const std::size_t last = total > kAutoMinLoopBody ? total - kAutoMinLoopBody : 0;
  if (first >= last) return 0;

  // The material's own step, as the normaliser. One pass, over the whole sample: a local baseline would let a
  // quiet passage make a large absolute step look small.
  double sumStep = 0.0;
  for (std::size_t i = 1; i < total; ++i) {
    sumStep += std::fabs(static_cast<double>(pcm[i]) - static_cast<double>(pcm[i - 1]));
  }
  double meanStep = total > 1 ? sumStep / static_cast<double>(total - 1) : 0.0;
  if (meanStep < 1.0) meanStep = 1.0;

  // The peak a candidate's remaining material has to reach: a quarter of the sample's own.
  std::vector<std::int16_t> suffixPeak(total, 0);
  std::int16_t running = 0;
  for (std::size_t i = total; i-- > 0;) {
    const auto magnitude = static_cast<std::int16_t>(pcm[i] < 0 ? -pcm[i] : pcm[i]);
    running = std::max(running, magnitude);
    suffixPeak[i] = running;
  }
  const double requiredPeak = 0.25 * static_cast<double>(running);

  std::size_t best = first;
  double bestScore = 1e300;
  for (std::size_t start = first; start <= last; start += 16u) {
    if (static_cast<double>(suffixPeak[start]) < requiredPeak) continue;
    const double seam =
        std::fabs(static_cast<double>(pcm[start]) - static_cast<double>(pcm[total - 1u]));
    const double score = seam / meanStep;
    if (score < bestScore - 1e-9) {
      bestScore = score;
      best = start;
    }
  }
  return best;
}

// The bank's own instrument name for a row: what the sample IS, with no claim about what it plays.
std::string sampleName(std::size_t index) {
  char buffer[16];
  std::snprintf(buffer, sizeof buffer, "Sample %02zu", index + 1);
  return std::string(buffer);
}

// ---- WHICH LIBRARY ROW A SNAPSHOT DIRECTORY SLOT'S BYTES ARE (docs/175 WP-B) -------------------------
//
// The FF6 library's content keys, generated by tools/make_ff6_sample_content_ids.py: one (length, FNV-1a 64)
// pair per library row over the row's whole BRR stream (directory start through the END-flagged block,
// leading silent block included). Walking a slot from its DIR start and fingerprinting it therefore recovers
// the library row the snapshot ACTUALLY loads -- without the cartridge and without a usable ID666 title. It is
// the extraction's own resolution method (`library/banks/ff6.sample_library.json`
// `counts.snapshotsResolvedByContent` = 163/166) in a run-time form.
//
// THE ROW IS ONLY ACCEPTED WHEN BOTH KEYS MATCH AND THE HIT IS UNIQUE, the same rule the generator enforces:
// a foreign stream would need a 64-bit collision with one of the 71 rows to be misnamed. An END flag that is
// never found inside ARAM is not a sample: the caller gets an empty name and keeps whatever it had.
[[nodiscard]] std::string ff6ContentKeyedName(std::span<const std::uint8_t> aram, std::uint32_t start) {
  if (start == 0 || start == 0xFFFFu) return {};
  std::uint64_t fingerprint = 0xCBF29CE484222325ULL;
  std::size_t length = 0;
  std::uint32_t at = start;
  bool ended = false;
  while (at + 9U <= aram.size()) {
    for (std::uint32_t i = 0; i < 9U; ++i) {
      fingerprint ^= aram[at + i];
      fingerprint *= 0x100000001B3ULL;
    }
    length += 9U;
    const bool end = (aram[at] & 1U) != 0;
    at += 9U;
    if (end) {
      ended = true;
      break;
    }
  }
  if (!ended) return {};
  for (std::size_t position = 0; position < snes::kFf6SampleContentIdCount; ++position) {
    const snes::Ff6SampleContentId& id = snes::kFf6SampleContentIds[position];
    if (static_cast<std::size_t>(id.lengthBytes) == length && id.fnv1a64 == fingerprint) {
      return std::string(snes::ff6LibraryName(static_cast<int>(position)));
    }
  }
  return {};
}

[[nodiscard]] std::string ff4ContentKeyedName(std::span<const std::uint8_t> aram, std::uint32_t start) {
  if (start == 0 || start == 0xFFFFu || start + 9u > aram.size()) return {};
  std::uint32_t at = start;
  bool ended = false;
  while (at + 9u <= aram.size()) {
    const bool end = (aram[at] & 1u) != 0;
    at += 9u;
    if (end) {
      ended = true;
      break;
    }
  }
  if (!ended) return {};
  const std::int32_t sampleId =
      snes::ff4SampleIdForBrr(aram.subspan(start, static_cast<std::size_t>(at - start)));
  return sampleId > 0 ? snes::ff4SampleName(sampleId) : std::string{};
}

// THE GAME'S OWN NAME FOR EACH SAMPLE IN A SNAPSHOT, keyed by ARAM start address.
//
// A snapshot's DSP directory tells the hardware WHICH BYTES play for each slot, but not what the sample IS.
// The tree already knows that, per game: `kFf5SlotMap` / `kFf6SlotMap` join a song's slot to a row of the
// reference sample library, and the libraries' names are embedded beside this file. Using them means a bank
// built from a supplied snapshot says "kick"/"rsnare"/"crash" instead of "Sample 07", which is what lets the
// drum bake see the game's own percussion rows (it classifies rows by NAME) and lets the mapping modal offer
// the game's vocabulary in its OUTPUT column.
//
// THREE THINGS HAD TO BE FIXED HERE (docs/175 WP-B, 2026-11-12), each measured over the 166 FF6SNES fixtures:
//
//   1. THE GAME CAME FROM THE TITLE. The FF5 table was tried FIRST, and four FF6 song titles are shared
//      with FF5 titles ("The Prelude", "The Decisive Battle", "The Fierce Battle", and "Fanfare" matching
//      FF5's "Victory's Fanfare" as a suffix), so 9 fixtures joined the FF5 slot map and would have carried
//      the WRONG GAME'S names. The driver probe decides the game now; the title only names the song.
//   2. THE TITLE MATCH WAS A FIRST-MATCH SUFFIX. "Fanfare" suffix-matched "999 Unused Fanfare" before its
//      own "106 Fanfare", and a failed join meant NO names at all (the track list fell back to placeholders).
//      `ff6SnapshotSongIndex()` (ff6_snapshot_song.h) is exact, then exact-remainder after the catalogue
//      token, with the multi-snapshot unions named explicitly and ambiguity returning no join.
//   3. AN EMPTY OR GARBAGE ID666 TITLE COULD NOT JOIN AT ALL, and that is not rare: `999 Train` has an EMPTY
//      title, `216 uh` is `"??"`, and five union captures (314b/314c, 315b, 3.15, 999 Strong Wind) carry a
//      part title the table does not hold. So each loaded slot is ALSO identified by its OWN CONTENT: the
//      DIR entry's BRR stream is walked to its END block and fingerprinted against
//      `kFf6SampleContentIds`, which is the extraction's own resolution method (163/166 snapshots resolved
//      by content) in a run-time form. Content wins over the slot map when both answer.
//
// AN UNKNOWN SNAPSHOT IS NOT A GUESS: an empty map is returned and every row keeps its placeholder, exactly
// the behaviour before this existed. No names beat another song's names.
std::map<std::uint32_t, std::string> snapshotSampleNames(std::span<const std::uint8_t> spc) {
  namespace snes = akseq::codec::snes;
  std::map<std::uint32_t, std::string> names;
  if (spc.size() < snes::kSpcSnapshotSize) return names;
  auto snapshot = snes::SpcSnapshot::fromBytes(spc);
  if (!snapshot.ok()) return names;
  const std::string title = snapshot.value.title();
  const auto aram = snapshot.value.aram();
  const auto dsp = snapshot.value.dsp();
  const std::uint32_t directoryBase = static_cast<std::uint32_t>(dsp[0x5Du]) << 8;
  if (directoryBase + 0x400u > aram.size()) return names;

  // WHICH GAME THIS SNAPSHOT IS, FROM ITS DRIVER RATHER THAN ITS TITLE. The V4 driver probe answers FF6
  // (and CT/BSGAME, which are NOT FF6 and must not take this library); a V3 image answers with the
  // FF5/SD2 probes. Only a native Final Fantasy VI image may use `kFf6SlotMap` / `kFf6SampleContentIds`.
  const snes::Ff6AramProbe v4 = snes::probeFf6SpcAram(aram);
  const bool ff6Image = v4.isFf6 && v4.variant == snes::Ff6Variant::FinalFantasy6;
  const bool ff4Image = !v4.isFf6 && snes::ff4DriverImageInAram(aram);
  if (ff4Image) {
    // FF4's driver uploads the song's samples into DIR slots 0x40..0x4F (and keeps any resident SFX
    // earlier in the table). Identify each slot's bytes by content (`ff4SampleIdForBrr`) so the auto bank
    // carries the game's canonical instrument/percussion names without guessing on unknown snapshots.
    for (int slot = 0; slot < 0x80; ++slot) {
      const std::size_t entry = static_cast<std::size_t>(directoryBase) + 4u * static_cast<std::size_t>(slot);
      if (entry + 2u > aram.size()) break;
      const std::uint32_t start = static_cast<std::uint32_t>(
          aram[entry] | (static_cast<std::uint16_t>(aram[entry + 1]) << 8));
      if (start == 0 || start == 0xFFFFu) continue;
      std::string contentName = ff4ContentKeyedName(aram, start);
      if (!contentName.empty()) names.emplace(start, std::move(contentName));
    }
    return names;
  }
  bool ff5Image = false;
  if (!v4.isFf6) {
    if (const auto file = snes::loadSpc(spc); file.ok()) {
      ff5Image = snes::probeFf5Spc(*file).isFf5 || snes::probeSd2Spc(*file).isSd2;
    }
  }

  // FF5'S JOIN IS DELIBERATELY UNCHANGED: its snapshots' titles already carry the table's own words
  // ("FC 5-1 ..."), and `kFf5RomSongsData` already agrees with them (the WP-B brief says so, and no FF5
  // fixture is in the FF6 corpus this change was measured on).
  int ff5Song = -1;
  if (ff5Image && !title.empty()) {
    const auto titleMatches = [&title](std::string_view tableTitle) {
      if (tableTitle.empty()) return false;
      if (tableTitle == title) return true;
      return tableTitle.size() > title.size() &&
             tableTitle.substr(tableTitle.size() - title.size()) == title &&
             tableTitle[tableTitle.size() - title.size() - 1] == ' ';
    };
    for (std::size_t i = 0; i < snes::kFf5RomSongsData.size(); ++i) {
      if (titleMatches(snes::kFf5RomSongsData[i].title)) {
        ff5Song = static_cast<int>(i);
        break;
      }
    }
  }
  // THE FF6 SONG, by the strict title rule (exact / unique exact-remainder / the union aliases). -1 is a
  // real answer: the content walk below can still name an untitled snapshot.
  const int ff6Song = ff6Image ? snes::ff6SnapshotSongIndex(title) : -1;
  if (ff5Song < 0 && !ff6Image) return names;

  // FF5's driver addresses 42 slots; FF6's spans 48. The slot map is the join to the library row.
  const int slots = ff5Song >= 0 ? 42 : 48;
  for (int slot = 0; slot < slots; ++slot) {
    const std::size_t entry = static_cast<std::size_t>(directoryBase) + 4u * static_cast<std::size_t>(slot);
    const std::uint32_t start = static_cast<std::uint32_t>(
        aram[entry] | (static_cast<std::uint16_t>(aram[entry + 1]) << 8));
    if (start == 0 || start == 0xFFFFu) continue;
    std::string name;
    if (ff5Song >= 0) {
      if (static_cast<std::size_t>(ff5Song) >= snes::kFf5SlotMapRows) continue;
      const int row = snes::kFf5SlotMap[static_cast<std::size_t>(ff5Song)][static_cast<std::size_t>(slot)];
      if (row >= 0) name = std::string(snes::ff5LibraryName(row));
    } else if (ff6Song >= 0) {
      const std::int16_t row = snes::ff6LibraryRowFor(ff6Song, slot);
      // The FF6 slot map stores the manifest's 1-based index; the embedded names are 0-based positions.
      if (row >= 1) name = std::string(snes::ff6LibraryName(static_cast<int>(row) - 1));
    }
    // THE SNAPSHOT'S OWN CONTENT WINS OVER THE SLOT MAP. This is what names 999 Train (empty ID666 title),
    // 216 uh (`"??"`) and the union captures, and what corrects a title-joined row that disagrees with the
    // bytes the directory actually loads.
    if (ff6Image) {
      std::string contentName = ff6ContentKeyedName(aram, start);
      if (!contentName.empty()) name = std::move(contentName);
    }
    if (name.empty()) continue;
    names.emplace(start, std::move(name));
  }
  return names;
}

// =============================================================================
// ONE BRR SAMPLE, TRANSCODED INTO THE FORM THE PSX BANK PLAYS
// =============================================================================
//
// BOTH THE `.spc` ROUTE AND THE CARTRIDGE ROUTE USE THIS, and that is the point. They disagree about exactly
// one input -- where the loop start comes from -- and once that decision exists the rest is one pipeline: solve
// the loop onto the 28-sample grid if the geometry allows it (the rate is the dependent variable), otherwise
// resample to 44100 Hz and pay the block snap in cents; then encode with `encodeSpuAdpcm`. The CT ROM slot bank
// and the CT `.spc` slot bank must produce IDENTICAL rows for a matched song (`tests/ct_snes.cpp` pins that),
// and a second copy of these decisions would be a second answer.
//
// WHAT IT DOES NOT DO: decode (the caller hands the decoded stream in, so it can count short records) and name
// or tune the row (those are per-route facts). `exactPlan` tells the caller which route the loop took, because
// the import report counts the two.
enum class SnesTranscodeStatus {
  ok,
  unusable,  // nothing encodable (an empty resample): the caller skips this sample
  fatal,     // a solved loop contradicts itself: the caller must refuse the whole bank rather than play a click
};

struct SnesTranscodedSample {
  SnesTranscodeStatus status = SnesTranscodeStatus::unusable;
  std::vector<std::uint8_t> blocks;  // SPU-ADPCM, 16 bytes per block
  std::size_t loopBlock = 0;         // the block carrying the loop start (0 for a one-shot)
  bool looped = false;
  bool exactPlan = false;            // the loop was solved exactly rather than snapped to the 28-sample grid
  double storedRateHz = kAutoCartridgeRate;
  int loopPitchCorrectionCents = 0;
  std::string error;                 // the reason, when status == fatal
};

SnesTranscodedSample transcodeSnesBrrSample(const BrrStream& decoded, bool isLooped,
                                            std::size_t sourceLoop, bool keepLoopStart) {
  SnesTranscodedSample out;
  out.looped = isLooped;
  const std::span<const std::int16_t> source(decoded.pcm);
  std::size_t startSample = sourceLoop;
  std::vector<std::int16_t> extended;
  const std::int16_t* encodeData = source.data();
  std::size_t encodeCount = source.size();
  double storedRate = kAutoCartridgeRate;
  std::size_t loopBlock = 0;
  int loopPitchCorrectionCents = 0;
  bool planned = false;
  ExactLoopPlan usedPlan;
  if (isLooped && sourceLoop < source.size()) {
    const std::size_t body = source.size() - sourceLoop;
    // THE PERIOD IS MEASURED, so the solver's splice menu is whole periods of the material rather than only
    // copy boundaries (see `planExactLoop`: on a long body the copy-only menu needs an 8x extension).
    const std::size_t period = measureLoopPeriodSource(source.subspan(sourceLoop));
    // RECORDED LOOPS KEEP THEIR START (see planExactLoop's `keepLoopStart`): the snapshot directory is the
    // game's own loop, and the solver's later-period alternatives would delay CT's 3-block SFX loops from
    // 1.5 ms to ~10.5 ms -- the user's "none of the imported samples are looping correctly". The cartridge
    // route's generated slot map records the same fact per slot.
    const ExactLoopPlan plan = planExactLoop(source.size(), sourceLoop,
                                             static_cast<double>(period), kAutoCartridgeRate,
                                             kAutoLoopRateMin, kAutoLoopRateMax, kAutoLoopMaxCopies,
                                             keepLoopStart);
    if (plan.solved) {
      planned = true;
      usedPlan = plan;
      storedRate = plan.rate;
      // THE WHOLE SOURCE, then `copies` whole bodies appended. `startSource` indexes THIS array, so it must
      // be built exactly as the plan assumed (docs/49 section 16.2 records the subagent that resampled from
      // the start onward instead and lost the flute's attack).
      extended.reserve(source.size() + plan.copies * body);
      extended.assign(source.begin(), source.end());
      for (std::size_t copy = 0; copy < plan.copies; ++copy) {
        extended.insert(extended.end(), source.begin() + static_cast<std::ptrdiff_t>(sourceLoop),
                        source.end());
      }
      startSample = plan.startSource;
      encodeData = extended.data();
      encodeCount = extended.size();
      if (plan.startOutput % kPsxSamplesPerBlock != 0 || plan.outputSamples % kPsxSamplesPerBlock != 0) {
        out.status = SnesTranscodeStatus::fatal;
        out.error = "a solved loop does not land on the 28-sample grid (an internal contradiction), so no "
                    "bank was built rather than one with a click";
        return out;
      }
    }
  }

  std::vector<std::int16_t> resampled;
  if (isLooped && planned) {
    const std::span<const std::int16_t> encodeSource(encodeData, encodeCount);
    resampled = resamplePcm(encodeSource, kAutoCartridgeRate, storedRate,
                            static_cast<std::int64_t>(startSample), true);
    // THE PLAN'S GUARANTEE, CHECKED RATHER THAN ASSUMED (the same acceptance criteria as the per-game
    // builders): the resampler's rounding and the encoder's blocking are the two places exactness is lost.
    //
    // THE ONE EXCEPTION IS THE RESAMPLER'S OWN `ceil`, and it is handled rather than refused: `resamplePcm`
    // computes `ceil(length * toRate/fromRate)` in FLOATING POINT, so a length the plan establishes is an
    // exact whole number can come out one sample over and be padded to a whole extra block. Left alone that
    // block would LENGTHEN the loop by 28 samples past the grid the rate was solved for -- the exactness the
    // plan exists for, lost to a rounding mode. So an overhang of at most one block is trimmed back to the
    // plan's length (the trimmed samples are the loop's own continuation, computed, not silence), and any
    // other mismatch still refuses the bank.
    if (resampled.size() < usedPlan.outputSamples ||
        resampled.size() - usedPlan.outputSamples > chip::spu::kSamplesPerBlock) {
      out.status = SnesTranscodeStatus::fatal;
      out.error = "a solved loop's encoded length does not match the plan (" +
                  std::to_string(resampled.size()) + " vs " + std::to_string(usedPlan.outputSamples) +
                  "), so no bank was built rather than one whose loop is not the one solved for";
      return out;
    }
    resampled.resize(usedPlan.outputSamples);
    loopBlock = usedPlan.startOutput / chip::spu::kSamplesPerBlock;
  } else if (isLooped) {
    // ---- THE FALLBACK: RESAMPLE TO 44100 AND SNAP THE LOOP TO A BLOCK, PAYING IN CENTS ----------------
    //
    // This is the pipeline the per-game builders used before the exact solve, kept because refusing the
    // whole bank over one awkward loop would cost the user every sample in the game. The measured price is
    // reported: `loopPitchCorrectionCents` is the length error the snap introduced, cancelled on the
    // articulation the way the FF4 builder does it (`row.loopPitchCorrectionCents`'s comment).
    const std::span<const std::int16_t> encodeSource(encodeData, encodeCount);
    storedRate = kAutoSourceRate;
    resampled = resamplePcm(encodeSource, kAutoCartridgeRate, storedRate,
                            static_cast<std::int64_t>(sourceLoop), true);
    if (resampled.empty()) {
      out.status = SnesTranscodeStatus::unusable;
      return out;
    }
    const double ratio = storedRate / kAutoCartridgeRate;
    const std::size_t totalBlocks = resampled.size() / chip::spu::kSamplesPerBlock;
    const std::size_t outLoop = static_cast<std::size_t>(std::llround(
        static_cast<double>(sourceLoop) * ratio));
    loopBlock = (outLoop + chip::spu::kSamplesPerBlock / 2) / chip::spu::kSamplesPerBlock;
    if (loopBlock >= totalBlocks) loopBlock = totalBlocks > 0 ? totalBlocks - 1 : 0;
    const std::size_t ideal = static_cast<std::size_t>(std::llround(
        static_cast<double>(encodeCount - sourceLoop) * ratio));
    const std::size_t actual = resampled.size() - loopBlock * chip::spu::kSamplesPerBlock;
    if (ideal > 0 && actual > 0) {
      loopPitchCorrectionCents =
          -static_cast<int>(std::llround(1200.0 * std::log2(
              static_cast<double>(ideal) / static_cast<double>(actual))));
    }
  } else {
    resampled.assign(source.begin(), source.end());
    resampled.resize(
        ((resampled.size() + chip::spu::kSamplesPerBlock - 1) / chip::spu::kSamplesPerBlock) *
            chip::spu::kSamplesPerBlock,
        0);
    storedRate = kAutoCartridgeRate;
  }
  if (resampled.empty()) {
    out.status = SnesTranscodeStatus::unusable;
    return out;
  }

  const AdpcmStream encoded = encodeSpuAdpcm(
      resampled, isLooped ? static_cast<std::int64_t>(loopBlock * chip::spu::kSamplesPerBlock) : -1);
  if (encoded.blocks.empty()) {
    out.status = SnesTranscodeStatus::unusable;
    return out;
  }
  if (isLooped && encoded.loopBlock != loopBlock) {
    out.status = SnesTranscodeStatus::fatal;
    out.error = "the encoder moved a loop start off the block the plan put it on, so no bank was built "
                "rather than one whose loop address and data disagree";
    return out;
  }
  out.status = SnesTranscodeStatus::ok;
  out.blocks = encoded.blocks;
  out.loopBlock = loopBlock;
  out.exactPlan = planned;
  out.storedRateHz = storedRate;
  out.loopPitchCorrectionCents = loopPitchCorrectionCents;
  return out;
}

// =============================================================================
// CHRONO TRIGGER'S PERCUSSION TABLE AND THE KIT ROWS THE BANKS APPEND
// =============================================================================
//
// THE USER'S REPORT THIS ANSWERS: "Drum kits aren't supported correctly, they're blipping." Before this, a
// CT percussion track's notes were kept at their melodic keys and played through the track's last program, so
// every drum hit was the WRONG SAMPLE at the WRONG PITCH -- the pitch was the melodic octave*12+note, up to
// several octaves away from the drum's own key, which is what turns a drum into a blip.
//
// WHAT A PERCUSSION NOTE IS, measured. While a track is in percussion mode (the driver's `$FB`/`$FC` switch)
// the note byte's low part is an INDEX into the driver's percussion table, not a pitch:
//
//     noteIndex = byte / 14        (only indices 0..11 play a note; 12/13 are the tie/rest classes)
//
// and the table is TWELVE 3-byte entries at ARAM $F120 -- `[SRCN slot, key, pan]` -- because 12 is the largest
// index a note byte can carry. VGMTrans' AkaoSnesDrumKitRgn is the reference reading of the same structure:
// its region for index i has key range i+KEY_BIAS (60), sampNum = entry.srcn, unityKey =
// (sample unity key + 60) - entry.key + i, and the entry's pan when that byte's bit 7 is clear. An entry whose
// SRCN is 0 is a HOLE ("no drum at this index"): VGMTrans makes no region for it, so a hole note is silence.
// That is the model implemented here.
//
// MEASUREMENTS THAT PIN IT (scratch/ct/drums_probe*.py, scratch/ct/drum_scan.cpp):
//   * 43 distinct non-empty tables over the 92 rips; 186 valid entries; holes are common (102's table has
//     three entries at indices 0, 2 and 7). A table read that STOPPED at the first zero would give 102 ONE
//     drum instead of three.
//   * THE CARTRIDGE HOLDS THE SAME TABLES: 36-byte records at ROM 0x71871, stride 36, songs 0..82 (83
//     records). 46 of the 92 rips' 36-byte tables appear verbatim in the cartridge, and for every one of the
//     82 matched songs the cartridge record equals the canonical snapshot's $F120 table byte for byte --
//     80/82 exactly, the other two being ONE swap explained below. The 42-byte/14-entry reading does not
//     align (the live table's last 6 bytes are uninitialized RAM left over from whatever was there before).
//   * 41 of the 82 songs have drums; 18,659 percussion notes in total, and ZERO of them hit a hole when the
//     correct record is used (scratch/ct/drum_scan.cpp). The silent hole row below is therefore insurance
//     against a patched image, not something the game's own patterns need.
//
// THE ONE MUSIC-ID SWAP, measured. The cartridge array is ordered by the GAME's music-ID order, which equals
// the V4 header-scan order for every song except Morning Sunlight (header 14) and Robo's Theme (header 15):
// record 14 is Robo's Theme's five-drum kit and record 15 is empty, while header 15 is Robo's Theme. The
// snapshots settle it: 209 Robo's Theme.spc's live table IS record 14, and its 299 percussion notes use
// exactly the indices record 14 fills {0,2,4,5,7} while every one of them would be a hole in record 15. The
// SLOT SET is the second proof and the runtime gate: a song's kit can only name SRCN slots the song's own
// loader loaded, and record 14's slots {36,37,38} are NOT in song 14's plan (which stops at 34), so song 14
// cannot own it. With the swap applied, the cartridge and the snapshots agree 82/82.
//
// HOW THE KIT REACHES THE PLAYER. One articulation per real entry, identical on both routes, reached by the
// reserved program range `AkaoBank::kPercussionProgramBase + drumIndex` (64..75; a CT `$DC` operand is a
// 6-bit S-DSP SRCN slot, so 64+ cannot be a melodic program in this driver). The converter emits that program
// and note key 60+index for percussion-mode notes; the row's unityKey carries the entry's key so the drum
// sounds at the pitch the cartridge asks for, and `percussionPan` carries the entry's pan for that note only.
// Because both routes append the same rows in the same order, the song-24 ROM/.spc bank parity check stays a
// row-for-row equality (tests/ct_snes.cpp section F).
constexpr std::size_t kCtDrumCount = 12;
// The converter's and the bank's program ranges are ONE contract: the converter emits `ProgramChange
// kFf6CtPercussionProgramBase + drumIndex`, the bank maps that program to its drum row. Coupled here so the
// two constants cannot drift apart silently (both headers are reachable from this translation unit).
static_assert(akseq::play::AkaoBank::kPercussionProgramBase ==
                  akseq::codec::snes::kFf6CtPercussionProgramBase,
              "the converter's percussion program range and the bank's must be the same range");
// The cartridge record array, measured: base 0x71871, 36-byte stride, one record per song index 0..82.
constexpr std::uint32_t kCtDrumRecordRomBase = 0x71871;
constexpr std::uint32_t kCtDrumRecordStride = 36;
constexpr std::size_t kCtDrumRecordSongs = 83;
// The whole-array structural floor. Measured: 185 valid entries and ZERO out-of-domain entries across the 83
// records. A floor (not the exact count) keeps a translated or patched dump readable, while a wrong offset
// (the initial 0x0813E5 driver-relative candidate, for example) fails immediately: it contains no such run.
constexpr std::size_t kCtDrumRecordMinValidEntries = 150;
// The largest SRCN slot the S-DSP offers. VGMTrans caps V4's directory walk at 0x3F for the same reason.
constexpr std::uint8_t kCtDrumMaxSrcn = 0x3F;

struct CtDrumEntry {
  std::uint8_t srcn = 0;
  std::uint8_t key = 0;
  std::uint8_t pan = 0;
};

struct CtDrumKit {
  std::array<CtDrumEntry, kCtDrumCount> entries{};
  [[nodiscard]] bool present(std::size_t index) const noexcept {
    return index < entries.size() && entries[index].srcn != 0;
  }
  [[nodiscard]] std::size_t count() const noexcept {
    std::size_t n = 0;
    for (std::size_t i = 0; i < entries.size(); ++i) {
      if (present(i)) ++n;
    }
    return n;
  }
};

// The .spc route's kit: the snapshot's live ARAM $F120 table, 12 entries.
void readCtDrumKitFromAram(std::span<const std::uint8_t> aram, CtDrumKit* out) {
  static constexpr std::uint32_t kPercussionTableAram = 0xF120;
  for (std::size_t i = 0; i < kCtDrumCount; ++i) {
    const std::uint32_t at = kPercussionTableAram + static_cast<std::uint32_t>(i) * 3u;
    out->entries[i] = at + 3u <= aram.size()
                          ? CtDrumEntry{aram[at], aram[at + 1u], aram[at + 2u]}
                          : CtDrumEntry{};
  }
}

// Which cartridge record belongs to a V4 header index. Identity except the measured music-ID swap.
[[nodiscard]] std::size_t ctDrumRecordSongFor(std::size_t songIndex) noexcept {
  if (songIndex == 14) return 15;  // Morning Sunlight: empty record (no drums)
  if (songIndex == 15) return 14;  // Robo's Theme: its kit is stored one record earlier
  return songIndex;
}

// The whole array's shape, as measured. A wrong base cannot produce 83 well-formed 12-entry records with
// >=150 in-domain entries. Up to a few records are tolerated as malformed because the Japan revision on the
// CT PSX disc carries two records past its real kits (its array keeps 81 kits; the US dump keeps 81 too and
// pads the rest). The hash gate below is the strict one; this shape is the cheap structural filter.
constexpr std::size_t kCtDrumRecordMaxMalformedRecords = 4;
[[nodiscard]] bool ctDrumRecordArrayLooksSaneAt(std::span<const std::uint8_t> rom,
                                                std::size_t base) noexcept {
  const std::size_t needed =
      base + static_cast<std::size_t>(kCtDrumRecordStride) * kCtDrumRecordSongs;
  if (rom.size() < needed) return false;
  std::size_t valid = 0;
  std::size_t malformedRecords = 0;
  for (std::size_t song = 0; song < kCtDrumRecordSongs; ++song) {
    const std::uint8_t* record = rom.data() + base + kCtDrumRecordStride * song;
    bool malformed = false;
    for (std::size_t i = 0; i < kCtDrumCount; ++i) {
      const std::uint8_t srcn = record[3 * i];
      if (srcn == 0) continue;
      const std::uint8_t key = record[3 * i + 1];
      const std::uint8_t pan = record[3 * i + 2];
      if (srcn > kCtDrumMaxSrcn || key > 0x7F || pan >= 0x80) {
        malformed = true;
        continue;
      }
      ++valid;
    }
    if (malformed) ++malformedRecords;
  }
  return valid >= kCtDrumRecordMinValidEntries && malformedRecords <= kCtDrumRecordMaxMalformedRecords;
}

// How many of the image's percussion records match the baked SHA-256 prefixes at this base. The shape gate
// alone accepted a shape-valid lookalike table in the Japan cartridge (ROM 0x70E0B) whose records are not the
// game's kits; the real array scores 81/83 there and 83/83 on the US dump, the lookalike scores 0.
[[nodiscard]] std::size_t ctDrumRecordHashesMatchingAt(std::span<const std::uint8_t> rom,
                                                       std::size_t base) noexcept {
  std::size_t matches = 0;
  for (std::size_t song = 0; song < snes::kCtDrumRecordHashCount; ++song) {
    const std::size_t offset = base + kCtDrumRecordBytes * song;
    if (contentHashAt(rom, offset, kCtDrumRecordBytes) == snes::kCtDrumRecordHashes[song]) ++matches;
  }
  return matches;
}

// THE ARRAY IS LOCATED BY ITS SHAPE AND ITS RECORD HASHES, NOT ITS ADDRESS (2026-10-27, the Japan cartridge on
// the CT PSX disc). The recorded base is tried first, so the US dump keeps the measured offset and costs one
// shape check plus 83 hashes; when that fails the image is scanned for a base whose whole 83-record array
// passes the same shape gate AND whose records match the baked hashes. The first-record gate below is only a
// cheap reject (a wrong offset almost always fails it in three bytes).
[[nodiscard]] bool findCtDrumRecordArrayBase(std::span<const std::uint8_t> rom,
                                             std::uint32_t* base) noexcept {
  if (base == nullptr) return false;
  if (ctDrumRecordArrayLooksSaneAt(rom, kCtDrumRecordRomBase) &&
      ctDrumRecordHashesMatchingAt(rom, kCtDrumRecordRomBase) >= kCtDrumRecordHashMinMatches) {
    *base = kCtDrumRecordRomBase;
    return true;
  }
  const std::size_t needed =
      static_cast<std::size_t>(kCtDrumRecordStride) * kCtDrumRecordSongs;
  if (rom.size() < needed) return false;
  const auto recordLooksPlausible = [&rom](std::size_t at) noexcept {
    for (std::size_t i = 0; i < kCtDrumCount; ++i) {
      const std::uint8_t srcn = rom[at + 3 * i];
      if (srcn == 0) continue;
      if (srcn > kCtDrumMaxSrcn || rom[at + 3 * i + 1] > 0x7F || rom[at + 3 * i + 2] >= 0x80) {
        return false;
      }
    }
    return true;
  };
  for (std::size_t candidate = 0; candidate + needed <= rom.size(); ++candidate) {
    if (!recordLooksPlausible(candidate)) continue;
    if (!ctDrumRecordArrayLooksSaneAt(rom, candidate)) continue;
    if (ctDrumRecordHashesMatchingAt(rom, candidate) < kCtDrumRecordHashMinMatches) continue;
    *base = static_cast<std::uint32_t>(candidate);
    return true;
  }
  return false;
}

// The ROM route's kit for one song, gated twice: the array's shape, then the per-song SLOT SET -- a drum
// record can only name SRCN slots the song's own slot plan loads. `slots` are the plan's slots for this song.
// `foundBase`, when given, receives the array base the image actually uses (the recorded one for the US dump).
[[nodiscard]] bool readCtDrumKitFromRom(std::span<const std::uint8_t> rom, std::size_t songIndex,
                                        const std::vector<std::uint16_t>& slots, CtDrumKit* out,
                                        std::string* why, std::uint32_t* foundBase = nullptr) {
  *out = CtDrumKit{};
  std::uint32_t base = 0;
  if (!findCtDrumRecordArrayBase(rom, &base)) {
    if (why != nullptr) {
      *why = "this image holds no 83-record percussion array of the measured shape (12 three-byte entries, "
             "36-byte stride), at the recorded ROM 0x71871 or anywhere else, so no kit is built rather than a "
             "wrong one";
    }
    return false;
  }
  if (foundBase != nullptr) *foundBase = base;
  const std::size_t recordSong = ctDrumRecordSongFor(songIndex);
  if (recordSong >= kCtDrumRecordSongs) return true;  // a placeholder header: no record, no kit
  const std::uint8_t* record =
      rom.data() + static_cast<std::size_t>(base) + kCtDrumRecordStride * recordSong;
  for (std::size_t i = 0; i < kCtDrumCount; ++i) {
    out->entries[i] = CtDrumEntry{record[3 * i], record[3 * i + 1], record[3 * i + 2]};
  }
  // THE SLOT GATE. A record that names a slot this song does not load is another song's kit (the measured
  // 14/15 swap is what put that case on the map), and playing it would be the wrong-sample defect back.
  for (std::size_t i = 0; i < kCtDrumCount; ++i) {
    if (!out->present(i)) continue;
    const std::uint16_t srcn = out->entries[i].srcn;
    if (std::find(slots.begin(), slots.end(), srcn) == slots.end()) {
      if (why != nullptr) {
        *why = "the cartridge record for this song names SRCN slot " + std::to_string(srcn) +
               " at drum index " + std::to_string(i) + ", which this song's slot plan does not load, so the "
               "record is another song's kit and no kit is built";
      }
      *out = CtDrumKit{};
      return false;
    }
  }
  return true;
}

struct CtPercussionAppend {
  std::size_t rows = 0;
  std::size_t holes = 0;
  std::size_t missingSamples = 0;
  std::size_t firstRow = 0;
};

// Append one row per real kit entry, plus ONE shared silent row for hole indices, and map
// `kPercussionProgramBase + index` at every index -- a hole note then plays silence, which is what the
// reference model says a hole is. Called by BOTH bank builders after the PWM row, so the row order and the
// program map are the same on both routes.
CtPercussionAppend appendCtPercussionRows(AkaoBank& bank, std::vector<std::int32_t>& programMap,
                                          std::uint32_t& cursor, const CtDrumKit& kit) {
  CtPercussionAppend out;
  out.firstRow = bank.articulations.size();
  const auto programSlot = [&](std::int32_t program) -> std::int32_t {
    if (program < 0 || static_cast<std::size_t>(program) >= programMap.size()) return -1;
    return programMap[static_cast<std::size_t>(program)];
  };
  // The hole row is appended LAZILY, so a kit with no holes costs neither a sample nor a row.
  std::int32_t silentRow = -1;
  for (std::size_t k = 0; k < kCtDrumCount; ++k) {
    if (!kit.present(k)) {
      ++out.holes;
      continue;
    }
    const CtDrumEntry& entry = kit.entries[k];
    const std::int32_t source = programSlot(static_cast<std::int32_t>(entry.srcn));
    if (source < 0 || static_cast<std::size_t>(source) >= bank.articulations.size()) {
      // The kit names a slot this bank has no row for. Counted rather than played as a wrong sample.
      ++out.missingSamples;
      ++out.holes;
      continue;
    }
    AkaoArticulation art = bank.articulations[static_cast<std::size_t>(source)];
    // THE PITCH, from VGMTrans' AkaoSnesDrumKitRgn::initializePercussionRegion:
    //   region key = drumIndex + 60,  unityKey = (sample unity + 60) - entry.key + drumIndex
    // so the note the converter emits (60 + drumIndex) sounds the sample at `entry.key`'s absolute key.
    art.unityKey = art.unityKey + 60 + static_cast<int>(k) - static_cast<int>(entry.key);
    art.percussionIndex = static_cast<std::int16_t>(k);
    art.percussionPan = entry.pan < 0x80 ? static_cast<std::int16_t>(entry.pan & 0x7F) : -1;
    const std::string sourceName = bank.nameForArticulation(static_cast<std::size_t>(source));
    bank.articulationNames.push_back("Drum " + std::to_string(k) +
                                     (sourceName.empty() ? "" : ": " + sourceName));
    bank.articulations.push_back(art);
    const std::int32_t row = static_cast<std::int32_t>(bank.articulations.size() - 1);
    const std::size_t program = static_cast<std::size_t>(AkaoBank::kPercussionProgramBase) + k;
    if (programMap.size() <= program) programMap.resize(program + 1u, -1);
    programMap[program] = row;
    ++out.rows;
  }
  if (out.holes > 0 && out.rows > 0) {
    // ONE silent row for every hole index. One PSX block of silence, looping on itself: a hole note keys
    // this row and produces nothing, which is how the reference kit models "no drum here".
    const std::vector<std::int16_t> silence(chip::spu::kSamplesPerBlock, 0);
    const AdpcmStream encoded = encodeSpuAdpcm(silence, 0);
    AkaoArticulation art;
    art.spuStart = cursor;
    art.spuLoop = cursor;
    art.adsrFields = ff4AdsrFields();
    art.adsr = adsrFromFields(art.adsrFields.data());
    art.unityKey = 60;
    art.percussionIndex = -1;
    art.percussionPan = -1;
    bank.samples.insert(bank.samples.end(), encoded.blocks.begin(), encoded.blocks.end());
    bank.articulationNames.emplace_back("Percussion hole (no drum)");
    bank.articulations.push_back(art);
    silentRow = static_cast<std::int32_t>(bank.articulations.size() - 1);
    cursor += static_cast<std::uint32_t>(encoded.blocks.size());
    for (std::size_t k = 0; k < kCtDrumCount; ++k) {
      if (kit.present(k)) continue;
      const std::size_t program = static_cast<std::size_t>(AkaoBank::kPercussionProgramBase) + k;
      if (programMap.size() <= program) programMap.resize(program + 1u, -1);
      if (programMap[program] < 0) programMap[program] = silentRow;
    }
  }
  bank.percussionRows = out.rows;
  bank.percussionFirstRow = out.firstRow;
  return out;
}

// =============================================================================
// CHRONO TRIGGER'S RESIDENT PWM PULSE ROW (instrument 16)
// =============================================================================
//
// WHY IT IS NOT PART OF THE SAMPLE CHAIN. CT's driver keeps instrument 16's sample in its OWN variable area,
// not in the song's packed chain: every snapshot's DIR slot 16 points at ARAM $1DC2 (or $1DAA in the one rip
// whose driver image sits $18 lower), a 45-byte BRR stream that decodes to a pulse -- a silent attack block and
// a 64-sample loop whose high run is the duty. The chain rule therefore drops it, which would leave a song
// using program 16 with NO sample. Mesen on 313 World Revolution showed voice 4 playing SRCN 16 while the
// driver rewrote that payload every ~13 frames, duty 0.516..0.984 -- the PWM LFO (docs/94 section 6).
//
// THE ROW IS THE CAPTURED PULSE, and it is a normal row: export copies its source BRR bytes verbatim, so a
// SNES/PSX export keeps the captured duty. The PLAYER animates it from the precomputed frames below -- the
// one place a PWM is synthesised, as the user specified.
//
// ONE CONSTRUCTION, TWO ROUTES. The `.spc` slot bank calls this after reading slot 16 from the snapshot's DIR
// (so it knows the captured pulse's file offset); the ROM slot bank calls it from its generated plan (which
// proves the same resident pulse is behind slot 16) but has no snapshot offset to name. The frames, the row's
// tuning, envelope, name and stored bytes are identical either way, which is what makes a matched CT song's
// ROM bank and `.spc` bank agree row for row.
//
// THE FRAME SET AND THE DUTY LAW WERE RE-DERIVED 2026-10-20, from a dense per-frame Mesen trace of
// "313 World Revolution" (`scratch/ct/pwm_fine_probe.py`: 15,116 polls / 3,753 frames, ~4 polls per frame).
// The driver rewrites the resident payload EVERY EMULATED FRAME; the width is a TRIANGLE over 33..63 samples
// of the 64-sample loop (31 distinct k/64 values); the period is 19.716 frames = 3.048 Hz. The previous
// 33 frames over duty 0.50..0.99 driven by a 1.15 Hz SINE came from a ~13-frame poll whose four-sample
// recurrence was an ALIAS of this staircase -- so both the frame set (31 frames at the driver's own k/64
// quantisation) and the law (triangle, once per emulated frame, 3.048 Hz) are the measurement now.
constexpr std::size_t kCtPwmRateHz = 56000;      // 2 ms loop = 112 samples, exactly four PSX blocks
constexpr std::size_t kCtPwmAttackSamples = 28;  // one silent PSX block, mirroring the source's block 0
constexpr std::size_t kCtPwmLoopSamples = 112;
// The measured width range, in 64th-of-loop units: 33..63 inclusive is 31 frames.
constexpr std::size_t kCtPwmWidthMin = 33;
constexpr std::size_t kCtPwmWidthMax = 63;
constexpr std::size_t kCtPwmFrameCount = kCtPwmWidthMax - kCtPwmWidthMin + 1u;
constexpr std::size_t kCtPwmSourceBrrBytes = 45;  // the driver-resident pulse: one attack + four loop blocks
// THE CARTRIDGE'S COPY OF THE PULSE. Slot 16's pulse is the driver's own instrument (docs/94 section 6); the
// cartridge holds its UNMODULATED template at ROM 0x74087 - one silent block plus four full-scale blocks, the
// last carrying END|LOOP (measured: headers 02 C2 C2 C2 C3). The runtime duty is rewritten by the driver and
// is reproduced by the frames `appendCtPwmPulseRow` bakes; this address is the pulse row's honest cartridge
// source when a bank carries one (workspace probe: the 45 bytes walk exactly to that last block).
constexpr std::uint32_t kCtPwmTemplateRomAddress = 0x74087;
constexpr std::int16_t kCtPwmAmplitude = 18000;

struct CtPwmPulseRow {
  bool appended = false;
  std::size_t frames = 0;
};

CtPwmPulseRow appendCtPwmPulseRow(AkaoBank& bank, std::uint32_t& cursor, std::uint32_t sourceBrrOffset,
                                  std::uint32_t sourceBrrBytes, std::uint16_t sourceDirSlot = 16u,
                                  const char* name = "PWM pulse (instrument 16)") {
  CtPwmPulseRow out;
  std::vector<std::int16_t> pwmPcm(kCtPwmAttackSamples + kCtPwmLoopSamples, 0);
  std::vector<std::vector<std::uint8_t>> frames;
  bool framesOk = true;
  std::size_t pwmBlockCount = 0;
  for (std::size_t f = 0; f < kCtPwmFrameCount && framesOk; ++f) {
    // The driver's own duty values: k/64 for k = 33..63.
    const double duty = static_cast<double>(kCtPwmWidthMin + f) / 64.0;
    const std::size_t high = static_cast<std::size_t>(
        std::llround(static_cast<double>(kCtPwmLoopSamples) * duty));
    for (std::size_t i = 0; i < kCtPwmLoopSamples; ++i) {
      pwmPcm[kCtPwmAttackSamples + i] = i < high ? kCtPwmAmplitude : 0;
    }
    const AdpcmStream encoded = encodeSpuAdpcm(pwmPcm, static_cast<std::int64_t>(kCtPwmAttackSamples));
    if (!encoded.looped || encoded.loopBlock != 1u || encoded.blocks.empty() ||
        encoded.blocks.size() % 16u != 0u ||
        (pwmBlockCount != 0u && encoded.blocks.size() != pwmBlockCount)) {
      framesOk = false;
      break;
    }
    pwmBlockCount = encoded.blocks.size();
    frames.push_back(encoded.blocks);
  }
  if (!framesOk || frames.size() < 2u || pwmBlockCount != 5u * 16u) return out;
  AkaoArticulation art;
  art.spuStart = cursor;
  art.spuLoop = cursor + 16u;  // block 1: the loop, not the silent attack block
  art.sourceBrrBytes = sourceBrrBytes;
  art.sourceBrrOffset = sourceBrrOffset;
  art.sourceBrrLoop = 9u;
  art.sourceDirSlot = sourceDirSlot;
  const std::array<std::uint8_t, 8> neutral = ff4AdsrFields();
  art.adsrFields = neutral;
  art.adsr = adsrFromFields(neutral.data());
  // THE PWM'S OWN PITCH, FROM THE DENSE S-DSP TRACE (2026-10-27). `scratch/ct/pwm_fine_308 Undersea
  // Palace.json` records voice 0/1 sounding SRCN 16 with PITCH registers 2856/4280/4534/5712 for the model
  // keys 65/72/73/77 -- ratio-exact equal temperament, 4280 at key 72. The row's 56,000 Hz / 112-sample loop
  // is 500 Hz at its recorded rate, so matching the hardware's 4280/4096 * 500 = 522.46 Hz at key 72 needs
  // +76.5 cents on top of that rate. So the measured trim is key 72 + 77 cents IN THE ROW'S OWN STORED-RATE
  // UNIT -- and then the stored rate itself must be folded in, exactly like every other row:
  //
  // THE STORED-RATE FOLD WAS MISSING AND THE ROW PLAYED 4 SEMITONES FLAT (docs/175 WP-I, measured
  // 2026-11-12). The model plays rows at 44,100-Hz semantics (`kPitchRegisterRate`), so this row's
  // 112-sample loop sounds 44100/112 = 393.75 Hz at unity, not 500: the 56,000/44,100 shift is
  // 12*log2(56000/44100) = +413.5 cents and has to be added to the trim for the row to sound like the
  // cartridge. Without it the row played 411.7 Hz where the hardware plays 522.5 Hz. Measured through the
  // spcplay oracle on `308 Undersea Palace` (channel-1 solo vs our track-0 render): a CONSTANT -405..-416
  // cents across every matched note before the fold (median -406 over 52 f0 rows) -- the user's "PWM pitch
  // is off". The `ct_pwm_pitch` test pins the invariant: at model key 72 the row sounds 522.46 Hz.
  //
  // The old `72 - rateTuningShift(56000).semitones` fold this replaced put unity at key 62 and played the
  // pulse ~9 semitones sharp -- wrong in the other direction because it ALSO kept the rate out of the fine
  // cents. Folding BOTH halves (whole semitones into unityKey, remainder into fineTuneCents) is the law
  // every other bank row here uses; this row is now the same.
  const RateTuningShift pwmRateShift = rateTuningShift(kCtPwmRateHz);
  art.unityKey = 72 - pwmRateShift.semitones;
  art.fineTuneCents = 77 + pwmRateShift.cents;
  art.storedRateHz = static_cast<std::uint32_t>(kCtPwmRateHz);
  bank.samples.insert(bank.samples.end(), frames.front().begin(), frames.front().end());
  bank.articulations.push_back(art);
  bank.articulationNames.emplace_back(name);
  out.appended = true;
  out.frames = frames.size();
  // THE MEASURED LAW travels with the frames: triangle, one step per emulated frame, 19.716-frame period,
  // duty 33/64..63/64. Brace-initialised so the rate and range cannot be changed without the frame set.
  AkaoBank::PwmPulse pulse;
  pulse.startAddress = cursor;
  pulse.loopAddress = cursor + 16u;
  pulse.attackBytes = 16u;
  pulse.lfoHz = 3.048;            // 60.0988 / 19.716, measured (see the comment above)
  pulse.updateHz = 60.0988;       // the driver rewrites the payload once per emulated frame
  pulse.dutyMin = static_cast<double>(kCtPwmWidthMin) / 64.0;
  pulse.dutyMax = static_cast<double>(kCtPwmWidthMax) / 64.0;
  pulse.frames = std::move(frames);
  bank.pwmPulse = std::move(pulse);
  cursor += static_cast<std::uint32_t>(pwmBlockCount);
  return out;
}

// THE LEVEL THE STREAMED NOISE MUST MATCH: the RMS of the captured row's OWN samples. This is the same
// PSX-ADPCM the Player plays when the animation is off, so matching it keeps the instrument's level when its
// CONTENTS are replaced. Measured 2026-10-20: the user's reference recording peaks at 255/32767, so writing
// it raw made the stream ~47 dB quieter than the sample it replaces -- Singing Mountain's noise channel
// rendered at rms 5.7 against 300..1000 for the tonal tracks ("sounds like a tone and not a noise sound"),
// and in Voice of Lavos the sample-4 voices are the PMON modulators, so silencing them removed the
// modulation they feed.
[[nodiscard]] double capturedRowRms(const AkaoBank& bank, std::uint32_t spuStart,
                                    std::uint32_t rowBytes) {
  if (rowBytes == 0 || spuStart < bank.spuDest) return 0.0;
  const std::size_t offset = spuStart - bank.spuDest;
  if (offset + rowBytes > bank.samples.size()) return 0.0;
  const std::vector<std::int16_t> pcm = decodeSpuAdpcm(
      std::span<const std::uint8_t>(bank.samples.data() + offset, rowBytes));
  if (pcm.empty()) return 0.0;
  double power = 0.0;
  for (const std::int16_t sample : pcm) power += static_cast<double>(sample) * sample;
  return std::sqrt(power / static_cast<double>(pcm.size()));
}

}  // namespace

// CHRONO TRIGGER'S PERCUSSION KIT, read the way the builders read it (see the header's block).
bool readSnesCtPercussionKitFromAram(std::span<const std::uint8_t> aram,
                                     std::array<SnesPercussionEntry, 12>* entries) {
  if (entries == nullptr) return false;
  CtDrumKit kit;
  readCtDrumKitFromAram(aram, &kit);
  for (std::size_t i = 0; i < entries->size(); ++i) {
    (*entries)[i] = SnesPercussionEntry{kit.entries[i].srcn, kit.entries[i].key, kit.entries[i].pan};
  }
  return true;
}

bool readSnesCtPercussionKitForRomSong(std::span<const std::uint8_t> rom, int songIndex,
                                       std::array<SnesPercussionEntry, 12>* entries, std::string* detail) {
  namespace snes = akseq::codec::snes;
  if (entries == nullptr) return false;
  entries->fill(SnesPercussionEntry{});
  if (songIndex < 0) return false;
  const snes::CtRomSongPlan* plan = snes::ctRomSongPlan(songIndex);
  if (plan == nullptr || plan->matched == 0) {
    if (detail != nullptr) *detail = "the song has no matched-snapshot plan, so no kit is known";
    return false;
  }
  const std::span<const snes::CtRomSlotSample> rows(snes::kCtRomSlotSamples);
  if (plan->firstSlot > rows.size() || plan->slotCount > rows.size() - plan->firstSlot) {
    if (detail != nullptr) *detail = "the song's slot plan is out of range";
    return false;
  }
  std::vector<std::uint16_t> slots;
  slots.reserve(plan->slotCount);
  for (std::size_t i = plan->firstSlot; i < plan->firstSlot + plan->slotCount; ++i) {
    slots.push_back(rows[i].slot);
  }
  CtDrumKit kit;
  if (!readCtDrumKitFromRom(rom, static_cast<std::size_t>(songIndex), slots, &kit, detail)) return false;
  for (std::size_t i = 0; i < entries->size(); ++i) {
    (*entries)[i] = SnesPercussionEntry{kit.entries[i].srcn, kit.entries[i].key, kit.entries[i].pan};
  }
  return true;
}

std::shared_ptr<const AkaoBank> buildSnesAutoBankForImport(std::span<const std::uint8_t> rom,
                                                           std::span<const std::uint8_t> spc,
                                                           std::string* detail) {
  namespace snes = akseq::codec::snes;
  snes::SnesBrrBank extracted;
  std::span<const std::uint8_t> image;
  std::string route;
  if (rom.size() >= 0x100000u) {
    extracted = snes::extractSnesBrrBankFromRom(rom);
    image = rom;
    route = "packed cartridge records";
  } else if (!spc.empty()) {
    // WHICH DIRECTORY SCOPE THIS IMAGE NEEDS (snes_brr_bank.h). MEASURED 2026-10-25: the packed-chain selector
    // built a bank with only the eight resident SFX slots on 10 of 68 FF5 and 22 of 84 FF6 snapshots, because
    // their music samples sit behind a gap in ARAM -- the user's "samples don't load correctly". Those two
    // families therefore read EVERY addressable directory slot. Chrono Trigger and Radical Dreamers keep the
    // chain: their slot banks are pinned row-for-row against the cartridge by `ct_snes` and `rd_rom`, and their
    // per-song evidence is what makes the chain's selection the right one there. An unknown image keeps it too,
    // because nothing establishes that its directory page is a complete program set.
    snes::SpcDirectoryScope scope = snes::SpcDirectoryScope::PackedChain;
    std::uint16_t lastProgramSlot = 47u;
    // FF5'S AND THE V4 FAMILY'S RESIDENT SLOTS LOOP FROM THEIR OWN START (see the extraction's
    // flag). The flag was FF5's measured fact only when it was written (2026-11-08); the FF6/CT
    // reading below is now MEASURED TOO (docs/175 WP-A, 2026-11-11): 313 Last Dungeon's resident
    // pads carry `loop == start` with the repeat bit on their END block, the spcplay oracle
    // SUSTAINS them, and our one-shot encode blipped them -- the user's "tones ... not looping
    // and making blip sounds". FF6/CT (the V4 probe) turn it on; an unprobed image keeps the
    // default reading.
    bool residentLoopAtStartLoops = false;
    if (const auto parsed = snes::SpcSnapshot::fromBytes(spc); parsed.ok()) {
      const snes::Ff6AramProbe v4 = snes::probeFf6SpcAram(parsed.value.aram());
      if (v4.isFf6) {
        if (v4.variant == snes::Ff6Variant::FinalFantasy6) {
          scope = snes::SpcDirectoryScope::AllProgramSlots;
          lastProgramSlot = 47u;  // V4's directory reaches 0..47
        }
        residentLoopAtStartLoops = true;  // the FF6/CT measured reading (docs/175 WP-A)
      } else if (const auto file = snes::loadSpc(spc); file.ok()) {
        // NOT A V4 IMAGE: the V3 family (FF5/SD2) is the other one the census found losing its music bank, and
        // its driver addresses 42 slots (0..41) -- above that the page holds filler on some rips.
        if (snes::probeFf5Spc(*file).isFf5 || snes::probeSd2Spc(*file).isSd2) {
          scope = snes::SpcDirectoryScope::AllProgramSlots;
          lastProgramSlot = 41u;  // V3's driver addresses 0..41
          residentLoopAtStartLoops = snes::probeFf5Spc(*file).isFf5;
        }
      }
    }
    extracted = snes::extractSnesBrrBankFromSpc(spc, scope, lastProgramSlot, residentLoopAtStartLoops);
    image = spc;
    route = "the snapshot's DSP sample directory";
  } else {
    if (detail != nullptr) {
      *detail = "auto bank: no cartridge and no snapshot, so there is no sample bank to read";
    }
    return nullptr;
  }
  if (extracted.samples.empty()) {
    if (detail != nullptr) {
      *detail = "auto bank: no packed BRR sample records were found in this image, so it has no sample bank "
                "this build can read";
    }
    return nullptr;
  }

  AkaoBank bank;
  bank.spuDest = kAutoBankSpuDest;
  std::uint32_t cursor = bank.spuDest;
  std::size_t loopedRows = 0;
  std::size_t oneShotRows = 0;
  std::size_t loopStartChosen = 0;
  std::size_t loopStartRecorded = 0;
  std::size_t exactSolved = 0;
  std::size_t fallbackSolved = 0;
  std::size_t excludedShort = 0;
  std::size_t excludedUnusable = 0;

  // THE NAMES THE GAME ITSELF USES FOR THIS SNAPSHOT'S SAMPLES (empty when the snapshot is not a known
  // FF5/FF6 song; every row then keeps the positional placeholder).
  const std::map<std::uint32_t, std::string> namesByStart =
      spc.empty() ? std::map<std::uint32_t, std::string>{} : snapshotSampleNames(spc);
  // IS THIS IMAGE CHRONO TRIGGER? Only then are the user's CT names applied. The manifest is keyed by the
  // BRR content hash and would technically match a byte-identical sample in another game, but borrowing
  // one game's palette for another is exactly the kind of plausible-looking wrong answer this builder is
  // written to avoid -- so the driver variant gates it, not the hash alone.
  bool ctImage = false;
  std::string detectedDriverId;
  if (!rom.empty()) {
    const snes::Ff6RomProbe v4 = snes::probeFf6Rom(rom);
    if (v4.isFf6Rom) {
      if (v4.variant == snes::Ff6Variant::ChronoTrigger) {
        ctImage = true;
        detectedDriverId = "ct";
      } else if (v4.variant == snes::Ff6Variant::FinalFantasy6) {
        detectedDriverId = "ff6";
      } else if (v4.variant == snes::Ff6Variant::BsGame) {
        detectedDriverId = "rd";
      }
    }
  } else if (!spc.empty()) {
    const auto snapshot = snes::SpcSnapshot::fromBytes(spc);
    if (snapshot.ok()) {
      const snes::Ff6AramProbe v4 = snes::probeFf6SpcAram(snapshot.value.aram());
      if (v4.isFf6) {
        if (v4.variant == snes::Ff6Variant::ChronoTrigger) {
          ctImage = true;
          detectedDriverId = "ct";
        } else if (v4.variant == snes::Ff6Variant::FinalFantasy6) {
          detectedDriverId = "ff6";
        } else if (v4.variant == snes::Ff6Variant::BsGame) {
          detectedDriverId = "rd";
        }
      }
    }
    if (detectedDriverId.empty()) {
      if (const auto spcFile = snes::loadSpc(spc); spcFile.ok()) {
        if (snes::probeSd2Spc(*spcFile).isSd2) {
          detectedDriverId = "sd2";
        } else if (snes::probeFf5Spc(*spcFile).isFf5) {
          detectedDriverId = "ff5";
        }
      }
    }
  }
  if (!detectedDriverId.empty()) bank.sourceDriverId = std::move(detectedDriverId);
  // THE SNAPSHOT'S OWN DIRECTORY SLOTS, keyed by the ARAM address each entry starts at. The PS1 -> SNES SPC
  // export needs an articulation's SLOT rather than its address: the exported file keeps the supplied
  // snapshot's bank, so the sequence's program-change operands must name these DIR entries
  // (`AkaoArticulation::sourceDirSlot`). The cartridge route has no directory, so it stays unknown there.
  std::map<std::uint32_t, std::uint16_t> dirSlotByStart;
  if (!spc.empty()) {
    const auto parsed = snes::SpcSnapshot::fromBytes(spc);
    if (parsed.ok()) {
      const auto aram = parsed.value.aram();
      const auto dsp = parsed.value.dsp();
      const std::uint32_t page = static_cast<std::uint32_t>(dsp[0x5Du]) << 8;
      if (page + 4u * 256u <= aram.size()) {
        for (std::uint32_t slot = 0; slot < 256u; ++slot) {
          const std::size_t at = static_cast<std::size_t>(page) + 4u * static_cast<std::size_t>(slot);
          const std::uint32_t start = static_cast<std::uint32_t>(aram[at] | (aram[at + 1u] << 8));
          if (start == 0u || start == 0xFFFFu) continue;
          dirSlotByStart.emplace(start, static_cast<std::uint16_t>(slot));
        }
      }
    }
  }
  for (const snes::SnesBrrSample& record : extracted.samples) {
    if (record.offset + record.lengthBytes > image.size()) {
      ++excludedUnusable;
      continue;
    }
    const std::span<const std::uint8_t> brr(image.data() + record.offset, record.lengthBytes);
    const BrrStream decoded = decodeBrr(brr);
    if (decoded.pcm.size() < kAutoMinPcmSamples) {
      ++excludedShort;
      continue;
    }
    const std::span<const std::int16_t> source(decoded.pcm);
    const bool isLooped = record.hasLoop != 0 && decoded.looped;

    // WHERE THE LOOP BEGINS. Recorded when the snapshot's directory said so; otherwise chosen, once, and
    // counted so the report can state how many rows are a decision rather than a reading.
    //
    // THE UNITS HERE WERE WRONG, AND IT IS THE USER'S "none of the imported samples are looping correctly"
    // (2026-10-19). `record.loopOffset` is a BYTE offset into the BRR payload -- the directory's
    // `(loop - start)` in ARAM bytes -- while `sourceLoop` indexes DECODED PCM SAMPLES: one BRR block is
    // 9 bytes and 16 samples. The old line rounded the byte offset to 16 BYTES and used it as a SAMPLE
    // index, so a loop at byte 27 (block 3, sample 48) started at sample 16 -- three times too early, and a
    // mellodic sample looped from inside its attack. MEASURED against Mesen 2 on `102 Chrono Trigger.spc`:
    // its DIR says slot 32 loops at byte 3573 (block 397, sample 6352); the bank was told sample 3568.
    // The conversion is therefore blocks -> samples, 16 per block, and the loop stays block-aligned.
    std::size_t sourceLoop = source.size();
    if (isLooped) {
      if (record.loopIsRecorded != 0 && record.loopOffset < record.lengthBytes) {
        sourceLoop = (static_cast<std::size_t>(record.loopOffset) / 9u) * 16u;
        ++loopStartRecorded;
      } else {
        sourceLoop = chooseUnrecordedLoopStart(source);
        ++loopStartChosen;
      }
      if (sourceLoop >= source.size()) {
        sourceLoop = chooseUnrecordedLoopStart(source);
        if (sourceLoop >= source.size()) sourceLoop = 0;
      }
    }

    // ---- THE TRANSCODE ----------------------------------------------------------------------------------
    //
    // ONE PIPELINE FOR BOTH ROUTES: the loop decision above is the only input that differs, and
    // `transcodeSnesBrrSample` owns the loop solve/resample/encode from there on (see its comment). The
    // eponymous function is also what the CT ROM slot bank calls, which is what makes a matched song's ROM
    // bank and `.spc` bank the same rows.
    const SnesTranscodedSample transcoded =
        transcodeSnesBrrSample(decoded, isLooped, sourceLoop, record.loopIsRecorded != 0);
    if (transcoded.status == SnesTranscodeStatus::fatal) {
      if (detail != nullptr) *detail = "auto bank: " + transcoded.error;
      return nullptr;
    }
    if (transcoded.status == SnesTranscodeStatus::unusable) {
      ++excludedUnusable;
      continue;
    }
    if (isLooped) {
      if (transcoded.exactPlan) {
        ++exactSolved;
      } else {
        ++fallbackSolved;
      }
    }
    const std::size_t loopBlock = transcoded.loopBlock;
    const double storedRate = transcoded.storedRateHz;
    const int loopPitchCorrectionCents = transcoded.loopPitchCorrectionCents;

    AkaoArticulation art;
    art.spuStart = cursor;
    art.sourceBrrBytes = record.lengthBytes;
    // THE IMAGE LOCATION OF THOSE BYTES, for the cross-SNES SPC export: on the cartridge route `record.offset`
    // is the payload's ROM offset; on the `.spc` route it is the payload's offset in the snapshot FILE (the
    // extractor adds the 0x100-byte container header), which is exactly the image a caller holds for a `.spc`
    // open. `record.loopOffset` is the recorded BRR loop offset, meaningful only where `loopIsRecorded` is set.
    art.sourceBrrOffset = record.offset;
    art.sourceBrrLoop = record.loopIsRecorded != 0 ? record.loopOffset : 0;
    // THE SNAPSHOT'S DIRECTORY SLOT, for the PS1 -> SNES SPC export's program map (see the field's comment).
    // Known only on the `.spc` route: `record.offset` there is the payload's file offset, and the ARAM address
    // the snapshot's own loader used is that minus the 0x100-byte container header.
    constexpr std::uint32_t kContainerHeaderBytes = 0x100u;
    if (record.dirSlot >= 0) {
      // THE EXTRACTOR'S SLOT WINS. It comes from the directory entry that produced this sample, so it survives
      // two slots naming the SAME start address -- an alias/second loop view, which the address lookup below
      // cannot tell apart because both entries find the first slot that owns that address.
      art.sourceDirSlot = static_cast<std::uint16_t>(record.dirSlot);
    } else if (!dirSlotByStart.empty() && record.offset >= kContainerHeaderBytes) {
      const auto found = dirSlotByStart.find(record.offset - kContainerHeaderBytes);
      if (found != dirSlotByStart.end()) art.sourceDirSlot = found->second;
    }
    art.spuLoop = isLooped ? cursor + static_cast<std::uint32_t>(loopBlock * 16u) : cursor;
    // THE AKAO FAMILY'S NEUTRAL ENVELOPE. FF4's note-on pair is ADSR1 $FF / ADSR2 $E0 and FF6's cartridge carries
    // the same pair as its per-program default (ROM 0x05203A) -- so this is the family's default, not one game's
    // leak. Per-program envelopes are runtime state (docs/49 section 14.5at), unreadable here by construction.
    const std::array<std::uint8_t, 8> neutral = ff4AdsrFields();
    art.adsrFields = neutral;
    art.adsr = adsrFromFields(neutral.data());
    // THE DEFAULT UNITY KEY, WITH THE STORED RATE'S OFFSET FOLDED IN (the law is in loop_alignment.h: the pitch
    // register's 0x1000 means "at the recorded rate" only for a sample stored at 44100). 72 = middle C, the
    // assumption that a sample recorded at "natural pitch" is a C -- which the mapping modal's transpose column
    // can correct, unlike a wrong sample.
    const RateTuningShift shift = rateTuningShift(storedRate);
    art.unityKey = 72 - shift.semitones;
    art.fineTuneCents = shift.cents + loopPitchCorrectionCents;
    art.loopPitchCorrectionCents = loopPitchCorrectionCents;
    art.storedRateHz = static_cast<std::uint32_t>(std::lround(storedRate));
    if (isLooped) {
      ++loopedRows;
    } else {
      ++oneShotRows;
    }
    bank.articulations.push_back(art);
    std::string articulationName = sampleName(bank.articulations.size() - 1);
    if (!namesByStart.empty()) {
      // A `.spc` sample's payload offset is its ARAM address plus the container header.
      constexpr std::uint32_t kSpcHeaderBytes = 0x100u;
      if (record.offset >= kSpcHeaderBytes) {
        const auto named = namesByStart.find(record.offset - kSpcHeaderBytes);
        if (named != namesByStart.end()) articulationName = named->second;
      }
    }
    // THE USER'S CT NAME, joined on the BRR content hash. An unnamed row (the state before the user's
    // naming pass) is not in the map, so the placeholder above stands -- an empty name never wins.
    std::string articulationSource;
    if (ctImage) {
      if (const snes::CtSampleName* ct = snes::ctSampleNameForBrr(brr)) {
        if (!ct->name.empty()) articulationName = ct->name;
        articulationSource = ct->source;
      }
    }
    bank.articulationNames.push_back(std::move(articulationName));
    bank.articulationSources.push_back(std::move(articulationSource));
    bank.samples.insert(bank.samples.end(), transcoded.blocks.begin(), transcoded.blocks.end());
    cursor += static_cast<std::uint32_t>(transcoded.blocks.size());
  }

  if (bank.articulations.empty() || bank.samples.empty()) {
    if (detail != nullptr) {
      *detail = "auto bank: every sample the image yielded was unusable (" +
                std::to_string(excludedShort) + " shorter than two BRR blocks, " +
                std::to_string(excludedUnusable) + " out of range)";
    }
    return nullptr;
  }

  bank.sampleSize = static_cast<std::uint32_t>(bank.samples.size());

  // THE STREAMED NOISE INSTRUMENT ON THE GENERIC ROUTE TOO (see the slot bank's block and docs/94 6D4.6).
  // The resident SFX noise sample is recognised by its payload sha256 and its CONTENTS are streamed by the
  // Player for V4 (FF6/CT) snapshots; FF5/SD2 keep the cartridge's own 45-byte seed (docs/172).
  std::size_t autoNoiseRows = 0;
  bool autoBankIsV4 = false;
  if (!spc.empty()) {
    if (const auto snap = snes::SpcSnapshot::fromBytes(spc); snap.ok()) {
      autoBankIsV4 = snes::probeFf6SpcAram(snap.value.aram()).isFf6;
    }
  }
  if (!spc.empty() && autoBankIsV4) {
    for (std::size_t i = 0; i < bank.articulations.size(); ++i) {
      const AkaoArticulation& art = bank.articulations[i];
      if (art.sourceBrrBytes == 0 || art.sourceBrrOffset + art.sourceBrrBytes > spc.size()) continue;
      const std::span<const std::uint8_t> payload =
          spc.subspan(art.sourceBrrOffset, art.sourceBrrBytes);
      base::Sha256 payloadHash;
      payloadHash.update(payload);
      const std::array<std::uint8_t, 32> digest = payloadHash.finish();
      bool isNoiseInstrument = false;
      for (std::size_t k = 0; k < codec::snes::kStreamedNoiseInstrumentCount; ++k) {
        const codec::snes::StreamedNoiseInstrumentRow& instrument = codec::snes::kStreamedNoiseInstruments[k];
        if (instrument.payloadSha256 != nullptr &&
            std::memcmp(digest.data(), instrument.payloadSha256, digest.size()) == 0) {
          isNoiseInstrument = true;
          break;
        }
      }
      if (!isNoiseInstrument) continue;
      std::uint32_t rowEnd = bank.spuDest + bank.sampleSize;
      for (const AkaoArticulation& other : bank.articulations) {
        if (other.spuStart > art.spuStart && other.spuStart < rowEnd) rowEnd = other.spuStart;
      }
      StreamedNoiseRequest request;
      request.row = art;
      request.rowPsxBytes = rowEnd > art.spuStart ? rowEnd - art.spuStart : 0;
      request.targetRms = capturedRowRms(bank, art.spuStart, request.rowPsxBytes);
      request.referencePcm = std::span<const std::int16_t>(codec::snes::kStreamedNoiseReferencePcm,
                                                           codec::snes::kStreamedNoiseReferenceCount);
      request.referenceRateHz = codec::snes::kStreamedNoiseReferenceRateHz;
      request.updateHz = codec::snes::kStreamedNoiseUpdateHz;
      request.frameCount = codec::snes::kStreamedNoiseFrameCount;
      StreamedSampleAnimationResult animation = buildStreamedNoiseAnimation(request);
      if (!animation.ok) continue;
      bank.streamedSamples.push_back(std::move(animation.sample));
      ++autoNoiseRows;
    }
  }
  std::string autoNoiseNote;
  if (autoNoiseRows > 0) {
    char note[340];
    std::snprintf(note, sizeof note,
                  "; %zu streamed-noise row(s): the resident SFX noise sample's CONTENTS are streamed by "
                  "the Player at the driver's per-frame cadence (from the user's reference character); the "
                  "bank's bytes stay the captured static sample, which is what an export carries",
                  autoNoiseRows);
    autoNoiseNote = note;
  }

  // THE LIBRARY IS THE LIST. There is no program map (see the header): the program numbers a foreign game's
  // sequence carries are SRCNs whose meaning is built at run time, so a map here would be a guess presented as
  // the game's. `programMapIsPerSong` is what makes the instrument list show the bank's own rows instead of a
  // map walk -- the user's "the instrument bank itself only shows what song is loaded".
  bank.programMap.clear();
  bank.programMapIsPerSong = true;
  // ONE-SHOTS AND LOOPS AT THE SAME UNITY KEY is not a tuning choice: the key is a default and the rate offset
  // is folded in, so the count of DISTINCT keys is 1 by construction and the report says so rather than leaving a
  // reader to infer the instruments are untuned.

  if (detail != nullptr) {
    char line[1200];
    std::snprintf(line, sizeof line,
                  "auto bank: %zu articulation(s) (%zu looped, %zu one-shot) from %zu packed BRR record(s) "
                  "found in %s [0x%X..0x%X], %u bytes of SPU-ADPCM; NO instrument manifest for this image, so "
                  "each sample became one instrument named 'Sample NN' and there is NO program->sample map "
                  "(the game's loader builds it at run time) -- the mapping modal lists the song's programs "
                  "with the sample each audition plays, and the FF7 catalogue beside them for manual "
                  "assignment; loop starts: %zu read from the image, %zu CHOSEN by seam search because the "
                  "record does not store them; loops: %zu solved exactly onto the 28-sample grid, %zu snapped "
                  "with a cents correction; envelope is the AKAO family default $FF/$E0 and tune is unity key "
                  "72 (per-sample words are runtime state); %zu record(s) too short, %zu unusable%s",
                  bank.articulations.size(), loopedRows, oneShotRows, extracted.samples.size(), route.c_str(),
                  extracted.firstOffset, extracted.lastEnd, bank.sampleSize, loopStartRecorded,
                  loopStartChosen, exactSolved, fallbackSolved, excludedShort, excludedUnusable,
                  autoNoiseNote.c_str());
    *detail = line;
  }
  return std::make_shared<const AkaoBank>(std::move(bank));
}

// =============================================================================================
// THE SLOT-KEYED BANK: PROGRAM == SRCN SLOT, WITH THE SNAPSHOT'S OWN TUNING
// =============================================================================================
//
// See the header for why a `.spc` import needs this form instead of the address-ordered auto bank.
// It REUSES the auto bank for the expensive half (BRR decode, loop solve, resample, SPU-ADPCM encode)
// and only REORDERS/re-tunes its articulations, so there is no second transcode pipeline to keep in
// step. The one new reading is the snapshot's own per-slot tuning table, which the probe locates.
namespace {

// WHICH CAPTURED FIXTURE THIS SNAPSHOT IS, if any. The join key is the whole `.spc` file's sha256 (the
// generated table records it per capture): a song whose snapshot was not captured has no row at all --
// no animation and no capture sentence -- rather than borrowing a neighbour's evidence, the same
// content-join discipline the CT sample names use. This is what makes "the driver rewrote nothing" a
// statement about THIS song instead of a property of the corpus.
const codec::snes::StreamedSampleCaptureRow* capturedStreamedFixture(std::span<const std::uint8_t> spc,
                                                                    std::size_t* index) {
  if (spc.empty() || codec::snes::kStreamedSampleCaptureCount == 0) return nullptr;
  base::Sha256 hash;
  hash.update(spc);
  const std::array<std::uint8_t, 32> digest = hash.finish();
  for (std::size_t i = 0; i < codec::snes::kStreamedSampleCaptureCount; ++i) {
    const codec::snes::StreamedSampleCaptureRow& row = codec::snes::kStreamedSampleCaptures[i];
    if (row.spcSha256 != nullptr && std::memcmp(row.spcSha256, digest.data(), digest.size()) == 0) {
      if (index != nullptr) *index = i;
      return &row;
    }
  }
  return nullptr;
}

}  // namespace

std::shared_ptr<const AkaoBank> buildSnesSpcSlotBankForImport(std::span<const std::uint8_t> spc,
                                                             std::string* detail) {
  namespace snes = akseq::codec::snes;
  const auto parsed = snes::SpcSnapshot::fromBytes(spc);
  if (!parsed.ok()) {
    if (detail != nullptr) *detail = "slot bank: not a usable .spc (" + parsed.error.detail + ")";
    return nullptr;
  }
  std::string autoDetail;
  const std::shared_ptr<const AkaoBank> source = buildSnesAutoBankForImport({}, spc, &autoDetail);
  if (source == nullptr || source->articulations.empty() || source->samples.empty()) {
    if (detail != nullptr) {
      *detail = autoDetail.empty() ? "slot bank: the auto bank builder produced no bank" : autoDetail;
    }
    return nullptr;
  }

  // EACH SOURCE ARTICULATION'S BYTE RANGE in the auto bank's sample blob. The builder appends them
  // contiguously in articulation order, so a range ends where the next one begins.
  const std::uint32_t base = source->spuDest;
  std::vector<std::uint32_t> starts(source->articulations.size(), 0);
  for (std::size_t i = 0; i < source->articulations.size(); ++i) {
    const std::uint32_t start = source->articulations[i].spuStart;
    starts[i] = start >= base ? start - base : 0;
    if (starts[i] > source->sampleSize) starts[i] = source->sampleSize;
  }
  const auto endOf = [&](std::size_t i) {
    const std::uint32_t end = i + 1 < starts.size() ? starts[i + 1] : source->sampleSize;
    return end > starts[i] ? end : starts[i];
  };

  struct Piece {
    int slot = 0;
    std::size_t articulation = 0;
    std::uint32_t byteStart = 0;
    std::uint32_t byteEnd = 0;
  };
  std::vector<Piece> pieces;
  for (std::size_t i = 0; i < source->articulations.size(); ++i) {
    const std::uint16_t slot = source->articulations[i].sourceDirSlot;
    if (slot == 0xFFFF) continue;  // no DIR slot: cannot be addressed by an SRCN program
    Piece piece;
    piece.slot = slot;
    piece.articulation = i;
    piece.byteStart = starts[i];
    piece.byteEnd = endOf(i);
    if (piece.byteEnd > piece.byteStart) pieces.push_back(piece);
  }
  if (pieces.empty()) {
    if (detail != nullptr) {
      *detail = "slot bank: none of the snapshot's " +
                std::to_string(source->articulations.size()) +
                " sample(s) could be tied to a DSP directory slot, so a program->sample map cannot be "
                "built from this image";
    }
    return nullptr;
  }
  std::sort(pieces.begin(), pieces.end(),
            [](const Piece& a, const Piece& b) { return a.slot < b.slot; });
  // THE DIRECTORY CAN NAME ONE START TWICE (an alias/second view); only the first per slot is kept.
  pieces.erase(std::unique(pieces.begin(), pieces.end(),
                           [](const Piece& a, const Piece& b) { return a.slot == b.slot; }),
               pieces.end());

  const auto probe = snes::probeFf6SpcAram(parsed.value.aram());
  // THE GAME'S OWN PER-SLOT TUNING, when the probe located the driver's table: FF6's at $1A00 and
  // Chrono Trigger's at $1F00 are both read by the same finder (the loader shapes differ only in their
  // destinations), so the same law applies to both variants.
  std::uint32_t tuningAt = probe.tuningTableAram;
  // AND THE PER-PROGRAM ENVELOPE PAGE the same instrument loader names (FF6 `$1A80`, CT `$1F80`); the V3
  // drivers keep theirs at `$1AC0`/`$18C0`, set by the fallback below. See the row loop.
  std::uint32_t adsrAt = probe.adsrTableAram;
  // ---- THE V3 FALLBACK: FF5 AND SD2 SNAPSHOTS ARE NOT V4 IMAGES, SO THE V4/CT PROBE FINDS NOTHING ----
  //
  // THE USER, 2026-10-23: "A lot of the notes are completely off tune for SD2." Measured cause: with
  // `tuningAt == 0` every row below keeps the auto bank's DEFAULT unity (72) and none of the game's
  // own tuning words — and SD2's words are worth -10.4..+7.0 semitones per slot (the Mesen oracle
  // printed them per instrument), so the whole song was flat or sharp by whole tones with nothing
  // in the signal naming the error. The V3 drivers keep the same two-byte word law at their own
  // addresses: FF5 $1A00 (docs/44 §2.5), SD2 $1800 (docs/133 §2.3). The per-slot envelope page is
  // $1AC0 / $18C0 — TEN entries for song slots 32..41, indexed by (slot - 32), unlike CT's page
  // which is indexed by the full slot number.
  bool v3SlotIndexMinus32 = false;
  // FF5's TUNING page is full-slot indexed even though its ENVELOPE page is (slot - 32); see the FF5 branch.
  bool v3TuningFullSlot = false;
  // >= header+ARAM+DSP, NOT 0x10200: a synthesised image (buildFf5SpcFromRom,
  // buildSnescartSpcFromRom) is exactly 0x10180 bytes — the old 0x10200 guard silently skipped
  // every synthesised SD2/FF5 image and left the bank untuned (measured: ROM-opened SD2 rows
  // reported "tuning 0 rows at ARAM $0000").
  constexpr std::size_t kMinSpcBytes = 0x100 + 0x10000 + 0x80;
  if (tuningAt == 0 && spc.size() >= kMinSpcBytes) {
    if (const auto v3File = snes::loadSpc(spc); v3File.ok()) {
      const snes::Sd2Probe sd2 = snes::probeSd2Spc(*v3File);
      if (sd2.isSd2) {
        tuningAt = 0x1800u;
        adsrAt = 0x18C0u;
        v3SlotIndexMinus32 = true;
      } else if (snes::probeFf5Spc(*v3File).isFf5) {
        // The FF5 open path plays the CARTRIDGE library bank (tuned), but the song-list PREVIEW and
        // any explicit slot-bank caller land here — same defect, same fix.
        // THE TUNING PAGE IS INDEXED BY THE FULL SLOT (2026-11-08). The driver reads
        // `mov a,$1a00+y` with y = srcn*2 (`akaoSnesTuningFromWord`'s disassembly; `ff5InstrumentSlots`
        // and the cartridge bank read it the same way), and every FF5 snapshot shows it: slots 0..7 carry
        // the resident samples' `$A0E0`, slots 32..41 the song's own words. Reading
        // `$1A00 + 2*(slot-32)` gave every music sample a RESIDENT slot's word (`$A0E0` = -2.26 st) and
        // left the resident samples a song plays (slots 0..7) untuned, so a lone FF5 `.spc` played about
        // two semitones flat against the ROM route — the user's "FF5 SPCs are playing low pitched
        // compared to when the music is loaded from a ROM". Measured by `tests/snes_spc_route_audit.cpp`
        // (mean -126..-467 c per song before, 0 after) and the spcplay oracle (The Battle +220 c flat on
        // the .spc route, 0 c on the ROM route). The ENVELOPE page keeps its (slot - 32) form at $1AC0,
        // which is the same address as `$1A80 + 2*slot`.
        tuningAt = 0x1A00u;
        adsrAt = 0x1AC0u;
        v3SlotIndexMinus32 = true;
        v3TuningFullSlot = true;
      }
    }
  }
  const std::span<const std::uint8_t> aram = parsed.value.aram();

  AkaoBank bank;
  bank.spuDest = base;
  bank.sourceDriverId = source->sourceDriverId;
  if (bank.sourceDriverId.empty()) {
    if (probe.isFf6) {
      if (probe.variant == snes::Ff6Variant::ChronoTrigger) {
        bank.sourceDriverId = "ct";
      } else if (probe.variant == snes::Ff6Variant::FinalFantasy6) {
        bank.sourceDriverId = "ff6";
      } else if (probe.variant == snes::Ff6Variant::BsGame) {
        bank.sourceDriverId = "rd";
      }
    }
    if (bank.sourceDriverId.empty() && spc.size() >= kMinSpcBytes) {
      if (const auto spcFile = snes::loadSpc(spc); spcFile.ok()) {
        if (snes::probeSd2Spc(*spcFile).isSd2) {
          bank.sourceDriverId = "sd2";
        } else if (snes::probeFf5Spc(*spcFile).isFf5) {
          bank.sourceDriverId = "ff5";
        }
      }
    }
  }
  std::uint32_t cursor = base;
  std::vector<std::int32_t> programMap(static_cast<std::size_t>(pieces.back().slot) + 1u, -1);
  std::size_t tuned = 0;
  std::size_t untuned = 0;
  std::size_t namedRows = 0;
  std::size_t envelopeRows = 0;
  // Among `envelopeRows`, the ones whose pair is NOT the family default `$FF/$E0`: the shaped pairs that
  // actually change a note's decay. Kept apart so the FF6 report cannot call eight default rows the
  // cartridge's shaped envelope.
  std::size_t envelopeShapedRows = 0;
  // WHAT EACH ROW'S BYTES ARE, for the streamed-sample attach after the rows exist: the PSX run length is
  // the geometry the animator's frames must fit. Indexed in articulation order (the piece rows are
  // appended in this order and nothing is added before them).
  struct StreamedCandidateRow {
    int slot = 0;
    std::uint32_t psxBytes = 0;
  };
  std::vector<StreamedCandidateRow> streamedCandidateRows;
  streamedCandidateRows.reserve(pieces.size());
  for (const Piece& piece : pieces) {
    AkaoArticulation art = source->articulations[piece.articulation];
    const std::uint32_t loopOffset = art.spuLoop >= art.spuStart ? art.spuLoop - art.spuStart : 0;
    const std::uint32_t bytes = piece.byteEnd - piece.byteStart;
    art.spuStart = cursor;
    art.spuLoop = cursor + loopOffset;
    bank.samples.insert(bank.samples.end(),
                        source->samples.begin() + static_cast<std::ptrdiff_t>(piece.byteStart),
                        source->samples.begin() + static_cast<std::ptrdiff_t>(piece.byteEnd));
    cursor += bytes;
    streamedCandidateRows.push_back(StreamedCandidateRow{piece.slot, bytes});
    // THE GAME'S OWN PER-SLOT TUNING, when the probe found the table. `0xFFFF` is the driver's unity
    // sentinel (no entry); anything else goes through the format's measured law. `fineTuneCents` is
    // ADDED to rather than replaced: the auto bank's value already carries the rate-shift cents and
    // the loop correction, and the tuning word contributes the coarse key plus its own fraction.
    // THE SLOT MUST INDEX A REAL PAGE ENTRY, the same bound the envelope read below enforces. The S-DSP's
    // SRCN operand is six bits, so no program above 63 exists to key the full-slot pages, and the V3 pages
    // hold ten entries for song slots 32..41. A snapshot's directory can still name a slot above the page
    // through a coincidental LOOP-address match (measured: `106 Fanfare`, slot 233); without this bound the
    // row's tuning word came from unrelated ARAM and its unityKey was garbage the report counted as tuned.
    const std::uint32_t tuningEntry =
        v3TuningFullSlot ? static_cast<std::uint32_t>(piece.slot)
        : v3SlotIndexMinus32
            ? (piece.slot >= 32u && piece.slot <= 41u ? piece.slot - 32u : 0xFFFFFFFFu)
            : static_cast<std::uint32_t>(piece.slot);
    const std::uint32_t tuningPageEntries =
        v3TuningFullSlot ? 42u
        : v3SlotIndexMinus32 ? 10u : static_cast<std::uint32_t>(snes::kFf6CtSlotCount);
    if (tuningAt != 0 && tuningEntry != 0xFFFFFFFFu && tuningEntry < tuningPageEntries &&
        static_cast<std::uint32_t>(tuningAt) + 2u * tuningEntry + 2u <= aram.size()) {
      const std::uint32_t at = static_cast<std::uint32_t>(tuningAt) +
                               2u * tuningEntry;
      const std::uint16_t word =
          static_cast<std::uint16_t>(aram[at] | (static_cast<std::uint16_t>(aram[at + 1]) << 8));
      if (word != 0xFFFFu) {
        int unity = 72;
        int cents = 0;
        snesTuningKeyForWord(word, unity, cents);
        const RateTuningShift shift = rateTuningShift(static_cast<double>(art.storedRateHz));
        art.unityKey = unity - shift.semitones;
        art.fineTuneCents += cents;
        art.sourceTuningWord = word;
        art.hasSourceTuningWord = true;
        ++tuned;
      } else {
        ++untuned;
      }
    } else {
      ++untuned;
    }
    // ---- THE SNAPSHOT'S OWN PER-SLOT ENVELOPE (Chrono Trigger, Final Fantasy VI, FF5/SD2) ----------
    //
    // THE PLACE THE `--report` SENTENCE WAS WRONG. A row's `adsrFields` are what the Player copies into a
    // track's envelope at every program change (`player.cpp`, `CueKind::Program`: "a program change resets
    // the track's envelope to the new articulation's own fields"), so a row left at the neutral pair gave
    // every note instant attack and sustain rate 0 = hold for ever: the reported "missing ADSR".
    //
    // CHRONO TRIGGER. The pair per program is at ARAM `$1F80 + 2*program` (the driver's instrument loader
    // names the page; `probe.adsrTableAram`), and MEASURED over the 92 snapshots the song's programs (32+)
    // carry real per-song pairs -- Memories of Green 33 = $FF/$EE, Corridors 32 = $FF/$EE and 35 = $FF/$F0,
    // Ruined World 33 = $FF/$EA, Fanfare 1 34 = $FF/$EC, Peaceful Days 33 = $FF/$ED, song 24 slot 32 =
    // $FE/$E0. A slot holding 00/00, FF/FF or the repeated C2/1F pointer filler has no envelope and keeps
    // the row's own, which is the honest answer for the seven 999 captures whose page is filler.
    //
    // FINAL FANTASY VI. THE USER'S "the ADSR doesn't work" ON A SNAPSHOT WAS THIS GATE, NOT A MISSING TABLE.
    // FF6's driver reads its envelope pair at key-on from `$1A80 + 2*program` (docs/49 section 14.5af: the
    // `$1502` handler does `mov a,!$1A80+y` with `y = 2 x the program from $F601+x`), so the page is indexed
    // by the FULL program/slot number exactly like CT's -- there is no `-32` here. This loop used to exclude
    // it (only CT or the V3 fallback ran), which is why the ROM route sounded shaped and a lone `.spc` did
    // not: the ROM route's converter applies the per-song table at every `$DC`, and this bank now reads the
    // SAME page the snapshot holds. MEASURED over all 77 `FF6SNES/*.spc` fixtures: 1848 of 1848 real
    // (slot, pair) pairs the page holds for a bank row are byte-identical to the `ff6SlotAdsrFor` rows the
    // ROM route applies, with 0 mismatches. The page is the game CPU's RUNTIME per-song state (docs/49
    // sections 14.5ae/14.5af: lazily filled as programs are assigned to voices), so the report names it as
    // the snapshot's own page and never as an immutable cartridge table.
    //
    // THE V3 DRIVERS (FF5, SD2). Their pages hold ten entries for song slots 32..41 and are indexed by
    // (slot - 32) -- the same table the converter reads as `Ff5InstrumentTables::slotAdsr` (docs/44,
    // docs/133). They already landed on the rows; only the report sentence denied it.
    // A DIR ENTRY ABOVE 63 IS NOT A PROGRAM, AND MUST NOT READ THE PAGE. The S-DSP's SRCN operand is six
    // bits (`kFf6CtSlotCount`'s comment), so no program above 63 exists to key the table. A snapshot's
    // directory can still name such a slot through a coincidental LOOP-address match (measured: `106
    // Fanfare` has one at slot 233); reading `page + 2*entry` for it took unrelated ARAM as an envelope,
    // which the regression test caught. `pageEntries` is what makes the bound explicit on both full-slot
    // pages; the V3 page's `-32` index is already inside its own ten entries.
    const bool fullSlotPage =
        probe.isFf6 && (probe.variant == snes::Ff6Variant::ChronoTrigger ||
                        probe.variant == snes::Ff6Variant::FinalFantasy6 ||
                        probe.variant == snes::Ff6Variant::BsGame);
    // For V3 (FF5/SD2), the resident slots 0..7 carry the driver's default ADSR ($FF/$E0 at ARAM $1A80) and
    // go through `akaoSnesEnvelopeFor(0xFF, 0xE0)` (sustain level 0x0F, hold mode 0x01, exponential release
    // rate 6) rather than `ff4AdsrFields()`'s GAIN-declick release 4 (docs/46 section 5).
    if (v3SlotIndexMinus32 && piece.slot < 32u) {
      art.adsrFields = akaoSnesEnvelopeFor(0xFFu, 0xE0u);
      art.adsr = adsrFromFields(art.adsrFields.data());
    }
    if (adsrAt != 0 && (fullSlotPage || v3SlotIndexMinus32)) {
      // CT's and FF6's pages are indexed by the FULL slot number; the V3 pages are indexed by
      // (slot - 32), because they hold ten entries for song slots 32..41.
      const std::uint32_t entry =
          v3SlotIndexMinus32
              ? (piece.slot >= 32u && piece.slot <= 41u ? piece.slot - 32u : 0xFFFFFFFFu)
              : static_cast<std::uint32_t>(piece.slot);
      const std::uint32_t pageEntries =
          v3SlotIndexMinus32 ? 10u : static_cast<std::uint32_t>(snes::kFf6CtSlotCount);
      if (entry != 0xFFFFFFFFu && entry < pageEntries &&
          static_cast<std::uint32_t>(adsrAt) + 2u * entry + 2u <= aram.size()) {
        const std::uint32_t at = static_cast<std::uint32_t>(adsrAt) + 2u * entry;
        const std::uint8_t adsr1 = aram[at];
        const std::uint8_t adsr2 = aram[at + 1u];
        if (snes::ff6CtSlotEnvelopePresent(adsr1, adsr2)) {
          art.adsrFields = akaoSnesEnvelopeFor(adsr1, adsr2);
          art.adsr = adsrFromFields(art.adsrFields.data());
          art.sourceAdsr1 = adsr1;
          art.sourceAdsr2 = adsr2;
          art.hasSourceAdsr = true;
          ++envelopeRows;
          // The $FF/$E0 pair IS the family default, so it is counted apart from the shaped pairs: a
          // report that called 8 default rows "the cartridge's envelope" would overstate what a listener
          // hears change (the shaped song-slot pairs are the audible ones).
          if (adsr1 != 0xFFu || adsr2 != 0xE0u) ++envelopeShapedRows;
        }
      }
    }
    bank.articulations.push_back(art);
    // THE AUTO BANK'S NAME FOR THIS SAMPLE, CARRIED THROUGH (docs/175 WP-B). The slot bank used to rebuild
    // every name as "Sample <slot>" and so THREW AWAY the library names the auto bank had just joined -- the
    // reason a lone FF6 `.spc`'s track list showed placeholders while openSpc's route held real names. A
    // generic "Sample NN" placeholder is not a name (it is what an unnamed row looks like), so it keeps the
    // slot placeholder exactly as before; a real name is the game's own word for the sample.
    std::string slotName = "Sample " + std::to_string(piece.slot);
    if (piece.articulation < source->articulationNames.size()) {
      const std::string& sourceName = source->articulationNames[piece.articulation];
      if (!sourceName.empty() && sourceName.rfind("Sample ", 0) != 0) slotName = sourceName;
    }
    // THE USER'S CT NAME, joined on the BRR content hash of the snapshot's own payload for this row. An
    // unnamed row (the state before the naming pass, or a screenshot bank) keeps the slot placeholder.
    std::string slotSource;
    if (probe.variant == snes::Ff6Variant::ChronoTrigger && art.sourceBrrBytes != 0 &&
        static_cast<std::uint64_t>(art.sourceBrrOffset) + art.sourceBrrBytes <= spc.size()) {
      const std::span<const std::uint8_t> brrPayload =
          std::span<const std::uint8_t>(spc).subspan(art.sourceBrrOffset, art.sourceBrrBytes);
      if (const snes::CtSampleName* ct = snes::ctSampleNameForBrr(brrPayload)) {
        if (!ct->name.empty()) {
          slotName = ct->name;
          ++namedRows;
        }
        slotSource = ct->source;
      }
    }
    bank.articulationNames.push_back(std::move(slotName));
    bank.articulationSources.push_back(std::move(slotSource));
  }

  // ---- THE RESIDENT PWM PULSE (CT's instrument 16) ----------------------------------------------
  //
  // WHY IT IS NOT IN THE CHAIN ABOVE. CT's driver keeps instrument 16's sample in its OWN variable area,
  // not in the song's packed chain: every snapshot's DIR slot 16 points at ARAM $1DC2 (or $1DAA in 314, whose
  // driver image sits $18 lower), a 45-byte BRR stream that decodes to a pulse -- a silent attack block and a
  // 64-sample loop whose high run is the duty. The chain rule therefore drops it, which would leave a song
  // using program 16 with NO sample (the user's "assigning correctly" report also covers this). Mesen on
  // 313 World Revolution showed voice 4 playing SRCN 16 while the driver rewrote that payload every ~13
  // frames, duty 0.516..0.984 -- the PWM LFO (docs/94 section 6).
  //
  // THE ROW IS THE CAPTURED PULSE, and it is a normal row: export copies its source BRR bytes verbatim, so a
  // SNES/PSX export keeps the captured duty. The PLAYER animates it from the precomputed frames below -- the
  // one place a PWM is synthesised, as the user specified.
  // ---- THE RESIDENT PWM PULSE (CT's instrument 16) ----------------------------------------------
  //
  // The detection is the snapshot's job (this route HAS the DIR and the driver's variable area); the row
  // construction is `appendCtPwmPulseRow`'s -- the same function the ROM slot bank calls, so the two routes
  // cannot produce different rows for the same song.
  bool pwmRow = false;
  std::size_t pwmFrames = 0;
  if (probe.variant == snes::Ff6Variant::ChronoTrigger ||
      probe.variant == snes::Ff6Variant::BsGame) {
    const auto dsp = parsed.value.dsp();
    const std::uint32_t dirPage = static_cast<std::uint32_t>(dsp[0x5DU]) << 8;
    const std::uint32_t at = dirPage + 16u * 4u;
    if (at + 4u <= aram.size()) {
      const std::uint32_t pwmStart = static_cast<std::uint32_t>(aram[at] | (aram[at + 1u] << 8));
      const std::uint32_t pwmLoop = static_cast<std::uint32_t>(aram[at + 2u] | (aram[at + 3u] << 8));
      std::uint32_t walkAt = pwmStart;
      std::uint32_t walkBytes = 0;
      std::uint8_t walkLast = 0;
      while (walkAt + 9u <= aram.size() && walkBytes < 0x400u) {
        walkLast = aram[walkAt];
        walkAt += 9u;
        walkBytes += 9u;
        if (walkLast & 1u) break;
      }
      const bool residentPwm = pwmStart >= 0x1000u && pwmStart + walkBytes <= 0x10000u &&
                               walkBytes % 9u == 0 && (walkLast & 3u) == 3u && pwmLoop == pwmStart + 9u;
      if (residentPwm) {
        // The row itself is built by the shared helper; only the source offset is this route's to name.
        const CtPwmPulseRow row = appendCtPwmPulseRow(bank, cursor, pwmStart + 0x100u, walkBytes);
        pwmRow = row.appended;
        pwmFrames = row.frames;
      }
    }
  }
  bank.sampleSize = static_cast<std::uint32_t>(bank.samples.size());
  // PROGRAM == SLOT. The sequence's `$DC` operand IS the S-DSP slot, and the snapshot's directory says
  // which sample that slot held when the song played, so this map is a READING rather than a guess.
  for (std::size_t i = 0; i < pieces.size(); ++i) {
    programMap[static_cast<std::size_t>(pieces[i].slot)] = static_cast<std::int32_t>(i);
  }
  // THE PWM ROW IS REACHED BY PROGRAM 16 (instrument 16's operand): its index is the bank's last row when
  // it was added, and the map is grown to cover the slot if this song's chain stopped below it.
  if (pwmRow) {
    if (programMap.size() <= 16u) programMap.resize(17u, -1);
    programMap[16] = static_cast<std::int32_t>(bank.articulations.size() - 1u);
  }
  // ---- THE PERCUSSION KIT (CT's `$FB`/`$FC` drum mode) -------------------------------------------
  //
  // The snapshot's LIVE table at ARAM $F120 is this route's source, exactly as the DIR is the source for the
  // slot map: it is what the hardware held when the rip was taken. Rows are appended AFTER the PWM row on
  // both routes so a matched song's cartridge and snapshot banks stay row-for-row identical (section F of
  // tests/ct_snes.cpp), and the reserved program range comes from AkaoBank::kPercussionProgramBase.
  CtPercussionAppend drums;
  CtDrumKit kit;
  // RADICAL DREAMERS RUNS THE SAME KIT TABLE (user report 2026-11-15: "all notes are ... nylon string guitars
  // and samples are all off"). RD's BSGAME driver selects a drum with `$DC 64+k` and its percussion handler
  // reads the three-byte entry at ARAM $F120 + 3k - the SAME [SRCN, key, pan] table CT's `$FB`/`$FC` mode uses,
  // at the same address (measured by disassembling RD's own driver: $07A0 `MOV A,$F122+Y` / `$F121+Y` /
  // `$F120+Y` then `CALL $1D30`, the shared instrument loader). With this gate on CT only, RD's programs 64..75
  // had NO row in the map, so `articulationForProgram` fell back to `program % rowCount` and every drum hit
  // played a random melodic sample: the corpus measured 5 of 23 songs with a wrong program->row join
  // (05 Gale, 06 Viper Mansion, 12 Facing, 13 Final Confrontation, 15 Ending), which is exactly what
  // "all notes are one wrong instrument" sounds like.
  if (probe.variant == snes::Ff6Variant::ChronoTrigger || probe.variant == snes::Ff6Variant::BsGame) {
    readCtDrumKitFromAram(aram, &kit);
    if (kit.count() > 0) drums = appendCtPercussionRows(bank, programMap, cursor, kit);
  }
  bank.sampleSize = static_cast<std::uint32_t>(bank.samples.size());
  bank.programMap = std::move(programMap);
  bank.programMapIsPerSong = false;

  // ---- THE STREAMED-SAMPLE CAPTURE: THE MEASURED HALF OF THE USER'S TRADE (docs/94 section 6D4) -----
  //
  // The user's ruling for the noise instrument: "we do it like we did the pulse width modulation. It only
  // PLAYS in our player, and plays in the driver because the driver does it in real time, but then when it
  // converts to Playstation we use the sample, fair trade?" The capture measured WHICH payloads the
  // driver actually rewrites (`codec/snes/streamed_samples_generated.h`): across 12 fixtures, 31,773
  // emulated frames and 9,839 complete state samples, NO PLAYED SAMPLE PAYLOAD IS REWRITTEN -- the only
  // animated sample-area payload in the corpus is Chrono Trigger's resident PWM pulse (slot 16), which
  // already has its own measured law (`appendCtPwmPulseRow`), and the APU noise generator, which is not
  // ARAM data at all but the S-DSP LFSR (`player.cpp`'s noise-clock fix).
  //
  // So this attach does two things, both measured:
  //   * it records the capture's verdict on the bank (`streamedCapture`) so every report and every export
  //     can STATE the trade for this song instead of leaving the reader to guess;
  //   * it hands a genuinely streamed SAMPLE row to the generic animator. There are none in this corpus,
  //     and the generated table's own generator refuses to bake one silently, so this loop is the seam
  //     for the first capture that finds one -- it is wired now, not guessed later, and it refuses a
  //     capture that does not fit the row's geometry rather than playing an approximation.
  std::size_t streamedAttached = 0;
  std::string streamedNote;
  std::size_t streamedCaptureIndex = 0;
  if (const codec::snes::StreamedSampleCaptureRow* capture = capturedStreamedFixture(spc, &streamedCaptureIndex)) {
    AkaoBank::StreamedSampleCaptureSummary summary;
    summary.title = capture->title;
    summary.game = capture->game;
    summary.framesCovered = capture->framesCovered;
    summary.samples = capture->samples;
    summary.playedSlots = capture->playedSlots;
    summary.staticPlayedSlots = capture->staticPlayedSlots;
    std::string refusal;
    for (std::size_t i = 0; i < codec::snes::kStreamedSampleAnimatedRowCount; ++i) {
      const codec::snes::StreamedSampleAnimatedRow& row = codec::snes::kStreamedSampleAnimatedRows[i];
      if (row.capture != streamedCaptureIndex) continue;
      ++summary.animatedDirPayloads;
      if (row.kind == 0) {
        // THE RESIDENT PWM PULSE: already modelled frame for frame by PwmPulse; the capture's states are
        // the evidence and the tests' regression data, not a second animator.
        summary.residentPwmStates = row.frameCount;
        summary.residentPwmHz = row.updateHz;
        continue;
      }
      // A STREAMED SAMPLE ROW. Find the articulation the capture joined (slot + payload sha256) and build
      // the animator's frames from the captured BRR states.
      const codec::snes::StreamedSamplePlayedRow* played = nullptr;
      for (std::size_t p = 0; p < codec::snes::kStreamedSamplePlayedRowCount; ++p) {
        if (codec::snes::kStreamedSamplePlayedRows[p].capture == streamedCaptureIndex &&
            codec::snes::kStreamedSamplePlayedRows[p].slot == row.slot) {
          played = &codec::snes::kStreamedSamplePlayedRows[p];
          break;
        }
      }
      if (played == nullptr) {
        refusal = "capture row for slot " + std::to_string(row.slot) + " has no played-row join";
        continue;
      }
      std::size_t articulation = 0;
      bool found = false;
      for (std::size_t r = 0; r < streamedCandidateRows.size(); ++r) {
        if (streamedCandidateRows[r].slot != row.slot) continue;
        articulation = r;
        found = true;
        break;
      }
      if (!found) {
        refusal = "slot " + std::to_string(row.slot) + " has no bank row";
        continue;
      }
      const AkaoArticulation& art = bank.articulations[articulation];
      const std::uint64_t payloadAt = art.sourceBrrOffset;
      const std::uint64_t payloadBytes = art.sourceBrrBytes;
      if (payloadBytes == 0 || payloadAt + payloadBytes > spc.size()) {
        refusal = "slot " + std::to_string(row.slot) + " has no source payload in the snapshot";
        continue;
      }
      const std::span<const std::uint8_t> payload = spc.subspan(static_cast<std::size_t>(payloadAt),
                                                                 static_cast<std::size_t>(payloadBytes));
      base::Sha256 payloadHash;
      payloadHash.update(payload);
      const std::array<std::uint8_t, 32> payloadDigest = payloadHash.finish();
      if (std::memcmp(payloadDigest.data(), played->payloadSha256, payloadDigest.size()) != 0) {
        refusal = "slot " + std::to_string(row.slot) + "'s payload does not match the captured join";
        continue;
      }
      StreamedSampleAnimationRequest request;
      request.row = art;
      request.rowPsxBytes = streamedCandidateRows[articulation].psxBytes;
      request.sourceBrr = payload;
      request.sourceBrrLoop = art.sourceBrrLoop;
      request.updateHz = row.updateHz;
      request.staticFrame = static_cast<std::int32_t>(row.staticFrame);
      for (std::size_t f = 0; f < row.frameCount; ++f) {
        const codec::snes::StreamedSampleFrameRef& ref =
            codec::snes::kStreamedSampleFrames[row.firstFrame + f];
        if (static_cast<std::size_t>(ref.offset) + ref.bytes > codec::snes::kStreamedSamplePayloadByteCount) {
          refusal = "captured frame " + std::to_string(f) + " is outside the generated payload blob";
          break;
        }
        request.framesBrr.push_back(
            std::span<const std::uint8_t>(codec::snes::kStreamedSamplePayloads + ref.offset, ref.bytes));
      }
      if (!refusal.empty()) continue;
      StreamedSampleAnimationResult animation = buildStreamedSampleAnimation(request);
      if (!animation.ok) {
        refusal = "slot " + std::to_string(row.slot) + ": " + animation.error;
        continue;
      }
      bank.streamedSamples.push_back(std::move(animation.sample));
      ++streamedAttached;
    }
    bank.streamedCapture = std::move(summary);
    char note[900];
    std::snprintf(note, sizeof note,
                  "; streamed-sample capture: %s -- %u played sample slot(s) measured STATIC over %u "
                  "emulated frame(s) (%u state samples), so the driver rewrites no sample here and the "
                  "exported snapshot is the driver's own bytes",
                  capture->title, static_cast<unsigned>(capture->playedSlots),
                  static_cast<unsigned>(capture->framesCovered), static_cast<unsigned>(capture->samples));
    streamedNote = note;
    if (bank.streamedCapture->residentPwmStates > 0) {
      std::snprintf(note, sizeof note,
                    "; the only animated ARAM payload in that snapshot is the resident PWM pulse (slot 16, "
                    "%zu captured state(s), one write per emulated frame at %.2f Hz), which is the PwmPulse "
                    "row, not a streamed sample",
                    bank.streamedCapture->residentPwmStates, bank.streamedCapture->residentPwmHz);
      streamedNote += note;
    }
    if (streamedAttached > 0) {
      std::snprintf(note, sizeof note,
                    "; %zu captured streamed sample row(s) attached to the generic animator (player only; "
                    "exports use the static representative)",
                    streamedAttached);
      streamedNote += note;
    }
    if (!refusal.empty()) streamedNote += "; a captured streamed row was REFUSED: " + refusal;
  }

  // ---- THE STREAMED NOISE INSTRUMENT: the driver's own side of the trade, done by the Player -----------
  //
  // The user: "you still have not gotten that streaming noise to work. And when I say 'Streaming noise' I do
  // not mean water, I mean a noise sample that is streaming its contents through ARAM." The per-frame
  // capture of .spc playback measures this sample STATIC, because a snapshot carries APU state and a
  // snapshot player runs only the SPC700 -- the game side that streams new contents into ARAM is upstream of
  // the snapshot. Our Player therefore performs that side of the trade itself: the sample's contents are
  // replaced every emulated frame from the user's reference recording, while the bank's own sample bytes
  // (the captured static sample) stay untouched for the exports. The join is the payload sha256, so the
  // instrument is recognised in every game whose snapshot carries the same resident sample.
  std::size_t streamedNoiseRows = 0;
  std::size_t seedNoiseRows = 0;
  std::size_t zonedNoiseRows = 0;
  for (std::size_t r = 0; r < streamedCandidateRows.size() && r < bank.articulations.size(); ++r) {
    const AkaoArticulation& art = bank.articulations[r];
    if (art.sourceBrrBytes == 0 || art.sourceBrrOffset + art.sourceBrrBytes > spc.size()) continue;
    const std::span<const std::uint8_t> payload = spc.subspan(art.sourceBrrOffset, art.sourceBrrBytes);
    base::Sha256 payloadHash;
    payloadHash.update(payload);
    const std::array<std::uint8_t, 32> digest = payloadHash.finish();
    bool isNoiseInstrument = false;
    for (std::size_t i = 0; i < codec::snes::kStreamedNoiseInstrumentCount; ++i) {
      const codec::snes::StreamedNoiseInstrumentRow& instrument = codec::snes::kStreamedNoiseInstruments[i];
      if (instrument.payloadSha256 != nullptr &&
          std::memcmp(digest.data(), instrument.payloadSha256, digest.size()) == 0) {
        isNoiseInstrument = true;
        break;
      }
    }
    if (!isNoiseInstrument) continue;
    // ---- THE SOUND THIS ROW PLAYS: THE CARTRIDGE'S OWN 45-BYTE SEED (the user's ruling, 2026-11-12) ------
    //
    // The user isolated the instrument themselves with the editor -- `FF5SNES/ff5noise.spc`, one held note
    // (key 73, program 4) -- which is the first ISOLATED cartridge render this project has had. Measured on
    // it (`spcplay -s 3`): the sample payload is the AKAO resident noise seed itself (45 bytes, sha256
    // 88e538cc... -- the exact payload `kStreamedNoiseInstruments` keys on), and the sustained sound is a
    // BRIGHT hiss (spectral centroid ~5.5 kHz, 61 % of its energy above 2.7 kHz). The user's ruling on it:
    // *"this is the sample we need for FF5 / 6 / CT"*.
    //
    // That RETIRES the reference-recording substitute for the FF5/SD2 route. `wave/noise2.wav` is a different,
    // much darker sound (centroid 862 Hz, 99.8 % of its energy below 2.7 kHz); every round that A/B'd against
    // it was chasing the wrong target, which is why "matched the oracle" and "sounds like the game" never
    // agreed. What the row must play is the driver's own static sample, with NO per-frame reference animation:
    // the animation wrote 1 ms `noise2.wav` cuts into the 1 ms seed loop at 60.0988 Hz, which is not what the
    // cartridge does (the live payload never changes, measured over 136,446 polls) and is audible garble on
    // top of the instrument.
    //
    // THE ONE MEASURED FIDELITY COST THAT REMAINS is the PSX re-encode the loop grid forces onto this row:
    // 56,000 Hz storage quantises the seed to 4,096-unit steps and clips its positive peaks at 28,672 (the
    // decode peaks at 32,386), a loop-region error of 7.2 % of signal RMS (3.2 % at 112,000 Hz, 1.4 % at
    // 224,000 -- measured with `snes_spc_route_audit geom ff5`; docs/172 section 2). 112 kHz is outside the
    // builders' 24-60 kHz band, so widening it for short sources is the next lever, recorded rather than
    // applied here.
    //
    // FF6/CT KEEP THEIR EXISTING ANIMATION PATH BELOW for now; this branch is the FF5/SD2 route the user's
    // report is about, and the seed is the same sample there too.
    if (!probe.isFf6) {
      ++seedNoiseRows;
      // THE SEED ROW AS THE PLAN'S THREE KEY ZONES (docs/172 section 6). The seed is still the sound
      // the user ruled on -- the zone backing recording IS their own isolation of it
      // (`kStreamedNoiseBright*`, rendered from FF5SNES/ff5noise.spc) -- but a single row cannot serve
      // the keys FF5's noise tracks actually play: FF5 "Musica Machina" runs keys 84..21, and a key-21
      // note on the seed row (unity ~71) asks 0.0625x of the recording, the measured "130 Hz sub-bass
      // rumble". The install replaces the row's sample with ONE appended copy of the bright recording
      // (the seed's own sustained sound, so the character ruling stands) and appends the mid/low zone
      // rows for keys 45..64 / 0..44: every zone note asks 0.45x..2.38x, bright at both ends, and the
      // shared-sample install costs 12,608 bytes of ARAM total. The level is the seed row's own
      // decoded RMS, read by the same `bankRowDecodedRms` the ROM route uses -- the two routes build
      // byte-identical banks, so the gain cannot differ between them.
      std::string zoneDetail;
      if (installFf5NoiseKeyZones(bank, r, &zoneDetail)) {
        ++zonedNoiseRows;
        streamedNote += "; the FF5/SD2 seed row now carries the plan's three key zones: " + zoneDetail;
      } else {
        streamedNote += "; the FF5/SD2 seed row could not take the key zones: " + zoneDetail;
      }
      continue;
    }
    // ---- THE FF6/CT SLOT-4 ROW AS THE SAME THREE KEY ZONES ------------------------------------------
    //
    // The per-frame reference animation this branch used to attach wrote 1 ms `noise2.wav` cuts into
    // the row's 48-sample loop at 60.0988 Hz -- the loop-frequency tone the user rejected -- and the
    // row's own register still rumbled on the songs' low keys. The zone install replaces the row's
    // sample with the same bright recording the FF5/SD2 seed row carries, at the row's own level, so
    // FF6 and CT keep one noise instrument across all three driver routes (.spc, FF6 ROM, CT ROM).
    std::string zoneDetail;
    if (installFf5NoiseKeyZones(bank, r, &zoneDetail)) {
      ++zonedNoiseRows;
      streamedNote += "; the FF6/CT slot-4 streamed-noise row carries the plan's key zones: " + zoneDetail;
    } else {
      streamedNote += "; the FF6/CT slot-4 streamed-noise row could not take the key zones: " + zoneDetail;
    }
  }
  // ---- CT'S STREAMED NOISE IS ITS RESIDENT SRCN 7 INSTRUMENT, NOT THE PAYLOAD-JOINED SLOT 4 -----------
  //
  // The user, 2026-10-27: "channel 6 SC 07 is a streamed noise sample, something you earlier said was not
  // an issue.. we absolutely need to get that streamed noise sound working, I have asked 9 times".
  // MEASURED WHY THE PAYLOAD JOIN WAS INAUDIBLE ON THAT SONG: the join above finds the reference instrument's
  // 45-byte payload wherever the capture put it -- in every CT snapshot that is DIR slot 4 -- but Quiet
  // Beach's music never selects PROGRAM 4 (its six played tracks use programs 2, 0 and 7), so the Player was
  // streaming the reference into a row no voice plays. That is why the earlier A/B with the animation
  // disabled was byte-identical. Channel 6 (track 5, zero-based index 5) selects PROGRAM 7 at tick 48, and
  // the CT resident DIR slot 7 is the driver's streamed-noise instrument (the user's "SC 07"). Attach the
  // same reference animation to that row as well, so the voice the song actually plays receives the stream.
  // FF5/FF6 do not get this: their streamed noise is the slot-4 instrument the payload join already found.
  if (probe.isFf6 && probe.variant == snes::Ff6Variant::ChronoTrigger) {
    // ONLY A SONG THAT ACTUALLY PLAYS PROGRAM 7 GETS ITS SRCN-7 ROW REPLACED. Replacing it in every CT
    // snapshot would rewrite sample bytes for songs that never select the row (measured 2026-10-27: 8
    // cartridge/snapshot parity checks in ct_snes failed before this gate), so the sequence's own program
    // changes are what decide it. Programs ARE SRCN slots on this driver (docs/94 section 2.5), so a `$DC 7`
    // is the proof that the row is used.
    bool ctSongPlaysProgram7 = false;
    if (!spc.empty()) {
      const auto ctSnapshot = snes::SpcSnapshot::fromBytes(spc);
      if (ctSnapshot.ok()) {
        const auto ctSequence = snes::decodeFf6SpcToFf7(ctSnapshot.value);
        if (ctSequence.ok()) {
          for (const auto& track : ctSequence.value.tracks) {
            for (const auto& event : track.events) {
              if (event.opcode == 0xA1 && event.operand == 7) {
                ctSongPlaysProgram7 = true;
                break;
              }
            }
            if (ctSongPlaysProgram7) break;
          }
        }
      }
    }
    if (ctSongPlaysProgram7) {
    std::size_t slot7Row = bank.articulations.size();
    for (std::size_t r = 0; r < bank.articulations.size() && r < streamedCandidateRows.size(); ++r) {
      if (bank.articulations[r].sourceDirSlot == 7) {
        slot7Row = r;
        break;
      }
    }
    bool alreadyStreamed = false;
    if (slot7Row < bank.articulations.size()) {
      for (const AkaoBank::StreamedSample& stream : bank.streamedSamples) {
        if (stream.startAddress == bank.articulations[slot7Row].spuStart) {
          alreadyStreamed = true;
          break;
        }
      }
    }
    if (!alreadyStreamed && slot7Row < bank.articulations.size()) {
      const AkaoArticulation& art = bank.articulations[slot7Row];
      if (art.sourceBrrBytes != 0 && art.sourceBrrOffset + art.sourceBrrBytes <= spc.size()) {
        // THE SONG'S OWN STREAMED-NOISE ROW, AS THE USER'S REFERENCE RECORDING. A 48-sample resident loop
        // re-written every frame is a 919 Hz tone (the shipped build's measured 807.8 Hz peak), which is the
        // user's "it sounds like a tone when it's not supposed to be a tone"; the long-loop sample below is
        // the recording itself, so what is heard is its aperiodicity. The slot-4 payload rows above are
        // untouched: they are different rows, and only this song's channel 6 plays SRCN 7. The install is
        // the ZONE form (docs/172 section 6): the same long loop the single-row replacement appended, plus
        // the mid/low zone rows the plan's keys 45..64 / 0..44 play instead of 0.06x rumble.
        std::string noiseDetail;
        if (installFf5NoiseKeyZones(bank, slot7Row, &noiseDetail)) {
          ++zonedNoiseRows;
          streamedNote +=
              "; the CT streamed-noise instrument is SRCN 7 (the user's \"channel 6 / SC 07\"): " + noiseDetail;
        } else {
          streamedNote +=
              "; the CT SRCN 7 streamed-noise row could not take the reference recording as a looped sample";
        }
      }
    }
    }
  }
  if (seedNoiseRows > 0) {
    char note[560];
    std::snprintf(note, sizeof note,
                  "; %zu resident SFX noise row(s) carry the cartridge's own 45-byte seed (sha256 88e538cc...), "
                  "the instrument the user isolated in FF5SNES/ff5noise.spc; the zone rows' recording IS that "
                  "isolation, so the sound ruling stands while the keys it plays are fixed",
                  seedNoiseRows);
    streamedNote += note;
  }
  if (zonedNoiseRows > 0) {
    char note[560];
    std::snprintf(note, sizeof note,
                  "; %zu streamed-noise row(s) are the plan's THREE key zones (docs/172 section 6): the base "
                  "row's keys 65..127, a mid row (unity -18) for 45..64 and a low row (unity -36) for 0..44, "
                  "all sharing ONE appended copy of the zone recording, so key 21 asks 0.45x of it instead of "
                  "the seed row's 0.06x and no zone's register reaches a pitch ceiling",
                  zonedNoiseRows);
    streamedNote += note;
  }
  if (streamedNoiseRows > 0) {
    char note[520];
    std::snprintf(note, sizeof note,
                  "; %zu streamed-noise row(s) keep the V4/CT reference animation (%zu frame(s) at %.4f Hz); "
                  "the FF5/SD2 seed rows above do NOT use it",
                  streamedNoiseRows, codec::snes::kStreamedNoiseFrameCount,
                  codec::snes::kStreamedNoiseUpdateHz);
    streamedNote += note;
  }

  if (detail != nullptr) {
    char line[3200];
    // THE ENVELOPE SENTENCE, REWRITTEN FOR THE VARIANT. It used to say "the ADSR envelope is still the AKAO
    // family default $FF/$E0 (per-program envelopes are runtime state)" for EVERY snapshot; for Chrono
    // Trigger and FF5/SD2 that was false once the row loop above started reading the driver's own page, and
    // for Final Fantasy VI it was BOTH false and the user's "the ADSR doesn't work" on a lone `.spc`: the
    // loop excluded its `$1A80` page, so every row stayed neutral while the ROM route (which applies the
    // same pairs from `ff6SlotAdsrFor`) sounded shaped. Each variant now names its own page and counts what
    // the rows actually carry. The three sentences that cannot claim a page say WHY instead of defaulting
    // to the old false one.
    char envelopeNote[1024];
    // `probe.isFf6` GUARDS the V4 branches: `Ff6AramProbe::variant` keeps its FF6 default when the probe
    // found no V4 driver at all, and an FF5/SD2 image (which DOES reach the V3 page) must not be described
    // with FF6's sentence. This ordering is what the regression test caught on `FF5SNES/101 Ahead on our
    // Way` before the guard existed.
    if (probe.isFf6 && probe.variant == snes::Ff6Variant::ChronoTrigger) {
      std::snprintf(envelopeNote, sizeof envelopeNote,
                    "%zu row(s) take the cartridge's own per-program envelope from ARAM $%04X (the ADSR1/"
                    "ADSR2 pair through docs/46's tables; a program change resets the track envelope to it), "
                    "%zu row(s) keep the bank default because their slot holds no pair (00/00, FF/FF or the "
                    "C2/1F pointer filler)",
                    envelopeRows, static_cast<unsigned>(adsrAt),
                    bank.articulations.size() - envelopeRows);
    } else if (probe.isFf6 && probe.variant == snes::Ff6Variant::FinalFantasy6) {
      std::snprintf(envelopeNote, sizeof envelopeNote,
                    "%zu row(s) take the snapshot's own per-slot envelope from ARAM $%04X -- the page the "
                    "driver's key-on reads at `$1A80 + 2*program`, indexed by the FULL slot number (no -32), "
                    "so a program change resets the track envelope to it through docs/46's tables; %zu of "
                    "those pairs are SHAPED and %zu are the driver's $FF/$E0 default; this is the game CPU's "
                    "RUNTIME per-song state as captured in the file, not an immutable cartridge table, and "
                    "measured over all 77 FF6SNES fixtures it reproduces the ROM route's per-song table "
                    "exactly; %zu row(s) keep the bank default because their slot holds filler (00/00, FF/FF "
                    "or the C2/1F pointer filler, or a DIR entry above the 64-program SRCN range)",
                    envelopeRows, static_cast<unsigned>(adsrAt), envelopeShapedRows,
                    envelopeRows - envelopeShapedRows, bank.articulations.size() - envelopeRows);
    } else if (v3SlotIndexMinus32) {
      std::snprintf(envelopeNote, sizeof envelopeNote,
                    "%zu row(s) take the per-slot envelope from ARAM $%04X -- the V3 driver's own page, ten "
                    "entries for song slots 32..41 indexed by (slot - 32) and read through docs/46's tables, "
                    "so a program change resets the track envelope to it; %zu of those pairs are SHAPED; "
                    "%zu row(s) keep the bank default because their slot holds no pair there",
                    envelopeRows, static_cast<unsigned>(adsrAt), envelopeShapedRows,
                    bank.articulations.size() - envelopeRows);
    } else if (probe.isFf6 && probe.variant == snes::Ff6Variant::BsGame) {
      std::snprintf(envelopeNote, sizeof envelopeNote,
                    "no row takes a per-slot envelope from this builder: Radical Dreamers' per-program `$2380` "
                    "page is applied by the decoder's `$DC` events instead (see the conversion diagnostic), "
                    "so a row keeps the AKAO family default $FF/$E0 until such an event reaches its track");
    } else {
      std::snprintf(envelopeNote, sizeof envelopeNote,
                    "no row takes a per-slot envelope: this image is not one whose driver names an envelope "
                    "page this builder reads, so every row keeps the AKAO family default $FF/$E0 (for these "
                    "formats the per-program envelope is runtime state the file does not record)");
    }
    std::snprintf(line, sizeof line,
                  "slot bank: %zu articulation(s) for SRCN slot(s) %d..%d, built from the snapshot's own "
                  "DSP sample directory; PROGRAM == SLOT, so the sequence's $DC operand addresses exactly "
                  "the sample the game's loader put there; per-slot tuning %zu row(s) read from the "
                  "snapshot's table at ARAM $%04X under the AKAO SNES law (unity key 69 - 12*log2(scale)), "
                  "%zu row(s) left at the bank's default because the table has no entry; the loop points "
                  "are the directory's own; %zu row(s) use the user's CT sample names from "
                  "CTSNES/sample_library.json; %zu PWM row(s): instrument 16's driver-resident pulse is row "
                  "%d with %zu synthesis frame(s) for the Player (exports keep the captured pulse); %zu "
                  "drum row(s) + %zu silent row from the snapshot's live percussion table at ARAM $F120 "
                  "(PROGRAM 64+drum index, the entry's own key and pan; %zu hole index/indices map there); "
                  "%s%s",
                  bank.articulations.size(), pieces.front().slot, pieces.back().slot, tuned,
                  static_cast<unsigned>(tuningAt), untuned, namedRows,
                  static_cast<std::size_t>(pwmRow ? 1 : 0), pwmRow ? 16 : -1, pwmFrames, drums.rows,
                  static_cast<std::size_t>(drums.rows > 0 ? 1 : 0), drums.holes, envelopeNote,
                  streamedNote.c_str());
    *detail = line;
  }
  return std::make_shared<const AkaoBank>(std::move(bank));
}

// =============================================================================================
// THE CT SAMPLE CONTENT JOIN: A REGIONAL CARTRIDGE MOVED THE SAME BYTES
// =============================================================================================
//
// The recorded slot plan's `romOffset` is where a payload sits in the US cartridge the table was built from.
// The Japan cartridge on the Chrono Trigger PSX disc is the same game's music at different addresses -- measured
// 2026-10-27 on the disc's own `ROM.BIN`: every one of the plan's 1252 payloads is byte-identical and 1251 sit
// exactly 0x92 bytes lower (the last is a repeated 36-byte edge sample). Reading the US offsets there returned
// the neighbouring sample for every instrument, which is exactly the user's "the SNES songs play with the wrong
// samples". The fingerprints (`ct_rom_sample_fingerprints_generated.h`) make the join a reading: the payload is
// found by its own bytes and accepted only when its whole SHA-256 fingerprint matches.
namespace {
constexpr std::size_t kCtRomAnchorBytes = 16;
constexpr std::uint32_t kCtUnresolvedOffset = 0xFFFFFFFFu;

// THE ONE SCAN THAT FINDS EVERY MOVED PAYLOAD. The US dump never needs it: all of its rows verify at the
// recorded offsets, so the caller only builds this for rows that did not. One pass over the image computes the
// 16-byte anchor hash at every position and checks it against the (small) sorted need list; a candidate is
// accepted only when the whole payload's SHA-256 prefix matches. Cost is one pass, not one search per row.
struct CtPayloadSearch {
  struct Need {
    std::uint64_t anchorHash = 0;
    std::uint32_t length = 0;
    std::uint64_t contentHash = 0;
    std::size_t localRow = 0;                // index within the song's plan rows
    std::uint32_t imageOffset = kCtUnresolvedOffset;
  };
  std::vector<Need> needs;

  [[nodiscard]] bool run(std::span<const std::uint8_t> image) {
    if (needs.empty()) return true;
    std::vector<std::size_t> order(needs.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [this](std::size_t a, std::size_t b) {
      return needs[a].anchorHash < needs[b].anchorHash;
    });
    std::size_t remaining = needs.size();
    for (std::size_t pos = 0; pos + kCtRomAnchorBytes <= image.size() && remaining != 0; ++pos) {
      const std::uint64_t anchor = fnv1a64(image.subspan(pos, kCtRomAnchorBytes));
      auto low = std::lower_bound(order.begin(), order.end(), anchor,
                                  [this](std::size_t index, std::uint64_t value) {
                                    return needs[index].anchorHash < value;
                                  });
      for (; low != order.end() && needs[*low].anchorHash == anchor; ++low) {
        Need& need = needs[*low];
        if (need.imageOffset != kCtUnresolvedOffset) continue;
        if (pos + need.length > image.size()) continue;
        if (contentHashAt(image, pos, need.length) != need.contentHash) continue;
        need.imageOffset = static_cast<std::uint32_t>(pos);
        --remaining;
      }
    }
    return remaining == 0;
  }
};

// How many of the image's 83 percussion records match the baked hashes at this base. A shape-valid but
// coincidental table scores near zero; the real array scores 81/83 on the Japan dump and 83/83 on the US one.
[[nodiscard]] std::size_t countDrumRecordsMatching(std::span<const std::uint8_t> rom, std::size_t base) {
  if (base > rom.size()) return 0;
  std::size_t matches = 0;
  for (std::size_t song = 0; song < snes::kCtDrumRecordHashCount; ++song) {
    const std::size_t offset = base + kCtDrumRecordBytes * song;
    if (contentHashAt(rom, offset, kCtDrumRecordBytes) == snes::kCtDrumRecordHashes[song]) ++matches;
  }
  return matches;
}
}  // namespace



// =============================================================================================
// THE CT ROM SLOT BANK: PROGRAM == SRCN SLOT, FROM THE SNAPSHOTS' RECORDED TABLE
// =============================================================================================
//
// See `buildSnesRomSlotBankForImport`'s declaration for the defect and where the table comes from. What this
// function is NOT: a second transcoder. Every row goes through `transcodeSnesBrrSample`, the same function the
// `.spc` slot bank's rows go through, with the loop start RECORDED rather than chosen -- so for a matched song
// the two banks agree row for row, and `tests/ct_snes.cpp` compares them directly.
std::shared_ptr<const AkaoBank> buildSnesRomSlotBankForImport(std::span<const std::uint8_t> rom, int songIndex,
                                                             std::string* detail) {
  namespace snes = akseq::codec::snes;
  const snes::Ff6RomProbe probe = snes::probeFf6Rom(rom);
  if (!probe.isFf6Rom || probe.variant != snes::Ff6Variant::ChronoTrigger) {
    if (detail != nullptr) {
      *detail = "CT ROM slot bank: this image is not Chrono Trigger's V4-CT driver, so there is no recorded "
                "per-song slot table for it";
    }
    return nullptr;
  }
  char buf[256];
  const snes::CtRomSongPlan* plan = snes::ctRomSongPlan(songIndex);
  if (plan == nullptr) {
    if (detail != nullptr) {
      std::snprintf(buf, sizeof buf,
                    "CT ROM slot bank: song index %d is outside the %zu V4 headers this image offers", songIndex,
                    snes::kCtRomSongCount);
      *detail = buf;
    }
    return nullptr;
  }
  snes::Ff6RomSong song;
  if (!snes::ff6RomSongAt(rom, songIndex, &song)) {
    if (detail != nullptr) *detail = "CT ROM slot bank: the image does not offer the song at this index";
    return nullptr;
  }
  // THE PLAN IS CHOSEN BY CONTENT WHEN THE INDEX PLAN DOES NOT FIT (2026-10-27). An INDEX plan applies only
  // when its recorded track span equals this image's song span. A regional revision can also hold songs the
  // US table has no index for (the Japan cartridge on the CT PSX disc carries "Unknown Fanfare" at its
  // headers 81/82); those are served by a content-keyed plan matched on the track region's SHA-256.
  std::uint64_t trackHash = 0;
  if (song.span != 0 &&
      static_cast<std::uint64_t>(song.romTrackRegion) + song.span <= rom.size()) {
    trackHash = contentHashAt(rom, song.romTrackRegion, song.span);
  }
  std::span<const snes::CtRomSlotSample> entries;
  std::span<const snes::CtRomSampleFingerprint> fingerprints;
  const snes::CtRomContentPlan* contentPlan = snes::ctRomContentPlanForTrackHash(trackHash);
  const bool useIndexPlan = plan->matched != 0 && song.span == plan->trackSpan;
  std::size_t count = 0;
  if (useIndexPlan) {
    const std::span<const snes::CtRomSlotSample> allRows(snes::kCtRomSlotSamples);
    const std::size_t first = plan->firstSlot;
    count = plan->slotCount;
    if (first > allRows.size() || count > allRows.size() - first || count == 0) {
      if (detail != nullptr) {
        *detail = "CT ROM slot bank: the recorded slot plan for this song is empty or out of range, which is a "
                  "generated-table defect rather than an image one";
      }
      return nullptr;
    }
    entries = allRows.subspan(first, count);
    fingerprints = std::span<const snes::CtRomSampleFingerprint>(snes::kCtRomSampleFingerprints)
                       .subspan(first, count);
  } else if (contentPlan != nullptr) {
    const std::span<const snes::CtRomSlotSample> contentRows(snes::kCtRomContentSlotSamples);
    const std::span<const snes::CtRomSampleFingerprint> contentFingerprints(
        snes::kCtRomContentSlotFingerprints);
    count = contentPlan->rowCount;
    if (contentPlan->firstRow > contentRows.size() ||
        count > contentRows.size() - contentPlan->firstRow || count == 0 ||
        contentFingerprints.size() < contentRows.size()) {
      if (detail != nullptr) {
        *detail = "CT ROM slot bank: the content-keyed plan for this track region is empty or out of range, "
                  "which is a generated-table defect rather than an image one";
      }
      return nullptr;
    }
    entries = contentRows.subspan(contentPlan->firstRow, count);
    fingerprints = contentFingerprints.subspan(contentPlan->firstRow, count);
  } else {
    if (detail != nullptr) {
      if (plan->matched == 0) {
        std::snprintf(buf, sizeof buf,
                      "CT ROM slot bank: no snapshot matched ROM header %d and no content-keyed plan matches "
                      "this image's track region (SHA-256 0x%016llX), so the game's slot plan for it is unknown; "
                      "the auto bank is used and every program will address an address-order row -- the wrong "
                      "sample for a $DC operand -- rather than a guessed map",
                      songIndex, static_cast<unsigned long long>(trackHash));
      } else {
        std::snprintf(buf, sizeof buf,
                      "CT ROM slot bank: the image's song %d has a %u-byte track region but the recorded slot "
                      "map was built for %u bytes, and no content-keyed plan matches this image's track region "
                      "(SHA-256 0x%016llX), so this song is not in the US fixture set; the auto bank is used",
                      songIndex, static_cast<unsigned>(song.span), static_cast<unsigned>(plan->trackSpan),
                      static_cast<unsigned long long>(trackHash));
      }
      *detail = buf;
    }
    return nullptr;
  }

  AkaoBank bank;
  bank.spuDest = kAutoBankSpuDest;
  bank.sourceDriverId = "ct";
  std::uint32_t cursor = bank.spuDest;
  std::vector<std::int32_t> programMap;
  std::size_t loopedRows = 0;
  std::size_t tuned = 0;
  std::size_t untuned = 0;
  std::size_t namedRows = 0;
  std::size_t residentRows = 0;
  // Rows whose envelope came from the cartridge's own per-program table rather than the neutral default.
  std::size_t envelopeRows = 0;
  std::size_t skippedSlots = 0;
  std::string lastSkippedSlot;
  // THE CONTENT JOIN (2026-10-27). A regional revision of the same cartridge holds the same music bytes at
  // other addresses (the Japan ROM on the CT PSX disc: every payload byte-identical, the block 0x92 lower), so
  // each row is resolved by its own fingerprint instead of by the US offset. The US dump verifies at the
  // recorded offsets and takes the fast path (no scan); rows that fail there are all searched for in ONE pass
  // over the image. An image that does not hold a payload skips that slot; a content-keyed row has no recorded
  // offset at all and always takes the scan path.
  std::vector<std::uint32_t> rowOffsets(count, kCtUnresolvedOffset);
  std::size_t recordedRows = 0;   // rows that verified at the recorded US offset
  std::size_t relocatedRows = 0;  // rows the content join found elsewhere in the image
  std::optional<std::int64_t> recordedDelta;
  {
    std::vector<std::size_t> pending;
    for (std::size_t row = 0; row < count; ++row) {
      const snes::CtRomSlotSample& entry = entries[row];
      const snes::CtRomSampleFingerprint& fingerprint = fingerprints[row];
      if (entry.brrBytes == 0) {
        pending.push_back(row);  // reported per row below
        continue;
      }
      if (entry.romOffset != 0 &&
          static_cast<std::uint64_t>(entry.romOffset) + entry.brrBytes <= rom.size() &&
          contentHashAt(rom, entry.romOffset, entry.brrBytes) == fingerprint.contentHash) {
        rowOffsets[row] = entry.romOffset;
        ++recordedRows;
      } else {
        pending.push_back(row);
      }
    }
    if (!pending.empty()) {
      CtPayloadSearch search;
      search.needs.reserve(pending.size());
      for (const std::size_t row : pending) {
        CtPayloadSearch::Need need;
        need.anchorHash = fingerprints[row].anchorHash;
        need.length = entries[row].brrBytes;
        need.contentHash = fingerprints[row].contentHash;
        need.localRow = row;
        search.needs.push_back(need);
      }
      (void)search.run(rom);
      for (const CtPayloadSearch::Need& need : search.needs) {
        if (need.imageOffset == kCtUnresolvedOffset) continue;
        rowOffsets[need.localRow] = need.imageOffset;
        ++relocatedRows;
        if (!recordedDelta.has_value() && entries[need.localRow].romOffset != 0) {
          recordedDelta = static_cast<std::int64_t>(need.imageOffset) -
                          static_cast<std::int64_t>(entries[need.localRow].romOffset);
        }
      }
    }
  }
  std::vector<std::uint32_t> resolvedOffsets;  // the image offsets the built rows were read from
  for (std::size_t row = 0; row < count; ++row) {
    const snes::CtRomSlotSample& entry = entries[row];
    // A SLOT THIS IMAGE CANNOT SUPPLY IS SKIPPED, NOT FATAL (2026-10-26, extended 2026-10-27). The recorded
    // plan is a snapshot of which sample the game's loader put in each S-DSP slot. A regional revision can hold
    // the same bytes elsewhere (the content join finds them) or genuinely differ; a slot the image cannot
    // supply is skipped -- its program plays no sample rather than a wrong one -- and counted in the report.
    // Only a plan whose EVERY slot is unsupplied means the image is not the dump this table describes.
    const auto skipSlot = [&](std::string why) {
      ++skippedSlots;
      lastSkippedSlot = "slot " + std::to_string(entry.slot) + ": " + std::move(why);
    };
    const std::uint32_t locatedOffset = rowOffsets[row];
    if (locatedOffset == kCtUnresolvedOffset) {
      std::snprintf(buf, sizeof buf,
                    "its recorded %u-byte sample (fingerprint of ROM 0x%X) is not present anywhere in this "
                    "image",
                    entry.brrBytes, entry.romOffset);
      skipSlot(buf);
      continue;
    }
    const std::span<const std::uint8_t> brr = rom.subspan(locatedOffset, entry.brrBytes);
    const BrrStream decoded = decodeBrr(brr);
    if (decoded.pcm.size() < kAutoMinPcmSamples) {
      std::snprintf(buf, sizeof buf, "its recorded sample decodes to %zu frames, too short to encode",
                    decoded.pcm.size());
      skipSlot(buf);
      continue;
    }
    // THE LOOP IS THE SNAPSHOT'S RECORDED ONE, IN THE SAME UNITS THE `.spc` ROUTE USES: `loopOffsetBytes` is
    // a BRR byte offset (9 bytes = 16 samples), and the transcode is handed the decoded-sample index.
    //
    // THE RESIDENT READING (docs/175 WP-A, 2026-11-11), matching the `.spc` route's own flag: a
    // RESIDENT slot (0..7) whose recorded loop is its start carries the kit's LOOP-FROM-TOP
    // convention -- the END block's repeat bit is the hardware truth (the same veto this bank
    // applies everywhere: no row loops whose END block has LOOP=0; every row with LOOP=1 whose
    // recorded loop is the start loops from 0). Without this the CT ROM route's resident pads
    // encode END|MUTE and blip -- the user's Last Dungeon/New Continent/Devil's Lab report on the
    // Song List previews -- while the `.spc` route (whose own flag flipped first) sustains. The
    // two routes must agree byte for byte; the parity pins below hold that.
    bool isLooped = entry.looped != 0;
    bool residentLoopFromStart = false;
    std::size_t sourceLoop = decoded.pcm.size();
    if (!isLooped && entry.slot < 8u && entry.loopOffsetBytes == snes::kCtRomNoLoop &&
        entry.brrBytes >= 9u) {
      const std::uint8_t lastHeader = rom[locatedOffset + entry.brrBytes - 9u];
      if ((lastHeader & 2u) != 0u) {
        isLooped = true;
        residentLoopFromStart = true;
        sourceLoop = 0;
      }
    }
    if (isLooped && !residentLoopFromStart) {
      if (entry.loopOffsetBytes >= entry.brrBytes) {
        std::snprintf(buf, sizeof buf, "recorded loop offset %u is outside its %u-byte payload",
                      static_cast<unsigned>(entry.loopOffsetBytes), entry.brrBytes);
        skipSlot(buf);
        continue;
      }
      sourceLoop = (static_cast<std::size_t>(entry.loopOffsetBytes) / 9u) * 16u;
    }
    const SnesTranscodedSample transcoded =
        transcodeSnesBrrSample(decoded, isLooped, sourceLoop, /*keepLoopStart=*/true);
    if (transcoded.status != SnesTranscodeStatus::ok) {
      skipSlot(transcoded.status == SnesTranscodeStatus::fatal
                   ? transcoded.error
                   : std::string("the recording could not be encoded"));
      continue;
    }

    AkaoArticulation art;
    art.spuStart = cursor;
    art.sourceBrrBytes = entry.brrBytes;
    art.sourceBrrOffset = locatedOffset;  // THIS image's offset: the export copies from the opened image
    art.sourceBrrLoop = isLooped && !residentLoopFromStart ? entry.loopOffsetBytes : 0;
    art.sourceDirSlot = entry.slot;
    art.spuLoop = isLooped
                      ? cursor + static_cast<std::uint32_t>(transcoded.loopBlock * 16u)
                      : cursor;
    const std::array<std::uint8_t, 8> neutral = ff4AdsrFields();
    art.adsrFields = neutral;
    art.adsr = adsrFromFields(neutral.data());
    // ---- THE CARTRIDGE'S OWN ENVELOPE FOR THIS SLOT (Chrono Trigger) --------------------------------
    //
    // The pair per program is baked per ROM song (`ct_rom_slot_adsr_generated.h`, generated from the
    // song's canonical capture's ARAM `$1F80 + 2*program`), and it is the envelope the driver loaded at
    // note start. Without it every ROM-route CT row carried FF4's GAIN-declick descriptor -- exactly the
    // "missing ADSR" the user reported -- because the neutral above is FF4's fields, not the S-DSP's
    // `$FF/$E0` pair. A slot the page carries no pair for (00/00, FF/FF or the C2/1F pointer filler)
    // keeps the neutral row, which is the honest answer for the seven filler-page captures.
    std::uint8_t ctAdsr1 = 0;
    std::uint8_t ctAdsr2 = 0;
    bool hasEnvelope = false;
    if (useIndexPlan) {
      hasEnvelope = snes::ctRomSlotAdsrFor(songIndex, static_cast<int>(entry.slot), &ctAdsr1, &ctAdsr2);
    } else {
      const std::uint16_t pair = snes::kCtRomContentSlotAdsrs[contentPlan->firstRow + row];
      if (pair != snes::kCtRomNoEnvelope) {
        ctAdsr1 = static_cast<std::uint8_t>(pair & 0xFFu);
        ctAdsr2 = static_cast<std::uint8_t>(pair >> 8);
        hasEnvelope = true;
      }
    }
    if (hasEnvelope) {
      art.adsrFields = akaoSnesEnvelopeFor(ctAdsr1, ctAdsr2);
      art.adsr = adsrFromFields(art.adsrFields.data());
      art.sourceAdsr1 = ctAdsr1;
      art.sourceAdsr2 = ctAdsr2;
      art.hasSourceAdsr = true;
      ++envelopeRows;
    }
    // THE TUNING LAW IS THE FORMAT'S, and the rate/loop correction is folded in exactly as the `.spc` slot
    // bank does it: the snapshot's word names a coarse unity key plus its fraction; `rateTuningShift` is the
    // rate the sample was stored at and the loop solve's cents are added on top.
    const RateTuningShift shift = rateTuningShift(transcoded.storedRateHz);
    if (entry.tuningWord != snes::kCtRomNoTuning) {
      int unity = 72;
      int cents = 0;
      snesTuningKeyForWord(entry.tuningWord, unity, cents);
      art.unityKey = unity - shift.semitones;
      art.fineTuneCents = shift.cents + transcoded.loopPitchCorrectionCents + cents;
      art.sourceTuningWord = entry.tuningWord;
      art.hasSourceTuningWord = true;
      ++tuned;
    } else {
      art.unityKey = 72 - shift.semitones;
      art.fineTuneCents = shift.cents + transcoded.loopPitchCorrectionCents;
      ++untuned;
    }
    art.loopPitchCorrectionCents = transcoded.loopPitchCorrectionCents;
    art.storedRateHz = static_cast<std::uint32_t>(std::lround(transcoded.storedRateHz));
    if (isLooped) {
      ++loopedRows;
    }
    if (entry.slot >= programMap.size()) {
      programMap.resize(static_cast<std::size_t>(entry.slot) + 1u, -1);
    }
    bank.articulations.push_back(art);
    programMap[entry.slot] = static_cast<std::int32_t>(bank.articulations.size() - 1u);
    // THE NAME, BY THE SAME RULE THE `.spc` SLOT BANK USES: the slot placeholder, replaced by the user's name
    // for this exact BRR content when one exists. Same bytes -> same name on both routes.
    std::string articulationName = "Sample " + std::to_string(entry.slot);
    std::string articulationSource;
    if (const snes::CtSampleName* ct = snes::ctSampleNameForBrr(brr)) {
      if (!ct->name.empty()) {
        articulationName = ct->name;
        ++namedRows;
      }
      articulationSource = ct->source;
    }
    bank.articulationNames.push_back(std::move(articulationName));
    bank.articulationSources.push_back(std::move(articulationSource));
    bank.samples.insert(bank.samples.end(), transcoded.blocks.begin(), transcoded.blocks.end());
    cursor += static_cast<std::uint32_t>(transcoded.blocks.size());
    resolvedOffsets.push_back(locatedOffset);
    if (entry.resident != 0) ++residentRows;
  }
  if (count != 0 && skippedSlots == count) {
    // EVERY slot unsupplied: this is not the dump the plan was recorded from, and a bank with no slot rows
    // would be a wrong answer rather than an empty one.
    if (detail != nullptr) {
      *detail = "CT ROM slot bank: none of this image's " + std::to_string(count) +
                " recorded slot(s) could be built (last: " + lastSkippedSlot +
                "), so the plan is not this dump's and no bank was built";
    }
    return nullptr;
  }

  // ---- THE RESIDENT PWM PULSE (instrument 16) --------------------------------------------------
  //
  // A cartridge has no snapshot file, so there is no captured pulse to name: `sourceBrrOffset` stays 0 and the
  // export cannot copy the pulse's bytes out of the ROM (CT has no SPC writer yet). The ROW is otherwise the
  // one `appendCtPwmPulseRow` builds for the `.spc` route -- frames, tuning, envelope, name, stored sample.
  bool pwmRow = false;
  std::size_t pwmFrames = 0;
  const std::uint8_t pwmFlag = useIndexPlan ? plan->pwm : contentPlan->pwm;
  if (pwmFlag != 0) {
    const CtPwmPulseRow row =
        appendCtPwmPulseRow(bank, cursor, /*sourceBrrOffset=*/0, kCtPwmSourceBrrBytes);
    pwmRow = row.appended;
    pwmFrames = row.frames;
  }
  bank.sampleSize = static_cast<std::uint32_t>(bank.samples.size());
  // PROGRAM == SLOT: the whole point. The sequence's `$DC` operand IS the S-DSP slot and the recorded table
  // says which sample the game's loader put there, so `articulationForProgram` is a reading, not a fold.
  if (pwmRow) {
    if (programMap.size() <= 16u) programMap.resize(17u, -1);
    programMap[16] = static_cast<std::int32_t>(bank.articulations.size() - 1u);
  }
  // ---- THE PERCUSSION KIT (CT's `$FB`/`$FC` drum mode) -------------------------------------------
  //
  // THIS ROUTE READS THE CARTRIDGE'S OWN COPY. The kit is per-song runtime state in a loaded game, but the
  // cartridge carries the same 36-byte `[SRCN, key, pan] x 12` records in a song-indexed array, so this route
  // does not need the snapshot: measured base ROM 0x71871, stride 36, songs 0..82, with the whole-array shape
  // check and the per-song slot-set gate in `readCtDrumKitFromRom` (see the block above). Rows are appended
  // after the PWM row, exactly as the `.spc` route appends them, so the parity check keeps holding.
  CtPercussionAppend drums;
  CtDrumKit kit;
  std::string kitWhy;
  std::uint32_t kitArrayBase = 0;
  if (useIndexPlan) {
    std::vector<std::uint16_t> slots;
    slots.reserve(count);
    for (std::size_t row = 0; row < count; ++row) {
      slots.push_back(entries[row].slot);
    }
    if (readCtDrumKitFromRom(rom, static_cast<std::size_t>(songIndex), slots, &kit, &kitWhy,
                             &kitArrayBase)) {
      if (kit.count() > 0) drums = appendCtPercussionRows(bank, programMap, cursor, kit);
    }
  } else {
    // THE PERCUSSION ARRAY IS INDEXED BY THE US PLAN'S SONG INDEX. A content-keyed capture has no such index,
    // so no song-indexed kit is taken for it (the Unknown Fanfare capture strikes no percussion program either).
    kitWhy = "the content-keyed plan has no US percussion-array index, so no song-indexed kit is taken for "
             "this capture";
  }
  bank.sampleSize = static_cast<std::uint32_t>(bank.samples.size());
  std::size_t ctRomZonedRows = 0;
  // THE STREAMED-NOISE ROW ON THE CARTRIDGE ROUTE. The snapshot route replaces the row a song actually plays
  // with the user's reference recording as ONE long looping sample (see
  // `installNoiseKeyZones`); the cartridge route must build the identical bank or the
  // cartridge/snapshot parity checks are meaningless, so the same install runs here for a song whose
  // sequence selects PROGRAM 7. PROGRAM == SLOT on this driver (docs/94 section 2.5).
  {
    // SLOT 4 (the payload join) FIRST, then SRCN 7 -- the same order the snapshot route installs in,
    // so the zone rows land in the same sequence position on both routes and the parity below holds.
    // GIVE SLOT 4 THE KEY ZONES ON THE CT CARTRIDGE ROUTE, matching what `buildSnesSpcSlotBankForImport`
    // installs via `kStreamedNoiseInstruments` on `.spc` captures, so songs that select program 4 (e.g.
    // 999 Voice of Lavos) play the same zoned noise instrument on the ROM route too -- the same bright
    // recording, the same row RMS, the same zone rows. The per-frame reference animation this used to
    // attach is gone with the loop it wrote into.
    for (std::size_t row = 0; row < bank.articulations.size(); ++row) {
      const AkaoArticulation& art = bank.articulations[row];
      if (art.sourceBrrBytes == 0 ||
          static_cast<std::uint64_t>(art.sourceBrrOffset) + art.sourceBrrBytes > rom.size()) {
        continue;
      }
      const std::span<const std::uint8_t> payload = rom.subspan(art.sourceBrrOffset, art.sourceBrrBytes);
      if (!isStreamedNoisePayload(payload)) continue;
      std::string zoneDetail;
      if (installFf5NoiseKeyZones(bank, row, &zoneDetail)) {
        ++ctRomZonedRows;
      }
    }
    const auto cartridgeSequence = snes::decodeFf6RomSongToFf7(rom, songIndex);
    bool playsProgram7 = false;
    if (cartridgeSequence.ok()) {
      for (const auto& track : cartridgeSequence.value.tracks) {
        for (const auto& event : track.events) {
          if (event.opcode == 0xA1 && event.operand == 7) {
            playsProgram7 = true;
            break;
          }
        }
        if (playsProgram7) break;
      }
    }
    if (playsProgram7) {
      for (std::size_t row = 0; row < bank.articulations.size(); ++row) {
        if (bank.articulations[row].sourceDirSlot == 7) {
          std::string ignored;
          // THE ZONE FORM of the redirect, matching what the snapshot route now installs (the plan's
          // three key zones over the same long loop) -- the parity rule above is why the two routes
          // must call the same install with the same recording.
          (void)installFf5NoiseKeyZones(bank, row, &ignored);
          break;
        }
      }
    }
  }
  // ---- THE REST OF THE CARTRIDGE'S SAMPLE LIBRARY -------------------------------------------------
  //
  // THE USER'S REPORT (2026-10-20): "it looks like the sample list is getting truncated which is why the
  // trumpet isn't working". The rows above are the OPENED SONG's slots; the cartridge carries 62 packed
  // sample records, so a bank built only from this song's rows leaves the sample list short and hides every
  // sample the song does not load (the trumpet is library row 36 -- a song that does not load it shows no
  // trumpet row at all). FF5's ROM builder has appended the whole library behind the song's rows since the
  // user asked for exactly that ("ROM import must bring the ENTIRE GAME's sample library, not only the opened
  // song's"); this builder did not, which made CT the odd one out.
  //
  // THE EXTRAS ARE APPENDED LAST AND ARE NOT IN `programMap`. That ordering keeps the song-section parity of
  // `tests/ct_snes.cpp` section F (same rows, same bytes, same order as the `.spc` bank) and means a
  // converted sequence cannot resolve to a library row by accident: the program map still addresses exactly
  // this song's own slots. `buildSnesAutoBankForImport` is the measured template -- same extractor, same loop
  // chooser (a packed record carries no loop point), same transcoder -- so a library row here is the row that
  // builder produces for the same bytes. Names come from the user's CT manifest by BRR content hash, so the
  // trumpet row is named `trumpet` in every song's list.
  std::size_t libraryRows = 0;
  std::size_t libraryRowsSkipped = 0;
  {
    std::vector<std::uint32_t> usedOffsets = resolvedOffsets;
    std::sort(usedOffsets.begin(), usedOffsets.end());
    const snes::SnesBrrBank library = snes::extractSnesBrrBankFromRom(rom);
    for (const snes::SnesBrrSample& record : library.samples) {
      if (record.lengthBytes == 0 ||
          static_cast<std::uint64_t>(record.offset) + record.lengthBytes > rom.size()) {
        ++libraryRowsSkipped;
        continue;
      }
      if (std::binary_search(usedOffsets.begin(), usedOffsets.end(), record.offset)) continue;
      const std::span<const std::uint8_t> brr = rom.subspan(record.offset, record.lengthBytes);
      const BrrStream decoded = decodeBrr(brr);
      if (decoded.pcm.size() < kAutoMinPcmSamples) {
        ++libraryRowsSkipped;
        continue;
      }
      const std::span<const std::int16_t> source(decoded.pcm);
      const bool isLooped = record.hasLoop != 0 && decoded.looped;
      std::size_t sourceLoop = source.size();
      if (isLooped) {
        sourceLoop = record.loopIsRecorded != 0 && record.loopOffset < record.lengthBytes
                         ? (static_cast<std::size_t>(record.loopOffset) / 9u) * 16u
                         : chooseUnrecordedLoopStart(source);
        if (sourceLoop >= source.size()) sourceLoop = 0;
      }
      const SnesTranscodedSample transcoded =
          transcodeSnesBrrSample(decoded, isLooped, sourceLoop, record.loopIsRecorded != 0);
      if (transcoded.status != SnesTranscodeStatus::ok) {
        ++libraryRowsSkipped;
        continue;
      }
      AkaoArticulation art;
      art.spuStart = cursor;
      art.sourceBrrBytes = record.lengthBytes;
      art.sourceBrrOffset = record.offset;
      art.sourceBrrLoop = record.loopIsRecorded != 0 ? record.loopOffset : 0;
      art.spuLoop = isLooped ? cursor + static_cast<std::uint32_t>(transcoded.loopBlock * 16u) : cursor;
      const std::array<std::uint8_t, 8> neutral = ff4AdsrFields();
      art.adsrFields = neutral;
      art.adsr = adsrFromFields(neutral.data());
      const RateTuningShift shift = rateTuningShift(transcoded.storedRateHz);
      art.unityKey = 72 - shift.semitones;
      art.fineTuneCents = shift.cents + transcoded.loopPitchCorrectionCents;
      art.loopPitchCorrectionCents = transcoded.loopPitchCorrectionCents;
      art.storedRateHz = static_cast<std::uint32_t>(std::lround(transcoded.storedRateHz));
      bank.articulations.push_back(art);
      // THE NAME BY CONTENT HASH, and a "library" placeholder carrying the ROM offset when the manifest has
      // no row for these bytes (an unnamed row must never borrow another row's name).
      std::string name = "Sample @0x" + std::to_string(record.offset) + " (library)";
      std::string ctSource;
      if (const snes::CtSampleName* ct = snes::ctSampleNameForBrr(brr)) {
        if (!ct->name.empty()) name = ct->name;
        ctSource = ct->source;
      }
      bank.articulationNames.push_back(std::move(name));
      bank.articulationSources.push_back(std::move(ctSource));
      bank.samples.insert(bank.samples.end(), transcoded.blocks.begin(), transcoded.blocks.end());
      cursor += static_cast<std::uint32_t>(transcoded.blocks.size());
      ++libraryRows;
    }
  }
  bank.sampleSize = static_cast<std::uint32_t>(bank.samples.size());
  bank.programMap = std::move(programMap);
  bank.programMapIsPerSong = false;
  // THE ZONE PROGRAMS, now that the song's own map is final: the installs above ran while the map was
  // still the local vector, so their splits carry -1 programs; this pass allocates them against the
  // final map with the same law the snapshot route used, which is what keeps
  // `romBank->programMap == spcBank->programMap` true.
  finishNoiseKeyZonePrograms(bank);

  if (detail != nullptr) {
    char line[1600];
    const char* snapshot = useIndexPlan ? snes::ctRomSongSnapshot(songIndex) : contentPlan->title;
    const char* planSource = useIndexPlan ? "the matched snapshot" : "the content-keyed capture";
    // THE ENVELOPE SENTENCE. This used to end every CT ROM report with "the ADSR envelope is the AKAO
    // family default $FF/$E0", which was the bug in prose: the cartridge's per-program pairs are baked
    // (`ct_rom_slot_adsr_generated.h`) and now land on the rows, so the report states how many rows carry
    // them and how many do not (the seven filler-page captures).
    char envelopeNote[320];
    std::snprintf(envelopeNote, sizeof envelopeNote,
                  "%zu row(s) take the cartridge's own per-program envelope from the song's canonical "
                  "capture's ARAM $1F80 (the ADSR1/ADSR2 pair through docs/46's tables, baked per ROM song; "
                  "a program change resets the track envelope to it), %zu row(s) keep the FF4 GAIN-declick "
                  "default because that slot's page holds no pair (00/00, FF/FF or the C2/1F pointer filler)",
                  envelopeRows, bank.articulations.size() - envelopeRows);
    // 13 RECORDED INTERIOR LOOPS for song 24 is 12 sample rows plus the PWM row's own loop at byte 9, so
    // the count the report states is the total a reader can compare with the `.spc` route's 13.
    const std::size_t recordedLoops = loopedRows + (pwmRow ? 1u : 0u);
    std::snprintf(
        line, sizeof line,
        "CT ROM slot bank: %zu articulation(s) for SRCN slot(s) %u..%u from %s %s -- the "
        "cartridge holds the sample bytes, the snapshot recorded which slot each was loaded into; PROGRAM == "
        "SLOT; %zu recorded interior loop(s) kept at the snapshot's own loop points (none chosen); per-slot "
        "tuning %zu row(s) from the snapshot's ARAM $1F00 under the AKAO SNES law, %zu at the bank default; "
        "%zu row(s) are resident samples the ROM holds outside its packed record bank; %zu snapshot-only "
        "row(s) the cartridge does not hold, plus %zu stale one-block entry/entries below the shared import "
        "floor (both routes drop those); %zu PWM row(s): instrument 16's driver-resident pulse is row 16 "
        "with %zu synthesis frame(s) for the Player; %zu drum row(s) + %zu silent row from the cartridge's "
        "percussion record array (ROM 0x%X + 36*song; PROGRAM 64+drum index, the entry's own key and "
        "pan; %zu hole index/indices map there)%s%s; plus %zu further library row(s) from the cartridge's "
        "WHOLE sample set, appended after this song's rows and NOT mapped to any program (the sample list "
        "is the whole library, so every named sample -- e.g. the trumpet -- is listed in every song; %zu "
        "record(s) were unusable and skipped); %s",
        bank.articulations.size(), static_cast<unsigned>(entries.front().slot),
        static_cast<unsigned>(entries.back().slot), planSource, snapshot != nullptr ? snapshot : "?",
        recordedLoops, tuned, untuned, residentRows,
        useIndexPlan ? static_cast<std::size_t>(plan->omitted) : std::size_t{0},
        useIndexPlan ? static_cast<std::size_t>(plan->skippedShort) : std::size_t{0},
        static_cast<std::size_t>(pwmRow ? 1 : 0), pwmFrames,
        drums.rows, static_cast<std::size_t>(drums.rows > 0 ? 1 : 0),
        static_cast<unsigned>(kitArrayBase != 0 ? kitArrayBase : kCtDrumRecordRomBase), drums.holes,
        kitWhy.empty() ? "" : "; NO KIT: ", kitWhy.empty() ? "" : kitWhy.c_str(), libraryRows,
        libraryRowsSkipped, envelopeNote);
    *detail = line;
    if (!useIndexPlan) {
      *detail += "; this song's track region (SHA-256 0x" + hexText(trackHash) +
                 ") matches the content-keyed plan " + contentPlan->title +
                 " -- the US slot map has no index for this capture, and its rows carry no US offsets, so they "
                 "were located purely by the content join";
    }
    // THE REGIONAL-RELOCATION SENTENCE (2026-10-27). Only emitted when the image is not the recorded US dump,
    // so the US report line is unchanged; a relocated image says exactly how the join was proven.
    if (relocatedRows != 0) {
      *detail += "; the image's samples are a REGIONAL RELOCATION of the recorded cartridge: " +
                 std::to_string(relocatedRows) + " of " + std::to_string(relocatedRows + recordedRows) +
                 " row(s) were located by content fingerprint and verified against each payload's SHA-256";
      if (useIndexPlan && recordedDelta.has_value()) {
        const std::int64_t delta = *recordedDelta;
        *detail += std::string(" (uniform offset ") + (delta < 0 ? "-" : "+") + "0x" +
                   hexText(delta < 0 ? static_cast<std::uint64_t>(-delta)
                                     : static_cast<std::uint64_t>(delta)) +
                   ")";
      }
      if (kitArrayBase != 0 && kitArrayBase != kCtDrumRecordRomBase) {
        *detail += "; its percussion record array sits at ROM 0x" + hexText(kitArrayBase) +
                   " (the US base 0x71871 is shifted too), read from the image";
      }
    }
    if (skippedSlots != 0) {
      *detail += "; " + std::to_string(skippedSlots) +
                 " recorded slot(s) SKIPPED because this image could not supply them (last: " +
                 lastSkippedSlot +
                 ") -- their programs play no sample rather than a wrong one, which keeps the rest of the "
                 "recorded slot map correct";
    }
  }
  return std::make_shared<const AkaoBank>(std::move(bank));
}

// =============================================================================================
// AN INDIVIDUAL FF4 SNAPSHOT'S BANK: THE DRIVER'S LOADED-SAMPLE RECORD TABLE AT ARAM $1F00
// =============================================================================================
//
// See the header for the contract and why neither cartridge builder can serve a lone `.spc`. The measured
// facts this function is built on, each from a real fixture in FF4SNES/:
//
//   * THE TABLE IS THE SONG'S LOADED SAMPLE SET, IN MANIFEST ORDER, AND THE DIR IS NOT. The DSP directory
//     at ARAM $1E00 holds only the seven resident boot samples (docs/24 section 1.3); the driver rewrites
//     the 16-record table at $1F00 with the samples this song uploaded. Measured over the fixture corpus:
//     of the 69 snapshots in FF4SNES/, the 65 whose ARAM $2000 header locates a cartridge song all have
//     their first N records byte-identical to the cartridge samples of that song's ROM sample manifest, in
//     order (N = the manifest's used entries; 0 failures, tests/ff4_spc_import.cpp). The other four files
//     are edited/audition copies with no cartridge song header, so they are not counterexamples. Some
//     snapshots carry records PAST the manifest's used entries; those BRR streams are not any cartridge
//     sample's bytes (on The Prelude, records 3..5 start over regions a later upload partly overwrote), so
//     they are stale cache entries rather than instruments of this song. A snapshot alone cannot say where
//     the manifest ends, so every usable record is mapped to its own slot; that is right for every program
//     the song actually uses, because the manifest defines them.
//   * THE LOOP IS READ, NOT CHOSEN. `loop == start` is a one-shot; `loop > start` is a loop at
//     `loop - start` BYTES into the BRR stream, always a whole number of 9-byte blocks (docs/24 section
//     4.0). That byte offset is converted to decoded PCM samples the way the auto bank converts a recorded
//     directory offset: blocks -> 16 samples.
//   * THE TRANSCODE IS NOT A SECOND PIPELINE. `decodeBrr` -> `transcodeSnesBrrSample` with
//     `keepLoopStart=true`, the same functions the auto bank and the CT ROM slot bank use, so the row's
//     tuning fold, envelope and stored bytes are the family's own rather than a parallel construction.
//   * THE PLAYER'S PROGRAM IS THE RAW `0xDB` OPERAND. With an empty `SnesConvertOptions::songSampleIds` the
//     converter's InstrumentMapper returns the operand unchanged (akao_snes_v1.cpp's `programFor`), so a
//     snapshot's sequence decodes with `ProgramChange 0x40+k` -- literally the record index -- and
//     `programMap[0x40+k]` is what makes that operand select record k. `programMapIsPerSong` is true: the
//     map is this snapshot's song, not a property of a whole library.
std::shared_ptr<const AkaoBank> buildFf4SpcBankForImport(std::span<const std::uint8_t> spc,
                                                         std::string* detail) {
  namespace snes = akseq::codec::snes;
  const auto parsed = snes::SpcSnapshot::fromBytes(spc);
  if (!parsed.ok()) {
    if (detail != nullptr) *detail = "FF4 snapshot bank: not a usable .spc (" + parsed.error.detail + ")";
    return nullptr;
  }
  const std::span<const std::uint8_t> aram = parsed.value.aram();

  // THE DRIVER'S RUNTIME RECORD TABLE: 16 four-byte records (u16 start address, u16 loop address), the
  // list ended by a record whose start is 0xFFFF (docs/24 section 4.0; measured on The Prelude).
  constexpr std::size_t kRecordTableAram = 0x1F00;
  constexpr std::size_t kRecordCount = 16;
  constexpr std::size_t kRecordBytes = 4;
  constexpr std::uint32_t kRecordTerminator = 0xFFFFu;
  // THE PER-SLOT TUNING TABLE the ProgramChange handler reads (`$0F13`), one byte per `0xDB` operand;
  // `$FF` marks a slot the song never loaded.
  constexpr std::size_t kFf4TuningTableAram = 0xFF40;
  // THE `.spc` CONTAINER'S 0x100-BYTE HEADER: the difference between an ARAM address and the snapshot FILE
  // offset the cross-SNES export copies from. The auto bank's snapshot route uses the same conversion.
  constexpr std::uint32_t kSpcHeaderBytes = 0x100u;
  // A PROGRAM IS AN FF7 `ProgramChange` OPERAND (0..127), the ceiling `akao_bank.cpp`'s `kProgramMapSize`
  // gives the cartridge FF4 bank. Only 0x40..0x4F are possible here; the check is written generally so a
  // changed record count cannot index past the map.
  constexpr std::size_t kFf4ProgramMapSize = 128;
  if (kRecordTableAram + kRecordCount * kRecordBytes > aram.size()) {
    if (detail != nullptr) {
      *detail = "FF4 snapshot bank: the snapshot's ARAM is too short to hold the record table at $1F00";
    }
    return nullptr;
  }
  const auto readLe16 = [aram](std::size_t at) {
    return static_cast<std::uint32_t>(aram[at]) | (static_cast<std::uint32_t>(aram[at + 1u]) << 8);
  };

  AkaoBank bank;
  bank.spuDest = kAutoBankSpuDest;
  bank.sourceDriverId = "ff4";
  std::uint32_t cursor = bank.spuDest;
  std::vector<std::int32_t> programMap(kFf4ProgramMapSize, -1);
  std::size_t recordsRead = 0;
  std::size_t skippedZeroStart = 0;
  std::size_t skippedNoEnd = 0;
  std::size_t skippedShort = 0;
  std::size_t skippedUnusable = 0;
  std::size_t loopsIgnored = 0;
  std::size_t tunedRows = 0;
  std::size_t loopedRows = 0;
  std::size_t oneShotRows = 0;
  std::size_t identifiedRows = 0;
  bool terminated = false;
  for (std::size_t record = 0; record < kRecordCount; ++record) {
    const std::size_t at = kRecordTableAram + record * kRecordBytes;
    const std::uint32_t start = readLe16(at);
    if (start == kRecordTerminator) {
      terminated = true;
      break;
    }
    ++recordsRead;
    const std::uint32_t loop = readLe16(at + 2u);
    // A ZERO START IS AN UNUSED SLOT (the edited/audition snapshots leave the tail zeroed rather than
    // writing the 0xFFFF terminator), not a sample at ARAM $0000.
    if (start == 0u) {
      ++skippedZeroStart;
      continue;
    }
    // THE BRR STREAM RUNS FROM `start` TO THE END OF ARAM; `decodeBrr` stops at the END-flagged block and
    // reports it, so the length used below is the stream's own, not a guess from the next record.
    const std::span<const std::uint8_t> brr = aram.subspan(static_cast<std::size_t>(start));
    const BrrStream decoded = decodeBrr(brr);
    if (!decoded.ended) {
      ++skippedNoEnd;
      continue;
    }
    if (decoded.pcm.size() < kAutoMinPcmSamples) {
      ++skippedShort;
      continue;
    }
    const std::size_t lengthBytes = decoded.blocks * 9u;
    // THE LOOP READ RATHER THAN CHOSEN. Anything that is not a whole BRR block inside the decoded stream is
    // a stale/damaged field: the sample is still playable, so it becomes a one-shot and the count is in the
    // report instead of the row being dropped.
    bool isLooped = false;
    std::size_t sourceLoop = decoded.pcm.size();
    if (loop > start) {
      const std::uint32_t offset = loop - start;
      if (offset < lengthBytes && offset % 9u == 0u) {
        isLooped = true;
        sourceLoop = (static_cast<std::size_t>(offset) / 9u) * 16u;
      } else {
        ++loopsIgnored;
      }
    } else if (loop < start) {
      ++loopsIgnored;
    }
    const SnesTranscodedSample transcoded =
        transcodeSnesBrrSample(decoded, isLooped, sourceLoop, /*keepLoopStart=*/true);
    if (transcoded.status == SnesTranscodeStatus::fatal) {
      if (detail != nullptr) {
        *detail = "FF4 snapshot bank: record " + std::to_string(record) + "'s " + transcoded.error;
      }
      return nullptr;
    }
    if (transcoded.status == SnesTranscodeStatus::unusable) {
      ++skippedUnusable;
      continue;
    }

    AkaoArticulation articulation;
    articulation.spuStart = cursor;
    articulation.sourceDirSlot = static_cast<std::uint16_t>(0x40u + record);
    articulation.sourceBrrBytes = static_cast<std::uint32_t>(lengthBytes);
    // THE SNAPSHOT FILE OFFSET OF THE BRR PAYLOAD, for the cross-SNES export's verbatim copy.
    articulation.sourceBrrOffset = static_cast<std::uint32_t>(start + kSpcHeaderBytes);
    articulation.sourceBrrLoop = isLooped ? loop - start : 0u;
    articulation.spuLoop =
        isLooped ? cursor + static_cast<std::uint32_t>(transcoded.loopBlock * 16u) : cursor;
    // THE AKAO FAMILY'S NEUTRAL ENVELOPE ($FF/$E0, FF4's own note-on pair): per-program envelopes are
    // runtime state this route cannot read, exactly as the auto bank says.
    const std::array<std::uint8_t, 8> neutral = ff4AdsrFields();
    articulation.adsrFields = neutral;
    articulation.adsr = adsrFromFields(neutral.data());
    // THE CARTRIDGE'S OWN TUNING, FROM THE SNAPSHOT ITSELF. The driver's ProgramChange handler (`$0F13`)
    // reads one tuning byte per slot from ARAM `$FF40 + slot` — `MOV A,!$FF00+Y` with Y the `0xDB`
    // operand — and every snapshot carries that page with the loaded song's values (measured: Fight 1's
    // first slot is `$E3`, -2.08 semitones, and Fight 2's is `$01`, +6.7 cents). The record table's k-th
    // record is slot k's sample, so record k reads `$FF40 + k` directly; `$FF` (an unused slot) cannot
    // reach here because its record has no start. Without this the whole lead line of most FF4 songs
    // played over two semitones flat — the user's "SPCs are playing out of tune".
    const std::uint8_t tuningByte = aram[kFf4TuningTableAram + record];
    // ---- THE CARTRIDGE BANK'S LAW, EXACTLY: TUNING BYTE FIRST, THEN THE RATE FOLD (2026-11-08) -------
    //
    // `ff4TuningByteToUnity` WRITES both fields (69 - coarse, and the byte's fine cents). This row used to
    // fold the transcode's storage rate in FIRST and then call it, so the fold was overwritten and the row
    // played `12*log2(44100/R)` semitones off its own tuning: +555 c at 32 kHz, +787 c at 28 kHz, -414 c at
    // 56 kHz. A constant "-3 semitones" calibrated on ONE note of Fight 2 then hid the 56 kHz case and left
    // the rest wrong -- the "per-row pitch" defect earlier rounds named, and the user's "FF4 SPCs play with
    // wrong samples" (an instrument 8.5 semitones off is heard as a different instrument).
    //
    // MEASURED 2026-11-08 against the spcplay oracle (channel 1 soloed, plateau pitches): the cartridge
    // route (`buildFf4BankForImport`, which applies the byte and THEN subtracts the fold) lands on the
    // cartridge within 5 cents on Fight 2 and 0 cents on The Prelude, while this route was +110 c / -855 c
    // off. `tests/snes_spc_route_audit.cpp` compares the two banks note for note over all 67 snapshots.
    int unityKey = 69;
    int fineTuneCents = 0;
    ff4TuningByteToUnity(tuningByte, unityKey, fineTuneCents);
    const RateTuningShift shift = rateTuningShift(transcoded.storedRateHz);
    unityKey -= shift.semitones;
    fineTuneCents += shift.cents + transcoded.loopPitchCorrectionCents;
    articulation.unityKey = unityKey;
    articulation.fineTuneCents = fineTuneCents;
    articulation.loopPitchCorrectionCents = transcoded.loopPitchCorrectionCents;
    articulation.storedRateHz = static_cast<std::uint32_t>(std::lround(transcoded.storedRateHz));
    if (tuningByte != 0x00) ++tunedRows;
    // ---- WHICH CARTRIDGE SAMPLE THIS RECORD IS, BY CONTENT (the name/source join) ----------------
    //
    // The row's PROGRAM is `0x40 + k` (the V1 converter's own no-manifest operand), but every catalogue
    // that describes the sample is keyed by the CARTRIDGE's sample id: `library/banks/ff4.names.json` and
    // `ff4.instruments.json` carry ids 1..22 and 100..106, and never a program. Resolving the record's
    // bytes against the cartridge's own sample streams is what lets the row carry the game's name at
    // all, and it is the only answer available from a snapshot (which names no samples and no manifest).
    //
    // `brr` is the record's payload exactly as the cartridge stores it, which is why the keys can be
    // (length, FNV-1a 64) of these bytes. A record that resolves to nothing is a LEFTOVER from the
    // previously loaded song (the APU's record table is not cleared between songs): it keeps the
    // `Sample NN` placeholder and `sourceSampleId` stays -1, so no catalogue text is invented for it.
    const std::span<const std::uint8_t> recordBrr = brr.first(lengthBytes);
    articulation.sourceSampleId = static_cast<std::int16_t>(snes::ff4SampleIdForBrr(recordBrr));
    bank.articulations.push_back(articulation);
    if (articulation.sourceSampleId > 0) {
      ++identifiedRows;
      const std::string catalogueName = snes::ff4SampleName(articulation.sourceSampleId);
      bank.articulationNames.push_back(catalogueName.empty() ? sampleName(bank.articulations.size() - 1u)
                                                             : catalogueName);
    } else {
      // NO NAME IS INVENTED for a row the cartridge does not account for: the positional placeholder is
      // the honest label the auto bank uses too.
      bank.articulationNames.push_back(sampleName(bank.articulations.size() - 1u));
    }
    // RECORD k IS PROGRAM 0x40+k. The map stores the ARTICULATION the record became, which is this same k
    // while no record before it was skipped; if one was, the map still points at the row that record built.
    if (static_cast<std::size_t>(0x40u) + record < kFf4ProgramMapSize) {
      programMap[static_cast<std::size_t>(0x40u) + record] =
          static_cast<std::int32_t>(bank.articulations.size() - 1u);
    }
    bank.samples.insert(bank.samples.end(), transcoded.blocks.begin(), transcoded.blocks.end());
    cursor += static_cast<std::uint32_t>(transcoded.blocks.size());
    if (isLooped) {
      ++loopedRows;
    } else {
      ++oneShotRows;
    }
  }

  if (bank.articulations.empty() || bank.samples.empty()) {
    if (detail != nullptr) {
      *detail = "FF4 snapshot bank: the record table at ARAM $1F00 yielded no usable sample (" +
                std::to_string(recordsRead) + " record(s) read; " + std::to_string(skippedZeroStart) +
                " with a zero start, " + std::to_string(skippedNoEnd) + " with no END block, " +
                std::to_string(skippedShort) + " shorter than two BRR blocks, " +
                std::to_string(skippedUnusable) + " not encodable)";
    }
    return nullptr;
  }

  bank.sampleSize = static_cast<std::uint32_t>(bank.samples.size());
  bank.programMap = std::move(programMap);
  // THIS BANK IS ONE SONG: the record table belongs to the snapshot's own loaded song, so the instrument
  // list is this map rather than a whole library (the same meaning the auto bank's flag has).
  bank.programMapIsPerSong = true;

  if (detail != nullptr) {
    char line[2560];
    std::snprintf(
        line, sizeof line,
        "FF4 snapshot bank: %zu articulation(s) (%zu looped, %zu one-shot) from %zu record(s) read at ARAM "
        "$1F00 (%s), %u bytes of SPU-ADPCM; program 0x40+k selects loaded record k; %zu row(s) tuned from "
        "the driver's own per-slot tuning table at ARAM $FF40 (the same page the game's ProgramChange "
        "reads); %zu of %zu row(s) identified against the cartridge's own BRR streams and named from the "
        "FF4 catalogue, the rest are records the PREVIOUSLY loaded song left in ARAM (the record table is "
        "not cleared between songs) and keep the 'Sample NN' placeholder rather than borrow a name; %zu "
        "record(s) skipped (zero start %zu, no END block %zu, shorter than two BRR blocks %zu, not "
        "encodable %zu); %zu loop field(s) ignored because they are not a whole BRR block inside the "
        "stream; the ENVELOPE's limit is stated rather than left silent: the $1F00 record table carries "
        "each sample's START and LOOP point only and has no envelope field, so no per-slot envelope is in "
        "this file -- every row keeps the AKAO family default $FF/$E0 (the cartridge route's FF4 rows carry "
        "the same default; FF4's per-instrument GAIN shape is applied by the FF4 output bake, not by a bank "
        "row), and the song's own $DD-$E0 commands still shape a track at their own ticks",
        bank.articulations.size(), loopedRows, oneShotRows, recordsRead,
        terminated ? "0xFFFF terminator found" : "record table full with no terminator", bank.sampleSize,
        tunedRows, identifiedRows, bank.articulations.size(),
        skippedZeroStart + skippedNoEnd + skippedShort + skippedUnusable, skippedZeroStart, skippedNoEnd,
        skippedShort, skippedUnusable, loopsIgnored);
    *detail = line;
  }
  return std::make_shared<const AkaoBank>(std::move(bank));
}

// =================================================================================================
// THE RESIDENT SOUND-EFFECT BANK -- docs/127 section 8
// =================================================================================================
//
// WHY AN EFFECT NEEDS ITS OWN BANK CALL. An SNES AKAO effect plays from the driver's RESIDENT
// (boot-loaded) samples -- the eight DIR slots 0-7 -- and its programs ARE those slots: FF6's
// `$DC ProgramChange n` writes n straight into SRCN (docs/49 section 10A), FF4's `$DB` and FF5's `$EA`
// select the resident sample the same way. The music builders cannot serve that:
//   * `buildFf4BankForImport` enumerates the cartridge's 22 instrument samples (ids 1..22); the resident
//     boot FX are sample ids 100..106 (`FF4SNES/names.json`) and live at ROM 0x02187C, so they are not rows;
//   * `buildFf5BankForImport` builds its 40-row library but fills `programMap` only when it has a song's
//     snapshot; with no song the player's modulo rule plays whatever row the program number names, which
//     for an effect's slot 6 is not the resident sample 6;
//   * `buildFf6BankForImport` refuses an effect because its title is not one of the 77 songs.
// Every one of those is right for MUSIC and wrong for an effect, so this builder is the effects' route:
// one articulation per resident sample and `programMap[slot] = row`. The four row sets are the measured
// resident blocks: FF4's boot DIR + payload, FF5's slots 0-7, FF6's library rows 0-7, and CHRONO TRIGGER's
// nine oracle-measured rows (`ct_sfx_samples_generated.h`; CT shares 5 of its 9 payloads with FF6's
// resident set and 2 of those are whole-sample loops).
//
// THE LOOP DECISION IS THE HARDWARE'S, and this paragraph is the fix for the user's "some sound effect
// samples are not being looped correctly in FF5/6/CT". A row's looped status is the LOOP bit of its
// END-flagged BRR block (`BrrStream::looped`, which `decodeBrr` reads exactly there); the loop POINT is
// the DIR entry's second field, and when that field equals the start address the row is a WHOLE-SAMPLE
// LOOP at offset 0, not a one-shot. The sample LIBRARIES' one-shot decisions are a different, instrument-
// level policy (FF5 sfx1-3, FF6's five tiny rows, `library/banks/ct.sample_library.json`'s two rows) and
// are not consulted here: this bank exists to reproduce the cartridge's EFFECTS, and the effects that
// select those tiny rows include sustained ones (measured: CT sustained effects 50/5E/71/BE/BF on slot 0
// and 6C/88/BB/C0/C3/E0 on slot 5; FF6's 21/FB on rows 2 and 77/A7 on row 5; FF5's 3C/69/80/84 on row 5
// and 87 on row 7). A one-shot there cuts the sustained sound off.
std::shared_ptr<const AkaoBank> buildSnesResidentSfxBankForImport(
    std::string_view driverId, std::span<const std::uint8_t> rom, std::string* detail) {
  namespace snes = akseq::codec::snes;

  // One resident row: where its BRR payload is in the cartridge, the loop the DIR names, and (only for
  // the CT table, whose generated header states them) the length, END-LOOP bit and per-slot tuning word that
  // must be found in the ROM -- a mismatch means the image is not the one the table describes, so the bank
  // is refused rather than built from bytes the table does not account for.
  constexpr int kNoResidentTuning = -32768;
  struct ResidentRow {
    std::uint32_t romOffset = 0;
    std::uint32_t loopOffset = 0;  // bytes into the payload; 0 is a VALID whole-sample loop start
    std::uint32_t expectedLength = 0;  // 0 = not asserted (FF4/FF5/FF6 walk it themselves)
    int expectedBrrLoop = -1;          // -1 = not asserted; 0/1 = the END block's LOOP bit
    // THE CARTRIDGE'S PER-SLOT TUNING WORD (CT only): unity key and residual cents from the driver's ARAM
    // $1F00 table, already resolved by the generated header. `kNoResidentTuning` keeps the other three games
    // on the existing 72 - rateTuningShift(storedRate) route.
    int tuningUnity = kNoResidentTuning;
    int tuningCents = 0;
  };
  std::vector<ResidentRow> rows;
  std::string source;
  // Chrono Trigger's bank also carries DIR slot 16, the driver's PWM pulse: CT effects select it directly (11
  // of the 183 listed effects, the sustained 86/E0/E1/E2 among them), and without a row those voices would get
  // the player's fallback program. The append is gated on the CT branch having accepted the cartridge.
  bool appendCtPwm = false;

  // THE LENGTH: whole 9-byte BRR blocks up to and including the one carrying the END flag. The bound is
  // 256 blocks (2,304 bytes), not the 64 blocks this walk used before: FF4's seventh boot row is a 1,044-
  // byte (116-block) one-shot at ROM 0x0219ED, and the old 576-byte cap returned "no END block" for it, so
  // that real cartridge sample was silently dropped and docs/127 section 8 said FF4 has six rows. The cap
  // exists only to bound a malformed stream; 2,304 bytes is far past every resident row measured (the
  // largest is 1,044) and still finite.
  const auto payloadLength = [](std::span<const std::uint8_t> image,
                                std::uint32_t at) -> std::uint32_t {
    for (std::uint32_t bytes = 9; bytes <= 9u * 256u && at + bytes <= image.size(); bytes += 9u) {
      if ((image[at + bytes - 9u] & 1u) != 0u) return bytes;
    }
    return 0;
  };

  if (driverId == "ff4") {
    // The boot upload: DIR table at ROM 0x021858 (eight (start, loop) ARAM pairs) and the payload block
    // at ROM 0x02187C, copied to ARAM $CA70 (docs/23 section 2.4; the seven valid slots are the resident
    // SFX and drum components, `FF4SNES/names.json` sample ids 100..106).
    constexpr std::uint32_t kDirRom = 0x021858;
    constexpr std::uint32_t kPayloadRom = 0x02187C;
    constexpr std::uint16_t kFirstStart = 0xCA70;
    if (!snes::probeSnesRom(rom).valid) {
      if (detail != nullptr) *detail = "resident SFX bank: not an FF4 AKAO V1 image";
      return nullptr;
    }
    if (kDirRom + 4u * 8u > rom.size() || kPayloadRom >= rom.size()) {
      if (detail != nullptr) *detail = "resident SFX bank: the FF4 ROM is shorter than its boot DIR";
      return nullptr;
    }
    const std::uint16_t firstStart = static_cast<std::uint16_t>(rom[kDirRom] | (rom[kDirRom + 1] << 8));
    if (firstStart != kFirstStart) {
      if (detail != nullptr) {
        *detail = "resident SFX bank: the FF4 boot DIR does not start at ARAM $CA70, so this image's "
                  "resident block is not the one measured";
      }
      return nullptr;
    }
    for (std::size_t slot = 0; slot < 8; ++slot) {
      const std::size_t at = kDirRom + 4u * slot;
      const std::uint16_t start = static_cast<std::uint16_t>(rom[at] | (rom[at + 1] << 8));
      const std::uint16_t loop = static_cast<std::uint16_t>(rom[at + 2] | (rom[at + 3] << 8));
      if (start == 0 || start == 0xFFFFu) break;  // $FFFF is the table's terminator
      if (start < kFirstStart) {
        // A START BELOW THE FIRST ROW is not a layout this builder measured: the subtraction below would
        // wrap through uint32_t into an in-range but wrong ROM offset and walk unrelated ROM bytes into a
        // sample row. Refuse rather than guess — the same discipline the slot-0 check above applies.
        if (detail != nullptr) {
          *detail = "resident SFX bank: an FF4 boot DIR entry starts below ARAM $CA70";
        }
        return nullptr;
      }
      ResidentRow row;
      row.romOffset = kPayloadRom + static_cast<std::uint32_t>(start - kFirstStart);
      // THE DIR'S LOOP WORD IS THE LOOP POINT, 0 INCLUDED: when it equals the start the row is a
      // whole-sample loop if the END block says LOOP (slot 6 here is the opposite: loop == start AND the
      // END block's LOOP bit is clear, so it is a one-shot by hardware data, not by an offset test).
      row.loopOffset = loop >= start ? static_cast<std::uint32_t>(loop - start) : 0u;
      rows.push_back(row);
    }
    source = "FF4 resident boot SFX bank";
  } else if (driverId == "ff5") {
    // FF5 has no DIR in the cartridge: the eight slot starts are RUNTIME ARAM state, measured identical
    // in every FF5 capture (docs/127 section 1: $4800 $4824 $4848 $486C $48AB $48D8 $48EA $48FC), and
    // their payload block is ROM 0x041E41 (`ff5_sample_library_generated.h`: the residents follow
    // ROM = 0x03D641 + ARAM, which holds for exactly those slots in every song). The loop words were read
    // from the same live DIR page ($1B00 in 68/68 captures): loop-at-start for slots 0,1,2,5,6,7 and +27
    // for slots 3,4. Slots 0-2 are the tiny pulse-train wavetables whose one-shot flag belongs to the
    // sample LIBRARY (an instrument decision); this bank follows the cartridge's END blocks, which say
    // LOOP for all eight rows, because the effects that select them are reproduced here.
    static constexpr std::uint16_t kResidentStarts[8] = {0x4800, 0x4824, 0x4848, 0x486C,
                                                         0x48AB, 0x48D8, 0x48EA, 0x48FC};
    static constexpr std::uint16_t kResidentLoops[8] = {0x4800, 0x4824, 0x4848, 0x4887,
                                                        0x48C6, 0x48D8, 0x48EA, 0x48FC};
    constexpr std::uint32_t kPayloadRom = 0x041E41;
    constexpr std::uint16_t kFirstStart = 0x4800;
    if (!snes::probeFf5Rom(rom).isFf5Rom) {
      if (detail != nullptr) *detail = "resident SFX bank: not the AKAO SNES V3 image this table is for";
      return nullptr;
    }
    if (kPayloadRom + 0x156u > rom.size()) {
      if (detail != nullptr) *detail = "resident SFX bank: the FF5 ROM is shorter than its resident block";
      return nullptr;
    }
    for (std::size_t slot = 0; slot < 8; ++slot) {
      ResidentRow row;
      row.romOffset = kPayloadRom + static_cast<std::uint32_t>(kResidentStarts[slot] - kFirstStart);
      row.loopOffset = kResidentLoops[slot] >= kResidentStarts[slot]
                           ? static_cast<std::uint32_t>(kResidentLoops[slot] - kResidentStarts[slot])
                           : 0u;
      rows.push_back(row);
    }
    source = "FF5 resident SFX bank";
  } else if (driverId == "ff6" || driverId == "ct") {
    // TWO IDs REACH THIS BUILDER FOR ONE AKAO FAMILY. "ff6" is the import registry's driver id (the CT
    // cartridge is decoded through the same V4 import driver); "ct" is the SHELL's provenance id for the
    // V4-CT variant, which ui/shell.cpp sets from `probeFf6Rom` and passes to this call. Neither id may
    // choose the resident table: the probe's VARIANT does. Treating "ct" as unknown here made the shell
    // silently fall back to the CT MUSIC slot bank for an effect (the "samples are wrong" symptom), so both
    // ids are accepted and the variant decides between FF6's and Chrono Trigger's nine/ eight rows.
    const snes::Ff6RomProbe probe = snes::probeFf6Rom(rom);
    if (!probe.isFf6Rom) {
      if (detail != nullptr) *detail = "resident SFX bank: not an AKAO SNES V4 image";
      return nullptr;
    }
    if (probe.variant == snes::Ff6Variant::ChronoTrigger ||
      probe.variant == snes::Ff6Variant::BsGame) {
      // ---- CHRONO TRIGGER: NINE RESIDENT SFX ROWS FROM THE ORACLE-MEASURED TABLE ------------------
      //
      // The table (`ct_sfx_samples_generated.h`) was generated by `tools/make_ct_sfx_samples.py` from the
      // 183-capture CT sound-effect oracle, cross-checked byte for byte against this cartridge's resident
      // block at ROM 0x0740B6. The block must be exactly where the table says and every row's walked
      // length and END-block LOOP bit must agree with it: a mismatch means this image is not the one the
      // table describes, and a bank built from it would carry loop points that belong to other bytes.
      const std::uint32_t blockStart = snes::kCtSfxResidentRomAddress;
      const std::uint32_t blockEnd = blockStart + snes::kCtSfxResidentLengthBytes;
      if (rom.size() < blockEnd) {
        if (detail != nullptr) {
          *detail = "resident SFX bank: the Chrono Trigger image is shorter than its resident SFX block "
                    "at ROM 0x0740B6";
        }
        return nullptr;
      }
      std::uint32_t expectedAt = blockStart;
      for (std::size_t slot = 0; slot < snes::kCtSfxSampleCount; ++slot) {
        const snes::CtSfxSample& sample = snes::kCtSfxSamples[slot];
        if (sample.dirSlot != slot || sample.romAddress != expectedAt) {
          if (detail != nullptr) {
            *detail = "resident SFX bank: the Chrono Trigger table's row " + std::to_string(slot) +
                      " is not the next row of the resident block at ROM 0x0740B6";
          }
          return nullptr;
        }
        ResidentRow row;
        row.romOffset = sample.romAddress;
        row.loopOffset = sample.loopOffsetBytes;
        row.expectedLength = sample.lengthBytes;
        row.expectedBrrLoop = (sample.brrEndLoop != 0) ? 1 : 0;
        // THE DRIVER'S PER-SLOT TUNING WORD (ARAM $1F00, docs/131 section 7.2). The generated header already
        // resolved the word through the format's law with base key 69; the bank must use those values with NO
        // rate fold, because the live S-DSP registers say so (effect 0x88 plays slot 5 at 10832 where the
        // word's law gives ~10778-10935 and a unity-72 row gives 3898).
        row.tuningUnity = sample.unityKey;
        row.tuningCents = sample.fineTuneCents;
        rows.push_back(row);
        expectedAt += sample.lengthBytes;
      }
      if (expectedAt != blockEnd) {
        if (detail != nullptr) {
          *detail = "resident SFX bank: the Chrono Trigger table's rows do not span its resident block";
        }
        return nullptr;
      }
      // THE PWM PULSE'S CARTRIDGE SOURCE, checked before the row is claimed: slot 16's pulse template is the
      // measured 45-byte stream at ROM 0x74087 (one silent block + four full-scale blocks, END|LOOP on the
      // last). A mismatch means this image's pulse is not the one the row below records, so the whole bank is
      // refused rather than carrying a source address that belongs to other bytes.
      bool pwmTemplateOk =
          rom.size() >= static_cast<std::size_t>(kCtPwmTemplateRomAddress) + kCtPwmSourceBrrBytes;
      if (pwmTemplateOk) {
        constexpr std::size_t kTemplateBlocks = kCtPwmSourceBrrBytes / 9u;
        for (std::size_t block = 0; block < kTemplateBlocks; ++block) {
          const std::uint8_t header = rom[kCtPwmTemplateRomAddress + block * 9u];
          const bool isLast = block + 1u == kTemplateBlocks;
          if (((header & 1u) != 0u) != isLast || (isLast && (header & 2u) == 0u)) {
            pwmTemplateOk = false;
            break;
          }
        }
      }
      if (!pwmTemplateOk) {
        if (detail != nullptr) {
          *detail = "resident SFX bank: the Chrono Trigger image's PWM pulse template at ROM 0x074087 is not "
                    "the measured 45-byte stream (silent block + four full-scale blocks, END|LOOP last)";
        }
        return nullptr;
      }
      appendCtPwm = true;
      source = "Chrono Trigger resident SFX bank";
    } else {
      // FF6's resident set IS library rows 0-7: the generated library's own header states "the eight
      // resident samples (directory slots 0-7) are the first 8 rows here", and their (start, loop) pairs
      // are also stored verbatim in the ROM at 0x052018. The LIBRARY's `hasLoop` is not consulted: it
      // marks five of these rows one-shot under the instrument-level policy, while the cartridge's END
      // blocks say LOOP and the effects that sustain on rows 1,2,5 need the loop (see the file comment).
      const std::size_t count =
          std::min<std::size_t>(8, static_cast<std::size_t>(snes::kFf6LibrarySampleCount));
      for (std::size_t slot = 0; slot < count; ++slot) {
        const snes::Ff6LibrarySample& sample = snes::kFf6LibrarySamples[slot];
        if (sample.romAddress == 0 || sample.lengthBytes == 0) continue;
        ResidentRow row;
        row.romOffset = sample.romAddress;
        row.loopOffset = sample.loopOffset;  // 0 for the five whole-sample loops
        rows.push_back(row);
      }
      source = "FF6 resident SFX bank";
    }
  } else {
    if (detail != nullptr) *detail = "no resident SFX bank for driver '" + std::string(driverId) + "'";
    return nullptr;
  }

  if (rows.empty()) {
    if (detail != nullptr) *detail = "resident SFX bank: the image does not carry the resident rows";
    return nullptr;
  }

  AkaoBank bank;
  bank.spuDest = kAutoBankSpuDest;  // the same collision-free section every replacement bank uses
  bank.programMap.assign(rows.size(), -1);
  std::uint32_t cursor = bank.spuDest;
  std::size_t oneShots = 0;
  std::size_t loopedRows = 0;
  std::size_t wholeSampleLoops = 0;
  std::size_t baseRows = 0;
  std::size_t copies = 0;
  std::size_t tunedRows = 0;      // CT: base rows carrying the driver's own ARAM $1F00 word
  int tunedUnityMin = 1000;
  int tunedUnityMax = -1000;
  for (std::size_t slot = 0; slot < rows.size(); ++slot) {
    const ResidentRow& row = rows[slot];
    const std::uint32_t length = payloadLength(rom, row.romOffset);
    if (length == 0 || static_cast<std::size_t>(row.romOffset) + length > rom.size()) continue;
    // A GENERATED TABLE THAT DISAGREES WITH THE BYTES IS REFUSED, not partly believed (CT only: FF4/FF5/FF6
    // walk these facts from the image themselves).
    char rowHex[16];
    std::snprintf(rowHex, sizeof rowHex, "0x%06X", row.romOffset);
    if (row.expectedLength != 0 && length != row.expectedLength) {
      if (detail != nullptr) {
        *detail = source + ": row " + std::to_string(slot) + " walks to " + std::to_string(length) +
                  " BRR byte(s) at ROM " + rowHex + ", the generated table says " +
                  std::to_string(row.expectedLength) + " - refusing a bank from an image the table does "
                  "not describe";
      }
      return nullptr;
    }
    const BrrStream decodedRaw = decodeBrr(rom.subspan(row.romOffset, length));
    if (decodedRaw.pcm.size() < kAutoMinPcmSamples) continue;
    // decodeBrr's output is const; the trim below makes a mutable copy only when a loop actually needs one.
    BrrStream decoded = decodedRaw;
    // ---- THE LOOP DECISION IS THE HARDWARE'S: THE END-FLAGGED BLOCK'S LOOP BIT ------------------
    //
    // `decodeBrr` sets `.looped` from bit 1 of the block carrying the END flag, which is exactly what the
    // S-DSP reads: when that bit is set the voice repeats for ever from the DIR's loop address. So the
    // decision is NOT "the DIR loop differs from the start" and NOT a library flag. A DIR loop equal to the
    // start (offset 0) is a WHOLE-SAMPLE LOOP, and `keepLoopStart=true` preserves it: the encoder latches a
    // loop-start on block 0 and repeats from the row's start, which is what the cartridge does.
    bool isLooped = decoded.looped;
    if (row.expectedBrrLoop >= 0 && static_cast<int>(isLooped) != row.expectedBrrLoop) {
      if (detail != nullptr) {
        *detail = source + ": row " + std::to_string(slot) + "'s END block LOOP bit is " +
                  (isLooped ? "set" : "clear") + " at ROM " + rowHex +
                  ", the generated table says " + (row.expectedBrrLoop != 0 ? "set" : "clear") +
                  " - refusing a bank whose loop is not the one the table records";
      }
      return nullptr;
    }
    // THE LOOPED END BLOCK'S LAST SAMPLE IS NEVER HEARD (2026-10-27, the user's chipsynth SFC measurement).
    // The S-DSP's BRR decode ring restarts at the DIR loop address the moment an END+LOOP block finishes, so
    // that block's 16th decoded sample is overwritten before it is ever output: a loop body of B*B blocks
    // sounds B*16 - 1 distinct samples. Cursor (slot 2, two loop blocks) makes it audible: the slide's top
    // register 13,620 is 32000*13620/4096 = 106,406 source frames a second, and dividing by 32 gives 3,325 Hz
    // while dividing by 31 gives 3,432 Hz -- the user measured chipsynth SFC (cycle-accurate DSP) playing
    // 3,433.64 Hz where this engine played 3,325 (-54 cents flat, and Adobe Audition read mid-sweep windows
    // even lower, the user's "our version is 2,520 Hz"). Dropping the sample here makes the loop solve and
    // the stored-rate fold see the period the ear hears; the fold law `12*log2(R/44100)` then lands every
    // looped row on the hardware pitch regardless of the rate the solver picks. One-shot rows keep all 16.
    if (isLooped && decoded.pcm.size() > 1) {
      decoded.pcm.pop_back();
    }
    std::size_t sourceLoop = 0;
    if (isLooped) {
      // A BRR byte offset names a block; the decoder's PCM has 16 frames per block. Offset 0 is kept as 0:
      // it is the cartridge's own loop point for the two tiny wavetables, not a missing value.
      sourceLoop = (static_cast<std::size_t>(row.loopOffset) / 9u) * 16u;
      if (sourceLoop >= decoded.pcm.size()) {
        // Only a DIR loop that cannot be a block start inside the stream reaches this: choose a start the
        // same way the auto bank does for a record that names none, and report it as chosen.
        sourceLoop = chooseUnrecordedLoopStart(decoded.pcm);
      }
      if (sourceLoop >= decoded.pcm.size()) isLooped = false;
    }
    // THE SAME TRANSCODE EVERY OTHER SNES BANK USES (decodeBrr -> solve/resample -> SPU ADPCM), not a
    // second encoder, so a resident row here is the same kind of row a music bank's row is.
    const SnesTranscodedSample transcoded =
        transcodeSnesBrrSample(decoded, isLooped, sourceLoop, /*keepLoopStart=*/true);
    if (transcoded.status == SnesTranscodeStatus::fatal) {
      if (detail != nullptr) *detail = source + ": " + transcoded.error;
      return nullptr;
    }
    if (transcoded.status == SnesTranscodeStatus::unusable) continue;
    AkaoArticulation art;
    art.spuStart = cursor;
    art.spuLoop = isLooped ? cursor + static_cast<std::uint32_t>(transcoded.loopBlock * 16u) : cursor;
    art.sourceBrrOffset = row.romOffset;   // the export copies the cartridge's own BRR from here
    art.sourceBrrBytes = length;
    art.sourceBrrLoop = isLooped ? row.loopOffset : 0;
    art.sourceDirSlot = static_cast<std::uint16_t>(slot);
    const std::array<std::uint8_t, 8> neutral = ff4AdsrFields();
    art.adsrFields = neutral;
    art.adsr = adsrFromFields(neutral.data());
    const RateTuningShift shift = rateTuningShift(transcoded.storedRateHz);
    if (row.tuningUnity != kNoResidentTuning) {
      // THE CARTRIDGE'S OWN TUNING WORD **AND** THE TRANSCODER'S RATE FOLD. CT's resident samples are tuned
      // by the driver's ARAM $1F00 table (words 00E1 C8C4 00E1 00E1 0000 007A 0019 0000 005A -> unity
      // 71 74 71 71 69 62 67 69 64), and the live S-DSP registers agree with the raw word law: effect
      // 0x88's slot-5 note is pitch register 10832 (the word's law gives 10778 for key 79), effect 0x4B's
      // slot-2 voice is 4280 and slot-6 is 10088. But THE REGISTER IS NOT THE AUDIBLE PITCH: the chip
      // consumes (register/0x1000)*44100 STORED frames per second while a BRR row is STORED at the rate the
      // transcoder solved for, so a row stored at 56000 must ask for register x 56000/44100. MEASURED
      // stored rates: slots 1,2,3,4,6,7,8 = 56000, slots 0 and 5 = 28000. Skipping the fold (the shipped
      // behaviour) made every 56000 row -413.58 cents flat and slots 0/5 +786.42 cents sharp - the user's
      // "Cursor sounds like the right sample but the note is off tune" (Cursor = slot 2, key 77: audible
      // register 4501.5 against the hardware's 5716.2 = -413.6 cents). `12*log2(R/44100)` is exactly the
      // fold every other SNES bank (and CT's own music slot bank) already applies; the loop-length
      // correction is the transcoder's separate cents term and is added ONCE on top of the fold.
      art.unityKey = row.tuningUnity - shift.semitones;
      art.fineTuneCents = row.tuningCents + shift.cents + transcoded.loopPitchCorrectionCents;
      ++tunedRows;
      tunedUnityMin = std::min(tunedUnityMin, art.unityKey);
      tunedUnityMax = std::max(tunedUnityMax, art.unityKey);
    } else {
      art.unityKey = 72 - shift.semitones;
      art.fineTuneCents = shift.cents + transcoded.loopPitchCorrectionCents;
    }
    art.loopPitchCorrectionCents = transcoded.loopPitchCorrectionCents;
    art.storedRateHz = static_cast<std::uint32_t>(std::lround(transcoded.storedRateHz));
    bank.articulationNames.push_back(sampleName(bank.articulations.size()));
    bank.programMap[slot] = static_cast<std::int32_t>(bank.articulations.size());
    const std::size_t baseArtIndex = bank.articulations.size();
    bank.articulations.push_back(art);
    ++baseRows;
    bank.samples.insert(bank.samples.end(), transcoded.blocks.begin(), transcoded.blocks.end());
    cursor += static_cast<std::uint32_t>(transcoded.blocks.size());
    // ---- THE PSX/PS2 PITCH-RANGE COPIES (PlayerOptions::PitchRange::ExtendSamples) ----
    //
    // The register tops out at 4x unity (+24 semitones). A note above that cannot be played from this
    // sample at any key, so one/two octave copies are baked whose PCM is decimated 2x/4x (their content is
    // that much higher) and whose unity key is raised by 12/24. Playing the copy 12/24 semitones lower
    // sounds at the SAME absolute pitch while asking the register for a half/quarter of it. This is the
    // NES driver's high-voice-copy answer (nes_bank.h `nesOctaveCopyOf`), applied to the resident SFX bank.
    // Programs 6..11 are the +1-octave copies, 12..17 the +2-octave ones; the Player reaches them through
    // `AkaoArticulation::octaveCopyOf`, not through a program change, so the model stays unchanged.
    for (int octave = 1; octave <= 2; ++octave) {
      const std::size_t factor = static_cast<std::size_t>(1) << octave;
      BrrStream copy;
      copy.pcm.reserve(decoded.pcm.size() / factor + 1);
      for (std::size_t i = 0; i < decoded.pcm.size(); i += factor) {
        copy.pcm.push_back(decoded.pcm[i]);
      }
      copy.looped = decoded.looped;
      copy.ended = decoded.ended;
      copy.blocks = decoded.blocks;
      // A resident FF4 effect sample can be as short as 32 PCM frames; its 2x/4x decimated copy is then 16/8
      // frames, below the 32-sample floor the MUSIC rows use (a music sample that short is a data defect;
      // here it is the deliberate content of the copy). 8 frames is the floor the one-block encoder needs.
      if (copy.pcm.size() < 8) continue;
      const std::size_t copyLoop = isLooped ? sourceLoop / factor : 0;
      if (isLooped && copyLoop >= copy.pcm.size()) continue;
      const SnesTranscodedSample copyTranscoded =
          transcodeSnesBrrSample(copy, isLooped, copyLoop, /*keepLoopStart=*/true);
      if (copyTranscoded.status != SnesTranscodeStatus::ok) continue;
      const int copyProgram = static_cast<int>(slot) + 6 * octave;
      if (copyProgram >= 18) continue;
      AkaoArticulation copyArt = art;
      copyArt.spuStart = cursor;
      copyArt.spuLoop = isLooped ? cursor + static_cast<std::uint32_t>(copyTranscoded.loopBlock * 16u)
                                 : cursor;
      copyArt.sourceBrrOffset = 0;
      copyArt.sourceBrrBytes = 0;
      copyArt.sourceBrrLoop = 0;
      copyArt.sourceDirSlot = 0;
      // THE COPY'S UNITY KEY MOVES UP BY THE SAME OCTAVES ITS CONTENT DID, AND IS FOLDED BY THE COPY'S OWN
      // STORED RATE. The transcoder solves a storage rate per stream, so a copy can land on a different rate
      // than its base row; MEASURED for CT: 14 of the 15 copies solve to 44100 (fold 0) and slot 0's
      // +1-octave copy solves to 28000 (fold -8 semitones), so inheriting the base row's folded unity
      // verbatim would detune that copy by eight semitones. The arithmetic: a copy is the base content
      // decimated f = 2^octave, so playing it back at the base's pitch needs a unity offset of
      // 12*log2(f * baseStoredRate / copyStoredRate) = 12*octave plus the copy's own rate fold. The word's
      // cents carry over and the copy's own loop-length correction is added once.
      const RateTuningShift copyShift = rateTuningShift(copyTranscoded.storedRateHz);
      if (row.tuningUnity != kNoResidentTuning) {
        copyArt.unityKey = row.tuningUnity - copyShift.semitones + 12 * octave;
        copyArt.fineTuneCents = row.tuningCents + copyShift.cents + copyTranscoded.loopPitchCorrectionCents;
      } else {
        copyArt.unityKey = 72 - copyShift.semitones + 12 * octave;
        copyArt.fineTuneCents = copyShift.cents + copyTranscoded.loopPitchCorrectionCents;
      }
      copyArt.loopPitchCorrectionCents = copyTranscoded.loopPitchCorrectionCents;
      copyArt.storedRateHz = static_cast<std::uint32_t>(std::lround(copyTranscoded.storedRateHz));
      copyArt.octaveCopyOf = static_cast<std::int16_t>(baseArtIndex);
      copyArt.octaveShift = static_cast<std::uint8_t>(octave);
      if (bank.programMap.size() <= static_cast<std::size_t>(copyProgram)) {
        bank.programMap.resize(static_cast<std::size_t>(copyProgram) + 1, -1);
      }
      bank.programMap[static_cast<std::size_t>(copyProgram)] =
          static_cast<std::int32_t>(bank.articulations.size());
      bank.articulationNames.push_back(sampleName(bank.articulations.size()));
      bank.articulations.push_back(copyArt);
      ++copies;
      bank.samples.insert(bank.samples.end(), copyTranscoded.blocks.begin(),
                          copyTranscoded.blocks.end());
      cursor += static_cast<std::uint32_t>(copyTranscoded.blocks.size());
    }
    if (isLooped) {
      ++loopedRows;
      if (sourceLoop == 0) ++wholeSampleLoops;
    } else {
      ++oneShots;
    }
  }
  if (bank.articulations.empty()) {
    if (detail != nullptr) *detail = source + ": no row could be decoded";
    return nullptr;
  }
  // ---- THE RESIDENT PWM PULSE (CHRONO TRIGGER's program 16) --------------------------------------
  //
  // CT effects select DIR slot 16 as well as the nine boot-resident SFX samples: measured over the 183 listed
  // effects, 11 name program 16, and the SUSTAINED ones (86 Telepod powering up, E0 Top of Black Omen, E1
  // Mammon Machine, E2 Lavos 2nd form) hold it for seconds. Slot 16 is not one of the nine samples: it is the
  // driver's own pulse-width-modulated square wave (docs/94 section 6), which the driver rewrites every frame.
  // The CT music slot banks append its modelled row through `appendCtPwmPulseRow`; this bank appends the SAME
  // row, so an effect's program-16 voices play the measured 3.048 Hz triangle duty law instead of falling
  // through to the player's default program.
  //
  // PLACEMENT: after the nine base rows AND their octave copies, so the base-row indices and
  // `programMap[0..8]` cannot move; `programMap[16]` is grown to reach it. NO OCTAVE COPIES are appended for
  // it, because the music banks append none either (the row's own 56 kHz rate and the Player's PwmPulse
  // animation carry its pitch/level).
  std::size_t pwmRows = 0;
  if (appendCtPwm) {
    const CtPwmPulseRow pwm =
        appendCtPwmPulseRow(bank, cursor, kCtPwmTemplateRomAddress, kCtPwmSourceBrrBytes);
    if (pwm.appended) {
      if (bank.programMap.size() <= 16u) bank.programMap.resize(17u, -1);
      bank.programMap[16] = static_cast<std::int32_t>(bank.articulations.size() - 1u);
      pwmRows = 1;
    }
  }
  if (detail != nullptr) {
    // THE ROW COUNT AND THE PROGRAM COUNT ARE DIFFERENT NUMBERS once the octave copies are appended: the
    // rows are base + copies, while the program map's last mapped program is the largest copy program. The
    // old line printed `articulations.size()-1` as the program bound, which over-claimed the mapped range.
    std::size_t mappedPrograms = 0;
    std::size_t highestProgram = 0;
    for (std::size_t program = 0; program < bank.programMap.size(); ++program) {
      if (bank.programMap[program] >= 0) {
        ++mappedPrograms;
        highestProgram = program;
      }
    }
    char line[800];
    int used = std::snprintf(
        line, sizeof line,
        "%s: %zu resident sound-effect row(s) = %zu base row(s) (%zu one-shot, %zu looped, %zu of them "
        "whole-sample loops at DIR loop == start) + %zu octave copy(ies)",
        source.c_str(), bank.articulations.size(), baseRows, oneShots, loopedRows, wholeSampleLoops,
        copies);
    if (used < 0) used = 0;
    if (pwmRows != 0 && used > 0 && static_cast<std::size_t>(used) < sizeof line) {
      // Only a CT bank carries the slot-16 pulse; the other games' rows are the nine/eight/seven samples
      // alone, so the clause is omitted rather than printed as a zero. The bounds guard is the sibling
      // append's: a truncated first line would otherwise point past the buffer and wrap the size.
      used += std::snprintf(line + used, sizeof line - static_cast<std::size_t>(used),
                            " + %zu PWM row(s) (DIR slot 16, program 16)", pwmRows);
    }
    if (tunedRows != 0 && used > 0 && static_cast<std::size_t>(used) < sizeof line) {
      // CT only: the base rows carry the driver's own ARAM $1F00 tuning words (unity 62..74 here), not the
      // music banks' unity-72 default. Stated in the label so the pitch cannot regress silently.
      used += std::snprintf(line + used, sizeof line - static_cast<std::size_t>(used),
                            "; %zu row(s) tuned by the driver's ARAM $1F00 words (unity %d..%d)", tunedRows,
                            tunedUnityMin, tunedUnityMax);
    }
    if (used > 0 && static_cast<std::size_t>(used) < sizeof line) {
      std::snprintf(line + used, sizeof line - static_cast<std::size_t>(used),
                    "; %zu program(s) mapped (highest 0..%zu); %zu bytes of SPU-ADPCM; the loop decision "
                    "is each base row's END-block LOOP bit, not a library flag",
                    mappedPrograms, highestProgram, bank.samples.size());
    }
    *detail = line;
  }
  return std::make_shared<const AkaoBank>(std::move(bank));
}


// =============================================================================
// THE N-SPC BANK (docs/132 sections 2.5 and 4) - ActRaiser / ActRaiser 2 / Super Mario World
// =============================================================================
//
// WHAT A PROGRAM IS HERE, because it is the one place the N-SPC family differs from every bank
// above: a `$E0` instrument byte names a LOGICAL program through the profile's resolver
// (BGM base / `$0FE0` lookup), a logical program names an instrument-table slot, and the slot
// names a DIR entry plus the tuning/ADSR bytes beside the SRCN. The decode already resolved all
// of that: `NinSpcSong::programMap` and `slotToArticulation` say which ROW a program or a drum
// slot sounds, and this builder appends exactly those rows, in that order - melodic rows for the
// sorted logical programs first, then one row per real percussion slot (a lookup `$FF` hole maps
// to -1 and gets no row).
//
// THE BANK CARRIES NO `programMap` ON PURPOSE. The bridge emits ARTICULATION INDICES as its
// `0xA1` operands (the only number AKAO's one-byte program operand can hold that survives
// Quintet's BGM base), and an articulation index resolves to itself through the FF7 modulo - a
// second mapping here would be a second chance to disagree.
//
// THE TUNING LAW is VGMTrans `NinSnesInstr.cpp`'s `calculatePitchTuning`: the slot's two pitch
// bytes are a 16-bit multiplier; `log2(scale * 4286/4096 / 256) * 12` splits into the root key
// (`96 - coarse`) and the residual cents, each rounded to the nearest half-semitone. A multiplier
// whose scaled pitch register would pass the S-DSP's 14-bit ceiling wraps on the hardware (the
// percussion octave trick), and the same unwrapping runs here.
bool ninSpcTuningForScale(std::uint16_t pitchScale, int& rootKey, int& fineCents) {
  constexpr std::uint32_t kPitchFixer = 0x0217;  // the SPC700 driver's own pitch constant
  std::uint32_t scale = pitchScale;
  if ((kPitchFixer * scale) >> 8 > 0x3FFF) {
    scale = ((((kPitchFixer * scale) >> 8) & 0x3FFF) * 256) / kPitchFixer;
  }
  const double semis = std::log2(static_cast<double>(scale) * (4286.0 / 4096.0) / 256.0) * 12.0;
  double coarse = 0.0;
  const double fine = std::modf(semis, &coarse);
  double roundedCoarse = coarse;
  double roundedFine = fine;
  if (fine >= 0.5) {
    roundedCoarse += 1.0;
    roundedFine = fine - 1.0;
  } else if (fine <= -0.5) {
    roundedCoarse -= 1.0;
    roundedFine = fine + 1.0;
  }
  rootKey = 96 - static_cast<int>(roundedCoarse);
  fineCents = static_cast<int>(std::lround(roundedFine * 100.0));
  return true;
}

namespace {

// ONE SINGLE-SAMPLE INSTRUMENT PER APPENDED ROW, for the snapshot-built banks below (docs/150).
//
// WHY IT IS NEEDED. `AkaoBank::instrumentLayout` is what the Instruments tab and the shell's model are
// built from when a bank declares its own grouping; when the list is empty `modelFromBank` makes one
// instrument per PROGRAM (0..127) and the panel lists the programs a `programMap` entry names. The N-SPC
// and Suzuki builders carry names but deliberately NO `programMap` (their bridge writes the ROW INDEX into
// the `0xA1` operand, because a one-byte program operand that survives the driver's own BGM base IS the row
// index) - so the panel walked an empty map and listed nothing: the user's "Right now there's instrument 0
// because none of the samples in ActRaiser (N-SPC) or some other drivers are not creating single sample
// instruments". Declaring the grouping is the exact same shape FF4/FF5/FF6 present (one instrument, one
// sample), and it is why the fix needs no new model code.
//
// Full key range for a MELODIC row, because these drivers pitch it by note across the whole keyboard. A KIT
// PIECE is different: the driver reaches it from ONE note byte, so its region is that single key (`kitKey`),
// which is also the key its row's unity key was built to play at. The pan is the row's own key-on pan where
// the source states one (Suzuki's kit entries do, N-SPC's do not).
void appendSingleSampleInstrument(AkaoBank& bank, const std::string& name, bool drum, int pan = 64,
                                  int kitKey = -1) {
  akseq::config::BankInstrumentLayout layoutRow;
  layoutRow.name = name;
  layoutRow.drum = drum;
  akseq::config::BankRegionLayout region;
  region.articulation = static_cast<int>(bank.articulations.size());
  const bool singleKey = drum && kitKey >= 0 && kitKey <= 127;
  region.keyLow = singleKey ? kitKey : 0;
  region.keyHigh = singleKey ? kitKey : 127;
  region.pan = std::clamp(pan, 0, 127);
  layoutRow.regions.push_back(region);
  bank.instrumentLayout.push_back(std::move(layoutRow));
}

// THE S-DSP GAIN REGISTER'S OWN ENCODING, as the chip defines it (the same law `envelopeLaneFromSdspGain`
// in hub/articulation_envelope.h implements):
//
//   bit 7 clear: DIRECT gain — bits 6..0 are the CONSTANT envelope level (0..127), not a rate.
//   bit 7 set:   bits 7..5 select the mode — 100 linear decrease, 101 exponential decrease,
//                110 linear increase, 111 bent increase — and bits 4..0 are the rate.
//
// `akaoSnesEnvelopeFor` only describes an ADSR pair, so an approximation is still needed for the
// Player/export path (which has no raw driver bytes). The HUB path reads `driverGain` and uses the exact
// S-DSP law; this helper only builds the fallback eight-field descriptor:
//   * direct gain -> instant attack, constant sustain level (nearest 1/8 step),
//   * decrease    -> instant attack, decay to that level (best of the 7 ADSR decay rates),
//   * increase    -> closest ADSR attack rate, full sustain.
[[nodiscard]] std::array<std::uint8_t, 8> snesGainAdsrFieldsApproximation(std::uint8_t gain) {
  if ((gain & 0x80u) == 0u) {
    // DIRECT: a constant level, NOT a decay. This is the SMW drum fault: the old builder inverted the
    // test and read the low five bits of a direct level as an exponential-decrease rate, so the drum
    // got an ADSR decay it never had on hardware (and a level it never had either).
    //
    // The eight-field descriptor has no "level, no decay" form: its sustain level is the nearest
    // (sl+1)/8 and an ADSR decay always starts from full. Setting the decay RATE field to 0 (the
    // PS1's fastest) makes that decay a few microseconds, so the voice is at the constant direct
    // level for all practical purposes; `akaoSnesEnvelopeFor` would instead pick the SNES-DR0
    // mapping (13), i.e. a slow fade from full to the direct level — an ADSR the cartridge never had.
    const int level = static_cast<int>(gain) & 0x7F;
    const int sl = std::clamp((level * 8 + 63) / 127 - 1, 0, 7);  // nearest of (sl+1)/8
    return std::array<std::uint8_t, 8>{0x00, 0x00,
                                       static_cast<std::uint8_t>(sl * 2 + 1),
                                       0x7F, 0x06, 0x01, 0x01, 0x04};
  }
  const unsigned mode = static_cast<unsigned>(gain & 0xE0u);
  const unsigned rate = static_cast<unsigned>(gain & 0x1Fu);
  if (mode == 0x80u || mode == 0xA0u) {
    // DECREASE. Rate 0 never ticks: a constant level (the old code also computed the rate from the
    // wrong nibble, which turned $40/$70 direct levels into ADSR decays).
    if (rate == 0u) return akaoSnesEnvelopeFor(0x8F, 0xE0);
    double targetMs = 0.0;
    if (mode == 0xA0u) {
      targetMs = ff4GainDecayToSilenceMs(rate);
    } else {
      const double period = static_cast<double>(chip::snes::kGainPeriodSamples[rate]);
      targetMs = 64.0 * period / 32.0;  // 64 updates * P samples / 32000 Hz, in ms
    }
    if (!std::isfinite(targetMs) || targetMs <= 0.0) return akaoSnesEnvelopeFor(0x8F, 0xE0);
    int best = 1;
    double bestErr = std::numeric_limits<double>::infinity();
    for (int d = 1; d <= 7; ++d) {
      const double err = std::fabs(ff4DecayToSilenceMs(44100, static_cast<unsigned>(d)) - targetMs);
      if (err < bestErr) {
        bestErr = err;
        best = d;
      }
    }
    return akaoSnesEnvelopeFor(static_cast<std::uint8_t>(0x8F | (best << 4)), 0x00);
  }
  // INCREASE. The GAIN starts at zero and rises to full over 64 (linear) or 75 (bent) updates;
  // approximate it with the closest S-DSP ADSR attack rate.
  double targetMs = 60000.0;
  if (rate != 0u) {
    const double period = static_cast<double>(chip::snes::kGainPeriodSamples[rate]);
    targetMs = (mode == 0xE0u ? 75.0 : 64.0) * period / 32.0;
  }
  int bestAr = 0;
  double bestErr = std::numeric_limits<double>::infinity();
  for (int ar = 0; ar <= 15; ++ar) {
    double ms = 0.0;
    if (ar == 15) {
      ms = 3.0 * 1000.0 / 32000.0;
    } else {
      const int period = chip::SdspEnvelope::periodForRate((ar << 1) | 1);
      ms = 64.0 * static_cast<double>(period) / 32.0;
    }
    const double err = std::fabs(ms - targetMs);
    if (err < bestErr) {
      bestErr = err;
      bestAr = ar;
    }
  }
  return akaoSnesEnvelopeFor(static_cast<std::uint8_t>(0x80 | bestAr), 0xE0);
}

// A row's real envelope registers: ADSR mode carries its S-DSP pair; GAIN mode carries its GAIN byte
// (including the direct level $00..$7F, which is NOT a rate). Both are stored on the articulation so
// the hub projection reads the hardware law exactly instead of an ADSR approximation.
void setSnesArticulationEnvelope(play::AkaoArticulation& art, std::uint8_t adsr1, std::uint8_t adsr2,
                                 std::uint8_t gain) {
  if ((adsr1 & 0x80u) != 0u) {
    art.adsrFields = akaoSnesEnvelopeFor(adsr1, adsr2);
    art.driverAdsr1 = adsr1;
    art.driverAdsr2 = adsr2;
    art.driverGain = 0;
    art.hasDriverGain = false;
    return;
  }
  art.adsrFields = snesGainAdsrFieldsApproximation(gain);
  art.driverAdsr1 = 0;
  art.driverAdsr2 = 0;
  art.driverGain = gain;
  art.hasDriverGain = true;
}

}  // namespace

std::shared_ptr<const AkaoBank> buildNinSpcBankForImport(
    std::span<const std::uint8_t> spc, const akseq::codec::snes::NinSpcSong& song,
    std::string* detail) {
  // The single-argument overload: the caller that does not need the true row maps still gets a
  // bank whose rows are consistent with THEMSELVES; the maps the decode assumed stay its own.
  return buildNinSpcBankForImport(spc, song, nullptr, detail);
}

std::shared_ptr<const AkaoBank> buildNinSpcBankForImport(std::span<const std::uint8_t> spc,
                                                         const akseq::codec::snes::NinSpcSong& song,
                                                         NinSpcBankMaps* mapsOut,
                                                         std::string* detail) {
  namespace snes = akseq::codec::snes;
  const auto parsed = snes::SpcSnapshot::fromBytes(spc);
  if (!parsed.ok()) {
    if (detail != nullptr) *detail = "N-SPC bank: not a usable .spc (" + parsed.error.detail + ")";
    return nullptr;
  }
  const std::span<const std::uint8_t> aram = parsed.value.aram();
  const std::uint32_t dirPage = song.probe.dirPage;
  if (dirPage == 0) {
    if (detail != nullptr) *detail = "N-SPC bank: the snapshot's DSP DIR register is zero";
    return nullptr;
  }

  // One BRR sample per instrument-table slot the song's programs reach, decoded straight out of
  // the snapshot's ARAM. THE ONE-SHOT CASE IS THE RULE HERE, NOT THE EXCEPTION (drums and plucks
  // carry `loop == start`), and its bytes end at the END-flagged block wherever that is — the DIR
  // gives no length. The walk is bounded by the next higher DIR start so a missing flag cannot
  // read the whole bank as one sample.
  std::vector<std::uint32_t> dirStarts;
  for (int slot = 0; slot < 0x40; ++slot) {
    const std::uint32_t at = dirPage + 4u * slot;
    if (at + 4 > aram.size()) break;
    const std::uint32_t s = aram[at] | (aram[at + 1] << 8);
    if (s >= 0x0100 && s < aram.size()) dirStarts.push_back(s);
  }
  std::sort(dirStarts.begin(), dirStarts.end());
  dirStarts.erase(std::unique(dirStarts.begin(), dirStarts.end()), dirStarts.end());

  auto dirEntry = [&](std::uint8_t srcn, std::uint32_t* start, std::uint32_t* loop,
                      std::uint32_t* bound) -> bool {
    const std::uint32_t at = dirPage + 4u * srcn;
    if (at + 4 > aram.size()) return false;
    const std::uint32_t s = aram[at] | (aram[at + 1] << 8);
    const std::uint32_t l = aram[at + 2] | (aram[at + 3] << 8);
    if (s < 0x0100 || l > aram.size()) return false;
    if (l > s && (l - s) % 9 != 0) return false;
    *start = s;
    *loop = l;
    // NEITHER DIR WORD IS AN END ADDRESS. The second word is the LOOP START (for a looped sample)
    // or the start again (one-shot); the bytes run on to the END-flagged block, which only decoding
    // finds. Bounding at the loop word truncated every looped sample in this bank — measured on
    // ActRaiser 1 "Opening": the looped instruments lost their END block and were skipped, leaving
    // the one-shots, which is the user's "samples are bad but the sequence is sounding good". The
    // honest bound is the next DIR start above this one (or ARAM's end), and `decodeBrr` stops at
    // the END flag inside it.
    *bound = static_cast<std::uint32_t>(aram.size());
    const auto above = std::upper_bound(dirStarts.begin(), dirStarts.end(), s);
    if (above != dirStarts.end()) *bound = *above;
    return true;
  };

  AkaoBank bank;
  bank.spuDest = 0x1000;  // the builders' own convention: rows start above the reserved page
  std::uint32_t cursor = bank.spuDest;
  std::size_t tunedRows = 0;
  std::size_t gainModeRows = 0;
  std::size_t skipped = 0;
  bool fatal = false;

  // THE ROW THE BANK ACTUALLY APPENDED, per logical program and per drum slot. The decode's own
  // maps assume every slot decodes; this builder records the truth, and the shell bridges with
  // THESE so one skipped sample cannot shift every later program onto the wrong row (measured:
  // the user heard "samples are bad but sequence is sounding good" — the one-shots were skipped
  // empty and every surviving row moved up one).
  NinSpcBankMaps mapsStorage;
  NinSpcBankMaps* maps = mapsOut != nullptr ? mapsOut : &mapsStorage;
  // THE CALLER'S VECTORS ARE SIZED HERE, not assumed: an out-parameter that arrives empty is the
  // ordinary case (a caller that only wants the numbers declares `NinSpcBankMaps maps;`), and
  // indexing an empty vector is how this crashed from the gate before it was one call deep.
  maps->programMap.assign(0x80, -1);
  maps->slotToArticulation.assign(song.slotToArticulation.size(), -1);

  // `naturalKey` >= 0 forces the row to sound at ITS NATURAL PITCH when a note of that key is
  // played — what a drum row needs. Without it a drum note (key 60 + slot) sounded at the melodic
  // root's offset, which is the user's "so many of the notes are out of tune": ActRaiser's drums
  // came out an octave low. A drum is unpitched material and the driver plays it at a fixed
  // pitch, so the natural rate is the honest mapping (the slot's stored-rate shift is preserved).
  auto appendRow = [&](const snes::NinSpcSong::InstrSlot& slot, const std::string& name,
                       int naturalKey = -1) -> bool {
    std::uint32_t start = 0;
    std::uint32_t loop = 0;
    std::uint32_t bound = 0;
    if (!dirEntry(slot.srcn, &start, &loop, &bound) || bound <= start) {
      ++skipped;
      return false;
    }
    const std::span<const std::uint8_t> brr = aram.subspan(start, bound - start);
    BrrStream decoded = decodeBrr(brr);
    if (!decoded.ended && start < aram.size()) {
      decoded = decodeBrr(aram.subspan(start));
    }
    if (!decoded.ended || decoded.pcm.size() < kAutoMinPcmSamples) {
      // No END-flagged block: this DIR entry does not bound a real sample — skip it, never
      // guess an end inside another sample's bytes.
      ++skipped;
      return false;
    }
    // The DIR loop address is a BRR byte offset; the transcoder takes samples. A looped sample
    // whose loop == start is the WHOLE-SAMPLE loop (the FF4/FF5/FF6 resident banks' measured
    // rule): its loop point is the first sample, not "none".
    const bool isLooped = decoded.looped;
    const std::size_t sourceLoop =
        !isLooped ? decoded.pcm.size()
                  : (loop > start ? (loop - start) / 9u * 16u : 0u);
    const SnesTranscodedSample transcoded =
        transcodeSnesBrrSample(decoded, isLooped, sourceLoop, /*keepLoopStart=*/true);
    if (transcoded.status == SnesTranscodeStatus::fatal) {
      if (detail != nullptr) *detail = "N-SPC bank: " + transcoded.error;
      fatal = true;
      return false;
    }
    if (transcoded.status == SnesTranscodeStatus::unusable) {
      ++skipped;
      return false;
    }
    AkaoArticulation art;
    art.spuStart = cursor;
    art.spuLoop =
        transcoded.looped
            ? cursor + static_cast<std::uint32_t>(transcoded.loopBlock) * 16u
            : cursor;
    // THE FULL SOURCE STREAM, NOT THE LOOP OFFSET (both N-SPC and Suzuki rows used this shape). For an
    // interior loop the old expression stored `loop - start` — the attack region only — so the ARAM
    // meter under-reported every looped instrument by its loop body, and a transplant route validating
    // the payload (it needs the final END block) would refuse the truncated bytes. Neither DIR word is
    // an end address; the loop START is `sourceBrrLoop` above.
    art.sourceBrrBytes = static_cast<std::uint32_t>(decoded.blocks) * 9u;
    art.sourceBrrOffset = 0x100u + start;  // the .spc FILE offset, for the cross-SNES transplant
    art.sourceBrrLoop = loop > start ? loop - start : 0u;
    art.storedRateHz = static_cast<std::uint32_t>(std::lround(transcoded.storedRateHz));
    // THE DIR-SLOT JOIN (the same defect the Lufia builder fixed, docs/189 P4/P5): the native S-DSP engine's
    // material is the DIR entry named here, while the hub's sample ids are ROW ORDINALS - N-SPC rows append in
    // PROGRAM order and skip undecodable slots, so the legacy ordinal fallback sounded the wrong DIR entry for
    // every row after the first skip (the user's "samples are all wrong, just like Lufia", 2026-11-14).
    art.sourceDirSlot = static_cast<std::uint16_t>(slot.srcn);
    // The slot's own envelope. ADSR mode (ADSR1 bit 7 set) is the family's pair through docs/46's
    // tables; a GAIN-mode slot is the S-DSP GAIN register itself (bit 7 clear = direct level; bit 7 set
    // = the four decrease/increase modes). Both raw forms are stored on the articulation, so the hub
    // playback path uses the chip's own law instead of an ADSR guess.
    setSnesArticulationEnvelope(art, slot.adsr1, slot.adsr2, slot.gain);
    if ((slot.adsr1 & 0x80) == 0) ++gainModeRows;
    art.adsr = adsrFromFields(art.adsrFields.data());
    // THE SLOT'S OWN TUNING, then the transcode's stored-rate shift on top.
    int rootKey = 72;
    int fineCents = 0;
    if (slot.hasKonamiTuning) {
      // Konami N-SPC tuning table (VGMTrans NinSnesInstr.cpp:478-482, docs/252 §252.3):
      // unityKey = 71 - coarse, fine = fineByte/256 + log2(4045/4096)*12 (-21.691 cents).
      const double konamiSemis =
          static_cast<double>(slot.konamiFine) / 256.0 +
          std::log2(4045.0 / 4096.0) * 12.0;
      rootKey = 71 - static_cast<int>(slot.konamiCoarse);
      fineCents = static_cast<int>(std::lround(konamiSemis * 100.0));
    } else {
      ninSpcTuningForScale(slot.pitchScale, rootKey, fineCents);
    }
    const RateTuningShift shift = rateTuningShift(transcoded.storedRateHz);
    // ---- THE DRIVER'S PERCUSSION PITCH (2026-10-25 follow-up, the user's crash cymbal) ---------
    //
    // A drum row must sound at the PITCH REGISTER the driver actually computes, which is the
    // instrument's own scale word, NOT the sample's natural rate. Measured on the Opening hardware
    // capture against the two drum slots' records:
    //   Standard (ActRaiser): P = ((pitchWord * $0217) >> 8) mod 14 bits. Row 17's word $0330
    //     gives $06A9 — the user's "chipsynth shows pitch 06A9" — and row 18's $07A8 gives $1000.
    //     The old natural-rate drum row played slot 0 a factor of 1705/4096 too high (~15 semitones).
    //   Earlier (SMW): the 6-byte record's high byte is the signed scale and its LOW byte's bit 6-0
    //     is a note off $24 (the driver reads `AND A,#$7F; ADC A,$43`): Star Road's record 1
    //     ($07/$A4) gives P = (($0700*$0217)>>8) * 2^0 = $0EA1 and record 2 ($07/$A1) gives
    //     $0EA1 * 2^(-3/12) = $0C4E — both exactly what the Mesen capture's drum voice shows.
    // The row's unity key carries the scale ratio so a note of key `naturalKey` plays at P.
    double drumSemis = 0.0;
    bool haveDrumPitch = false;
    if (naturalKey >= 0) {
      if (song.probe.profile == snes::NinSpcProfile::Earlier) {
        const std::uint16_t word = slot.pitchScale;
        const std::uint8_t hi = static_cast<std::uint8_t>(word >> 8);
        const std::uint8_t lo = static_cast<std::uint8_t>(word & 0xFF);
        std::uint32_t base =
            static_cast<std::uint32_t>(static_cast<std::int8_t>(hi) << 8) & 0xFFFFu;
        base = (base * 0x0217u) >> 8;
        const int note = static_cast<int>(lo & 0x7F) - 0x24;
        if (base > 0) {
          drumSemis = 12.0 * std::log2(static_cast<double>(base) / 4096.0) +
                      static_cast<double>(note);
          haveDrumPitch = true;
        }
      } else {
        // P = ((pitchWord * $0217) >> 8), wrapped to the S-DSP's 14-bit register. The RAW word is
        // not the register: leaving that step out made the pin below compare a word against a
        // register and the row landed ~9 semitones off.
        std::uint32_t registerPitch = (0x0217u * slot.pitchScale) >> 8;
        if (registerPitch > 0x3FFFu) {
          registerPitch = ((registerPitch & 0x3FFFu) * 256u) / 0x0217u;
        }
        if (registerPitch > 0) {
          drumSemis = 12.0 * std::log2(static_cast<double>(registerPitch) / 4096.0);
          haveDrumPitch = true;
        }
      }
    }
    if (haveDrumPitch) {
      const double whole = std::floor(drumSemis);
      art.unityKey = naturalKey - static_cast<int>(whole) - shift.semitones;
      art.fineTuneCents = static_cast<int>(std::lround((drumSemis - whole) * 100.0)) +
                          shift.cents + transcoded.loopPitchCorrectionCents;
    } else {
      art.unityKey = (naturalKey >= 0 ? naturalKey : rootKey) - shift.semitones;
      art.fineTuneCents = fineCents + shift.cents + transcoded.loopPitchCorrectionCents;
    }
    art.loopPitchCorrectionCents = transcoded.loopPitchCorrectionCents;
    ++tunedRows;
    // THE INSTRUMENT THIS ROW IS (docs/150): without it the Instruments tab has no grouping to read and
    // no `programMap` to walk, so it listed nothing. `naturalKey >= 0` is exactly "this is a percussion
    // row" - the melodic pass never passes it, both drum passes always do - and that same number IS the key
    // the decoded percussion note carries (the decoder's `percussionKeyBase + slot` and this bank's
    // `drumNaturalKeyBase + slot` are the same base, docs/132 9.8.9 item 2), so it is the kit piece's key.
    appendSingleSampleInstrument(bank, name, /*drum=*/naturalKey >= 0, /*pan=*/64, /*kitKey=*/naturalKey);
    bank.articulations.push_back(art);
    bank.articulationNames.push_back(name);
    bank.samples.insert(bank.samples.end(), transcoded.blocks.begin(), transcoded.blocks.end());
    cursor += static_cast<std::uint32_t>(transcoded.blocks.size());
    return true;
  };

  // ---- the melodic rows, in `programMap` order (the decode's sorted logical programs) ----------
  std::size_t melodicRows = 0;
  for (int logical = 0; logical < 0x80 && logical < static_cast<int>(song.programMap.size());
       ++logical) {
    if (song.programMap[static_cast<std::size_t>(logical)] < 0) continue;
    const auto& slot = song.instruments[static_cast<std::size_t>(logical)];
    maps->programMap[static_cast<std::size_t>(logical)] =
        static_cast<std::int32_t>(bank.articulations.size());  // the row this program WILL take
    if (appendRow(slot, "Instrument " + std::to_string(logical))) {
      ++melodicRows;
    } else {
      maps->programMap[static_cast<std::size_t>(logical)] = -1;  // the row did not decode
    }
    if (fatal) return nullptr;
  }

  // ---- the drum rows, in slot order, skipping the holes -----------------------------------------
  // THE PROFILE'S OWN PERCUSSION STATUS BASE, from the probe (the one source every consumer
  // shares): $CA Standard, $D0 Earlier. Hardcoding the Standard byte looked SMW's drum slots up
  // against the wrong logicals.
  const int percussionByteBase = song.probe.percussionStatusMin;
  // Super Metroid's percussion path also sets Y=$A4 (note 36) - measured in the engine source
  // (`processNewNote`: `cmp y,#$CA / bcc + / call selectInstrument / mov y,#$A4`), with no Quintet
  // BGM base on top - so its drum rows carry the Earlier base. The decoder uses the same number, so
  // a drum note and the row that answers it cannot disagree.
  const int drumNaturalKeyBase =
      (song.probe.profile == snes::NinSpcProfile::Earlier ||
       song.probe.profile == snes::NinSpcProfile::SuperMetroid) ? 36 : 48;
  if (!song.percussionRecords.empty()) {
    // THE EARLIER DIALECT'S OWN DRUM RECORDS (2026-10-25 follow-up). SMW's driver indexes a 6-byte
    // record table by the slot; those records carry the drum SRCN/ADSR/pitch. Resolving the slot
    // against the 5-byte MELODIC rows (what this loop used to do for Earlier) put the hi-hat on the
    // glockenspiel row and played percussive ADSR bytes as invented melodic instruments — the
    // user's "Star Road's hi-hat plays the glockenspiel". The records are the real instruments:
    // the hardware capture of Star Road's drum voice shows exactly record 1 (SRCN 6, ADSR
    // $0E/$6A/$40) and record 2 (SRCN 6, $8C/$E0/$70) for slots 1 and 2.
    for (std::size_t s = 0; s < song.slotToArticulation.size(); ++s) {
      if (s >= song.percussionRecords.size() || !song.percussionRecords[s].valid) {
        maps->slotToArticulation[s] = -1;  // the driver's record is not a real sample
        continue;
      }
      const auto& record = song.percussionRecords[s];
      snes::NinSpcSong::InstrSlot slot;
      slot.srcn = record.srcn;
      slot.adsr1 = record.adsr1;
      slot.adsr2 = record.adsr2;
      slot.gain = record.gain;
      slot.pitchScale = record.pitchWord;  // 6-byte records carry the full 16-bit pitch word
      slot.used = true;
      maps->slotToArticulation[s] = static_cast<std::int32_t>(bank.articulations.size());
      const int naturalKey = drumNaturalKeyBase + static_cast<int>(s);
      if (!appendRow(slot, "Drum " + std::to_string(s), /*naturalKey=*/naturalKey)) {
        maps->slotToArticulation[s] = -1;
      } else {
        // THE DRUM'S IDENTITY ON THE ROW (user report 2026-11-15: "drums no longer play (they play as sawtooth
        // notes)"). The hub playback path reads only the PLAN, so a percussion hit can only reach its own drum if the
        // BANK says which row answers it. `percussionIndex` is the kit slot; `drumUnityKey` is the key the decoder's
        // `Percussion` event carries (`percussionKeyBase + slot`, snes_auto_bank's own base) - the identity the
        // projection matches a hit on. Nothing in the Player's live path reads `drumUnityKey`, so the bridge's
        // program->row law is untouched.
        bank.articulations.back().percussionIndex = static_cast<std::int16_t>(s);
        bank.articulations.back().drumUnityKey = naturalKey;
      }
      if (fatal) return nullptr;
    }
  } else {
    for (std::size_t s = 0; s < song.slotToArticulation.size(); ++s) {
      const int byte = percussionByteBase + static_cast<int>(s);
      const int logical = byte < static_cast<int>(song.logicalForByte.size())
                              ? song.logicalForByte[static_cast<std::size_t>(byte)]
                              : -1;
      if (logical < 0 || logical >= static_cast<int>(song.instruments.size())) continue;
      maps->slotToArticulation[s] = static_cast<std::int32_t>(bank.articulations.size());
      // THE DRIVER'S OWN PERCUSSION PITCH CLASS (2026-10-25 follow-up): the percussion path sets
      // Y=$A4 and computes 0x24 (36) + transposes — NOT 60+slot. Standard's resolver adds the
      // 12-slot BGM base on top (VGMTrans's `0x24 + logical - percussionBase` = 48+slot there;
      // 36+slot for Earlier). Decoder and row must agree or the drum sounds a transposition away
      // from its rate.
      const int drumNaturalKey = drumNaturalKeyBase + static_cast<int>(s);
      if (!appendRow(song.instruments[static_cast<std::size_t>(logical)],
                     "Drum " + std::to_string(s), /*naturalKey=*/drumNaturalKey)) {
        maps->slotToArticulation[s] = -1;
      } else {
        // The row's drum identity - see the 6-byte-record branch above for why the hub path needs it.
        bank.articulations.back().percussionIndex = static_cast<std::int16_t>(s);
        bank.articulations.back().drumUnityKey = drumNaturalKey;
      }
      if (fatal) return nullptr;
    }
  }

  bank.sampleSize = static_cast<std::uint32_t>(bank.samples.size());
  // THE BANK'S OWN PROGRAM MAP, AND IT IS KEYED BY THE SOURCE BYTE (the same member the Lufia builder fills).
  // THE OFF-BY-THE-BGM-BASE DEFECT this fixes, measured on the hardware 2026-11-14: Quintet's `$E0` handler
  // resolves a program byte through `logical = byte + [$11FF]` (ActRaiser 1: base 12, docs/132 §2.4), and the
  // instrument table is indexed by that LOGICAL. A Mesen capture of 1/02 Sky Palast shows every voice playing
  // SRCN $0C with ADSR $FF/$E0 - table entry 12, which is `0C FF E0 B8 03 00`. Our bank rows were built in
  // LOGICAL order and the projection resolved the raw byte as a row ordinal, so program 0 selected row 0
  // (SRCN $00, a different sample and a pitch word of $03D2 instead of $0300): the user's "samples are all
  // wrong, just like Lufia". `art.logicalForByte` is the decode's own byte->logical resolver, so the map below
  // is the driver's own two-step lookup, not a second guess.
  bank.programMap.assign(0x80, -1);
  for (int byte = 0; byte < 0x80; ++byte) {
    // A PERCUSSION STATUS BYTE IS A DRUM KEY, NOT A PROGRAM: its rows come from `slotToArticulation`.
    const bool percussionByte =
        byte >= song.probe.percussionStatusMin && byte <= song.probe.percussionStatusMax;
    if (percussionByte) continue;
    const int logical = byte < static_cast<int>(song.logicalForByte.size())
                            ? static_cast<int>(song.logicalForByte[static_cast<std::size_t>(byte)])
                            : -1;
    if (logical >= 0 && logical < 0x80 &&
        static_cast<std::size_t>(logical) < maps->programMap.size()) {
      bank.programMap[static_cast<std::size_t>(byte)] = maps->programMap[static_cast<std::size_t>(logical)];
    }
  }
  bank.programMapIsSourceDialect = true;
  bank.percussionFirstRow = melodicRows;
  bank.percussionRows = bank.articulations.size() - melodicRows;

  if (bank.articulations.empty()) {
    if (detail != nullptr) {
      *detail = "N-SPC bank: none of the song's instrument slots decoded to a playable sample "
                "(DIR page $" + std::to_string(dirPage) + ")";
    }
    return nullptr;
  }
  if (detail != nullptr) {
    *detail = "N-SPC bank (" + std::string(snes::ninSpcProfileName(song.probe.profile)) +
              "): " + std::to_string(melodicRows) + " melodic row(s) + " +
              std::to_string(bank.percussionRows) + " drum row(s); " +
              std::to_string(tunedRows) + " tuned from the instrument table's pitch bytes; " +
              std::to_string(gainModeRows) + " GAIN-mode slot(s) modelled from the S-DSP GAIN register; " +
              std::to_string(skipped) + " slot(s) skipped (no usable DIR entry); " +
              std::to_string(bank.samples.size()) + " bytes of SPU-ADPCM";
  }
  return std::make_shared<const AkaoBank>(std::move(bank));
}

// ---- THE SUZUKI BANK (docs/134 sections 4 and 7) --------------------------------------------------
//
// Cloned from `buildNinSpcBankForImport` above — same DIR walk, same BRR/END refusal, same
// transcode pipeline, same "the maps are the rows the bank ACTUALLY appended" contract — with
// the Suzuki row laws swapped in: the probe's SRCN/volume/ADSR/tuning tables, unity 69 -
// coarse with fine@+0 (VGMTrans `SuzukiSnesInstr.cpp:263-269`), and the drum-kit formula from
// `initializePercussionRegion`.

std::shared_ptr<const AkaoBank> buildSuzukiSpcBankForImport(
    std::span<const std::uint8_t> spc, const akseq::codec::snes::SuzukiSong& song,
    std::string* detail) {
  return buildSuzukiSpcBankForImport(spc, song, nullptr, detail);
}

std::shared_ptr<const AkaoBank> buildSuzukiSpcBankForImport(std::span<const std::uint8_t> spc,
                                                            const akseq::codec::snes::SuzukiSong& song,
                                                            SuzukiBankMaps* mapsOut,
                                                            std::string* detail) {
  namespace snes = akseq::codec::snes;
  const auto parsed = snes::SpcSnapshot::fromBytes(spc);
  if (!parsed.ok()) {
    if (detail != nullptr) *detail = "Suzuki bank: not a usable .spc (" + parsed.error.detail + ")";
    return nullptr;
  }
  const std::span<const std::uint8_t> aram = parsed.value.aram();
  const std::uint32_t dirPage = song.probe.dirPage;
  if (dirPage == 0) {
    if (detail != nullptr) *detail = "Suzuki bank: the loader's DIR page is zero";
    return nullptr;
  }

  // The DIR walk and the BRR/END refusal: cloned from the N-SPC builder (one-shots carry
  // loop == start; the honest byte bound is the next higher DIR start).
  std::vector<std::uint32_t> dirStarts;
  for (int slot = 0; slot < 0x40; ++slot) {
    const std::uint32_t at = dirPage + 4u * slot;
    if (at + 4 > aram.size()) break;
    const std::uint32_t s = aram[at] | (aram[at + 1] << 8);
    if (s >= 0x0100 && s < aram.size()) dirStarts.push_back(s);
  }
  std::sort(dirStarts.begin(), dirStarts.end());
  dirStarts.erase(std::unique(dirStarts.begin(), dirStarts.end()), dirStarts.end());

  auto dirEntry = [&](std::uint8_t srcn, std::uint32_t* start, std::uint32_t* loop,
                      std::uint32_t* bound) -> bool {
    const std::uint32_t at = dirPage + 4u * srcn;
    if (at + 4 > aram.size()) return false;
    const std::uint32_t s = aram[at] | (aram[at + 1] << 8);
    const std::uint32_t l = aram[at + 2] | (aram[at + 3] << 8);
    if (s < 0x0100 || l > aram.size()) return false;
    if (l > s && (l - s) % 9 != 0) return false;
    *start = s;
    *loop = l;
    *bound = static_cast<std::uint32_t>(aram.size());
    const auto above = std::upper_bound(dirStarts.begin(), dirStarts.end(), s);
    if (above != dirStarts.end()) *bound = *above;
    return true;
  };

  AkaoBank bank;
  bank.spuDest = 0x1000;
  std::uint32_t cursor = bank.spuDest;
  std::size_t tunedRows = 0;
  std::size_t gainModeRows = 0;
  std::size_t skipped = 0;
  bool fatal = false;

  SuzukiBankMaps mapsStorage;
  SuzukiBankMaps* maps = mapsOut != nullptr ? mapsOut : &mapsStorage;
  maps->programMap.assign(0x80, -1);
  maps->kitRow.assign(128, -1);
  maps->kitKey.assign(128, -1);
  maps->kitVolume.assign(128, -1);
  maps->kitPan.assign(128, -1);
  maps->programVolume.assign(0x80, -1);

  // One row's inputs. `rootKey`/`fineCents` come from the TABLE LAW (melodic: 69 - coarse,
  // fine/256 * 100 cents; kit: the VGMTrans drum formula), then the transcode's stored-rate
  // shift is applied on top exactly as the N-SPC builder applies it.
  struct RowSpec {
    std::uint8_t srcn = 0;
    std::uint8_t adsr1 = 0;
    std::uint8_t adsr2 = 0;
    int rootKey = 72;
    int fineCents = 0;
    std::string name;
    int percussionIndex = -1;      // kit note index; -1 for melodic
    std::int16_t percussionPan = -1;
    int volume = 127;
  };

  auto appendRow = [&](const RowSpec& row) -> bool {
    std::uint32_t start = 0;
    std::uint32_t loop = 0;
    std::uint32_t bound = 0;
    if (!dirEntry(row.srcn, &start, &loop, &bound) || bound <= start) {
      ++skipped;
      return false;
    }
    const std::span<const std::uint8_t> brr = aram.subspan(start, bound - start);
    BrrStream decoded = decodeBrr(brr);
    if (!decoded.ended && start < aram.size()) {
      decoded = decodeBrr(aram.subspan(start));
    }
    if (!decoded.ended || decoded.pcm.size() < kAutoMinPcmSamples) {
      ++skipped;
      return false;
    }
    const bool isLooped = decoded.looped;
    const std::size_t sourceLoop =
        !isLooped ? decoded.pcm.size()
                  : (loop > start ? (loop - start) / 9u * 16u : 0u);
    const SnesTranscodedSample transcoded =
        transcodeSnesBrrSample(decoded, isLooped, sourceLoop, /*keepLoopStart=*/true);
    if (transcoded.status == SnesTranscodeStatus::fatal) {
      if (detail != nullptr) *detail = "Suzuki bank: " + transcoded.error;
      fatal = true;
      return false;
    }
    if (transcoded.status == SnesTranscodeStatus::unusable) {
      ++skipped;
      return false;
    }
    AkaoArticulation art;
    art.spuStart = cursor;
    art.spuLoop =
        transcoded.looped
            ? cursor + static_cast<std::uint32_t>(transcoded.loopBlock) * 16u
            : cursor;
    // THE FULL SOURCE STREAM, NOT THE LOOP OFFSET — the same fix the N-SPC row above carries: an
    // interior loop stored only its attack region here, under-reporting the ARAM meter and truncating
    // any future transplant's payload. The loop START stays in `sourceBrrLoop` below.
    art.sourceBrrBytes = static_cast<std::uint32_t>(decoded.blocks) * 9u;
    art.sourceBrrOffset = 0x100u + start;
    art.sourceBrrLoop = loop > start ? loop - start : 0u;
    art.storedRateHz = static_cast<std::uint32_t>(std::lround(transcoded.storedRateHz));
    // THE DIR-SLOT JOIN (the N-SPC builder's comment above carries the defect story): Suzuki rows also
    // append in PROGRAM order with skips, so the engine's legacy-ordinal fallback sounded the wrong DIR
    // entry - the user's "samples are all wrong, just like Lufia" covers this family too.
    art.sourceDirSlot = static_cast<std::uint16_t>(row.srcn);
    if ((row.adsr1 & 0x80) != 0) {
      setSnesArticulationEnvelope(art, row.adsr1, row.adsr2, 0);
    } else {
      // ADSR1's mode bit is clear, so the second byte is the GAIN register (the N-SPC builder's
      // law; shared through the helper so the two families cannot drift apart — including the
      // direct-level vs decrease-mode bit, which the old code had inverted).
      setSnesArticulationEnvelope(art, 0, 0, row.adsr2);
      ++gainModeRows;
    }
    art.adsr = adsrFromFields(art.adsrFields.data());
    const RateTuningShift shift = rateTuningShift(transcoded.storedRateHz);
    art.unityKey = row.rootKey - shift.semitones;
    art.fineTuneCents = row.fineCents + shift.cents + transcoded.loopPitchCorrectionCents;
    art.loopPitchCorrectionCents = transcoded.loopPitchCorrectionCents;
    art.percussionIndex = static_cast<std::int16_t>(row.percussionIndex);
    art.percussionPan = row.percussionPan;
    art.sourceVolume = static_cast<std::uint8_t>(std::clamp(row.volume, 0, 127));
    ++tunedRows;
    // THE INSTRUMENT THIS ROW IS (docs/150, the same fix as the N-SPC builder above): this bank's
    // `programMap` is the BRIDGE's (the emitted `0xA1` operand is a ROW INDEX and the struct lives outside
    // the bank on purpose), so `AkaoBank::programMap` is empty and the pane had nothing to list. The
    // percussion flag and pan are the kit entry's own, the same bytes the articulation carries; the kit key
    // is the bridge's own `60 + noteIndex` law (suzuki_to_akao.cpp), so the region states the note the piece
    // actually answers rather than claiming the whole keyboard.
    appendSingleSampleInstrument(bank, row.name, /*drum=*/row.percussionIndex >= 0,
                                 row.percussionPan >= 0 ? row.percussionPan : 64,
                                 row.percussionIndex >= 0 ? 60 + row.percussionIndex : -1);
    bank.articulations.push_back(art);
    // THE SAME FRAMES, AS PCM (docs/227's native rows; docs/233 §233.9 for why an export must not decode the PSX
    // transcoding when the source frames are right here). The BRR decode IS the source domain — 32000 Hz, its own
    // loop points in frames — so a PCM target (the IT writer) sounds the wave itself and skips a lossy generation.
    {
      bank.sourcePcm.resize(bank.articulations.size());
      AkaoBank::SourcePcm& native = bank.sourcePcm.back();
      native = {};
      native.pcm = decoded.pcm;
      native.looped = isLooped && static_cast<std::size_t>(sourceLoop) < native.pcm.size();
      native.loopStart = native.looped ? static_cast<std::uint32_t>(sourceLoop) : 0;
      native.loopEnd = native.looped ? static_cast<std::uint32_t>(native.pcm.size()) : 0;
      native.sampleRate = 32000;
      native.rootKey = row.rootKey;
      native.tuneCents = row.fineCents;
    }
    bank.articulationNames.push_back(row.name);
    bank.samples.insert(bank.samples.end(), transcoded.blocks.begin(), transcoded.blocks.end());
    cursor += static_cast<std::uint32_t>(transcoded.blocks.size());
    return true;
  };

  // ---- the melodic rows, program 0..0x7F in order ---------------------------------------------------
  std::size_t melodicRows = 0;
  std::size_t validPrograms = 0;
  for (int program = 0; program < 0x80; ++program) {
    const auto& inst = song.instruments[static_cast<std::size_t>(program)];
    if (!inst.valid) continue;
    ++validPrograms;
    maps->programMap[static_cast<std::size_t>(program)] =
        static_cast<std::int32_t>(bank.articulations.size());
    // THE VOLUME-TABLE BYTE the driver loads with this program (its $DE handler fetches
    // volume/ADSR/tuning for the new program; the DSP write multiplies instrument * track
    // volume). Carried for the bridge's expression law.
    maps->programVolume[static_cast<std::size_t>(program)] = inst.volume;
    RowSpec row;
    row.srcn = inst.srcn;
    row.adsr1 = inst.adsr1;
    row.adsr2 = inst.adsr2;
    row.rootKey = 69 - static_cast<int>(inst.coarse);
    row.fineCents = static_cast<int>(std::lround(inst.fine * 100.0 / 256.0));
    row.name = "Instrument " + std::to_string(program);
    row.volume = inst.volume > 0 ? std::clamp<int>(inst.volume, 0, 127) : 127;
    if (appendRow(row)) {
      ++melodicRows;
    } else {
      maps->programMap[static_cast<std::size_t>(program)] = -1;
    }
    if (fatal) return nullptr;
  }

  // ---- the kit entries REUSE the program's melodic row (the measured law) ---------------------------
  //
  // The driver's percussion handler (SD3 $0FA9 / SMRPG $0FE9) applies the runtime kit entry's
  // four bytes per hit: the PROGRAM (running the same instrument-table reload as $DE), the
  // PITCH KEY the drum sounds at, the VOLUME, and the PAN (0..255, $80 center) which replaces
  // the track's pan. The sample, envelope and tuning that sound are the program's own —
  // exactly what the melodic row above already carries — so a kit entry needs no row of its
  // own; it maps onto `programMap[program]` and its key/volume/pan travel to the bridge
  // through the maps below. The old VGMTrans drum formula (5-byte header entries,
  // `unity = (69 - coarse + 60) - entryUnityKey + noteIndex`, pan only below $80) misread all
  // four fields: the runtime entry is 4 bytes, its "unityKey" byte is the note's pitch key,
  // and the pan spans the full 0..255 range with $80 = center (SMRPG kits carry $FA/$FF/$DA).
  std::size_t kitRows = 0;
  for (const snes::SuzukiKitEntry& entry : song.drumKit) {
    const int noteIndex = entry.noteIndex;
    if (noteIndex >= 128) continue;  // the parse only yields bytes < 0x80
    auto invalid = [&]() { maps->kitRow[static_cast<std::size_t>(noteIndex)] = -1; ++skipped; };
    if (entry.baseInstr >= 0x80) {
      invalid();
      continue;
    }
    const std::int32_t row = maps->programMap[static_cast<std::size_t>(entry.baseInstr)];
    if (row < 0) {
      // The program's sample never decoded to a playable row; the drum has nothing to sound.
      invalid();
      continue;
    }
    maps->kitRow[static_cast<std::size_t>(noteIndex)] = row;
    maps->kitKey[static_cast<std::size_t>(noteIndex)] = entry.unityKey;
    maps->kitVolume[static_cast<std::size_t>(noteIndex)] = entry.volume;
    maps->kitPan[static_cast<std::size_t>(noteIndex)] = entry.pan >> 1;
    ++kitRows;
  }

  // ---- THE DRUM ROWS THE HUB ENGINE NEEDS (user report 2026-11-15) ---------------------------------
  //
  // "drums no longer play (they play as sawtooth notes)". The kit map above is enough for the BRIDGE, which
  // emits a `0xA1` naming the program's melodic ROW before every hit - but the hub playback path reads only the
  // PLAN, and the plan can only name what the BANK carries. With no percussion row the plan's percussion notes
  // resolved to the track's melodic instrument, so every drum was played as that sample transposed by the drum
  // key: a pitched, buzzy tone instead of a drum.
  //
  // So each kit entry APPENDS AN ALIAS ROW over the same sample bytes (`spuStart`/`spuLoop`/`sourceBrr*` are
  // copied, nothing is duplicated in ARAM or in the sample list) carrying the identity the engine's drum path
  // reads:
  //   * `percussionIndex` = the kit note index (a hub Drum instrument and its drum record, and the key
  //     the projection matches a hit on: the decoder's `key = 60 + noteIndex` law);
  //   * `percussionPan` = the entry's pan, which the driver applies per hit over the track's;
  //   * `drumUnityKey` = the key the sequence sends for this drum;
  //   * `fineTuneCents` absorbs THE KIT ENTRY'S PITCH KEY, because the S-DSP engine sounds a percussion note at
  //     the sample's own root key (a drum key selects a drum, it does not transpose it): the transposition the
  //     driver applies (`entry.unityKey - the program row's own unity key`) therefore has to ride the row.
  // No `programMap` entry is written, so the bridge's and the Player's program->row law is untouched.
  std::size_t drumRows = 0;
  for (const snes::SuzukiKitEntry& entry : song.drumKit) {
    const int noteIndex = entry.noteIndex;
    if (noteIndex < 0 || noteIndex >= 128) continue;
    const std::size_t kit = static_cast<std::size_t>(noteIndex);
    if (kit >= maps->kitRow.size()) continue;
    const std::int32_t source = maps->kitRow[kit];
    if (source < 0 || static_cast<std::size_t>(source) >= bank.articulations.size()) continue;
    AkaoArticulation art = bank.articulations[static_cast<std::size_t>(source)];
    art.percussionIndex = static_cast<std::int16_t>(noteIndex);
    art.percussionPan = static_cast<std::int16_t>((entry.pan >> 1) & 0x7F);
    art.sourceVolume = static_cast<std::uint8_t>(std::clamp<int>(entry.volume, 0, 127));
    art.drumUnityKey = 60 + noteIndex;
    // Encode the kit entry's sounding pitch into `unityKey` relative to `60 + noteIndex` (matching CT's
    // formula at `appendCtPercussionRows`), rather than adding into `fineTuneCents`:
    //   1) `art.unityKey` on `source` carries `rateTuningShift(storedRate)` which `source_byte_projection`
    //      unfolds out of `unityKey`; folding `(entry.unityKey - art.unityKey)` into `fineTuneCents` missed
    //      that unfolded semitone offset on 28/56 kHz rows;
    //   2) the hub engine computes `(note.pitch - sample.rootKey) + tuneCents` uniformly for single-region
    //      SNES drum rows (`(60 + noteIndex) - (sourceUnfolded + 60 + noteIndex - entry.unityKey) = entry.unityKey - sourceUnfolded`).
    art.unityKey = art.unityKey + (60 + noteIndex) - entry.unityKey;
    const std::string sourceName = bank.nameForArticulation(static_cast<std::size_t>(source));
    const std::string drumName =
        "Drum " + std::to_string(noteIndex) + (sourceName.empty() ? "" : ": " + sourceName);
    appendSingleSampleInstrument(bank, drumName, /*drum=*/true,
                                 art.percussionPan >= 0 ? art.percussionPan : 64,
                                 art.drumUnityKey);
    bank.articulationNames.push_back(drumName);
    bank.articulations.push_back(art);
    ++drumRows;
  }

  // ---- THE RESIDENT SFX SHAPE (docs/133/134 Effects tab): no song tables, only the boot DIR --------
  //
  // A synthesised sound-effect image (buildSnescartSfxSpcFromRom) carries the boot DIR + samples that
  // the streams' program ops index DIRECTLY — program == slot, the same convention the SD2/V3 slot
  // bank documents — and none of the instrument/kit tables a music snapshot decodes, so every program
  // is invalid and the kit is empty. Answering "no bank" leaves the effect's preview silent (measured:
  // sd3/smrpg effect 1 opened but reported zero playable rows), so walk the DIR itself: one melodic row
  // per decodable slot, named by slot, program == slot, the family default envelope $FF/$E0 (per-program
  // envelopes are runtime state the image cannot carry — the SD2 slot bank's own rule).
  std::size_t residentSfxRows = 0;
  if (bank.articulations.empty() && validPrograms == 0 && song.drumKit.empty()) {
    for (int slot = 0; slot < 0x40; ++slot) {
      RowSpec row;
      row.srcn = static_cast<std::uint8_t>(slot);
      row.adsr1 = 0xFF;
      row.adsr2 = 0xE0;
      row.name = "SFX slot " + std::to_string(slot);
      maps->programMap[static_cast<std::size_t>(slot)] =
          static_cast<std::int32_t>(bank.articulations.size());
      if (appendRow(row)) {
        ++melodicRows;
        ++residentSfxRows;
      } else {
        maps->programMap[static_cast<std::size_t>(slot)] = -1;
      }
      if (fatal) return nullptr;
    }
  }

  bank.sampleSize = static_cast<std::uint32_t>(bank.samples.size());
  // THE BANK'S OWN PROGRAM MAP (see the N-SPC builder's note): Suzuki program numbers are the game's
  // instrument/SRCN values, not row ordinals, so without this map `articulationForProgram` answered
  // `program % rows` and every note sounded the wrong row (docs/198 §6b, SMRPG/SD3 "all the samples wrong").
  bank.programMap = maps->programMap;
  bank.programMapIsSourceDialect = true;
  bank.percussionFirstRow = melodicRows;
  bank.percussionRows = bank.articulations.size() - melodicRows;

  if (bank.articulations.empty()) {
    if (detail != nullptr) {
      *detail = "Suzuki bank: none of the song's instrument programs or kit entries decoded to "
                "a playable sample (DIR page $" + std::to_string(dirPage) + ")";
    }
    return nullptr;
  }
  if (detail != nullptr) {
    *detail = "Suzuki bank (" + std::string(snes::suzukiVersionName(song.version)) + "): " +
              std::to_string(melodicRows) + " melodic row(s) of " +
              std::to_string(validPrograms) + " valid program(s); " + std::to_string(kitRows) +
              " kit entr(ies) mapped onto their programs' rows (the zero-page [program, key, "
              "volume, pan] table; every field applied by the bridge); " + std::to_string(drumRows) +
              " drum alias row(s) for the hub engine (the same sample bytes; the kit's key, pan and pitch "
              "key carried on the row); " +
              std::to_string(tunedRows) +
              " tuned from the table's fine/coarse bytes; " + std::to_string(gainModeRows) +
              " GAIN-mode row(s) keep the measured GAIN mapping; " + std::to_string(skipped) +
              " row(s) skipped (no usable DIR entry / table refusal); " +
              std::to_string(bank.samples.size()) + " bytes of SPU-ADPCM" +
              (residentSfxRows > 0
                   ? "; resident SFX slot bank: " + std::to_string(residentSfxRows) +
                         " row(s) walked straight from the boot DIR (program == slot; the image "
                         "carries no song tables)"
                   : "");
  }
  return std::make_shared<const AkaoBank>(std::move(bank));
}

std::shared_ptr<const AkaoBank> buildLufiaSpcBankForImport(
    std::span<const std::uint8_t> spc, const akseq::codec::snes::LufiaSong& song,
    LufiaBankMaps* mapsOut, std::string* detail) {
  namespace snes = akseq::codec::snes;
  const auto parsed = snes::SpcSnapshot::fromBytes(spc);
  if (!parsed.ok()) {
    if (detail != nullptr) *detail = "Lufia bank: not a usable .spc (" + parsed.error.detail + ")";
    return nullptr;
  }
  const std::span<const std::uint8_t> aram = parsed.value.aram();
  const std::uint32_t dirPage = song.probe.dirPage;
  if (dirPage == 0) {
    if (detail != nullptr) *detail = "Lufia bank: DIR page is zero";
    return nullptr;
  }

  std::vector<std::uint32_t> dirStarts;
  for (int slot = 0; slot < 0x40; ++slot) {
    const std::uint32_t at = dirPage + 4u * slot;
    if (at + 4 > aram.size()) break;
    const std::uint32_t s = aram[at] | (aram[at + 1] << 8);
    if (s >= 0x0100 && s < aram.size()) dirStarts.push_back(s);
  }
  std::sort(dirStarts.begin(), dirStarts.end());
  dirStarts.erase(std::unique(dirStarts.begin(), dirStarts.end()), dirStarts.end());

  auto dirEntry = [&](std::uint8_t srcn, std::uint32_t* start, std::uint32_t* loop,
                      std::uint32_t* bound) -> bool {
    const std::uint32_t at = dirPage + 4u * srcn;
    if (at + 4 > aram.size()) return false;
    const std::uint32_t s = aram[at] | (aram[at + 1] << 8);
    const std::uint32_t l = aram[at + 2] | (aram[at + 3] << 8);
    if (s < 0x0100 || l > aram.size()) return false;
    if (l > s && (l - s) % 9 != 0) return false;
    *start = s;
    *loop = l;
    *bound = static_cast<std::uint32_t>(aram.size());
    const auto above = std::upper_bound(dirStarts.begin(), dirStarts.end(), s);
    if (above != dirStarts.end()) *bound = *above;
    return true;
  };

  AkaoBank bank;
  bank.spuDest = 0x1000;
  std::uint32_t cursor = bank.spuDest;
  LufiaBankMaps mapsStorage;
  LufiaBankMaps* maps = mapsOut != nullptr ? mapsOut : &mapsStorage;
  maps->programMap.assign(song.instruments.size(), -1);
  maps->percRow.assign(song.percussion.size(), -1);
  std::size_t skipped = 0;

  auto appendLufiaRow = [&](const snes::LufiaSong::Instrument& ins, double ratioAtKey,
                            int referenceKey, const std::string& name, bool drum,
                            int percIndex, int percPan) -> std::int32_t {
    std::uint32_t start = 0, loop = 0, bound = 0;
    if (!dirEntry(ins.srcn, &start, &loop, &bound) || bound <= start) {
      ++skipped;
      return -1;
    }
    const BrrStream decoded = decodeBrr(aram.subspan(start));
    if (!decoded.ended || decoded.pcm.size() < kAutoMinPcmSamples) {
      ++skipped;
      return -1;
    }
    const bool isLooped = decoded.looped;
    const std::size_t sourceLoop =
        !isLooped ? decoded.pcm.size() : (loop > start ? (loop - start) / 9u * 16u : 0u);
    const SnesTranscodedSample transcoded =
        transcodeSnesBrrSample(decoded, isLooped, sourceLoop, /*keepLoopStart=*/true);
    if (transcoded.status != SnesTranscodeStatus::ok) {
      ++skipped;
      return -1;
    }
    AkaoArticulation art;
    art.spuStart = cursor;
    art.spuLoop = transcoded.looped
                      ? cursor + static_cast<std::uint32_t>(transcoded.loopBlock) * 16u
                      : cursor;
    art.sourceBrrBytes = static_cast<std::uint32_t>(decoded.blocks) * 9u;
    art.sourceBrrOffset = 0x100u + start;
    art.sourceBrrLoop = loop > start ? loop - start : 0u;
    // THE DIR-SLOT JOIN (docs/189 P4/P5): the native S-DSP engine's material is DIR ENTRIES while the hub's sample ids are
    // BANK ROW ORDERS. Without this field every Lufia row fell back to its own ordinal as a DIR slot - a wrong sample (or
    // none) for most rows, because Lufia's rows are built in program/percussion order, not SRCN order. The user's "Lufia
    // is not importing or playing correctly" report (2026-11-15) is this join being absent.
    art.sourceDirSlot = static_cast<std::uint16_t>(ins.srcn);
    art.storedRateHz = static_cast<std::uint32_t>(std::lround(transcoded.storedRateHz));
    if ((ins.adsr1 & 0x80) != 0) {
      art.adsrFields = akaoSnesEnvelopeFor(ins.adsr1, ins.adsr2);
      art.driverAdsr1 = ins.adsr1;
      art.driverAdsr2 = ins.adsr2;
    } else {
      art.adsrFields = akaoSnesEnvelopeFor(0x8F, 0xE0);
      art.driverAdsr1 = 0x8F;
      art.driverAdsr2 = 0xE0;
    }
    art.adsr = adsrFromFields(art.adsrFields.data());
    const double lufiaSt = (ratioAtKey > 0.0) ? (12.0 * std::log2(ratioAtKey)) : 0.0;
    // THE DRIVER-NATIVE PITCH FACTS (the header's comment on driverPitchSemitones): the engine-law hub
    // projection needs the UNFOLDED register law, which is exactly `lufiaSt` at `referenceKey` here.
    art.driverPitchSemitones = lufiaSt;
    art.driverReferenceKey = static_cast<std::int16_t>(referenceKey);
    const double totalSt = 12.0 * std::log2(transcoded.storedRateHz / 44100.0) + lufiaSt;
    const int totalInt = static_cast<int>(std::lround(totalSt));
    const int totalCents =
        static_cast<int>(std::lround((totalSt - static_cast<double>(totalInt)) * 100.0));
    art.unityKey = std::clamp(referenceKey - totalInt, 0, 127);
    art.fineTuneCents = totalCents + transcoded.loopPitchCorrectionCents;
    art.loopPitchCorrectionCents = transcoded.loopPitchCorrectionCents;
    art.percussionIndex = static_cast<std::int16_t>(percIndex);
    art.percussionPan = static_cast<std::int16_t>(percPan);
    // THE KIT PIECE'S TRIGGER KEY. A Lufia percussion row is reached from ONE note byte (the kit table's
    // entry, $1F62/$3C10), and the hub's drum record needs that key to say WHICH piece the row is - the
    // projection's `HubDrumRecord::key` falls back to 60 for a row that names none, so every Lufia drum
    // claimed to be key 60 (measured 2026-11-15: all 11 of Journey's End's kit rows reported key 60 while
    // their real keys are 49/55/38/40/52/48/45/41/42/46/36). `drumUnityKey` is that key for a melodic
    // builder; for a kit row it is the row's language, and `appendSingleSampleInstrument` above already
    // wrote the same key into the row's single-key region.
    art.drumUnityKey = drum ? static_cast<std::int16_t>(referenceKey) : std::int16_t{-1};

    const std::int32_t rowIdx = static_cast<std::int32_t>(bank.articulations.size());
    appendSingleSampleInstrument(bank, name, drum, percPan >= 0 ? percPan : 64,
                                 drum ? referenceKey : -1);
    bank.articulations.push_back(art);
    bank.articulationNames.push_back(name);
    bank.samples.insert(bank.samples.end(), transcoded.blocks.begin(), transcoded.blocks.end());
    cursor += static_cast<std::uint32_t>(transcoded.blocks.size());
    return rowIdx;
  };

  // THE $F7 SECOND OPERAND IS UNRESOLVED ON BOTH VERSIONS (measured 2026-11-14; the decoder's case 0xF7
  // comment carries the L1 evidence): the program is the FIRST operand and the command does not advance the
  // note grid. The second byte is NOT a DIR slot this bank can honour on L1 (the candidate slot 17 decodes
  // to a near-silent micro-sample the hardware audibly plays through), and an L2 slot join (113's
  // `F7 00 12` -> DIR 18 etc.) moved neither the ~6 dB loudness gap nor the pitch windows - measured and
  // reverted. The row's sample stays the table's own `srcn` (== program index), which the corpus A/B proved
  // the pitch against.
  for (std::size_t prog = 0; prog < song.instruments.size(); ++prog) {
    const auto& ins = song.instruments[prog];
    if (!ins.valid) continue;
    // Lufia 1/2 pitch law ($1D9D/$41C5): VxPITCH(60) = (0x217D >> 3) * (tuneInt + tuneFrac / 256).
    const double mult =
        static_cast<double>(ins.tuneInt) + static_cast<double>(ins.tuneFrac) / 256.0;
    const double ratio60 = (8573.0 / 8.0 / 4096.0) * (mult > 0.0 ? mult : 1.0);
    maps->programMap[prog] = appendLufiaRow(
        ins, ratio60, 60, "Instrument " + std::to_string(prog), false, -1, -1);
  }

  for (std::size_t k = 0; k < song.percussion.size(); ++k) {
    const auto& p = song.percussion[k];
    if (!p.valid || p.prog >= song.instruments.size()) continue;
    const auto& ins = song.instruments[p.prog];
    const double percRatio =
        static_cast<double>(p.pitch > 0 ? p.pitch : 0x1000) / 4096.0;
    maps->percRow[k] = appendLufiaRow(
        ins, percRatio, static_cast<int>(p.note),
        "Percussion " + std::to_string(k) + " (note " + std::to_string(p.note) + ")",
        true, static_cast<int>(k), static_cast<int>(p.pan));
  }

  if (bank.articulations.empty()) {
    if (detail != nullptr) {
      *detail = "Lufia bank: no playable BRR samples decoded (DIR $" + std::to_string(dirPage) + ")";
    }
    return nullptr;
  }
  // THE BANK'S OWN PROGRAM MAP, mirrored from the bridge's: `articulationForProgram` (the hub projection's
  // fallback and the interface's program naming) reads THIS member, which the Lufia builder never filled -
  // the fallback `program % articulations` only agreed while rows are one-per-program in order.
  bank.programMap = maps->programMap;
  bank.programMapIsSourceDialect = true;
  if (detail != nullptr) {
    *detail = "Lufia bank (" + std::string(snes::lufiaVersionName(song.version)) + "): " +
              std::to_string(bank.articulations.size()) + " row(s), " + std::to_string(skipped) +
              " skipped, " + std::to_string(bank.samples.size()) + " bytes SPU-ADPCM";
  }
  return std::make_shared<const AkaoBank>(std::move(bank));
}

// ---------------------------------------------------------------------------
// MEGA MAN X2 (docs/237): the shared instrument table ($39C8) -> articulations.
// ---------------------------------------------------------------------------
std::shared_ptr<const AkaoBank> buildMmx2SpcBankForImport(
    std::span<const std::uint8_t> spc, const codec::snes::Mmx2Song& song,
    std::vector<std::int32_t>* programMapOut, std::string* detail) {
  namespace snes = akseq::codec::snes;
  const auto parsed = snes::SpcSnapshot::fromBytes(spc);
  if (!parsed.ok()) {
    if (detail != nullptr) *detail = "MMX2 bank: not a usable .spc (" + parsed.error.detail + ")";
    return nullptr;
  }
  const std::span<const std::uint8_t> aram = parsed.value.aram();
  // Mmx2Probe::dirPage is the PAGE ($39); the DIR table lives at page << 8 ($3900) — unlike
  // Lufia's probe, whose dirPage field already carries the full address.
  const std::uint32_t dirPage = static_cast<std::uint32_t>(song.probe.dirPage) << 8;
  if (dirPage == 0) {
    if (detail != nullptr) *detail = "MMX2 bank: DIR page is zero";
    return nullptr;
  }

  std::vector<std::uint32_t> dirStarts;
  for (int slot = 0; slot < 0x40; ++slot) {
    const std::uint32_t at = dirPage + 4u * slot;
    if (at + 4 > aram.size()) break;
    const std::uint32_t s = aram[at] | (aram[at + 1] << 8);
    if (s >= 0x0100 && s < aram.size()) dirStarts.push_back(s);
  }
  std::sort(dirStarts.begin(), dirStarts.end());
  dirStarts.erase(std::unique(dirStarts.begin(), dirStarts.end()), dirStarts.end());

  auto dirEntry = [&](std::uint8_t srcn, std::uint32_t* start, std::uint32_t* loop,
                      std::uint32_t* bound) -> bool {
    const std::uint32_t at = dirPage + 4u * srcn;
    if (at + 4 > aram.size()) return false;
    const std::uint32_t s = aram[at] | (aram[at + 1] << 8);
    const std::uint32_t l = aram[at + 2] | (aram[at + 3] << 8);
    if (s < 0x0100 || l > aram.size()) return false;
    if (l > s && (l - s) % 9 != 0) return false;
    *start = s;
    *loop = l;
    *bound = static_cast<std::uint32_t>(aram.size());
    const auto above = std::upper_bound(dirStarts.begin(), dirStarts.end(), s);
    if (above != dirStarts.end()) *bound = *above;
    return true;
  };

  AkaoBank bank;
  bank.spuDest = 0x1000;
  std::uint32_t cursor = bank.spuDest;
  std::vector<std::int32_t> programMapStorage;
  std::vector<std::int32_t>* programMap =
      programMapOut != nullptr ? programMapOut : &programMapStorage;
  programMap->assign(song.instruments.size(), -1);
  std::size_t skipped = 0;

  for (std::size_t prog = 0; prog < song.instruments.size(); ++prog) {
    const auto& ins = song.instruments[prog];
    if (!ins.valid) continue;
    std::uint32_t start = 0, loop = 0, bound = 0;
    std::string skipReason;
    if (!dirEntry(ins.srcn, &start, &loop, &bound) || bound <= start) {
      ++skipped;
      skipReason = "no DIR entry for srcn " + std::to_string(ins.srcn);
    } else {
    const BrrStream decoded = decodeBrr(aram.subspan(start));
    if (!decoded.ended || decoded.pcm.size() < kAutoMinPcmSamples) {
      ++skipped;
      skipReason = "BRR at $" + std::to_string(start) + " ended=" + (decoded.ended ? "1" : "0") +
                   " pcm=" + std::to_string(decoded.pcm.size());
    } else {
    const bool isLooped = decoded.looped;
    const std::size_t sourceLoop =
        !isLooped ? decoded.pcm.size() : (loop > start ? (loop - start) / 9u * 16u : 0u);
    const SnesTranscodedSample transcoded =
        transcodeSnesBrrSample(decoded, isLooped, sourceLoop, /*keepLoopStart=*/true);
    if (transcoded.status != SnesTranscodeStatus::ok) {
      ++skipped;
      skipReason = "transcode status " + std::to_string(static_cast<int>(transcoded.status));
    } else {

    AkaoArticulation art;
    art.spuStart = cursor;
    art.spuLoop = transcoded.looped
                      ? cursor + static_cast<std::uint32_t>(transcoded.loopBlock) * 16u
                      : cursor;
    art.sourceBrrBytes = static_cast<std::uint32_t>(decoded.blocks) * 9u;
    art.sourceBrrOffset = 0x100u + start;
    art.sourceBrrLoop = loop > start ? loop - start : 0u;
    // THE DIR-SLOT JOIN (docs/189 P4/P5, the Lufia precedent): the native S-DSP engine reads
    // DIR entries; the hub's sample ids are bank rows. MMX2's rows are program-ordered but
    // their SRCNs are not, so the join must be explicit.
    art.sourceDirSlot = static_cast<std::uint16_t>(ins.srcn);
    art.storedRateHz = static_cast<std::uint32_t>(std::lround(transcoded.storedRateHz));
    if ((ins.adsr1 & 0x80) != 0) {
      art.adsrFields = akaoSnesEnvelopeFor(ins.adsr1, ins.adsr2);
      art.driverAdsr1 = ins.adsr1;
      art.driverAdsr2 = ins.adsr2;
      art.driverGain = ins.adsr1 == 0 ? ins.gain : 0;
    } else {
      art.adsrFields = akaoSnesEnvelopeFor(0x8F, 0xE0);
      art.driverAdsr1 = 0x8F;
      art.driverAdsr2 = 0xE0;
    }
    art.adsr = adsrFromFields(art.adsrFields.data());
    // THE PITCH LAW, PINNED TO THE SNAPSHOT'S OWN LIVE DSP REGISTERS (docs/237 §237.10d).
    // The driver writes P(key) = 2^(key/12) * pitchScale / 16. The proof is the captured voice
    // table of "03 Title Screen", where the driver's live key cell ($0130+X) and the row's pitch
    // field are both readable: voice 5 sounds key 63 on the $07A8 row with PITCH $1200, and
    //     2^(63/12) * 1960 / 16 = 4606  vs the captured 4608   (0.008 % — the row's own
    //                                                          interpolation rounding)
    // voice 6 sounds key 35 on the $1E00 row with $0DF0:
    //     2^(35/12) * 7680 / 16 = 3624  vs the captured 3568   (1.5 %)
    // The unity register (4096) therefore sits at rootKey = 192 - 12*log2(pitchScale):
    //     $0400 -> 72, $07A8 -> 59.7, $1E00 -> 27.4
    // This REPLACES both earlier statements: the VGMTrans MMX1 transplant (12*log2(pitch/256 *
    // $10B0/4096) against unity 96) and a mid-round slip of 168 - ... that made every row two
    // octaves low (the owner's "gibberish, it's not a song").
    constexpr double kMmx2PitchReferenceKey = 96.0;
    // Exact unity root constant from $0CE6..$0D85 disassembly:
    //   $0CE6 DEC Y shifts note_int by -1 (+1 semitone to root), and semTab[0] = $085F (2143) vs
    //   $0800 (2048) adds -12*log2(2143/2048) = +0.21500638 semitones.
    static const double kMmx2RootConstant =
        192.0 + 1.0 - 12.0 * std::log2(2143.0 / 2048.0);
    const double rootKeyExact = kMmx2RootConstant - 12.0 * std::log2(static_cast<double>(ins.pitch));
    const double mmx2St = kMmx2PitchReferenceKey - rootKeyExact;
    art.driverPitchSemitones = mmx2St;
    art.driverReferenceKey = kMmx2PitchReferenceKey;
    const double totalSt = 12.0 * std::log2(transcoded.storedRateHz / 44100.0) + mmx2St;
    const int totalInt = static_cast<int>(std::lround(totalSt));
    const int totalCents =
        static_cast<int>(std::lround((totalSt - static_cast<double>(totalInt)) * 100.0));
    art.unityKey = std::clamp(96 - totalInt, 0, 127);
    art.fineTuneCents = totalCents + transcoded.loopPitchCorrectionCents;
    art.loopPitchCorrectionCents = transcoded.loopPitchCorrectionCents;
    // All MMX2 rows follow the linear pitch multiplier + S-DSP 14-bit VxPITCH wraparound
    // (disassembled from $0CE6..$0D84 and verified 78/78 bit-exact across 32 SPCs, including
    // cymbal rows $1210 wrapping $8FB0 -> $0FB0 at key 84 and $CB70 -> $0B70 at key 90).
    art.fixedPitch = false;


    const std::string name = "Instrument " + std::to_string(prog);
    const std::int32_t rowIdx = static_cast<std::int32_t>(bank.articulations.size());
    appendSingleSampleInstrument(bank, name, /*drum=*/false, /*pan=*/64, /*drumKey=*/-1);
    bank.articulations.push_back(art);
    bank.articulationNames.push_back(name);
    bank.samples.insert(bank.samples.end(), transcoded.blocks.begin(), transcoded.blocks.end());
    cursor += static_cast<std::uint32_t>(transcoded.blocks.size());
    (*programMap)[prog] = rowIdx;
    }
    }
    }
    if (!skipReason.empty()) {
      // NAMED SKIPS: an empty bank must say per row why nothing played, not just count.
      if (detail != nullptr) detail->append("; program " + std::to_string(prog) + " skipped: " + skipReason);
    }
  }

  if (bank.articulations.empty()) {
    if (detail != nullptr) {
      *detail = "MMX2 bank: no playable BRR samples decoded (DIR $" + std::to_string(dirPage) + ")" +
                (detail->empty() ? "" : *detail);
    }
    return nullptr;
  }
  bank.programMap = *programMap;
  bank.programMapIsSourceDialect = true;
  if (detail != nullptr) {
    *detail = "MMX2 bank: " + std::to_string(bank.articulations.size()) + " row(s), " +
              std::to_string(skipped) + " skipped, " + std::to_string(bank.samples.size()) +
              " bytes SPU-ADPCM";
  }
  return std::make_shared<const AkaoBank>(std::move(bank));
}

// ---------------------------------------------------------------------------
// KONAMI SNES V1-V6 (docs/252 §252.4): melodic + percussion tables -> articulations.
// ---------------------------------------------------------------------------
std::shared_ptr<const AkaoBank> buildKonamiSnesSpcBankForImport(
    std::span<const std::uint8_t> spc, const codec::snes::KonamiSnesSong& song,
    std::vector<std::int32_t>* programMapOut,
    std::vector<std::int32_t>* percMapOut,
    std::string* detail) {
  namespace snes = akseq::codec::snes;
  const auto parsed = snes::SpcSnapshot::fromBytes(spc);
  if (!parsed.ok()) {
    if (detail != nullptr) *detail = "Konami SNES bank: invalid .spc (" + parsed.error.detail + ")";
    return nullptr;
  }
  const std::span<const std::uint8_t> aram = parsed.value.aram();
  const std::uint32_t dirPage = static_cast<std::uint32_t>(song.probe.dirPage) << 8;
  if (dirPage == 0) {
    if (detail != nullptr) *detail = "Konami SNES bank: DIR page is zero";
    return nullptr;
  }

  AkaoBank bank;
  bank.spuDest = 0x1000;
  std::uint32_t cursor = bank.spuDest;
  std::vector<std::int32_t> progStorage;
  std::vector<std::int32_t>* progMap = programMapOut != nullptr ? programMapOut : &progStorage;
  progMap->assign(song.instruments.size(), -1);
  std::vector<std::int32_t> percStorage;
  std::vector<std::int32_t>* percMap = percMapOut != nullptr ? percMapOut : &percStorage;
  percMap->assign(0x60, -1);

  std::size_t skipped = 0;
  const double pitchFixer = std::log2(4286.0 / 4096.0) * 12.0;  // $10BE vs $1000

  auto addRow = [&](const snes::KonamiSnesSong::Instrument& ins, const std::string& name,
                    bool isDrum, int drumKey) -> std::int32_t {
    if (!ins.valid) return -1;
    const std::uint32_t at = dirPage + 4u * ins.srcn;
    if (at + 4 > aram.size()) {
      ++skipped;
      return -1;
    }
    const std::uint32_t start = aram[at] | (aram[at + 1] << 8);
    const std::uint32_t loop = aram[at + 2] | (aram[at + 3] << 8);
    if (start < 0x0100 || start >= aram.size() || loop > aram.size()) {
      ++skipped;
      return -1;
    }
    if (loop > start && (loop - start) % 9 != 0) {
      ++skipped;
      return -1;
    }
    const BrrStream decoded = decodeBrr(aram.subspan(start));
    if (!decoded.ended || decoded.pcm.size() < kAutoMinPcmSamples) {
      ++skipped;
      return -1;
    }
    const bool isLooped = decoded.looped;
    const std::size_t sourceLoop =
        !isLooped ? decoded.pcm.size() : (loop > start ? (loop - start) / 9u * 16u : 0u);
    const SnesTranscodedSample transcoded =
        transcodeSnesBrrSample(decoded, isLooped, sourceLoop, /*keepLoopStart=*/true);
    if (transcoded.status != SnesTranscodeStatus::ok) {
      ++skipped;
      return -1;
    }

    AkaoArticulation art;
    art.spuStart = cursor;
    art.spuLoop = transcoded.looped
                      ? cursor + static_cast<std::uint32_t>(transcoded.loopBlock) * 16u
                      : cursor;
    art.sourceBrrBytes = static_cast<std::uint32_t>(decoded.blocks) * 9u;
    art.sourceBrrOffset = 0x100u + start;
    art.sourceBrrLoop = loop > start ? loop - start : 0u;
    art.sourceDirSlot = static_cast<std::uint16_t>(ins.srcn);
    art.storedRateHz = static_cast<std::uint32_t>(std::lround(transcoded.storedRateHz));
    if ((ins.adsr1 & 0x80) != 0) {
      art.adsrFields = akaoSnesEnvelopeFor(ins.adsr1, ins.adsr2);
      art.driverAdsr1 = ins.adsr1;
      art.driverAdsr2 = ins.adsr2;
      art.driverGain = 0;
    } else {
      art.adsrFields = akaoSnesEnvelopeFor(0x8F, 0xE0);
      art.driverAdsr1 = 0x8F;
      art.driverAdsr2 = 0xE0;
      art.driverGain = ins.gain;
    }
    art.adsr = adsrFromFields(art.adsrFields.data());

    const std::int8_t key = (ins.tuning >= 0) ? ins.rawKey : static_cast<std::int8_t>(ins.rawKey - 1);
    const std::int16_t fullTuning = static_cast<std::int16_t>(
        (static_cast<std::uint8_t>(key) << 8) | static_cast<std::uint8_t>(ins.tuning));
    double coarse = 0.0;
    double fine = std::modf(static_cast<double>(fullTuning) / 256.0 + pitchFixer, &coarse);
    if (fine >= 0.5) {
      coarse += 1.0;
      fine -= 1.0;
    } else if (fine <= -0.5) {
      coarse -= 1.0;
      fine += 1.0;
    }
    int unityKey = 72 - static_cast<int>(coarse);
    if (isDrum) {
      unityKey += drumKey - 0x3C;
      art.drumUnityKey = drumKey;
      art.percussionIndex = static_cast<std::int16_t>(drumKey);
      art.percussionPan = static_cast<std::int16_t>(snes::konamiSnesMidiPan(song.probe.version, ins.pan));
    }
    art.sourceVolume = static_cast<std::uint8_t>(std::clamp(127 - static_cast<int>(ins.vol), 0, 127));
    const RateTuningShift shift = rateTuningShift(transcoded.storedRateHz);
    art.unityKey = isDrum ? (unityKey - shift.semitones)
                          : std::clamp(unityKey - shift.semitones, 0, 127);
    art.fineTuneCents = static_cast<int>(std::lround(fine * 100.0)) + shift.cents +
                        transcoded.loopPitchCorrectionCents;
    art.loopPitchCorrectionCents = transcoded.loopPitchCorrectionCents;

    const std::int32_t rowIdx = static_cast<std::int32_t>(bank.articulations.size());
    appendSingleSampleInstrument(bank, name, isDrum, /*pan=*/64, drumKey);
    bank.articulations.push_back(art);
    bank.articulationNames.push_back(name);
    bank.samples.insert(bank.samples.end(), transcoded.blocks.begin(), transcoded.blocks.end());
    cursor += static_cast<std::uint32_t>(transcoded.blocks.size());
    return rowIdx;
  };

  // Emit rows in 3 passes so all used melodic instruments AND all percussion rows sit below 0x80:
  //   1) melodic programs actually referenced by the sequence,
  //   2) percussion rows,
  //   3) remaining unused valid melodic instruments.
  std::vector<bool> usedMelodic(song.instruments.size(), false);
  for (const auto& track : song.sequence.tracks) {
    for (const auto& ev : track.events) {
      if (ev.category != codec::akao::Category::Control || ev.mnemonic == nullptr) continue;
      const std::string_view mn(ev.mnemonic);
      if (mn == "ProgramChange" && ev.operandBytes >= 1) {
        if (ev.raw[0] < usedMelodic.size()) usedMelodic[ev.raw[0]] = true;
      } else if (mn == "ProgramChangeVol" && ev.operandBytes >= 2) {
        if (ev.raw[1] < usedMelodic.size()) usedMelodic[ev.raw[1]] = true;
      }
    }
  }
  for (std::size_t prog = 0; prog < song.instruments.size(); ++prog) {
    if (!usedMelodic[prog]) continue;
    const auto& ins = song.instruments[prog];
    if (!ins.valid) continue;
    (*progMap)[prog] = addRow(ins, "Instrument " + std::to_string(prog), false, -1);
  }
  const std::size_t percFirst = bank.articulations.size();
  for (const auto& p : song.percussion) {
    if (p.note < 0x60u) {
      (*percMap)[p.note] = addRow(p.instr, "Drum " + std::to_string(p.note), true, p.note);
    }
  }
  bank.percussionFirstRow = percFirst;
  bank.percussionRows = bank.articulations.size() - percFirst;
  for (std::size_t prog = 0; prog < song.instruments.size(); ++prog) {
    if (usedMelodic[prog]) continue;
    const auto& ins = song.instruments[prog];
    if (!ins.valid) continue;
    (*progMap)[prog] = addRow(ins, "Instrument " + std::to_string(prog), false, -1);
  }
  bank.sampleSize = static_cast<std::uint32_t>(bank.samples.size());
  bank.programMap = *progMap;
  bank.programMapIsSourceDialect = true;

  if (bank.articulations.empty()) {
    if (detail != nullptr) {
      *detail = "Konami SNES bank: no playable BRR samples decoded (DIR $" +
                std::to_string(dirPage) + ")";
    }
    return nullptr;
  }
  if (detail != nullptr) {
    *detail = "Konami SNES bank: " + std::to_string(bank.articulations.size()) + " row(s), " +
              std::to_string(skipped) + " skipped, " + std::to_string(bank.samples.size()) +
              " bytes SPU-ADPCM";
  }
  return std::make_shared<const AkaoBank>(std::move(bank));
}

// ---------------------------------------------------------------------------
// SNESMOD (Impulse Tracker -> SPC700; docs/254): one row per module sample.
// ---------------------------------------------------------------------------
std::shared_ptr<const AkaoBank> buildSnesModSpcBankForImport(
    std::span<const std::uint8_t> spc, const codec::snes::SnesModSong& song,
    std::vector<std::int32_t>* programMapOut, std::string* detail) {
  namespace snes = akseq::codec::snes;
  const auto parsed = snes::SpcSnapshot::fromBytes(spc);
  if (!parsed.ok()) {
    if (detail != nullptr) *detail = "SNESMOD bank: invalid .spc (" + parsed.error.detail + ")";
    return nullptr;
  }
  const std::span<const std::uint8_t> aram = parsed.value.aram();
  const std::uint32_t dirPage = static_cast<std::uint32_t>(song.probe.directoryPage) << 8;
  if (dirPage == 0u || dirPage + 0x100u > aram.size()) {
    if (detail != nullptr) *detail = "SNESMOD bank: DIR page is zero or outside ARAM";
    return nullptr;
  }

  AkaoBank bank;
  bank.spuDest = 0x1000u;
  std::uint32_t cursor = bank.spuDest;
  std::vector<std::int32_t> progStorage;
  std::vector<std::int32_t>* progMap = programMapOut != nullptr ? programMapOut : &progStorage;
  progMap->assign(64u, -1);
  std::vector<std::int32_t> sampleRows(64u, -1);

  const auto dirEntry = [&](std::uint8_t index, std::uint32_t* start, std::uint32_t* loop) {
    if (index >= 64u) return false;
    const std::size_t at = dirPage + 4u * index;
    if (at + 4u > aram.size()) return false;
    *start = static_cast<std::uint32_t>(aram[at]) | (static_cast<std::uint32_t>(aram[at + 1u]) << 8);
    *loop = static_cast<std::uint32_t>(aram[at + 2u]) | (static_cast<std::uint32_t>(aram[at + 3u]) << 8);
    return true;
  };

  std::size_t skipped = 0;
  bool pwmAppended = false;
  // THE WAVETABLE SAMPLE IS THE PULSE-WIDTH-MODULATION VOICE (the user's "treat it like Chrono Trigger").
  // S48 turns the driver's first sample into a wavetable cycle; its 32-sample 16744 Hz pulse is the same
  // role as CT's driver-resident slot-16 pulse, so the row uses the shared CT duty/frame law verbatim.
  if (song.wavetableCycleEnabled && song.samples[0].present) {
    std::uint32_t start = 0;
    std::uint32_t loop = 0;
    std::uint32_t sourceOffset = 0;
    std::uint32_t sourceBytes = 0;
    if (dirEntry(song.samples[0].directoryIndex, &start, &loop) && start < aram.size()) {
      const BrrStream decoded = decodeBrr(aram.subspan(start));
      sourceOffset = 0x100u + start;
      sourceBytes = static_cast<std::uint32_t>(decoded.blocks) * 9u;
    }
    const CtPwmPulseRow row = appendCtPwmPulseRow(
        bank, cursor, sourceOffset, sourceBytes,
        static_cast<std::uint16_t>(song.samples[0].directoryIndex),
        "PWM pulse (wavetable sample 1)");
    if (row.appended) {
      sampleRows[0] = static_cast<std::int32_t>(bank.articulations.size() - 1u);
      pwmAppended = true;
    }
  }

  for (int s = 0; s < static_cast<int>(song.samples.size()); ++s) {
    if (s == 0 && pwmAppended) continue;
    const snes::SnesModSample& sample = song.samples[static_cast<std::size_t>(s)];
    if (!sample.present) continue;
    std::uint32_t start = 0;
    std::uint32_t loop = 0;
    if (!dirEntry(sample.directoryIndex, &start, &loop) || start < 0x100u || start >= aram.size() ||
        loop > aram.size()) {
      ++skipped;
      continue;
    }
    if (loop > start && (loop - start) % 9u != 0u) {
      ++skipped;
      continue;
    }
    const BrrStream decoded = decodeBrr(aram.subspan(start));
    if (!decoded.ended || decoded.pcm.empty()) {
      ++skipped;
      continue;
    }
    const bool isLooped = decoded.looped;
    const std::size_t sourceLoop =
        !isLooped ? decoded.pcm.size() : (loop > start ? (loop - start) / 9u * 16u : 0u);
    const SnesTranscodedSample transcoded =
        transcodeSnesBrrSample(decoded, isLooped, sourceLoop, /*keepLoopStart=*/true);
    if (transcoded.status != SnesTranscodeStatus::ok) {
      ++skipped;
      continue;
    }

    AkaoArticulation art;
    art.spuStart = cursor;
    art.spuLoop = transcoded.looped
                      ? cursor + static_cast<std::uint32_t>(transcoded.loopBlock) * 16u
                      : cursor;
    art.sourceBrrBytes = static_cast<std::uint32_t>(decoded.blocks) * 9u;
    art.sourceBrrOffset = 0x100u + start;
    art.sourceBrrLoop = loop > start ? loop - start : 0u;
    art.sourceDirSlot = sample.directoryIndex;
    art.storedRateHz = static_cast<std::uint32_t>(std::lround(transcoded.storedRateHz));
    // The driver's default is direct GAIN: the instrument's software envelope is already baked into the
    // Volume lane, so the hardware row itself must be a constant full-level envelope.  (Hardware ADSR
    // commands M80-FF/Zxx override this lane later through the hub ADSR lane.)
    const std::array<std::uint8_t, 8> neutral = ff4AdsrFields();
    art.adsrFields = neutral;
    art.adsr = adsrFromFields(neutral.data());
    art.driverGain = 0x7Fu;
    art.driverAdsr1 = 0;
    art.driverAdsr2 = 0;

    // IT's C-5 (model key 72) plays at c5 = 8363 * 2^(pitchBase/768) Hz.  S-DSP unity (key 72 in this
    // model's law) is 32000 Hz, so the row's base unity key is 72 - 12*log2(c5/32000); the transcoder's
    // stored-rate shift is folded in exactly as every other SNES builder here does.
    const double c5Hz = 8363.0 * std::pow(2.0, static_cast<double>(sample.pitchBase) / 768.0);
    const double unityBase = 72.0 - 12.0 * std::log2(c5Hz / 32000.0);
    const int unityRound = static_cast<int>(std::llround(unityBase));
    // The row plays at `32000 * 2^((note - unityKey)/12) * 2^(fineTune/1200)`.  We store the
    // rounded unityKey, so the cents correction goes from that rounded key BACK to the exact
    // key: (rounded - exact), not (exact - rounded).  The old sign doubled the rounding error
    // (up to a semitone sharp/flat) on every sample whose unity key fell between semitones.
    const double unityFracCents = (static_cast<double>(unityRound) - unityBase) * 100.0;
    const RateTuningShift shift = rateTuningShift(transcoded.storedRateHz);
    art.unityKey = unityRound - shift.semitones;
    art.fineTuneCents = static_cast<int>(std::lround(unityFracCents)) + shift.cents +
                        transcoded.loopPitchCorrectionCents;
    art.loopPitchCorrectionCents = transcoded.loopPitchCorrectionCents;
    art.sourceVolume = 127;  // unity: the module's own Volume lane carries every level

    const std::string name = "Sample " + std::to_string(s);
    const std::int32_t rowIndex = static_cast<std::int32_t>(bank.articulations.size());
    appendSingleSampleInstrument(bank, name, /*drum=*/false, /*pan=*/64, /*kitKey=*/-1);
    bank.articulations.push_back(art);
    bank.articulationNames.push_back(name);
    bank.samples.insert(bank.samples.end(), transcoded.blocks.begin(), transcoded.blocks.end());
    cursor += static_cast<std::uint32_t>(transcoded.blocks.size());
    sampleRows[static_cast<std::size_t>(s)] = rowIndex;
  }

  int mappedInstruments = 0;
  for (std::size_t i = 0; i < song.instruments.size(); ++i) {
    const snes::SnesModInstrument& ins = song.instruments[i];
    if (!ins.present) continue;
    if (ins.sampleIndex < sampleRows.size() && sampleRows[ins.sampleIndex] >= 0) {
      (*progMap)[i] = sampleRows[ins.sampleIndex];
      ++mappedInstruments;
    }
  }
  bank.sampleSize = static_cast<std::uint32_t>(bank.samples.size());
  bank.programMap = *progMap;
  bank.programMapIsSourceDialect = true;

  if (bank.articulations.empty()) {
    if (detail != nullptr) *detail = "SNESMOD bank: no playable BRR samples decoded (DIR $" +
                                     std::to_string(dirPage) + ")";
    return nullptr;
  }
  if (detail != nullptr) {
    *detail = "SNESMOD bank: " + std::to_string(bank.articulations.size()) + " row(s), " +
              std::to_string(mappedInstruments) + "/64 instrument(s) mapped, " + std::to_string(skipped) +
              " sample(s) skipped, " + std::to_string(bank.samples.size()) + " bytes SPU-ADPCM" +
              (pwmAppended ? ", Chrono Trigger-style PWM pulse row appended (31 duty frames, 33/64..63/64, "
                             "3.048 Hz triangular LFO, 60.0988 Hz update)"
                           : ", no wavetable PWM row (S48 absent or sample 0 unreadable)");
  }
  return std::make_shared<const AkaoBank>(std::move(bank));
}
}  // namespace akseq::play
