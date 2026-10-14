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
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v4_convert.h"
#include "akseq/codec/snes/akao_snes_v4_rom.h"
#include "akseq/codec/snes/ff6_rom_songs_generated.h"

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

  // ---- 3. FF6's $DB TUNING IS NOW CONVERTED, ON A SCALE DERIVED FROM THE DRIVER ---------------------
  //
  // This check used to assert the DROP ("no FF6 $DB becomes an FF7 0xD8 event while the scale is
  // unestablished"). The scale IS established now, from the driver's own arithmetic, so the assertion is
  // REPLACED rather than deleted -- exactly as the old comment instructed.
  //
  // THE SCALE, and where it comes from. FF6's handler at ARAM $174E is `d5 60 f7` / `6f`: one operand byte
  // stored as the LOW byte of `$F760+x`. Its high byte is zeroed at voice init and by `$D3`, and nothing on
  // the music path increments it. The pitch routine at ARAM $0554 then does a CARRY-AWARE 16-bit add of
  // `$F740+x` and `$F760+x` (`mov a !$f740+x` / `clrc` / `adc a !$f760+x` / `push psw` / ... / `mov a
  // !$f741+x`). So `$DB n` adds `n/65536` OF THE PITCH REGISTER, and at the table's unity entry (4096) that
  // is `1200*log2(1 + n/65536)` = **0.293 cents per unit**.
  //
  // FF7's 0xD8 is a signed byte in sixteenths of a semitone (6.25 cents per unit), so the conversion is
  // `units = round(cents/6.25)`. MEASURED over the corpus: 15 commands in 8 songs with FOUR distinct
  // operands -- 1 x2, 2 x9, 4 x1, 254 x3 -- i.e. +0.03, +0.05, +0.11 and +6.70 cents. The three small ones
  // round to zero units and emit NOTHING (a zero-unit tuning event would be a real command that does
  // nothing, and the driver's own `$D3` is the way to clear one); only operand 254 reaches one unit.
  //
  // WHY IT COUNTS THE RAW COMMAND FIRST. The decoder's `$DB` case advances past the operand and emits no
  // event of its own, so a check that only counted 0xD8 events would pass whether the converter converted
  // the tuning or never saw it -- the same vacuous-check trap as `--ui-strings en`/`ja` (AGENTS.md §5).
  // The raw floor is asserted alongside, and MEASURED the corpus really exercises the path.
  {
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
          for (const akseq::codec::snes::Ff6Event& ev : track.events) {
            if (ev.opcode != 0xDB) continue;
            ++rawTuningCommands;
            any = true;
            // The operand's own arithmetic: does it ask for a pitch change the target can express?
            const long units =
                std::lround(akseq::codec::snes::ff6TuningCentsAtUnity(ev.raw[0]) /
                            akseq::codec::snes::kFf7TuningCentsPerUnit);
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
    Check(zeroOperandCommands > 0,
          "at least one $DB operand rounds to zero FF7 units, so the skip path is exercised (" +
              std::to_string(zeroOperandCommands) + " of " + std::to_string(rawTuningCommands) + ")");
    // THE CONVERSION, asserted as a count rather than as a value per site: every operand whose arithmetic
    // asks for a non-zero interval must produce exactly one event, and every zero-unit operand none.
    Check(tuningEvents == nonZeroOperandCommands,
          "every $DB whose arithmetic asks for a non-zero interval becomes one FF7 0xD8 Tuning event (" +
              std::to_string(tuningEvents) + " event(s) for " +
              std::to_string(nonZeroOperandCommands) + " non-zero operand(s), in " +
              std::to_string(songsWithTuningEvents) + " song(s))");
    // And the bytes that reach the wire must be the quantisation the header documents: 254 -> 1 unit.
    Check(akseq::codec::snes::ff6TuningCentsAtUnity(254) > 6.0 &&
              akseq::codec::snes::ff6TuningCentsAtUnity(254) < 7.0,
          "operand 254 asks for about 6.7 cents, i.e. one FF7 unit of 6.25");
    Check(std::lround(akseq::codec::snes::ff6TuningCentsAtUnity(2) /
                      akseq::codec::snes::kFf7TuningCentsPerUnit) == 0,
          "operand 2 asks for 0.05 cents, which the target cannot express, so it emits nothing");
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

  // ---- 6. THE LFO RATE LAW, ANCHORED ON THE CARTRIDGE MEASUREMENT --------------------------------
  //
  // THE DEFECT THIS PINS. docs/50 §2.1 pinned `f = increment x 36.8664 / 512` on ONE anchor (depth 255,
  // rate 0 -> 0.144 Hz). MEASURED on the cartridge at 1.000 rows per emulated frame
  // (`scratch/ff6/lfo_cells.py`, `$F8C0+x` sampled once per frame for 40 s): **increment 512 gives
  // 0.4847 Hz**, half period 62 frames at 60.0988 fps -- and the `/512` form predicts 36.87 Hz for that
  // voice, 76x the measurement. The corpus's own ledger showed the consequence: 299 of 300 sites clamped.
  //
  // THE LAW NOW: `f = increment x kFf6LfoStepHz / (2 x 65536)`, `kFf6LfoStepHz` fixed by the measurement.
  // The third check below is the one that fails if the constant ever drifts back to the 36.87 Hz timer.
  {
    const double measuredHz = 0.4847;
    const double lawHz =
        512.0 * akseq::codec::snes::kFf6LfoStepHz / akseq::codec::snes::kFf6LfoPhaseWord;
    Check(std::fabs(lawHz - measuredHz) / measuredHz < 0.01,
          "the LFO law reproduces the CARTRIDGE measurement (increment 512 -> " + std::to_string(lawHz) +
              " Hz against the measured 0.4847, within 1 %)");
    Check(std::fabs(akseq::codec::snes::kFf6LfoPhaseWord - 131072.0) < 0.5,
          "the LFO phase word is 2 x 65536, because the driver's triangle negates at each half period");
    Check(akseq::codec::snes::kFf6LfoStepHz > 100.0 && akseq::codec::snes::kFf6LfoStepHz < 200.0,
          "the LFO step rate is the MEASURED one (~124 Hz), not the 36.87 Hz timer -- a reading of 36.87 "
          "means the law has been reverted to the anchor the measurement contradicts");
  }

  // ---- 7. THE CORPUS'S EMITTED LFO RATES SIT INSIDE THE TARGET'S GRID ------------------------------
  {
    std::size_t lfoSites = 0;
    std::size_t clampedSites = 0;
    for (std::size_t i = 0; i < kFf6RomSongCount; ++i) {
      const auto decoded = decodeFf6RomSong(rom, kFf6RomSongs[i]);
      if (!decoded.ok()) continue;
      for (const akseq::codec::snes::Ff6Track& track : decoded.value.tracks) {
        for (const akseq::codec::snes::Ff6LfoSetting& lfo : track.vibrato) {
          ++lfoSites;
          const auto c = akseq::codec::snes::ff6ConvertLfoRateWithDepth(lfo.rate, lfo.depth);
          if (c.clamped) ++clampedSites;
        }
      }
    }
    Check(lfoSites > 250,
          "the corpus really carries vibrato sites (" + std::to_string(lfoSites) +
              "); the clamp check below is vacuous without them");
    // MEASURED after the fix: 0 of 300; the PRE-fix figure was 299 of 300. The bound is deliberately
    // loose so this reports a regression to that scale rather than pinning today's number.
    Check(clampedSites * 10 < lfoSites,
          "the corrected law leaves the corpus's emitted LFO rates inside the target's grid (" +
              std::to_string(clampedSites) + " of " + std::to_string(lfoSites) +
              " clamped; the pre-fix figure was 299, so a return to that scale fails here)");
  }

  std::printf("opcode_widths: %d check(s), %d failure(s); %zu song(s), %zu event(s), "
              "%zu unknown opcode(s), %zu width mismatch(es)\n",
              g_checks, g_failures, songs, events, unknownOpcodes, widthMismatches);
  return g_failures == 0 ? 0 : 1;
}
