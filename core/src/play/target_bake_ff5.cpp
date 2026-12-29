// Akao Sequencer — the FF5 (AKAO SNES V3) TARGET-DRIVER BAKE.
//
// WHY THIS FILE EXISTS. The user, 2026-10-18: "If the FF4/5/6 drivers are working the way they should,
// they should SOUND LIKE FF4/FF5/FF6, not like FF7 or FF8 or FF9. ... ALL selected drivers must change the
// way the sequencer plays, disabling features that the specific selected driver does not use, and
// utilizing the quirks that the selected drivers utilize." `bakeForTargetDriver` (target_bake.h) returns a
// COPY of the FF7-shaped editing model in which the FF5 driver's own expectations hold; the shell plays
// THAT copy against the FF5 bank, and the editor keeps the original.
//
// FF5's RULES come from its own document and its own converter, not from a generic driver guess:
//
//   1. ADSR COMMANDS EXIST. V3 has `$EB` AdsrAttack / `$EC` AdsrDR / `$ED` AdsrSL / `$EE` AdsrSR and `$EF`
//      Reset — the FF4 `$DC`-GAIN bake does NOT apply, so the model's per-note ADSR overrides are KEPT.
//      V3's RELEASE is not a command at all: the S-DSP's KOFF is hardwired, so a `0xB2` release override
//      cannot be expressed and is dropped and named on its own line. The FF4 release-only rule does not
//      exist here either.
//   2. NO SLUR COMMAND. A slur is rewritten as the pitch shift it produces by the SHARED rule
//      (`detail::rewriteSlurSpansAsPitchShifts`), so FF4/FF5/FF6 cannot drift apart. FF5 uses the
//      HoldVoiceTie form because V3's index-12 held note suppresses the key-off (docs/44 section 4): each
//      retune becomes one `0xA4` PitchSlide plus a Tie — the cartridge's own `$D6` + tie figure. Legato is
//      dropped by the shared rule (V3 has no legato).
//   3. TREMOLO IS SUPPORTED (`$D9`/`$DA`) and is KEPT unchanged — no volume bake. Vibrato (`$D7`/`$D8`),
//      pan LFO (`$DB`/`$DC`), per-track echo (`$E2`/`$E3`), noise (`$DD`-`$DF`), pitch modulation
//      (`$E0`/`$E1`) and master volume (`$F8`) are V3 commands as well and are kept.
//   4. DRUMS ARE SEQUENCES. V3 has no drum-mode command: FF5's percussion is ordinary programs chosen per
//      hit (its own drum tracks re-issue `$EA`, docs/44 section 5.3). The shared rule
//      `detail::bakeDrumModeAsSequence` rewrites every hit as ProgramChange + Note against the TARGET
//      bank's percussion rows (found by name through `detail::percussionRows`, positional per kit key).
//      A hit with no target row is dropped, counted in `drumHitsUnmapped` AND `droppedEvents`, and named.
//   5. WHAT V3 CANNOT EXPRESS IS DROPPED, COUNTED AND NAMED, once per class, through the shared
//      `detail::dropEventsByOpcode` accounting. The list is V3's own command table (docs/77 section 5.5)
//      and the FF5 converter's measured drop list (`akao_snes_v3_convert.cpp`):
//        * the ADSR fields V3 has no command for: release rate (`0xB2`, the hardwired KOFF) and the three
//          mode commands (`0xB7`/`0xBB`/`0xBF`);
//        * FF7 tuning (`0xD8`/`0xD9`): V3's `$E9` exists but the converter drops it ("FF7's 0xD8 is a
//          different scale and no mapping is established"), so this file must not invent one;
//        * the queued/delayed effect forms (`0xCE`-`0xD7`), depth fades (`0xDD`-`0xDF`), portamento
//          (`0xDA`/`0xDB`) and the combined effect reset (`0xCB`): V3 has the immediate commands only;
//        * FF7-only control flow and voices (`0xEE`-`0xF9`): V3's `$FA`/`$F9` carry ARAM addresses this
//          model does not have, and it has no overlay/alternate voice or no-attack program change;
//        * the reverb-depth fade (`0xEB`): V3's `$F6` echo-volume fade operand law is unmeasured
//          (docs/58), so no faithful form exists;
//        * the time-signature/measure markers (`0xFD`/`0xFE`): V3 has no such command;
//        * FF7's timing FORMS (`0xA2` NextNoteLength, `0xDC` FixedDuration): the decoder has already
//          applied them to the notes' own lengths, so removing the form cannot move a note — V3 writes a
//          note's length into its own opcode.
//
// WHAT THE BAKE DOES NOT DO, stated so it cannot be mistaken for done: it does not touch `snesEcho` (the
// header's contract — echo is `codec::snes::reverbToEcho`'s job or the snapshot's own registers), it does
// not rewrite notes/timing/tempo/loop points, it does not mutate the input, it does not resample the bank,
// and it returns the caller's bank unchanged (FF5 folds no envelope, so no bank copy is needed).
//
// HONEST LIMIT FOR PLAYBACK: the in-app Player renders LFO rate/depth with its own (PS1-style) laws, while
// AKAO SNES V3's `$D7`-`$DC` operands are the driver's own lamps (docs/58). The bake keeps them as legal V3
// commands — no invented conversion — and the SPC exporter applies the V3 laws, so playback rate/depth are
// the driver's commands rather than a cycle-accurate S-DSP LFO. The report says this.
#include "target_bake_internal.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/play/akao_bank.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace akseq::play::detail {
namespace {

using codec::akao::Category;
using codec::akao::Event;
using codec::akao::Sequence;
using codec::akao::Track;

// FF7 event classes AKAO SNES V3 cannot express. Every one is removed through `dropEventsByOpcode`, counted
// once per class, and given an FF5-specific explanation below. 0xCC/0xCD (slur), 0xD0/0xD1 (legato) and
// 0xEC/0xED (drum mode) are NOT here: the three shared rules convert them.
constexpr std::uint8_t kFf5DroppedOpcodes[] = {
    // ADSR fields V3 has no command for.
    0xB2, 0xB7, 0xBB, 0xBF,
    // FF7 tuning (V3's $E9 scale is not established; the FF5 converter drops it).
    0xD8, 0xD9,
    // Queued/delayed effect forms, side-chains, portamento, depth fades.
    0xCE, 0xCF, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xDA, 0xDB, 0xDD, 0xDE, 0xDF,
    // Combined effect reset.
    0xCB,
    // FF7 control flow and voices with no V3 form.
    0xEE, 0xEF, 0xF0, 0xF1, 0xF2, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9,
    // Reverb-depth fade: V3's $F6 operand law is unmeasured.
    0xEB,
    // Time signature / measure: V3 has no such command.
    0xFD, 0xFE,
    // FF7 timing FORMS the decoder already applied.
    0xA2, 0xDC,
    // Bytes the FF7 format itself does not implement.
    0xE0, 0xE1, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xF3, 0xFA, 0xFB, 0xFC, 0xFF,
};

// The FF5 side of the sentence for a dropped class: the report otherwise speaks the generic "the target
// driver has no command" line, and the user asked for the target's own vocabulary.
[[nodiscard]] const char* ff5MissingReason(std::uint8_t opcode) {
  switch (opcode) {
    case 0xB2:
      return "AKAO SNES V3 has no release command: the release is the S-DSP's hardwired KOFF";
    case 0xB7:
    case 0xBB:
    case 0xBF:
      return "AKAO SNES V3 has no ADSR mode command; the S-DSP's modes are fixed";
    case 0xD8:
    case 0xD9:
      return "V3's $E9 tuning has no established scale against this form, and the FF5 converter drops it "
             "(docs/58): inventing a mapping would be worse than dropping it";
    case 0xCE:
    case 0xCF:
      return "V3's noise switch is the immediate $DE/$DF; it has no queued form";
    case 0xD2:
    case 0xD3:
      return "V3's pitch-modulation switch is the immediate $E0/$E1; it has no queued form";
    case 0xD4:
    case 0xD5:
      return "AKAO SNES V3 has no pitch side-chain";
    case 0xD6:
    case 0xD7:
      return "AKAO SNES V3 has no pitch-to-volume coupling";
    case 0xDA:
    case 0xDB:
      return "AKAO SNES V3 has a per-note $D6 pitch slide, not a portamento flag";
    case 0xDD:
      return "AKAO SNES V3 sets a vibrato depth ($D7/$D8); it does not fade one";
    case 0xDE:
      return "AKAO SNES V3 sets a tremolo depth ($D9/$DA); it does not fade one";
    case 0xDF:
      return "AKAO SNES V3 sets a pan-LFO depth ($DB/$DC); it does not fade one";
    case 0xCB:
      return "AKAO SNES V3 resets each effect with its own command and has no combined reset";
    case 0xEE:
    case 0xEF:
      return "V3's $FA operand is an ARAM address this model does not carry";
    case 0xF0:
    case 0xF1:
      return "AKAO SNES V3 has no conditional loop branch; its $F9 break carries an ARAM address";
    case 0xF2:
      return "V3's $EA ProgramChange always attacks; it has no no-attack form";
    case 0xF4:
    case 0xF5:
    case 0xF6:
    case 0xF7:
      return "AKAO SNES V3 has no overlay voice";
    case 0xF8:
    case 0xF9:
      return "AKAO SNES V3 has no alternate-voice mode";
    case 0xEB:
      return "V3's $F6 echo-volume-fade operand law is unmeasured (docs/58), so no faithful form exists";
    case 0xFD:
      return "AKAO SNES V3 has no time-signature command";
    case 0xFE:
      return "AKAO SNES V3 has no measure command";
    case 0xA2:
    case 0xDC:
      return "V3 writes each note's length into its own opcode; the decoder already applied this form to "
             "the notes, so dropping the form cannot move a note";
    default:
      return "AKAO SNES V3 has no command for this class";
  }
}

// ---- the ADSR accounting ----------------------------------------------------------------------------
//
// Rule 1 in the file header: V3 keeps the ADSR overrides, so `adsrEventsBaked` stays 0 and
// `adsrReleaseKept` stays 0 too (unlike FF4, NOTHING is kept as release-only: V3 has no release command
// and the kept fields are the full attack/decay/sustain/sustain-rate set). The report states both facts so
// a reader can tell the FF5 behaviour from the FF4 one.
struct AdsrAccounting {
  int kept = 0;               // attack/decay/sustain/sustain-rate/reset field commands that remain
  int releaseOverrides = 0;   // 0xB2 events in the INPUT (dropped above, reported in FF5's words)
};

[[nodiscard]] AdsrAccounting countAdsr(const Sequence& sequence) {
  AdsrAccounting accounting;
  for (const Track& track : sequence.tracks) {
    for (const Event& event : track.events) {
      switch (event.opcode) {
        case 0xAD:
        case 0xAE:
        case 0xAF:
        case 0xB0:
        case 0xB1:
        case 0xB3:
          ++accounting.kept;
          break;
        case 0xB2:
          ++accounting.releaseOverrides;
          break;
        default:
          break;
      }
    }
  }
  return accounting;
}

// The classes V3 keeps as its own commands, counted for the report's "kept natively" line so a conversation
// about the bake can point at what was NOT touched.
struct KeptEffectCounts {
  int vibrato = 0;
  int tremolo = 0;
  int panLfo = 0;
  int echo = 0;
  int loops = 0;
  int tempo = 0;
};

[[nodiscard]] KeptEffectCounts countKeptEffects(const Sequence& sequence) {
  KeptEffectCounts counts;
  for (const Track& track : sequence.tracks) {
    for (const Event& event : track.events) {
      switch (event.opcode) {
        case 0xB4:
        case 0xB6:
          ++counts.vibrato;
          break;
        case 0xB8:
        case 0xBA:
          ++counts.tremolo;
          break;
        case 0xBC:
        case 0xBE:
          ++counts.panLfo;
          break;
        case 0xC2:
        case 0xC3:
          ++counts.echo;
          break;
        case 0xC8:
        case 0xC9:
        case 0xCA:
          ++counts.loops;
          break;
        case 0xE8:
        case 0xE9:
          ++counts.tempo;
          break;
        default:
          break;
      }
    }
  }
  return counts;
}

// How many times each class in `kFf5DroppedOpcodes` occurs in the INPUT, so the FF5 explanation lines say
// how many were lost even though the shared accounting has already removed them from the copy.
[[nodiscard]] std::vector<std::pair<std::uint8_t, int>> countClasses(const Sequence& sequence) {
  std::vector<std::pair<std::uint8_t, int>> counts;
  const auto record = [&counts](std::uint8_t opcode) {
    for (auto& [seen, count] : counts) {
      if (seen == opcode) {
        ++count;
        return;
      }
    }
    counts.emplace_back(opcode, 1);
  };
  for (const Track& track : sequence.tracks) {
    for (const Event& event : track.events) {
      for (const std::uint8_t dropped : kFf5DroppedOpcodes) {
        if (event.opcode == dropped) {
          record(dropped);
          break;
        }
      }
    }
  }
  return counts;
}

}  // namespace

TargetBakeResult bakeFf5Sequence(const Sequence& sequence, std::shared_ptr<const AkaoBank> bank,
                                 std::string_view sourceDriverId) {
  // A model that already came from the FF5 driver needs no bake: its bank and its snapshot echo are what
  // make it sound like FF5. The dispatcher also gates this, but the per-driver function must be safe to
  // call on its own (and its report must say why nothing happened).
  if (sourceDriverMatchesTarget(sourceDriverId, "ff5")) {
    return unbakedResult(sequence, std::move(bank), "ff5",
                         "the model already comes from the AKAO SNES V3 (FF5) driver; no bake is needed");
  }

  TargetBakeResult result = beginBakedResult(sequence, std::move(bank), "ff5");
  Sequence& baked = result.sequence;
  TargetBakeReport& report = result.report;

  // Counted BEFORE the drops, because a dropped event no longer exists in the copy.
  const AdsrAccounting adsrBefore = countAdsr(sequence);
  const std::vector<std::pair<std::uint8_t, int>> droppedClasses = countClasses(sequence);

  // ---- 5. THE CLASSES V3 CANNOT EXPRESS ------------------------------------------------------------
  // The accounting is the shared one (`dropEventsByOpcode` increments droppedEvents and names every class
  // once); this file adds the FF5-specific explanation per class that actually occurred, so the report
  // speaks the target's vocabulary rather than a generic sentence. One opcode per call because the shared
  // helper takes an initializer_list and the class list is the driver's own table.
  int dropped = 0;
  for (const std::uint8_t opcode : kFf5DroppedOpcodes) {
    dropped += dropEventsByOpcode(baked, report, {opcode});
  }
  for (const auto& [opcode, count] : droppedClasses) {
    report.diagnostics.push_back(std::to_string(count) + " x " + eventClassName(opcode) +
                                 " dropped: " + ff5MissingReason(opcode));
  }

  // ---- 2. SLUR AND LEGATO --------------------------------------------------------------------------
  const int slurs = rewriteSlurSpansAsPitchShifts(baked, SlurBake::HoldVoiceTie);
  report.slursToPitchShift = slurs;
  const int legato = dropLegatoCommands(baked);
  report.legatoDropped = legato;

  // ---- 4. DRUMS AS SEQUENCES -----------------------------------------------------------------------
  const DrumBakeResult drums = bakeDrumModeAsSequence(baked, result.bank.get(), report);
  report.drumHitsBaked = drums.hitsBaked;
  report.drumHitsUnmapped = drums.hitsUnmapped;

  // ---- 6. FF4's GAIN ENVELOPES AS V3 ADSR COMMANDS (the reverse of the FF4-target bake) -------------
  //
  // The user, 2026-10-19: "remember to convert from GAIN to ADSR when converting from FF4 to other drivers".
  // FF4's sequence carries NO ADSR command -- the shape lives in the hardware GAIN envelope -- so without this
  // rule an FF4 song baked for FF5 reaches the encoder with no envelope information and the exported file uses
  // V3's own per-slot `$1AC0` table. The SOURCE BANK's articulation is the measured GAIN -> PSX-ADSR
  // approximation, and the shared rule writes it as explicit V3 ADSR field commands right after each `$EA`
  // program change (so they override what the handler loaded).
  const bool sourceIsFf4Bank =
      result.bank == nullptr || result.bank->sourceDriverId.empty() ||
      result.bank->sourceDriverId == "ff4";
  if (sourceDriverId == "ff4" && sourceIsFf4Bank) {
    const int adsrCommands = bakeFf4EnvelopesAsAdsr(baked, result.bank.get(), report);
    if (adsrCommands > 0) {
      report.diagnostics.push_back(
          "GAIN -> ADSR bake: " + std::to_string(report.gainToAdsrInstruments) +
          " FF4 instrument envelope(s) -- the bank's measured GAIN->ADSR approximation -- written as " +
          std::to_string(adsrCommands) +
          " explicit V3 ADSR field command(s) after each $EA program change, so the exported FF5 file "
          "reproduces FF4's GAIN-derived shape instead of V3's per-slot $1AC0 table; FF4's GAIN release has "
          "no V3 operand (the S-DSP's release is the hardwired KOFF) and is not invented");
    }
  }

  // ---- 1 + 3. KEPT BY V3 ---------------------------------------------------------------------------
  const AdsrAccounting adsrAfter = countAdsr(baked);
  const KeptEffectCounts kept = countKeptEffects(baked);
  report.adsrEventsBaked = 0;       // no GAIN/envelope fold applies to FF5
  report.adsrReleaseKept = 0;       // nothing is kept as "release only": V3's release is not a command
  report.tremoloBakedToVolume = 0;  // V3 has $D9/$DA

  // ---- THE REPORT ----------------------------------------------------------------------------------
  report.diagnostics.push_back(
      bakeDriverLabel("ff5") + " bake: per-note ADSR field override(s) KEPT (" +
      std::to_string(adsrAfter.kept) +
      ") -- V3 has $EB-$EE/$EF, so the FF4 GAIN-envelope bake does NOT apply; the S-DSP's release is the "
      "hardwired KOFF, so a release-rate override is not expressible here");
  if (adsrBefore.releaseOverrides > 0) {
    report.diagnostics.push_back(
        std::to_string(adsrBefore.releaseOverrides) +
        " ADSR release-rate override(s) cannot be expressed: AKAO SNES V3 has no release command (the "
        "release is the S-DSP's KOFF)");
  }
  report.diagnostics.push_back(
      bakeDriverLabel("ff5") + " bake: tremolo KEPT (" + std::to_string(kept.tremolo) +
      " event(s)) -- V3 has $D9/$DA, so no volume bake is needed; also kept natively: vibrato " +
      std::to_string(kept.vibrato) + ", pan LFO " + std::to_string(kept.panLfo) +
      ", per-track echo " + std::to_string(kept.echo) + ", loop event(s) " + std::to_string(kept.loops) +
      ", tempo " + std::to_string(kept.tempo));
  if (slurs > 0) {
    report.diagnostics.push_back(
        std::to_string(slurs) +
        " slur(s) written as pitch shifts: AKAO SNES V3 has no slur command; each retune becomes a "
        "PitchSlide (0xA4) plus a held note (Tie), the cartridge's own $D6 + tie figure (docs/44 section 4)");
  }
  if (legato > 0) {
    report.diagnostics.push_back(std::to_string(legato) +
                                 " legato command(s) dropped: AKAO SNES V3 has no legato command");
  }
  if (drums.hitsBaked > 0) {
    report.diagnostics.push_back(
        std::to_string(drums.hitsBaked) +
        " drum hit(s) baked as explicit ProgramChange + Note pairs on the target bank's percussion rows: "
        "AKAO SNES V3 has no drum mode; its percussion is ordinary programs chosen per hit");
  }
  if (dropped == 0 && slurs == 0 && legato == 0 && drums.hitsBaked == 0 && drums.hitsUnmapped == 0) {
    report.diagnostics.push_back(
        bakeDriverLabel("ff5") +
        " bake: no conversion was needed -- this model's event classes are all part of AKAO SNES V3's own "
        "command set (notes, ADSR $EB-$EF, vibrato/tremolo/pan LFO, pan, volume, echo, loops, tempo)");
  }

  // The honest playback limit, stated in the report so the user is not promised cycle accuracy.
  report.diagnostics.push_back(
      "playback limit: the in-app Player renders LFO rate/depth with its own laws while V3's $D7-$DC "
      "operands are the driver's own lamps (docs/58); the bake keeps them as legal V3 commands and the SPC "
      "exporter applies the V3 laws, so playback rate/depth are the driver's commands rather than a "
      "cycle-accurate S-DSP LFO");

  // The bank is the caller's, unchanged: no FF5 envelope fold needs a modified copy.
  return result;
}

}  // namespace akseq::play::detail
