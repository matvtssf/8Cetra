// Akao Sequencer — N64 MML per-ABI opcode tables (implementation).
//
// STATUS: SCAFFOLD (N1 in flight, docs/168 §168.4). The ABI rows are filled by the parser increment; this
// translation unit is the ONLY place in the product where an N64 opcode byte will appear once N1 lands. The
// values come from docs/165 §6 (SM64) and docs/166 §5 (OoT/MM) — never from memory or a community table.
//
// A row is a `MmlOpRule`: kind + operand widths + inline-argument mask + legal section(s) + note form. The
// walker (`mml_seq.cpp`) selects the table by the current context, masks off the inline argument bits, and
// switches on `kind`. A byte with `sections == 0` is unknown in that context (counted, never guessed).

#include "akseq/codec/n64/mml_abi.h"

#include <array>

namespace akseq::codec::n64 {
namespace {

// The rows are built by `n64-abi`'s implementation increment. Until then every table is empty (all Unknown),
// which keeps the build green while the walker/tests are developed against the same contract.
MmlAbi makeScaffoldAbi(MmlAbiId id, std::string_view name) {
  MmlAbi abi;
  abi.id = id;
  abi.name = name;
  abi.varEncoding = MmlVarEncoding::Sm64Var;
  abi.tickCallsPerSecond = 240;
  abi.clockDeviation = 1.0028;
  abi.bankModel = MmlAbi::BankModel::Sm64Ctl;
  abi.sfxListOperand = 0xFF;
  abi.firstSyntheticWave = 0x80;
  abi.lastSyntheticWave = 0x83;
  return abi;
}

MmlAbi makeScaffoldZeldaAbi(MmlAbiId id, std::string_view name) {
  MmlAbi abi;
  abi.id = id;
  abi.name = name;
  abi.varEncoding = MmlVarEncoding::MidiVar;
  abi.tickCallsPerSecond = 180;
  abi.clockDeviation = 1.00278;
  abi.bankModel = MmlAbi::BankModel::OotSoundfont;
  abi.sfxListOperand = 0x7E;
  abi.firstSyntheticWave = 0x80;
  abi.lastSyntheticWave = 0x88;
  return abi;
}

const MmlAbi kSm64 = makeScaffoldAbi(MmlAbiId::Sm64, "sm64");
const MmlAbi kOot = makeScaffoldZeldaAbi(MmlAbiId::Oot, "oot");
const MmlAbi kMm = makeScaffoldZeldaAbi(MmlAbiId::Mm, "mm");

constexpr std::array<MmlAbiId, 3> kCandidateAbis{MmlAbiId::Sm64, MmlAbiId::Oot, MmlAbiId::Mm};

}  // namespace

const MmlAbi* mmlAbi(MmlAbiId id) noexcept {
  switch (id) {
    case MmlAbiId::Sm64: return &kSm64;
    case MmlAbiId::Oot: return &kOot;
    case MmlAbiId::Mm: return &kMm;
    case MmlAbiId::Unknown: break;
  }
  return nullptr;
}

std::span<const MmlAbiId> candidateAbis() noexcept { return kCandidateAbis; }

}  // namespace akseq::codec::n64
