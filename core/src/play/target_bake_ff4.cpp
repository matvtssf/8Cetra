// Akao Sequencer — the FF4 (AKAO SNES V1) TARGET-DRIVER BAKE rules.
//
// `target_bake.h` is the contract and `target_bake_internal.h` is the seam. This file is the FF4 half of the
// user's 2026-10-18 report: a model baked for FF4 must SOUND LIKE FF4, not like the PlayStation driver it
// came from. The FF4 driver (docs/24, docs/27, docs/31, docs/45, docs/77 Section 5.4) has:
//
//   * NO ADSR command. Its instruments carry a fixed note-on envelope (instant attack, 100% sustain) and
//     the audible shape is a hardware GAIN decay plus the `$DC` software level program. The only envelope
//     field the sequence may change is the RELEASE (`$DD GainRelease`). So this bake folds the model's
//     per-note attack/decay/sustain field commands into the INSTRUMENT envelopes of the bank it returns,
//     and leaves only the release events in the sequence (`adsrReleaseKept`).
//   * NO slur and NO legato command. A slur is baked as the pitch shift it produces (shared rule; FF4's
//     form keeps the note and puts the pitch slide on it, because V1 has no held-note key-off suppression),
//     and legato is dropped (`legatoDropped`).
//   * NO LFO for tremolo. Tremolo is baked as a series of Expression (0xA8) volume events at the model's
//     own rate and depth (`tremoloBakedToVolume`).
//   * NO drum mode. Drum hits are baked as ordinary ProgramChange + Note pairs selecting the target bank's
//     percussion articulations (`drumHitsBaked` / `drumHitsUnmapped`, shared rule).
//
// THE GAIN APPROXIMATION IS THE HONEST LIMIT OF THIS FILE, and it is one approximation per instrument:
//
//   The bank's `AkaoArticulation` envelope is a PlayStation ADSR; FF4's envelope is a GAIN rate. The bake
//   reads the SOURCE articulation's envelope (plus the model's per-note ADSR overrides for that program),
//   derives the GAIN rate it corresponds to through the MEASURED tables in `akao_bank.h` / docs/45
//   (`ff4DecayToSilenceMs`, `ff4GainDecayToSilenceMs`, and the project's GAIN->PSX sustain-rate fit that
//   `ff4InstrumentAdsrFields` already calibrates), and rewrites the articulation as the ADSR shape this
//   player renders for a GAIN envelope: instant attack, 100% "sustain level", and a SUSTAIN-SEGMENT
//   exponential decrease at that rate (the same shape `ff4InstrumentAdsrFields` writes for FF4's own
//   instruments), with FF4's 4.7 ms quick-cut release. The approximation is reported per changed
//   instrument: "GAIN envelope approximated as ADSR from docs/45 rates". What it cannot carry:
//     - an attack that is not FF4's instant one (the bank attack is always the instant one);
//     - a non-zero sustain FLOOR (GAIN decreases to silence; a PSX sustain level between 0 and 15 has no
//       target, and the bake uses the decay-to-silence form);
//     - a time-varying per-note envelope: the FF4 envelope is per INSTRUMENT, so the bake folds the LAST
//       override seen for each program into the bank and removes the events. A song that changed the
//       envelope mid-track for one instrument loses that change (named here, counted by the events folded).
//
// The sequence's per-note RELEASE events (0xB2) stay: on FF4 they are `$DD GainRelease`, legal and the one
// envelope override the hardware permits. The input sequence is never mutated (the bake works on a copy).
#include "target_bake_internal.h"

#include "akseq/codec/snes/akao_snes_v1.h"  // kBpmPerPeriod (the model's period -> BPM law)
#include "akseq/play/player.h"              // lfoRateHzForCode: the model's tremolo rate law

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace akseq::play {
namespace {

// FF4's `$DD GainRelease` indexes the driver's release table at $18C0 = 0xA0..0xB7: rates 0..23. A rate
// above 23 has no way into an FF4 sequence, so every derived rate is clamped here (and the clamp is
// reported with the instrument).
constexpr int kMaxFf4GainRate = 23;
// docs/45 Section 4.2: the driver's instant-to-GAIN level program (the shortest one). The bake does not
// have to write it (the model's own $DC/volume events are the sequence's business), but it names the
// mechanism in the diagnostics.
// The GAIN -> PlayStation sustain-rate fit the FF4 bank builder uses (`ff4InstrumentAdsrFields`): the
// values are the converter's fitted table (akao_snes_v1.cpp's private `kPsxSustainRateForGainRate`), and
// the four anchors the bank builder documents (rate 3 -> 73, 10 -> 60, 13 -> 56, 17 -> 54) are exactly
// this table's entries. Copied here because the bake needs the inverse direction too and that fit is not
// exposed; if the converter's fit changes, this table and `ff4InstrumentAdsrFields` move together.
constexpr std::array<std::uint8_t, 32> kPsxSustainRateForGainRate = {
    127, 79, 76, 73, 75, 68, 69, 71, 64, 66, 60, 62, 63, 56, 58, 59,
    52,  54, 55, 48, 49, 51, 44, 46, 40, 40, 43, 36, 37, 39, 34, 29};

// The model's own LFO clock is the FF7 player's; tremolo baking only needs the resulting Hz.
constexpr int kTremoloVolumeEventCap = 4096;

int clampGainRate(int rate) { return std::clamp(rate, 0, kMaxFf4GainRate); }

// The measured-time inverse of `psxDecayFieldForGainRate`: the GAIN rate whose measured time to -60 dB is
// nearest, proportionally, to the PSX decay field's measured time. Both sides are the project's measured
// laws (`akao_bank.h`), so this is the same fit the converter made, read backwards.
int gainRateForDecayField(int decayField) {
  const double psxMs = ff4DecayToSilenceMs(0, static_cast<unsigned>(std::clamp(decayField, 0, 15)));
  if (!(psxMs > 0.0)) return 0;
  int best = 1;
  double bestError = std::numeric_limits<double>::infinity();
  for (int rate = 1; rate <= kMaxFf4GainRate; ++rate) {
    const double error = std::fabs(std::log(ff4GainDecayToSilenceMs(static_cast<unsigned>(rate)) / psxMs));
    if (error < bestError) {
      bestError = error;
      best = rate;
    }
  }
  return best;
}

// The inverse of the GAIN -> PSX sustain-rate fit above: exact when the value is one of the table's, and
// nearest otherwise. The table's rate 24/25 collision (both 40) picks the lower rate, as the forward fit
// cannot distinguish them.
int gainRateForSustainRate(int sustainRate) {
  const int wanted = sustainRate & 0x7F;
  for (int rate = 0; rate < static_cast<int>(kPsxSustainRateForGainRate.size()); ++rate) {
    if (kPsxSustainRateForGainRate[static_cast<std::size_t>(rate)] == wanted) return clampGainRate(rate);
  }
  int best = 0;
  int bestDiff = 0x7FFFFFFF;
  for (int rate = 0; rate < static_cast<int>(kPsxSustainRateForGainRate.size()); ++rate) {
    const int diff =
        std::abs(static_cast<int>(kPsxSustainRateForGainRate[static_cast<std::size_t>(rate)]) - wanted);
    if (diff < bestDiff) {
      bestDiff = diff;
      best = rate;
    }
  }
  return clampGainRate(best);
}

// The GAIN rate an 8-field AKAO envelope corresponds to, in the project's FF4 encoding: a 100%-sustain
// hold is rate 0 (FF4's infinite hold); otherwise the sustain stage's rate is the bank's own encoding of
// the GAIN rate, and a missing sustain stage falls back to the decay stage's measured time.
int envelopeGainRate(const std::array<std::uint8_t, 8>& fields) {
  const int sustainLevel = fields[2] & 0x0F;
  const int sustainRate = fields[3] & 0x7F;
  if (sustainLevel == 0x0F && sustainRate == 0x7F) return 0;  // hold: no decay at all
  if (sustainRate != 0x7F) return gainRateForSustainRate(sustainRate);
  return gainRateForDecayField(fields[1] & 0x0F);
}

// ---- per-instrument folded ADSR overrides ------------------------------------------------------------
struct FoldedAdsr {
  bool hasDecay = false;
  int decayField = 15;
  bool hasLevel = false;
  int sustainLevel = 15;
  bool hasRate = false;
  int sustainRate = 0x7F;
  bool holdMode = false;  // 0xBB 0x01: the model asked for a hold, not a decrease
};

// The GAIN rate an articulation's folded model envelope asks for, or -1 when the overrides carry no
// decay/sustain shape (only an attack, which FF4 cannot vary anyway).
int foldedGainRate(const FoldedAdsr& folded) {
  if (folded.holdMode) return 0;
  if (folded.hasLevel && folded.sustainLevel == 0x0F && folded.hasRate && folded.sustainRate == 0x7F) {
    return 0;
  }
  if (folded.hasRate && folded.sustainRate != 0x7F) return gainRateForSustainRate(folded.sustainRate);
  if (folded.hasDecay) return gainRateForDecayField(folded.decayField);
  if (folded.hasLevel && folded.sustainLevel == 0x0F) return 0;
  return -1;
}

// The FF4 target envelope for a GAIN rate: the FF4 bank's own shape (`ff4InstrumentAdsrFields`), with the
// sustain-segment rate derived from the GAIN rate and the FF4 quick-cut release. Attack is FF4's instant
// one by construction.
std::array<std::uint8_t, 8> ff4GainEnvelopeFields(int gainRate) {
  std::array<std::uint8_t, 8> fields = ff4AdsrFields();
  const int rate = clampGainRate(gainRate);
  fields[3] = kPsxSustainRateForGainRate[static_cast<std::size_t>(rate)];
  fields[6] = rate == 0 ? 0x01 : 0x06;  // hold vs exponential decrease (ff4InstrumentAdsrFields's modes)
  return fields;
}

// A bank copy with the articulation envelopes rewritten (never the input bank). The merged articulation
// list is indexed by ABSOLUTE articulation id, and each collection's list holds its own slice, so both are
// updated to keep the bank self-consistent for the player and for any exporter that reads records.
std::shared_ptr<const AkaoBank> bakeBankEnvelopes(const AkaoBank& source,
                                                  const std::map<std::size_t, FoldedAdsr>& folded,
                                                  TargetBakeReport& report) {
  auto baked = std::make_shared<AkaoBank>(source);
  int approximated = 0;
  for (std::size_t articulation = 0; articulation < baked->articulations.size(); ++articulation) {
    AkaoArticulation& row = baked->articulations[articulation];
    const std::array<std::uint8_t, 8> before = row.adsrFields;
    int gainRate = envelopeGainRate(before);
    const auto found = folded.find(articulation);
    if (found != folded.end()) {
      const int foldedRate = foldedGainRate(found->second);
      if (foldedRate >= 0) gainRate = foldedRate;
    }
    gainRate = clampGainRate(gainRate);
    const std::array<std::uint8_t, 8> after = ff4GainEnvelopeFields(gainRate);
    if (after == before) continue;
    row.adsrFields = after;
    row.adsr = adsrFromFields(after.data());
    ++approximated;
    report.diagnostics.push_back(
        "instrument '" + baked->nameForArticulation(articulation) +
        "': GAIN envelope approximated as ADSR from docs/45 rates (GAIN rate " + std::to_string(gainRate) +
        " -> sustain rate " + std::to_string(static_cast<int>(after[3])) +
        "); the attack is folded to FF4's instant attack and the envelope decays to silence, not to a "
        "sustain floor");
  }
  // The collections' own articulation lists are the same rows by absolute id (docs/12 / AkaoBank::find).
  for (AkaoSampleCollection& collection : baked->collections) {
    for (std::size_t index = 0; index < collection.articulations.size(); ++index) {
      const std::size_t absolute = collection.startingArtId + index;
      if (absolute >= baked->articulations.size()) break;
      collection.articulations[index] = baked->articulations[absolute];
    }
  }
  if (approximated == 0) {
    report.diagnostics.push_back(
        "FF4 GAIN bake: every articulation already had the FF4 GAIN envelope shape, so no bank envelope "
        "needed rewriting");
  }
  return baked;
}

// Fold the model's per-note ADSR field commands into the bank and remove them from the sequence. The
// release command (0xB2) is KEPT: on FF4 it is `$DD GainRelease`, the one envelope override the driver
// permits. 0xB3 AdsrReset has no FF4 command, so it is dropped and counted.
std::shared_ptr<const AkaoBank> foldAdsrIntoBank(codec::akao::Sequence& baked,
                                                 std::shared_ptr<const AkaoBank> bank,
                                                 TargetBakeReport& report) {
  const auto isFieldCommand = [](std::uint8_t opcode) {
    return opcode == 0xAD || opcode == 0xAE || opcode == 0xAF || opcode == 0xB0 || opcode == 0xB1 ||
           opcode == 0xB7 || opcode == 0xBB || opcode == 0xBF || opcode == 0xB3;
  };

  if (bank == nullptr) {
    report.diagnostics.push_back(
        "FF4 ADSR bake could not be completed: there is no target bank, so the model's attack/decay/"
        "sustain field commands cannot be folded into instrument envelopes. They are left in the sequence "
        "and the FF4 exporter will report them as dropped");
    return bank;
  }

  std::map<std::size_t, FoldedAdsr> folded;
  int fieldEvents = 0;
  int releaseKept = 0;
  int resets = 0;
  int attackFolded = 0;
  for (codec::akao::Track& track : baked.tracks) {
    int current = static_cast<int>(bank->articulationForProgram(0));
    std::vector<codec::akao::Event> kept;
    kept.reserve(track.events.size());
    for (codec::akao::Event& event : track.events) {
      if (event.opcode == 0xA1) {
        current = static_cast<int>(bank->articulationForProgram(event.raw[0]));
        kept.push_back(std::move(event));
        continue;
      }
      if (isFieldCommand(event.opcode)) {
        if (event.opcode == 0xB3) {
          ++resets;  // dropped below through the shared dropped-class accounting
          continue;
        }
        ++fieldEvents;
        if (current < 0) continue;  // no instrument to fold into; the event is still removed (FF4 cannot)
        FoldedAdsr& target = folded[static_cast<std::size_t>(current)];
        switch (event.opcode) {
          case 0xAD:
          case 0xB7:
            ++attackFolded;
            break;
          case 0xAE:
            target.hasDecay = true;
            target.decayField = static_cast<int>(event.raw[0] & 0x0F);
            break;
          case 0xAF:
            target.hasLevel = true;
            target.sustainLevel = static_cast<int>(event.raw[0] & 0x0F);
            break;
          case 0xB0:
            target.hasDecay = true;
            target.decayField = static_cast<int>(event.raw[0] & 0x0F);
            target.hasLevel = true;
            target.sustainLevel = static_cast<int>(event.raw[1] & 0x0F);
            break;
          case 0xB1:
            target.hasRate = true;
            target.sustainRate = static_cast<int>(event.raw[0] & 0x7F);
            break;
          case 0xBB:
            if (event.raw[0] == 0x01) target.holdMode = true;
            break;
          default:
            break;  // release mode 0xBF: no FF4 counterpart but the bank release is FF4's quick cut
        }
        continue;
      }
      if (event.opcode == 0xB2) {
        ++releaseKept;  // legal on FF4: $DD GainRelease
        kept.push_back(std::move(event));
        continue;
      }
      kept.push_back(std::move(event));
    }
    track.events = std::move(kept);
  }
  report.adsrEventsBaked = fieldEvents;
  report.adsrReleaseKept = releaseKept;
  if (attackFolded > 0) {
    report.diagnostics.push_back(
        std::to_string(attackFolded) +
        " attack-rate command(s) folded to FF4's instant attack: the driver has no attack rate to set");
  }
  if (resets > 0) {
    char line[160];
    std::snprintf(line, sizeof(line),
                  "%d ADSR reset event(s) (0xB3) dropped: FF4 has no command that restores an instrument's "
                  "own envelope",
                  resets);
    report.droppedEvents += resets;
    report.diagnostics.push_back(line);
  }
  if (fieldEvents > 0) {
    report.diagnostics.push_back(
        std::to_string(fieldEvents) +
        " attack/decay/sustain field command(s) folded into the instrument envelopes of the returned bank "
        "(FF4 has no ADSR command; docs/27, docs/45)");
  }
  if (releaseKept > 0) {
    report.diagnostics.push_back(
        std::to_string(releaseKept) +
        " release event(s) kept: on FF4 the per-note release is the one envelope override the driver "
        "permits (`$DD GainRelease`, docs/45 Section 5.2)");
  }
  return bakeBankEnvelopes(*bank, folded, report);
}

// ---- tremolo -> volume ------------------------------------------------------------------------------
//
// FF4 V1 has no LFO command. The model's 0xB8 Tremolo (delay, rate code, shape) + 0xB9 depth become a run
// of 0xA8 Expression events: the model's own rate (via the player's `lfoRateHzForCode`, so the bake and the
// preview agree on what the tremolo was) and a swing taken from the depth the same way the player applies
// it (volume multiplier 1 - depth/128 .. 1). The span is the tremolo's own arming: 0xB8 .. 0xBA/end of
// track. The event count is capped; the cap is reported.
int bakeTremoloAsVolume(codec::akao::Sequence& baked, TargetBakeReport& report, double bpm) {
  const double ppqn = baked.ppqn > 0 ? static_cast<double>(baked.ppqn) : 48.0;
  const double ticksPerSecond = std::max(bpm, 1.0) * ppqn / 60.0;
  int commands = 0;
  int generated = 0;
  bool capped = false;
  for (codec::akao::Track& track : baked.tracks) {
    std::vector<codec::akao::Event> rewritten;
    rewritten.reserve(track.events.size());
    for (std::size_t index = 0; index < track.events.size(); ++index) {
      codec::akao::Event& event = track.events[index];
      if (event.opcode != 0xB8) {
        if (event.opcode == 0xB9 || event.opcode == 0xBA) continue;  // consumed with their 0xB8/own span
        rewritten.push_back(std::move(event));
        continue;
      }
      const int rateCode = event.raw[1];
      const int shape = event.raw[2];
      int depth = 64;  // no 0xB9 beside it: a mid-depth swing rather than almost none
      std::size_t consumed = 1;
      if (index + 1u < track.events.size() && track.events[index + 1u].opcode == 0xB9) {
        depth = track.events[index + 1u].raw[0] & 0x7F;
        consumed = 2;
      }
      // The span runs to the next TremoloOff, or to the end of the track.
      int endTick = static_cast<int>(track.endTick);
      std::size_t offIndex = index + consumed;
      for (; offIndex < track.events.size(); ++offIndex) {
        if (track.events[offIndex].opcode == 0xBA) {
          endTick = track.events[offIndex].tick;
          break;
        }
      }
      if (endTick <= event.tick) {
        endTick = event.tick + 1;
      }
      double hz = lfoRateHzForCode(rateCode, shape);
      if (!(hz > 0.0)) hz = 5.0;  // documented fallback for a zero rate code
      const int halfTicks =
          std::max(1, static_cast<int>(std::lround(ticksPerSecond / (2.0 * hz))));
      const int low = 127 - (127 * depth + 64) / 128;
      const int high = 127;
      int step = 0;
      for (int tick = event.tick; tick < endTick; tick += halfTicks, ++step) {
        if (generated >= kTremoloVolumeEventCap) {
          capped = true;
          break;
        }
        codec::akao::Event volume;
        volume.opcode = 0xA8;  // Expression: the FF4 exporter writes it as a $F2 volume set
        volume.category = codec::akao::Category::Control;
        volume.mnemonic = "Expression";
        volume.tick = tick;
        volume.operandBytes = 1;
        volume.raw[0] = static_cast<std::uint8_t>((step % 2) == 0 ? low : high);
        volume.operand = volume.raw[0];
        rewritten.push_back(std::move(volume));
        ++generated;
      }
      ++commands;
      // ADVANCE PAST THE CONSUMED 0xB8/0xB9. The loop's `++index` adds one more, so the next iteration
      // lands at `index + consumed`. This used to be `index = consumed - 1u`, which resets to 0 (or 1) and
      // re-scans the track from its start for ever: a 0xB8 event then grew `rewritten` without bound and the
      // process' memory (and the system page file) ran away. Found 2026-10-18 by the FF4 bake test aborting
      // and the page file exploding while it ran.
      index += consumed - 1u;
    }
    track.events = std::move(rewritten);
  }
  report.tremoloBakedToVolume = commands;
  if (commands > 0) {
    char line[320];
    std::snprintf(line, sizeof(line),
                  "%d tremolo command(s) baked as %d Expression (0xA8) volume event(s) at the model's own "
                  "rate and depth: the target driver has no LFO command (docs/77 Section 5.4)%s",
                  commands, generated, capped ? " [capped; the rest of the oscillation is unfilled]" : "");
    report.diagnostics.push_back(line);
  }
  return generated;
}

// The model's tempo, for the tremolo rate's tick conversion: the first 0xE8 the song writes, else the
// player's default 120 BPM (the bake reports the fallback). Kept deterministic (first event in track
// order) rather than "whatever the player is at".
double modelBpm(const codec::akao::Sequence& sequence, bool* found) {
  *found = false;
  for (const codec::akao::Track& track : sequence.tracks) {
    for (const codec::akao::Event& event : track.events) {
      if (event.opcode == 0xE8) {
        const int period = static_cast<int>(event.raw[0] | (event.raw[1] << 8));
        if (period > 0) {
          *found = true;
          return static_cast<double>(period) * codec::snes::kBpmPerPeriod;
        }
      }
    }
  }
  return 120.0;
}

}  // namespace

namespace detail {

TargetBakeResult bakeFf4Sequence(const codec::akao::Sequence& sequence,
                                 std::shared_ptr<const AkaoBank> bank,
                                 std::string_view sourceDriverId) {
  if (sourceDriverMatchesTarget(sourceDriverId, "ff4")) {
    return unbakedResult(sequence, std::move(bank), "ff4",
                         "the song's own driver is already AKAO SNES V1, so its model is native to FF4 "
                         "and needs no bake");
  }
  TargetBakeResult result = beginBakedResult(sequence, std::move(bank), "ff4");
  TargetBakeReport& report = result.report;

    // 1. TREMOLO -> volume. First, because it creates 0xA8 events the rest of the bake must not touch.
  bool tempoFound = false;
  const double bpm = modelBpm(sequence, &tempoFound);
  (void)bakeTremoloAsVolume(result.sequence, report, bpm);
  if (!tempoFound) {
    report.diagnostics.push_back(
        "no tempo event in the model: the tremolo bake used the player's 120 BPM default to convert its "
        "rate to ticks");
  }

    // 2. SLURS -> the pitch shift they produce (FF4 form: keep the note, put the slide on it - V1 has no
  //    held-note key-off suppression). 3. LEGATO -> dropped.
  const int slurs = rewriteSlurSpansAsPitchShifts(result.sequence, SlurBake::KeepNotePitchSlide);
  report.slursToPitchShift = slurs;
  if (slurs > 0) {
    report.diagnostics.push_back(
        std::to_string(slurs) +
        " slur span(s) rewritten as pitch shifts: AKAO SNES V1 has no slur command, so each retune keeps "
        "its note and carries a 0xA4 PitchSlide (an FF4 $D6 arm) from the previous sounding pitch to the "
        "new one");
  }
  const int legato = dropLegatoCommands(result.sequence);
  report.legatoDropped = legato;
  if (legato > 0) {
    report.diagnostics.push_back(
        std::to_string(legato) +
        " legato command(s) dropped: AKAO SNES V1 has no legato behaviour and no command for it");
  }

    // 4. DRUMS -> program-change + note pairs, through the target bank's percussion articulations.
  const DrumBakeResult drums = bakeDrumModeAsSequence(result.sequence, result.bank.get(), report);
  report.drumHitsBaked = drums.hitsBaked;
  report.drumHitsUnmapped = drums.hitsUnmapped;
  if (drums.hitsBaked > 0) {
    report.diagnostics.push_back(
        std::to_string(drums.hitsBaked) +
        " drum hit(s) baked as ProgramChange + Note pairs: FF4 has no drum mode, and its percussion "
        "instruments are selected by the ordinary $DB ProgramChange");
  }

    // 5. ADSR -> the BANK's GAIN envelopes, with only the release kept in the sequence.
  result.bank = foldAdsrIntoBank(result.sequence, result.bank, report);

    // 6. EVERY OTHER CLASS FF4 CANNOT EXPRESS, dropped and named per class. (0xB3 is counted by the ADSR
  //    fold above; 0xB8/0xB9/0xBA were consumed by the tremolo bake; 0xEC/0xED by the drum bake; 0xCC/0xCD
  //    and 0xD0/0xD1 by their own rules.)
  (void)dropEventsByOpcode(result.sequence, report,
                           {0xA2, 0xC0, 0xC1, 0xD8, 0xD9, 0xDC, 0xEE, 0xEF, 0xF0, 0xF1, 0xF2, 0xF3,
                            0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFD, 0xFE});

    // 7. THE BAKE'S OWN HONEST SUMMARY: what the target's vocabulary made possible, and what it cost.
  const std::string label = bakeDriverLabel("ff4");
  std::string summary = "baked for " + label + " (FF4): ";
  summary += std::to_string(report.slursToPitchShift) + " slur span(s) -> pitch shifts, ";
  summary += std::to_string(report.legatoDropped) + " legato command(s) dropped, ";
  summary += std::to_string(report.tremoloBakedToVolume) + " tremolo command(s) -> volume events, ";
  summary += std::to_string(report.drumHitsBaked) + " drum hit(s) -> program+note pairs (" +
             std::to_string(report.drumHitsUnmapped) + " unmapped), ";
  summary += std::to_string(report.adsrEventsBaked) +
             " ADSR field event(s) folded into the bank's GAIN envelopes (" +
             std::to_string(report.adsrReleaseKept) + " release event(s) kept), ";
  summary += std::to_string(report.droppedEvents) + " event(s) dropped";
  report.diagnostics.push_back(std::move(summary));
  // NAME THE DIRECTION. The other direction of the same rule ("GAIN -> ADSR", FF5/FF6 targets) reports its own
  // line; a reader comparing two exports must be able to tell which conversion produced which envelope.
  report.diagnostics.push_back(
      "ADSR -> GAIN bake: " + std::to_string(report.adsrEventsBaked) +
      " per-note ADSR field event(s) folded into the bank's GAIN envelopes (" +
      std::to_string(report.adsrReleaseKept) +
      " release override(s) kept as $DD GainRelease, the one envelope field an FF4 sequence may carry), so the "
      "exported FF4 file inherits FF4's measured GAIN shape rather than a PlayStation ADSR");
  if (result.bank == nullptr) {
    report.diagnostics.push_back(
        "the bake's returned bank is null: the caller supplied no bank, so the FF4 GAIN envelope rewrite "
        "and the drum articulation mapping could not be applied. The model changes above are still the "
        "FF4 command-set conversion; the envelope/drum parts are reported as incomplete rather than "
        "pretended");
  }
  return result;
}

}  // namespace detail
}  // namespace akseq::play
