// Display names for the effect kinds the rack, the automation lanes and the Add Effect dialog show.
//
// WHY A UI-SIDE HELPER. `akseq::edit::effectKindName()` is the FORMAT-layer name: stable English identifiers
// that the documentation and the `--report` output use (docs/07 §7.9/L-10). The label a user reads is a
// different thing, and after the bilingual audit round it comes from the catalog. Keeping the mapping here —
// one place, next to the UI that draws it — means the rack's tab strip, its lane labels, the Add Effect list
// and the shell's self-test compare against the SAME string, so a language switch cannot leave one surface in
// the previous language or make a check fail on a correctly-localized tab.
//
// The two hardware effects share one enum member (`ReverbDepth`), so their word follows the running driver's
// family: the PlayStation SPU has a REVERB, the S-DSP an ECHO (the user's rule, 2026-10-19).

#pragma once

#include "akseq/edit/effect_lanes.h"
#include "akseq/loc/loc.h"

#include <QString>

namespace akseq::ui {

[[nodiscard]] inline QString effectDisplayName(akseq::edit::EffectKind kind,
                                               akseq::edit::EffectNameFamily family) {
  switch (kind) {
    case akseq::edit::EffectKind::Volume:
      return QString::fromStdString(akseq::loc::tr("effect.kind.volume"));
    case akseq::edit::EffectKind::Pan:
      return QString::fromStdString(akseq::loc::tr("effect.kind.pan"));
    case akseq::edit::EffectKind::VibratoDepth:
      return QString::fromStdString(akseq::loc::tr("effect.kind.vibrato"));
    case akseq::edit::EffectKind::TremoloDepth:
      return QString::fromStdString(akseq::loc::tr("effect.kind.tremolo"));
    case akseq::edit::EffectKind::ReverbDepth:
      // The two hardware objects share this member; the running family picks the word.
      return QString::fromStdString(akseq::loc::tr(
          family == akseq::edit::EffectNameFamily::SuperFamicom ? "effect.name.snes" : "effect.name.psx"));
    case akseq::edit::EffectKind::Adsr:
      return QString::fromStdString(akseq::loc::tr("effect.kind.adsr"));
    case akseq::edit::EffectKind::Velocity:
      return QString::fromStdString(akseq::loc::tr("effect.kind.velocity"));
    case akseq::edit::EffectKind::SampleOffset:
      return QString::fromStdString(akseq::loc::tr("effect.switch.sampleOffset.name"));
    case akseq::edit::EffectKind::Slur:
      return QString::fromStdString(akseq::loc::tr("effect.switch.slur.name"));
    case akseq::edit::EffectKind::Legato:
      return QString::fromStdString(akseq::loc::tr("effect.switch.legato.name"));
    case akseq::edit::EffectKind::PitchWheel:
      return QString::fromStdString(akseq::loc::tr("effect.kind.pitchWheel"));
    case akseq::edit::EffectKind::Sustaining:
      return QString::fromStdString(akseq::loc::tr("effect.switch.sustaining.name"));
    case akseq::edit::EffectKind::Crossfade:
      return QString::fromStdString(akseq::loc::tr("effect.kind.crossfade"));
    case akseq::edit::EffectKind::PitchMod:
      return QString::fromStdString(akseq::loc::tr("effect.switch.pitchMod.name"));
    case akseq::edit::EffectKind::Noise:
      return QString::fromStdString(akseq::loc::tr("effect.switch.noise.name"));
    case akseq::edit::EffectKind::Sustain:
      return QString::fromStdString(akseq::loc::tr("effect.switch.sustain.name"));
    // THE TRACKER FILTER (docs/221): two continuous parameters, two tabs, named with the tracker's own
    // words so the IT module and the rack agree about what is being edited.
    case akseq::edit::EffectKind::Cutoff:
      return QString::fromStdString(akseq::loc::tr("effect.kind.cutoff"));
    case akseq::edit::EffectKind::Resonance:
      return QString::fromStdString(akseq::loc::tr("effect.kind.resonance"));
    // THE CAPCOM V3 FAMILY (docs/237/238): the shared LFO rate and the $0D glide time, each a
    // full-byte command with no AKAO equivalent. One LFO tab (the rate), one Portamento tab.
    case akseq::edit::EffectKind::LfoRate:
      return QString::fromStdString(akseq::loc::tr("effect.kind.lfoRate"));
    case akseq::edit::EffectKind::Portamento:
      return QString::fromStdString(akseq::loc::tr("effect.kind.portamento"));
    case akseq::edit::EffectKind::Count:
      break;
  }
  return QString::fromStdString(akseq::loc::tr("effect.kind.other"));
}

}  // namespace akseq::ui
