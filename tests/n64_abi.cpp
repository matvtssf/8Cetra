// Akao Sequencer — N64 ABI-table tests (N1): the transcription's structural invariants and pinned facts.
//
// WHAT THIS LOCKS. `mml_abi.cpp` is the only place in the product where an N64 opcode byte appears, and its
// values are the format docs' tables (docs/165 §6, docs/166 §5). A silent edit there — a dropped row, a wrong
// operand width, a masked family written without its mask, a note row without its note form — would not fail
// any type check; this target is that check. It is a SYNTHETIC test: no game data, no fixtures.
//
// FALSIFIABILITY. `tableInvariantsHold()` is also run over deliberately mutated copies of each ABI table
// (kind dropped while the section remains, mask cleared on a masked family, note form removed) and must
// return false for each: a checker that cannot see a broken table is not a checker (AGENTS §5).

#include "akseq/codec/n64/mml_abi.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <string>

namespace {

int gFailures = 0;
int gPassed = 0;

void check(bool ok, const std::string& what) {
  if (ok) {
    std::printf("PASS %s\n", what.c_str());
    ++gPassed;
  } else {
    std::printf("FAIL %s\n", what.c_str());
    ++gFailures;
  }
}

using akseq::codec::n64::MmlAbi;
using akseq::codec::n64::MmlAbiId;
using akseq::codec::n64::MmlCommandKind;
using akseq::codec::n64::MmlNoteForm;
using akseq::codec::n64::MmlOpRule;
using akseq::codec::n64::MmlVarEncoding;

constexpr std::uint8_t kSeq = akseq::codec::n64::kMmlSectionSequence;
constexpr std::uint8_t kChan = akseq::codec::n64::kMmlSectionChannel;
constexpr std::uint8_t kLayer = akseq::codec::n64::kMmlSectionLayer;

bool isEmptyRule(const MmlOpRule& row) {
  return row.kind == MmlCommandKind::Unknown && row.argBytes == -2 && row.inlineMask == 0 &&
         row.noteForm == MmlNoteForm::None && row.sections == 0;
}

bool isNoteKind(MmlCommandKind kind) {
  return kind == MmlCommandKind::Note || kind == MmlCommandKind::NoteNoDelay ||
         kind == MmlCommandKind::NoteVelocityGate || kind == MmlCommandKind::ShortNote;
}

// Pinned table census (docs/165 §6.1-§6.3, docs/166 §5.1-§5.3 row lists; measured from the transcription).
// `legalBytes` counts every byte a row is written to; `commandRows` counts documented COMMANDS, collapsing a
// masked family to its base byte, so a family is one command and not its replication factor.
int legalBytes(const std::array<MmlOpRule, 256>& table, std::uint8_t context) {
  int n = 0;
  for (const MmlOpRule& row : table) {
    if ((row.sections & context) != 0) ++n;
  }
  return n;
}

int commandRows(const std::array<MmlOpRule, 256>& table, std::uint8_t context) {
  int n = 0;
  for (int byte = 0; byte < 256; ++byte) {
    const MmlOpRule& row = table[static_cast<std::size_t>(byte)];
    if ((row.sections & context) == 0) continue;
    if (row.inlineMask == 0 || (byte & row.inlineMask) == 0) ++n;
  }
  return n;
}

// The invariants every documented row must satisfy, independent of which ABI it belongs to.
bool tableInvariantsHold(const MmlAbi& abi, const std::array<MmlOpRule, 256>& table, std::uint8_t context,
                         std::string* firstError) {
  for (int byte = 0; byte < 256; ++byte) {
    const MmlOpRule& row = table[static_cast<std::size_t>(byte)];
    const std::string where = std::string(abi.name) + " byte 0x" + std::to_string(byte);
    if (row.sections == 0) {
      if (!isEmptyRule(row)) {
        if (firstError != nullptr) *firstError = where + ": empty row is not the canonical hole";
        return false;
      }
      continue;
    }
    if ((row.sections & context) == 0) {
      if (firstError != nullptr) *firstError = where + ": row written into a table it is not legal in";
      return false;
    }
    if (row.kind == MmlCommandKind::Unknown) {
      if (firstError != nullptr) *firstError = where + ": row has a section but no command kind";
      return false;
    }
    if (row.argBytes < -1 || row.argBytes > 8) {
      if (firstError != nullptr) *firstError = where + ": impossible operand width";
      return false;
    }
    if (row.mnemonic == nullptr || row.mnemonic[0] == '\0' || row.mnemonic[0] == '?') {
      if (firstError != nullptr) *firstError = where + ": documented row has a placeholder mnemonic";
      return false;
    }
    // A masked family must be replicated over its whole family with one identical row.
    if (row.inlineMask != 0) {
      const int base = byte & ~static_cast<int>(row.inlineMask);
      const MmlOpRule& baseRow = table[static_cast<std::size_t>(base)];
      if (baseRow.kind != row.kind || baseRow.argBytes != row.argBytes ||
          baseRow.inlineMask != row.inlineMask || baseRow.noteForm != row.noteForm ||
          baseRow.sections != row.sections || baseRow.mnemonic != row.mnemonic) {
        if (firstError != nullptr) *firstError = where + ": masked family is not replicated identically";
        return false;
      }
    }
    // Note rows carry a note form and an inline pitch; non-note rows carry neither a form nor an inline pitch.
    if (isNoteKind(row.kind) != (row.noteForm != MmlNoteForm::None)) {
      if (firstError != nullptr) *firstError = where + ": note kind/form disagreement";
      return false;
    }
    if (row.noteForm != MmlNoteForm::None && row.inlineMask == 0) {
      if (firstError != nullptr) *firstError = where + ": note row has no inline-pitch mask";
      return false;
    }
    // A `var` operand needs the ABI's own variable encoding.
    if (row.argBytes == -1 && abi.varEncoding == MmlVarEncoding::None) {
      if (firstError != nullptr) *firstError = where + ": var operand but the ABI has no var encoding";
      return false;
    }
  }
  return true;
}

// Deliberate mutations: each must be caught by the same predicate.
bool mutatedKindDropped(MmlAbi abi) {
  abi.sequenceRules[0xDD].kind = MmlCommandKind::Unknown;  // a documented row with a section but no kind
  std::string err;
  return tableInvariantsHold(abi, abi.sequenceRules, kSeq, &err);
}

bool mutatedMaskCleared(MmlAbi abi) {
  for (int byte = 0; byte < 256; ++byte) {
    if (abi.layerRules[byte].inlineMask != 0) {
      abi.layerRules[byte].inlineMask = 0;  // family no longer replicated/consistent
      break;
    }
  }
  std::string err;
  return tableInvariantsHold(abi, abi.layerRules, kLayer, &err);
}

bool mutatedNoteFormRemoved(MmlAbi abi) {
  for (int byte = 0; byte < 256; ++byte) {
    if (abi.layerRules[byte].noteForm != MmlNoteForm::None) {
      abi.layerRules[byte].noteForm = MmlNoteForm::None;  // note kind now has no form
      break;
    }
  }
  std::string err;
  return tableInvariantsHold(abi, abi.layerRules, kLayer, &err);
}

const MmlOpRule& seqRow(const MmlAbi& abi, int byte) { return abi.sequenceRules[static_cast<std::size_t>(byte)]; }
const MmlOpRule& chanRow(const MmlAbi& abi, int byte) {
  return abi.channelRules[static_cast<std::size_t>(byte)];
}
const MmlOpRule& layerRow(const MmlAbi& abi, int byte) {
  return abi.layerRules[static_cast<std::size_t>(byte)];
}

}  // namespace

int main() {
  using akseq::codec::n64::candidateAbis;
  using akseq::codec::n64::mmlAbi;

  // ---- the catalogue of ABIs ----
  const MmlAbi* sm64 = mmlAbi(MmlAbiId::Sm64);
  const MmlAbi* oot = mmlAbi(MmlAbiId::Oot);
  const MmlAbi* mm = mmlAbi(MmlAbiId::Mm);
  check(sm64 != nullptr && oot != nullptr && mm != nullptr, "ABI: sm64/oot/mm rows exist");
  check(mmlAbi(MmlAbiId::Unknown) == nullptr, "ABI: Unknown has no row");
  check(sm64->name == "sm64" && oot->name == "oot" && mm->name == "mm", "ABI: stable names");
  const auto candidates = candidateAbis();
  check(candidates.size() == 3 && candidates[0] == MmlAbiId::Sm64 && candidates[1] == MmlAbiId::Oot &&
            candidates[2] == MmlAbiId::Mm,
        "ABI: candidate list is the three families, in order");

  // ---- machine constants (each a format-doc fact) ----
  for (const MmlAbi* abi : {sm64, oot, mm}) {
    const std::string n(abi->name);
    check(abi->ticksPerBeat == 48 && abi->maxChannels == 16 && abi->maxLayers == 4 &&
              abi->maxCallDepth == 4 && abi->maxLoopDepth == 4 && abi->tempoOperandScale == 48,
          "machine constants (" + n + "): 48 ticks/beat, 16 channels, 4 layers, depth 4, tempo*48");
  }
  check(sm64->tickCallsPerSecond == 240 && oot->tickCallsPerSecond == 180, "clock: SM64 240 vs Zelda64 180");
  check(sm64->varEncoding == MmlVarEncoding::Sm64Var && oot->varEncoding == MmlVarEncoding::MidiVar &&
            mm->varEncoding == MmlVarEncoding::MidiVar,
        "encoding: SM64 var vs Zelda64 MIDI var");
  check(sm64->bankModel == MmlAbi::BankModel::Sm64Ctl &&
            oot->bankModel == MmlAbi::BankModel::OotSoundfont,
        "bank model: SM64 ctl vs Zelda64 soundfont");
  check(sm64->sfxListOperand == 0xFF && oot->sfxListOperand == 0x7E, "instrument operands: SFX-list range");
  check(sm64->firstSyntheticWave == 0x80 && sm64->lastSyntheticWave == 0x83 &&
            oot->firstSyntheticWave == 0x80 && oot->lastSyntheticWave == 0x88,
        "instrument operands: synthetic-wave ranges");
  check(sm64->drumListOperand == 0x7F && oot->drumListOperand == 0x7F &&
            oot->channelInstrumentSentinel == 0xFF,
        "instrument operands: drums 0x7F / channel sentinel 0xFF");

  // ---- structural invariants over every table of every ABI ----
  for (const MmlAbi* abi : {sm64, oot, mm}) {
    std::string error;
    const bool seqOk = tableInvariantsHold(*abi, abi->sequenceRules, kSeq, &error);
    check(seqOk, "invariants: sequence table (" + std::string(abi->name) + ")" + (seqOk ? "" : " - " + error));
    const bool chanOk = tableInvariantsHold(*abi, abi->channelRules, kChan, &error);
    check(chanOk, "invariants: channel table (" + std::string(abi->name) + ")" + (chanOk ? "" : " - " + error));
    const bool layerOk = tableInvariantsHold(*abi, abi->layerRules, kLayer, &error);
    check(layerOk, "invariants: layer table (" + std::string(abi->name) + ")" + (layerOk ? "" : " - " + error));
  }

  // ---- the mutations the predicate must catch ----
  MmlAbi broken = *sm64;
  check(!mutatedKindDropped(broken), "falsifiable: a documented row with no kind is rejected");
  check(!mutatedMaskCleared(broken = *sm64), "falsifiable: a masked family without its mask is rejected");
  check(!mutatedNoteFormRemoved(broken = *sm64), "falsifiable: a note row without its form is rejected");

  // ---- pinned facts from the format docs (a transcription error here is what this target exists for) ----
  // SM64 (docs/165 §6): the whole corpus begins with the mute-behaviour prologue D3/D5, tempo is DD, and the
  // sequence-level delay is the only `var` command in this table; 0xFF ends in all three contexts.
  check(seqRow(*sm64, 0xD3).kind == MmlCommandKind::MuteBehavior && seqRow(*sm64, 0xD3).argBytes == 1,
        "SM64: D3 seq_setmutebhv (the corpus prologue)");
  check(seqRow(*sm64, 0xDD).kind == MmlCommandKind::Tempo && seqRow(*sm64, 0xDD).argBytes == 1,
        "SM64: DD seq_settempo");
  check(seqRow(*sm64, 0xFD).kind == MmlCommandKind::Delay && seqRow(*sm64, 0xFD).argBytes == -1,
        "SM64: FD seq_delay is the var-width delay");
  check(seqRow(*sm64, 0xFF).kind == MmlCommandKind::End && chanRow(*sm64, 0xFF).kind == MmlCommandKind::End &&
            layerRow(*sm64, 0xFF).kind == MmlCommandKind::End,
        "SM64: FF ends in sequence/channel/layer contexts");
  check(seqRow(*sm64, 0x90).kind == MmlCommandKind::LoadChannel && seqRow(*sm64, 0x90).inlineMask == 0x0F &&
            seqRow(*sm64, 0x90).argBytes == 2,
        "SM64: 90+bits seq_startchannel (masked, u16 address)");
  check(layerRow(*sm64, 0x00).kind == MmlCommandKind::Note &&
            layerRow(*sm64, 0x00).noteForm == MmlNoteForm::Sm64Notedvg &&
            layerRow(*sm64, 0x00).inlineMask == 0x3F,
        "SM64: layer 00+pitch notedvg (6-bit inline pitch)");
  check(layerRow(*sm64, 0x40).noteForm == MmlNoteForm::Sm64Notedv &&
            layerRow(*sm64, 0x80).noteForm == MmlNoteForm::Sm64Notevg,
        "SM64: layer note forms 0x40 notedv / 0x80 notevg");
  check(seqRow(*sm64, 0xD8).kind == MmlCommandKind::Nop && seqRow(*sm64, 0xD9).kind == MmlCommandKind::Nop,
        "SM64: D8/D9 are documented no-ops");

  // OoT/MM (docs/166 §5): the same prologue/tempo bytes, MIDI delay forms, and the layer table must NOT
  // accept the sequence-level FD delay (the docs' CMD_SPEC says delay is not legal in a layer).
  check(seqRow(*oot, 0xD3).kind == MmlCommandKind::MuteBehavior && seqRow(*oot, 0xDD).kind == MmlCommandKind::Tempo,
        "OoT: D3 mutebhv / DD tempo");
  check(seqRow(*oot, 0xFD).kind == MmlCommandKind::Delay &&
            chanRow(*oot, 0xFD).kind == MmlCommandKind::Delay &&
            layerRow(*oot, 0xFD).sections == 0,
        "OoT: FD delay in sequence+channel, NOT in layer (CMD_SPEC)");
  check(seqRow(*oot, 0x90).kind == MmlCommandKind::LoadChannel && seqRow(*oot, 0x90).inlineMask == 0x0F &&
            seqRow(*oot, 0x90).argBytes == 2,
        "OoT: 90|lo4 ldchan (masked, u16)");
  check(chanRow(*oot, 0x00).kind == MmlCommandKind::Delay && chanRow(*oot, 0x00).inlineMask == 0x0F &&
            chanRow(*oot, 0x00).argBytes == 0,
        "OoT: 00|lo4 cdelay (the corpus's dominant channel delay)");
  check(layerRow(*oot, 0x00).kind == MmlCommandKind::Note &&
            layerRow(*oot, 0x00).noteForm == MmlNoteForm::OotNotedvg,
        "OoT: layer 00+pitch notedvg");

  // MM deltas (docs/166 §6.2): MM-only commands exist in MM and are holes in OoT; 0xBD is repurposed.
  check(seqRow(*mm, 0xC3).kind != MmlCommandKind::Unknown && seqRow(*oot, 0xC3).kind == MmlCommandKind::Unknown,
        "MM: SEQ C3 mutechan exists only in MM");
  check(chanRow(*mm, 0xBD).kind != chanRow(*oot, 0xBD).kind,
        "MM: CHAN BD is repurposed (samplestart vs randptr)");
  check(chanRow(*oot, 0xA0).kind == MmlCommandKind::Unknown &&
            chanRow(*mm, 0xA0).kind != MmlCommandKind::Unknown,
        "MM: CHAN A0..A8 exist only in MM");

  // ---- ABI tables are disjoint where the docs say they are (a copy/paste of one into another is caught) ----
  check(seqRow(*sm64, 0x00).kind != seqRow(*oot, 0x00).kind,
        "ABI isolation: SM64 00 (testchdisabled) vs OoT 00 (testchan) differ");
  check(layerRow(*sm64, 0x00).noteForm == MmlNoteForm::Sm64Notedvg &&
            layerRow(*oot, 0x00).noteForm == MmlNoteForm::OotNotedvg,
        "ABI isolation: layer note forms are per-ABI");

  // ---- pinned table census (the transcription's own row counts; a lost or duplicated row fails here) ----
  // docs/166 §6.2's "49 SEQ / 52 CHAN / 19 LAYER" prose disagrees with its own §5 tables (the tables list 51
  // SEQ rows including the MM-only C3, and mask the channel families over several base bytes); the pin is the
  // table-derived count, and the doc inconsistency is recorded here rather than smoothed over.
  struct CensusPin {
    const MmlAbi* abi;
    std::uint8_t context;
    const std::array<MmlOpRule, 256>* table;
    int rows;
    int bytes;
  };
  const CensusPin pins[] = {
      {sm64, kSeq, &sm64->sequenceRules, 36, 111},   {sm64, kChan, &sm64->channelRules, 58, 238},
      {sm64, kLayer, &sm64->layerRules, 21, 240},    {oot, kSeq, &oot->sequenceRules, 50, 161},
      {oot, kChan, &oot->channelRules, 88, 218},     {oot, kLayer, &oot->layerRules, 34, 253},
      {mm, kSeq, &mm->sequenceRules, 51, 162},       {mm, kChan, &mm->channelRules, 98, 228},
      {mm, kLayer, &mm->layerRules, 36, 255},
  };
  for (const CensusPin& pin : pins) {
    const std::string where = std::string(pin.abi->name) + " " +
                              (pin.context == kSeq ? "seq" : (pin.context == kChan ? "chan" : "layer"));
    check(commandRows(*pin.table, pin.context) == pin.rows,
          "census: " + where + " documented commands == " + std::to_string(pin.rows));
    check(legalBytes(*pin.table, pin.context) == pin.bytes,
          "census: " + where + " legal bytes == " + std::to_string(pin.bytes));
  }

  // ---- spot rows from the docs: catches a wrong table wiring, not just a lost row ----
  check(seqRow(*sm64, 0xFF).kind == MmlCommandKind::End && seqRow(*sm64, 0xFF).argBytes == 0,
        "spot: SM64 seq[FF] end (0 bytes)");
  check(chanRow(*sm64, 0x90).kind == MmlCommandKind::LoadLayer &&
            chanRow(*sm64, 0x90).inlineMask == 0x0F && chanRow(*sm64, 0x90).argBytes == 2,
        "spot: SM64 chan[90] setlayer (masked, u16)");
  check(layerRow(*sm64, 0x80).noteForm == MmlNoteForm::Sm64Notevg, "spot: SM64 layer[80] notevg");
  check(seqRow(*oot, 0xFD).kind == MmlCommandKind::Delay && seqRow(*oot, 0xFD).argBytes == -1,
        "spot: OoT seq[FD] delay (var)");
  check(layerRow(*oot, 0xC0).kind == MmlCommandKind::Delay && layerRow(*oot, 0xC0).argBytes == -1,
        "spot: OoT layer[C0] ldelay (var)");
  check(chanRow(*oot, 0x00).kind == MmlCommandKind::Delay && chanRow(*oot, 0x00).inlineMask == 0x0F &&
            chanRow(*oot, 0x00).argBytes == 0,
        "spot: OoT chan[00] cdelay (inline ticks)");
  check(seqRow(*oot, 0xDE).kind == MmlCommandKind::Rtranspose, "spot: OoT seq[DE] rtranspose");
  check(seqRow(*oot, 0xF4).kind == MmlCommandKind::JumpRelative &&
            layerRow(*oot, 0xF4).kind == MmlCommandKind::JumpRelative,
        "spot: OoT seq/layer[F4] rjump (relative branch)");
  check(chanRow(*mm, 0xBD).argBytes == 1 && chanRow(*oot, 0xBD).argBytes == 4,
        "spot: MM chan[BD] samplestart (1 B) vs OoT randptr (4 B)");
  check(layerRow(*mm, 0xF0).argBytes == 2 && seqRow(*mm, 0xC3).argBytes == 2,
        "spot: MM layer[F0] / seq[C3] operand widths");
  check(seqRow(*oot, 0xC3).sections == 0, "spot: OoT seq[C3] is a hole (MM-only command)");

  // ---- THE MUTATION CHECK (docs/168 N1): the checker must fail on a deliberately broken table copy ----
  {
    std::array<MmlOpRule, 256> copy = sm64->sequenceRules;
    std::string error;
    const bool before = tableInvariantsHold(*sm64, copy, kSeq, &error);
    const int rowsBefore = commandRows(copy, kSeq);
    const int bytesBefore = legalBytes(copy, kSeq);
    copy[0x91].inlineMask = 0x3F;  // break the 0x90+bits family's replication
    const bool afterMaskBreak = tableInvariantsHold(*sm64, copy, kSeq, &error);
    // Drop a row OUTSIDE any masked family: both the command census and the legal-byte count must change.
    std::array<MmlOpRule, 256> copy2 = sm64->sequenceRules;
    copy2[0xFF].sections = 0;
    const int rowsAfterDrop = commandRows(copy2, kSeq);
    const int bytesAfterDrop = legalBytes(copy2, kSeq);
    check(before && !afterMaskBreak && rowsAfterDrop == rowsBefore - 1 &&
              bytesAfterDrop == bytesBefore - 1,
          "falsifiable: a one-byte row mutation is detected and changes the census");
  }

  // The pinned census, printed once so a log carries the table shape.
  std::printf("census: sm64 seq=%d/%d chan=%d/%d layer=%d/%d | oot seq=%d/%d chan=%d/%d layer=%d/%d | "
              "mm seq=%d/%d chan=%d/%d layer=%d/%d\n",
              commandRows(sm64->sequenceRules, kSeq), legalBytes(sm64->sequenceRules, kSeq),
              commandRows(sm64->channelRules, kChan), legalBytes(sm64->channelRules, kChan),
              commandRows(sm64->layerRules, kLayer), legalBytes(sm64->layerRules, kLayer),
              commandRows(oot->sequenceRules, kSeq), legalBytes(oot->sequenceRules, kSeq),
              commandRows(oot->channelRules, kChan), legalBytes(oot->channelRules, kChan),
              commandRows(oot->layerRules, kLayer), legalBytes(oot->layerRules, kLayer),
              commandRows(mm->sequenceRules, kSeq), legalBytes(mm->sequenceRules, kSeq),
              commandRows(mm->channelRules, kChan), legalBytes(mm->channelRules, kChan),
              commandRows(mm->layerRules, kLayer), legalBytes(mm->layerRules, kLayer));

  if (gFailures == 0) {
    std::printf("n64_abi: %d passed, 0 failed\n", gPassed);
    return 0;
  }
  std::printf("n64_abi: %d passed, %d failed\n", gPassed, gFailures);
  return 1;
}
