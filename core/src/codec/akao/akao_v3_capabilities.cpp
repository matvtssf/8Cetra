// Akao Sequencer — the measured VERSION_3_2 base capability table and the export rule (docs/109 §7).
//
// The data half (fingerprint -> usable LFO forms, A4/slur handler liveness) is GENERATED from the real
// driver capability probes; see `scratch/psxresearch/impl_ff9writer/capability_matrix.py` and the
// `.inc` include below. The rule half is hand-written and documented in the header.
#include "akseq/codec/akao/akao_v3_capabilities.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <string>
#include <vector>

namespace akseq::codec::akao {
namespace {

// ---- the generated measured corpus table ---------------------------------------------------------
// Each row: CRC-32 of the first kV3BaseTextBytes bytes of the document's text, the document name, and a
// packed measurement: bit 0 = A4 pitch slide live, bit 1 = CC slur retune live, bit 2 = CD slur-off live,
// bits 8..15 = the usable LFO form ids (one bit per id 0..7).
struct MeasuredRow {
  std::uint32_t fingerprint;
  const char* documentName;
  std::uint32_t measurement;
};

#include "akao_v3_capability_table.inc"

constexpr std::size_t kMeasuredRowCount = sizeof(kMeasuredBases) / sizeof(kMeasuredBases[0]);

std::uint32_t crc32Of(std::span<const std::uint8_t> bytes) noexcept {
  std::uint32_t crc = 0xFFFFFFFFu;
  for (const std::uint8_t byte : bytes) {
    crc ^= byte;
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
  }
  return ~crc;
}

V3MeasuredBase toPublic(const MeasuredRow& row) {
  V3MeasuredBase base;
  base.fingerprint = row.fingerprint;
  base.documentName = row.documentName;
  base.families.fill(V3Capability::Unknown);
  const auto set = [&base](V3CapabilityFamily family, bool live) {
    base.families[static_cast<std::size_t>(family)] =
        live ? V3Capability::Live : V3Capability::Absent;
  };
  set(V3CapabilityFamily::PitchSlide, (row.measurement & 0x1u) != 0);
  set(V3CapabilityFamily::Slur, (row.measurement & 0x2u) != 0);
  set(V3CapabilityFamily::Vibrato, (row.measurement & 0xFF00u) != 0);
  set(V3CapabilityFamily::Tremolo, (row.measurement & 0xFF00u) != 0);
  set(V3CapabilityFamily::PanLfo, (row.measurement & 0xFF00u) != 0);
  set(V3CapabilityFamily::Volume, (row.measurement & 0x4u) != 0);
  for (int form = 0; form < kV3BaseFormCount; ++form) {
    base.usableForms[static_cast<std::size_t>(form)] =
        ((row.measurement >> (8 + form)) & 1u) != 0;
  }
  return base;
}

const std::vector<V3MeasuredBase>& measuredTable() {
  static const std::vector<V3MeasuredBase> table = [] {
    std::vector<V3MeasuredBase> rows;
    rows.reserve(kMeasuredRowCount);
    for (const MeasuredRow& row : kMeasuredBases) rows.push_back(toPublic(row));
    return rows;
  }();
  return table;
}

const V3MeasuredBase* findMeasured(std::uint32_t fingerprint) noexcept {
  const auto& table = measuredTable();
  const auto it = std::find_if(table.begin(), table.end(), [fingerprint](const V3MeasuredBase& row) {
    return row.fingerprint == fingerprint;
  });
  return it == table.end() ? nullptr : &*it;
}

// ---- form classes --------------------------------------------------------------------------------
// Model (FF7/FF8 vocabulary) form ids: docs/82 §1.2's measured table.
constexpr V3FormClass kModelClasses[16] = {
    V3FormClass::SquareRamp,  // 00: square with a depth fade-in (staircase)
    V3FormClass::Square,      // 01: plain bipolar square
    V3FormClass::SquareRamp,  // 02: one-sided up square with a fade-in
    V3FormClass::Square,      // 03: one-sided up square
    V3FormClass::SquareRamp,  // 04: one-sided down square with a fade-in
    V3FormClass::Square,      // 05: one-sided down square
    V3FormClass::SmoothRamp,  // 06: sine with an amplitude ramp (the common game form)
    V3FormClass::Smooth,      // 07: plain sine
    V3FormClass::SmoothRamp,  // 08: triangle with a ramp
    V3FormClass::Smooth,      // 09: plain triangle
    V3FormClass::SmoothRamp,  // 0A: sine variant with a ramp
    V3FormClass::Smooth,      // 0B: sine/triangle variant
    V3FormClass::Noise,       // 0C: pseudo-random noise
    V3FormClass::Smooth,      // 0D: alias of 09
    V3FormClass::SmoothRamp,  // 0E: alias of 08
    V3FormClass::Smooth,      // 0F: alias of 09
};

// FF9 base form ids: measured with one key across all eight ids on the unpruned 416 image (docs/109):
//   0 = one-sided up square, 1 = 4-sample sine, 2 = same as 1, 3 = flat,
//   4 = square with an amplitude ramp, 5 = sine with an amplitude ramp, 6 = same as 5, 7 = decay to flat.
constexpr V3FormClass kBaseClasses[kV3BaseFormCount] = {
    V3FormClass::Square,     V3FormClass::Smooth,     V3FormClass::Smooth, V3FormClass::Smooth,
    V3FormClass::SquareRamp, V3FormClass::SmoothRamp, V3FormClass::SmoothRamp, V3FormClass::Smooth,
};

// Choose a base form id for a model form id: byte identity when the exact id already renders, otherwise
// the lowest usable id of the same measured class; -1 when the base has no form of that class.
int chooseBaseForm(const V3DriverCapabilities& capabilities, int modelFormId) {
  if (modelFormId < 0 || modelFormId >= 16) return -1;
  const V3FormClass wanted = modelFormClass(modelFormId);
  if (wanted == V3FormClass::Noise) return -1;  // V3_2 has no noise form
  const int exact = modelFormId & (kV3BaseFormCount - 1);
  if (capabilities.formUsable(exact) && baseFormClass(exact) == wanted) return exact;
  for (int form = 0; form < kV3BaseFormCount; ++form) {
    if (capabilities.formUsable(form) && baseFormClass(form) == wanted) return form;
  }
  return -1;
}

std::string hexOpcode(int opcode) {
  const char* digits = "0123456789ABCDEF";
  std::string out = "0x";
  out += digits[(opcode >> 4) & 0xF];
  out += digits[opcode & 0xF];
  return out;
}

std::string commandName(int opcode) {
  switch (opcode) {
    case 0xA4: return "0xA4 pitch slide";
    case 0xAD: return "0xAD ADSR attack rate";
    case 0xB1: return "0xB1 ADSR sustain rate";
    case 0xB2: return "0xB2 ADSR release rate";
    case 0xB7: return "0xB7 ADSR attack mode";
    case 0xBB: return "0xBB ADSR sustain mode";
    case 0xCC: return "0xCC slur on";
    case 0xCD: return "0xCD slur off";
    case 0xA3: return "0xA3 volume";
    default: return hexOpcode(opcode);
  }
}

// Commands whose absence changes pitch/timing/volume materially enough that writing a dead byte is
// worse than refusing: the effect map's non-modulator commands. (Modulator families are DROPPED instead.)
bool isRefusalFamily(int opcode) {
  switch (opcode) {
    case 0xA4:
    case 0xAD:
    case 0xB1:
    case 0xB2:
    case 0xB7:
    case 0xBB:
    case 0xA3:
    case 0xCC:
    case 0xCD:
      return true;
    default:
      return false;
  }
}

}  // namespace

V3FormClass modelFormClass(int modelFormId) noexcept {
  if (modelFormId < 0 || modelFormId >= 16) return V3FormClass::Noise;
  return kModelClasses[modelFormId];
}

V3FormClass baseFormClass(int baseFormId) noexcept {
  if (baseFormId < 0 || baseFormId >= kV3BaseFormCount) return V3FormClass::Noise;
  return kBaseClasses[baseFormId];
}

std::span<const V3MeasuredBase> measuredV3Bases() noexcept { return measuredTable(); }

std::string suggestedBaseFor(V3CapabilityFamily family, std::string_view avoidDocument) {
  std::string best;
  int bestCoverage = -1;
  for (const V3MeasuredBase& row : measuredV3Bases()) {
    const std::size_t index = static_cast<std::size_t>(family);
    if (index >= row.families.size() || row.families[index] != V3Capability::Live) continue;
    if (!avoidDocument.empty() && row.documentName == avoidDocument) continue;
    int coverage = 0;
    for (const V3Capability capability : row.families) {
      if (capability == V3Capability::Live) ++coverage;
    }
    coverage += static_cast<int>(std::count(row.usableForms.begin(), row.usableForms.end(), true));
    if (coverage > bestCoverage) {
      bestCoverage = coverage;
      best = row.documentName;
    }
  }
  return best;
}

V3Capability V3DriverCapabilities::family(V3CapabilityFamily f) const noexcept {
  const std::size_t index = static_cast<std::size_t>(f);
  if (index >= families.size()) return V3Capability::Unknown;
  return families[index];
}

bool V3DriverCapabilities::formUsable(int formId) const noexcept {
  if (formId < 0) return false;
  const int alias = formId & (kV3BaseFormCount - 1);
  return usableForms[static_cast<std::size_t>(alias)];
}

bool V3BaseScan::consumes(int opcode) const noexcept {
  if (opcode < 0xA0 || opcode > 0xFF) return true;
  if (opcode == 0xA0 || opcode == 0xFF) return true;  // terminator / never emitted by the writer
  if (opcode >= 0xC9) return true;                    // dispatched through the jump table
  const std::size_t index = static_cast<std::size_t>(opcode - 0xA0);
  if (index >= lengths.size()) return true;
  return lengths[index] != 0;
}

V3BaseScan scanV3Base(std::span<const std::uint8_t> baseText) noexcept {
  V3BaseScan scan;
  if (baseText.size() < kV3LengthTableOffset + 96) return scan;
  std::memcpy(scan.lengths.data(), baseText.data() + kV3LengthTableOffset, 96);
  const int nonzero = static_cast<int>(
      std::count_if(scan.lengths.begin(), scan.lengths.end(), [](std::uint8_t v) { return v != 0; }));
  scan.plausible = nonzero >= 4 && scan.lengths[0] == 0;
  return scan;
}

V3DriverCapabilities capabilitiesOfBase(std::span<const std::uint8_t> baseText) noexcept {
  V3DriverCapabilities capabilities;
  capabilities.scan = scanV3Base(baseText);
  if (baseText.size() < kV3BaseTextBytes || !capabilities.scan.plausible) return capabilities;
  const std::uint32_t fingerprint = crc32Of(baseText.first(kV3BaseTextBytes));
  const V3MeasuredBase* measured = findMeasured(fingerprint);
  if (measured == nullptr) return capabilities;
  capabilities.known = true;
  capabilities.documentName = measured->documentName;
  capabilities.families = measured->families;
  capabilities.usableForms = measured->usableForms;
  return capabilities;
}

base::Result<Sequence> applyDriverCapabilities(const Sequence& sequence,
                                         const V3DriverCapabilities& capabilities,
                                         V3CapabilityReport& report) {
  report = V3CapabilityReport{};
  Sequence out = sequence;

  // A prefix that does not carry a plausible live length table (the fixture-free writer tests pass a
  // zero-filled 0xF0000-byte base) has nothing to validate against: write the bytes unchanged.
  if (!capabilities.scan.plausible && !capabilities.known) {
    report.diagnostics.push_back(
        "FF9 base capability: the supplied prefix carries no plausible live command-length table, so "
        "nothing can be validated; the export is written unchanged");
    return base::Result<Sequence>{.value = std::move(out), .error = {}};
  }
  // ---- 1. REFUSE commands this base cannot execute -------------------------------------------
  //  (a) data-driven: a 0xA0..0xC8 command whose live length entry is zero desynchronises the base's
  //      own decoder (docs/70 §2.1), so writing it is worse than refusing;
  //  (b) measured: A4 pitch slide and CC/CD slur are only kept when the real driver was measured to run
  //      them on this base.
  std::vector<std::pair<int, std::string>> refused;
  const auto noteRefusal = [&refused](int opcode, const char* why) {
    for (const auto& item : refused) {
      if (item.first == opcode) return;
    }
    refused.emplace_back(opcode, std::string(commandName(opcode)) + " (" + why + ")");
  };
  const bool known = capabilities.known;
  for (const Track& track : sequence.tracks) {
    for (const Event& event : track.events) {
      const int opcode = event.opcode;
      if (!isRefusalFamily(opcode)) continue;
      if (!capabilities.scan.consumes(opcode)) {
        noteRefusal(opcode, "the base's live length table has no entry for it");
        continue;
      }
      if (!known) continue;
      if (opcode == 0xA4 && capabilities.family(V3CapabilityFamily::PitchSlide) != V3Capability::Live) {
        noteRefusal(0xA4, "measured: this base does not run the pitch-slide handler");
      } else if ((opcode == 0xCC || opcode == 0xCD) &&
                 capabilities.family(V3CapabilityFamily::Slur) != V3Capability::Live) {
        noteRefusal(opcode, "measured: this base does not run the slur handler");
      }
    }
  }
  if (!refused.empty()) {
    std::string named;
    for (std::size_t i = 0; i < refused.size(); ++i) {
      if (i != 0) named += (i + 1 == refused.size() ? " and " : ", ");
      named += refused[i].second;
    }
    const std::string baseName =
        known ? "'" + capabilities.documentName + "'" : "the chosen driver base prefix";
    const std::string suggestion = suggestedBaseFor(V3CapabilityFamily::PitchSlide,
                                                    known ? capabilities.documentName : std::string());
    report.refused = true;
    report.refusal = "FF9 base capability: " + baseName + " cannot execute " + named +
                     " (measured on the real VERSION_3_2 driver, docs/109); exporting it would write "
                     "a byte the base ignores, so the export was refused. Use a driver base that "
                     "carries it" +
                     (suggestion.empty() ? std::string() : " - e.g. '" + suggestion + "'") + ".";
    report.diagnostics.push_back(report.refusal);
    return base::Result<Sequence>{.value = {},
                                  .error = {.code = base::Code::UnsupportedValue,
                                            .detail = report.refusal}};
  }

  // ---- 2. TRANSLATE or DROP the modulator families --------------------------------------------
  if (!known) {
    report.diagnostics.push_back(
        "FF9 base capability: this driver base is not in the measured corpus table, so its LFO form "
        "rendering is unverified; vibrato/tremolo/pan-LFO bytes are written unchanged and may render "
        "flat. A measured base (e.g. '" +
        suggestedBaseFor(V3CapabilityFamily::Vibrato) + "') can be chosen instead.");
    return base::Result<Sequence>{.value = std::move(out), .error = {}};
  }

  int translated = 0;
  int dropped = 0;
  int vibratoArms = 0;
  int vibratoDropped = 0;
  int tremoloArms = 0;
  int tremoloDropped = 0;
  int panArms = 0;
  int panDropped = 0;
  std::vector<int> droppedShapes;

  // A modulator family whose ARM command the base's own decoder cannot consume at all desynchronises
  // the stream if written, so its events are dropped rather than emitted. The diagnostics are emitted
  // after the event pass, and only for families the sequence actually uses.
  const bool vibratoCommand = capabilities.scan.consumes(0xB4) && capabilities.scan.consumes(0xB5);
  const bool tremoloCommand = capabilities.scan.consumes(0xB8) && capabilities.scan.consumes(0xB9);
  const bool panCommand = capabilities.scan.consumes(0xBC) && capabilities.scan.consumes(0xBD);

  const auto translateOrDrop = [&](Event& event, int shapeIndex, const char* familyName,
                                   int& arms, int& droppedArms) {
    const int modelForm = event.raw[static_cast<std::size_t>(shapeIndex)];
    ++arms;
    const int baseForm = chooseBaseForm(capabilities, modelForm);
    if (baseForm < 0) {
      droppedShapes.push_back(modelForm);
      ++droppedArms;
      return false;
    }
    if (baseForm != modelForm) {
      event.raw[static_cast<std::size_t>(shapeIndex)] = static_cast<std::uint8_t>(baseForm);
      ++translated;
      report.diagnostics.push_back("FF9 base capability: " + std::string(familyName) + " form " +
                                   std::to_string(modelForm) + " has no audible waveform on '" +
                                   capabilities.documentName + "'; translated to form " +
                                   std::to_string(baseForm) + " (same measured class)");
    }
    return true;
  };

  for (Track& track : out.tracks) {
    bool dropNextVibratoDepth = false;
    bool dropNextTremoloDepth = false;
    bool dropNextPanDepth = false;
    std::vector<Event> kept;
    kept.reserve(track.events.size());
    for (Event& event : track.events) {
      bool keep = true;
      switch (event.opcode) {
        case 0xB4:
          if (!vibratoCommand) {
            ++vibratoArms;
            ++vibratoDropped;
            keep = false;
            dropNextVibratoDepth = true;
            break;
          }
          keep = translateOrDrop(event, 2, "vibrato", vibratoArms, vibratoDropped);
          dropNextVibratoDepth = !keep;
          break;
        case 0xB5:
          if (dropNextVibratoDepth) {
            keep = false;
            dropNextVibratoDepth = false;
          }
          break;
        case 0xB8:
          if (!tremoloCommand) {
            ++tremoloArms;
            ++tremoloDropped;
            keep = false;
            dropNextTremoloDepth = true;
            break;
          }
          keep = translateOrDrop(event, 2, "tremolo", tremoloArms, tremoloDropped);
          dropNextTremoloDepth = !keep;
          break;
        case 0xB9:
          if (dropNextTremoloDepth) {
            keep = false;
            dropNextTremoloDepth = false;
          }
          break;
        case 0xBC:  // pan LFO has no delay operand: operands are rate, shape
          if (!panCommand) {
            ++panArms;
            ++panDropped;
            keep = false;
            dropNextPanDepth = true;
            break;
          }
          keep = translateOrDrop(event, 1, "pan-LFO", panArms, panDropped);
          dropNextPanDepth = !keep;
          break;
        case 0xBD:
          if (dropNextPanDepth) {
            keep = false;
            dropNextPanDepth = false;
          }
          break;
        default:
          break;
      }
      if (!keep) {
        ++dropped;
        continue;
      }
      kept.push_back(std::move(event));
    }
    track.events = std::move(kept);
  }

  const auto describeShapes = [&droppedShapes]() {
    std::string text;
    for (std::size_t i = 0; i < droppedShapes.size(); ++i) {
      if (i != 0) text += ", ";
      text += std::to_string(droppedShapes[i]);
    }
    return text;
  };
  if (vibratoDropped != 0) {
    report.diagnostics.push_back(
        "FF9 base capability: '" + capabilities.documentName + "' has no audible LFO form in the "
        "class(es) the sequence's vibrato asks for (shape(s) " + describeShapes() + "); " +
        std::to_string(vibratoDropped) + " vibrato arm(s) and their depth were DROPPED rather than "
        "written as a silent modulation. Use a base with a rendered form - measured: '" +
        suggestedBaseFor(V3CapabilityFamily::Vibrato) + "'");
  }
  if (tremoloDropped != 0) {
    report.diagnostics.push_back(
        "FF9 base capability: '" + capabilities.documentName + "' has no audible LFO form for the "
        "sequence's tremolo shape(s); " + std::to_string(tremoloDropped) +
        " tremolo arm(s) were DROPPED rather than written silently");
  }
  if (panDropped != 0) {
    report.diagnostics.push_back(
        "FF9 base capability: '" + capabilities.documentName + "' has no audible LFO form for the "
        "sequence's pan-LFO shape(s); " + std::to_string(panDropped) + " pan-LFO arm(s) were DROPPED");
  }
  if (!vibratoCommand && vibratoArms != 0) {
    report.diagnostics.push_back(
        "FF9 base capability: '" + capabilities.documentName +
        "' cannot consume the vibrato command (B4/B5 carry no live length entry); " +
        std::to_string(vibratoDropped) +
        " vibrato event(s) were DROPPED rather than written as a stream-desynchronising byte");
  }
  if (!tremoloCommand && tremoloArms != 0) {
    report.diagnostics.push_back(
        "FF9 base capability: '" + capabilities.documentName +
        "' cannot consume the tremolo command (B8/B9); " + std::to_string(tremoloDropped) +
        " tremolo event(s) were DROPPED");
  }
  if (!panCommand && panArms != 0) {
    report.diagnostics.push_back(
        "FF9 base capability: '" + capabilities.documentName +
        "' cannot consume the pan-LFO command (BC/BD); " + std::to_string(panDropped) +
        " pan-LFO event(s) were DROPPED");
  }
  report.translatedForms = translated;
  report.droppedModulatorEvents = dropped;
  return base::Result<Sequence>{.value = std::move(out), .error = {}};
}

}  // namespace akseq::codec::akao
