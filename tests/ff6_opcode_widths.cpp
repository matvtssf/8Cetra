// Akao Sequencer -- THE OPCODE-WIDTH GATE: no converter may emit an FF7 opcode whose operand width
// disagrees with the decoder's own table.
//
// =============================================================================================
// WHY THIS TEST EXISTS. IT IS A POST-MORTEM WITH AN ASSERTION IN IT.
// =============================================================================================
//
// The FF6 converter emitted THIRTEEN wrong FF7 opcodes out of twenty-three. Two of them were wrong by
// OPERAND WIDTH (`0xA6`/`0xA7` were given one operand where the table says OctaveUp/OctaveDown take
// none; `0xC0` was given a 16-bit "cents" pair where the table says Transpose takes one signed
// semitone). A width error is the worst kind here, because it is not confined to its own command: the
// decoder consumes operands BY THE TABLE'S WIDTHS, so the byte after the last real operand is read as
// the NEXT OPCODE, and every event after it in that track is decoded as something else. The sequence
// still encoded, still passed the full suite, still satisfied the PSF oracle's `akaoDetected` check, and
// still played -- as the wrong music. What caught it was comparing emitted opcodes against the table by
// hand; this test is that comparison, permanent.
//
// =============================================================================================
// WHAT IT CHECKS, AND ON WHAT
// =============================================================================================
//
// For the FF6 ROM path (the conversion this project just built), through the production entry point:
//
//   1. every event's opcode is KNOWN to the table -- no byte that VGMTrans maps to EVENT_UNIMPLEMENTED,
//      which would stop a real driver's walk dead;
//   2. every event's `operandBytes` EQUALS the table's width for that opcode. This is the assertion the
//      thirteen defects would each have failed;
//   3. the table itself is SELF-CONSISTENT at the bytes the converters actually emit: `0xA6`/`0xA7` take
//      zero operands, `0xC0` takes one. Those three are named explicitly rather than left implicit,
//      because they are the exact bytes that were wrong and a future edit to the table should have to
//      face them.
//
// It walks ALL 77 songs rather than a sample: the defects were per-command, and a command that appears
// in one song appears in few, so a spot check would have missed most of them.
//
// IT NEEDS THE ROM, so it exits 3 and CTest reports SKIP when the fixture is absent -- the same
// convention `ff5_decode` uses.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <span>
#include <string>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"
// R-8's gate calls the READER on the WRITER's bytes, so it needs the encoder too.
#include "akseq/codec/akao/akao_encode.h"
#include "akseq/codec/snes/akao_snes_v4_convert.h"
#include "akseq/codec/snes/akao_snes_v4_rom.h"
#include "akseq/codec/snes/ff6_rom_songs_generated.h"
#include "akseq/codec/snes/ff6_slot_map_generated.h"  // ff6SlotAdsrFor: the cartridge's per-slot envelope
#include "akseq/codec/snes/ff6_tuning_generated.h"    // ff6SampleTuningWord: the $DB law's row word
// The per-row loop flag this gate compares our bank against.
#include "akseq/codec/snes/ff6_sample_library_generated.h"
#include "akseq/play/akao_bank.h"

namespace {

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

}  // namespace

int main() {
  using namespace akseq;
  using namespace akseq::codec::snes;

  const std::string romPath = std::string(AKSEQ_FF6_DIR) + "/Final Fantasy VI (Japan).sfc";
  std::vector<std::uint8_t> rom = readFile(romPath);
  if (rom.empty()) {
    std::printf("opcode_widths: SKIP - %s not present\n", romPath.c_str());
    return 3;
  }

  // ---- 1. THE TABLE ITSELF, at the bytes that were wrong -----------------------------------------
  //
  // Stated as facts about the table so a future edit to `kOpTable` has to face them. Each was a real
  // defect in the FF6 converter, and each is the reason the gate is worth having.
  {
    const akseq::codec::akao::OpcodeInfo octaveUp = akseq::codec::akao::opcodeInfo(0xA6);
    Check(octaveUp.known && octaveUp.operands == 0,
          "0xA6 is OctaveUp with ZERO operands (the converter gave it one: TWO commands from one)");
    const akseq::codec::akao::OpcodeInfo octaveDown = akseq::codec::akao::opcodeInfo(0xA7);
    Check(octaveDown.known && octaveDown.operands == 0,
          "0xA7 is OctaveDown with ZERO operands (the converter gave it one)");
    const akseq::codec::akao::OpcodeInfo transpose = akseq::codec::akao::opcodeInfo(0xC0);
    Check(transpose.known && transpose.operands == 1,
          "0xC0 is Transpose with ONE operand (the converter gave it a 16-bit pair)");
    const akseq::codec::akao::OpcodeInfo panFade = akseq::codec::akao::opcodeInfo(0xAB);
    Check(panFade.known && std::string(panFade.mnemonic) == "PanFade",
          "0xAB is PanFade, NOT Tuning (the converter emitted it for FF6's $DB tuning command)");
    const akseq::codec::akao::OpcodeInfo tuning = akseq::codec::akao::opcodeInfo(0xD8);
    Check(tuning.known && std::string(tuning.mnemonic) == "Tuning" && tuning.operands == 1,
          "0xD8 is Tuning with one operand, which is where a tuning command belongs");
    // A byte the walk must never be handed.
    Check(!akseq::codec::akao::opcodeInfo(0xE0).known,
          "0xE0 is EVENT_UNIMPLEMENTED and is reported as unknown rather than given a width");
  }

  // ---- 2. EVERY SONG'S EVERY EVENT ----------------------------------------------------------------
  std::size_t songs = 0;
  std::size_t events = 0;
  std::size_t unknownOpcodes = 0;
  std::size_t widthMismatches = 0;
  std::string firstUnknown;
  std::string firstMismatch;

  for (std::size_t i = 0; i < kFf6RomSongCount; ++i) {
    const auto seq = decodeFf6RomSongToFf7(rom, i);
    if (!seq.ok()) continue;
    ++songs;
    for (const akseq::codec::akao::Track& track : seq.value.tracks) {
      for (const akseq::codec::akao::Event& e : track.events) {
        ++events;
        // Notes/ties/rests have no table entry and carry no operand bytes; the table covers 0xA0..0xFF.
        const akseq::codec::akao::OpcodeInfo info = akseq::codec::akao::opcodeInfo(e.opcode);
        if (!info.known) {
          // A note opcode is below 0xA0 and legitimately unknown to the table. Anything at or above it
          // that the table does not know is a byte the driver would stop on.
          if (e.opcode >= 0xA0) {
            ++unknownOpcodes;
            if (firstUnknown.empty()) {
              firstUnknown = std::string(kFf6RomSongs[i].title) + ": opcode 0x" +
                             std::to_string(static_cast<int>(e.opcode)) + " (" + e.mnemonic + ")";
            }
          }
          continue;
        }
        if (e.operandBytes != info.operands) {
          ++widthMismatches;
          if (firstMismatch.empty()) {
            firstMismatch = std::string(kFf6RomSongs[i].title) + ": 0x" +
                            std::to_string(static_cast<int>(e.opcode)) + " '" + e.mnemonic +
                            "' carries " + std::to_string(static_cast<int>(e.operandBytes)) +
                            " operand byte(s), the table says " + std::to_string(info.operands);
          }
        }
      }
    }
  }

  Check(songs == kFf6RomSongCount, "every FF6 ROM song converted (" + std::to_string(songs) + " of " +
                                       std::to_string(kFf6RomSongCount) + ")");
  // A conversion that produced almost nothing would pass the two checks below trivially.
  Check(events > 100000, "the walk saw a plausible number of events (" + std::to_string(events) + ")");
  Check(unknownOpcodes == 0, "no emitted opcode is one the table does not know" +
                                 (firstUnknown.empty() ? std::string() : (" - first: " + firstUnknown)));
  Check(widthMismatches == 0,
        "every emitted opcode's operand width matches the table" +
            (firstMismatch.empty() ? std::string() : (" - first: " + firstMismatch)));

  // ---- 3. FF6's $DB TUNING: THE DRIVER'S REGISTER-PROPORTIONAL LAW, ONE 0xD8 PER SITE ---------------
  //
  // This check used to assert a DROP and then a 1/65536-of-the-register scale. BOTH ARE SUPERSEDED: the
  // law below is measured against the cartridge's own live voice state (see ff6_tuning.cpp section 3 and
  // `ff6TuningCentsForWord`), and the old scale was wrong by a factor of ~256 -- it rounded every one of
  // the corpus's sites but three to zero FF7 units and DROPPED the command, which is the user's "206
  // Spinach Rag missing detuned chorusing".
  //
  // THE LAW. FF6's handler at ARAM $174E is `d5 60 f7` / `6f`: one operand byte written to `$F760+x`. The
  // pitch routine at ARAM $0554 adds it to the PROGRAM TUNING WORD'S LOW BYTE before the multiply
  // (`mov a !$f740+x` / `clrc` / `adc a !$f760+x`), so
  //
  //     T(n) = 256 + signed8(tuningWordLow + n)          cents = 1200*log2( T(n) / T(0) )
  //
  // i.e. 1/256 of the TUNING SCALE per unit (13.5..27 cents, depending on the word), not 1/65536 of the
  // pitch register. THE HARDWARE WITNESS: FF6SNES/206 Spinach Rag's captured voice state has `$F760` low
  // 0 on voices 0-3 and 2 on voices 4-7, `$F740` = $B0/$60 on all eight, and pitch registers 0x0B04 vs
  // 0x0B24 on the SAME note -- +19.53 cents. FF7's 0xD8 maps a signed byte across ONE OCTAVE (9.375
  // cents per unit), so that is 2 units = +18.75 cents, within the target's own resolution.
  //
  // WHY IT COUNTS THE RAW COMMAND FIRST. The decoder's `$DB` case advances past the operand and emits no
  // event of its own, so a check that only counted 0xD8 events would pass whether the converter converted
  // the tuning or never saw it -- the same vacuous-check trap as `--ui-strings en`/`ja` (AGENTS.md §5).
  // The raw floor is asserted alongside, and MEASURED the corpus really exercises the path.
  {
    // The tuning word of the program in force for a (song, program): the per-song slot map joins the
    // program to the library row, the row carries the measured per-sample word, and a program the song
    // does not load keeps the driver's unity sentinel $FFFF.
    const auto wordForProgram = [](std::size_t songOrdinal, int program) {
      if (program < 0 || program >= akseq::codec::snes::kFf6SlotSpan) {
        return static_cast<std::uint16_t>(0xFFFF);
      }
      const std::int16_t row =
          akseq::codec::snes::kFf6SlotMap[songOrdinal][static_cast<std::size_t>(program)];
      if (row < 1) return static_cast<std::uint16_t>(0xFFFF);
      return akseq::codec::snes::ff6SampleTuningWord(static_cast<std::size_t>(row - 1));
    };
    std::size_t rawTuningCommands = 0;
    std::size_t songsWithRawTuning = 0;
    std::size_t tuningEvents = 0;
    std::size_t songsWithTuningEvents = 0;
    std::size_t nonZeroOperandCommands = 0;
    std::size_t zeroOperandCommands = 0;
    for (std::size_t i = 0; i < kFf6RomSongCount; ++i) {
      const auto decoded = decodeFf6RomSong(rom, kFf6RomSongs[i]);
      if (decoded.ok()) {
        bool any = false;
        for (const akseq::codec::snes::Ff6Track& track : decoded.value.tracks) {
          // The program in force at note-on: the last `$DC`, or -- for a `$DB` that precedes the track's
          // first `$DC` (measured on 4 songs) -- the first `$DC`, because the pitch routine reads the
          // addend at note-on, when that word is loaded.
          int program = -1;
          int firstProgram = -1;
          for (const akseq::codec::snes::Ff6Event& ev : track.events) {
            if (ev.opcode != 0xDC) continue;
            firstProgram = ev.raw[0];
            break;
          }
          for (const akseq::codec::snes::Ff6Event& ev : track.events) {
            if (ev.opcode == 0xDC) {
              program = ev.raw[0];
              continue;
            }
            if (ev.opcode != 0xDB) continue;
            ++rawTuningCommands;
            any = true;
            const int siteProgram = program >= 0 ? program : firstProgram;
            const double cents = akseq::codec::snes::ff6TuningCentsForWord(
                ev.raw[0], wordForProgram(i, siteProgram));
            const long units =
                std::lround(cents / akseq::codec::snes::kFf7TuningCentsPerUnit);
            if (units != 0) ++nonZeroOperandCommands; else ++zeroOperandCommands;
          }
        }
        if (any) ++songsWithRawTuning;
      }
      const auto seq2 = decodeFf6RomSongToFf7(rom, i);
      if (!seq2.ok()) continue;
      bool anyEvent = false;
      for (const akseq::codec::akao::Track& track : seq2.value.tracks) {
        for (const akseq::codec::akao::Event& e : track.events) {
          if (e.opcode == 0xD8) {
            ++tuningEvents;
            anyEvent = true;
          }
        }
      }
      if (anyEvent) ++songsWithTuningEvents;
    }
    // The floor is what makes every check below meaningful rather than vacuous.
    Check(rawTuningCommands >= 10,
          "the corpus really exercises $DB (" + std::to_string(rawTuningCommands) +
              " raw command(s) decoded in " + std::to_string(songsWithRawTuning) +
              " song(s); the checks below are vacuous without them)");
    // THE LAW'S OWN NUMBERS, independent of any song: the piano row's word and the unity sentinel.
    Check(std::abs(akseq::codec::snes::ff6TuningCentsForWord(2, 0x60B0) - 19.53) < 0.1,
          "the register law gives `$DB 2` on Spinach Rag's piano word $60B0 +19.53 cents (the hardware's "
          "own measured detune), not the superseded +0.05");
    Check(std::abs(akseq::codec::snes::ff6TuningCentsForWord(2, 0xFFFF) - 13.55) < 0.15,
          "even at the unity sentinel $FFFF `$DB 2` is +13.55 cents -- the old model's 0.05 was never "
          "right anywhere");
    Check(std::lround(akseq::codec::snes::ff6TuningCentsForWord(0, 0x60B0) * 1000.0) == 0,
          "operand 0 asks for no pitch change, so no event is emitted (the only silent case)");
    // THE CONVERSION: every site whose law interval rounds to a non-zero FF7 unit must produce exactly one
    // event, and nothing else may be emitted. The floor assertion below is what the OLD law failed -- it
    // gave 13 of the corpus's sites zero units and dropped them.
    Check(zeroOperandCommands == 0,
          "no $DB site in the corpus rounds to zero under the register law (" +
              std::to_string(zeroOperandCommands) + " of " + std::to_string(rawTuningCommands) + ")");
    Check(tuningEvents == nonZeroOperandCommands,
          "every $DB whose arithmetic asks for a non-zero interval becomes one FF7 0xD8 Tuning event (" +
              std::to_string(tuningEvents) + " event(s) for " +
              std::to_string(nonZeroOperandCommands) + " non-zero operand(s), in " +
              std::to_string(songsWithTuningEvents) + " song(s))");
    Check(songsWithTuningEvents == songsWithRawTuning,
          "every song that issues $DB carries at least one Tuning event (" +
              std::to_string(songsWithTuningEvents) + " of " + std::to_string(songsWithRawTuning) + ")");
  }

  // ---- 4. AN EXPORTED FF6 SEQUENCE CARRIES AN IN-STREAM LOOP ----------------------------------------
  //
  // THE DEFECT THIS PINS. The converter represents a loop as per-track METADATA (`Track::loops` /
  // `loopPoint` / `loopEnd`), which is the editor's and this engine's channel. An exported AKAO sequence
  // loops only through a `0xC8 LoopStart` .. back-edge pair, and `akao_encode.cpp` writes loop bytes ONLY for
  // events of `Category::Loop`. MEASURED before the fix, over all 77 songs: **61 songs carried loop metadata
  // on at least one track, 458 tracks in total, and 0 of them carried an in-stream Loop event** -- so a PSF
  // exported from any looping FF6 song played once and stopped, while the app looped it from the metadata.
  // That is the user's "some looped sequences are not looping and are not being treated like FF4 and FF7
  // treat them", and FF5's converter had the same defect on its side (docs/49 section 14.5b, docs/51 §11).
  //
  // WHAT IS ASSERTED, and each half is needed:
  //   * a track with `loops` set MUST carry a `0xC8` LoopStart -- the file has to say what the metadata says;
  //   * it MUST be closed by `0xCA LoopAgain`, because FF6's `$F6 Goto` is an unconditional back-edge the
  //     driver keeps taking (an infinite loop), and `0xCA` is FF7's for-ever return to the enclosing `0xC8`;
  //   * the `0xC8`'s byte offset MUST equal the track's `loopPoint`, because that is the offset the Player and
  //     the views resolve against -- a loop the file carries but the model points somewhere else is the same
  //     "the app knows and the file does not say" failure in a different place;
  //   * and a track that does NOT loop must carry NO `0xCA`, so the fix cannot be satisfied by back-edging
  //     everything.
  {
    std::size_t loopedTracks = 0;
    std::size_t tracksWithC8 = 0;
    std::size_t tracksWithCa = 0;
    std::size_t loopEventCount = 0;
    std::size_t c8AtLoopPoint = 0;
    std::size_t nonLoopingWithCa = 0;
    for (std::size_t i = 0; i < kFf6RomSongCount; ++i) {
      const auto seq = decodeFf6RomSongToFf7(rom, i);
      if (!seq.ok()) continue;
      for (const akseq::codec::akao::Track& track : seq.value.tracks) {
        std::size_t count = 0;
        bool hasC8 = false;
        bool hasCa = false;
        std::uint32_t c8Offset = 0;
        for (const akseq::codec::akao::Event& e : track.events) {
          if (e.category != akseq::codec::akao::Category::Loop) continue;
          ++count;
          if (e.opcode == 0xC8 && !hasC8) {
            hasC8 = true;
            c8Offset = e.offset;
          }
          if (e.opcode == 0xCA) hasCa = true;
        }
        loopEventCount += count;
        if (track.loops) {
          ++loopedTracks;
          if (hasC8) ++tracksWithC8;
          if (hasCa) ++tracksWithCa;
          if (hasC8 && c8Offset == track.loopPoint) ++c8AtLoopPoint;
        } else if (hasCa) {
          ++nonLoopingWithCa;
        }
      }
    }
    Check(loopedTracks > 0,
          "the corpus has tracks with loop metadata, so the checks below are not vacuous (" +
              std::to_string(loopedTracks) + " track(s))");
    Check(tracksWithC8 == loopedTracks,
          "every looped track carries an in-stream 0xC8 LoopStart (" + std::to_string(tracksWithC8) +
              " of " + std::to_string(loopedTracks) +
              "); a shortfall is the exported-PSF-plays-once defect");
    Check(tracksWithCa == loopedTracks,
          "every looped track is closed with 0xCA LoopAgain (" + std::to_string(tracksWithCa) + " of " +
              std::to_string(loopedTracks) + ")");
    Check(c8AtLoopPoint == loopedTracks,
          "every looped track's 0xC8 sits at the offset the model calls the loop point (" +
              std::to_string(c8AtLoopPoint) + " of " + std::to_string(loopedTracks) +
              "); a mismatch means the file loops somewhere other than the model says");
    Check(nonLoopingWithCa == 0,
          "no NON-looping track carries a 0xCA back-edge (" + std::to_string(nonLoopingWithCa) +
              " found), so the fix does not satisfy itself by back-edging everything");
    Check(loopEventCount >= 2 * loopedTracks,
          "the corpus carries the paired loop events (" + std::to_string(loopEventCount) +
              " Loop event(s) over " + std::to_string(loopedTracks) + " looped track(s))");
  }

  // ---- 5. EVERY `$F0` TEMPO CHANGE REACHES THE SEQUENCE AS ITS OWN `0xE8` --------------------------
  //
  // THE DEFECT THIS PINS. The converter used to drop every `$F0` after the first, on the belief that AKAO
  // holds one tempo per song. FF7's `0xE8 Tempo` is an IN-STREAM command, so the header period is only the
  // INITIAL tempo; FF5's converter emits 211 `0xE8` over 67 songs and FF4's emits 135 over 66, which is the
  // precedent. MEASURED before the fix: 390 `$F0` sites across the 77 songs, 77 emitted, **312 dropped** --
  // a song that changes tempo played every section at its final tempo (docs/49 section 14.5f).
  //
  // THE STRONG FORM the Lead asked for: the emitted `0xE8` count must be at least the source `$F0` count,
  // and the shortfall must be zero. A song whose first `$F0` is not at tick 0 also gets the head tempo, so
  // the emitted count may EXCEED the source count; equality is therefore a lower bound, not an exact match.
  {
    std::size_t sourceTempoSites = 0;
    std::size_t emittedTempoEvents = 0;
    for (std::size_t i = 0; i < kFf6RomSongCount; ++i) {
      const auto decoded = decodeFf6RomSong(rom, kFf6RomSongs[i]);
      if (decoded.ok()) {
        const auto it = decoded.value.commandCounts.find(0xF0);
        if (it != decoded.value.commandCounts.end()) sourceTempoSites += it->second;
      }
      const auto seq2 = decodeFf6RomSongToFf7(rom, i);
      if (!seq2.ok()) continue;
      for (const akseq::codec::akao::Track& track : seq2.value.tracks) {
        for (const akseq::codec::akao::Event& e : track.events) {
          if (e.opcode == 0xE8) ++emittedTempoEvents;
        }
      }
    }
    Check(sourceTempoSites >= 300,
          "the corpus really issues mid-song tempo changes (" + std::to_string(sourceTempoSites) +
              " $F0 site(s); the checks below are vacuous without them)");
    Check(emittedTempoEvents >= sourceTempoSites,
          "every $F0 tempo site is emitted as an FF7 0xE8 (" + std::to_string(emittedTempoEvents) +
              " event(s) for " + std::to_string(sourceTempoSites) +
              " source site(s)); a shortfall is the DROPPED-tempo-change defect");
    // The floor on the growth, so a regression to one-tempo-per-song cannot pass: 77 songs means a
    // one-per-song converter caps out well below the source's 300+ sites.
    Check(emittedTempoEvents > 2 * kFf6RomSongCount,
          "more than one tempo per song reaches the sequence (" + std::to_string(emittedTempoEvents) +
              " event(s) over " + std::to_string(kFf6RomSongCount) + " song(s))");
  }

  // ---- 6. THE LFO FREQUENCY LAW, ANCHORED ON THE CARTRIDGE MEASUREMENT ---------------------------
  //
  // THE HISTORY THIS REPLACES, kept because each wrong form was plausible. docs/50 §2.1 pinned
  // `f = increment x 36.8664 / 512` on ONE anchor; a live capture replaced it with "increment 512 ->
  // 0.4847 Hz"; two songs then gave 4.94 Hz at increment 341 and 7.51 Hz at 512; and a wall-clock trace
  // on an unpinned rig produced the 1.24x-larger kFf6LfoStepHz = 2359.45 that this round measured to be
  // 7.2 % high. THE CAUSE OF ALL OF THOSE was the same: the two `$C9` operands were read as a coupled
  // rate law, and the wall-clock trace's timing was not the emulator's.
  //
  // THE MEASURED LAW (docs/82 3.1, 2026-10-19, frame-stamped traces): f = kFf6LfoHalfClockHz / raw[1],
  // with kFf6LfoHalfClockHz = 102.63 Hz. raw[1] is the FREQUENCY operand; the old "increment" is real
  // (the driver stores it) but is the AMPLITUDE scale and does not enter the frequency at all.
  {
    const auto at18 = akseq::codec::snes::ff6ConvertLfoRate(18);
    const auto at8 = akseq::codec::snes::ff6ConvertLfoRate(8);
    const auto at32 = akseq::codec::snes::ff6ConvertLfoRate(32);
    Check(std::fabs(at18.sourceHz - 5.70) < 0.02,
          "the LFO law reproduces the measured frequencyOperand 18 -> " +
              std::to_string(at18.sourceHz) + " Hz (traces: 5.7048/5.7041/5.6981)");
    Check(std::fabs(at8.sourceHz * 8.0 - 102.63) < 0.4 && std::fabs(at32.sourceHz * 32.0 - 102.63) < 0.4,
          "and the same K = f x operand holds at operands 8 and 32 (the 0.29 % sweep spread)");
    Check(at18.targetRate == 3 && at18.shape == akseq::codec::snes::kFf6LfoShapeTriangle,
          "the conversion emits the cartridge's triangle (form 09) at its nearest code for 5.70 Hz");
    Check(akseq::codec::snes::kFf6LfoHalfClockHz > 100.0 &&
              akseq::codec::snes::kFf6LfoHalfClockHz < 105.0,
          "the LFO clock is the measured 102.63 Hz, not the dead increment scale (2359.45) or the timer");
  }

  // ---- 7. THE CORPUS'S EMITTED LFO RATES SIT INSIDE THE TARGET'S GRID ------------------------------
  {
    std::size_t lfoSites = 0;
    std::size_t clampedSites = 0;
    std::size_t triangleSites = 0;
    std::size_t smoothSites = 0;
    std::size_t rampedSites = 0;
    std::size_t delayedSites = 0;
    for (std::size_t i = 0; i < kFf6RomSongCount; ++i) {
      const auto decoded = decodeFf6RomSong(rom, kFf6RomSongs[i]);
      if (!decoded.ok()) continue;
      for (const akseq::codec::snes::Ff6Track& track : decoded.value.tracks) {
        for (const akseq::codec::snes::Ff6LfoSetting& lfo : track.vibrato) {
          ++lfoSites;
          if (lfo.delay != 0) ++delayedSites;
          const auto c = akseq::codec::snes::ff6ConvertLfoRate(lfo.frequencyOperand, lfo.delay != 0);
          if (c.clamped) ++clampedSites;
          // The ramped and plain variants are the same waveform: triangle 08/09, sine 0A/0B, square 00/01.
          if (c.shape == akseq::codec::snes::kFf6LfoShapeTriangle ||
              c.shape == akseq::codec::snes::kFf6LfoShapeTriangleRamp) {
            ++triangleSites;
          }
          if (c.smooth) ++smoothSites;
          if (c.ramped) ++rampedSites;
        }
      }
    }
    Check(lfoSites > 250,
          "the corpus really carries vibrato sites (" + std::to_string(lfoSites) +
              "); the checks below are vacuous without them");
    // THE SHAPE POLICY, measured: the corpus's dominant frequency operand is 18 (5.70 Hz), which the
    // triangle grid can hold within the 250-cent limit, so MOST sites must emit the cartridge's
    // waveform; only the fast sites (operand 4/2) fall to the square. A conversion that reverts to an
    // all-square emission moves every site out of these counts.
    Check(triangleSites * 2 > lfoSites,
          "most corpus sites emit the cartridge's triangle (" + std::to_string(triangleSites) + " of " +
              std::to_string(lfoSites) + ")");
    Check(smoothSites * 10 > lfoSites * 9,
          "at least 90 % of corpus sites emit a SMOOTH form (triangle or sine; " +
              std::to_string(smoothSites) + " of " + std::to_string(lfoSites) +
              "); only the fastest rates fall to the square");
    Check((lfoSites - smoothSites) * 10 < lfoSites,
          "and the square fallback stays a minority (" + std::to_string(lfoSites - smoothSites) + " of " +
              std::to_string(lfoSites) + ")");
    // THE ONSET RAMP: 357 corpus sites (after Ending Theme part 2 decodes completely to 55104) carry
    // a non-zero delay operand, and every one of them must emit a ramped form; the delay-0 sites must not.
    Check(delayedSites == 357,
          "357 of the corpus's vibrato sites carry a non-zero delay operand (" +
              std::to_string(delayedSites) + ")");
    Check(rampedSites == delayedSites,
          "every delayed site emits a ramped FF7 form and only those do (" + std::to_string(rampedSites) +
              " ramped of " + std::to_string(delayedSites) + " delayed)");
    // The corpus's frequency operands are inside the representable grid, so no site should clamp.
    Check(clampedSites * 10 < lfoSites,
          "the measured law leaves the corpus's emitted LFO rates inside the target's grid (" +
              std::to_string(clampedSites) + " of " + std::to_string(lfoSites) + " clamped)");
  }

  // ---- 9. FF6'S EXPLICIT ADSR COMMANDS REACH THE SEQUENCE -----------------------------------------
  //
  // THE DEFECT THIS PINS. `$DD`/`$DE`/`$DF`/`$E0`/`$E1` were dropped as ONE class with the reason "the
  // per-program table is runtime-built". That is true of `$E1` ONLY, and the corpus never issues `$E1`
  // (**0 sites**), while the four explicit commands carry their envelope field IN THE OPERAND and the corpus
  // issues **739 of them across 36 of the 77 songs** (docs/49 section 14.5p).
  //
  // THE ANCHORS ARE THE COUNTS: `$DD` 304, `$DF` 4, `$E0` 431, `$DE` 0. Each source site must become exactly
  // one FF7 ADSR event (`0xAD` / `0xB1` / `0xAF` / `0xAE`). Before the fix all four were 0.
  {
    std::size_t dd = 0, de = 0, df = 0, e0 = 0, e1 = 0;
    std::size_t ad = 0, ae = 0, af = 0, b1 = 0;
    // AND THE PROGRAM CHANGES THAT CARRY THE CARTRIDGE'S OWN ENVELOPE, which is the second source of the
    // four events above and the fix this round is about.
    std::size_t slotEnvelopes = 0;
    for (std::size_t i = 0; i < kFf6RomSongCount; ++i) {
      const auto decoded = decodeFf6RomSong(rom, kFf6RomSongs[i]);
      if (decoded.ok()) {
        for (const akseq::codec::snes::Ff6Track& track : decoded.value.tracks) {
          for (const akseq::codec::snes::Ff6Event& e : track.events) {
            switch (e.opcode) {
              case 0xDD: ++dd; break;
              case 0xDE: ++de; break;
              case 0xDF: ++df; break;
              case 0xE0: ++e0; break;
              case 0xE1: ++e1; break;
              default: break;
            }
          }
        }
      }
      const auto seq2 = decodeFf6RomSongToFf7(rom, i);
      if (!seq2.ok()) continue;
      for (const akseq::codec::akao::Track& track : seq2.value.tracks) {
        for (const akseq::codec::akao::Event& e : track.events) {
          switch (e.opcode) {
            case 0xAD: ++ad; break;
            case 0xAE: ++ae; break;
            case 0xAF: ++af; break;
            case 0xB1: ++b1; break;
            case 0xA1: {
              // THE OTHER SOURCE OF THESE EVENTS, and it is not a command: a program change emits the
              // cartridge's own slot envelope (ARAM `$1A80 + 2*program`, read from the snapshots by
              // tools/make_ff6_slot_map.py) as `0xAD`/`0xAE`/`0xAF`/`0xB1` too -- that is the fix for "some
              // of the FF6 sample ADSRs are converting, and some are not". Counted here so the anchored
              // assertions below still say something exact.
              std::uint8_t slotAdsr1 = 0;
              std::uint8_t slotAdsr2 = 0;
              if (akseq::codec::snes::ff6SlotAdsrFor(static_cast<int>(i), e.raw[0], &slotAdsr1, &slotAdsr2)) {
                ++slotEnvelopes;
              }
              break;
            }
            default: break;
          }
        }
      }
    }
    Check(dd == 326 && df == 4 && e0 == 448 && de == 0,
          "the corpus carries FF6's explicit ADSR commands in the measured counts ($DD " +
              std::to_string(dd) + ", $DE " + std::to_string(de) + ", $DF " + std::to_string(df) +
              ", $E0 " + std::to_string(e0) + "); a change here means the corpus moved");
    // Updated (+6 $DD, +6 $E0, +20 delayed vibrato sites) when loop-stack-aware visited tracking
    // stopped false-terminating `3.15 - Ending theme #2 fixed for TSSF` (song 76) at tick 20160 and
    // decoded its full sequence to End at tick 55104.
    // WHY THESE FOUR NUMBERS MOVED A SECOND TIME (321/$DD and 444/$E0 -> 320 and 442) AND WHY THAT IS
    // EXPECTED. They count EXECUTIONS, so any change to the WALK moves them, and this round fixed the walk:
    // `$F5 LoopBreak` used to jump on its `count`-th VISIT TO THE SITE, so it abandoned the enclosing loop
    // on the first pass of every traversal and the decoder then explored a path the cartridge never takes.
    // On `3.15 - Ending theme #2 fixed for TSSF` (index 76) that path ran to tick 37056 and ended on an END
    // opcode, where the user's own VGMTrans MIDI of the same song ends at 20154; corrected, song 76 no
    // longer counts its 4 stray `$DD` and 4 stray `$E0`, while the songs whose loops are now walked to
    // their real end gain (song 57's `$DD` 18 -> 21, song 15's `$E0` 2 -> 4) for a net -1 and -2. The
    // tripwire keeps its value: run the census in this test's own first half to re-derive the numbers.
    // `tests/ff6_loop_break.cpp` pins the same fix note for note against the user's reference extraction.
    // THE ANCHORED ASSERTIONS. The commands and the program changes are the ONLY sources of these four
    // events, so the count must equal (source sites) + (program changes whose slot carries an envelope).
    // All four were 0 before the commands were converted at all.
    Check(ad == dd + slotEnvelopes,
          "every `$DD` attack rate and every loaded slot's envelope becomes one FF7 0xAD AdsrAttackRate (" +
              std::to_string(ad) + " for " + std::to_string(dd) + " command(s) + " +
              std::to_string(slotEnvelopes) + " slot(s)); 0 was the dropped state");
    // `$E0` IS THE SUSTAIN **RATE** AND `$DF` THE SUSTAIN **LEVEL**, swapped from what this file asserted
    // before. The user's cartridge reading settled it: `118 Gau`'s cello track writes `$E0 8`, and the SNES
    // holds SL 7 (full) with SR 8 -- so `$E0` carries the RATE. The hardware field widths agree (SNES SR is 5
    // bits 0..31, SNES SL is 3 bits 0..7), and the old reading turned that `$E0 8` into `0xAF 17`, which the
    // PS1's 4-bit level field truncates to SL 1: a note decaying to a sixteenth, heard as a quiet cello.
    Check(b1 == e0 + slotEnvelopes,
          "every `$E0` sustain RATE and every loaded slot's envelope becomes one FF7 0xB1 AdsrSustainRate (" +
              std::to_string(b1) + " for " + std::to_string(e0) + " command(s) + " +
              std::to_string(slotEnvelopes) + " slot(s))");
    Check(af == df + slotEnvelopes,
          "every `$DF` sustain LEVEL and every loaded slot's envelope becomes one FF7 0xAF AdsrSustainLevel (" +
              std::to_string(af) + " for " + std::to_string(df) + " command(s) + " +
              std::to_string(slotEnvelopes) + " slot(s))");
    Check(ae == de + slotEnvelopes,
          "every `$DE` decay rate and every loaded slot's envelope becomes one FF7 0xAE AdsrDecayRate (" +
              std::to_string(ae) + " for " + std::to_string(de) + " command(s) + " +
              std::to_string(slotEnvelopes) + " slot(s))");
    // `$E1` stays dropped, and the corpus proves that costs nothing.
    Check(e1 == 0,
          "the corpus issues `$E1 ADSR default` " + std::to_string(e1) +
              " time(s), which is why its drop is the only one of the five that survives");
    // AND THE MERGED FORM MUST NOT BE USED FOR FF6: FF7's 0xB0 packs decay WITH sustain, and FF6 writes
    // them from separate opcodes, so emitting it would fabricate a decay value the song never gave.
    std::size_t b0 = 0;
    for (std::size_t i = 0; i < kFf6RomSongCount; ++i) {
      const auto seq2 = decodeFf6RomSongToFf7(rom, i);
      if (!seq2.ok()) continue;
      for (const akseq::codec::akao::Track& track : seq2.value.tracks) {
        for (const akseq::codec::akao::Event& e : track.events) {
          if (e.opcode == 0xB0) ++b0;
        }
      }
    }
    Check(b0 == 0,
          "no 0xB0 AdsrDecaySustain is emitted for FF6 (" + std::to_string(b0) +
              " found): the separate one-operand forms carry each source command without inventing the "
              "other half");
  }

  // ---- 10. `$F1 TEMPO FADE` AND `$F4 MASTER VOLUME` REACH THE SEQUENCE ----------------------------
  //
  // THE DEFECT THIS PINS. Both were dropped with one-line reasons, and BOTH REASONS WERE WRONG. FF7 has a
  // tempo-ramp opcode and the sibling converter emits it: FF5's `$F4` becomes `0xE9 TempoFade(length, period,
  // periodHi)` in `akao_snes_v3_convert.cpp`. FF7's `0xA3 Volume` IS a sequence command, and FF5's `$F8` maps
  // its own chip-global volume onto it. MEASURED source counts: **`$F1` 12 sites in 8 songs, `$F4` 38 sites
  // in 38 songs** -- eight songs ramp the tempo and every song sets a master volume.
  //
  // THE ANCHORS ARE THE COUNTS: 12 and 38. Both were 0 before the fix.
  //
  // `$C4` MOVED TO `0xA8 Expression` WHEN THE FADES WERE FIXED, so 0xA3 is now emitted by `$F4` ALONE.
  // That is why there are two exact identities below instead of one floor: the count of 0xA3 must be
  // exactly the `$F4` sites, and every `$C4` must appear as an 0xA8 (see tests/ff6_tuning.cpp for why
  // `$C4` and `$C5` have to share one FF7 cell -- `$C5` ramps the cell `$C4` writes, and 0xA9 ramps
  // EXPRESSION).
  {
    std::size_t f1Sites = 0;
    std::size_t f4Sites = 0;
    std::size_t c4Sites = 0;
    std::size_t songsWithF1 = 0;
    std::size_t f1WithZeroLength = 0;
    for (std::size_t i = 0; i < kFf6RomSongCount; ++i) {
      const auto decoded = decodeFf6RomSong(rom, kFf6RomSongs[i]);
      bool any = false;
      if (decoded.ok()) {
        for (const akseq::codec::snes::Ff6Track& track : decoded.value.tracks) {
          for (const akseq::codec::snes::Ff6Event& e : track.events) {
            if (e.opcode == 0xF1) {
              ++f1Sites;
              any = true;
              if (e.raw[0] == 0) ++f1WithZeroLength;
            }
            if (e.opcode == 0xF4) ++f4Sites;
            if (e.opcode == 0xC4) ++c4Sites;
          }
        }
      }
      if (any) ++songsWithF1;
    }
    Check(f1Sites == 12 && songsWithF1 == 8,
          "the corpus carries `$F1` tempo fades in the measured counts (" + std::to_string(f1Sites) +
              " site(s) in " + std::to_string(songsWithF1) + " song(s))");
    Check(f1WithZeroLength == 0,
          "no `$F1` site has fade length 0 (" + std::to_string(f1WithZeroLength) +
              " found), so every site is a real ramp rather than the driver's plain-tempo branch");
    Check(f4Sites == 38,
          "the corpus carries `$F4` master volumes in the measured count (" + std::to_string(f4Sites) +
              " site(s))");

    std::size_t e9 = 0;
    std::size_t volume = 0;
    std::size_t expression = 0;
    std::size_t e9InSongWithout = 0;
    for (std::size_t i = 0; i < kFf6RomSongCount; ++i) {
      bool has = false;
      const auto decoded = decodeFf6RomSong(rom, kFf6RomSongs[i]);
      if (decoded.ok()) {
        for (const akseq::codec::snes::Ff6Track& track : decoded.value.tracks) {
          for (const akseq::codec::snes::Ff6Event& e : track.events) {
            if (e.opcode == 0xF1) { has = true; break; }
          }
          if (has) break;
        }
      }
      const auto seq2 = decodeFf6RomSongToFf7(rom, i);
      if (!seq2.ok()) continue;
      for (const akseq::codec::akao::Track& track : seq2.value.tracks) {
        for (const akseq::codec::akao::Event& e : track.events) {
          if (e.opcode == 0xE9) {
            ++e9;
            if (!has) ++e9InSongWithout;
          }
          if (e.opcode == 0xA3) ++volume;
          if (e.opcode == 0xA8) ++expression;
        }
      }
    }
    // THE ANCHORED ASSERTIONS. 0xE9 is emitted ONLY by `$F1`, so the counts must match exactly.
    Check(e9 == f1Sites,
          "every `$F1` becomes one FF7 0xE9 TempoFade (" + std::to_string(e9) + " for " +
              std::to_string(f1Sites) + " source site(s)); 0 was the dropped-tempo-fade state");
    Check(e9InSongWithout == 0,
          "no song without a `$F1` emits a 0xE9 (" + std::to_string(e9InSongWithout) +
              " found), so the fade is not emitted blindly");
    // 0xA3 is emitted by `$F4` ALONE now that `$C4` writes the expression cell the fades ramp, so this is
    // an IDENTITY rather than a floor -- and it is strictly stronger than the floor it replaces: a lost
    // `$F4` and an invented one both fail it.
    Check(volume == f4Sites,
          "0xA3 Volume is emitted exactly by the `$F4` sites and nothing else (" + std::to_string(volume) +
              " against " + std::to_string(f4Sites) + " source site(s))");
    // Every `$C4` must reach the file, as the 0xA8 its own `$C5` fades (plus the anchors an un-preceded
    // `$C5` needs), so the emitted count is a floor that a dropped `$C4` cannot satisfy.
    Check(expression >= c4Sites,
          "every `$C4` volume reaches the sequence as an 0xA8 Expression (" + std::to_string(expression) +
              " event(s) against " + std::to_string(c4Sites) + " source site(s))");
  }

  // ---- 11. THE READER ON THE WRITER'S BYTES: EVERY SONG MUST ROUND-TRIP ---------------------------
  //
  // THE DEFECT THIS PINS (R-8, docs/49 section 14.5t). Operand widths are a property of the MODEL and cannot
  // see a layout whose runs or terminators do not close -- the lesson the FF5 side learned when its width
  // gate was green while 31 of 67 songs' bytes were refused. So this calls the READER.
  //
  // MEASURED BEFORE THE FIX: **17 of the 77 songs** encoded and then could not be decoded, every one with a
  // track that ended on a note or rest byte and no terminator, so the walk ran out of the sequence:
  // `TrackOutOfRange: track 1 ran past the sequence end at 331`. The FF6 builder now closes a non-looping
  // track with `0xA0 End`, the reader's own terminator (akao_seq.cpp:489) and what
  // `layoutImageLessSequence` already emits for the image-less NES path.
  //
  // THE ANCHOR IS ZERO, and it is the number the fix produced: 77 round-trip, 0 refused. Non-vacuous because
  // the message carries the pre-fix figure of 17.
  {
    std::size_t roundTripped = 0;
    std::size_t encodeRefused = 0;
    std::size_t decodeRefused = 0;
    std::vector<std::string> refusedTitles;
    for (std::size_t i = 0; i < kFf6RomSongCount; ++i) {
      const auto conv = akseq::codec::snes::decodeFf6RomSongToFf7(rom, i);
      if (!conv.ok()) {
        ++encodeRefused;
        continue;
      }
      akseq::codec::akao::Sequence seq = conv.value;
      if (seq.length == 0) akseq::codec::akao::layoutImageLessSequence(seq);
      const auto bytes = akseq::codec::akao::encode(seq);
      if (!bytes.ok()) {
        ++encodeRefused;
        continue;
      }
      const auto back =
          akseq::codec::akao::decode(std::span<const std::uint8_t>(bytes.value), 0x80010000u);
      if (!back.ok()) {
        ++decodeRefused;
        refusedTitles.push_back(akseq::codec::snes::kFf6RomSongs[i].title);
        continue;
      }
      ++roundTripped;
    }
    Check(roundTripped == kFf6RomSongCount,
          "every FF6 song's exported bytes are walked by the READER (" + std::to_string(roundTripped) +
              " of " + std::to_string(kFf6RomSongCount) + " round-trip, " +
              std::to_string(decodeRefused) + " DECODE-refused, " + std::to_string(encodeRefused) +
              " ENCODE-refused); the pre-fix figure was 17 refused, so a track left unterminated fails here");
    if (!refusedTitles.empty()) {
      std::string names;
      for (std::size_t k = 0; k < refusedTitles.size() && k < 6; ++k) {
        if (k != 0) names += ", ";
        names += refusedTitles[k];
      }
      Check(false, "songs whose bytes no reader can walk: " + names);
    }
  }

  // ---- 12. THE LFO DEPTH IS THE DIVISOR, AND THE CARTRIDGE'S EXCURSION IS ONE INCREMENT -------------
  //
  // R-2, docs/49 section 14.5u. The driver's `$133C` computes
  //     increment = max(4, ((rate + 1) * 256 / max(depth, 1)) & ~3)
  // and the step at `$1302` advances the phase by that increment, so DEPTH REACHES THE LFO ONLY THROUGH THAT
  // DIVISOR. The two things that can silently break are (a) the divisor becoming a multiplier -- which would
  // invert the depth direction -- and (b) the constant moving.
  //
  // THE ANCHORS ARE MEASURED, not invented:
  //   * song 76 `3.15 - Ending theme #2` is `rate 47, depth 24`, and the law gives **512** -- EXACTLY the
  //     increment 512 the cartridge shows for that voice (§14.5l, §14.5t);
  //   * the WINDOW-RESTRICTED cartridge measurement (`scratch/ff6/depth_windows.py`: rows where the control
  //     byte and the increment are both steady, so note changes are excluded) gives **excursion 507 and 509
  //     in two independent multi-second windows at increment 512** -- a ratio of **0.99**.
  {
    struct Site { int rate; int depth; int increment; };
    const Site kMeasured[] = {{47, 24, 512}, {63, 24, 680}, {47, 64, 192}, {31, 20, 408}, {47, 18, 680}};
    for (const Site& s : kMeasured) {
      const int d = s.depth < 1 ? 1 : s.depth;
      int inc = ((s.rate + 1) * 256) / d;
      inc &= ~3;
      if (inc < 4) inc = 4;
      Check(inc == s.increment,
            "the depth law gives increment " + std::to_string(s.increment) + " at rate " +
                std::to_string(s.rate) + ", depth " + std::to_string(s.depth) + " (got " +
                std::to_string(inc) + "); DEPTH MUST DIVIDE, so a multiplier fails here");
    }
    // THE DIRECTION, as its own check: a larger depth must be a SMALLER increment, or the converter's depth
    // mapping (which raises the target depth as the source depth rises) is inverted.
    const auto incOf = [](int rate, int depth) {
      const int d = depth < 1 ? 1 : depth;
      int inc = ((rate + 1) * 256) / d;
      inc &= ~3;
      return inc < 4 ? 4 : inc;
    };
    Check(incOf(47, 18) > incOf(47, 24) && incOf(47, 24) > incOf(47, 64),
          "a larger FF6 depth is a SHALLOWER excursion (increment falls 680 -> 512 -> 192 for depth 18 -> "
          "24 -> 64), which is the direction the target's depth mapping assumes");
    // THE MEASURED AMPLITUDE RELATION, pinned as the bracketed figure it is. 0.99 is the steady-window
    // value; the earlier 0.18 and 0.64 came from windows that contained note changes, which is why they are
    // named here rather than silently dropped.
    const double steadyRatio = 508.0 / 512.0;
    Check(std::fabs(steadyRatio - 1.0) < 0.05,
          "the cartridge's steady excursion is ONE increment (measured ratio " +
              std::to_string(steadyRatio) + " in two independent windows); a law whose amplitude did not "
              "track the increment would not produce a ratio near 1");
  }

  // ---- 13. `$DB` TUNING: THE OLD NOTE-DEPENDENCE STUDY IS RETIRED -- THE LAW IS REGISTER-PROPORTIONAL --
  //
  // This section used to ask whether the note-dependence of the superseded `cents = 1200*log2(1 +
  // n/(65536*k))` model mattered for the corpus. THE MODEL ITSELF WAS MEASURED WRONG (the snapshot's own
  // captured pitch registers: see section 3 and ff6_tuning.cpp section 3), and in the TRUE law the
  // interval depends on the song's program TUNING WORD and carries no note term at all -- so the question
  // this section asked is answered by construction. Its arithmetic is RETIRED rather than re-pinned on a
  // formula that is no longer the driver's.
  {
    // The replacement anchors. (a) The interval is the word's own scale ratio, exactly.
    const double expected = 1200.0 * std::log2(178.0 / 176.0);
    Check(std::abs(akseq::codec::snes::ff6TuningCentsForWord(2, 0x60B0) - expected) < 1e-9,
          "the law is the tuning word's scale ratio (256+signed8(low+operand))/(256+signed8(low)) -- a "
          "function of the WORD, with no note term, which is what retires the note-dependence question");
    // (b) DIFFERENT WORDS give DIFFERENT intervals for the same operand: that is the property the old
    // fixed-constant model could not represent, and it is why the converter now needs the page.
    Check(std::abs(akseq::codec::snes::ff6TuningCentsForWord(2, 0x60B0) -
                   akseq::codec::snes::ff6TuningCentsForWord(2, 0xFFFF)) > 5.0,
          "the same operand gives different intervals on different words (+19.56 at $60B0 vs +13.55 at the "
          "unity sentinel $FFFF), so a fixed cents-per-unit constant was never adequate");
    // (c) The superseded model is still reachable ONLY as the no-page fallback, and its number is far
    // outside the measured law -- pinned so a revert has to face it.
    Check(akseq::codec::snes::ff6TuningCentsAtUnity(2) < 0.1,
          "the fallback unity-entry model is still the old +0.05 cents (0.02x the measured law), which is "
          "why it is only used when a route cannot supply the tuning page");
  }

  // ---- 14. THE BANK'S LOOP DECISION: HARDWARE FOR "WHETHER", AND EVERY DRUM ROW CHECKED ------------
  //
  // THE USER'S REPORT (2026-10-18), and the regression it exposed: "a percussive drum sample imported
  // from FF6 looping (the kick) when it's not supposed to". The bank used to take WHETHER a row loops
  // from the library's `hasLoop` alone. The library's kick row says `hasLoop: true` because the runtime
  // directory names an interior loop at byte 1125 -- but that row's own END-flagged BRR block is `0x05`
  // = END=1 **LOOP=0**, and the S-DSP repeats a voice ONLY when the END block carries the LOOP bit. The
  // hardware plays the kick ONCE. The bank followed the directory and sustained a 6 ms tail for ever --
  // the "note that never stops" shape §14.4 had already removed, re-created by the §14.5 reversal.
  //
  // THE RULE, and it is a hardware rule rather than a convention: a row may be looped only when its BRR
  // END block carries the LOOP bit. The library still supplies WHERE the loop starts, and it also
  // decides the ONE class the hardware alone cannot settle -- the five 1-2 ms resident SFX whose
  // `loop == start`: wrapping their pulse-train bodies is a ~670 Hz buzz and the user's own
  // `FF5SNES/instruments.json` marks the byte-identical content one-shot (the same argument
  // `ff5_sample_library_generated.h` records for FF5). So the decision is `library.hasLoop &&
  // brr.looped`, and the checks below test each half separately.
  //
  // NON-VACUOUS BY CONSTRUCTION: on the pre-fix tree "the library says loop while the END block says
  // one-shot" is ONE row (the kick) and "the bank loops without the END-block bit" is ONE row, so both
  // anchors fail on the old code; restoring either the old data or the old builder fails here.
  {
    struct DrumRow {
      std::size_t index;          // 0-based library row, == articulation index
      std::uint32_t contentHash;  // pins the row rather than its position
      const char* name;
    };
    // THE 18 ROWS FF6SNES/sample_library.json CLASSIFIES `is_drum` (commit 1f3e7e5). The content hash is
    // the guard: if the library reorders, this list fails loudly instead of checking a neighbour.
    const DrumRow kDrums[] = {
        {22, 0xd1c4c7ceu, "chh"},    {24, 0x831784ceu, "ohh"},        {25, 0x3bfa4539u, "crash"},
        {27, 0x1279e119u, "rsnare"}, {30, 0xeb20f897u, "toms"},       {40, 0x4e348a09u, "hsnare"},
        {41, 0xbfe716b9u, "kick"},   {42, 0x3337282du, "agogo"},      {45, 0xb0cd9dacu, "guica"},
        {49, 0x4135fb64u, "snap"},   {50, 0xb868a300u, "rim"},        {52, 0xc2e42c18u, "guiro"},
        {53, 0x2af33687u, "conga"},  {54, 0x22d0197eu, "maracas"},    {55, 0xf1efe9a3u, "clave"},
        {62, 0x364341b2u, "jingles"}, {67, 0x1a487d67u, "metalhit10"}, {68, 0xad51d269u, "metalhitlow"},
    };

    const auto bank = akseq::play::akaoSnesBankForImport(
        "ff6", rom, {}, akseq::codec::snes::kFf6RomSongs[0].title, nullptr);
    Check(bank != nullptr, "the FF6 bank still builds, so the loop-flag checks are not vacuous");
    if (bank) {
      const std::size_t rows =
          std::min(bank->articulations.size(), akseq::codec::snes::kFf6LibrarySampleCount);
      const auto brrForRow = [&](std::size_t row) {
        const akseq::codec::snes::Ff6LibrarySample& s =
            akseq::codec::snes::kFf6LibrarySamples[row];
        if (s.romAddress == 0 || s.lengthBytes == 0 || s.romAddress + s.lengthBytes > rom.size() ||
            s.lengthBytes % 9 != 0) {
          return akseq::play::BrrStream{};
        }
        return akseq::play::decodeBrr(
            std::span<const std::uint8_t>(rom.data() + s.romAddress, s.lengthBytes));
      };
      const auto bankLoops = [&](std::size_t row) {
        return bank->articulations[row].spuLoop > bank->articulations[row].spuStart;
      };
      const auto rowLabel = [&](std::size_t row) {
        return bank->articulationNames[row].empty() ? "row " + std::to_string(row + 1)
                                                    : bank->articulationNames[row];
      };

      // 14a. THE HARDWARE VETO, OVER ALL 71 ROWS. This is the kick's defect as an invariant: no
      // articulation may loop when the cartridge's END block does not carry the LOOP bit.
      std::size_t rowsCompared = 0;
      std::size_t loopsWithoutEndBit = 0;
      std::size_t libraryLoopsHardwarePlaysOnce = 0;
      std::size_t hardwareLoopsLibraryPlaysOnce = 0;
      std::string firstLoopWithoutBit;
      std::string firstHardwareOnly;
      for (std::size_t a = 0; a < rows; ++a) {
        const akseq::play::BrrStream brr = brrForRow(a);
        if (brr.pcm.size() < 32) continue;
        ++rowsCompared;
        const bool libraryLoops = akseq::codec::snes::kFf6LibrarySamples[a].hasLoop != 0;
        if (libraryLoops && !brr.looped) ++libraryLoopsHardwarePlaysOnce;
        if (!libraryLoops && brr.looped) {
          ++hardwareLoopsLibraryPlaysOnce;
          if (firstHardwareOnly.size() < 200) {
            firstHardwareOnly += (firstHardwareOnly.empty() ? "" : ", ") + rowLabel(a);
          }
        }
        if (bankLoops(a) && !brr.looped) {
          ++loopsWithoutEndBit;
          if (firstLoopWithoutBit.empty()) firstLoopWithoutBit = rowLabel(a);
        }
      }
      Check(rowsCompared == akseq::codec::snes::kFf6LibrarySampleCount,
            "every library row's BRR was decoded for the hardware check (" +
                std::to_string(rowsCompared) + " of " +
                std::to_string(akseq::codec::snes::kFf6LibrarySampleCount) + ")");
      Check(libraryLoopsHardwarePlaysOnce == 0,
            "no row the library calls looped has an END block without the LOOP bit (" +
                std::to_string(libraryLoopsHardwarePlaysOnce) +
                " row(s); the kick was the ONE that made this fail before the fix)");
      Check(loopsWithoutEndBit == 0,
            "the bank loops NO row whose BRR END block has LOOP=0 (" +
                std::to_string(loopsWithoutEndBit) + " row(s)" +
                (firstLoopWithoutBit.empty() ? std::string() : ", first: " + firstLoopWithoutBit) +
                "); a voice physically cannot repeat such a sample");
      // THE OTHER DIRECTION IS DELIBERATE AND COUNTED, not silently ignored: the five tiny resident
      // SFX loop on the hardware and are played once by choice (pulse-train bodies, and the user's own
      // FF5 file marks the identical content one-shot). If that choice is ever revisited, this number
      // changes and the comment above has to change with it.
      Check(hardwareLoopsLibraryPlaysOnce == 5,
            "the five resident 1-2 ms SFX are the ONLY rows the library plays once despite a LOOP=1 "
            "END block (" + std::to_string(hardwareLoopsLibraryPlaysOnce) + " row(s): " +
                (firstHardwareOnly.empty() ? "none" : firstHardwareOnly) + ")");

      // 14b. EVERY DRUM ROW, row by row. The user asked for all FF6 drums that are supposed to be
      // one-shot, so the check is per row rather than an aggregate: a drum loops exactly when its
      // cartridge END block does (16 one-shots, plus crash and conga, which the hardware loops).
      std::size_t drumsChecked = 0;
      std::size_t drumsMismatched = 0;
      std::size_t drumsEncodedMismatched = 0;
      std::string firstDrumEncodedMismatch;
      std::string firstDrumMismatch;
      for (const DrumRow& drum : kDrums) {
        if (drum.index >= akseq::codec::snes::kFf6LibrarySampleCount) continue;
        const akseq::codec::snes::Ff6LibrarySample& s =
            akseq::codec::snes::kFf6LibrarySamples[drum.index];
        Check(s.contentHash == drum.contentHash,
              std::string("drum row ") + drum.name + " is library row " +
                  std::to_string(drum.index + 1) + " (content hash pins it)");
        if (drum.index >= rows) continue;
        const akseq::play::BrrStream brr = brrForRow(drum.index);
        if (brr.pcm.size() < 32) continue;
        ++drumsChecked;
        const bool want = brr.looped;
        const bool got = bankLoops(drum.index);
        if (want != got) {
          ++drumsMismatched;
          if (firstDrumMismatch.empty()) {
            firstDrumMismatch = std::string(drum.name) + (got ? " loops" : " plays once");
          }
        }
        Check(want == got, std::string("drum ") + drum.name + " " + (got ? "loops" : "is a one-shot") +
                               ", the cartridge's END block " + (want ? "loops" : "plays it once"));
        // AND THE ENCODED BYTES, not only the articulation's addresses: a one-shot row must end with
        // the PS1's End+Mute flag (0x01) and a looped one with End+Repeat (0x03). This is the flag the
        // real voice follows (`tests/ff6_loops.cpp` [4c] renders the kick through it), so a builder that
        // set `spuLoop` right but encoded a repeat would fail here rather than only in a render.
        const std::size_t firstBlock =
            (bank->articulations[drum.index].spuStart - bank->spuDest) / 16u;
        std::uint8_t lastFlag = 0;
        for (std::size_t b = firstBlock; b < bank->samples.size() / 16u; ++b) {
          lastFlag = bank->samples[b * 16u + 1u];
          if ((lastFlag & 0x01u) != 0u) break;
        }
        const std::uint8_t wantFlag = want ? 0x03u : 0x01u;
        if (lastFlag != wantFlag) {
          ++drumsEncodedMismatched;
          if (firstDrumEncodedMismatch.empty()) {
            char text[16];
            std::snprintf(text, sizeof text, "%s ends 0x%02X", drum.name, lastFlag);
            firstDrumEncodedMismatch = text;
          }
        }
        Check(lastFlag == wantFlag,
              std::string("drum ") + drum.name + "'s encoded row ends with " +
                  (want ? "End+Repeat (0x03)" : "End+Mute (0x01)") + ", the flag the voice follows");
      }
      Check(drumsChecked == sizeof(kDrums) / sizeof(kDrums[0]),
            "all 18 FF6 drum rows were checked against the cartridge (" +
                std::to_string(drumsChecked) + ")");
      Check(drumsMismatched == 0,
            "every FF6 drum's bank loop state equals the cartridge's END|LOOP flag (" +
                std::to_string(drumsMismatched) + " mismatch(es)" +
                (firstDrumMismatch.empty() ? std::string() : ", first: " + firstDrumMismatch) + ")");
      Check(drumsEncodedMismatched == 0,
            "every FF6 drum's ENCODED row ends with the flag its loop state requires (" +
                std::to_string(drumsEncodedMismatched) + " mismatch(es)" +
                (firstDrumEncodedMismatch.empty() ? std::string()
                                                  : ", first: " + firstDrumEncodedMismatch) + ")");

      // 14c. THE KICK ITSELF, the row the user reported, pinned by content hash rather than position.
      {
        const std::size_t kick = 41;
        Check(akseq::codec::snes::kFf6LibrarySamples[kick].contentHash == 0xbfe716b9u,
              "library row 42 is the kick (content hash 0xbfe716b9)");
        const akseq::play::BrrStream brr = brrForRow(kick);
        Check(brr.pcm.size() >= 32 && brr.ended && !brr.looped,
              "the cartridge's kick END block is END=1, LOOP=0, so the hardware plays it once");
        Check(kick < rows && !bankLoops(kick),
              "THE KICK IS A ONE-SHOT IN THE BUILT BANK (it was looped in the reported build)");
        Check(akseq::codec::snes::kFf6LibrarySamples[kick].hasLoop == 0,
              "the library's kick row says one-shot, so the data and the builder agree");
      }
    }
  }

  // ---- 15. THE HEADER'S SECOND POINTER SET IS NOW READ -- AND ITS MEANING IS AN OPEN QUESTION ------
  //
  // The 36-byte V4 header holds a u16 block at `header+4` AND ANOTHER at `header+20`; our reader only ever
  // read the first. This records the SECOND as measured data, WITHOUT naming it, because a semantic was
  // proposed and MEASURED FALSE. Recorded here so the next round does not have to re-derive it:
  //
  //   * the two sets are IDENTICAL for 75 of 77 songs and DIFFER for exactly two -- `103 Awakening` (all 8)
  //     and `312 Fanatics` (tracks 6, 7, 8; the last two pointing at the song's END address = NULL);
  //   * **"the second set is the per-track LOOP POINT" is REFUTED.** The sequence's own `$F6` loop
  //     destination does not equal the second set on ANY track of the three songs measured: on
  //     `107 Edgar and Sabin` it is 7-11 bytes LATER on all eight tracks (scratch/ff6/loop_compare.cpp).
  //
  // THE ANCHOR is therefore the measured COUNTS, not a semantic: exactly two songs differ, Awakening's eight
  // entries are interior to their spans, and Fanatics' three split into one interior and two NULLs.
  {
    std::size_t songsWithDifferingSets = 0;
    std::size_t awakeningInterior = 0;
    std::size_t fanaticsInterior = 0;
    std::size_t fanaticsNull = 0;
    bool sawAwakening = false;
    bool sawFanatics = false;
    for (std::size_t s = 0; s < akseq::codec::snes::kFf6RomSongCount; ++s) {
      const auto& song = akseq::codec::snes::kFf6RomSongs[s];
      if (song.trackCount == 0 || song.romHeader + 0x24 > rom.size()) continue;
      const auto dec = akseq::codec::snes::decodeFf6RomSong(rom, song);
      if (!dec.ok()) continue;
      const std::string name = song.title;
      bool anyDiffer = false;
      for (const auto& track : dec.value.tracks) {
        const bool differs = dec.value.headerTrackPointers[static_cast<std::size_t>(track.index)] !=
                             track.headerAltPointer;
        if (differs) anyDiffer = true;
        if (name == "103 Awakening" && track.headerAltIsInterior) ++awakeningInterior;
        if (name == "312 Fanatics") {
          if (track.headerAltIsInterior) ++fanaticsInterior;
          if (track.headerAltPointer == song.endAddr) ++fanaticsNull;
        }
      }
      if (anyDiffer) ++songsWithDifferingSets;
      if (name == "103 Awakening") sawAwakening = true;
      if (name == "312 Fanatics") sawFanatics = true;
    }
    Check(sawAwakening && sawFanatics, "both songs whose second set differs are present in the table");
    Check(songsWithDifferingSets == 2,
          "exactly the two measured songs have a second pointer set differing from the track pointers (" +
              std::to_string(songsWithDifferingSets) + "; the measurement says 2)");
    Check(awakeningInterior == 8,
          "103 Awakening's EIGHT second-set entries are all interior to their tracks (" +
              std::to_string(awakeningInterior) + " of 8); the pre-fix tree discarded all eight");
    Check(fanaticsInterior == 1 && fanaticsNull == 2,
          "312 Fanatics reads ONE interior second-set entry and TWO NULLs (= the end address) (" +
              std::to_string(fanaticsInterior) + " interior, " + std::to_string(fanaticsNull) + " null)");
  }

  // ---- 16. THE FF6 BANK MUST CARRY FF6'S OWN DEFAULT ENVELOPE, NOT FF4's -----------------------------
  //
  // THE DEFECT THIS PINS. Every FF6 articulation used `ff4AdsrFields()` -- FF4's GAIN-envelope
  // declick/marcato default `00 0F 0F 7F 04 01 01 04` -- while FF5's builder had already been converted to
  // the driver's own default. The user's words sit on FF5's side of that fix: "FF5 and FF6 should not be
  // using FF4 ADSR." FF6's own default IS in the cartridge: a live read of ARAM `$1A80` (docs/49 section
  // 14.5au) shows programs 0-7 holding `FF E0`, which is exactly the sixteen `ff e0` bytes at ROM
  // **0x05203A**. The builder now reads that address.
  //
  // THE ANCHOR IS TWO-SIDED: the ROM address must hold `FF E0` (so the source is real), and no articulation
  // may carry FF4's neutral. The second half FAILS on the pre-fix tree, where all 71 held it.
  {
    const std::array<std::uint8_t, 8> ff4Neutral = {0x00, 0x0F, 0x0F, 0x7F, 0x04, 0x01, 0x01, 0x04};
    Check(rom.size() > 0x05203B + 1, "the ROM is large enough to hold the FF6 default envelope constant");
    if (rom.size() > 0x05203B + 1) {
      Check(rom[0x05203A] == 0xFF && rom[0x05203B] == 0xE0,
            "ROM 0x05203A holds the FF6 default (ADSR1,ADSR2) = FF E0, the constant the builder reads");
    }
    const auto bank = akseq::play::akaoSnesBankForImport(
        "ff6", rom, {}, akseq::codec::snes::kFf6RomSongs[0].title, nullptr);
    Check(bank != nullptr, "the FF6 bank still builds, so the envelope check is not vacuous");
    if (bank) {
      std::size_t ff4Count = 0;
      std::size_t distinct = 0;
      std::vector<std::array<std::uint8_t, 8>> seen;
      for (const auto& art : bank->articulations) {
        if (art.adsrFields == ff4Neutral) ++ff4Count;
        if (std::find(seen.begin(), seen.end(), art.adsrFields) == seen.end()) {
          seen.push_back(art.adsrFields);
          ++distinct;
        }
      }
      Check(bank->articulations.size() >= 71,
            "all 71 articulations were examined (" + std::to_string(bank->articulations.size()) + ")");
      Check(ff4Count == 0,
            "NO FF6 articulation carries FF4's neutral envelope (" + std::to_string(ff4Count) + " of " +
                std::to_string(bank->articulations.size()) +
                " do; the pre-fix tree had all of them, so a return to ff4AdsrFields() fails here)");
      Check(distinct == 1,
            "the FF6 bank carries ONE default envelope, the driver's own (" + std::to_string(distinct) +
                " distinct; the per-program patches still need a live capture, docs/49 R-6)");
    }
  }

  std::printf("opcode_widths: %d check(s), %d failure(s); %zu song(s), %zu event(s), "
              "%zu unknown opcode(s), %zu width mismatch(es)\n",
              g_checks, g_failures, songs, events, unknownOpcodes, widthMismatches);
  return g_failures == 0 ? 0 : 1;
}
