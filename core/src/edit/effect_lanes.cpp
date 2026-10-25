#include "akseq/edit/effect_lanes.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <utility>

#include "akseq/edit/volume_lane.h"

namespace akseq::edit {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Track;

namespace {

// A fade's two operands: LENGTH first (0 meaning 256), then the target, exactly as the player reads
// them. Getting this order wrong is what made the first fade measurement rise instead of fall.
std::int32_t fadeLength(const Event& e) {
  return e.raw[0] == 0 ? 256 : static_cast<std::int32_t>(e.raw[0]);
}

// Pushes the point a fade starts from and the one it lands on, so a lane can draw the ramp as one line.
// Returns the index of the landing point, so a caller that tracks an in-flight fade can turn it into a CUT
// when a later event interrupts it (docs/93 section 4).
std::size_t fadePoints(std::vector<EffectPoint>& points, const Event& e, std::int32_t fromTick, int fromValue,
                       int target) {
  // The pair is "where it starts" and "where it lands". Only the second is a value a user sets by
  // dragging up and down; the first is not a setting at all, it is the level already in force - so it is
  // marked read-only by carrying no source operand of its own. The SPAN between them is the fade's
  // length, which is the other thing a user edits, and it is edited by dragging sideways.
  EffectPoint start;
  start.tick = fromTick;
  start.value = fromValue;
  start.offset = e.offset;
  start.rawValue = static_cast<int>(e.raw[0]);  // the LENGTH, which is what the start point owns
  start.fadeStart = true;
  points.push_back(start);

  EffectPoint end;
  end.tick = e.tick + fadeLength(e);
  end.value = target;
  end.offset = e.offset;
  end.rawValue = target;
  end.fadeEnd = true;
  points.push_back(end);
  return points.size() - 1;
}

void addPoint(std::vector<EffectPoint>& points, const Event& e, std::int32_t tick, int value, int raw) {
  EffectPoint point;
  point.tick = tick;
  point.value = value;
  point.offset = e.offset;
  point.rawValue = raw;
  points.push_back(point);
}

// The panbrello excursion around a centre: the driver's own units, both edges clamped to the format's
// pan range. `depth` is 0 when the LFO is off, which is what collapses the band back onto the line.
void markBand(EffectPoint& point, int depth, bool lfoInForce) {
  const int d = lfoInForce ? std::max(depth, 0) : 0;
  point.banded = d > 0;
  point.bandLow = std::clamp(point.value - d, 0, 127);
  point.bandHigh = std::clamp(point.value + d, 0, 127);
}

}  // namespace

const char* effectKindName(EffectKind kind, EffectNameFamily family) {
  switch (kind) {
    case EffectKind::Volume:
      return "Volume";
    case EffectKind::Pan:
      return "Pan";
    case EffectKind::VibratoDepth:
      return "Vibrato";
    case EffectKind::TremoloDepth:
      return "Tremolo";
    case EffectKind::ReverbDepth:
      // THE TWO HARDWARE EFFECTS SHARE ONE ENUM MEMBER, so the word follows the machine the session is
      // playing through. The user's rule, 2026-10-19: "When the sequencer is in PSX mode, the effect name
      // is 'Reverb'. When the sequencer is in SNES mode, the effect name is 'Echo'." The previous round
      // renamed this unconditionally to Echo, which made every PlayStation song name an effect the SPU
      // does not have. The enum keeps its historical name because the model and the wire format call the
      // PS1 opcode family reverb; only the LABEL changes.
      return family == EffectNameFamily::SuperFamicom ? "Echo" : "Reverb";
    case EffectKind::Adsr:
      // The rack's tab strip is shared with every other inserted effect and the format calls this family
      // by its initials; the pane and the lane labels spell the fields out.
      return "ADSR";
    case EffectKind::Velocity:
      // The name says what it is rather than how it sounds: there is no AKAO effect here to name.
      return "Velocity (Materia)";
    case EffectKind::SampleOffset:
      return "Sample Offset";
    case EffectKind::Slur:
      return "Slur";
    case EffectKind::Legato:
      return "Legato";
    case EffectKind::PitchWheel:
      return "Pitch Wheel";
    case EffectKind::Sustaining:
      return "Sustaining";
    case EffectKind::Crossfade:
      return "Crossfade";
    case EffectKind::PitchMod:
      // The user's own shorthand. The full name is fifteen characters and the rack's tab strip is shared
      // with every other inserted effect; "PMOD" is also how the format's own documentation abbreviates it.
      return "PMOD";
    case EffectKind::Noise:
      return "Noise";
    case EffectKind::Sustain:
      return "Sustain";
    case EffectKind::Count:
      break;
  }
  return "Effect";
}

// The model's home-format vocabulary. A caller that can reach the running driver should use the two-argument
// form instead; this one exists so a format-level report (a lane dump, a test) still has an answer.
const char* effectKindName(EffectKind kind) {
  return effectKindName(kind, EffectNameFamily::PlayStation);
}

// ---------------------------------------------------------------------------
// NoteVelocities
// ---------------------------------------------------------------------------

int NoteVelocities::get(std::uint8_t track, std::uint32_t noteOffset) const noexcept {
  // A linear scan: the table is tens of entries, and the lane rebuild is not a hot path. Binary search
  // would be the choice if a song ever carried thousands of velocity edits, and that is a measurement
  // away rather than a guess.
  for (const Entry& entry : entries_) {
    if (entry.track == track && entry.offset == noteOffset) return entry.velocity;
  }
  return kDefault;
}

void NoteVelocities::set(std::uint8_t track, std::uint32_t noteOffset, int velocity) {
  const int clamped = std::clamp(velocity, kMin, kMax);
  const auto it = std::find_if(entries_.begin(), entries_.end(), [&](const Entry& entry) {
    return entry.track == track && entry.offset == noteOffset;
  });
  if (clamped == kDefault) {
    // Back to the default is "not set", so the entry goes away. Otherwise a song the user had dragged
    // through and then restored would claim edits it does not have.
    if (it != entries_.end()) entries_.erase(it);
    return;
  }
  if (it != entries_.end()) {
    it->velocity = static_cast<std::uint8_t>(clamped);
    return;
  }
  Entry entry;
  entry.track = track;
  entry.offset = noteOffset;
  entry.velocity = static_cast<std::uint8_t>(clamped);
  // Insert in (track, offset) order, so `hasAny` and any future iteration are deterministic.
  const auto at = std::lower_bound(entries_.begin(), entries_.end(), entry,
                                   [](const Entry& a, const Entry& b) {
                                     return a.track != b.track ? a.track < b.track : a.offset < b.offset;
                                   });
  entries_.insert(at, entry);
}

bool NoteVelocities::hasAny(std::uint8_t track) const noexcept {
  for (const Entry& entry : entries_) {
    if (entry.track == track) return true;
  }
  return false;
}

// ---------------------------------------------------------------------------
// The lanes
// ---------------------------------------------------------------------------

std::vector<EffectLane> effectLanes(const Sequence& sequence, std::uint8_t track,
                                    const NoteVelocities* velocities) {
  std::vector<EffectLane> lanes;
  if (track >= sequence.tracks.size()) return lanes;

  EffectLane pan;
  pan.kind = EffectKind::Pan;
  EffectLane vibrato;
  vibrato.kind = EffectKind::VibratoDepth;
  EffectLane tremolo;
  tremolo.kind = EffectKind::TremoloDepth;
  EffectLane reverb;
  reverb.kind = EffectKind::ReverbDepth;
  // THE ADSR COMMAND RAIL (2026-10-20). One point per envelope command; the view draws it as typed nodes
  // with no connecting curve (isDiscreteEffect), because the eight fields are independent registers.
  EffectLane adsr;
  adsr.kind = EffectKind::Adsr;
  EffectLane sampleOffset;
  sampleOffset.kind = EffectKind::SampleOffset;
  EffectLane slur;
  slur.kind = EffectKind::Slur;
  EffectLane legato;
  legato.kind = EffectKind::Legato;
  EffectLane pitchWheel;
  pitchWheel.kind = EffectKind::PitchWheel;
  EffectLane sustaining;
  sustaining.kind = EffectKind::Sustaining;
  EffectLane crossfade;
  crossfade.kind = EffectKind::Crossfade;
  EffectLane pitchMod;
  pitchMod.kind = EffectKind::PitchMod;
  EffectLane noise;
  noise.kind = EffectKind::Noise;
  EffectLane sustain;
  sustain.kind = EffectKind::Sustain;

  bool havePan = false;
  bool haveVibrato = false;
  bool haveTremolo = false;
  bool haveReverb = false;
  bool haveAdsr = false;
  bool haveSampleOffset = false;
  bool haveSlur = false;
  bool haveLegato = false;
  bool havePitchWheel = false;
  bool haveSustaining = false;
  bool haveCrossfade = false;
  bool havePitchMod = false;
  bool haveNoise = false;
  bool haveSustain = false;

  // The values in force, so a fade knows where it starts.
  int panValue = 64;        // centred, the driver's own default
  int vibratoValue = 0;     // no vibrato until a depth arrives
  int tremoloValue = 0;
  int pitchWheelValue = 0;
  int crossfadeValue = 64;

  // PANBRELLO. `panLfoRate`/`panLfoShape` are not drawn - the band shows the excursion, which is what
  // the ear hears - but the RATE is part of "what the player actually does" and a lane that claimed to
  // show the wobble without knowing whether the LFO is armed would be drawing a fiction. So the armed
  // state and the depth are tracked, and the band is computed from them.
  bool panLfoArmed = false;
  int panLfoDepth = 0;
  bool panLfoAny = false;  // any 0xBC/0xBD/0xBE at all: the merged Pan tab must exist for that track
  // A track that uses the PAN LFO without ever writing a pan position still needs a pan lane to carry the
  // band. The lane's default position is the driver's own centre (64); the transitions below are recorded
  // while walking and turned into synthetic points ONLY after the walk knows the track never wrote 0xAA/0xAB
  // (so a track with real pan events keeps exactly the points it had). A point carries no operand (offset
  // 0xFFFFFFFF) because there is no pan event behind it.
  struct PanLfoTransition {
    std::int32_t tick = 0;
    bool armed = false;
    int depth = 0;
  };
  std::vector<PanLfoTransition> panLfoTransitions;

  // THE IN-FLIGHT PAN FADE (docs/93 section 4). A pan ramp that a later pan event interrupts is not a
  // destination: it is cut at the interrupting tick, with the value the lane was inside, and marked read-only.
  // This is the modulation half of the rule `volume_lane` already applies to 0xA9, and it is what stops the
  // interface drawing a pan position the audio never reached.
  struct InFlightFade {
    bool active = false;
    std::size_t landingIndex = 0;
    std::int32_t startTick = 0;
    int from = 0;
    std::int32_t landTick = 0;
    int target = 0;
  };
  InFlightFade panFade;
  // THE PITCH FADE'S OWN IN-FLIGHT STATE (2026-10-21). A note-on CLEARS the slide offset, and `effectNodes`'
  // `extractPitch` already cuts an in-flight slide at that note and emits a read-only CUT glyph - but this lane
  // kept its destination and appended the reset point after a FUTURE landing, which made the point list
  // non-monotonic and left a fill that did not meet the glyphs. The user's report: "the pitch wheel fills not
  // connecting with their nodes". Same rule as the pan fade: cut at the interrupting tick with the value the
  // lane was inside, so the lane and the typed nodes describe one curve.
  InFlightFade pitchFade;
  // THE STANDING PITCH STATE (2026-10-21, docs/121 §6.4.1). Transpose (0xC0 set s8 / 0xC1 add) and tuning
  // (0xD8 set raw byte / 0xD9 add) are persistent pitch registers, not gestures: a track whose ONLY pitch
  // content is these - the NDS import's shape - writes no 0xA4/0xDA, so `havePitchWheel` never turns and the
  // Pitch tab has no lane to draw. The transitions are recorded here in the page's own unit and turned into a
  // lane after the walk, and only when no gesture lane exists (a track with real slides keeps exactly the
  // points it always had: the same rule the pan-LFO-only Pan lane follows below).
  struct StandingPitchTransition {
    std::int32_t tick = 0;
    std::uint32_t offset = 0xFFFFFFFFu;
    int value = 0;  // semitones on the Pitch page's +/-12 scale
  };
  std::vector<StandingPitchTransition> standingPitchTransitions;
  int standingTranspose = 0;  // semitones: 0xC0 sets it absolutely, 0xC1 adds
  int standingTuning = 0;     // the 0xD8/0xD9 register: 0xD8 sets the raw byte, 0xD9 adds a signed step
  // The value a command leaves the registers in, on the page's scale. THE MODEL'S OWN TUNING LAW: the raw
  // byte is SIGNED and spans one octave (2^(raw/128)), which the Player reads as raw x 0.09375 semitones
  // (player.cpp `case 0xD8`). So int8 -6 is -0.5625 st, not -6 st, and the lane's integer unit rounds it -
  // the same law the Pitch page's glyph layer applies to a tuning node, so the lane and the glyphs agree.
  const auto standingPitchLaneValue = [&]() {
    const int tuningByte = static_cast<std::int8_t>(standingTuning);
    return std::clamp(static_cast<int>(std::lround(static_cast<double>(standingTranspose) +
                                                   static_cast<double>(tuningByte) * 0.09375)),
                      -12, 12);
  };
  const auto cutFadeAt = [](InFlightFade& fade, std::vector<EffectPoint>& points, std::int32_t tick) {
    if (!fade.active || tick >= fade.landTick) {
      fade.active = false;
      return;
    }
    EffectPoint& landing = points[fade.landingIndex];
    const double fraction = fade.landTick > fade.startTick
                                ? std::clamp(static_cast<double>(tick - fade.startTick) /
                                                 static_cast<double>(fade.landTick - fade.startTick),
                                             0.0, 1.0)
                                : 1.0;
    landing.tick = tick;
    landing.value = fade.from + static_cast<int>(std::lround((fade.target - fade.from) * fraction));
    landing.cut = true;
    landing.fadeEnd = true;
    landing.offset = 0xFFFFFFFFu;  // no operand of its own: it is arithmetic on the cancelled fade
    landing.rawValue = landing.value;
    fade.active = false;
  };

  for (const Event& e : sequence.tracks[track].events) {
    switch (e.opcode) {
      case 0xAA:  // Pan
        cutFadeAt(panFade, pan.points, e.tick);
        panValue = static_cast<int>(e.operand) & 0x7F;
        {
          addPoint(pan.points, e, e.tick, panValue, panValue);
          markBand(pan.points.back(), panLfoDepth, panLfoArmed);
        }
        havePan = true;
        break;
      case 0xAB:  // PanFade
        cutFadeAt(panFade, pan.points, e.tick);
        panFade.landingIndex =
            fadePoints(pan.points, e, e.tick, panValue, static_cast<int>(e.raw[1]) & 0x7F);
        panFade.active = true;
        panFade.startTick = e.tick;
        panFade.from = panValue;
        panFade.landTick = e.tick + fadeLength(e);
        panFade.target = static_cast<int>(e.raw[1]) & 0x7F;
        panValue = static_cast<int>(e.raw[1]) & 0x7F;
        // Both ends of the ramp carry the band: a fade and a wobble at once is a real combination, and
        // a band that vanished for the duration of a fade would be a lie about the audio.
        if (pan.points.size() >= 2) {
          markBand(pan.points[pan.points.size() - 2], panLfoDepth, panLfoArmed);
          markBand(pan.points.back(), panLfoDepth, panLfoArmed);
        }
        havePan = true;
        break;
      case 0xBC:  // PanLfo: rate and shape. ARMING is 0xBC alone - the Player sets its panLfo flag
        panLfoArmed = true;  // here and nowhere else, so a depth arriving on its own wobbles nothing.
        panLfoAny = true;
        panLfoTransitions.push_back({e.tick, true, panLfoDepth});
        break;
      case 0xBD:  // PanLfoDepth: the width of the excursion, which only matters once 0xBC has armed it
        panLfoDepth = static_cast<int>(e.operand) & 0x7F;
        panLfoAny = true;
        if (panLfoArmed) panLfoTransitions.push_back({e.tick, true, panLfoDepth});
        break;
      case 0xBE:  // PanLfoOff
        panLfoArmed = false;
        panLfoAny = true;
        if (!panLfoTransitions.empty()) panLfoTransitions.push_back({e.tick, false, panLfoDepth});
        break;
      case 0xB5:  // VibratoDepth
        vibratoValue = static_cast<int>(e.operand) & 0x7F;
        addPoint(vibrato.points, e, e.tick, vibratoValue, vibratoValue);
        haveVibrato = true;
        break;
      case 0xDD:  // VibratoDepthFade
        fadePoints(vibrato.points, e, e.tick, vibratoValue, static_cast<int>(e.raw[1]) & 0x7F);
        vibratoValue = static_cast<int>(e.raw[1]) & 0x7F;
        haveVibrato = true;
        break;
      case 0xB9:  // TremoloDepth
        tremoloValue = static_cast<int>(e.operand) & 0x7F;
        addPoint(tremolo.points, e, e.tick, tremoloValue, tremoloValue);
        haveTremolo = true;
        break;
      case 0xDE:  // TremoloDepthFade
        fadePoints(tremolo.points, e, e.tick, tremoloValue, static_cast<int>(e.raw[1]) & 0x7F);
        tremoloValue = static_cast<int>(e.raw[1]) & 0x7F;
        haveTremolo = true;
        break;
      // THE REVERB / ECHO TAB IS A SWITCH (the user, 2026-10-19: "The Echo tab needs to be an ON/OFF (where
      // anything before the first EON/EOFF would be a faint off line like the other tabs). Reverb would also be
      // an ON/OFF as far as I understand since I don't believe the PS1 can change the send settings per
      // channel"). The canonical on/off events are 0xC2/0xC3 - the per-track send, which IS the S-DSP EON bit
      // in this model's vocabulary (akao_snes_v1.cpp emits them from the source's echo-on/off commands, and
      // docs/31 §31.2 records that a stock FF7 song carries one per track). So the lane is the same step shape
      // Slur and Legato draw, and the width of the OFF stretch before the first command is the view's faded
      // line - no invented points.
      // THE SUSTAIN PEDAL (the model's 0xFB SustainPedal; FFX driver 0x3C): a two-state step like the
      // echo switch above. Operand 1 = down, 0 = up; the view draws the OFF stretch before the first
      // command as the faded off line, so no invented points.
      case akseq::codec::akao::kSustainPedalOpcode: {
        const int pedal = e.operand != 0 ? 1 : 0;
        addPoint(sustain.points, e, e.tick, pedal, pedal);
        haveSustain = true;
        break;
      }
      case 0xC2:  // Per-track send ON / echo-on (EON set)
        addPoint(reverb.points, e, e.tick, 1, 1);
        haveReverb = true;
        break;
      case 0xC3:  // Per-track send OFF / echo-off (EON clear)
        addPoint(reverb.points, e, e.tick, 0, 0);
        haveReverb = true;
        break;
      // THE DEPTH EVENTS ARE NOT DRAWN ANY MORE. 0xEA/0xEB set the reverb depth - a per-track amount the user
      // is explicit is not a per-channel SEND they can change, and the tab is now the switch. The events still
      // mean the track TOUCHES the effect, so the tab exists even when the only events are depths; its lane is
      // then empty and the view draws the faded OFF line across the track (honest: no on/off command was ever
      // written, so nothing switches it on). The rack row keeps the depth events in `inUse` for the same reason.
      case 0xEA:
      case 0xEB:
        haveReverb = true;
        break;
      // THE ADSR COMMAND RAIL. Every event is one point at its operand's height; the typed nodes in
      // `effectNodes()` are what say WHICH envelope field it writes. A reset (0xB3) carries no operand and
      // is drawn at 0 with the reset kind; the packed 0xB0 carries decay rate in raw[0] and sustain level in
      // raw[1], and the rail shows the decay rate while the leaf node carries both.
      case 0xAD:  // Attack rate
      case 0xAE:  // Decay rate
      case 0xAF:  // Sustain level
      case 0xB1:  // Sustain rate
      case 0xB2:  // Release rate
      case 0xB7:  // Attack mode
      case 0xBB:  // Sustain mode
      case 0xBF:  // Release mode
        addPoint(adsr.points, e, e.tick, static_cast<int>(e.raw[0]) & 0x7F,
                 static_cast<int>(e.raw[0]));
        haveAdsr = true;
        break;
      case 0xB0:  // Decay rate + sustain level packed
        addPoint(adsr.points, e, e.tick, static_cast<int>(e.raw[0]) & 0x0F,
                 static_cast<int>(e.raw[0]));
        haveAdsr = true;
        break;
      case 0xB3:  // Reset ADSR: no operand
        addPoint(adsr.points, e, e.tick, 0, 0);
        haveAdsr = true;
        break;
      case 0xF2:  // ProgramChangeNoAttack (sample offset)
        addPoint(sampleOffset.points, e, e.tick, 1, 1);
        haveSampleOffset = true;
        break;
      case 0xA1:  // ProgramChange (normal attack)
        if (haveSampleOffset) {
          addPoint(sampleOffset.points, e, e.tick, 0, 0);
        }
        break;
      case 0xCC:  // SlurOn
        addPoint(slur.points, e, e.tick, 1, 1);
        haveSlur = true;
        break;
      case 0xCD:  // SlurOff
        addPoint(slur.points, e, e.tick, 0, 0);
        haveSlur = true;
        break;
      case 0xD0:  // LegatoOn
        addPoint(legato.points, e, e.tick, 1, 1);
        haveLegato = true;
        break;
      case 0xD1:  // LegatoOff
        addPoint(legato.points, e, e.tick, 0, 0);
        haveLegato = true;
        break;
      case 0xA4: {  // PitchSlide / PitchWheel
        // A new slide is itself an interruption of any slide still in flight: cut the old destination at this
        // tick before the new pair is appended (otherwise its landing tick could precede this start in the list).
        cutFadeAt(pitchFade, pitchWheel.points, e.tick);
        // THE OPERAND IS A DELTA, NOT A TARGET. docs/21 §17.1 traces the driver's own siren (`318`:
        // `+7 +5 -4`) and the register lands at +7.00, +12.00, +8.00 semitones, so each slide adds to the
        // offset already in force; a note-on clears it. Reading it as an absolute target drew every slide
        // after the first one wrong, and it is what left an NES import's following notes flat.
        const int target =
            pitchWheelValue + static_cast<int>(static_cast<std::int8_t>(e.raw[1]));
        pitchFade.landingIndex = fadePoints(pitchWheel.points, e, e.tick, pitchWheelValue, target);
        pitchFade.active = true;
        pitchFade.startTick = e.tick;
        pitchFade.from = pitchWheelValue;
        pitchFade.landTick = e.tick + fadeLength(e);
        pitchFade.target = target;
        pitchWheelValue = target;
        havePitchWheel = true;
        break;
      }
      // THE STANDING PITCH STATE, ON THE SAME PAGE (2026-10-21, docs/121 §6.4.1). 0xC0/0xC1 write the
      // persistent transpose register and 0xD8/0xD9 the persistent tuning one; the Pitch page's value is their
      // sum in semitones, on the same +/-12 scale as a slide. Each command is one HOLD point at its own tick -
      // the state applies from the next note on and stays until the next command - and a tick-0 anchor is
      // added after the walk when the first command is later. A note-on does NOT clear these registers, so no
      // note points belong on this lane; the slide lane's note-on reset is a different quantity.
      case 0xC0:  // Transpose: signed semitones, persistent
        standingTranspose = static_cast<int>(static_cast<std::int8_t>(e.raw[0]));
        standingPitchTransitions.push_back({e.tick, e.offset, standingPitchLaneValue()});
        break;
      case 0xC1:  // TransposeRel: adds to the transpose in force
        standingTranspose += static_cast<int>(static_cast<std::int8_t>(e.raw[0]));
        standingPitchTransitions.push_back({e.tick, e.offset, standingPitchLaneValue()});
        break;
      case 0xD8:  // Tuning: the raw playback-rate byte (0 = unity; the byte spans one octave)
        standingTuning = static_cast<int>(e.raw[0]);
        standingPitchTransitions.push_back({e.tick, e.offset, standingPitchLaneValue()});
        break;
      case 0xD9:  // TuningRel: a signed step on the raw byte in force
        standingTuning += static_cast<int>(static_cast<std::int8_t>(e.raw[0]));
        standingPitchTransitions.push_back({e.tick, e.offset, standingPitchLaneValue()});
        break;
      case 0xF8:  // AlternateVoiceOn (Sustaining)
        addPoint(sustaining.points, e, e.tick, 1, 1);
        haveSustaining = true;
        break;
      case 0xF9:  // AlternateVoiceOff (Sustaining off)
        addPoint(sustaining.points, e, e.tick, 0, 0);
        haveSustaining = true;
        break;
      case 0xF4:  // OverlayVoiceOn (Crossfade / Dual Voice)
        addPoint(crossfade.points, e, e.tick, 64, 64);
        haveCrossfade = true;
        break;
      case 0xF5:  // OverlayVoiceOff
        addPoint(crossfade.points, e, e.tick, 0, 0);
        haveCrossfade = true;
        break;
      case 0xF6:  // OverlayVolumeBalance
        crossfadeValue = static_cast<int>(e.raw[0]) & 0x7F;
        addPoint(crossfade.points, e, e.tick, crossfadeValue, crossfadeValue);
        haveCrossfade = true;
        break;
      case 0xF7: {  // OverlayVolumeBalanceFade
        const int target = static_cast<int>(e.raw[1]) & 0x7F;
        fadePoints(crossfade.points, e, e.tick, crossfadeValue, target);
        crossfadeValue = target;
        haveCrossfade = true;
        break;
      }
      // THE PLAYSTATION HARDWARE SWITCHES. Both are plain two-state commands, so the lane is the same
      // step shape Slur and Legato already draw - and both carry 0xCE/0xCF / 0xD2/0xD3 delay variants the
      // player deliberately does NOT act on (their toggle semantics are unestablished), so those are not
      // turned into lane points here: a point would claim a state change the audio does not perform.
      case 0xC6:  // PitchModOn
        addPoint(pitchMod.points, e, e.tick, 1, 1);
        havePitchMod = true;
        break;
      case 0xC7:  // PitchModOff
        addPoint(pitchMod.points, e, e.tick, 0, 0);
        havePitchMod = true;
        break;
      case 0xC4:  // NoiseOn
        addPoint(noise.points, e, e.tick, 1, 1);
        haveNoise = true;
        break;
      case 0xC5:  // NoiseOff
        addPoint(noise.points, e, e.tick, 0, 0);
        haveNoise = true;
        break;
      case 0xAC:
        // NoiseClock: the generator's RATE, chip-wide. It is not a switch state, so it writes no point -
        // but a track that sets one is using noise, and the tab must be there to say so. A lane with no
        // points draws the faded OFF line for the whole track, which is exactly the truth here: the
        // clock alone leaves the generator silent because no voice was switched to it.
        haveNoise = true;
        break;
      default:
        // A NOTE CLEARS THE SLIDE OFFSET — the driver does, and the player matches — so the wheel's
        // accumulated value restarts at the note it belongs to. Only a non-zero value needs a point: a
        // reset from 0 to 0 says nothing.
        if (e.category == Category::Note && pitchWheelValue != 0) {
          // Cut the in-flight slide BEFORE appending the reset point: the cut lands on this note's tick with the
          // value the lane was inside, exactly like the typed CUT glyph, and the reset then drops it to 0 here.
          cutFadeAt(pitchFade, pitchWheel.points, e.tick);
          addPoint(pitchWheel.points, e, e.tick, 0, 0);
          pitchWheelValue = 0;
          havePitchWheel = true;
        }
        break;
    }
  }

  // Volume is the combined level and already has its own model, so it is not computed twice.
  const auto volumePoints = volumeLane(sequence, track);
  if (volumePoints.size() > 1) {  // more than the starting state means the track actually touches it
    EffectLane volume;
    volume.kind = EffectKind::Volume;
    for (const auto& point : volumePoints) {
      // volume x expression, in 0..127, which is what the player multiplies.
      EffectPoint combinedPoint;
      combinedPoint.tick = point.tick;
      combinedPoint.value = (point.volume * point.expression) / 127;
      // A combined point owns TWO operands, so it carries both events and both raw values. Editing it
      // has to write both back or the lane and the audio stop agreeing - which is the whole failure this
      // project keeps finding: two views of one number drifting apart.
      combinedPoint.offset = point.volumeOffset;
      combinedPoint.rawValue = point.volume;
      combinedPoint.combined = true;
      combinedPoint.secondaryRaw = point.expression;
      combinedPoint.secondaryOffset = point.expressionOffset;
      combinedPoint.fadeStart = point.fadeStart;
      combinedPoint.fadeEnd = point.fadeEnd;
      volume.points.push_back(combinedPoint);
    }
    lanes.push_back(std::move(volume));
  }

  // THE VELOCITY LANE. One point per NOTE, because that is the whole granularity of the extension: a
  // note either has a velocity or it does not. Only reported when a caller supplied a table - a front end
  // with no velocity support must not be shown a lane of fictional values.
  if (velocities != nullptr) {
    EffectLane velocity;
    velocity.kind = EffectKind::Velocity;
    for (const Event& e : sequence.tracks[track].events) {
      if (e.category != Category::Note) continue;
      EffectPoint point;
      point.tick = e.tick;
      point.value = velocities->get(track, e.offset);
      point.rawValue = point.value;
      point.offset = e.offset;
      velocity.points.push_back(point);
    }
    if (!velocity.points.empty()) lanes.push_back(std::move(velocity));
  }

  // THE PAN LFO WITH NO PAN COMMANDS (2026-10-20). A track whose only pan-related events are 0xBC/0xBD/0xBE
  // used to get a (blank) "Pan LFO" tab to show the band on. That tab is gone, so the merged Pan tab has to
  // carry the band: build a synthetic lane at the driver's centre from the transitions recorded in the walk.
  // A track that DID write 0xAA/0xAB keeps exactly the points it always had.
  if (!havePan && panLfoAny) {
    EffectPoint start;
    start.tick = 0;
    start.value = 64;
    start.rawValue = 64;
    start.offset = 0xFFFFFFFFu;
    markBand(start, 0, false);
    pan.points.push_back(start);
    for (const PanLfoTransition& transition : panLfoTransitions) {
      EffectPoint point;
      point.tick = transition.tick;
      point.value = 64;
      point.rawValue = 64;
      point.offset = 0xFFFFFFFFu;
      markBand(point, transition.depth, transition.armed);
      // Same tick: the later event is the state in force at that tick (a song writes 0xBD then 0xBC, the
      // converted order, both at tick 0), so it replaces the earlier reading instead of stacking two points a
      // user would read as two pan positions.
      if (pan.points.back().tick == point.tick) {
        pan.points.back() = point;
      } else {
        pan.points.push_back(point);
      }
    }
    havePan = true;
  }

  // THE STANDING PITCH STATE WITH NO GESTURE (2026-10-21, docs/121 §6.4.1). A track whose only pitch content
  // is 0xC0/0xC1/0xD8/0xD9 (the NDS import's shape) has no 0xA4 slide and no 0xDA portamento, so the Pitch
  // Wheel lane would be missing and the tab would read "no values" while its typed nodes exist. Build the lane
  // from the transitions the walk recorded - one HOLD point per state command at its tick, at the accumulated
  // pitch offset - and only when NO gesture lane exists: a track that did write a slide keeps exactly the
  // points it always had.
  if (!havePitchWheel && !standingPitchTransitions.empty()) {
    if (standingPitchTransitions.front().tick > 0) {
      // The driver's default before the first command: no transpose, tuning unity (raw 0). There is no event
      // behind this point, so it owns no operand - the same convention the pan-LFO-only Pan lane uses.
      EffectPoint anchor;
      anchor.tick = 0;
      anchor.value = 0;
      anchor.rawValue = 0;
      anchor.offset = 0xFFFFFFFFu;
      pitchWheel.points.push_back(anchor);
    }
    for (const StandingPitchTransition& transition : standingPitchTransitions) {
      EffectPoint point;
      point.tick = transition.tick;
      point.value = transition.value;
      point.rawValue = transition.value;
      point.offset = transition.offset;
      // Same tick: the later command is the state in force at that tick (the NDS importer can write a 0xC0 and
      // its 0xD8 residual together, both live from the same frame), so it replaces the earlier reading instead
      // of stacking two points a user would read as two pitch positions. The pan-LFO-only lane follows the same
      // rule for the same reason.
      if (!pitchWheel.points.empty() && pitchWheel.points.back().tick == point.tick) {
        pitchWheel.points.back() = point;
      } else {
        pitchWheel.points.push_back(point);
      }
    }
    havePitchWheel = true;
  }

  if (havePan) lanes.push_back(std::move(pan));
  if (haveVibrato) lanes.push_back(std::move(vibrato));
  if (haveTremolo) lanes.push_back(std::move(tremolo));
  if (haveReverb) lanes.push_back(std::move(reverb));
  if (haveAdsr) lanes.push_back(std::move(adsr));
  if (haveSampleOffset) lanes.push_back(std::move(sampleOffset));
  if (haveSlur) lanes.push_back(std::move(slur));
  if (haveLegato) lanes.push_back(std::move(legato));
  if (havePitchWheel) lanes.push_back(std::move(pitchWheel));
  if (haveSustaining) lanes.push_back(std::move(sustaining));
  if (haveCrossfade) lanes.push_back(std::move(crossfade));
  if (havePitchMod) lanes.push_back(std::move(pitchMod));
  if (haveNoise) lanes.push_back(std::move(noise));
  if (haveSustain) lanes.push_back(std::move(sustain));

  for (auto& lane : lanes) {
    std::stable_sort(lane.points.begin(), lane.points.end(),
                     [](const EffectPoint& a, const EffectPoint& b) { return a.tick < b.tick; });
    lane.banded = std::any_of(lane.points.begin(), lane.points.end(),
                              [](const EffectPoint& p) { return p.banded; });
  }
  return lanes;
}

// ---------------------------------------------------------------------------
// Velocity, applied to playback
// ---------------------------------------------------------------------------

Sequence expandVelocityForPlayback(const Sequence& sequence, const NoteVelocities& velocities) {
  if (velocities.empty()) return sequence;

  Sequence expanded = sequence;
  std::uint32_t syntheticOffset = 0x00100000u;  // past anything the sequence's own offsets can be
  for (std::size_t t = 0; t < expanded.tracks.size(); ++t) {
    const auto track = static_cast<std::uint8_t>(t);
    if (!velocities.hasAny(track)) continue;
    Track& target = expanded.tracks[t];
    std::vector<Event> appended;
    int songVolume = NoteVelocities::kDefault;
    int songExpression = NoteVelocities::kDefault;
    for (const Event& e : target.events) {
      // The song's OWN state, tracked separately from anything appended: feeding the appended events back
      // into this sum would compound - the second note would be scaled by the first note's velocity as
      // well as its own, and a note left at the default would never get its level back.
      if (e.opcode == 0xA3) {
        songVolume = static_cast<int>(e.operand) & 0x7F;
        continue;
      }
      if (e.opcode == 0xA8) {
        songExpression = static_cast<int>(e.operand) & 0x7F;
        continue;
      }
      if (e.opcode == 0xA9) {  // ExpressionFade: raw[0] is the length, raw[1] the target
        songExpression = static_cast<int>(e.raw[1]) & 0x7F;
        continue;
      }
      if (e.category != Category::Note) continue;

      // TWO EVENTS PER NOTE, and the SECOND one is why.
      //
      // The Player's Volume cue carries the volume the WALK is in at that point, and an appended event is
      // walked after every original one - so an appended 0xA8 alone would be multiplied by the volume in
      // force at the END of the track, not at the note. A track that fades to silence (which is how every
      // FF7 song ends) would then render its velocity-edited notes SILENT.
      //
      // So the pair restates both operands at the note's own tick, from the song's own state there:
      //   gain = songVolume/127 x (songExpression x velocity / 127)/127
      //        = the note's own level x velocity/127
      // which is exactly "apply the velocity to the gain and change nothing else".
      const int velocity = velocities.get(track, e.offset);
      const int expression =
          std::clamp((songExpression * velocity + 63) / 127, 0, NoteVelocities::kMax);

      Event volume;
      volume.offset = syntheticOffset++;
      volume.opcode = 0xA3;
      volume.operandBytes = 1;
      volume.raw[0] = static_cast<std::uint8_t>(songVolume);
      volume.category = Category::Control;
      volume.mnemonic = "Volume";
      volume.tick = e.tick;  // a control event carries no timing of its own
      volume.operand = songVolume;
      appended.push_back(volume);

      Event expr = volume;
      expr.offset = syntheticOffset++;
      expr.opcode = 0xA8;
      expr.raw[0] = static_cast<std::uint8_t>(expression);
      expr.mnemonic = "Expression";
      expr.operand = expression;
      appended.push_back(expr);
    }
    // APPENDED, so no existing byte offset moves: loop points and branch targets are byte offsets, and
    // the edit primitives that insert bytes do not maintain them. See the header.
    target.events.insert(target.events.end(), appended.begin(), appended.end());
  }
  return expanded;
}

// ---------------------------------------------------------------------------
// The effect rack
// ---------------------------------------------------------------------------

std::vector<EffectRackEntry> effectRack(const Sequence& sequence, std::uint8_t track,
                                        const NoteVelocities* velocities) {
  // One row per effect, always, so the rack can ADD one as well as switch one off. A rack that listed
  // only what a track already used could never be the place a user reaches to add an effect.
  const EffectKind kinds[] = {EffectKind::Volume,       EffectKind::Pan,
                              EffectKind::VibratoDepth, EffectKind::TremoloDepth,
                              EffectKind::ReverbDepth,  EffectKind::Adsr,
                              EffectKind::Velocity,     EffectKind::SampleOffset,
                              EffectKind::Slur,         EffectKind::Legato,
                              EffectKind::PitchWheel,   EffectKind::Sustaining,
                              EffectKind::Crossfade,    EffectKind::PitchMod,
                              EffectKind::Noise,        EffectKind::Sustain};

  bool panSeen = false;
  bool vibratoOn = false;
  bool vibratoSeen = false;
  bool tremoloOn = false;
  bool tremoloSeen = false;
  bool reverbOn = false;
  bool reverbSeen = false;
  bool panLfoOn = false;
  bool panLfoSeen = false;
  bool adsrSeen = false;
  bool volumeUsed = false;
  bool sampleOffsetSeen = false;
  bool sampleOffsetOn = false;
  bool slurSeen = false;
  bool slurOn = false;
  bool legatoSeen = false;
  bool legatoOn = false;
  bool pitchWheelSeen = false;
  bool pitchWheelOn = false;
  bool sustainingSeen = false;
  bool sustainingOn = false;
  bool crossfadeSeen = false;
  bool crossfadeOn = false;
  bool pitchModSeen = false;
  bool pitchModOn = false;
  bool noiseSeen = false;
  bool noiseOn = false;
  bool sustainSeen = false;
  bool sustainOn = false;
  if (track < sequence.tracks.size()) {
    for (const Event& e : sequence.tracks[track].events) {
      switch (e.opcode) {
        case 0xAA:
        case 0xAB:
          panSeen = true;
          break;
        case 0xB4:
          vibratoOn = true;
          vibratoSeen = true;
          break;
        case 0xB5:
        case 0xDD:
          vibratoSeen = true;
          break;
        case 0xB6:
          vibratoOn = false;
          vibratoSeen = true;
          break;
        case 0xB8:
          tremoloOn = true;
          tremoloSeen = true;
          break;
        case 0xB9:
        case 0xDE:
          tremoloSeen = true;
          break;
        case 0xBA:
          tremoloOn = false;
          tremoloSeen = true;
          break;
        case akseq::codec::akao::kSustainPedalOpcode:
          sustainSeen = true;
          sustainOn = e.operand != 0;
          break;
        case 0xC2:
          reverbOn = true;
          reverbSeen = true;
          break;
        case 0xEA:
        case 0xEB:
          reverbSeen = true;
          break;
        case 0xC3:
          reverbOn = false;
          reverbSeen = true;
          break;
        case 0xBC:
          panLfoOn = true;
          panLfoSeen = true;
          break;
        case 0xBD:
          // Arming is 0xBC alone. A song that sets a DEPTH and never a rate/shape does not wobble in
          // the Player, and a band here would be drawing a wobble the audio does not have.
          panLfoSeen = true;
          break;
        case 0xBE:
          panLfoOn = false;
          panLfoSeen = true;
          break;
        // THE SEQUENCE'S OWN ENVELOPE EDITS. Any one of them means this track shapes its own envelope, so
        // the ADSR tab exists; a reset counts because "put the articulation's envelope back" is a change the
        // user should be able to see and reach.
        case 0xAD:
        case 0xAE:
        case 0xAF:
        case 0xB0:
        case 0xB1:
        case 0xB2:
        case 0xB3:
        case 0xB7:
        case 0xBB:
        case 0xBF:
          adsrSeen = true;
          break;
        case 0xF2:
          sampleOffsetSeen = true;
          sampleOffsetOn = true;
          break;
        case 0xA1:
          sampleOffsetOn = false;
          break;
        case 0xCC:
          slurOn = true;
          slurSeen = true;
          break;
        case 0xCD:
          slurOn = false;
          slurSeen = true;
          break;
        case 0xD0:
          legatoOn = true;
          legatoSeen = true;
          break;
        case 0xD1:
          legatoOn = false;
          legatoSeen = true;
          break;
        case 0xA4:
          pitchWheelSeen = true;
          pitchWheelOn = true;
          break;
        case 0xDA:
          pitchWheelSeen = true;
          pitchWheelOn = true;
          break;
        case 0xDB:
          pitchWheelOn = false;
          break;
        // THE STANDING PITCH STATE IS PITCH CONTENT TOO (2026-10-21, docs/121 §6.4.1). 0xC0/0xC1 write the
        // persistent transpose register and 0xD8/0xD9 the persistent tuning one. A track whose ONLY pitch
        // content is these - the NDS import's shape (SSEQ 0xC3/0xC4 become 0xC0 + 0xD8) - has no 0xA4 slide
        // and no 0xDA portamento, so before this the rack offered no Pitch tab at all and the four typed
        // nodes could not be reached. `on` is left to the gestures: `isSwitchEffect` excludes the Pitch page,
        // so there is no switch state for a standing register to report.
        case 0xC0:
        case 0xC1:
        case 0xD8:
        case 0xD9:
          pitchWheelSeen = true;
          break;
        case 0xF8:
          sustainingOn = true;
          sustainingSeen = true;
          break;
        case 0xF9:
          sustainingOn = false;
          sustainingSeen = true;
          break;
        case 0xF4:
          crossfadeOn = true;
          crossfadeSeen = true;
          break;
        case 0xF5:
          crossfadeOn = false;
          crossfadeSeen = true;
          break;
        case 0xF6:
        case 0xF7:
          crossfadeSeen = true;
          break;
        // THE PLAYSTATION HARDWARE SWITCHES. `inUse` is "the track touches it at all", so an OFF event
        // alone creates a tab: a track that switched noise off has shown an opinion about noise, and a tab
        // that only appeared while the effect was on would vanish under the playhead. `on` is the END
        // state, the same two-question split every other row uses.
        case 0xC6:
          pitchModOn = true;
          pitchModSeen = true;
          break;
        case 0xC7:
          pitchModOn = false;
          pitchModSeen = true;
          break;
        case 0xC4:
          noiseOn = true;
          noiseSeen = true;
          break;
        case 0xC5:
          noiseOn = false;
          noiseSeen = true;
          break;
        case 0xAC:
          // NoiseClock is not a switch, but a track that writes it is using the noise generator, and its
          // rate is exactly what makes the effect audible. Counting it as "in use" is what gives an
          // imported sound effect a Noise tab even if its own on command is elsewhere in the stream.
          noiseSeen = true;
          break;
        default:
          break;
      }
    }
    // Volume only counts as in use when the track actually changes it: every song has an implicit level
    // of 127 x 127, and a rack row claiming the track "uses volume" when it never touches it would be
    // noise.
    volumeUsed = volumeLane(sequence, track).size() > 1;
  }

  const bool velocityUsed = velocities != nullptr && velocities->hasAny(track);

  std::vector<EffectRackEntry> rows;
  for (const EffectKind kind : kinds) {
    EffectRackEntry row;
    row.kind = kind;
    switch (kind) {
      case EffectKind::Volume:
        row.inUse = volumeUsed;
        row.on = volumeUsed;
        break;
      case EffectKind::Pan:
        // THE PAN LFO IS PART OF THE PAN TAB (the user, 2026-10-20: "we can amalgamate it into the Pan
        // tab"). A track that writes a pan position OR arms the pan LFO is using the pan parameter, so one
        // tab covers both; there is no second "Pan LFO" tab that could show a blank page.
        row.inUse = panSeen || panLfoSeen;
        row.on = panSeen || panLfoOn;
        break;
      case EffectKind::VibratoDepth:
        row.inUse = vibratoSeen;
        row.on = vibratoOn;
        break;
      case EffectKind::TremoloDepth:
        row.inUse = tremoloSeen;
        row.on = tremoloOn;
        break;
      case EffectKind::ReverbDepth:
        row.inUse = reverbSeen;
        row.on = reverbOn;
        break;
      case EffectKind::Adsr:
        row.inUse = adsrSeen;
        row.on = adsrSeen;
        break;
      case EffectKind::Velocity:
        row.inUse = velocityUsed;
        row.on = velocityUsed;
        break;
      case EffectKind::SampleOffset:
        row.inUse = sampleOffsetSeen;
        row.on = sampleOffsetOn;
        break;
      case EffectKind::Slur:
        row.inUse = slurSeen;
        row.on = slurOn;
        break;
      case EffectKind::Legato:
        row.inUse = legatoSeen;
        row.on = legatoOn;
        break;
      case EffectKind::PitchWheel:
        row.inUse = pitchWheelSeen;
        row.on = pitchWheelOn;
        break;
      case EffectKind::Sustaining:
        row.inUse = sustainingSeen;
        row.on = sustainingOn;
        break;
      case EffectKind::Crossfade:
        row.inUse = crossfadeSeen;
        row.on = crossfadeOn;
        break;
      case EffectKind::PitchMod:
        row.inUse = pitchModSeen;
        row.on = pitchModOn;
        break;
      case EffectKind::Noise:
        row.inUse = noiseSeen;
        row.on = noiseOn;
        break;
      case EffectKind::Sustain:
        row.inUse = sustainSeen;
        row.on = sustainOn;
        break;
      case EffectKind::Count:
        break;
    }
    rows.push_back(row);
  }
  return rows;
}

std::uint8_t programInForce(const Sequence& sequence, std::uint8_t track, std::int32_t tick) {
  std::uint8_t program = 0;
  if (track >= sequence.tracks.size()) return program;
  // The events are walked WHOLE rather than stopped at the first one past `tick`: a control event
  // inserted later by an edit is appended and carries a tick that may not be in file order, and this
  // answers a question about the model rather than about the byte layout.
  for (const Event& e : sequence.tracks[track].events) {
    if (e.tick > tick) continue;
    if (e.opcode == 0xA1 || e.opcode == 0xF2) {
      // One operand, and a byte by the format: `operand` is the sign-extended copy of it.
      program = static_cast<std::uint8_t>(e.operand);
    } else if (e.opcode == 0xF4) {
      // OverlayVoiceOn: the PRIMARY voice's program is the one the track then plays with.
      program = e.raw[0];
    }
  }
  return program;
}

std::vector<EffectEvent> effectOnEvents(EffectKind kind, int program) {
  std::vector<EffectEvent> events;
  switch (kind) {
    case EffectKind::ReverbDepth:
      // 0xC2 switches the effect on at whatever depth is in force; 0xEA gives it one when the track has
      // never set one. Both, in this order, so "add reverb" is audible immediately.
      events.push_back(EffectEvent{0xC2, {0, 0, 0}, 0, "ReverbOn"});
      events.push_back(EffectEvent{0xEA, {0x00, 0x20, 0}, 2, "ReverbDepth"});
      break;
    case EffectKind::Pan:
      events.push_back(EffectEvent{0xAA, {64, 0, 0}, 1, "Pan"});
      break;
    case EffectKind::Volume:
      events.push_back(EffectEvent{0xA3, {100, 0, 0}, 1, "Volume"});
      events.push_back(EffectEvent{0xA8, {127, 0, 0}, 1, "Expression"});
      break;
    case EffectKind::VibratoDepth:
    case EffectKind::TremoloDepth:
      // 0xB4/0xB8 carry THREE operands (delay, rate, shape). Inserting a three-operand control event is
      // supported, but the operands are a musical choice this rack has no business inventing, and the
      // modulation modal is where those live. Empty rather than a guess.
      break;
    case EffectKind::Velocity:
      // Velocity is not an event, so there is nothing to insert: its "add" is a drag in its lane.
      break;
    case EffectKind::Adsr:
      // The envelope fields are absolute and several (attack, decay, sustain, release, three modes): there
      // is no single "switch the ADSR on" event to insert, and inventing a whole envelope here would be a
      // musical choice this rack has no business making. Empty rather than a guess.
      break;
    case EffectKind::SampleOffset:
      // 0xF2 IS a program change, so its single operand names the articulation. `program` is what the
      // track already has in force, and re-asserting THAT is the whole point: with a literal 0 this
      // insert would switch the track to articulation 0 and read as "the instrument changed" rather
      // than "the same instrument, without its attack".
      //
      // A caller that did not look the program up gets NOTHING. Emitting 0xF2 0 instead would be a
      // different edit than the one requested, and it is audibly different - which is the same reason
      // VibratoDepth below yields no events rather than invented operands.
      if (program >= 0) {
        events.push_back(
            EffectEvent{0xF2, {static_cast<std::uint8_t>(program), 0, 0}, 1, "ProgramChangeNoAttack"});
      }
      break;
    case EffectKind::Slur:
      events.push_back(EffectEvent{0xCC, {0, 0, 0}, 0, "SlurOn"});
      break;
    case EffectKind::Legato:
      events.push_back(EffectEvent{0xD0, {0, 0, 0}, 0, "LegatoOn"});
      break;
    case EffectKind::PitchWheel:
      events.push_back(EffectEvent{0xDA, {1, 0, 0}, 1, "PortamentoOn"});
      break;
    case EffectKind::Sustaining:
      events.push_back(EffectEvent{0xF8, {0, 0, 0}, 0, "AlternateVoiceOn"});
      break;
    case EffectKind::Crossfade: {
      const std::uint8_t p1 = static_cast<std::uint8_t>(program >= 0 ? program : 0);
      const std::uint8_t p2 = static_cast<std::uint8_t>((program >= 0 ? program : 0) + 1);
      events.push_back(EffectEvent{0xF4, {p1, p2, 0}, 2, "OverlayVoiceOn"});
      break;
    }
    case EffectKind::PitchMod:
      // 0xC6 is a bare byte: the SPU sets PMON for the TRACK's voice and the voice BELOW it modulates it.
      // Which voice that is has already been decided by allocation, so there is no operand to invent here
      // - and no operand in the format either.
      events.push_back(EffectEvent{0xC6, {0, 0, 0}, 0, "PitchModOn"});
      break;
    case EffectKind::Sustain:
      // The pedal needs only the byte: 1 = down. It is the model's own 0xFB event, so the FFX writer
      // maps it back to the driver's 0x3C and a MIDI CC64 lane can feed the same event.
      events.push_back(EffectEvent{akseq::codec::akao::kSustainPedalOpcode, {1, 0, 0}, 1, "SustainPedal"});
      break;
    case EffectKind::Noise:
      // BOTH, for the reason reverb's on-event carries a depth: the switch alone can be inaudible. NON
      // routes the chip's generator into the voice, but the generator's rate is 0xAC's operand, and the
      // power-on clock (0) steps the LFSR 1.35 times a second - which reads as silence (docs/11 13.10.3).
      // 50 is a clock the project's own noise measurement rendered audibly, and it is written as a plain
      // value rather than a derived one because the driver's own field is 6-bit and any of these rates
      // is a musical choice.
      events.push_back(EffectEvent{0xC4, {0, 0, 0}, 0, "NoiseOn"});
      events.push_back(EffectEvent{0xAC, {50, 0, 0}, 1, "NoiseClock"});
      break;
    case EffectKind::Count:
      break;
  }
  return events;
}

std::vector<EffectEvent> effectOffEvents(EffectKind kind, int program) {
  std::vector<EffectEvent> events;
  switch (kind) {
    case EffectKind::ReverbDepth:
      events.push_back(EffectEvent{0xC3, {0, 0, 0}, 0, "ReverbOff"});
      break;
    case EffectKind::VibratoDepth:
      events.push_back(EffectEvent{0xB6, {0, 0, 0}, 0, "VibratoOff"});
      break;
    case EffectKind::TremoloDepth:
      events.push_back(EffectEvent{0xBA, {0, 0, 0}, 0, "TremoloOff"});
      break;
    case EffectKind::SampleOffset:
      // The way back: the same articulation, WITH its attack. Same operand rule, and the same refusal
      // when the caller did not say which articulation the track is on.
      if (program >= 0) {
        events.push_back(EffectEvent{0xA1, {static_cast<std::uint8_t>(program), 0, 0}, 1, "ProgramChange"});
      }
      break;
    case EffectKind::Slur:
      events.push_back(EffectEvent{0xCD, {0, 0, 0}, 0, "SlurOff"});
      break;
    case EffectKind::Legato:
      events.push_back(EffectEvent{0xD1, {0, 0, 0}, 0, "LegatoOff"});
      break;
    case EffectKind::PitchWheel:
      events.push_back(EffectEvent{0xDB, {0, 0, 0}, 0, "PortamentoOff"});
      break;
    case EffectKind::Sustaining:
      events.push_back(EffectEvent{0xF9, {0, 0, 0}, 0, "AlternateVoiceOff"});
      break;
    case EffectKind::Crossfade:
      events.push_back(EffectEvent{0xF5, {0, 0, 0}, 0, "OverlayVoiceOff"});
      break;
    case EffectKind::PitchMod:
      events.push_back(EffectEvent{0xC7, {0, 0, 0}, 0, "PitchModOff"});
      break;
    case EffectKind::Sustain:
      events.push_back(EffectEvent{akseq::codec::akao::kSustainPedalOpcode, {0, 0, 0}, 1, "SustainPedal"});
      break;
    case EffectKind::Noise:
      // The clock register is left alone: it is chip-wide and switching one voice out of noise has no
      // business changing the rate every other noise voice is running at.
      events.push_back(EffectEvent{0xC5, {0, 0, 0}, 0, "NoiseOff"});
      break;
    case EffectKind::Volume:
    case EffectKind::Pan:
    case EffectKind::Adsr:
    case EffectKind::Velocity:
      // An absolute level or envelope parameter has no off event; switching it off would mean deleting the
      // automation, which is a different edit from "stop the effect here". Empty rather than pretending.
      break;
    case EffectKind::Count:
      break;
  }
  return events;
}

}  // namespace akseq::edit
