// Akao Sequencer — the hub planner core and its fidelity ledger (docs/156 increment 6, docs/120 H3a/H3b seed).
//
// WHAT THE PLANNER DOES. Given a hub score and a target driver id, it decides what the TARGET can carry using
// the MIDI import's machine-readable capability table (`config/target_effects`, the H0 seed) and returns:
//
//   * `score`  — the target projection of the EFFECT LANES: a lane the target cannot carry is removed, so a
//                downstream writer cannot accidentally emit a form that does not exist on that driver;
//   * `ledger` — one entry per (family, field) the source uses, with the decision vocabulary the user's
//                report asked for: native / translated / baked / approximated / dropped, a reason, and the
//                source value summary. A loss is therefore NEVER silent;
//   * `report` — English lines for the conversion report.
//
// WHAT IT DOES NOT DO (yet). It does not synthesize target operands (0xB5 depth bytes, 0xA4 slides, ADSR
// registers) and it does not realize notes/instruments into a target bank: those are the H3c/H3d writer
// steps. Notes, instruments and timing are carried through unchanged and the ledger records what the target
// will need to do with them; `auditFidelityLedger` checks that every lane difference the planner DOES make is
// accounted for, and flags a ledger entry that claims a loss the projection does not show.
//
// The fallback for a target not in the table is the capability header's own rule: treat every present family
// as "baked" (the caller must bake everything and say so), never invent a native form.

#ifndef AKSEQ_HUB_PLANNER_H
#define AKSEQ_HUB_PLANNER_H

#include "akseq/config/target_effects.h"
#include "akseq/hub/hub_score.h"

#include <string>
#include <string_view>
#include <vector>

namespace akseq::hub {

struct PlannerEntry {
  std::string target;
  config::MidiEffectFamily family = config::MidiEffectFamily::Levels;
  std::string field;        // "lane", or the control parameter name for level lanes
  std::string support;      // "native" | "translated" | "baked" | "approximated" | "dropped"
  std::string reason;
  std::string sourceValue;  // a physical summary of what the source carried, never invented
};

struct PlannedScore {
  HubScore score;
  std::vector<PlannerEntry> ledger;
  std::vector<std::string> report;
};

[[nodiscard]] PlannedScore planHubScore(const HubScore& source, std::string_view targetDriverId);

// THE LEDGER CHECK. Re-walks source and projection and fails when
//   * a lane/value difference exists that no ledger entry explains (`missing`), or
//   * a ledger entry claims baked/dropped/native but the projection contradicts it (`falseClaims`).
// This is the checker docs/156's acceptance criterion names: the ledger must account for EVERY difference.
struct LedgerAudit {
  bool complete = true;
  std::vector<std::string> missing;
  std::vector<std::string> falseClaims;
};

[[nodiscard]] LedgerAudit auditFidelityLedger(const HubScore& source, const PlannedScore& planned);

}  // namespace akseq::hub

#endif  // AKSEQ_HUB_PLANNER_H
