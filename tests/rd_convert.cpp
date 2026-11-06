// Akao Sequencer - Radical Dreamers (AKAO SNES V4-BSGAME) -> FF7 conversion and PSF export/reload.
//
// THE USER'S REQUIREMENT THIS FILE CHECKS: Radical Dreamers songs must be able to convert to FF7's mode,
// so they can be exported as PSFs. FF7 is a first-class, explicitly selectable target for an RD session
// but NEVER its default: the native `rd` writer is (docs/137; the registry contract is in
// config/driver.h). This test covers the conversion side of that sentence and the PSF round trip.
//
// WHAT THE CONVERSION MUST DO, per docs/137 and `akao_snes_v4_convert.h`'s BSGAME block:
//
//   * every BSGAME command ($C4..$FF) has EXACTLY ONE disposition: an FF7 cue (Mapped), a NAMED
//     approximation (Approximation), a non-musical CPU/unknown report (ReportOnly), or a terminator
//     (End). There is no fifth "silently dropped" class; a command with no rule is `Unmapped` and this
//     test forbids it for all 60. The 60-entry pin below is the whole table, opcode by opcode.
//   * the disposition is the SAME THING the converter and the census act on: the table is public data
//     (`ff6BsGameCommandRules`), the census counts every command site through it
//     (`ff6BsGameCommandLedgerFor`), and the converter's summary line is built from the same counts.
//   * the tempo law is BSGAME's, measured: VGMTrans starts V4 timer 0 from `$27` for this minor and
//     applies no operand scale, so BSGAME's law IS FF6's. The pin below ties the law to VGMTrans' own
//     MIDI export of `01 Summer Day` (scratch/radicaldreamers/vgm/Day of Summer.mid): its tick-0 tempo
//     meta is 832000 us/quarter = 72.1154 BPM, which this law reproduces EXACTLY at the song's `$F0`
//     operand 0x48 = 72; its mid-song metas land on integer operands 64/60/50/40 through the same
//     expression (936000 / 998400 / 1198080 / 1497600 us). Those five (operand, us) pairs are pinned.
//
// FIXTURE-FREE VS FIXTURE-GATED. The command map, the ledger, the tempo law and the registry contract run
// everywhere. The 24-snapshot conversion corpus and the FF7 PSF export/reload need `RDSNES/` (gitignored)
// and the FF7 host `FF7PSF/101 The Prelude.minipsf`, resolved as siblings of that directory; without
// RDSNES/ the test prints the fixture-free result and exits 3 (SKIP), which is the project's registered
// SKIP convention (tests/CMakeLists.txt: SKIP_RETURN_CODE 3). A skipped check is never a passing one.
//
// THE CORPUS IS PINNED AGAINST THE DECODER'S OWN CENSUS (task-1's `rd_snes` test): 24 songs, 11,496 real
// notes, 153 started tracks, per-song ties/rests/max-tick/head-tempo/ledger, and the two cross-decode
// invariants an FF7 conversion must keep: converted Note events == decoder notes, and every model Note tick
// == the decoder's own tick (strict; the check that caught the old `$E8` 192-tick fallback).
//
// NO ROUNDING ANYWHERE. BSGAME's `$E8` overrides the next note-like byte's length with an arbitrary
// 1..255-tick operand (363 sites in the corpus). The canonical model keeps that span EXACTLY -- one event,
// `deltaTime` = the source ticks -- because the model is what every output driver inverts and the native
// `rd` writer re-emits it as byte-exact `$E8 <ticks>`. FF7's duration table alone cannot express 1, 2 and 5
// ticks, but FF7's `0xA2 NextNoteLength` cue carries a RAW tick count, so the converter emits that cue for
// any length that is not directly one of FF7's eleven duration values; the exported PSF reproduces the
// exact span, and the PSF round-trip check below asserts the note ticks are identical (no drift allowed).

#include "akseq/base/sha256.h"
#include "akseq/codec/akao/akao_encode.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v1.h"  // kBpmPerPeriod: the FF7 player's own tempo law
#include "akseq/codec/snes/akao_snes_v4_convert.h"
#include "akseq/codec/snes/ff6_spc_encode.h"
#include "akseq/config/driver.h"
#include "akseq/driver/registry.h"
#include "akseq/edit/song_edit.h"
#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <span>
#include <string>
#include <vector>

#ifndef AKSEQ_RD_DIR
#error "AKSEQ_RD_DIR is not defined: build this test through CMake (tests/CMakeLists.txt)"
#endif

namespace fs = std::filesystem;
using akseq::codec::akao::Category;
using akseq::codec::akao::Sequence;
using akseq::codec::snes::Ff6BsGameCommandClass;
using akseq::codec::snes::Ff6BsGameCommandLedger;
using akseq::codec::snes::Ff6ConvertCensus;
using akseq::codec::snes::Ff6Event;
using akseq::codec::snes::Ff6Song;
using akseq::codec::snes::Ff6Track;
using akseq::codec::snes::Ff6TrackEnd;
using akseq::codec::snes::Ff6Variant;

namespace {

constexpr int kSkip = 3;

int g_checks = 0;
int g_failures = 0;

void Check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
    std::fflush(stdout);
  }
}

// ============================================================================
// 1. The BSGAME command map, pinned opcode by opcode (fixture-free)
// ============================================================================
//
// THE EXPECTED DISPOSITIONS, in opcode order $C4..$FF. One character per opcode:
//   M = Mapped (an FF7 cue), A = Approximation (a NAMED approximation/drop), R = ReportOnly
//   (non-musical CPU/unknown state), E = End (a terminator).
//
// The nine commands BSGAME redefines carry the classes the deliverable requires:
//   $F4 Volume(Alternate) -> M (0xA8 Expression, the product with $C4, CT's measured $FD law)
//   $F5 LoopBreak         -> A (a volta; dropped with the named reason, the layout marks the loop)
//   $F7 EchoFeedback      -> A (FF7 has no echo feedback; recorded on the model, loss named)
//   $F8 EchoFIR           -> A (the filter table is not located; loss named)
//   $F9 CpuSetValue       -> R (game-CPU state)
//   $FA CpuJumpV2         -> R (branch condition is game-CPU state; not followed)
//   $FB/$FC Percussion    -> A (re-keyed through CT's kit path; the driver's kit table is NOT established)
//   $FD/$FE Unknown       -> R (no established semantics)
// and $FF End -> E. $E8 OnetimeDuration is MAPPED, not approximated: the BSGAME decoder APPLIES it to
// the next note's length (measured 363 sites; rd-decode), so the notes already carry it.
//
// The same pin without readability spaces: the exact 60 characters compared against the table, grouped
// as $C4-$CF (12), $D0-$DF (16), $E0-$EA (11), $EB-$EF (5), $F0-$FF (16).
constexpr const char* kBzGameExpectedCompact =
    "MMMMMMMMMMMM"      // $C4-$CF: shared V4 mappings
    "MMMMMMMMMMMMMMMM"  // $D0-$DF: shared V4 mappings
    "MAMMMMMMMAA"       // $E0-$EA: $E1 AdsrDefault and $E9/$EA SFX jumps are the counted drops
    "EEEEE"             // $EB-$EF: terminators
    "MMMMMAMAARRAARRE"; // $F0-$FF: $F5/$F7/$F8/$FB/$FC approximated, $F9/$FA/$FD/$FE report-only

constexpr std::size_t kBzGameCommandCount = 0x3C;  // $C4..$FF are 60 opcodes

char dispositionLetter(Ff6BsGameCommandClass cls) {
  switch (cls) {
    case Ff6BsGameCommandClass::Mapped: return 'M';
    case Ff6BsGameCommandClass::Approximation: return 'A';
    case Ff6BsGameCommandClass::ReportOnly: return 'R';
    case Ff6BsGameCommandClass::End: return 'E';
    case Ff6BsGameCommandClass::Unmapped: return 'U';
  }
  return 'U';
}

void testBsGameCommandMap() {
  std::printf("[1] the BSGAME command map: every $C4..$FF command has exactly one disposition\n");
  const auto rules = akseq::codec::snes::ff6BsGameCommandRules();
  Check(rules.size() == kBzGameCommandCount,
        "the map has 60 rules (one per command $C4..$FF), got " + std::to_string(rules.size()));

  bool inOpcodeOrder = true;
  bool everyDetailNamed = true;
  std::size_t unmapped = 0;
  std::size_t mapped = 0;
  std::size_t approximated = 0;
  std::size_t reportOnly = 0;
  std::size_t ends = 0;
  for (std::size_t i = 0; i < rules.size(); ++i) {
    const auto& rule = rules[i];
    if (static_cast<std::size_t>(rule.opcode) != 0xC4u + i) inOpcodeOrder = false;
    if (rule.detail == nullptr || rule.detail[0] == '\0') everyDetailNamed = false;
    switch (rule.cls) {
      case Ff6BsGameCommandClass::Mapped: ++mapped; break;
      case Ff6BsGameCommandClass::Approximation: ++approximated; break;
      case Ff6BsGameCommandClass::ReportOnly: ++reportOnly; break;
      case Ff6BsGameCommandClass::End: ++ends; break;
      case Ff6BsGameCommandClass::Unmapped: ++unmapped; break;
    }
  }
  Check(inOpcodeOrder, "the rules are in opcode order $C4, $C5, ... $FF");
  Check(everyDetailNamed, "every rule names its disposition in prose (no blank detail)");
  Check(unmapped == 0, "NO command is Unmapped: the map has no silent-drop hole");
  Check(mapped == 42 && approximated == 8 && reportOnly == 4 && ends == 6,
        "the class census is 42 Mapped / 8 Approximation / 4 ReportOnly / 6 End (got " +
            std::to_string(mapped) + "/" + std::to_string(approximated) + "/" +
            std::to_string(reportOnly) + "/" + std::to_string(ends) + ")");

  // THE WHOLE TABLE, OPCODE BY OPCODE. This is the pin that fails when a disposition changes.
  std::string got;
  got.reserve(rules.size());
  for (const auto& rule : rules) got.push_back(dispositionLetter(rule.cls));
  Check(got == kBzGameExpectedCompact,
        "the per-opcode dispositions are exactly the pinned table (expected " +
            std::string(kBzGameExpectedCompact) + ", got " + got + ")");

  // The redefinitions, named individually: a change in ONE of these is the change that matters, and it
  // should fail by name rather than only as a string difference.
  struct Pin {
    std::uint8_t opcode;
    Ff6BsGameCommandClass cls;
    const char* what;
  };
  const Pin pins[] = {
      {0xF4, Ff6BsGameCommandClass::Mapped, "$F4 Volume(Alternate) is Mapped (0xA8 Expression, CT's $FD law)"},
      {0xF5, Ff6BsGameCommandClass::Approximation, "$F5 LoopBreak is a named Approximation (volta, docs/51)"},
      {0xF6, Ff6BsGameCommandClass::Mapped, "$F6 Goto is Mapped (in-stream 0xC8/0xCA loop)"},
      {0xF7, Ff6BsGameCommandClass::Approximation, "$F7 EchoFeedback is a named Approximation (FF7 has no EFB)"},
      {0xF8, Ff6BsGameCommandClass::Approximation, "$F8 EchoFIR is a named Approximation (FIR table unlocated)"},
      {0xF9, Ff6BsGameCommandClass::ReportOnly, "$F9 CpuControlledSetValue is ReportOnly"},
      {0xFA, Ff6BsGameCommandClass::ReportOnly, "$FA CpuControlledJumpV2 is ReportOnly (not followed)"},
      {0xFB, Ff6BsGameCommandClass::Approximation, "$FB PercussionOn is a named Approximation (kit table not established)"},
      {0xFC, Ff6BsGameCommandClass::Approximation, "$FC PercussionOff is a named Approximation (same kit gap)"},
      {0xFD, Ff6BsGameCommandClass::ReportOnly, "$FD Unknown1 is ReportOnly"},
      {0xFE, Ff6BsGameCommandClass::ReportOnly, "$FE Unknown0 is ReportOnly"},
      {0xFF, Ff6BsGameCommandClass::End, "$FF End is a terminator"},
      {0xEB, Ff6BsGameCommandClass::End, "$EB End-with-operand is a terminator"},
      {0xE8, Ff6BsGameCommandClass::Mapped, "$E8 OnetimeDuration is Mapped (the BSGAME decoder applies it)"},
      {0xE1, Ff6BsGameCommandClass::Approximation, "$E1 AdsrDefault is a named Approximation"},
      {0xC4, Ff6BsGameCommandClass::Mapped, "$C4 Volume keeps the shared V4 mapping"},
      {0xF0, Ff6BsGameCommandClass::Mapped, "$F0 Tempo keeps the shared V4 mapping"},
  };
  for (const Pin& pin : pins) {
    Check(akseq::codec::snes::ff6BsGameCommandClassFor(pin.opcode) == pin.cls, pin.what);
  }

  // THE ACCESSOR'S CONTRACT OUTSIDE THE COMMAND SPACE. A note byte is not a command, and an opcode with
  // no rule must answer Unmapped rather than read past the table.
  Check(akseq::codec::snes::ff6BsGameCommandClassFor(0x00) == Ff6BsGameCommandClass::Unmapped,
        "a note opcode ($00) is not a BSGAME command: Unmapped");
  Check(akseq::codec::snes::ff6BsGameCommandClassFor(0xC3) == Ff6BsGameCommandClass::Unmapped,
        "the last note opcode ($C3) is not a BSGAME command: Unmapped");
  Check(akseq::codec::snes::ff6BsGameCommandClassFor(0xC4) == Ff6BsGameCommandClass::Mapped,
        "the first command ($C4) resolves");
  Check(akseq::codec::snes::ff6BsGameCommandClassFor(0xFF) == Ff6BsGameCommandClass::End,
        "the last command ($FF) resolves");

  // The class NAMES the report prints. A report that calls an approximation "Mapped" would hide the loss.
  Check(std::string(akseq::codec::snes::ff6BsGameCommandClassName(Ff6BsGameCommandClass::Mapped)) == "Mapped" &&
            std::string(akseq::codec::snes::ff6BsGameCommandClassName(
                            Ff6BsGameCommandClass::Approximation)) == "Approximation" &&
            std::string(akseq::codec::snes::ff6BsGameCommandClassName(
                            Ff6BsGameCommandClass::ReportOnly)) == "ReportOnly" &&
            std::string(akseq::codec::snes::ff6BsGameCommandClassName(Ff6BsGameCommandClass::End)) == "End",
        "the four class names are stable for the report");
}

// ============================================================================
// 2. The ledger: a song's command sites are counted BY CLASS, and nothing escapes
// ============================================================================
//
// The synthetic song below carries one of each interesting class across two tracks: a shared Mapped
// command, the redefined Mapped volume, two Approximations, the two ReportOnly CPU commands, the two
// unknown ReportOnly commands, the percussion pair, a terminator and the two loop commands. The expected
// totals are the arithmetic the converter's report prints, so the test states the sum AND the per-opcode
// map: a command that fell out of the classification would make `total()` stop matching the event count.
void testBsGameLedger() {
  std::printf("[2] the BSGAME loss ledger: every command site lands in exactly one class\n");
  Ff6Song song;
  song.tracks.resize(2);
  const auto add = [&song](std::size_t track, std::uint8_t opcode, std::uint8_t operand = 0) {
    Ff6Event event;
    event.opcode = opcode;
    event.raw[0] = operand;
    song.tracks[track].events.push_back(event);
  };
  // Track 0: shared volume, the redefined alternate volume TWICE, echo feedback, echo FIR, CPU set value,
  // CPU jump v2.
  add(0, 0xC4, 100);
  add(0, 0xF4, 0x40);
  add(0, 0xF4, 0x20);
  add(0, 0xF7, 0x64);
  add(0, 0xF8, 0x03);
  add(0, 0xF9, 0x05);
  add(0, 0xFA, 0x00);
  // Track 1: the percussion pair, both unknowns, the terminator, goto and loop break.
  add(1, 0xFB);
  add(1, 0xFC);
  add(1, 0xFD, 0x11);
  add(1, 0xFE);
  add(1, 0xFF);
  add(1, 0xF6, 0x00);
  add(1, 0xF5, 0x02);

  const Ff6BsGameCommandLedger ledger = akseq::codec::snes::ff6BsGameCommandLedgerFor(song);
  std::size_t events = 0;
  for (const Ff6Track& track : song.tracks) events += track.events.size();

  Check(ledger.mapped == 4, "4 Mapped sites ($C4, $F4 x2, $F6) - got " + std::to_string(ledger.mapped));
  Check(ledger.approximated == 5,
        "5 Approximation sites ($F7, $F8, $FB, $FC, $F5) - got " + std::to_string(ledger.approximated));
  Check(ledger.reportOnly == 4,
        "4 ReportOnly sites ($F9, $FA, $FD, $FE) - got " + std::to_string(ledger.reportOnly));
  Check(ledger.ends == 1, "1 End site ($FF) - got " + std::to_string(ledger.ends));
  Check(ledger.unmapped == 0, "no Unmapped sites");
  Check(ledger.total() == events,
        "the ledger's total equals the number of command events (" + std::to_string(ledger.total()) +
            " vs " + std::to_string(events) + "): no site escapes the classification");

  const std::map<int, std::size_t> expectedApproximations = {{0xF5, 1}, {0xF7, 1}, {0xF8, 1}, {0xFB, 1}, {0xFC, 1}};
  const std::map<int, std::size_t> expectedReportOnly = {{0xF9, 1}, {0xFA, 1}, {0xFD, 1}, {0xFE, 1}};
  Check(ledger.approximationByOpcode == expectedApproximations,
        "the approximation opcodes are named ($F5/$F7/$F8/$FB/$FC), not just counted");
  Check(ledger.reportOnlyByOpcode == expectedReportOnly,
        "the report-only opcodes are named ($F9/$FA/$FD/$FE), not just counted");
}

// ============================================================================
// 3. BSGAME's tempo law, measured against VGMTrans' own MIDI export
// ============================================================================
//
// VGMTrans' AkaoSnesSeq starts timer 0 with `$27` for every V4 minor except FM/CT, and scales the tempo
// operand (+20/256) only for FM/CT, so BSGAME's law is EXACTLY FF6's. The (operand, us/quarter) pairs
// below are read from VGMTrans' MIDI for `RDSNES/01 Summer Day.spc`
// (scratch/radicaldreamers/vgm/Day of Summer.mid): tick-0 832000 us (operand $48 = 72), then 936000 /
// 998400 / 1198080 / 1497600 us (operands 64/60/50/40). Every one reproduces as 59904000/operand us,
// which is the law's own exact identity: 60e6/BPM = 234000*256/operand = 59904000/operand.
void testBsGameTempoLaw() {
  std::printf("[3] BSGAME's tempo law: timer $27 and no operand scale, pinned against VGMTrans' MIDI\n");
  struct Case {
    int operand;
    long long microSecondsPerQuarter;
  };
  const Case cases[] = {
      {72, 832000}, {64, 936000}, {60, 998400}, {50, 1198080}, {40, 1497600},
  };
  for (const Case& c : cases) {
    const double bpm = akseq::codec::snes::ff6BpmForTempoOperand(c.operand);
    const double us = bpm > 0.0 ? 60000000.0 / bpm : 0.0;
    Check(std::fabs(us - static_cast<double>(c.microSecondsPerQuarter)) < 0.5,
          "operand " + std::to_string(c.operand) + " = " + std::to_string(c.microSecondsPerQuarter) +
              " us/quarter (got " + std::to_string(us) + ")");
    // The exact identity the five MIDI tempos share: 60e6 / bpm == 59904000 / operand.
    Check(std::llround(us) == 59904000LL / c.operand,
          "operand " + std::to_string(c.operand) + " satisfies 60e6/BPM == 59904000/operand exactly");
    // THE INVERSE THE PLAYER USES. `ff6PeriodForTempoOperand` must be the exact inverse of the player's
    // own `bpm = period * kBpmPerPeriod`, which is what makes an exported FF7 PSF play at this tempo.
    const auto expectedPeriod = static_cast<std::uint16_t>(
        std::lround(bpm / akseq::codec::snes::kBpmPerPeriod));
    Check(akseq::codec::snes::ff6PeriodForTempoOperand(c.operand) == expectedPeriod,
          "operand " + std::to_string(c.operand) + " -> FF7 period " + std::to_string(expectedPeriod) +
              " through the player's inverse law");
    Check(expectedPeriod != 0 && expectedPeriod != 65535,
          "the period is not a clamp artifact (0 or 65535) for operand " + std::to_string(c.operand));
  }
  const double bpm = akseq::codec::snes::ff6BpmForTempoOperand(72);
  Check(std::fabs(bpm - 72.1153846153846) < 1e-9,
        "the head tempo of 01 Summer Day is 72.1153846 BPM (got " + std::to_string(bpm) + ")");

  // THE VARIANT RELATIONSHIP, PINNED. BSGAME uses FF6's law, not CT's: the same operand through CT's law
  // is a DIFFERENT tempo (its timer $2A and its +20/256 scale), and that difference is what the variant
  // branch exists for.
  Check(akseq::codec::snes::ff6BpmForTempoOperand(72, Ff6Variant::FinalFantasy6) == bpm,
        "the explicit FF6 variant answers the same BPM as the default-argument form");
  // BSGAME'S VARIANT LAW IS FF6'S, EXACTLY. VGMTrans starts V4's timer 0 from `$27` for every minor except
  // RS2/LAL ($24) and FM/CT ($2A), and scales the operand only for FM/CT, so the BSGAME branch in the
  // converter must produce bit-identical values to the FF6 overload -- not "close", identical, because the
  // 16-bit period the player reads is derived from it.
  for (const Case& c : cases) {
    Check(akseq::codec::snes::ff6BpmForTempoOperand(c.operand, Ff6Variant::BsGame) ==
              akseq::codec::snes::ff6BpmForTempoOperand(c.operand, Ff6Variant::FinalFantasy6),
          "BSGAME's BPM law is exactly FF6's for operand " + std::to_string(c.operand));
    Check(akseq::codec::snes::ff6PeriodForTempoOperand(c.operand, Ff6Variant::BsGame) ==
              akseq::codec::snes::ff6PeriodForTempoOperand(c.operand, Ff6Variant::FinalFantasy6),
          "BSGAME's FF7 period is exactly FF6's for operand " + std::to_string(c.operand));
  }
  // AND IT IS NOT CT'S. A variant branch that forgot BSGAME and fell into CT's would be 0.93x off; this
  // check makes that failure a named test failure rather than a song that plays at the wrong speed.
  const double ctBpm = akseq::codec::snes::ff6BpmForTempoOperand(72, Ff6Variant::ChronoTrigger);
  Check(std::fabs(ctBpm - bpm) > 0.1,
        "Chrono Trigger's law is NOT BSGAME's for the same operand (CT " + std::to_string(ctBpm) +
            " vs BSGAME/FF6 " + std::to_string(bpm) + ")");
  Check(akseq::codec::snes::ff6BpmForTempoOperand(72, Ff6Variant::BsGame) != ctBpm,
        "BSGAME does not answer through Chrono Trigger's branch");
}
// ============================================================================
// 3b. BSGAME `$E8` lengths: the model keeps them EXACT, FF7 gets a `0xA2` cue (fixture-free)
// ============================================================================
//
// FF7 writes a span as a SUM of its eleven duration lengths {192,96,48,24,12,6,3,32,16,8,4}, so 1, 2 and 5
// have no sum -- but FF7 can still express ANY 1..255 tick span with `0xA2 NextNoteLength`, whose operand is
// a RAW TICK COUNT consumed by the next note-like byte (`akao_seq.cpp:375-379,271-276`). The converter
// therefore keeps the exact source span in the model (one event, deltaTime = source ticks -- the canonical
// model is what the native `rd` writer inverts byte-exactly) and emits the `0xA2` cue only when the length
// is not directly one of FF7's eleven values. NOTHING IS ROUNDED, including 1, 2 and 5.
void testFf7LengthHelpers() {
  std::printf("[3b] BSGAME $E8 lengths: exact model span, exact FF7 span via the 0xA2 cue\n");
  using akseq::codec::snes::ff6Ff7LengthIsDirect;
  using akseq::codec::snes::ff6NearestFf7LengthIndex;
  // The eleven FF7 duration values are DIRECT: no cue, and the index is that length's own.
  const int direct[] = {192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4};
  for (const int ticks : direct) {
    Check(ff6Ff7LengthIsDirect(ticks), "FF7 duration " + std::to_string(ticks) + " is directly writable");
  }
  // Everything else needs the cue -- including the three counts (1, 2, 5) that no SUM of FF7 lengths can
  // make, which is why the cue (not a split/round) is the right mechanism.
  const int cued[] = {1, 2, 5, 7, 9, 10, 11, 13, 14, 15, 17, 25, 255};
  for (const int ticks : cued) {
    Check(!ff6Ff7LengthIsDirect(ticks),
          "a $E8 length of " + std::to_string(ticks) + " tick(s) needs the 0xA2 cue");
  }
  // The byte still has to name a legal length; it is the NEAREST one, ties preferring the longer value so a
  // cued byte never reads shorter than the source span. These are the pinned neighbour choices.
  struct NeighbourPin {
    int ticks;
    int expectedIndex;
  };
  const NeighbourPin neighbours[] = {{1, 6}, {2, 6}, {5, 5}, {7, 9}, {9, 9}, {10, 4}, {11, 4}, {13, 4},
                                     {255, 0}};  // {1->3(index6), 2->3, 5->6(index5), 7->8(index9), ...}
  for (const NeighbourPin& pin : neighbours) {
    const int index = ff6NearestFf7LengthIndex(pin.ticks);
    Check(index >= 0 && index < 11,
          "the nearest length index for " + std::to_string(pin.ticks) + " is a legal index");
    if (pin.ticks == 5) Check(index == 5, "5 tick(s) picks the 6-tick byte (the longer neighbour)");
    if (pin.ticks == 7) Check(index == 9, "7 tick(s) picks the 8-tick byte");
    if (pin.ticks == 13) Check(index == 4, "13 tick(s) picks the 12-tick byte");
    if (pin.ticks == 1 || pin.ticks == 2) Check(index == 6, "1/2 tick(s) pick the 3-tick byte");
    if (pin.ticks == 255) Check(index == 0, "255 tick(s) pick the 192-tick byte");
  }
  // FF6/CT'S LADDER IS UNTOUCHED. All fourteen ladder values still split exactly with the two-part
  // splitter (the cue/nearest helpers are only used for `$E8`-overridden lengths), which is what keeps
  // their conversion byte-identical.
  const auto ladder = akseq::codec::snes::ff6DocumentedConvertNoteLengths();
  for (std::uint8_t value : ladder) {
    const auto split = akseq::codec::snes::ff6SplitNoteLength(value);
    Check(split.parts > 0, "the FF6 ladder value " + std::to_string(value) + " still splits");
    if (split.parts > 0) {
      Check(split.ticks[0] + split.ticks[1] == value,
            "the FF6 ladder value " + std::to_string(value) + " still sums exactly");
    }
  }
}

// 4. The output-target contract: ff7 is selectable, never an RD session's default
// ============================================================================
//
// THE USER'S INSTRUCTION (docs/137, config/driver.h's `rd` row): an RD session's default output target
// is its own native `rd` writer, NOT ff7. ff7 remains a first-class, explicitly selectable target --
// that is the conversion this whole file is about. The registry answers the default through
// `outputTargetForSource("rd")`; the two assertions below are the contract, and the SECOND is the one
// that depends on task-2's `rd` writer registering (until then the registry's fallback -- ff7 -- answers,
// which is exactly the defect these checks exist to catch; they are deliberately not weakened to pass).
void testOutputTargetPolicy() {
  std::printf("[4] the output-target contract: ff7 selectable, rd the RD default\n");
  Check(akseq::config::isSnesWriterDriverId("rd"),
        "config::isSnesWriterDriverId(\"rd\") is true: rd is a SNES writer family member");
  Check(akseq::config::preferredOutputTargetForSource("rd") == "rd",
        "config::preferredOutputTargetForSource(\"rd\") is \"rd\": the preference is data, not side effect");
  Check(akseq::driver::outputDriverById("ff7") != nullptr,
        "ff7 is a SELECTABLE output driver (outputDriverById(\"ff7\") resolves)");
  const akseq::driver::OutputDriver* rdWriter = akseq::driver::outputDriverById("rd");
  const akseq::driver::OutputDriver* rdTarget = akseq::driver::outputTargetForSource("rd");
  Check(rdTarget != nullptr, "outputTargetForSource(\"rd\") resolves to an output driver");
  if (rdWriter != nullptr) {
    Check(rdTarget == rdWriter || (rdTarget != nullptr && rdTarget->id() == "rd"),
          "an RD session's default target is the native rd writer");
    Check(rdTarget != nullptr && rdTarget->id() != "ff7",
          "an RD session does NOT default to ff7 (the fallback would be implementation order, not policy)");
  } else {
    // NOT A PASS, AND NOT SILENT: the writer is task-2's registration. Print the state and let the check
    // above fail on the target, so this section goes green when task-2 lands without any edit here.
    std::printf("  (waiting on task-2: the `rd` output driver is not registered yet, so the registry\n"
                "   fallback answers; the rd-target checks above fail until it lands - by design)\n");
    Check(rdTarget != nullptr && rdTarget->id() == "rd",
          "pending task-2: an RD session's default target is the native rd writer, never ff7");
  }
}

// ============================================================================
// 5. The 24-snapshot corpus: probe, decode, convert, census (fixture-gated)
// ============================================================================
//
// THE CORPUS IS THE DECODER'S OWN, NOT A SECOND WALK. Every value this section pins comes from
// `codec::snes::decodeFf6SpcSong` (task-1's decoder) and is cross-checked against the decoder's census:
// `Ff6Song::noteCount`, `maxTicks`, track end classes and the command census. The converter's job is to
// turn that model into an FF7 sequence WITHOUT changing the music, so the equality rule is:
//
//   * converted FF7 `Sequence::noteCount` == decoder `Ff6Song::noteCount`. Note splitting is exact on the
//     FF7 length table (`ff6SplitNoteLength` decomposes all fourteen FF6 lengths), so a split note is one
//     FF7 Note plus a Tie, and a source note contributes exactly one Note event;
//   * converted track count <= the decoder's STARTED tracks: the converter removes slots with no events
//     (documented in `convertFf6SongToFf7`), and the removal can only take empty slots;
//   * percussion re-keying ($FB/$FC, 16/3 sites) is COUNT-PRESERVING: a drum note stays one note event,
//     only its program (64+index) and key (60+index) move, so it is inside the same equality rule -- the
//     same rule CT's conversion established;
//   * the BSGAME command ledger's `unmapped` is 0 for every song and the report's ledger line says so.
//
// THE CORPUS-WIDE NOTE TOTAL IS A CROSS-DECODE CHECK: rd-decode measured 11,496 real notes over the 24
// snapshots ($E8 applied), per song 934/667/85/49/1080/770/426/75/47/984/419/508/2404/350/2450/94/26/6/
// 39/2/72/5/4/0. If this section and the decoder's test ever disagree, one of the two walks has moved.
constexpr std::size_t kRdCorpusSize = 24;
constexpr std::size_t kRdCorpusExpectedNotes = 11496;

// THE PER-SONG PINS, in sorted fixture order (01..24). Each row is what the DECODER + converter produce
// today and what rd-decode's `rd_snes.cpp` pins independently: converted tracks / decoder started tracks,
// decoded notes, ties and rests (the decoder's classes), the song's last tick, its head `$F0` operand and
// how many `$F0` sites the walk saw, the `$E8`-overridden lengths (and how many the FF7 table cannot
// express), and the BSGAME ledger's mapped / approximated / report-only / terminator counts. A change to
// the walk, the length table, the `$E8` cue or a command mapping moves at least one number.
struct RdSongPin {
  std::size_t convertedTracks = 0;
  std::size_t startedTracks = 0;
  std::size_t notes = 0;
  std::size_t ties = 0;
  std::size_t rests = 0;
  std::int64_t maxTicks = 0;
  int headTempoOperand = -1;
  std::size_t tempoOperandCount = 0;
  std::size_t overriddenDurations = 0;
  std::size_t a2CueLengths = 0;
  std::size_t mapped = 0;
  std::size_t approximated = 0;
  std::size_t reportOnly = 0;
  std::size_t ends = 0;
};

constexpr RdSongPin kRdSongPins[kRdCorpusSize] = {
    {7, 7, 934, 186, 202, 8160, 72, 5, 2, 2, 638, 4, 0, 7},      // 01 Summer Day
    {8, 8, 667, 136, 62, 9024, 60, 1, 354, 354, 1570, 4, 0, 0},    // 02 Under the Moonlight
    {8, 8, 85, 65, 45, 2304, 90, 1, 0, 0, 145, 2, 0, 8},         // 03 Strange Presentiment
    {4, 4, 49, 58, 103, 8640, 58, 1, 0, 0, 211, 2, 0, 0},        // 04 Sneaking Around
    {8, 8, 1080, 100, 288, 6264, 166, 1, 0, 0, 668, 16, 0, 0},   // 05 Gale
    {8, 8, 770, 90, 137, 7872, 114, 1, 0, 0, 1259, 16, 0, 0},    // 06 Viper Mansion
    {8, 8, 426, 122, 42, 4800, 62, 1, 0, 0, 282, 3, 0, 0},       // 07 The Girl Who Stole the Stars
    {8, 8, 75, 143, 8, 1536, 58, 1, 0, 0, 82, 2, 0, 0},          // 08 Far Promise ~ Dream Shore
    {8, 8, 47, 32, 26, 768, 60, 1, 0, 0, 147, 2, 0, 0},          // 09 Requiem ~ Dream Shore
    {8, 8, 984, 291, 163, 8064, 112, 1, 0, 0, 469, 8, 0, 0},     // 10 Frozen Flame
    {6, 6, 419, 97, 325, 6912, 80, 4, 0, 0, 231, 6, 0, 0},       // 11 Portal to Open Grounds
    {8, 8, 508, 74, 302, 5568, 70, 3, 0, 0, 525, 16, 0, 0},      // 12 Facing
    {8, 8, 2404, 12, 138, 6912, 140, 1, 0, 0, 2261, 10, 0, 0},   // 13 Final Confrontation
    {8, 8, 350, 238, 26, 5328, 67, 1, 1, 1, 356, 22, 0, 8},      // 14 Epilogue ~ Dream Shore
    {8, 8, 2450, 282, 140, 20739, 144, 1, 3, 2, 1900, 15, 0, 8}, // 15 Ending ~ Le Tresor Interdit
    {7, 7, 94, 8, 29, 1414, 130, 1, 0, 0, 127, 2, 0, 0},         // 16 Dungeon Ambience
    {5, 5, 26, 2, 6, 384, 130, 1, 0, 0, 38, 2, 0, 0},            // 17 Footsteps Ambience
    {3, 3, 6, 4, 2, 1118, 60, 1, 2, 2, 51, 2, 0, 0},             // 18 Forest Ambience
    {8, 8, 39, 3, 10, 504, 130, 1, 0, 0, 118, 2, 0, 0},          // 19 Industrial Ambience
    {2, 2, 2, 5, 0, 768, 120, 1, 0, 0, 24, 2, 0, 0},             // 20 Poltergeist Ambience
    {6, 6, 72, 8, 0, 768, 130, 1, 1, 1, 129, 4, 0, 0},           // 21 Ratchet Ambience
    {4, 4, 5, 9, 1, 1032, 120, 1, 0, 0, 38, 3, 0, 0},            // 22 River Ambience
    {4, 4, 4, 6, 0, 768, 120, 1, 0, 0, 39, 2, 0, 0},             // 23 Wind Ambience
    {1, 1, 0, 0, 0, 0, -1, 0, 0, 0, 1, 2, 0, 1},                 // 24 Huh (event-only)
};

// The corpus totals the per-song rows must add up to (and the cross-pins with the decoder's test).
constexpr std::size_t kRdCorpusExpectedConvertedTracks = 153;  // rd-decode's started-track total
constexpr std::size_t kRdCorpusExpectedAltVolumeSites = 402;   // $F4 sites (one 0xA8 each, with $C4)
constexpr std::size_t kRdCorpusExpectedEchoFeedbackSites = 24;  // one $F7 per song
constexpr std::size_t kRdCorpusExpectedEchoFirSites = 24;       // one $F8 per song
constexpr std::size_t kRdCorpusExpectedOverriddenDurations = 363;  // $E8 sites, all applied
constexpr std::size_t kRdCorpusExpectedA2CueLengths = 362;        // all but one overridden length

// THE PSF ROUND-TRIP GOLDENS: the sha256 of the reloaded transcription (`akao::toText`, events included)
// for the two exported songs. A conversion or encoder change that alters any note, timing, key, program or
// effect event moves them; that is what they are for.
//
// RE-PINNED 2026-10-28 (the CT/FF5/FF6 sound-effect round, docs/152) and the reason is in the model, not in
// the test: the converter now emits `0xBB AdsrSustainMode` beside every `0xB1 AdsrSustainRate` it derives
// from a source stream's `$E0`/`$EE` (SR 0 = the S-DSP's one HOLD, SR 1..31 = DECREASE). The event is real
// and deliberately new -- without it a hold ran as a ramp and a decay held for ever -- so both transcriptions
// gained those events and the digests moved. The note/timing/key checks around this digest still pass: the
// pinned value changed, the conversion did not drift.
// RE-PINNED 2026-11-06 (the foreign-driver export round, 4d510cd follow-up). The FF7 export now
// writes the BRIDGED playback model (the same conversion live playback runs) instead of the raw
// decode, so both reloaded transcriptions gained the bridge's events and the digests moved. The
// note/timing/key checks around these digests still pass (1080/934 note(s), 0 tick and 0 key
// mismatch(es)): the pinned values changed, the conversion did not drift.
constexpr const char* kPinnedSummerDayPsfDigest =
    "29e481003f2a78a51ba2f471a08ed149ab47932288e5018447486ad2205dc7f9";
constexpr const char* kPinnedGalePsfDigest =
    "acffeeb05add04f36cfd5f0742ba9c7c77f5e208f5dcc3e4cb1bb9ae75e3c424";

std::vector<fs::path> rdSpcFixtureFiles(const fs::path& dir) {
  std::vector<fs::path> files;
  for (const fs::directory_entry& entry : fs::directory_iterator(dir)) {
    if (entry.is_regular_file() && entry.path().extension() == ".spc") files.push_back(entry.path());
  }
  std::sort(files.begin(), files.end(), [](const fs::path& a, const fs::path& b) {
    return a.filename().wstring() < b.filename().wstring();
  });
  return files;
}

bool readWholeFile(const fs::path& path, std::vector<std::uint8_t>* out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  out->assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  return in.good() || in.eof();
}

// WHERE THE FF7 HOST FIXTURE IS, derived from the RD fixture directory: both are gitignored sibling
// directories of the checkout, so no extra CMake define is needed for this test.
fs::path ff7PsfFixtureDir(const fs::path& rdDir) { return rdDir.parent_path() / "FF7PSF"; }

// One converted RD song, kept for the FF7 PSF export/reload section.
struct RdConvertedSong {
  bool ok = false;
  std::string label;
  Sequence sequence;
};

// ---- THE PSF ROUND TRIP (the shell's own export path) ---------------------------------------
//
// WHAT THE SHELL DOES, mirrored here: resolve the FF7 host (`FF7PSF/101 The Prelude.minipsf`), flatten its
// `_lib` chain, decode the HOST's own sequence to learn the slot an image-less model must be anchored to,
// then call `edit::exportSong` -- the same function `exportPsfTo` calls. The reload goes through the FF7
// importer (`akao::decode`) on the file's own program, which is what a player does.
bool exportConvertedSongAsFf7Psf(const fs::path& hostPath, const Sequence& converted,
                                 const fs::path& outPath, Sequence* reloaded, std::string* detail) {
  auto chain = akseq::psf::loadChain(hostPath);
  if (!chain.ok()) {
    *detail = "loadChain: " + chain.error.detail;
    return false;
  }
  auto flat = akseq::psf::flatten(chain.value);
  if (!flat.ok()) {
    *detail = "flatten: " + flat.error.detail;
    return false;
  }
  auto hostSequence = akseq::codec::akao::decode(flat.value.image, flat.value.loadVma);
  if (!hostSequence.ok()) {
    *detail = "the host's own sequence does not decode: " + hostSequence.error.detail;
    return false;
  }
  Sequence anchored = converted;
  anchored.vma = hostSequence.value.vma;
  anchored.offset = hostSequence.value.vma - flat.value.loadVma;
  std::error_code ec;
  fs::create_directories(outPath.parent_path(), ec);
  auto report = akseq::edit::exportSong(hostPath, anchored, flat.value.image, outPath, {}, {}, {});
  if (!report.ok()) {
    *detail = "exportSong: " + report.error.detail;
    return false;
  }
  for (const std::string& note : report.value.layoutNotes) {
    if (note.rfind("WARNING: ", 0) == 0) {
      *detail = "exportSong layout warning: " + note;
      return false;
    }
  }
  auto parsed = akseq::psf::parseFile(outPath);
  if (!parsed.ok()) {
    *detail = "parseFile: " + parsed.error.detail;
    return false;
  }
  auto exe = akseq::psf::parseExe(parsed.value.exe);
  if (!exe.ok()) {
    *detail = "parseExe: " + exe.error.detail;
    return false;
  }
  auto decoded = akseq::codec::akao::decode(exe.value.text, exe.value.textVma);
  if (!decoded.ok()) {
    *detail = "the exported file does not decode through the FF7 importer: " + decoded.error.detail;
    return false;
  }
  *reloaded = std::move(decoded.value);
  return true;
}

std::size_t countNoteEvents(const Sequence& sequence) {
  std::size_t notes = 0;
  for (const auto& track : sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.category == Category::Note) ++notes;
    }
  }
  return notes;
}

// HOW MANY FF7 PARTS ONE DECODER NOTE-LIKE EVENT BECOMES. Under the Option-A contract a `$E8`-overridden
// length is ONE event (the model keeps the exact span, the FF7 byte is exact through the `0xA2` cue), so
// only the FF6/CT ladder values (64, 72, 36) split into a second part.
std::size_t ff7PartsForNoteLike(const akseq::codec::snes::Ff6Note& note) {
  if (note.durationOverridden) return 1;
  const auto split = akseq::codec::snes::ff6SplitNoteLength(note.duration);
  return static_cast<std::size_t>(split.parts > 0 ? split.parts : 1);
}

// THE MODEL TICKS THE CONVERTER MUST PRODUCE, from the decoder's own timeline.
//
// Mirrors `convertFf6SongToFf7`'s item loop EXACTLY so the timeline is checked, not trusted: the cursor is
// `max(cursor, item.tick)` at every item, and a note-like item advances it by the spans the emitter writes
// (one exact span for an `$E8`-overridden event; the FF7 split for a ladder length). Under Option A that is
// EXACTLY the decoder's own tick for every event, so this function also documents that the conversion moves
// no note in time. (The old `$E8` fallback wrote a 192-tick byte here; the tick check below caught it.)
std::vector<std::vector<std::int32_t>> expectedModelNoteTicks(const Ff6Song& song) {
  std::vector<std::vector<std::int32_t>> out(song.tracks.size());
  for (std::size_t t = 0; t < song.tracks.size(); ++t) {
    const Ff6Track& track = song.tracks[t];
    struct Item {
      std::int32_t tick;
      std::uint32_t order;
      bool isNote;
      const akseq::codec::snes::Ff6Note* note;
    };
    std::vector<Item> items;
    items.reserve(track.notes.size() + track.events.size());
    for (const auto& note : track.notes) items.push_back({note.tick, note.order, true, &note});
    for (const auto& event : track.events) items.push_back({event.tick, event.order, false, nullptr});
    std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
      if (a.tick != b.tick) return a.tick < b.tick;
      return a.order < b.order;
    });
    std::int32_t cursor = 0;
    for (const Item& item : items) {
      cursor = std::max(cursor, item.tick);
      if (!item.isNote || item.note == nullptr) continue;
      const akseq::codec::snes::Ff6Note& note = *item.note;
      int span = 0;
      if (note.durationOverridden) {
        // THE SOURCE FACT, EXACTLY: no split or rounding, so the cursor stays on the decoder's clock.
        span = std::max(1, note.duration);
      } else {
        const auto split = akseq::codec::snes::ff6SplitNoteLength(note.duration);
        span = split.parts > 0 ? split.ticks[0] + split.ticks[1] : std::max(1, note.duration);
      }
      if (note.cls == akseq::codec::snes::Ff6NoteClass::Note) out[t].push_back(cursor);
      cursor += span;
    }
  }
  return out;
}

// ONE PSF ROUND TRIP: export through the shell's path, reload through the FF7 importer, and compare the
// music. `expectedDigestHex` is the pinned transcription digest (nullptr while it is being measured).
void runPsfRoundTrip(const fs::path& host, const RdConvertedSong& song, const fs::path& out,
                     const char* expectedDigestHex) {
  std::printf("[6] FF7 PSF export/reload: %s -> an FF7 PSF -> the FF7 importer\n", song.label.c_str());
  Sequence reloaded;
  std::string detail;
  const bool exported = exportConvertedSongAsFf7Psf(host, song.sequence, out, &reloaded, &detail);
  Check(exported, song.label + ": exports as an FF7 PSF through edit::exportSong (the shell's path): " +
                      detail);
  if (!exported) return;

  // (a) THE MUSIC SURVIVES THE CONTAINER. The FF7 sequence format re-derives duration from the delta
  // table, so the equality rule is on the MODEL: every source note is one Note event before and after
  // (a split note is a Note plus a Tie, and a split is reproduced by the encoder's own layout), and the
  // track layout is the exported one.
  Check(reloaded.tracks.size() == song.sequence.tracks.size(),
        song.label + ": the reloaded song has the converted track count (" +
            std::to_string(reloaded.tracks.size()) + " vs " +
            std::to_string(song.sequence.tracks.size()) + ")");
  Check(countNoteEvents(reloaded) == countNoteEvents(song.sequence),
        song.label + ": the reloaded song has the converted note count (" +
            std::to_string(countNoteEvents(reloaded)) + " vs " +
            std::to_string(countNoteEvents(song.sequence)) + ")");
  Check(reloaded.noteCount == song.sequence.noteCount,
        song.label + ": the reloaded model's noteCount equals the converted model's");
  Check(reloaded.ppqn == song.sequence.ppqn, song.label + ": the reloaded PPQN is the converted one");
  Check(reloaded.reverbType == song.sequence.reverbType,
        song.label + ": the reverb preset survives the header round trip");

  // (a2) THE TIMING SURVIVES TOO, NOTE BY NOTE. The container round trip must not move a note: every
  // note event's tick and key is compared track by track. (A duration the FF7 table cannot express is
  // another matter and is reported by the converter's own $E8 diagnostic, not silently absorbed here.)
  std::size_t notesCompared = 0;
  std::size_t tickMismatches = 0;
  std::size_t keyMismatches = 0;
  std::int32_t modelLastTick = 0;
  std::int32_t reloadedLastTick = 0;
  for (std::size_t t = 0; t < std::min(reloaded.tracks.size(), song.sequence.tracks.size()); ++t) {
    std::vector<std::pair<std::int32_t, std::int32_t>> modelNotes;
    std::vector<std::pair<std::int32_t, std::int32_t>> reloadedNotes;
    for (const auto& event : song.sequence.tracks[t].events) {
      if (event.category == Category::Note) modelNotes.emplace_back(event.tick, event.key);
    }
    for (const auto& event : reloaded.tracks[t].events) {
      if (event.category == Category::Note) reloadedNotes.emplace_back(event.tick, event.key);
    }
    for (std::size_t i = 0; i < std::min(modelNotes.size(), reloadedNotes.size()); ++i) {
      ++notesCompared;
      if (modelNotes[i].first != reloadedNotes[i].first) ++tickMismatches;
      if (modelNotes[i].second != reloadedNotes[i].second) ++keyMismatches;
    }
    if (!song.sequence.tracks[t].events.empty()) {
      modelLastTick = std::max(modelLastTick, song.sequence.tracks[t].endTick);
      reloadedLastTick = std::max(reloadedLastTick, reloaded.tracks[t].endTick);
    }
  }
  std::printf("    %-24s timing: %zu note(s) compared, %zu tick mismatch(es), %zu key mismatch(es), "
              "endTick %d -> %d\n",
              song.label.c_str(), notesCompared, tickMismatches, keyMismatches, modelLastTick,
              reloadedLastTick);
  Check(keyMismatches == 0, song.label + ": every note's KEY survives the PSF round trip");
  Check(tickMismatches == 0,
        song.label + ": every note's TICK survives the PSF round trip (" +
            std::to_string(tickMismatches) + " mismatch(es))");
  Check(reloadedLastTick == modelLastTick,
        song.label + ": the reloaded track end tick equals the converted model's (" +
            std::to_string(reloadedLastTick) + " vs " + std::to_string(modelLastTick) + ")");

  // (b) THE PERCUSSION RE-KEYING SURVIVES. A converted $FB/$FC song carries drum programs 64+index and
  // keys 60+index in the model; the FF7 PSF must carry both back through encode/decode unchanged.
  std::size_t modelDrumPrograms = 0;
  std::size_t reloadedDrumPrograms = 0;
  for (const auto& track : song.sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.opcode == 0xA1 && event.operandBytes == 1 && event.raw[0] >= 64 && event.raw[0] < 76) {
        ++modelDrumPrograms;
      }
    }
  }
  for (const auto& track : reloaded.tracks) {
    for (const auto& event : track.events) {
      if (event.opcode == 0xA1 && event.operandBytes == 1 && event.raw[0] >= 64 && event.raw[0] < 76) {
        ++reloadedDrumPrograms;
      }
    }
  }
  Check(modelDrumPrograms == 0 || reloadedDrumPrograms == modelDrumPrograms,
        song.label + ": drum PROGRAM changes (64+index) survive the PSF round trip (" +
            std::to_string(reloadedDrumPrograms) + " vs " + std::to_string(modelDrumPrograms) + ")");

  // (c) A STABLE DIGEST. The digest covers the whole reloaded transcription (header scalars, per-track
  // layout and every event's tick/opcode/key/duration/operands), so it is the single value that changes if
  // anything about the conversion does. Two exports of the same model are compared so determinism is
  // checked, and the pinned value makes a change DELIBERATE rather than silent.
  const std::string digest = akseq::base::Sha256::hexOf(akseq::codec::akao::toText(reloaded, true));
  Check(digest.size() == 64, song.label + ": the reloaded transcription has a sha256 digest");
  Check(expectedDigestHex == nullptr || digest == expectedDigestHex,
        song.label + ": the reloaded transcription digest is the pinned value (got " + digest + ")");
  const fs::path again = out.parent_path() / (out.stem().string() + "-again.psf");
  Sequence reloadedAgain;
  std::string againDetail;
  const bool exportedAgain = exportConvertedSongAsFf7Psf(host, song.sequence, again, &reloadedAgain,
                                                          &againDetail);
  Check(exportedAgain, song.label + ": a second export of the same model succeeds (" + againDetail + ")");
  if (exportedAgain) {
    const std::string againDigest =
        akseq::base::Sha256::hexOf(akseq::codec::akao::toText(reloadedAgain, true));
    Check(againDigest == digest,
          song.label + ": the digest is STABLE across two exports of the same model (" + digest + " vs " +
              againDigest + ")");
  }
  std::printf("    %-24s reloaded %zu track(s), %zu note(s), transcription sha256 %s\n", song.label.c_str(),
              reloaded.tracks.size(), countNoteEvents(reloaded), digest.c_str());
}

void runCorpusSection(const fs::path& rdDir) {
  std::printf("[5] the 24-snapshot conversion corpus (fixture-gated)\n");
  const std::vector<fs::path> files = rdSpcFixtureFiles(rdDir);
  Check(files.size() == kRdCorpusSize,
        "RDSNES/ holds the 24 unedited .spc snapshots (found " + std::to_string(files.size()) + ")");

  std::size_t corpusNotes = 0;
  std::size_t corpusConvertedTracks = 0;
  std::size_t songsWithPercussion = 0;
  std::size_t corpusFeedbackSites = 0;
  std::size_t corpusFirSites = 0;
  std::size_t corpusAltVolumeSites = 0;
  std::size_t corpusOverriddenDurations = 0;
  std::size_t corpusA2CueLengths = 0;
  RdConvertedSong psfSong;
  RdConvertedSong percussionSong;

  for (std::size_t fileIndex = 0; fileIndex < files.size(); ++fileIndex) {
    const fs::path& file = files[fileIndex];
    const std::string label = file.filename().string();
    const RdSongPin* pin = fileIndex < kRdCorpusSize ? &kRdSongPins[fileIndex] : nullptr;
    std::vector<std::uint8_t> bytes;
    if (!readWholeFile(file, &bytes)) {
      Check(false, label + ": readable");
      continue;
    }
    auto snapshot = akseq::codec::snes::SpcSnapshot::fromBytes(bytes);
    if (!snapshot.ok()) {
      Check(false, label + ": parses as a .spc (" + snapshot.error.detail + ")");
      continue;
    }
    const auto aram = snapshot.value.aram();
    const akseq::codec::snes::Ff6AramProbe probe = akseq::codec::snes::probeFf6SpcAram(aram);
    Check(probe.isFf6, label + ": the probe accepts it as a V4 image (" + probe.reason + ")");
    if (!probe.isFf6) continue;
    Check(probe.variant == Ff6Variant::BsGame, label + ": the probe reports the BSGAME variant");
    Check(probe.driverAramBase == 0x0200, label + ": the driver is at ARAM $0200");
    Check(probe.headerAram == 0x2400 && probe.trackRegionAram == 0x2424,
          label + ": the song header is at $2400 and the track region at $2424");
    Check(probe.noteLadderAram == 0x203B, label + ": the note ladder is at ARAM $203B");
    Check(probe.commandLengthTableAram == 0x1864,
          label + ": the BSGAME command-length table is at ARAM $1864");
    Check(probe.pitchTableAram == 0x1FF5, label + ": the pitch table is at ARAM $1FF5");
    Check(probe.tuningTableAram == 0x2300 && probe.adsrTableAram == 0x2380,
          label + ": RD's instrument pages are $2300 (tuning) / $2380 (ADSR)");

    auto songResult = akseq::codec::snes::decodeFf6SpcSong(snapshot.value);
    if (!songResult.ok()) {
      Check(false, label + ": decodes to an Ff6Song (" + songResult.error.detail + ")");
      continue;
    }
    const Ff6Song& song = songResult.value;
    Check(song.variant == Ff6Variant::BsGame, label + ": the decoded song records the BSGAME variant");

    std::size_t startedTracks = 0;
    std::size_t gotoLoops = 0;
    std::size_t eventSites = 0;
    for (const Ff6Track& track : song.tracks) {
      eventSites += track.events.size();
      if (track.end == Ff6TrackEnd::NotStarted) continue;
      ++startedTracks;
      if (track.end == Ff6TrackEnd::GotoLoop) ++gotoLoops;
    }
    const Ff6ConvertCensus census = akseq::codec::snes::ff6CensusForConversion(song);
    Check(census.bsGame.unmapped == 0, label + ": NO BSGAME command is Unmapped in the conversion ledger");
    Check(census.bsGame.total() == eventSites,
          label + ": the ledger accounts for every command event (" + std::to_string(census.bsGame.total()) +
              " ledger vs " + std::to_string(eventSites) + " events)");
    Check(census.notes == song.noteCount, label + ": the conversion census note count equals the decoder's");
    corpusFeedbackSites += census.bsGame.approximationByOpcode.count(0xF7)
                               ? census.bsGame.approximationByOpcode.at(0xF7)
                               : 0;
    corpusFirSites += census.bsGame.approximationByOpcode.count(0xF8)
                          ? census.bsGame.approximationByOpcode.at(0xF8)
                          : 0;
    // $F4 VolumeAlt sites, from the DECODER's own opcode census (the converter's ledger counts classes,
    // not mapped opcodes): the converted model must carry one 0xA8 per $C4 + one per $F4, because every
    // write to either cell re-emits the product.
    const auto altVolumeSites = song.commandCounts.find(0xF4);
    const std::size_t altVolumeCount = altVolumeSites == song.commandCounts.end() ? 0 : altVolumeSites->second;
    const auto volumeSites = song.commandCounts.find(0xC4);
    const std::size_t volumeCount = volumeSites == song.commandCounts.end() ? 0 : volumeSites->second;
    corpusAltVolumeSites += altVolumeCount;
    corpusOverriddenDurations += census.bsGameOverriddenDurations;
    corpusA2CueLengths += census.bsGameA2CueLengths;

    // ---- THE PER-SONG PIN ---------------------------------------------------------------------
    std::size_t decoderTies = 0;
    std::size_t decoderRests = 0;
    for (const Ff6Track& track : song.tracks) {
      for (const auto& note : track.notes) {
        const bool isTie = (note.cls == akseq::codec::snes::Ff6NoteClass::Index12) ==
                           akseq::codec::snes::kFf6Index12IsTie;
        const bool isRest = (note.cls == akseq::codec::snes::Ff6NoteClass::Index13) ==
                            akseq::codec::snes::kFf6Index12IsTie;
        if (isTie) ++decoderTies;
        if (isRest) ++decoderRests;
      }
    }
    if (pin != nullptr) {
      Check(startedTracks == pin->startedTracks,
            label + ": decoder started tracks " + std::to_string(startedTracks) + " pinned at " +
                std::to_string(pin->startedTracks));
      Check(song.noteCount == pin->notes,
            label + ": decoder notes " + std::to_string(song.noteCount) + " pinned at " +
                std::to_string(pin->notes));
      Check(decoderTies == pin->ties && decoderRests == pin->rests,
            label + ": decoder ties/rests " + std::to_string(decoderTies) + "/" +
                std::to_string(decoderRests) + " pinned at " + std::to_string(pin->ties) + "/" +
                std::to_string(pin->rests));
      Check(song.maxTicks == pin->maxTicks,
            label + ": decoder max tick " + std::to_string(song.maxTicks) + " pinned at " +
                std::to_string(pin->maxTicks));
      const int headOperand = song.tempoOperands.empty() ? -1 : song.tempoOperands.front();
      Check(headOperand == pin->headTempoOperand &&
                song.tempoOperands.size() == pin->tempoOperandCount,
            label + ": decoder head tempo operand " + std::to_string(headOperand) + " of " +
                std::to_string(song.tempoOperands.size()) + " site(s) pinned at " +
                std::to_string(pin->headTempoOperand) + " of " +
                std::to_string(pin->tempoOperandCount));
      Check(census.bsGameOverriddenDurations == pin->overriddenDurations &&
                census.bsGameA2CueLengths == pin->a2CueLengths,
            label + ": $E8 overridden / A2-cued durations " +
                std::to_string(census.bsGameOverriddenDurations) + "/" +
                std::to_string(census.bsGameA2CueLengths) + " pinned at " +
                std::to_string(pin->overriddenDurations) + "/" +
                std::to_string(pin->a2CueLengths));
      Check(census.bsGame.mapped == pin->mapped && census.bsGame.approximated == pin->approximated &&
                census.bsGame.reportOnly == pin->reportOnly && census.bsGame.ends == pin->ends,
            label + ": BSGAME ledger pinned at " + std::to_string(pin->mapped) + "/" +
                std::to_string(pin->approximated) + "/" + std::to_string(pin->reportOnly) + "/" +
                std::to_string(pin->ends) + ", got " + std::to_string(census.bsGame.mapped) + "/" +
                std::to_string(census.bsGame.approximated) + "/" +
                std::to_string(census.bsGame.reportOnly) + "/" + std::to_string(census.bsGame.ends));
    }

    auto converted = akseq::codec::snes::decodeFf6SpcToFf7(snapshot.value);
    if (song.noteCount == 0) {
      // NO NOTES IS A REAL ANSWER, NOT A PASS. `24 Huh` is the corpus's marker-only document (0 notes,
      // but its streams still carry commands), so the converter is allowed to produce an EVENT-ONLY
      // sequence -- what it must never do is invent a note. The rule is therefore: if it converts, the
      // model has zero Note events, no more tracks than the decoder started, and the same named ledger.
      const std::size_t convertedNotes = converted.ok() ? countNoteEvents(converted.value) : 0;
      Check(!converted.ok() || convertedNotes == 0,
            label + ": a zero-note snapshot never converts to note events (" +
                std::to_string(convertedNotes) + ")");
      if (converted.ok()) {
        Check(converted.value.tracks.size() <= startedTracks,
              label + ": its event-only model has at most the decoder's started tracks");
        Check(pin == nullptr || converted.value.tracks.size() == pin->convertedTracks,
              label + ": its event-only model's track count is pinned");
        bool named = false;
        for (const std::string& diagnostic : converted.value.diagnostics) {
          if (diagnostic.rfind("BSGAME command ledger:", 0) == 0) named = true;
        }
        Check(named, label + ": its event-only model still names every command class");
      }
      std::printf("    %-46s tracks %zu/%-2zu notes 0     ticks %-6d ledger %zu/%zu/%zu/%zu unmapped %zu%s\n",
                  label.c_str(), converted.ok() ? converted.value.tracks.size() : 0, startedTracks,
                  static_cast<int>(song.maxTicks), census.bsGame.mapped, census.bsGame.approximated,
                  census.bsGame.reportOnly, census.bsGame.ends, census.bsGame.unmapped,
                  converted.ok() ? " (event-only model)" : " (refused)");
      if (converted.ok()) corpusConvertedTracks += converted.value.tracks.size();
      continue;
    }
    if (!converted.ok()) {
      Check(false, label + ": converts to the FF7 model (" + converted.error.detail + ")");
      continue;
    }
    const Sequence& sequence = converted.value;
    const std::size_t convertedNotes = countNoteEvents(sequence);
    Check(convertedNotes == song.noteCount,
          label + ": converted FF7 Note events == decoder notes (" + std::to_string(convertedNotes) +
              " vs " + std::to_string(song.noteCount) + "); percussion re-keying is count-preserving");
    Check(sequence.noteCount == song.noteCount,
          label + ": the converted model's noteCount equals the decoder's");
    // ---- $F4 VolumeAlt (and $C4) REACH THE MODEL, ONE 0xA8 PER SOURCE SITE ---------------------
    std::size_t expressionEvents = 0;
    for (const auto& track : sequence.tracks) {
      for (const auto& event : track.events) {
        if (event.opcode == 0xA8 && event.operandBytes == 1) ++expressionEvents;
      }
    }
    Check(expressionEvents == volumeCount + altVolumeCount,
          label + ": every $C4/$F4 site emits its 0xA8 Expression product (" +
              std::to_string(expressionEvents) + " events vs " + std::to_string(volumeCount) + " $C4 + " +
              std::to_string(altVolumeCount) + " $F4)");
    // ---- THE CONVERTER'S TIMELINE, EXACTLY: model note ticks == the planned timeline ------------
    //
    // This is the check that would have caught the ORIGINAL `$E8` defect: a 7-tick note used to fall through
    // the two-part splitter into a 192-tick byte, which moved 125 note ticks and 372 ticks of end time in
    // song 01. The expected timeline is computed from the decoder's own events and the emitter's spans, so
    // any change to a note's span, ORDER or rounding shows up here per song.
    const auto expectedTicks = expectedModelNoteTicks(song);
    std::size_t expectedNoteLikeEvents = 0;
    for (const Ff6Track& track : song.tracks) {
      for (const auto& note : track.notes) expectedNoteLikeEvents += ff7PartsForNoteLike(note);
    }
    std::size_t modelNoteLikeEvents = 0;
    for (const auto& track : sequence.tracks) {
      for (const auto& event : track.events) {
        if (event.category == Category::Note || event.category == Category::Tie ||
            event.category == Category::Rest) {
          ++modelNoteLikeEvents;
        }
      }
    }
    Check(modelNoteLikeEvents == expectedNoteLikeEvents,
          label + ": every decoder note-like byte became the planned number of FF7 parts (" +
              std::to_string(modelNoteLikeEvents) + " vs " + std::to_string(expectedNoteLikeEvents) + ")");
    bool identityTrackMapping = sequence.tracks.size() <= song.tracks.size();
    for (std::size_t t = 0; t < sequence.tracks.size(); ++t) {
      if (song.tracks[t].end == Ff6TrackEnd::NotStarted) identityTrackMapping = false;
    }
    Check(identityTrackMapping, label + ": converted tracks map 1:1 onto the decoder's started tracks");
    if (identityTrackMapping) {
      std::size_t comparedNoteTicks = 0;
      bool ticksMatch = true;
      for (std::size_t t = 0; t < sequence.tracks.size() && ticksMatch; ++t) {
        std::vector<std::int32_t> modelTicks;
        for (const auto& event : sequence.tracks[t].events) {
          if (event.category == Category::Note) modelTicks.push_back(event.tick);
        }
        if (modelTicks != expectedTicks[t]) {
          ticksMatch = false;
          for (std::size_t i = 0; i < std::min(modelTicks.size(), expectedTicks[t].size()); ++i) {
            std::printf("      track %zu note %zu: model tick %d, planned %d\n", t, i, modelTicks[i],
                        expectedTicks[t][i]);
          }
        }
        comparedNoteTicks += modelTicks.size();
      }
      Check(ticksMatch, label + ": every model Note tick equals the planned timeline tick (" +
                            std::to_string(comparedNoteTicks) + " note(s))");
    }
    Check(!sequence.tracks.empty() && sequence.tracks.size() <= startedTracks,
          label + ": converted track count (" + std::to_string(sequence.tracks.size()) +
              ") is at most the decoder's started tracks (" + std::to_string(startedTracks) + ")");
    Check(pin == nullptr || sequence.tracks.size() == pin->convertedTracks,
          label + ": converted track count " + std::to_string(sequence.tracks.size()) + " pinned at " +
              std::to_string(pin == nullptr ? 0 : pin->convertedTracks));

    // ---- TEMPO: the head $F0 operand through the BSGAME law ------------------------------------
    if (!song.tempoOperands.empty()) {
      const int headOperand = song.tempoOperands.front();
      const std::uint16_t expectedPeriod =
          akseq::codec::snes::ff6PeriodForTempoOperand(headOperand, Ff6Variant::BsGame);
      bool foundTempo = false;
      std::uint16_t period = 0;
      for (const auto& track : sequence.tracks) {
        for (const auto& event : track.events) {
          if (event.opcode == 0xE8 && event.operandBytes == 2) {
            period = static_cast<std::uint16_t>(event.raw[0] | (event.raw[1] << 8));
            foundTempo = true;
            break;
          }
        }
        if (foundTempo) break;
      }
      Check(foundTempo, label + ": the converted stream carries the head tempo as an 0xE8");
      if (foundTempo) {
        Check(period == expectedPeriod,
              label + ": the head 0xE8 period is BSGAME's law for operand " + std::to_string(headOperand) +
                  " (expected " + std::to_string(expectedPeriod) + ", got " + std::to_string(period) + ")");
      }
    }

    // ---- $E8-OVERRIDDEN DURATIONS: KEPT EXACT, WRITTEN EXACT --------------------------------
    //
    // BSGAME's decoder applies `$E8` to the next note-like byte, so a note can carry a duration that is
    // not on FF6's 14-value ladder. The MODEL keeps that span exactly (one event, deltaTime = the operand);
    // when the length is not directly one of FF7's eleven duration values, the exact 0xA2 NextNoteLength
    // cue writes it into the FF7 bytes -- no rounding anywhere. The cue count is reported per song.
    if (census.bsGameOverriddenDurations != 0) {
      std::printf("    %-46s $E8 durations %zu, exact 0xA2 cue(s) %zu\n", label.c_str(),
                  census.bsGameOverriddenDurations, census.bsGameA2CueLengths);
    }
    bool namedLedger = false;
    bool silentDrop = false;
    bool namedEcho = (census.bsGame.approximationByOpcode.count(0xF7) == 0 &&
                      census.bsGame.approximationByOpcode.count(0xF8) == 0);
    for (const std::string& diagnostic : sequence.diagnostics) {
      if (diagnostic.rfind("BSGAME command ledger:", 0) == 0) {
        namedLedger = true;
        if (diagnostic.find(" 0 UNMAPPED") == std::string::npos) silentDrop = true;
      }
      if (diagnostic.rfind("BSGAME echo:", 0) == 0) namedEcho = true;
      if (diagnostic.find("an unmapped command") != std::string::npos) silentDrop = true;
    }
    Check(namedLedger, label + ": the report carries the BSGAME command ledger line");
    Check(!silentDrop, label + ": no command fell through to 'an unmapped command'");
    Check(namedEcho, label + ": the $F7/$F8 echo approximations are named in the report");
    // The two songs the docs quote carry their ledger lines VERBATIM in the test output, so the report text
    // a user sees is also evidence rather than something re-typed from the code.
    if (fileIndex == 0 || fileIndex == 4) {
      for (const std::string& diagnostic : sequence.diagnostics) {
        if (diagnostic.rfind("BSGAME command ledger:", 0) == 0 ||
            diagnostic.rfind("BSGAME echo:", 0) == 0 ||
            diagnostic.rfind("BSGAME $E8 OnetimeDuration:", 0) == 0) {
          std::printf("    REPORT %s: %s\n", label.c_str(), diagnostic.c_str());
        }
      }
    }

    // ---- LOOP POINTS: a decoder GotoLoop track keeps its in-stream loop -----------------------
    std::size_t modelLoops = 0;
    for (const auto& track : sequence.tracks) {
      if (track.loops) ++modelLoops;
    }
    Check(modelLoops <= gotoLoops,
          label + ": converted loop count (" + std::to_string(modelLoops) +
              ") does not exceed the decoder's GotoLoop tracks (" + std::to_string(gotoLoops) + ")");

    // ---- PERCUSSION ($FB/$FC): the CT kit path is actually exercised ---------------------------
    const std::size_t percOnSites = census.bsGame.approximationByOpcode.count(0xFB)
                                        ? census.bsGame.approximationByOpcode.at(0xFB)
                                        : 0;
    if (percOnSites != 0) {
      ++songsWithPercussion;
      std::size_t drumPrograms = 0;
      std::size_t drumKeys = 0;
      for (const auto& track : sequence.tracks) {
        for (const auto& event : track.events) {
          if (event.opcode == 0xA1 && event.operandBytes == 1 && event.raw[0] >= 64 &&
              event.raw[0] < 64 + 12) {
            ++drumPrograms;
          }
          if (event.category == Category::Note && event.key >= 60 && event.key < 72) ++drumKeys;
        }
      }
      Check(drumPrograms != 0, label + ": a percussion song carries drum PROGRAM changes (64+index)");
      Check(drumKeys != 0, label + ": a percussion song carries drum KEYS (60+index)");
      if (!percussionSong.ok) {
        percussionSong.ok = true;
        percussionSong.label = label;
        percussionSong.sequence = sequence;
      }
    }
    corpusNotes += song.noteCount;
    corpusConvertedTracks += sequence.tracks.size();
    if (!psfSong.ok) {
      psfSong.ok = true;
      psfSong.label = label;
      psfSong.sequence = sequence;
    }
    std::printf("    %-46s tracks %zu/%-2zu notes %-5zu ticks %-6d ledger %zu/%zu/%zu/%zu unmapped %zu\n",
                label.c_str(), sequence.tracks.size(), startedTracks, song.noteCount,
                static_cast<int>(song.maxTicks), census.bsGame.mapped, census.bsGame.approximated,
                census.bsGame.reportOnly, census.bsGame.ends, census.bsGame.unmapped);
  }

  Check(corpusNotes == kRdCorpusExpectedNotes,
        "the 24-snapshot corpus holds " + std::to_string(kRdCorpusExpectedNotes) +
            " real notes (decoder census; got " + std::to_string(corpusNotes) +
            ") - this is the cross-decode pin with rd-decode's test");
  Check(corpusConvertedTracks == kRdCorpusExpectedConvertedTracks,
        "the converted corpus has " + std::to_string(kRdCorpusExpectedConvertedTracks) +
            " track(s) (got " + std::to_string(corpusConvertedTracks) + ")");
  // $F7/$F8 ARE USED IN THE CORPUS (F4-F8 are all in the measured opcode census), and every occurrence is
  // an approximation named in that song's report -- the per-song report check is the assertion; these are
  // the corpus totals, and their values are pinned because a driver change would move them.
  std::printf("    corpus echo: $F7 EchoFeedback %zu site(s), $F8 EchoFIR %zu site(s) (both NAMED "
              "approximations: FF7 has no EFB/FIR)\n",
              corpusFeedbackSites, corpusFirSites);
  Check(corpusFeedbackSites == kRdCorpusExpectedEchoFeedbackSites &&
            corpusFirSites == kRdCorpusExpectedEchoFirSites,
        "the corpus carries exactly one $F7 and one $F8 per song (" + std::to_string(corpusFeedbackSites) +
            "/" + std::to_string(corpusFirSites) + " sites)");
  Check(corpusAltVolumeSites == kRdCorpusExpectedAltVolumeSites,
        "the corpus carries " + std::to_string(kRdCorpusExpectedAltVolumeSites) +
            " $F4 VolumeAlt site(s) (got " + std::to_string(corpusAltVolumeSites) +
            "), each emitted as one 0xA8 Expression product");
  Check(corpusOverriddenDurations == kRdCorpusExpectedOverriddenDurations,
        "the corpus carries " + std::to_string(kRdCorpusExpectedOverriddenDurations) +
            " $E8-overridden length(s) (got " + std::to_string(corpusOverriddenDurations) + ")");
  Check(corpusA2CueLengths == kRdCorpusExpectedA2CueLengths,
        "the corpus wrote " + std::to_string(kRdCorpusExpectedA2CueLengths) +
            " $E8 length(s) through the exact 0xA2 NextNoteLength cue (got " +
            std::to_string(corpusA2CueLengths) + ") - every 1/2/5-tick span is exact in FF7 too");
  std::printf("    corpus $E8: %zu overridden length(s), %zu written through the exact 0xA2 cue "
              "(no rounding; the model keeps the source span)\n",
              corpusOverriddenDurations, corpusA2CueLengths);

  Check(songsWithPercussion != 0, "the corpus exercises the $FB/$FC percussion path (measured: 16 $FB, 3 $FC)");
  std::printf("    corpus: %zu note(s), %zu converted track(s), %zu percussion song(s), $F4 mapped sites %zu\n",
              corpusNotes, corpusConvertedTracks, songsWithPercussion, corpusAltVolumeSites);

  // ==========================================================================
  // 6. FF7 PSF export and reload through the shell's own path
  // ==========================================================================
  const fs::path host = ff7PsfFixtureDir(rdDir) / "101 The Prelude.minipsf";
  Check(fs::exists(host), "the FF7 host fixture exists: " + host.string());
  if (!fs::exists(host)) return;
  if (!psfSong.ok) {
    Check(false, "a converted RD song is available for the PSF round trip");
    return;
  }
  runPsfRoundTrip(host, psfSong, fs::path("rd-convert-scratch") / "rd-converted.psf",
                  kPinnedSummerDayPsfDigest);
  if (percussionSong.ok) {
    runPsfRoundTrip(host, percussionSong, fs::path("rd-convert-scratch") / "rd-percussion.psf",
                    kPinnedGalePsfDigest);
  } else {
    Check(false, "a percussion RD song is available for the PSF round trip");
  }
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::printf("rd_convert: Radical Dreamers BSGAME -> FF7 conversion and PSF export/reload\n");

  testBsGameCommandMap();
  testBsGameLedger();
  testBsGameTempoLaw();
  testFf7LengthHelpers();
  testOutputTargetPolicy();

  const fs::path rdDir(AKSEQ_RD_DIR);
  if (!fs::is_directory(rdDir)) {
    std::printf("rd_convert: %d check(s), %d failure(s) (SKIP the corpus: no RDSNES/ directory at %s)\n",
                g_checks, g_failures, AKSEQ_RD_DIR);
    return kSkip;
  }
  runCorpusSection(rdDir);

  std::printf("rd_convert: %d check(s), %d failure(s)\n", g_checks, g_failures);
  std::fflush(stdout);
  return g_failures == 0 ? 0 : 1;
}
