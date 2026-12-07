// Akao Sequencer — the target-driver bake: the dispatcher and the rules SHARED by FF4/FF5/FF6.
//
// `target_bake.h` is the contract. This file owns three things:
//
//   1. THE DISPATCH. `bakeForTargetDriver` validates the target against the driver registry, decides
//      whether a bake is needed at all (a song whose document came from the target's own driver is already
//      native), and hands the model to the target's rule file.
//   2. THE SHARED RULES. Slur spans -> pitch shifts, legato -> dropped, drum mode -> program-change+note
//      pairs, and the dropped-class accounting. These are implemented once here because the three SNES
//      drivers must not disagree about the same user-facing rule ("slurs converted to pitch shifts",
//      "drums baked as sequences", docs/87 and the user's report in target_bake.h).
//   3. THE RESULT SKELETON. Every rule starts from `beginBakedResult` and returns `unbakedResult` when no
//      bake is needed/wanted, so the "unchanged copy + a named reason" shape cannot drift between files.
//
// THE DRIVERS' OWN FILES keep only what is genuinely theirs: which commands their driver carries, their
// ADSR/GAIN story, how their instrument envelopes are written, and their own dropped-class table.
#include "target_bake_internal.h"

#include "akseq/config/driver.h"
#include "akseq/config/instrument_model.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <map>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace akseq::play {
namespace {

// The shared slur rule's ramp length: a quick transition followed by the hold. Six ticks at PPQN 48 is a
// 1/32-note at 4/4, i.e. an audible but musical portamento step; using the whole note would be a
// glissando, which is not what a slur is.
constexpr int kSlurRampTicks = 6;

}  // namespace


namespace detail {

// --- THE FF7 MODEL'S NOTE/TIE/LENGTH LADDER, shared with the noise-zone export bake -------------------
//
// The FF7 model's delta-time ladder (docs/02, `deltaTimeTable()`); the slur split and the zone-split
// below write ties that use these lengths so the baked model is still a legal FF7-shaped sequence.
constexpr std::array<int, 11> kFf7Lengths{192, 96, 48, 32, 24, 16, 12, 8, 6, 4, 3};

// The opcode of a model Tie for the length index `note.opcode % 11` (class 12, docs/02 / akakao_seq.cpp).
std::uint8_t tieOpcodeFor(const codec::akao::Event& note) noexcept {
  return static_cast<std::uint8_t>(12 * 11 + (note.opcode % 11));
}

// The note opcode for `key`/`lengthIndex`, the same packing the decoder reads (`class*11 + lengthIndex`).
std::uint8_t noteOpcodeFor(int key, int lengthIndex) noexcept {
  return static_cast<std::uint8_t>(((key % 12) + 12) % 12 * 11 + lengthIndex);
}

// Exact decomposition of `ticks` into the model's delta-time ladder, largest first, or false when the
// count cannot be written at all (1, 2 and 5 ticks are the only gaps below 193).
bool decomposeFf7Lengths(int ticks, std::vector<int>* parts) {
  parts->clear();
  if (ticks < 0) return false;
  if (ticks == 0) return true;
  std::vector<int> count(static_cast<std::size_t>(ticks) + 1u, -1);
  std::vector<int> pick(static_cast<std::size_t>(ticks) + 1u, -1);
  count[0] = 0;
  for (int t = 1; t <= ticks; ++t) {
    for (const int length : kFf7Lengths) {
      if (length > t) continue;
      const int previous = count[static_cast<std::size_t>(t - length)];
      if (previous < 0) continue;
      const int candidate = previous + 1;
      if (count[static_cast<std::size_t>(t)] < 0 || candidate < count[static_cast<std::size_t>(t)]) {
        count[static_cast<std::size_t>(t)] = candidate;
        pick[static_cast<std::size_t>(t)] = length;
      }
    }
  }
  if (count[static_cast<std::size_t>(ticks)] < 0) return false;
  for (int t = ticks; t > 0;) {
    const int length = pick[static_cast<std::size_t>(t)];
    if (length <= 0) return false;
    parts->push_back(length);
    t -= length;
  }
  std::sort(parts->begin(), parts->end(), [](int a, int b) { return a > b; });
  return true;
}

// --- results the rules start from --------------------------------------------------------------------

TargetBakeResult unbakedResult(const codec::akao::Sequence& sequence,
                               std::shared_ptr<const AkaoBank> bank, std::string_view targetDriverId,
                               std::string reason) {
  TargetBakeResult result;
  result.sequence = sequence;  // the caller keeps the unbaked model; this is the unchanged copy
  result.bank = std::move(bank);
  result.report.targetDriverId = std::string(targetDriverId);
  result.report.baked = false;
  if (!reason.empty()) result.report.diagnostics.push_back(std::move(reason));
  return result;
}

TargetBakeResult beginBakedResult(const codec::akao::Sequence& sequence,
                                  std::shared_ptr<const AkaoBank> bank,
                                  std::string_view targetDriverId) {
  TargetBakeResult result;
  result.sequence = sequence;
  result.bank = std::move(bank);
  result.report.targetDriverId = std::string(targetDriverId);
  result.report.baked = true;
  return result;
}

// --- target-identity helpers -------------------------------------------------------------------------

bool isSnesWriterDriverId(std::string_view id) noexcept {
  // RADICAL DREAMERS' `rd` IS A V4 WRITER TOO (docs/137): its BSGAME minor keeps FF6's $C4-$F3 command
  // set (slur/legato/ADSR/tremolo all exist) and has no drum mode, exactly the facts this bake's V4 rule
  // set encodes, so it takes the FF6 rules under its own id and target label.
  //
  // CHRONO TRIGGER'S `ct` IS THE FIFTH (docs/94): its driver is a REARRANGED copy of the same V4, with the
  // same $C4-$F3 command set and four different $F9-$FD commands, so the V4 rule set applies under its own
  // id exactly as it does for `rd`. It was missing here until 2026-12-06, which made
  // `bakeForTargetDriver` refuse every `ct` target by name and let a converted song play (and export) its
  // FF7-shaped model unbaked -- FF7 drum-kit articulation ids against Chrono Trigger's own library rows.
  // Measured: `target bake target=ct source=xgpsx baked=no` against `baked=yes` for the same song on ff6.
  return id == "ff4" || id == "ff5" || id == "ff6" || id == "ct" || id == "rd";
}

std::string bakeDriverLabel(std::string_view id) {
  if (id == "ff4") return "AKAO SNES V1";
  if (id == "ff5") return "AKAO SNES V3";
  if (id == "ff6") return "AKAO SNES V4";
  if (id == "ct") return "AKAO SNES V4-CT";
  if (id == "rd") return "AKAO SNES V4-BSGAME";
  return "unknown SNES driver";
}

bool sourceDriverMatchesTarget(std::string_view sourceDriverId,
                               std::string_view targetDriverId) noexcept {
  return !sourceDriverId.empty() && sourceDriverId == targetDriverId;
}

// --- diagnostics --------------------------------------------------------------------------------------

std::string eventClassName(std::uint8_t opcode) {
  switch (opcode) {
    case 0xA2: return "NextNoteLength";
    case 0xAD: return "AdsrAttackRate";
    case 0xAE: return "AdsrDecayRate";
    case 0xAF: return "AdsrSustainLevel";
    case 0xB0: return "AdsrDecayAndSustain";
    case 0xB1: return "AdsrSustainRate";
    case 0xB2: return "AdsrReleaseRate";
    case 0xB3: return "AdsrReset";
    case 0xB7: return "AdsrAttackMode";
    case 0xB8: return "Tremolo";
    case 0xB9: return "TremoloDepth";
    case 0xBA: return "TremoloOff";
    case 0xBB: return "AdsrSustainMode";
    case 0xBF: return "AdsrReleaseMode";
    case 0xC0: return "TransposeAbsolute";
    case 0xC1: return "TransposeRelative";
    case 0xCC: return "SlurOn";
    case 0xCD: return "SlurOff";
    case 0xD0: return "LegatoOn";
    case 0xD1: return "LegatoOff";
    case 0xD8: return "FineTuningAbsolute";
    case 0xD9: return "FineTuningRelative";
    case 0xDC: return "FixNoteLength";
    case 0xEC: return "DrumOn";
    case 0xED: return "DrumOff";
    case 0xEE: return "Jump";
    case 0xEF: return "CpuConditionalJump";
    case 0xF0: return "LoopBranch";
    case 0xF1: return "LoopBreak";
    case 0xF2: return "ProgramChangeNoAttack";
    case 0xF3: return "UnknownF3";
    case 0xF4: return "OverlayVoiceOn";
    case 0xF5: return "OverlayVoiceOff";
    case 0xF6: return "OverlayVolumeBalance";
    case 0xF7: return "OverlayVolumeBalanceFade";
    case 0xF8: return "AlternateVoiceOn";
    case 0xF9: return "AlternateVoiceOff";
    case 0xFD: return "TimeSignature";
    case 0xFE: return "Measure";
    default: break;
  }
  char name[16];
  std::snprintf(name, sizeof(name), "opcode 0x%02X", static_cast<unsigned>(opcode));
  return name;
}

void countDroppedClass(TargetBakeReport& report, std::uint8_t opcode, int count) {
  if (count <= 0) return;
  report.droppedEvents += count;
  report.diagnostics.push_back(std::to_string(count) + " " + eventClassName(opcode) +
                               " event(s) dropped: the target driver has no command that can carry them");
}

int dropEventsByOpcode(codec::akao::Sequence& baked, TargetBakeReport& report,
                       std::initializer_list<std::uint8_t> opcodes) {
  const std::set<int> removed(opcodes.begin(), opcodes.end());
  std::map<int, int> counts;
  int total = 0;
  for (codec::akao::Track& track : baked.tracks) {
    std::vector<codec::akao::Event> kept;
    kept.reserve(track.events.size());
    for (codec::akao::Event& event : track.events) {
      const int opcode = static_cast<int>(event.opcode);
      if (removed.count(opcode) != 0) {
        ++counts[opcode];
        ++total;
        continue;
      }
      kept.push_back(std::move(event));
    }
    track.events = std::move(kept);
  }
  for (const auto& entry : counts) {
    countDroppedClass(report, static_cast<std::uint8_t>(entry.first), entry.second);
  }
  return total;
}

// --- slur spans -> the pitch shifts they produce ------------------------------------------------------
// --- slur spans -> the pitch shifts they produce ------------------------------------------------------

int rewriteSlurSpansAsPitchShifts(codec::akao::Sequence& baked, SlurBake mode) {
  int spans = 0;
  const auto lengthIndexFor = [](int ticks) {
    const std::span<const std::uint16_t> table = codec::akao::deltaTimeTable();
    for (std::size_t i = 0; i < table.size(); ++i) {
      if (static_cast<int>(table[i]) == ticks) return static_cast<int>(i);
    }
    return -1;
  };
  for (codec::akao::Track& track : baked.tracks) {
    bool slurActive = false;
    int previousSoundingKey = -1;
    std::vector<codec::akao::Event> rewritten;
    rewritten.reserve(track.events.size());
    for (codec::akao::Event& event : track.events) {
      if (event.opcode == 0xCC) {
        slurActive = true;
        ++spans;
        continue;  // the command itself is dropped: the pitch shift carries its effect
      }
      if (event.opcode == 0xCD) {
        slurActive = false;
        continue;
      }
      if (event.category != codec::akao::Category::Note) {
        rewritten.push_back(std::move(event));
        continue;
      }
      const int intendedKey = event.key;
      const bool retune = slurActive && previousSoundingKey >= 0 && intendedKey >= 0 &&
                          intendedKey != previousSoundingKey;
      if (!retune) {
        previousSoundingKey = intendedKey;
        rewritten.push_back(std::move(event));
        continue;
      }
      const int semitones = std::clamp(intendedKey - previousSoundingKey, -128, 127);
      const int total = std::max(event.deltaTime, 1);

      if (mode == SlurBake::KeepNotePitchSlide) {
        // V1 cannot hold a note past its key-off, so the retune is written the way the FF4 converter
        // writes a covered note: Note(<head>) ; A4 at the head's end ; ties for the rest. The head
        // attacks at the PREVIOUS sounding pitch, the A4 ramps it to the intended one, and the ties hold
        // the target pitch for the remainder of the note. That shape is exactly what the V1 encoder reads
        // as a `$D6` arm (delay = head-1, length = ramp, semitones = delta) before the note.
        bool wrote = false;
        for (const int head : {3, 4, 6, 8}) {
          if (head >= total) continue;
          const int headIndex = lengthIndexFor(head);
          if (headIndex < 0) continue;
          const int remaining = total - head;
          for (int ramp = std::min(kSlurRampTicks, remaining); ramp >= 1; --ramp) {
            std::vector<int> hold;
            if (!decomposeFf7Lengths(remaining - ramp, &hold)) continue;
            codec::akao::Event slideEvent;
            slideEvent.opcode = 0xA4;  // PitchSlide: the pitch offset the slur produces
            slideEvent.category = codec::akao::Category::Control;
            slideEvent.mnemonic = "PitchSlide";
            slideEvent.tick = event.tick + head;
            slideEvent.operandBytes = 2;
            slideEvent.raw[0] = static_cast<std::uint8_t>(ramp);
            slideEvent.raw[1] = static_cast<std::uint8_t>(static_cast<std::int8_t>(semitones));
            slideEvent.operand = ramp;
            slideEvent.signedOperand = semitones;
            rewritten.push_back(std::move(slideEvent));

            codec::akao::Event headNote = event;
            headNote.opcode = noteOpcodeFor(previousSoundingKey, headIndex);
            headNote.key = previousSoundingKey;
            headNote.deltaTime = head;
            headNote.duration = std::max(head - 2, 0);
            rewritten.push_back(std::move(headNote));

            int tieTick = event.tick + head;
            for (const int part : hold) {
              const int tieIndex = lengthIndexFor(part);
              if (tieIndex < 0) break;
              codec::akao::Event tie;
              tie.opcode = static_cast<std::uint8_t>(12 * 11 + tieIndex);
              tie.category = codec::akao::Category::Tie;
              tie.mnemonic = "Tie";
              tie.tick = tieTick;
              tie.deltaTime = part;
              tie.duration = std::max(part - 2, 0);
              tie.key = -1;
              rewritten.push_back(std::move(tie));
              tieTick += part;
            }
            wrote = true;
            break;
          }
          if (wrote) break;
        }
        if (!wrote) {
          // A note too short for a head+ramp+hold split (3/4 ticks): the slur cannot be shaped here, so
          // the note is re-articulated at its intended pitch. The span is still counted; this is the
          // documented residual of the rule.
          rewritten.push_back(std::move(event));
        }
      } else {
        // V3/V4: the held note suppresses the key-off, so a Tie keeps the voice while the pitch slides.
        // The tie keeps the written length, so the timeline is untouched.
        codec::akao::Event slideEvent;
        slideEvent.opcode = 0xA4;
        slideEvent.category = codec::akao::Category::Control;
        slideEvent.mnemonic = "PitchSlide";
        slideEvent.tick = event.tick;
        slideEvent.operandBytes = 2;
        const int ramp = std::clamp(std::min(total, kSlurRampTicks), 1, 255);
        slideEvent.raw[0] = static_cast<std::uint8_t>(ramp);
        slideEvent.raw[1] = static_cast<std::uint8_t>(static_cast<std::int8_t>(semitones));
        slideEvent.operand = ramp;
        slideEvent.signedOperand = semitones;
        rewritten.push_back(std::move(slideEvent));

        codec::akao::Event tie;
        tie.opcode = tieOpcodeFor(event);
        tie.category = codec::akao::Category::Tie;
        tie.mnemonic = "Tie";
        tie.tick = event.tick;
        tie.deltaTime = event.deltaTime;
        tie.duration = std::max(event.deltaTime - 2, 0);
        tie.key = -1;
        rewritten.push_back(std::move(tie));
      }
      previousSoundingKey = intendedKey;
    }
    track.events = std::move(rewritten);
  }
  return spans;
}

int dropLegatoCommands(codec::akao::Sequence& baked) {
  std::set<int> removed{0xD0, 0xD1};
  int total = 0;
  for (codec::akao::Track& track : baked.tracks) {
    std::vector<codec::akao::Event> kept;
    kept.reserve(track.events.size());
    for (codec::akao::Event& event : track.events) {
      if (removed.count(static_cast<int>(event.opcode)) != 0) {
        ++total;
        continue;
      }
      kept.push_back(std::move(event));
    }
    track.events = std::move(kept);
  }
  return total;
}

// --- drums -------------------------------------------------------------------------------------------

int programForArticulation(const AkaoBank& bank, std::size_t articulation) {
  for (std::size_t program = 0; program < bank.programMap.size(); ++program) {
    if (bank.programMap[program] == static_cast<std::int32_t>(articulation)) {
      return static_cast<int>(program);
    }
  }
  return -1;
}

std::vector<PercussionRow> percussionRows(const AkaoBank& bank) {
  std::vector<PercussionRow> rows;
  for (std::size_t articulation = 0; articulation < bank.articulations.size(); ++articulation) {
    const std::string name = bank.nameForArticulation(articulation);
    if (name.empty()) continue;
    // NAME-FAMILY CLASSIFICATION ONLY: there is no GM patch here to force the answer, and a target bank
    // built from a cartridge carries the game's own words for its drums (FF4's rsnare/kick/phh/..., FF5's
    // library names). `-1` is the "no patch number" value the classifier documents.
    if (config::inferInstrumentKindFromName(name, -1, config::InstrumentKind::Melodic) !=
        config::InstrumentKind::Drum) {
      continue;
    }
    PercussionRow row;
    row.articulation = articulation;
    row.name = name;
    row.program = programForArticulation(bank, articulation);
    rows.push_back(std::move(row));
  }
  return rows;
}

DrumBakeResult bakeDrumModeAsSequence(codec::akao::Sequence& baked, const AkaoBank* bank,
                                      TargetBakeReport& report) {
  DrumBakeResult result;
  const std::vector<PercussionRow> rows = bank != nullptr ? percussionRows(*bank)
                                                          : std::vector<PercussionRow>{};
  // A bank with NO program map at all is the hand-built case: its articulation index is the only program
  // number available, so the bake falls back to it. A bank that HAS a map but no entry for a percussion
  // row cannot select that row with any program, and using the index anyway would silently select a
  // different sample, so that case is unmapped and named instead.
  const bool bankHasNoProgramMap = bank == nullptr || bank->programMap.empty();
  for (codec::akao::Track& track : baked.tracks) {
    bool drumMode = false;
    int melodicProgram = -1;  // the program the track played before the kit, restored after it
    std::vector<codec::akao::Event> rewritten;
    rewritten.reserve(track.events.size());
    const auto emitProgramChange = [&rewritten](int tick, int program) {
      codec::akao::Event programChange;
      programChange.opcode = 0xA1;
      programChange.category = codec::akao::Category::Control;
      programChange.mnemonic = "ProgramChange";
      programChange.tick = tick;
      programChange.operandBytes = 1;
      programChange.raw[0] = static_cast<std::uint8_t>(program);
      programChange.operand = program;
      rewritten.push_back(std::move(programChange));
    };
    // The drum mode changes what a NOTE means; it does not change the track's instrument for non-drum
    // events. When the region closes (0xED) - or when a PITCHED note appears inside an unclosed region -
    // the melodic program the track was playing before it is restored, so later notes cannot inherit the
    // last percussion program.
    const auto leaveDrumMode = [&](int tick) {
      if (!drumMode) return;
      drumMode = false;
      if (melodicProgram >= 0 && melodicProgram <= 255) emitProgramChange(tick, melodicProgram);
    };
    for (codec::akao::Event& event : track.events) {
      if (event.opcode == 0xEC) {
        drumMode = true;
        continue;  // the mode command itself is dropped: the hits become ordinary notes
      }
      if (event.opcode == 0xED) {
        leaveDrumMode(event.tick);
        continue;
      }
      if (event.opcode == 0xA1) {
        melodicProgram = event.raw[0];
        rewritten.push_back(std::move(event));
        continue;
      }
      if (!drumMode || event.category != codec::akao::Category::Note) {
        rewritten.push_back(std::move(event));
        continue;
      }
      // The model's drum keys are 24..35 (`akao_seq.cpp`: `drum ? kDrumOctave*12 + op/11`), so the record
      // index is the key's offset from that octave. A key outside that range is a PITCHED note, i.e. the
      // source forgot 0xED: the region ends there and the note is kept as an ordinary melodic note.
      const int record = event.key - 24;
      if (record < 0 || record > 11) {
        leaveDrumMode(event.tick);
        rewritten.push_back(std::move(event));
        continue;
      }
      if (static_cast<std::size_t>(record) >= rows.size()) {
        ++result.hitsUnmapped;
        continue;  // no target percussion row for this kit record
      }
      const PercussionRow& row = rows[static_cast<std::size_t>(record)];
      int program = row.program;
      if (program < 0 && bankHasNoProgramMap) program = static_cast<int>(row.articulation);
      if (program < 0 || program > 255) {
        ++result.hitsUnmapped;
        continue;
      }
      // ProgramChange to the percussion row, then the hit as an ordinary note at the pitch the SOURCE PLAYER
      // would have used. A drum kit record's `relUnityKey` is what the Player feeds to `pitchFor` for that
      // drum (player.cpp:2647); the articulation's own unity key is the sample's natural rate, which is a
      // DIFFERENT pitch. `buildSongDrumBank` carries the record's key on the appended row. Measured
      // 2026-10-19 on FF7 999 Unused: using the articulation's unity key made a hi-hat figure (ohh/chh)
      // sound like tom-high/rsnare.
      emitProgramChange(event.tick, program);
      const std::size_t articulation = row.articulation;
      int unityKey = event.key;
      if (bank != nullptr && articulation < bank->articulations.size()) {
        const AkaoArticulation& drumRow = bank->articulations[articulation];
        unityKey = drumRow.drumUnityKey >= 0 ? static_cast<int>(drumRow.drumUnityKey) : drumRow.unityKey;
      }
      const int lengthIndex = event.opcode % 11;
      event.opcode = noteOpcodeFor(unityKey, lengthIndex);
      event.key = unityKey;
      rewritten.push_back(std::move(event));
      ++result.hitsBaked;
    }
    track.events = std::move(rewritten);
  }
  if (result.hitsUnmapped > 0) {
    report.droppedEvents += result.hitsUnmapped;
    report.diagnostics.push_back(
        std::to_string(result.hitsUnmapped) +
        " drum hit(s) dropped: the target bank has no percussion articulation for the hit's kit record. "
        "The source kit's per-key map is not in the Sequence (only the 0xEC map offset and the notes), so "
        "the target kit is chosen positionally and this hit has no target row" +
        std::string(bank == nullptr ? " (there is no target bank at all)" : ""));
  }
  return result;
}

// =====================================================================================================
// FF4's GAIN ENVELOPES, AS THE TARGET DRIVER'S ADSR COMMANDS (the reverse of the FF4-target bake)
// =====================================================================================================
//
// MEASURED SYMPTOM THIS FIXES (2026-10-19): an FF4 song baked for FF6 reported "adsr=0 releaseKept=0", i.e.
// nothing was carried, so the exported V4 file used V4's own per-instrument table and did not sound like the
// FF4 instrument. FF4's sequence has no ADSR command at all -- the shape lives in the hardware GAIN envelope
// and the `$DC` level program -- so the only faithful source of truth for the target is the SOURCE BANK's
// articulation, which the FF4 bank builder already calibrates as the measured GAIN -> PSX-ADSR approximation
// (`ff4InstrumentAdsrFields` + `kPsxSustainRateForGainRate`, docs/45). This rule copies that approximation
// into the target driver's own ADSR field commands:
//
//     0xAD attack rate                  <- adsrFields[0]
//     0xAE decay rate                   <- adsrFields[1]
//     0xAF sustain level                <- adsrFields[2]
//     0xB1 sustain rate                 <- adsrFields[3]
//
// THE ONE-OPERAND FORMS RATHER THAN 0xB0: V3's converter packs decay+sustain into `0xB0` with the sustain
// LEVEL as the second operand, while V4's encoder reads `0xB0`'s second operand as the sustain RATE -- the two
// targets disagree about the same model command. The single-field forms (`0xAE`, `0xAF`) have ONE meaning in
// both encoders, so that is what this rule writes.
//
// THE COMMANDS GO IMMEDIATELY AFTER EACH ProgramChange. That position is load-bearing: V3's `$EA` and V4's
// `$DC` handlers REGENERATE the target's own per-instrument envelope when they run, so an ADSR command placed
// BEFORE the program change would be overwritten by the table; placed after it, it overrides the table with
// FF4's shape. The command is written at the program change's tick, which is also where the note that uses
// the instrument starts.
//
// WHAT IT DOES NOT INVENT: FF4's GAIN RELEASE has no V3/V4 operand (the S-DSP's release is the hardwired
// KOFF), so no release event is written and the report says so. The bank is not modified.
int bakeFf4EnvelopesAsAdsr(codec::akao::Sequence& baked, const AkaoBank* bank, TargetBakeReport& report) {
  if (bank == nullptr || bank->articulations.empty()) {
    report.diagnostics.push_back(
        "GAIN -> ADSR bake: no source bank was supplied, so FF4's GAIN-derived instrument envelopes cannot be "
        "written into the target's ADSR commands; the exported file will use the target driver's own "
        "per-instrument table");
    return 0;
  }
  int commandsWritten = 0;
  int instrumentsWritten = 0;
  for (codec::akao::Track& track : baked.tracks) {
    std::vector<codec::akao::Event> rebuilt;
    rebuilt.reserve(track.events.size() + 8);
    for (codec::akao::Event& event : track.events) {
      const bool isProgramChange = event.opcode == 0xA1;
      const int tick = event.tick;
      const int program = isProgramChange ? static_cast<int>(event.raw[0]) : -1;
      rebuilt.push_back(std::move(event));
      if (!isProgramChange) continue;
      const std::size_t articulation = bank->articulationForProgram(program);
      if (articulation >= bank->articulations.size()) continue;
      const std::array<std::uint8_t, 8>& fields = bank->articulations[articulation].adsrFields;
      const auto emit = [&rebuilt, &commandsWritten, tick](std::uint8_t opcode, const char* mnemonic,
                                                           std::uint8_t a, std::uint8_t b,
                                                           std::uint8_t operandBytes) {
        codec::akao::Event command;
        command.opcode = opcode;
        command.category = codec::akao::Category::Control;
        command.mnemonic = mnemonic;
        command.tick = tick;
        command.operandBytes = operandBytes;
        command.raw[0] = a;
        command.raw[1] = b;
        rebuilt.push_back(std::move(command));
        ++commandsWritten;
      };
      emit(0xAD, "AdsrAttackRate", fields[0], 0, 1);
      emit(0xAE, "AdsrDecayRate", fields[1], 0, 1);
      emit(0xAF, "AdsrSustainLevel", fields[2], 0, 1);
      emit(0xB1, "AdsrSustainRate", fields[3], 0, 1);
      ++instrumentsWritten;
    }
    track.events = std::move(rebuilt);
  }
  report.gainToAdsrEvents += commandsWritten;
  report.gainToAdsrInstruments += instrumentsWritten;
  return commandsWritten;
}

}  // namespace detail

// THE PUBLIC ANSWER TO "DOES THIS MODULE OWN A BAKE FOR THIS TARGET?", declared in target_bake.h so the
// playback funnel asks the same question the dispatcher asks. It is deliberately NOT
// `config::isSnesWriterDriverId`: that one also answers true for the non-AKAO SPC700 writers
// (actraiser/actraiser2/smw/sd2/sd3/smrpg), whose documents carry their own bytes and have no rule file here.
bool isAkaoSnesBakeTarget(std::string_view targetDriverId) noexcept {
  return detail::isSnesWriterDriverId(targetDriverId);
}

// =====================================================================================================
// THE DISPATCH
// =====================================================================================================
TargetBakeResult bakeForTargetDriver(const codec::akao::Sequence& sequence,
                                     std::shared_ptr<const AkaoBank> bank,
                                     std::string_view targetDriverId,
                                     std::string_view sourceDriverId) {
  // 1. THE TARGET MUST BE A DRIVER THIS BUILD KNOWS, AND A SUPER NINTENDO AKAO WRITER. A PlayStation
  //    target's bake is not this module's job (the model already IS its shape), and an unknown id must be
  //    named rather than guessed at.
  const config::MusicSystemDriver* target = config::driverById(targetDriverId);
  if (target == nullptr) {
    return detail::unbakedResult(sequence, std::move(bank), targetDriverId,
                                 "no driver '" + std::string(targetDriverId) +
                                     "' is registered; the model is used unchanged");
  }
  if (config::akaoVersionFamily(target->akaoVersion) != config::AkaoVersionFamily::Snes ||
      !detail::isSnesWriterDriverId(targetDriverId)) {
    return detail::unbakedResult(
        sequence, std::move(bank), targetDriverId,
        "the '" + std::string(targetDriverId) +
            "' driver is not a Super Nintendo AKAO writer this bake owns (only ff4/ff5/ff6/ct/rd need "
            "their model baked); the model is used unchanged");
  }
  // 2. A SONG WHOSE OWN DRIVER IS THE TARGET IS ALREADY NATIVE: the import's model, bank and snapshot
  //    already sound like that driver, so a bake would only risk changing them.
  if (detail::sourceDriverMatchesTarget(sourceDriverId, targetDriverId)) {
    return detail::unbakedResult(sequence, std::move(bank), targetDriverId,
                                 "the song's own driver is already " + detail::bakeDriverLabel(targetDriverId) +
                                     ", so its model is native to the target and needs no bake");
  }
  // 3. THE TARGET'S OWN RULE FILE.
  if (targetDriverId == "ff4") {
    return detail::bakeFf4Sequence(sequence, std::move(bank), sourceDriverId);
  }
#if defined(AKSEQ_BAKE_HAVE_FF5)
  if (targetDriverId == "ff5") {
    return detail::bakeFf5Sequence(sequence, std::move(bank), sourceDriverId);
  }
#endif
#if defined(AKSEQ_BAKE_HAVE_FF6)
  if (targetDriverId == "ff6" || targetDriverId == "rd" || targetDriverId == "ct") {
    // `rd` is Radical Dreamers' V4-BSGAME writer (docs/137 §3.7): FF6's $C4-$F3 command set unchanged,
    // no drum mode, so the V4 rule set applies under the target's own id and label.
    // `ct` is Chrono Trigger's rearranged V4-CT (docs/94 §2): the same $C4-$F3 command set with four
    // different $F9-$FD commands, so the V4 rule set applies under its own id and label too. Before
    // 2026-12-06 this branch did not name `ct`, so `bakeForTargetDriver` refused the target one block
    // earlier and a converted song kept its FF7-shaped model -- measured `baked=no` for a `ct` target
    // where the same song on `ff6` reported `baked=yes`.
    return detail::bakeFf6Sequence(sequence, std::move(bank), sourceDriverId, targetDriverId);
  }
#endif
  // The driver is a SNES writer but its rule file is not linked into this build (the FF5/FF6 rule files
  // land independently of this one; CMake defines AKSEQ_BAKE_HAVE_* when they are present).
  return detail::unbakedResult(sequence, std::move(bank), targetDriverId,
                               "the " + detail::bakeDriverLabel(targetDriverId) +
                                   " bake rules are not linked into this build; the model is used unchanged");
}

}  // namespace akseq::play
