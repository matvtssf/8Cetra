// Akao Sequencer - the TARGET-DRIVER BAKE for FF6 (AKAO SNES V4).
//
// THE USER'S 2026-10-18 DRIVER-FIDELITY REPORT is this module's reason to exist: "if I am importing FF6
// music, and choosing the FF4 driver, I am expecting ... ALL selected drivers must change the way the
// sequencer plays, disabling features that the specific selected driver does not use, and utilizing the
// quirks that the selected drivers utilize." `target_bake.h` is the public contract; this file is FF6's
// rule set. FF4/FF5 have sibling files that own their own rules, and the shared skeleton
// (`target_bake.cpp`) owns the dispatcher and the cross-driver helpers used below, so the three bakes
// cannot word the same conversion differently.
//
// =============================================================================================
// WHAT FF6 (V4) KEEPS, WHICH IS THE OPPOSITE OF FF4
// =============================================================================================
//
// The V4 command table (docs/49 Section 4, docs/77 Section 5.6) has real commands for the things FF4 has
// to bake away, and `core/src/codec/snes/ff6_spc_encode.cpp` (what a V4 stream can actually carry) is the
// authority this file follows:
//
//   * ADSR commands `$DD`/`$DE`/`$DF`/`$E0`/`$E1` EXIST -> the model's 0xAD..0xB3 ADSR overrides are
//     KEPT. No GAIN bake, no fold into the instrument envelope, no release-only limitation.
//   * The slur `$E4` is a REAL command (docs/55) -> the model's 0xCC/0xCD slur spans are KEPT. FF4 and
//     V3 have to re-articulate; V4 retunes the sounding voice, which is what the FF7 model's slur means.
//   * Vibrato `$C9`/`$CA` and tremolo `$CB`/`$CC` are real commands -> 0xB4/0xB5 and 0xB8/0xB9/0xBA are
//     KEPT. FF4's tremolo is baked to volume commands; here there is nothing to bake.
//   * LEGATO is the exception, and it is measured rather than assumed: `$E6 LegatoOn` exists but
//     `$E7 LegatoOff` is a four-byte `ret` stub, and the ONLY thing that clears the legato flag is a
//     REST (docs/49 Section 8.2). An FF7 legato span therefore has no reliable OFF in V4, so the model's
//     0xD0/0xD1 commands are dropped through the shared helper and named (`report.legatoDropped`).
//
// =============================================================================================
// WHAT V4 DOES NOT CARRY, TAKEN FROM THE ENCODER'S OWN MEASURED DROP LIST
// =============================================================================================
//
// `ff6_spc_encode.cpp` already answered this for the export side; this bake drops EXACTLY the same
// classes so the played model and the exported file agree, and each class is counted in
// `report.droppedEvents` and named in `diagnostics` by the shared `dropEventsByOpcode`/`eventClassName`
// helpers (one wording for FF4/FF5/FF6):
//
//   * 0xA2 NextNoteLength            (V4 notes carry their own length; $E8 is its own command)
//   * 0xB2 AdsrReleaseRate           (the S-DSP's release is one fixed exponential fall, no operand)
//   * 0xB7/0xBB/0xBF envelope shapes (the hardware's ADSR phases ARE the shape; no register to write)
//   * 0xBC/0xBD/0xBE pan LFO family  (FF6 has no pan LFO; its `$CD` is a pan SLIDE, docs/50 Section 9)
//   * 0xCB ResetVoiceEffects         (no V4 command)
//   * 0xCE/0xCF, 0xD2/0xD3           (no delayed noise / pitch-mod variants)
//   * 0xD4/0xD5, 0xD6/0xD7           (no pitch side-chain, no pitch-to-volume)
//   * 0xD9 TuningRel                 (V4's `$DB` is an absolute register addend only)
//   * 0xDA/0xDB portamento on/off    (V4's portamento is the `$C8` per-note ramp, which is KEPT)
//   * 0xDC FixedDuration             (no V4 command)
//   * 0xDD/0xDE/0xDF depth fades     (no V4 fade commands)
//   * 0xE0..0xE7                     (no established V4 meaning)
//   * 0xEB ReverbDepthFade           (V4's `$F7`/`$F8` ramp feedback/FIR, not the depth)
//   * 0xEF CpuConditionalJump        (V4's counterpart is `$FC`, which the game CPU decides; never written)
//   * 0xF2 ProgramChangeNoAttack     (no attack-suppressed program change in V4)
//   * 0xF3, 0xFA..0xFC, 0xFF         (VGMTrans leaves them unimplemented)
//   * 0xF4..0xF9 overlay/alternate   (the S-DSP gives a track ONE voice; no second layer)
//   * 0xFD/0xFE meter events         (the V4 driver has no time-signature command; no music change)
//
// =============================================================================================
// DRUMS AS SEQUENCES: THE IMPORTANT FF6 CASE
// =============================================================================================
//
// THIS FILE IS THE V4 RULE SET, AND THREE TARGETS SHARE IT: FF6 (`ff6`), Chrono Trigger's rearranged
// V4-CT (`ct`, docs/94) and Radical Dreamers' V4-BSGAME (`rd`, docs/137). `bakeFf6Sequence` takes the target
// id, so every diagnostic names the driver it ran for instead of saying "FF6" for another game's
// conversion. `ct` joined them on 2026-12-06: before that the dispatcher refused a `ct` target by name, so
// a converted song played its FF7-shaped model against Chrono Trigger's own library rows.
//
// FF6 has NO drum mode. `$DC ProgramChange n` writes `n` straight into the S-DSP's SRCN, so **the
// program IS the sample** (docs/49 Section 10A) and percussion is merely a program whose sample is a
// drum. An FF7-shaped model carries FF7's kit model instead: one `0xEC DrumOn` selects a 12-record kit
// and the note's key selects the record. Playing that against the FF6 bank would apply FF7 kit
// articulation ids to FF6 library rows -- wrong samples -- and the kit data itself lives in the
// sequence image, which this bake does not receive.
//
// The shared `bakeDrumModeAsSequence` rule rewrites every hit into the two events FF6 uses -- an
// explicit `0xA1 ProgramChange` selecting the target bank's percussion articulation, then a note at
// that articulation's unity key (a drum has no pitch) -- and removes the `0xEC`/`0xED` markers, so the
// baked model never asks the Player for a drum kit. The target bank's percussion rows are found by NAME
// (`config::inferInstrumentKindFromName`); for the FF6 bank the names come from
// `FF6SNES/sample_library.json`, the same per-row manifest `buildFf6BankForImport` already treats as the
// single source of truth for row metadata. Unmapped hits are dropped, counted and named by the helper.
//
// =============================================================================================
// THE OFFSETS ARE RENUMBERED, WHICH IS THIS FILE'S ONE PIECE OF SHARED-SKELETON GLUE
// =============================================================================================
//
// The model's `Event::offset` is not decoration: the Player resolves a jump destination and a loop point
// by finding the event whose offset equals it (timeline_expand.cpp / player.cpp). This bake INSERTS
// program changes and REMOVES events, so after the rules have run the offsets must be renumbered together
// with the branch targets and the loop bracket, or a loop would silently be unwired. That renumbering is
// here rather than in the shared skeleton because it is the per-driver rules that rewrite events -- and
// every track is renumbered, so a track that lost nothing is still self-consistent.
#include "target_bake_internal.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace akseq::play::detail {
namespace {

using codec::akao::Event;
using codec::akao::Sequence;
using codec::akao::Track;



bool isBranchOpcode(std::uint8_t opcode) noexcept {
  return opcode == 0xEE || opcode == 0xEF || opcode == 0xF0 || opcode == 0xF1;
}

// --- the counts the report carries --------------------------------------------------------------

struct KeptCounts {
  int adsr = 0;
  int slurs = 0;
  int lfo = 0;  // vibrato + tremolo commands, both REAL on V4
};

KeptCounts countKeptClasses(const Sequence& sequence) {
  KeptCounts kept;
  for (const Track& track : sequence.tracks) {
    for (const Event& event : track.events) {
      switch (event.opcode) {
        case 0xAD: case 0xAE: case 0xAF: case 0xB0: case 0xB1: case 0xB3:
          ++kept.adsr;
          break;
        case 0xCC: case 0xCD:
          ++kept.slurs;
          break;
        case 0xB4: case 0xB5: case 0xB8: case 0xB9: case 0xBA:
          ++kept.lfo;
          break;
        default:
          break;
      }
    }
  }
  return kept;
}

// The class counts the FF6 diagnostics explain in V4 terms, taken from the SAME pre-drop snapshot as
// `countKeptClasses` (after the drop they are gone, and the explanation has to be about what was there).
struct DroppedEnvelopeCounts {
  int releaseOverrides = 0;
  int shapeModes = 0;
};

DroppedEnvelopeCounts countEnvelopeDrops(const Sequence& sequence) {
  DroppedEnvelopeCounts counts;
  for (const Track& track : sequence.tracks) {
    for (const Event& event : track.events) {
      if (event.opcode == 0xB2) ++counts.releaseOverrides;
      if (event.opcode == 0xB7 || event.opcode == 0xBB || event.opcode == 0xBF) ++counts.shapeModes;
    }
  }
  return counts;
}

// --- offset renumbering -------------------------------------------------------------------------

// THE MODEL'S OFFSETS ARE BYTE IDENTIFIERS. The Player resolves a jump destination and the loop bracket
// by finding the event whose `offset` equals them (timeline_expand.cpp / player.cpp), so after the rules
// insert program changes and remove events the offsets, the branch targets and `Track::loopPoint`/
// `loopEnd` must be renumbered TOGETHER. A target that named a REMOVED byte maps to the next surviving
// event at or after it -- the "first event at/after" rule the Player's own loop probe documents.
void renumberTrack(Track& track) {
  if (track.events.empty()) {
    track.loopPoint = 0;
    track.loopEnd = 0;
    track.endTick = 0;
    return;
  }
  const std::size_t count = track.events.size();
  std::vector<std::uint32_t> oldOffsets(count);
  std::vector<std::uint32_t> oldTargets(count, 0);
  for (std::size_t i = 0; i < count; ++i) {
    oldOffsets[i] = track.events[i].offset;
    oldTargets[i] = track.events[i].target;
  }
  const auto resolve = [&](std::uint32_t oldOffset) -> std::uint32_t {
    std::uint32_t best = static_cast<std::uint32_t>(count);
    std::uint32_t bestOld = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < count; ++i) {
      if (oldOffsets[i] >= oldOffset && oldOffsets[i] < bestOld) {
        bestOld = oldOffsets[i];
        best = static_cast<std::uint32_t>(i);
      }
    }
    return best;
  };
  std::vector<std::uint32_t> newTargets(count, 0);
  for (std::size_t i = 0; i < count; ++i) {
    track.events[i].offset = static_cast<std::uint32_t>(i);
    if (isBranchOpcode(track.events[i].opcode)) newTargets[i] = resolve(oldTargets[i]);
  }
  for (std::size_t i = 0; i < count; ++i) {
    if (isBranchOpcode(track.events[i].opcode)) track.events[i].target = newTargets[i];
  }
  track.loopPoint = resolve(track.loopPoint);
  track.loopEnd = resolve(track.loopEnd);
  track.endTick = track.events.back().tick + std::max<std::int32_t>(track.events.back().duration, 1);
}

// Percussion tracks that ALREADY play as programs (an FF8/FF9 import bakes its drums that way) need no
// drum-mode bake; counted so the report distinguishes them from "no drums at all".
int countAlreadyProgrammedPercussionTracks(const Sequence& sequence) {
  int count = 0;
  for (const Track& track : sequence.tracks) {
    if (track.voiceKind != codec::akao::VoiceKind::Percussion) continue;
    bool drumMode = false;
    for (const Event& event : track.events) {
      if (event.opcode == 0xEC) {
        drumMode = true;
        break;
      }
    }
    if (!drumMode) ++count;
  }
  return count;
}

}  // namespace

TargetBakeResult bakeFf6Sequence(const codec::akao::Sequence& sequence,
                                 std::shared_ptr<const AkaoBank> bank,
                                 std::string_view sourceDriverId,
                                 std::string_view targetDriverId) {
  // SAME-GAME IS A NO-OP BY DEFINITION: a model that came from a V4 driver already sounds like V4 (its
  // snapshot echo and its own bank are what make it sound like the game), so a bake would only risk
  // changing it. The dispatcher filters this before calling us; the branch stays so the rule is local and
  // testable. `targetDriverId` is FF6 by default and "rd" for Radical Dreamers' V4-BSGAME minor, which
  // shares this V4 rule set (docs/137 §3.7: the $C4-$F3 commands are FF6's unchanged).
  if (sourceDriverMatchesTarget(sourceDriverId, targetDriverId)) {
    return unbakedResult(sequence, std::move(bank), targetDriverId,
                         "the song's own driver is already " + bakeDriverLabel(targetDriverId) +
                             ", so its model is native to the target and needs no bake");
  }

  TargetBakeResult result = beginBakedResult(sequence, std::move(bank), targetDriverId);
  Sequence& baked = result.sequence;
  TargetBakeReport& report = result.report;

  // THE SNAPSHOT THE DIAGNOSTICS DESCRIBE. The counts are taken before the drop so the report can say
  // what WAS there and what V4 can or cannot do with it, in V4 vocabulary.
  const KeptCounts kept = countKeptClasses(baked);
  const DroppedEnvelopeCounts envelopeDrops = countEnvelopeDrops(baked);
  const AkaoBank* targetBank = result.bank.get();
  const int alreadyProgrammed = countAlreadyProgrammedPercussionTracks(baked);

  // 1. LEGATO, through the shared helper so FF4/FF5/FF6 word it identically.
  report.legatoDropped = dropLegatoCommands(baked);

  // 2. DRUMS AS SEQUENCES. The shared rule rewrites `0xEC` kit hits as ProgramChange + note on the target
  //    bank's percussion rows, removes the markers, and names the unmapped hits it drops.
  const DrumBakeResult drums = bakeDrumModeAsSequence(baked, targetBank, report);
  report.drumHitsBaked = drums.hitsBaked;
  report.drumHitsUnmapped = drums.hitsUnmapped;

  // 3. THE V4 COMMAND TABLE. Exactly the encoder's drop list; the shared helper removes, counts and names
  //    each class (report.droppedEvents included).
  // EVERY CLASS THE V4 ENCODER REFUSES, in one list (the encoder's command switch marks each of these
  // unreachable in a V4 stream; the order is the opcode order so the diagnostic order is deterministic).
  (void)dropEventsByOpcode(baked, report,
                     {
                         0xA2,  // NextNoteLength
                         0xB2,  // AdsrReleaseRate
                         0xB7,  // AdsrAttackMode
                         0xBB,  // AdsrSustainMode
                         0xBF,  // AdsrReleaseMode
                         0xBC,  // PanLfo
                         0xBD,  // PanLfoDepth
                         0xBE,  // PanLfoOff
                         0xCB,  // ResetVoiceEffects
                         0xCE,  // NoiseOnDelay
                         0xCF,  // NoiseDelayToggle
                         0xD2,  // PitchModOnDelay
                         0xD3,  // PitchModDelayToggle
                         0xD4,  // PitchSideChainOn
                         0xD5,  // PitchSideChainOff
                         0xD6,  // PitchToVolumeOn
                         0xD7,  // PitchToVolumeOff
                         0xD9,  // TuningRel
                         0xDA,  // PortamentoOn
                         0xDB,  // PortamentoOff
                         0xDC,  // FixedDuration
                         0xDD,  // VibratoDepthFade
                         0xDE,  // TremoloDepthFade
                         0xDF,  // PanLfoFade
                         0xE0,  // no established V4 meaning
                         0xE1, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7,
                         0xEB,  // ReverbDepthFade
                         0xEF,  // CpuConditionalJump
                         0xF2,  // ProgramChangeNoAttack
                         0xF3,  // unimplemented
                         0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9,  // overlay / alternate voices
                         0xFA, 0xFB, 0xFC, 0xFF,               // unimplemented
                         0xFD,  // TimeSignature
                         0xFE,  // Measure
                     });

  // 3b. FF4's GAIN ENVELOPES AS V4 ADSR COMMANDS (the reverse of the FF4-target GAIN bake).
  //
  // The user, 2026-10-19: "remember to convert from GAIN to ADSR when converting from FF4 to other drivers".
  // FF4's sequence has no ADSR command at all (the shape is the hardware GAIN envelope), so before this rule
  // an FF4 song baked for FF6 reported "adsr=0 releaseKept=0" and the exported file used V4's own
  // per-instrument table. The SOURCE BANK's articulation carries the measured GAIN -> PSX-ADSR approximation;
  // the shared rule writes it as explicit V4 ADSR field commands right after each $DC program change, so the
  // handler's table is overridden before the note starts.
  // PLACED BEFORE STEP 4 so the inserted events get their offsets renumbered with everything else.
  const bool sourceIsFf4Bank =
      targetBank == nullptr || targetBank->sourceDriverId.empty() || targetBank->sourceDriverId == "ff4";
  if (sourceDriverId == "ff4" && sourceIsFf4Bank) {
    const int adsrCommands = bakeFf4EnvelopesAsAdsr(baked, targetBank, report);
    if (adsrCommands > 0) {
      report.diagnostics.push_back(
          "GAIN -> ADSR bake: " + std::to_string(report.gainToAdsrInstruments) +
          " FF4 instrument envelope(s) -- the bank's measured GAIN->ADSR approximation -- written as " +
          std::to_string(adsrCommands) +
          " explicit V4 ADSR field command(s) ($DD/$DE/$DF/$E0 forms) after each $DC program change, so the "
          "exported FF6 file reproduces FF4's GAIN-derived shape instead of V4's per-program $1A80 table; "
          "FF4's GAIN release has no V4 operand (the S-DSP's release is the hardwired KOFF) and is not "
          "invented");
    }
  }

  // 4. RENUMBER the offsets, branch targets and loop brackets: the rules above inserted and removed
  //    events, and the Player resolves destinations by offset.
  for (Track& track : baked.tracks) renumberTrack(track);

  // 5. THE REPORT, in a fixed order so two bakes of the same input produce identical diagnostics.
  report.adsrEventsBaked = 0;       // nothing is folded: V4 carries the ADSR commands
  report.adsrReleaseKept = 0;
  report.slursToPitchShift = 0;     // FF6 keeps slurs: this is not FF4/FF5's rule
  report.tremoloBakedToVolume = 0;  // FF6 keeps tremolo: likewise

  if (kept.adsr > 0) {
    report.diagnostics.push_back(
        std::to_string(kept.adsr) + " ADSR field command(s) KEPT: AKAO SNES V4 has real ADSR commands "
        "($DD/$DE/$DF/$E0/$E1), so there is no GAIN bake and no envelope fold (unlike FF4)");
  }
  if (kept.slurs > 0) {
    report.diagnostics.push_back(
        std::to_string(kept.slurs) + " slur command(s) KEPT: V4's $E4 suppresses the key-off and retunes "
        "the sounding voice, which IS the FF7 model's slur (docs/55); FF4/V3 re-articulate instead");
  }
  if (kept.lfo > 0) {
    report.diagnostics.push_back(
        std::to_string(kept.lfo) + " vibrato/tremolo command(s) KEPT: V4 has real $C9/$CB LFO commands, "
        "so nothing is baked to volume events");
  }
  if (report.legatoDropped > 0) {
    report.diagnostics.push_back(
        std::to_string(report.legatoDropped) + " legato command(s) dropped: V4's LegatoOff ($E7) is a ret "
        "stub and only a rest clears the legato flag (docs/49 Section 8.2), so an FF7 legato span cannot "
        "be carried reliably");
  }
  if (drums.hitsBaked > 0) {
    report.diagnostics.push_back(
        std::to_string(drums.hitsBaked) + " drum hit(s) baked as $DC ProgramChange + note on the " +
        bakeDriverLabel(targetDriverId) +
        " bank's percussion rows: the FF7-shaped 0xEC drum mode has no operand in this driver, so each "
        "kit hit becomes an ordinary note on a percussion row (docs/49 Section 10A)");
  }
  if (drums.hitsUnmapped > 0) {
    // WHY a hit had no row, in this bake's own words: the shared helper counts the drop, and this names
    // the target-bank fact that made it unavoidable.
    std::string why;
    if (targetBank == nullptr) {
      why = "no target bank was supplied to the bake";
    } else if (targetBank->empty()) {
      why = "the target bank is empty";
    } else {
      const std::vector<PercussionRow> rows = percussionRows(*targetBank);
      if (rows.empty()) {
        why = "the target bank carries no articulation whose name classifies as a drum "
              "(config::inferInstrumentKindFromName), so there is no " +
              bakeDriverLabel(targetDriverId) + " percussion row to select";
      } else {
        why = "the target bank's name-classified percussion row list is shorter than the source kit's "
              "record list (" + std::to_string(rows.size()) + " row(s))";
      }
    }
    report.diagnostics.push_back("drum mapping: " + std::to_string(drums.hitsUnmapped) +
                                 " hit(s) could not select a " + bakeDriverLabel(targetDriverId) +
                                 " percussion row because " + why);
  }
  if (alreadyProgrammed > 0) {
    report.diagnostics.push_back(
        std::to_string(alreadyProgrammed) + " percussion track(s) already play as program+note: a "
        "converted source's drums are baked as programs by its importer, so no " +
        bakeDriverLabel(targetDriverId) + " drum-mode bake applies");
  }
  if (envelopeDrops.releaseOverrides > 0) {
    report.diagnostics.push_back(
        std::to_string(envelopeDrops.releaseOverrides) + " ADSR release-rate override(s) dropped: AKAO "
        "SNES V4 has no release operand, because the S-DSP's release is one fixed exponential fall");
  }
  if (envelopeDrops.shapeModes > 0) {
    report.diagnostics.push_back(
        std::to_string(envelopeDrops.shapeModes) + " ADSR envelope-shape mode(s) dropped: the S-DSP's "
        "ADSR phases have the hardware's shape, so there is no register to write and no musical loss");
  }
  if (report.diagnostics.empty()) {
    report.diagnostics.push_back(
        "nothing needed baking for this model: AKAO SNES V4 already carries every event it holds (ADSR, "
        "slur and vibrato/tremolo included), and it has no drum-mode track");
  }
  report.diagnostics.push_back(
      bakeDriverLabel(targetDriverId) +
      " target: the model now uses the V4 vocabulary this driver and its V4 export encoder both "
      "understand; the " + std::to_string(report.droppedEvents) +
      " dropped event(s) above are the only things V4 cannot express");
  return result;
}

}  // namespace akseq::play::detail


