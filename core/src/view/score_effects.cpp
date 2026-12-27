// Akao Sequencer — the canonical effect -> score projection. See score_effects.h for the rules.
//
// Every symbol below is chosen from a CANONICAL fact (an EffectKind, an EffectNodeKind, a span, a tempo), never
// from an opcode. The opcode is carried into `ScoreAnnotation::opcode` purely so the inspector can cite it.

#include "akseq/view/score_effects.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include "akseq/edit/effect_lanes.h"
#include "akseq/edit/loop_regions.h"
#include "akseq/edit/modulation.h"
#include "akseq/edit/song_edit.h"

namespace akseq::view {
namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::SourceDriver;

// Which hardware object the song-level effect is, for the WORD. The score names the effect the SOUND source
// has, which is the only honest answer when the session may play it through a different target.
bool sourceUsesEcho(const Sequence& seq) {
  return seq.driver == SourceDriver::NinSnes || seq.driver == SourceDriver::SuzukiSnes ||
         seq.driver == SourceDriver::CapcomSnes || seq.driver == SourceDriver::KonamiSnes ||
         (seq.driver == SourceDriver::Akao && seq.snesEcho.present);
}

const char* effectNameKeyFor(edit::EffectKind kind, bool echoFamily) {
  switch (kind) {
    case edit::EffectKind::ReverbDepth:
      return echoFamily ? "effect.name.snes" : "effect.name.psx";
    case edit::EffectKind::Sustain:
      return "effect.switch.sustain.name";
    case edit::EffectKind::Noise:
      return "effect.switch.noise.name";
    case edit::EffectKind::PitchMod:
      return "effect.switch.pitchMod.name";
    case edit::EffectKind::Crossfade:
      return "effect.kind.crossfade";
    case edit::EffectKind::Sustaining:
      return "effect.switch.sustaining.name";
    case edit::EffectKind::SampleOffset:
      return "effect.switch.sampleOffset.name";
    case edit::EffectKind::Adsr:
      return "effect.kind.adsr";
    case edit::EffectKind::Pan:
      return "effect.kind.pan";
    case edit::EffectKind::VibratoDepth:
      return "effect.kind.vibrato";
    case edit::EffectKind::TremoloDepth:
      return "effect.kind.tremolo";
    case edit::EffectKind::Volume:
      return "effect.kind.volume";
    case edit::EffectKind::PitchWheel:
      return "effect.kind.pitchWheel";
    case edit::EffectKind::Velocity:
      return "effect.kind.velocity";
    case edit::EffectKind::Slur:
      return "effect.switch.slur.name";
    case edit::EffectKind::Legato:
      return "effect.switch.legato.name";
    // THE TRACKER FILTER (docs/221): its own two names, not the generic "other".
    case edit::EffectKind::Cutoff:
      return "effect.kind.cutoff";
    case edit::EffectKind::Resonance:
      return "effect.kind.resonance";
    case edit::EffectKind::LfoRate:
      return "effect.kind.lfoRate";
    case edit::EffectKind::Portamento:
      return "effect.kind.portamento";
    case edit::EffectKind::Count:
      break;
  }
  return "effect.kind.other";
}

ScoreSymbol glyphForKind(edit::EffectKind kind, bool echoFamily) {
  switch (kind) {
    case edit::EffectKind::Pan:
      return ScoreSymbol::GlyphPan;
    case edit::EffectKind::VibratoDepth:
      return ScoreSymbol::GlyphVibrato;
    case edit::EffectKind::TremoloDepth:
      return ScoreSymbol::GlyphTremolo;
    case edit::EffectKind::ReverbDepth:
      return ScoreSymbol::GlyphEcho;
    case edit::EffectKind::Adsr:
      return ScoreSymbol::GlyphAdsr;
    case edit::EffectKind::Noise:
      return ScoreSymbol::GlyphNoise;
    case edit::EffectKind::PitchMod:
      return ScoreSymbol::GlyphPitchMod;
    case edit::EffectKind::Crossfade:
      return ScoreSymbol::GlyphOverlay;
    case edit::EffectKind::PitchWheel:
      return ScoreSymbol::GlyphPitch;
    case edit::EffectKind::Sustaining:
    case edit::EffectKind::SampleOffset:
    case edit::EffectKind::Slur:
    case edit::EffectKind::Legato:
    case edit::EffectKind::Sustain:
    case edit::EffectKind::Volume:
      return ScoreSymbol::GlyphSwitch;
    // The tracker filter's two continuous parameters have no dedicated score glyph yet; they are not a
    // switch, so they take no chip rather than the wrong one.
    case edit::EffectKind::Cutoff:
    case edit::EffectKind::Resonance:
    case edit::EffectKind::Velocity:
    case edit::EffectKind::LfoRate:
    case edit::EffectKind::Portamento:
    case edit::EffectKind::Count:
      break;
  }
  (void)echoFamily;
  return ScoreSymbol::None;
}

// The evidence badge the rack already prints for this effect family (docs/32). A lane's law is the law of the
// node family that writes it; the projection does not get to be more confident than the model.
edit::NodeLaw lawForKind(edit::EffectKind kind) {
  switch (kind) {
    case edit::EffectKind::VibratoDepth:
      return edit::effectNodeInfo(edit::EffectNodeKind::VibratoArm).law;
    case edit::EffectKind::TremoloDepth:
      return edit::effectNodeInfo(edit::EffectNodeKind::TremoloArm).law;
    case edit::EffectKind::Pan:
      return edit::effectNodeInfo(edit::EffectNodeKind::PanSet).law;
    case edit::EffectKind::Volume:
      return edit::NodeLaw::Measured;
    case edit::EffectKind::ReverbDepth:
      return edit::effectNodeInfo(edit::EffectNodeKind::PanSet).law;  // the lane is a switch; the law is the
                                                                      // model's own, not a fresh claim
    default:
      return edit::NodeLaw::Inferred;
  }
}

std::string citationFor(edit::EffectKind kind, const Sequence& seq) {
  const char* family = seq.driver == SourceDriver::NinSnes
                           ? "N-SPC"
                           : seq.driver == SourceDriver::SuzukiSnes
                                 ? "Suzuki"
                                 : seq.driver == SourceDriver::Nes
                                       ? "NES"
                                       : seq.snesEcho.present ? "SNES echo" : "PS1 AKAO";
  switch (kind) {
    case edit::EffectKind::Volume:
      return std::string("docs/77 ") + family + " volume/expression/fade";
    case edit::EffectKind::Pan:
      return std::string("docs/77 ") + family + " pan";
    case edit::EffectKind::VibratoDepth:
      return std::string("docs/32 vibrato; docs/77 ") + family;
    case edit::EffectKind::TremoloDepth:
      return std::string("docs/32 tremolo; docs/77 ") + family;
    case edit::EffectKind::ReverbDepth:
      return std::string("docs/77 ") + family + " send; docs/31 per-channel echo";
    case edit::EffectKind::Adsr:
      return std::string("docs/77 ") + family + " envelope commands";
    case edit::EffectKind::PitchMod:
      return std::string("docs/77 ") + family + " pitch modulation";
    case edit::EffectKind::Noise:
      return std::string("docs/77 ") + family + " noise";
    case edit::EffectKind::Crossfade:
      return "docs/21 overlay voice";
    case edit::EffectKind::Sustaining:
      return "docs/77 alternate voice";
    case edit::EffectKind::SampleOffset:
      return "docs/77 program change without attack";
    case edit::EffectKind::Sustain:
      return "docs/123 FFX 0x3C sustain pedal";
    default:
      return std::string("docs/77 ") + family;
  }
}

// Turn one lane's raw point value into a dynamic class 0..3 (p, mp, mf, f). A mixer level is not a composer's
// dynamic, so the UI labels this "mixer" — but it is the truthful reading of the lane.
int dynamicClass(int value) {
  if (value <= 31) return 0;
  if (value <= 63) return 1;
  if (value <= 95) return 2;
  return 3;
}

ScoreSymbol dynamicGlyph(int cls) {
  switch (cls) {
    case 0: return ScoreSymbol::DynamicP;
    case 1: return ScoreSymbol::DynamicMp;
    case 2: return ScoreSymbol::DynamicMf;
    default: return ScoreSymbol::DynamicF;
  }
}

// A hard cap per lane. A malformed or pathological stream must not turn one staff into ten thousand paint
// items; the first N changes are enough for a readable page and the cap is reported by the layout.
constexpr std::size_t kMaxAnnotationsPerLane = 96;

void addChip(std::vector<ScoreAnnotation>& out, const Sequence& seq, std::uint8_t track,
             edit::EffectKind kind, int tick, int endTick, double value, const char* unit,
             ScoreAnnotationPlacement placement, ScoreEffectScope scope, bool echoFamily,
             edit::NodeLaw law, std::uint8_t opcode, const char* detailKey) {
  if (out.size() >= kMaxAnnotationsPerLane * 4) return;
  ScoreAnnotation a;
  a.track = track;
  a.laneKind = kind;
  a.glyph = glyphForKind(kind, echoFamily);
  a.placement = placement;
  a.scope = scope;
  a.tick = tick;
  a.endTick = endTick;
  a.value = value;
  a.unit = unit;
  a.law = law;
  a.opcode = opcode;
  a.nameKey = effectNameKeyFor(kind, echoFamily);
  a.textKey = "";
  a.detailKey = detailKey;
  a.citation = citationFor(kind, seq);
  out.push_back(std::move(a));
}

}  // namespace

const char* scoreEffectNameKey(edit::EffectKind kind) noexcept {
  return effectNameKeyFor(kind, false);
}

std::vector<ScoreAnnotation> scoreAnnotations(const Sequence& sequence, std::uint8_t track,
                                              bool includeProduction) {
  std::vector<ScoreAnnotation> out;
  if (track >= sequence.tracks.size()) return out;
  const bool echoFamily = sourceUsesEcho(sequence);

  // ---- THE MODULATOR SPANS, from the same walk the rack's Vibrato/Tremolo pages use -------------------
  for (const edit::ModulationSpan& span : edit::modulationSpans(sequence)) {
    if (span.track != track) continue;
    const edit::EffectKind kind =
        span.isTremolo ? edit::EffectKind::TremoloDepth : edit::EffectKind::VibratoDepth;
    ScoreAnnotation a;
    a.track = track;
    a.laneKind = kind;
    a.glyph = span.isTremolo ? ScoreSymbol::GlyphTremolo : ScoreSymbol::GlyphVibrato;
    a.placement = ScoreAnnotationPlacement::AboveStaff;
    a.scope = ScoreEffectScope::Track;
    a.tick = span.startTick;
    a.endTick = span.endTick;
    // The physical facts the schema carries: rate is a driver CODE, so it is cited, not converted here. The
    // depth is in the model's units. The inspector prints both with the law badge.
    a.value = span.depth;
    a.unit = "depth";
    a.law = lawForKind(kind);
    a.opcode = span.isTremolo ? 0xB8 : 0xB4;
    a.nameKey = effectNameKeyFor(kind, echoFamily);
    a.textKey = span.isTremolo ? "score.text.trem" : "score.text.vib";
    a.detailKey = "score.effect.vibrato.detail";
    a.citation = citationFor(kind, sequence);
    out.push_back(std::move(a));
  }

  // ---- THE LANES ---------------------------------------------------------------------------------------
  for (const edit::EffectLane& lane : edit::effectLanes(sequence, track)) {
    if (lane.points.empty()) continue;
    switch (lane.kind) {
      case edit::EffectKind::Volume: {
        // DERIVED DYNAMICS. The lane is mixer level x expression; the page says "mixer" in the legend so no
        // reader mistakes it for a published dynamic. Emitted when the class changes, plus a hairpin for a
        // fade's own start/landing pair.
        int lastClass = -1;
        for (const edit::EffectPoint& p : lane.points) {
          const int cls = dynamicClass(p.value);
          if (cls != lastClass) {
            ScoreAnnotation a;
            a.track = track;
            a.laneKind = lane.kind;
            a.glyph = dynamicGlyph(cls);
            a.placement = ScoreAnnotationPlacement::BelowStaff;
            a.scope = ScoreEffectScope::Track;
            a.tick = p.tick;
            a.value = p.value;
            a.unit = "level";
            a.law = edit::NodeLaw::Measured;
            a.opcode = p.combined ? 0xA3 : 0xA3;
            a.nameKey = "effect.kind.volume";
            a.detailKey = "score.effect.dynamic.detail";
            a.citation = citationFor(lane.kind, sequence);
            out.push_back(std::move(a));
            lastClass = cls;
          }
          if (p.fadeStart) {
            // A fade's landing value may not have arrived yet; the lane carries the second point when it
            // lands, so the direction and the end tick are read from the far end when present.
            const int startValue = p.value;
            int endValue = startValue;
            int endTick = -1;
            for (const edit::EffectPoint& q : lane.points) {
              if (q.tick > p.tick) {
                endValue = q.value;
                endTick = q.tick;
                break;
              }
            }
            ScoreAnnotation a;
            a.track = track;
            a.laneKind = lane.kind;
            a.glyph = endValue >= startValue ? ScoreSymbol::HairpinCrescendo
                                             : ScoreSymbol::HairpinDiminuendo;
            a.placement = ScoreAnnotationPlacement::BelowStaff;
            a.scope = ScoreEffectScope::Track;
            a.tick = p.tick;
            a.endTick = endTick;
            a.value = endValue;
            a.unit = "level";
            a.law = edit::NodeLaw::Measured;
            a.nameKey = "effect.kind.volume";
            a.detailKey = "score.effect.fade.detail";
            a.citation = citationFor(lane.kind, sequence);
            out.push_back(std::move(a));
          }
        }
        break;
      }
      case edit::EffectKind::Pan: {
        if (!includeProduction) break;
        int lastClass = -1;
        for (const edit::EffectPoint& p : lane.points) {
          const int cls = p.value < 43 ? 0 : (p.value <= 85 ? 1 : 2);
          if (cls == lastClass) continue;
          lastClass = cls;
          addChip(out, sequence, track, lane.kind, p.tick, -1, p.value, "pan",
                  ScoreAnnotationPlacement::EffectStrip, ScoreEffectScope::Track, echoFamily,
                  lawForKind(lane.kind), 0xAA, "score.effect.pan.detail");
        }
        break;
      }
      case edit::EffectKind::ReverbDepth: {
        if (!includeProduction) break;
        int last = -1;
        for (const edit::EffectPoint& p : lane.points) {
          const int on = p.value > 0 ? 1 : 0;
          if (on == last) continue;
          last = on;
          addChip(out, sequence, track, lane.kind, p.tick, -1, on, "switch",
                  ScoreAnnotationPlacement::EffectStrip, ScoreEffectScope::Track, echoFamily,
                  edit::NodeLaw::Measured, 0xC2, "score.effect.send.detail");
        }
        break;
      }
      case edit::EffectKind::Adsr: {
        if (!includeProduction) break;
        std::size_t count = 0;
        for (const edit::EffectPoint& p : lane.points) {
          if (++count > 24) break;  // the rail can be dense; the strip shows the first changes
          addChip(out, sequence, track, lane.kind, p.tick, -1, p.value, "field",
                  ScoreAnnotationPlacement::EffectStrip, ScoreEffectScope::Track, echoFamily,
                  edit::NodeLaw::Inferred, 0xAD, "score.effect.adsr.detail");
        }
        break;
      }
      case edit::EffectKind::Noise:
      case edit::EffectKind::PitchMod:
      case edit::EffectKind::Crossfade:
      case edit::EffectKind::Sustaining:
      case edit::EffectKind::SampleOffset:
      case edit::EffectKind::Sustain: {
        if (!includeProduction) break;
        int last = -1;
        for (const edit::EffectPoint& p : lane.points) {
          const int on = p.value > 0 ? 1 : 0;
          if (on == last) continue;
          last = on;
          addChip(out, sequence, track, lane.kind, p.tick, -1, on, "switch",
                  ScoreAnnotationPlacement::EffectStrip, ScoreEffectScope::Track, echoFamily,
                  edit::NodeLaw::Inferred, 0, "score.effect.switch.detail");
        }
        break;
      }
      case edit::EffectKind::VibratoDepth:
      case edit::EffectKind::TremoloDepth:
        // Already carried by the modulation spans above; a lane copy would draw the mark twice.
        break;
      case edit::EffectKind::PitchWheel:
      case edit::EffectKind::Slur:
      case edit::EffectKind::Legato:
      case edit::EffectKind::Velocity:
      case edit::EffectKind::Cutoff:
      case edit::EffectKind::Resonance:
      case edit::EffectKind::LfoRate:
      case edit::EffectKind::Portamento:
        // The note itself carries the slide and the slur; a per-track chip would duplicate it. The
        // tracker filter and the Capcom rate/portamento are continuous parameters with no glyph, so
        // they add no chip either.
        break;
      case edit::EffectKind::Count:
        break;
    }
  }

  std::stable_sort(out.begin(), out.end(),
                   [](const ScoreAnnotation& a, const ScoreAnnotation& b) { return a.tick < b.tick; });
  return out;
}

std::vector<ScoreAnnotation> scoreSystemStateAnnotations(const Sequence& sequence) {
  std::vector<ScoreAnnotation> out;
  const bool echoFamily = sourceUsesEcho(sequence);

  std::uint16_t period = 0;
  double bpm = 0.0;
  if (edit::findTempo(sequence, &period, &bpm) && bpm > 0.0) {
    ScoreAnnotation a;
    a.glyph = ScoreSymbol::MetronomeMark;
    a.placement = ScoreAnnotationPlacement::SystemState;
    a.scope = ScoreEffectScope::Song;
    a.tick = 0;
    a.value = bpm;
    a.unit = "BPM";
    a.law = edit::NodeLaw::Measured;
    a.nameKey = "score.state.tempo";
    a.detailKey = "score.state.tempo.detail";
    a.citation = "docs/77 tempo";
    out.push_back(std::move(a));
  }

  int ticksPerBeat = 0;
  int beatsPerMeasure = 0;
  int denominator = 4;
  if (edit::findTimeSignature(sequence, &ticksPerBeat, &beatsPerMeasure, &denominator)) {
    ScoreAnnotation a;
    a.placement = ScoreAnnotationPlacement::SystemState;
    a.scope = ScoreEffectScope::Song;
    a.tick = 0;
    a.value = static_cast<double>(beatsPerMeasure);
    a.unit = "/";
    a.law = edit::NodeLaw::Measured;
    a.nameKey = "score.state.meter";
    a.detailKey = "score.state.meter.detail";
    a.citation = "docs/77 time signature";
    out.push_back(std::move(a));
  } else {
    ScoreAnnotation a;
    a.placement = ScoreAnnotationPlacement::SystemState;
    a.scope = ScoreEffectScope::Song;
    a.tick = 0;
    a.law = edit::NodeLaw::Unmeasured;
    a.nameKey = "score.state.meter.assumed";
    a.detailKey = "score.state.meter.assumed.detail";
    a.citation = "docs/77: this driver declares no meter";
    out.push_back(std::move(a));
  }

  // THE SONG-LEVEL EFFECT: the PS1 SPU's reverb preset, or the S-DSP echo registers. Song scope, so it goes in
  // the header block and never on a staff (docs/149 §5.6).
  if (echoFamily) {
    ScoreAnnotation a;
    a.glyph = ScoreSymbol::GlyphEcho;
    a.placement = ScoreAnnotationPlacement::SystemState;
    a.scope = ScoreEffectScope::Song;
    a.law = edit::NodeLaw::Measured;
    a.nameKey = "effect.name.snes";
    a.detailKey = "score.state.echo.detail";
    a.citation = "docs/31, docs/44 §5.2";
    for (const auto& track : sequence.tracks) {
      for (const Event& e : track.events) {
        if (e.opcode >= 0xE2 && e.opcode <= 0xE3) {
          a.opcode = e.opcode;
          break;
        }
      }
    }
    out.push_back(std::move(a));
  } else if (sequence.driver == SourceDriver::Akao) {
    ScoreAnnotation a;
    a.glyph = ScoreSymbol::GlyphEcho;
    a.placement = ScoreAnnotationPlacement::SystemState;
    a.scope = ScoreEffectScope::Song;
    a.law = edit::NodeLaw::Measured;
    a.value = static_cast<double>(sequence.reverbType);
    a.unit = "preset";
    a.nameKey = "effect.name.psx";
    a.detailKey = "score.state.reverb.detail";
    a.citation = "the PSF container's reverb preset";
    if (!sequence.tracks.empty()) {
      for (const Event& e : sequence.tracks.front().events) {
        if (e.opcode == 0xEA || e.opcode == 0xEB) {
          a.opcode = e.opcode;
          break;
        }
      }
    }
    out.push_back(std::move(a));
  }
  return out;
}

std::vector<ScoreTempoMark> scoreTempoMarks(const Sequence& sequence) {
  std::vector<ScoreTempoMark> marks;
  const int ppqn = sequence.ppqn > 0 ? sequence.ppqn : 48;
  // The N-SPC/Suzuki/NES models carry SOURCE tempo commands, whose law is the driver's own; `findTempo`
  // already handles that and there is no common tick-domain conversion here. One opening mark is the honest
  // amount for those families.
  if (sequence.driver != SourceDriver::Akao) {
    std::uint16_t period = 0;
    double bpm = 0.0;
    if (edit::findTempo(sequence, &period, &bpm) && bpm > 0.0) marks.push_back({0, bpm});
    return marks;
  }
  for (const auto& track : sequence.tracks) {
    for (const Event& e : track.events) {
      if (e.category != Category::Tempo) continue;
      if (e.opcode != 0xE8) continue;
      const double bpm = edit::bpmForPeriod(static_cast<std::uint16_t>(e.operand & 0xFFFF), ppqn);
      if (bpm <= 0.0) continue;
      const bool duplicate =
          std::any_of(marks.begin(), marks.end(), [&](const ScoreTempoMark& m) { return m.tick == e.tick; });
      if (!duplicate) marks.push_back({e.tick, bpm});
    }
  }
  std::stable_sort(marks.begin(), marks.end(),
                   [](const ScoreTempoMark& a, const ScoreTempoMark& b) { return a.tick < b.tick; });
  return marks;
}

std::vector<ScoreLoopMark> scoreLoopMarks(const Sequence& sequence) {
  std::vector<ScoreLoopMark> marks;
  for (const edit::LoopRegion& region : edit::loopRegions(sequence)) {
    ScoreLoopMark mark;
    mark.track = region.track;
    mark.startTick = region.startTick;
    mark.endTick = region.endTick;
    mark.count = region.count;
    mark.uncounted = region.uncounted;
    marks.push_back(mark);
  }
  return marks;
}

}  // namespace akseq::view
