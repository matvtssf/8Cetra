#include "akseq/edit/effect_lanes.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <string_view>
#include <utility>

#include "akseq/edit/volume_lane.h"
#include "akseq/codec/snes/mmx2_to_akao.h"  // mmx2VolumeScalarFor: the driver's own volume curve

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
      // The name says what it is rather than how it sounds: there is no AKAO effect here to name. The tab used
      // to read "Velocity (Materia)" after the application's pre-2026-10-06 name; the owner's ruling of
      // 2026-11-11 removed it — "if I have to ask what it is then a general user would have more of an issue
      // with it". A tab name must not need its own explanation: the extension is the editor's, the tab says
      // what the user edits.
      return "Velocity";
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
    // THE TRACKER FILTER (docs/221). Impulse Tracker's resonant low-pass is commanded by the module's
    // pattern Zxx/SFx bytes and by each instrument's IFC/IFR; the two lanes are separate because they are
    // separate parameters with separate ranges. The words are the tracker's own - a Cutoff tab and a
    // Resonance tab - so the tab strip says what the module says.
    case EffectKind::Cutoff:
      return "Cutoff";
    case EffectKind::Resonance:
      return "Resonance";
    case EffectKind::LfoRate:
      return "LFO Rate";
    case EffectKind::Portamento:
      return "Portamento";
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
// THE N-SPC DIALECT (docs/132 §2.3 / §2.6) — the driver-aware derivation
// ---------------------------------------------------------------------------
//
// WHY THIS IS A SEPARATE WALK AND NOT A SECOND TABLE. `effectLanes`' AKAO walk switches on `Event::opcode`
// because an AKAO document's opcode IS the AKAO opcode. An N-SPC document's opcode is the SNAPSHOT's own
// status/vcmd byte (docs/132 §4), so the same switch reads it as a different machine's language: N-SPC `$F4`
// (tuning) is FF7 `$F4` OverlayVoiceOn, which is where the bogus "Crossfade" tab came from; `$C8/$C9`
// (tie/rest) look like FF7 loop markers; and the N-SPC volume commands `$E5/$E6/$ED/$EE` match no FF7 volume
// opcode at all, which is why ActRaiser's sound effects had no Volume tab. The fix is to derive from the
// dialect the document's bytes are actually written in - the user's question "Are the opcodes wrong?" has
// the answer "the opcodes are right, the READER was FF7-only".
//
// THE DECODER HAS ALREADY NAMED EACH EVENT. `ninspc_spc.cpp` sets `Event::mnemonic` per PROFILE: "$E7 Tempo"
// on Standard is "$E2 Tempo" on Earlier, "$ED Volume" is "$E7 Volume", and so on. So the walk below is keyed
// on the mnemonic (dialect-independent) and the operands are the source bytes kept in `Event::raw`. That is
// why no profile has to be threaded through the API: the document carries its own decoded dialect.
//
// THE VALUES ARE THE ONES THE PLAYER IS HANDED. Where the bridge (`ninspc_to_akao.cpp`) converts a command
// before the Player sees it, this walk applies the SAME law, because "a lane is honest only when the value it
// draws is a value the audio uses":
//   * volume: the bridge folds master x track into ONE model volume, `(master*track + 0x100) >> 9`
//     (`Build::emitVolume`); the lane uses that product. A master-volume FADE is stepped to its target by the
//     bridge, a track-volume FADE is a real ramp (`0xA9`); the lane follows each.
//   * pan: the bridge's `panValueFor` read of the driver's 21-entry balance table; the table is byte-identical
//     in both dialects (VGMTrans `kPanTableStandard` == `kPanTableEarlier`) and is not carried on the
//     `Sequence`, so the canonical copy from docs/132 §2.3 is the only one a document read can use.
//   * echo: the per-track send is the track's bit of the `$F5`/`$EF` EON mask, exactly as the bridge emits
//     its per-track `0xC2`/`0xC3` from that bit. `$F6`/`$F0` switches every track off.
//   * pitch: `$F9`/`$DD` and `$F1-$F3`/`$EB/$EC` are emitted by the bridge as the model's additive `0xA4`
//     ramp (length, delta semitones; a note-on clears the accumulated offset). The lane mirrors the Player's
//     own law for that event: the ramp starts at the offset in force, lands `delta` away, is CUT by a note or
//     a later slide, and a note resets it to 0. The SOURCE operand's absolute-target reading is not
//     established (docs/132 §5.4 only fixes the operand ORDER), so the lane deliberately follows playback
//     rather than inventing a pitch; reported as an open item with nspc-convert.
//
// WHAT IS NOT OFFERED. The FF7-only kinds (Crossfade, Sustaining, SampleOffset, Slur, Legato, Noise, Sustain)
// can never appear for an N-SPC document, and neither can the AKAO Volume/ADSR command rails, because the
// snapshot has no such commands: an N-SPC instrument's envelope lives in the bank, not in the stream.
//
// THE VELOCITY LANE IS NOT REPORTED for this driver: it is the editor's per-note velocity extension whose
// playback expansion writes AKAO `0xA3`/`0xA8` events, which cannot go into a source-byte document without
// changing what the N-SPC writer re-emits. Offering a tab that edits a side table no N-SPC render path
// applies would be the fiction this model warns against.

namespace {

using akseq::codec::akao::SourceDriver;
using akseq::codec::akao::VoiceKind;

// The canonical pan table (docs/132 §2.3), byte-identical to VGMTrans's `kPanTableStandard` and
// `kPanTableEarlier`. The importer prefers the driver's own copy read out of the snapshot; the `Sequence`
// does not carry that table, so a lane read on the DOCUMENT has only this one - which the corpus measured
// identical on every fixture.
constexpr std::array<std::uint8_t, 21> kNinSpcPanTable = {
    0x00, 0x01, 0x03, 0x07, 0x0D, 0x15, 0x1E, 0x29, 0x34, 0x42, 0x51,
    0x5E, 0x67, 0x6E, 0x73, 0x77, 0x7A, 0x7C, 0x7D, 0x7E, 0x7F};

// The bridge starts a track at full master and full track volume (its `Build` does), so a track whose stream
// never writes a volume is at the top of the range, not silent - the same statement the AKAO volume lane's
// 127 start makes.
constexpr int kNinSpcFullVolume = 0xFF;

// The bridge's volume law (`ninspc_to_akao.cpp: Build::emitVolume`): master x track, halved into the model's
// 0..127 cell the way VGMTrans halves each byte, rounded so a full-scale pair lands at 127.
[[nodiscard]] int ninSpcVolumeProduct(int master, int track) {
  return std::clamp((master * track + 0x100) >> 9, 0, 127);
}

// The bridge's pan read (`ninspc_to_akao.cpp: panValueFor`, mirroring VGMTrans `getNinSnesVolumeBalance`):
// the table is symmetric, the L reading at the index and the R reading at its mirror, and bits 7/6 of the
// operand swap them. The model's pan unit is 0..127 with 64 the centre.
[[nodiscard]] int ninSpcPanValue(std::uint8_t operand) {
  const bool reverseLeft = (operand & 0x80) != 0;
  const bool reverseRight = (operand & 0x40) != 0;
  constexpr int kMaxIndex = static_cast<int>(kNinSpcPanTable.size()) - 1;
  const int index = std::clamp<int>(operand & 0x1F, 0, kMaxIndex);
  int left = kNinSpcPanTable[static_cast<std::size_t>(index)];
  int right = kNinSpcPanTable[static_cast<std::size_t>(kMaxIndex - index)];
  if (reverseLeft != reverseRight) std::swap(left, right);
  const int sum = left + right;
  if (sum <= 0) return 64;
  return static_cast<int>(std::llround(127.0 * right / sum));
}

// AN IN-FLIGHT FADE, CUT BY THE NEXT COMMAND. The AKAO walk already had to learn this (docs/93 §4): an
// interrupted ramp is not a destination, it is cut at the interrupting tick with the value the audio had
// reached. Same rule here, for the bridge's volume/pan ramps and the pitch slides.
struct NinSpcFade {
  bool active = false;
  std::size_t landingIndex = 0;
  std::int32_t startTick = 0;
  std::int32_t landTick = 0;
  int from = 0;
  int target = 0;
};

void ninSpcCutFade(NinSpcFade& fade, std::vector<EffectPoint>& points, std::int32_t tick) {
  if (!fade.active) return;
  if (tick >= fade.landTick) {
    fade.active = false;
    return;
  }
  // A command that arrives BEFORE the fade's own delayed start cancels it without any movement: the cut lands
  // at the start tick with the value it was going to leave from, not at a tick before the ramp exists.
  const std::int32_t cutTick = std::max(tick, fade.startTick);
  EffectPoint& landing = points[fade.landingIndex];
  const double fraction = fade.landTick > fade.startTick
                              ? std::clamp(static_cast<double>(cutTick - fade.startTick) /
                                               static_cast<double>(fade.landTick - fade.startTick),
                                           0.0, 1.0)
                              : 1.0;
  landing.tick = cutTick;
  landing.value = fade.from + static_cast<int>(std::lround((fade.target - fade.from) * fraction));
  landing.cut = true;
  landing.fadeEnd = true;
  landing.offset = 0xFFFFFFFFu;
  landing.rawValue = landing.value;
  fade.active = false;
}

void ninSpcAddPoint(std::vector<EffectPoint>& points, const Event& e, std::int32_t tick, int value,
                    int raw, bool editable = true) {
  EffectPoint point;
  point.tick = tick;
  point.value = value;
  point.offset = editable ? e.offset : 0xFFFFFFFFu;
  point.rawValue = raw;
  points.push_back(point);
}

// A fade's two points: where it starts (the level in force) and where it lands. A length of 0 is drawn as an
// instant step - the N-SPC driver's own length is the written byte and no measured law gives 0 a special
// meaning, unlike AKAO's "0 means 256", so a zero-length ramp is not stretched into one.
//
// `startRaw` is the operand the START point owns: the ramp's LENGTH for a volume/pan fade (`$EE $DC ...`: length
// is operand 0) and the ramp's length for a pitch gesture too, where the delay is operand 0 and the length is
// operand 1, so the caller passes the right one.
void ninSpcFadePoints(std::vector<EffectPoint>& points, const Event& e, std::int32_t tick,
                      std::int32_t lengthTicks, int from, int target, int startRaw, NinSpcFade* fade,
                      bool editable = true) {
  if (lengthTicks <= 0) {
    ninSpcAddPoint(points, e, tick, target, target, editable);
    return;
  }
  EffectPoint start;
  start.tick = tick;
  start.value = from;
  start.offset = editable ? e.offset : 0xFFFFFFFFu;
  start.rawValue = startRaw;
  start.fadeStart = true;
  points.push_back(start);

  EffectPoint end;
  end.tick = tick + lengthTicks;
  end.value = target;
  end.offset = editable ? e.offset : 0xFFFFFFFFu;
  end.rawValue = target;
  end.fadeEnd = true;
  points.push_back(end);
  if (fade != nullptr) {
    fade->active = true;
    fade->landingIndex = points.size() - 1;
    fade->startTick = tick;
    fade->landTick = tick + lengthTicks;
    fade->from = from;
    fade->target = target;
  }
}

// The standing pitch registers, recorded during the walk and turned into a lane only when the track has no
// pitch GESTURE (the same rule the AKAO walk applies to 0xC0/0xC1/0xD8/0xD9, docs/121 §6.4.1).
struct NinSpcStandingPitch {
  std::int32_t tick = 0;
  std::uint32_t offset = 0xFFFFFFFFu;
  int value = 0;  // semitones, on the Pitch page's +/-12 scale
};

// One echo command, from ANY track: `$F5`/`$EF` carries a PER-VOICE mask, so the snapshot's echo commands are
// song-level facts even though they are written into one track's stream.
struct NinSpcEchoCommand {
  std::int32_t tick = 0;
  std::uint8_t track = 0;       // which model track's stream wrote it
  std::size_t order = 0;        // document order, for commands on one tick
  std::uint32_t offset = 0;     // the event's byte offset (an edit handle only for its own track)
  std::string_view mnemonic;
  std::uint8_t mask = 0;        // $F5/$EF operand 0: EON
  bool on = false;
  bool off = false;
  bool volumeFade = false;      // $F8/$F2: the bridge treats it as enabling the echo at its target EVOL
};

struct NinSpcLanes {
  std::vector<EffectLane> lanes;
  bool volumeUsed = false;
  bool panUsed = false;
  bool vibratoUsed = false;
  bool vibratoOn = false;
  bool tremoloUsed = false;
  bool tremoloOn = false;
  bool echoUsed = false;
  bool echoOn = false;
  bool pitchUsed = false;
};

// Whether this event is one of the two dialect's echo commands. Keyed on the mnemonic because the slot
// numbers are dialect-specific.
[[nodiscard]] bool isNinSpcEchoCommand(std::string_view mnemonic) noexcept {
  return mnemonic == "EchoOn" || mnemonic == "EchoOff" || mnemonic == "EchoParam" ||
         mnemonic == "EchoVolumeFade";
}

NinSpcLanes deriveNinSpcLanes(const Sequence& sequence, std::uint8_t track) {
  NinSpcLanes out;
  if (track >= sequence.tracks.size()) return out;

  EffectLane volume;
  volume.kind = EffectKind::Volume;
  EffectLane pan;
  pan.kind = EffectKind::Pan;
  EffectLane vibrato;
  vibrato.kind = EffectKind::VibratoDepth;
  EffectLane tremolo;
  tremolo.kind = EffectKind::TremoloDepth;
  EffectLane echo;
  echo.kind = EffectKind::ReverbDepth;
  EffectLane pitch;
  pitch.kind = EffectKind::PitchWheel;

  // ---- per-track state ------------------------------------------------------------------------
  // THE PAN UNIT IS PER-DRIVER, and the two differ (docs/134 §318, docs/132 §2.3):
  //   * N-SPC's `$E1`/`$DB` operand is a 0..31 TABLE INDEX (plus the flags in bits 6/7) read through
  //     the driver's 21-entry balance table.
  //   * Suzuki's `$E7`/`$15` operand is the full 0..255 BALANCE BYTE the driver writes to VOL, with
  //     `$80` the centre and the attenuated side linear over 128; the model's centre-64 scale is
  //     `byte >> 1` (the same fold the kit path uses for its 5-byte entry's pan).
  // Reading a Suzuki byte as an N-SPC index mapped centre `$60` to hard RIGHT and `$A0` to hard LEFT,
  // which is the measured SD3 9-15 dB L/R imbalance (docs/198 §6, re-measured 2026-11-14).
  const auto lanePanValue = [&](std::uint8_t operand) -> int {
    if (sequence.driver == akseq::codec::akao::SourceDriver::SuzukiSnes) {
      return static_cast<int>(operand) >> 1;
    }
    return ninSpcPanValue(operand);
  };
  const bool isSuzuki = sequence.driver == akseq::codec::akao::SourceDriver::SuzukiSnes;
  int masterVolume = kNinSpcFullVolume;
  int trackVolume = isSuzuki ? 127 : kNinSpcFullVolume;
  const auto computeVolumeProduct = [&](int master, int trk) -> int {
    if (isSuzuki) {
      return std::clamp((master * std::clamp(trk, 0, 127)) / 255, 0, 127);
    }
    return ninSpcVolumeProduct(master, trk);
  };
  int volumeProduct = computeVolumeProduct(masterVolume, trackVolume);
  NinSpcFade volumeFade;

  int panValue = 64;  // the driver's centre
  NinSpcFade panFade;

  int vibratoDepth = 0;
  int tremoloDepth = 0;

  int pitchOffset = 0;  // the accumulated slide offset the Player carries, in semitones
  NinSpcFade pitchFade;
  std::vector<NinSpcStandingPitch> standingPitch;
  int standingTranspose = 0;  // semitones: Transpose sets it, GlobalTranspose sets the shared part
  int standingTuning = 0;     // the $F4/$EE raw byte, on the model's tuning scale
  const auto standingPitchValue = [&]() {
    const int tuningByte = static_cast<std::int8_t>(standingTuning);
    return std::clamp(static_cast<int>(std::lround(static_cast<double>(standingTranspose) +
                                                   static_cast<double>(tuningByte) * 0.09375)),
                      -12, 12);
  };

  // ---- echo, collected across tracks (the mask is per-voice, not per-track) ---------------------
  std::vector<NinSpcEchoCommand> echoCommands;
  for (std::size_t trackIndex = 0; trackIndex < sequence.tracks.size(); ++trackIndex) {
    if (trackIndex >= 8) break;  // the S-DSP has eight voices; the mask's low byte names them
    const auto& events = sequence.tracks[trackIndex].events;
    for (std::size_t i = 0; i < events.size(); ++i) {
      const Event& e = events[i];
      const std::string_view mnemonic = e.mnemonic != nullptr ? std::string_view(e.mnemonic)
                                                             : std::string_view();
      if (!isNinSpcEchoCommand(mnemonic)) continue;
      NinSpcEchoCommand command;
      command.tick = e.tick;
      command.track = static_cast<std::uint8_t>(trackIndex);
      command.order = i;
      command.offset = e.offset;
      command.mnemonic = mnemonic;
      command.mask = e.raw[0];
      command.on = mnemonic == "EchoOn";
      command.off = mnemonic == "EchoOff";
      command.volumeFade = mnemonic == "EchoVolumeFade";
      echoCommands.push_back(command);
    }
  }
  std::stable_sort(echoCommands.begin(), echoCommands.end(),
                   [](const NinSpcEchoCommand& a, const NinSpcEchoCommand& b) {
                     if (a.tick != b.tick) return a.tick < b.tick;
                     if (a.track != b.track) return a.track < b.track;
                     return a.order < b.order;
                   });

  // ---- the track's own stream -------------------------------------------------------------------
  for (const Event& e : sequence.tracks[track].events) {
    const std::string_view mnemonic =
        e.mnemonic != nullptr ? std::string_view(e.mnemonic) : std::string_view();

    // ---- VOLUME: the bridge's master x track product -------------------------------------------
    if (mnemonic == "Volume") {
      ninSpcCutFade(volumeFade, volume.points, e.tick);
      trackVolume = isSuzuki ? static_cast<int>(e.raw[0] & 0x7F) : static_cast<int>(e.raw[0]);
      volumeProduct = computeVolumeProduct(masterVolume, trackVolume);
      ninSpcAddPoint(volume.points, e, e.tick, volumeProduct, e.raw[0]);
      out.volumeUsed = true;
    } else if (mnemonic == "VolumeRel" && isSuzuki) {
      ninSpcCutFade(volumeFade, volume.points, e.tick);
      trackVolume = std::clamp<int>(
          (trackVolume + static_cast<int>(static_cast<std::int8_t>(e.raw[0]))) & 0x7F, 0, 127);
      volumeProduct = computeVolumeProduct(masterVolume, trackVolume);
      ninSpcAddPoint(volume.points, e, e.tick, volumeProduct, trackVolume);
      out.volumeUsed = true;
    } else if (mnemonic == "VolumeFade") {
      ninSpcCutFade(volumeFade, volume.points, e.tick);
      const int targetVolume = isSuzuki ? static_cast<int>(e.raw[1] & 0x7F)
                                        : (static_cast<int>(e.raw[1]) & 0xFF);
      const int target = computeVolumeProduct(masterVolume, targetVolume);
      ninSpcFadePoints(volume.points, e, e.tick, static_cast<std::int32_t>(e.raw[0]), volumeProduct,
                       target, static_cast<int>(e.raw[0]), &volumeFade);
      trackVolume = targetVolume;
      volumeProduct = target;
      out.volumeUsed = true;
    } else if (mnemonic == "MasterVolume") {
      ninSpcCutFade(volumeFade, volume.points, e.tick);
      masterVolume = e.raw[0];
      volumeProduct = computeVolumeProduct(masterVolume, trackVolume);
      ninSpcAddPoint(volume.points, e, e.tick, volumeProduct, e.raw[0]);
      out.volumeUsed = true;
    } else if (mnemonic == "MasterVolumeFade") {
      // The bridge STEPS a master-volume fade to its target ("a master volume fade is stepped to its target
      // in the volume cell"), so the lane is a step, not a ramp: the audio makes no intermediate levels.
      ninSpcCutFade(volumeFade, volume.points, e.tick);
      masterVolume = e.raw[1];
      volumeProduct = computeVolumeProduct(masterVolume, trackVolume);
      ninSpcAddPoint(volume.points, e, e.tick, volumeProduct, e.raw[1]);
      out.volumeUsed = true;
    }
    // ---- PAN ------------------------------------------------------------------------------------
    else if (mnemonic == "Pan") {
      ninSpcCutFade(panFade, pan.points, e.tick);
      panValue = lanePanValue(e.raw[0]);
      ninSpcAddPoint(pan.points, e, e.tick, panValue, static_cast<int>(e.raw[0]));
      out.panUsed = true;
    } else if (mnemonic == "PanFade") {
      ninSpcCutFade(panFade, pan.points, e.tick);
      const int target = lanePanValue(e.raw[1]);
      ninSpcFadePoints(pan.points, e, e.tick, static_cast<std::int32_t>(e.raw[0]), panValue, target,
                       static_cast<int>(e.raw[0]), &panFade);
      panValue = target;
      out.panUsed = true;
    }
    // ---- VIBRATO / TREMOLO: the depth the arm command carries is the lane's value -----------------
    else if (mnemonic == "VibratoOn") {
      vibratoDepth = static_cast<int>(e.raw[2]) & 0x7F;
      ninSpcAddPoint(vibrato.points, e, e.tick, vibratoDepth, vibratoDepth);
      out.vibratoUsed = true;
      out.vibratoOn = true;
    } else if (mnemonic == "VibratoOff") {
      vibratoDepth = 0;
      ninSpcAddPoint(vibrato.points, e, e.tick, 0, 0);
      out.vibratoUsed = true;
      out.vibratoOn = false;
    } else if (mnemonic == "VibratoFade") {
      // The command carries a LENGTH and no target (VGMTrans `EVENT_VIBRATO_FADE` reads one byte and calls it
      // a length). What depth it fades TO is not established, so the lane writes no point - the tab still
      // exists because the track has shown an opinion about vibrato, the same rule the AKAO 0xEA/0xEB depth
      // events follow.
      out.vibratoUsed = true;
    } else if (mnemonic == "TremoloOn") {
      tremoloDepth = static_cast<int>(e.raw[2]) & 0x7F;
      ninSpcAddPoint(tremolo.points, e, e.tick, tremoloDepth, tremoloDepth);
      out.tremoloUsed = true;
      out.tremoloOn = true;
    } else if (mnemonic == "TremoloOff") {
      tremoloDepth = 0;
      ninSpcAddPoint(tremolo.points, e, e.tick, 0, 0);
      out.tremoloUsed = true;
      out.tremoloOn = false;
    }
    // ---- PITCH: the source's own delayed ramp, drawn at the tick the driver runs it ------------------
    else if (mnemonic == "PitchSlide") {
      // $F9 is (DELAY, LENGTH, target note - $80). The delay is part of the command: the driver's slide
      // begins `delay` ticks after the command and runs `length` ticks to the target. The bridge drops the
      // delay (0xA4 has no such field) and that is why the app currently plays NO bend on a slide that sits
      // at the same tick as its note (Opening track 5 is the measured case) - reported as a bridge defect.
      // The lane draws the SOURCE's ramp, at the source's own start tick, because the pitch page exists to
      // show what the stream commands do. A later gesture cuts an in-flight slide (the same CUT rule every
      // other lane uses); a note-on does not, because the slide is a scheduled gesture, not an accumulated
      // offset that a key-on clears.
      ninSpcCutFade(pitchFade, pitch.points, e.tick);
      const std::int32_t startTick = e.tick + static_cast<std::int32_t>(e.raw[0]);
      const int target = static_cast<int>(static_cast<std::int8_t>(
          static_cast<std::uint8_t>(e.raw[2] - 0x80)));
      ninSpcFadePoints(pitch.points, e, startTick, static_cast<std::int32_t>(e.raw[1]), pitchOffset,
                       target, static_cast<int>(e.raw[1]), &pitchFade);
      pitchOffset = target;
      out.pitchUsed = true;
    } else if (mnemonic == "PitchEnvelopeTo" || mnemonic == "PitchEnvelopeFrom") {
      // (DELAY, LENGTH, signed semitones). Both map to the model's one-shot 0xA4 ramp in the bridge, so both
      // are drawn as a ramp from the offset in force to the command's own target, starting after the delay.
      ninSpcCutFade(pitchFade, pitch.points, e.tick);
      const std::int32_t startTick = e.tick + static_cast<std::int32_t>(e.raw[0]);
      const int target = static_cast<int>(static_cast<std::int8_t>(e.raw[2]));
      ninSpcFadePoints(pitch.points, e, startTick, static_cast<std::int32_t>(e.raw[1]), pitchOffset,
                       target, static_cast<int>(e.raw[1]), &pitchFade);
      pitchOffset = target;
      out.pitchUsed = true;
    } else if (mnemonic == "PitchEnvelopeOff") {
      // The bridge DROPS this command ("a pitch-envelope-off needs no target event"), so nothing states where
      // the pitch goes. The tab exists; the lane writes no point it cannot source.
      out.pitchUsed = true;
    }
    // ---- THE STANDING PITCH REGISTERS (state, not gesture) --------------------------------------
    else if (mnemonic == "Transpose") {
      standingTranspose = static_cast<int>(static_cast<std::int8_t>(e.raw[0]));
      standingPitch.push_back({e.tick, e.offset, standingPitchValue()});
    } else if (mnemonic == "GlobalTranspose") {
      standingTranspose = static_cast<int>(static_cast<std::int8_t>(e.raw[0]));
      standingPitch.push_back({e.tick, e.offset, standingPitchValue()});
    } else if (mnemonic == "Tuning") {
      standingTuning = e.raw[0];
      standingPitch.push_back({e.tick, e.offset, standingPitchValue()});
    }
  }

  // The track started at full volume; a lane needs more than that one implicit state to be a lane (the same
  // "more than the starting state" rule the AKAO volume lane uses).
  if (out.volumeUsed) {
    if (volume.points.empty() || volume.points.front().tick > 0) {
      EffectPoint start;
      start.tick = 0;
      start.value = 127;
      start.rawValue = kNinSpcFullVolume;
      start.offset = 0xFFFFFFFFu;
      volume.points.push_back(start);
    }
  }

  // ---- the standing pitch lane, only when there is no gesture ----------------------------------
  if (!out.pitchUsed && !standingPitch.empty()) {
    if (standingPitch.front().tick > 0) {
      EffectPoint anchor;
      anchor.tick = 0;
      anchor.value = 0;
      anchor.rawValue = 0;
      anchor.offset = 0xFFFFFFFFu;
      pitch.points.push_back(anchor);
    }
    bool anyNonZero = false;
    for (const NinSpcStandingPitch& transition : standingPitch) {
      EffectPoint point;
      point.tick = transition.tick;
      point.value = transition.value;
      point.rawValue = transition.value;
      point.offset = transition.offset;
      if (point.value != 0) anyNonZero = true;
      if (!pitch.points.empty() && pitch.points.back().tick == point.tick) {
        pitch.points.back() = point;
      } else {
        pitch.points.push_back(point);
      }
    }
    // A fine-tuning register that rounds to zero on the page's integer semitone scale would be an empty tab
    // with a flat line - the user's exact complaint about tabs that should not be there. The transposes are
    // already folded into the note keys by the decode (ninspc_spc.cpp reads them into `noteKey`), so a
    // standing lane is only offered when it has a value the page can show.
    if (anyNonZero) out.pitchUsed = true;
  }

  // ---- echo: this track's send is its bit of the song's EON mask --------------------------------
  {
    // THE SEED IS THE SNAPSHOT'S CAPTURED DSP STATE, not silence. The echo routing a Quintet song
    // plays is largely register state (EON $7F on Opening — the audit's measured value) that the
    // stream's echo commands only modify, and the old seed (enabled=false, mask=0) made every track
    // whose stream stated no echo command of its own render an EMPTY Reverb tab while the reverb
    // was audibly on (the user, 2026-11-06: "I can hear reverb but the reverb tabs are empty"). The
    // model's `snesEcho` is the same authority the bridge and the Player read, so the lane starts
    // from it and the stream's commands move it from there.
    bool enabled = sequence.snesEcho.present && sequence.snesEcho.enabled;
    std::uint8_t mask = sequence.snesEcho.routingMask;
    bool havePoint = false;
    bool lastValue = enabled && track < 8 && (mask & (1u << track)) != 0;
    if (lastValue) {
        // The seed point, at tick 0: the routing the hardware had before the stream said anything.
        // No edit handle — this state came from the captured registers, not from a stream event an
        // edit could write back against.
        EffectPoint point;
        point.tick = 0;
        point.value = 1;
        point.rawValue = 1;
        point.offset = 0xFFFFFFFFu;
        echo.points.push_back(point);
        havePoint = true;
        out.echoUsed = true;
    }
    for (const NinSpcEchoCommand& command : echoCommands) {
      if (command.on) {
        enabled = true;
        // THE TWO DIALECTS' ON COMMANDS CARRY DIFFERENT THINGS. The N-SPC $F5's operand is the EON
        // mask, so it replaces the routing; the Suzuki $FA has NO operand (suzuki_spc.cpp pushes it
        // empty) — it enables the snapshot's captured routing, which the seed above already loaded.
        // Zeroing the mask here (the old unconditional write) turned every routed SD3/SMRPG track's
        // lane dark the moment its stream said EchoOn.
        if (sequence.driver != akseq::codec::akao::SourceDriver::SuzukiSnes) {
          mask = command.mask;
        }
      } else if (command.off) {
        enabled = false;
        mask = 0;
      } else if (command.volumeFade) {
        // The bridge turns the echo ON at a volume fade's target EVOL, with whatever mask is in force.
        enabled = true;
      }
      const bool routed = enabled && track < 8 && (mask & (1u << track)) != 0;
      if (routed != lastValue || (!havePoint && routed)) {
        EffectPoint point;
        point.tick = command.tick;
        point.value = routed ? 1 : 0;
        point.rawValue = point.value;
        // An edit handle only when THIS track's stream wrote the command: an offset from another track's
        // event would be written back against the wrong track by the rack's edit request.
        point.offset = command.track == track ? command.offset : 0xFFFFFFFFu;
        if (!echo.points.empty() && echo.points.back().tick == point.tick) {
          echo.points.back() = point;
        } else {
          echo.points.push_back(point);
        }
        havePoint = true;
        lastValue = routed;
      }
      if (command.track == track) out.echoUsed = true;
    }
    out.echoOn = lastValue;
    if (havePoint) out.echoUsed = true;
  }

  // ---- assemble ---------------------------------------------------------------------------------
  if (out.volumeUsed) out.lanes.push_back(std::move(volume));
  if (out.panUsed) out.lanes.push_back(std::move(pan));
  if (out.vibratoUsed) out.lanes.push_back(std::move(vibrato));
  if (out.tremoloUsed) out.lanes.push_back(std::move(tremolo));
  if (out.echoUsed) out.lanes.push_back(std::move(echo));
  if (out.pitchUsed) out.lanes.push_back(std::move(pitch));

  for (auto& lane : out.lanes) {
    std::stable_sort(lane.points.begin(), lane.points.end(),
                     [](const EffectPoint& a, const EffectPoint& b) { return a.tick < b.tick; });
    lane.banded = false;
  }
  return out;
}

// ---------------------------------------------------------------------------
// THE NEVERLAND / LUFIA DIALECT (Lufia & the Fortress of Doom, Lufia II — docs/179)
// ---------------------------------------------------------------------------
//
// WHY THIS IS A THIRD WALK. A Lufia document is a `Sequence` with `driver == SourceDriver::LufiaSnes`
// whose `Event::opcode` is the Neverland SPC700 driver's own stream byte: a short note is stored as
// `0x80 | note`, so a short note $44 (opcode $C4) read as FF7 NoiseOn, $C8/$C9 read as loop markers, the
// driver's `$F2` pan read as FF7 ProgramChangeNoAttack ("Sample Offset") and its `$F4/$F5/$F6/$F7` family
// read as FF7's overlay voice commands ("Crossfade"). That is the user's report — "There are FF7 tabs in
// this driver too ... so there are some misfiring opcodes" — and the answer is the same as the N-SPC one:
// the opcodes are the driver's, the READER was FF7-only.
//
// KEYED ON THE MNEMONIC, VALUED BY THE BRIDGE. The decoder already named every command per version
// (`lufia_spc.cpp`: "vol", "pan", "detune", "prog", "eon_on"/"eon_off", L2's "lfo_depth"/"tempo"/
// "trem_depth"/"vib_depth"/...), so this walk reads those names and the operands in `Event::raw`. Where
// `lufia_to_akao.cpp` converts the command, the lane applies the SAME law so it draws a value the audio
// uses (the header has the full table: the L1 0x7F volume clamp, the detune ratio -> semitones, the
// per-track EON send). ADSR is deliberately NOT derived: the bridge emits no $FF ADSR command, so a tab
// would be a fiction (header, and docs/182).
//
// THE VERSION IS READ, NOT ADDED TO THE MODEL. `$F0` is a delay on Lufia 1 and an LFO depth on Lufia 2,
// and L1's volume law differs; the mnemonics only one version defines settle it, with the decode's own
// header base (`Sequence::offset`) as the fallback for a stream carrying none of them. Same contract as
// `ninSpcDialectOf`.

// The two Neverland command tables' version, read off the document (see the block comment above).
[[nodiscard]] bool isLufia2Document(const Sequence& sequence) noexcept {
  bool lufia1Marker = false;
  for (const Track& track : sequence.tracks) {
    for (const Event& event : track.events) {
      if (event.mnemonic == nullptr) continue;
      const std::string_view mnemonic(event.mnemonic);
      // Mnemonics only Lufia II's decoder defines (lufia_spc.cpp: the L2 $F0/$F4 cases and l2SubopName).
      if (mnemonic == "lfo_depth" || mnemonic == "tempo" || mnemonic == "adsr_sl" ||
          mnemonic == "adsr_sr" || mnemonic == "write_07d3" || mnemonic == "trem_depth" ||
          mnemonic == "trem_rate" || mnemonic == "vib_depth" || mnemonic == "vib_rate") {
        return true;
      }
      // ...and the three only Lufia 1 defines.
      if (mnemonic == "delay" || mnemonic == "adsr_sl_buggy" || mnemonic == "adsr_sr_buggy") {
        lufia1Marker = true;
      }
    }
  }
  if (lufia1Marker) return false;
  // No discriminating command: the decode's header base is the other fact a Lufia landing records
  // (decodeLufiaSpc sets Sequence::offset to $2800 on L1 and $4400 on L2).
  return sequence.offset == 0x4400;
}

// The bridge's $F6 law (`lufia_to_akao.cpp` case 0xF6): the detune byte is a RATIO, 0x80 = 1.0x, and the
// pitch multiplier is 2^(semitones/12), so the shift in semitones is the measured 1200*log2(det/128)
// cents. The model's 0xC0 carries it as whole semitones plus a 1/16-semitone fraction, i.e. this many
// sixteenths; 0x00 is the driver's special +12 (2.0x).
[[nodiscard]] int lufiaDetuneSixteenths(std::uint8_t detune) noexcept {
  if (detune == 0x80) return 0;
  if (detune == 0x00) return 12 * 16;
  const int sixteenths = static_cast<int>(
      std::lround(16.0 * 12.0 * std::log2(static_cast<double>(detune) / 128.0)));
  return std::clamp(sixteenths, -127 * 16, 127 * 16);
}

struct LufiaLanes {
  std::vector<EffectLane> lanes;
  bool volumeUsed = false;
  bool panUsed = false;
  bool vibratoUsed = false;
  bool vibratoOn = false;
  bool tremoloUsed = false;
  bool tremoloOn = false;
  bool echoUsed = false;
  bool echoOn = false;
  bool pitchUsed = false;
};

LufiaLanes deriveLufiaLanes(const Sequence& sequence, std::uint8_t track) {
  LufiaLanes out;
  if (track >= sequence.tracks.size()) return out;
  const bool lufia2 = isLufia2Document(sequence);
  const bool percussion = sequence.tracks[track].voiceKind == VoiceKind::Percussion;

  EffectLane volume;
  volume.kind = EffectKind::Volume;
  EffectLane pan;
  pan.kind = EffectKind::Pan;
  EffectLane vibrato;
  vibrato.kind = EffectKind::VibratoDepth;
  EffectLane tremolo;
  tremolo.kind = EffectKind::TremoloDepth;
  EffectLane echo;
  echo.kind = EffectKind::ReverbDepth;
  EffectLane pitch;
  pitch.kind = EffectKind::PitchWheel;

  // ---- echo: the per-track send, seeded from the captured routing the bridge emits at tick 0 ----------
  // `lufiaToAkao` opens every track whose captured EON bit is set with a model 0xC2 at tick 0, then follows
  // the stream's own `$FF 03`/`$FF 04`; the lane is the same state history. The seed carries no edit handle
  // because it comes from the captured S-DSP register, not from a stream event.
  bool echoRouted = sequence.snesEcho.present && sequence.snesEcho.enabled && track < 8 &&
                    (sequence.snesEcho.routingMask & (1u << track)) != 0;
  bool echoLast = echoRouted;
  if (echoRouted) {
    EffectPoint point;
    point.tick = 0;
    point.value = 1;
    point.rawValue = 1;
    point.offset = 0xFFFFFFFFu;
    echo.points.push_back(point);
    out.echoUsed = true;
  }

  for (const Event& e : sequence.tracks[track].events) {
    const std::string_view mnemonic =
        e.mnemonic != nullptr ? std::string_view(e.mnemonic) : std::string_view();

    if (mnemonic == "vol") {
      // `$F1` (dur, vol) becomes model 0xA8 Expression with the operand as the Player reads it. Lufia 1's
      // driver overflows its own `DIV $7F` on 0x7F (docs/179 §3.2) and the bridge clamps it to 0x7E; every
      // other byte is the expression level. No 0xA3 Volume is emitted, so the lane's level IS the audio's.
      const int raw = static_cast<int>(e.raw[1]);
      const int value = (!lufia2 && raw == 0x7F) ? 0x7E : (raw & 0x7F);
      addPoint(volume.points, e, e.tick, value, raw);
      out.volumeUsed = true;
    } else if (mnemonic == "pan") {
      // `$F2` (dur, pan) becomes model 0xAA; 0x40 is the driver's centre. The Player masks the operand to
      // seven bits, so the lane draws that value while `rawValue` keeps the byte the stream wrote.
      const int raw = static_cast<int>(e.raw[1]);
      addPoint(pan.points, e, e.tick, raw & 0x7F, raw);
      out.panUsed = true;
    } else if (mnemonic == "detune") {
      // `$F6` (dur, detune). The bridge DROPS it for a percussion track (its voice is pitched by the
      // percussion table instead), so a pitch lane there would draw a bend the audio never makes.
      if (percussion) continue;
      const int sixteenths = lufiaDetuneSixteenths(e.raw[1]);
      EffectPoint point;
      point.tick = e.tick;
      // The lane's unit is SEMITONES (the AKAO Pitch page's ±12 st scale); `rawValue` keeps the exact
      // 1/16-semitone value the model's 0xC0 carries, so a consumer that needs the written precision has it.
      point.value = static_cast<int>(std::lround(static_cast<double>(sixteenths) / 16.0));
      point.rawValue = sixteenths;
      point.offset = e.offset;
      pitch.points.push_back(point);
      out.pitchUsed = true;
    } else if (mnemonic == "lfo_depth" || mnemonic == "vib_depth") {
      // Lufia II's vibrato depth: `$F0`'s master LFO depth (which the bridge converts to 0xB4/0xB6) and
      // the per-voice `$FF 16`. A depth of 0 is the driver's own OFF, not a shape to invent.
      const int depth = static_cast<int>(e.raw[1]) & 0x7F;
      addPoint(vibrato.points, e, e.tick, depth, depth);
      out.vibratoUsed = true;
      out.vibratoOn = depth != 0;
    } else if (mnemonic == "trem_depth") {
      // `$FF 15`: the tremolo depth register. The rates (`$FF 17`/`$FF 18`) are not drawn — the model has
      // no rate lane, and inventing one is the class of fiction this file warns about.
      const int depth = static_cast<int>(e.raw[1]) & 0x7F;
      addPoint(tremolo.points, e, e.tick, depth, depth);
      out.tremoloUsed = true;
      out.tremoloOn = depth != 0;
    } else if (mnemonic == "eon_on" || mnemonic == "eon_off") {
      // `$FF 03` / `$FF 04`: the echo send ON/OFF for THIS voice — the bridge emits exactly 0xC2 / 0xC3.
      // A repeated command that does not change the state writes no point: the send did not change.
      const bool routed = mnemonic == "eon_on";
      if (routed != echoLast) {
        EffectPoint point;
        point.tick = e.tick;
        point.value = routed ? 1 : 0;
        point.rawValue = point.value;
        point.offset = e.offset;
        if (!echo.points.empty() && echo.points.back().tick == point.tick) {
          echo.points.back() = point;
        } else {
          echo.points.push_back(point);
        }
        echoLast = routed;
      }
      out.echoUsed = true;
    }
  }

  // The bridge arms no expression before the first `$F1`, so the track starts at the model's default level;
  // the lane draws that starting state exactly as the N-SPC volume lane does (threshold: more than it).
  if (out.volumeUsed && (volume.points.empty() || volume.points.front().tick > 0)) {
    EffectPoint start;
    start.tick = 0;
    start.value = 127;
    start.rawValue = 127;
    start.offset = 0xFFFFFFFFu;
    volume.points.push_back(start);
  }
  // The detune register starts at unity (0x80 = 0 semitones) and the bridge emits no 0xC0 until the stream
  // changes it, so a gesture that starts later gets the tick-0 zero the AKAO standing-pitch lane also draws.
  if (out.pitchUsed && (pitch.points.empty() || pitch.points.front().tick > 0)) {
    EffectPoint start;
    start.tick = 0;
    start.value = 0;
    start.rawValue = 0;
    start.offset = 0xFFFFFFFFu;
    pitch.points.push_back(start);
  }
  out.echoOn = echoLast;

  if (out.volumeUsed) out.lanes.push_back(std::move(volume));
  if (out.panUsed) out.lanes.push_back(std::move(pan));
  if (out.vibratoUsed) out.lanes.push_back(std::move(vibrato));
  if (out.tremoloUsed) out.lanes.push_back(std::move(tremolo));
  if (out.echoUsed) out.lanes.push_back(std::move(echo));
  if (out.pitchUsed) out.lanes.push_back(std::move(pitch));

  for (auto& lane : out.lanes) {
    std::stable_sort(lane.points.begin(), lane.points.end(),
                     [](const EffectPoint& a, const EffectPoint& b) { return a.tick < b.tick; });
    lane.banded = false;
  }
  return out;
}

}  // namespace

NinSpcDialect ninSpcDialectOf(const Sequence& sequence) noexcept {
  // The decoder has already resolved each event's meaning per profile (ninspc_spc.cpp: "$E7 Tempo" on
  // Standard is "$E2 Tempo" on Earlier), so the FIRST event whose mnemonic + opcode can only be one dialect
  // settles it. A document with no discriminating command at all reports Standard: there is then nothing the
  // answer reinterprets, and the base family is the honest default.
  constexpr struct {
    const char* mnemonic;
    std::uint8_t standardOpcode;
    std::uint8_t earlierOpcode;
  } kVotes[] = {
      {"ProgramChange", 0xE0, 0xDA}, {"Pan", 0xE1, 0xDB},        {"PanFade", 0xE2, 0xDC},
      {"PitchSlide", 0xF9, 0xDD},    {"VibratoOn", 0xE3, 0xDE},  {"VibratoOff", 0xE4, 0xDF},
      {"MasterVolume", 0xE5, 0xE0},  {"MasterVolumeFade", 0xE6, 0xE1}, {"Tempo", 0xE7, 0xE2},
      {"TempoFade", 0xE8, 0xE3},     {"GlobalTranspose", 0xE9, 0xE4}, {"TremoloOn", 0xEB, 0xE5},
      {"TremoloOff", 0xEC, 0xE6},    {"Volume", 0xED, 0xE7},     {"VolumeFade", 0xEE, 0xE8},
      {"Call", 0xEF, 0xE9},          {"VibratoFade", 0xF0, 0xEA}, {"PitchEnvelopeTo", 0xF1, 0xEB},
      {"PitchEnvelopeFrom", 0xF2, 0xEC}, {"Tuning", 0xF4, 0xEE}, {"EchoOn", 0xF5, 0xEF},
      {"EchoOff", 0xF6, 0xF0},       {"EchoParam", 0xF7, 0xF1},  {"EchoVolumeFade", 0xF8, 0xF2},
  };
  for (const auto& track : sequence.tracks) {
    for (const Event& e : track.events) {
      if (e.mnemonic == nullptr) continue;
      const std::string_view mnemonic(e.mnemonic);
      // Mnemonics only ONE dialect defines: an Earlier-only skip, or the Standard-only commands.
      if (mnemonic == "Unassigned") return NinSpcDialect::Earlier;
      if (mnemonic == "PercussionBase" || mnemonic == "PitchEnvelopeOff" || mnemonic == "Transpose") {
        return NinSpcDialect::Standard;
      }
      for (const auto& vote : kVotes) {
        if (mnemonic != vote.mnemonic) continue;
        if (e.opcode == vote.standardOpcode) return NinSpcDialect::Standard;
        if (e.opcode == vote.earlierOpcode) return NinSpcDialect::Earlier;
        break;
      }
    }
  }
  return NinSpcDialect::Standard;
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

std::uint64_t NoteVelocities::contentHash() const noexcept {
  std::uint64_t hash = 1469598103934665603ull;
  const auto mix = [&hash](std::uint64_t value) { hash = (hash ^ value) * 1099511628211ull; };
  for (const Entry& entry : entries_) {
    mix(entry.track);
    mix(entry.offset);
    mix(entry.velocity);
  }
  return hash;
}

bool NoteVelocities::hasAny(std::uint8_t track) const noexcept {
  for (const Entry& entry : entries_) {
    if (entry.track == track) return true;
  }
  return false;
}

void NoteVelocities::clearTrack(std::uint8_t track) {
  // THE VELOCITY TAB'S DELETE. There is nothing in the stream to remove - the table is the editor's own
  // side data - so "delete the tab" means forget every velocity this track carries. No shifts: no bytes
  // moved.
  entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                [track](const Entry& entry) { return entry.track == track; }),
                 entries_.end());
}

void NoteVelocities::applyShift(std::uint32_t at, int delta) {
  if (delta == 0) return;
  if (delta < 0) {
    // The deleted bytes take their note's velocity entry with them. Keeping it would leave a value the
    // next note to land at that offset inherits - a per-note setting the user did not make.
    const std::uint32_t end = at + static_cast<std::uint32_t>(-delta);
    entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                  [at, end](const Entry& entry) {
                                    return entry.offset >= at && entry.offset < end;
                                  }),
                   entries_.end());
  }
  for (Entry& entry : entries_) {
    if (entry.offset >= at) {
      entry.offset = static_cast<std::uint32_t>(static_cast<std::int64_t>(entry.offset) + delta);
    }
  }
  // `entries_` is sorted by (track, offset) and every entry at or after `at` moves by the same delta,
  // while everything before `at` stays - so each track's entries keep their relative order and no
  // re-sort is needed.
}

void NoteVelocities::applyShifts(std::span<const Shift> shifts) {
  // IN ORDER. Each shift's `at` is an offset in the sequence as it stood when that shift was produced
  // (an octave crossing reports two inserts, for example), so the next one is applied to the coordinates
  // the previous one left behind.
  for (const Shift& shift : shifts) applyShift(shift.at, shift.delta);
}

// ---------------------------------------------------------------------------
// The lanes
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// THE CAPCOM SNES V3 FAMILY (Mega Man X 1/2/3; docs/237/238)
// ---------------------------------------------------------------------------
//
// A Capcom document carries the driver's own commands as mnemonics (`Lfo`, `PortamentoTime`,
// `Transpose`, `EchoOnOff`, ...). This walk is the missing `deriveMmx2Lanes` the old branch's
// comment named: it reads those mnemonics, not the AKAO opcode vocabulary, and it is shared by
// MMX1, MMX2 and MMX3 because they run the same engine.
struct CapcomLanes {
  std::vector<EffectLane> lanes;
  bool volumeUsed = false;
  bool panUsed = false;
  bool vibratoUsed = false;
  bool tremoloUsed = false;
  bool lfoUsed = false;
  bool portamentoUsed = false;
  bool pitchUsed = false;
  bool echoUsed = false;
  bool echoOn = true;
};

[[nodiscard]] CapcomLanes deriveCapcomLanes(const Sequence& sequence, std::uint8_t track) {
  CapcomLanes out;
  if (track >= sequence.tracks.size()) return out;
  const auto laneFor = [&out](EffectKind kind) -> EffectLane& {
    for (EffectLane& lane : out.lanes) {
      if (lane.kind == kind) return lane;
    }
    EffectLane lane;
    lane.kind = kind;
    out.lanes.push_back(std::move(lane));
    return out.lanes.back();
  };
  const auto addPoint = [&laneFor](EffectKind kind, std::int32_t tick, int value,
                                   std::uint32_t offset) {
    EffectLane& lane = laneFor(kind);
    EffectPoint point;
    point.tick = tick;
    point.value = value;
    point.rawValue = value;
    point.offset = offset;
    lane.points.push_back(point);
  };
  for (const Event& e : sequence.tracks[track].events) {
    if (e.category != akseq::codec::akao::Category::Control) continue;
    const std::string_view m =
        e.mnemonic != nullptr ? std::string_view(e.mnemonic) : std::string_view();
    if (m == "Volume") {
      out.volumeUsed = true;
      // The Capcom volume byte is 0..255 and goes through the driver's own 17-point curve. The
      // lane is in the model's 0..127 volume cell (the Volume page's value axis); the node keeps
      // the dialect's raw 0..255 operand so an edit writes the value the driver expects.
      if (e.operandBytes >= 1) {
        const int scalar = akseq::codec::snes::mmx2VolumeScalarFor(e.raw[0]);
        const int level = static_cast<int>(
            std::lround(static_cast<double>(std::clamp(scalar, 0, 255)) * 127.0 / 255.0));
        addPoint(EffectKind::Volume, e.tick, level, e.offset);
      }
    } else if (m == "Pan") {
      out.panUsed = true;
    } else if (m == "Lfo") {
      out.lfoUsed = true;
      if (e.operandBytes < 2) continue;
      const int type = e.raw[0];
      const int amount = e.raw[1];
      if (type == 0) {
        out.vibratoUsed = true;
        addPoint(EffectKind::VibratoDepth, e.tick, amount, e.offset);
      } else if (type == 1) {
        out.tremoloUsed = true;
        addPoint(EffectKind::TremoloDepth, e.tick, amount, e.offset);
      } else if (type == 2) {
        addPoint(EffectKind::LfoRate, e.tick, amount, e.offset);
      }
      // Type 3 is the reset-on-note flag. It is a phase switch, not a rate; the LFO tab still
      // appears because `lfoUsed` is set, and the flag is visible in the event list.
    } else if (m == "PortamentoTime") {
      out.portamentoUsed = true;
      if (e.operandBytes >= 1) addPoint(EffectKind::Portamento, e.tick, e.raw[0], e.offset);
    } else if (m == "Transpose" || m == "GlobalTranspose") {
      out.pitchUsed = true;
      if (e.operandBytes >= 1) {
        addPoint(EffectKind::PitchWheel, e.tick, static_cast<int>(static_cast<std::int8_t>(e.raw[0])),
                 e.offset);
      }
    } else if (m == "Tuning" || m == "InstantTuning") {
      out.pitchUsed = true;
    } else if (m == "Portamento") {
      out.portamentoUsed = true;
      if (e.operandBytes >= 1) addPoint(EffectKind::Portamento, e.tick, e.raw[0], e.offset);
    } else if (m == "Vibrato") {
      out.vibratoUsed = true;
      out.lfoUsed = true;
      if (e.operandBytes >= 3) addPoint(EffectKind::VibratoDepth, e.tick, e.raw[2], e.offset);
    } else if (m == "Echo") {
      out.echoUsed = true;
      if (e.operandBytes >= 1) {
        out.echoOn = e.raw[0] != 0;
        addPoint(EffectKind::ReverbDepth, e.tick, out.echoOn ? 1 : 0, e.offset);
      }
    } else if (m == "EchoOnOff") {
      out.echoUsed = true;
      if (e.operandBytes >= 1) {
        out.echoOn = (e.raw[0] & 1) != 0;
        addPoint(EffectKind::ReverbDepth, e.tick, out.echoOn ? 1 : 0, e.offset);
      }
    } else if (m == "EchoParam") {
      out.echoUsed = true;
    }
  }
  std::sort(out.lanes.begin(), out.lanes.end(), [](const EffectLane& a, const EffectLane& b) {
    return static_cast<int>(a.kind) < static_cast<int>(b.kind);
  });
  return out;
}

std::vector<EffectLane> effectLanes(const Sequence& sequence, std::uint8_t track,
                                    const NoteVelocities* velocities) {
  // THE DRIVER-AWARE BRANCH (`Sequence::driver`, the document's own field). Everything below this line is
  // the AKAO vocabulary and stays exactly as it was for every AKAO-sourced document; an N-SPC document's
  // bytes are a different language and are read by deriveNinSpcLanes instead, and a Neverland/Lufia
  // document's by deriveLufiaLanes (an FF7-byte read of a Neverland stream is the user's "misfiring
  // opcodes": short notes 0xC4/0xC8, pan $F2 and detune $F6 collide with FF7's NoiseOn, loop markers,
  // ProgramChangeNoAttack and the OverlayVoice family).
  if (sequence.driver == akseq::codec::akao::SourceDriver::LufiaSnes) {
    return deriveLufiaLanes(sequence, track).lanes;
  }
  if (sequence.driver == akseq::codec::akao::SourceDriver::NinSnes ||
      sequence.driver == akseq::codec::akao::SourceDriver::SuzukiSnes) {
    return deriveNinSpcLanes(sequence, track).lanes;
  }
  // A MEGA MAN X2 DOCUMENT (docs/237) HAS NO DERIVED LANES YET: its commands are the driver's
  // own `$07`/`$18`/`$1A`/`$1B`/`$1C` bytes (the landed model carries them with canonical
  // categories and mnemonics), and no lane walker reads that language this round. An empty
  // list is the honest answer — a rack full of invented points is the "misfiring opcodes"
  // failure this branch exists to prevent. Follow-up: deriveMmx2Lanes over the mnemonics.
  if (sequence.driver == akseq::codec::akao::SourceDriver::CapcomSnes ||
      sequence.driver == akseq::codec::akao::SourceDriver::KonamiSnes) {
    return deriveCapcomLanes(sequence, track).lanes;
  }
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
  // THE TRACKER FILTER (docs/221): one lane per parameter, fed by the model's 0xE1/0xE2 events.
  EffectLane cutoff;
  cutoff.kind = EffectKind::Cutoff;
  EffectLane resonance;
  resonance.kind = EffectKind::Resonance;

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
  bool haveCutoff = false;
  bool haveResonance = false;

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
      // THE TRACKER FILTER (docs/221). The importer resolved the module's Zxx/SFx commands through its own
      // MIDI macro configuration into these two model events; the lane draws the values the file commands,
      // in the tracker's own 0..127 units, so the IT writer can put the same numbers back.
      case akseq::codec::akao::kFilterCutoffOpcode: {
        const int value = static_cast<int>(e.operand) & 0x7F;
        addPoint(cutoff.points, e, e.tick, value, value);
        haveCutoff = true;
        break;
      }
      case akseq::codec::akao::kFilterResonanceOpcode: {
        const int value = static_cast<int>(e.operand) & 0x7F;
        addPoint(resonance.points, e, e.tick, value, value);
        haveResonance = true;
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
  if (haveCutoff) lanes.push_back(std::move(cutoff));
  if (haveResonance) lanes.push_back(std::move(resonance));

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

const char* filterCapabilityName(FilterCapability capability) noexcept {
  switch (capability) {
    case FilterCapability::Tracker:
      return "tracker";
    case FilterCapability::N64CompactSequence:
      return "n64-compact-sequence";
    case FilterCapability::Unsupported:
      break;
  }
  return "unsupported";
}

std::vector<EffectRackEntry> effectRack(const Sequence& sequence, std::uint8_t track,
                                        const NoteVelocities* velocities,
                                        FilterCapability filterCapability) {
  // THE DRIVER-AWARE BRANCH, same rule as effectLanes: an N-SPC document gets the six effects its own
  // dialect can express, never one of the FF7-only rows (a row the source cannot carry is a tab that cannot
  // be true). Every other driver keeps the AKAO table below byte for byte.
  if (sequence.driver == akseq::codec::akao::SourceDriver::CapcomSnes ||
      sequence.driver == akseq::codec::akao::SourceDriver::KonamiSnes) {
    // THE CAPCOM V3 RACK (docs/237/238): the family's own commands. The LFO is one `$1A`
    // command whose types are depth (0/1), rate (2) and reset (3); the rate and the `$0D`
    // portamento time had no tab before, and the `$0A/$0B/$0C` pitch commands had no Pitch
    // tab. The derived walk is the same one `effectLanes` uses, so the row and the lane
    // cannot disagree about what the track does.
    const CapcomLanes state = deriveCapcomLanes(sequence, track);
    std::vector<EffectRackEntry> rows;
    const auto addRow = [&rows](EffectKind kind, bool inUse, bool on) {
      EffectRackEntry row;
      row.kind = kind;
      row.inUse = inUse;
      row.on = on;
      rows.push_back(row);
    };
    addRow(EffectKind::Volume, state.volumeUsed, state.volumeUsed);
    addRow(EffectKind::Pan, state.panUsed, state.panUsed);
    addRow(EffectKind::VibratoDepth, state.vibratoUsed, state.vibratoUsed);
    addRow(EffectKind::TremoloDepth, state.tremoloUsed, state.tremoloUsed);
    addRow(EffectKind::LfoRate, state.lfoUsed, state.lfoUsed);
    addRow(EffectKind::Portamento, state.portamentoUsed, state.portamentoUsed);
    addRow(EffectKind::PitchWheel, state.pitchUsed, state.pitchUsed);
    addRow(EffectKind::ReverbDepth, state.echoUsed || sequence.snesEcho.enabled, state.echoOn);
    return rows;
  }
  if (sequence.driver == akseq::codec::akao::SourceDriver::NinSnes ||
      sequence.driver == akseq::codec::akao::SourceDriver::SuzukiSnes) {
    const NinSpcLanes state = deriveNinSpcLanes(sequence, track);
    std::vector<EffectRackEntry> rows;
    const auto addRow = [&rows](EffectKind kind, bool inUse, bool on) {
      EffectRackEntry row;
      row.kind = kind;
      row.inUse = inUse;
      row.on = on;
      rows.push_back(row);
    };
    addRow(EffectKind::Volume, state.volumeUsed, state.volumeUsed);
    addRow(EffectKind::Pan, state.panUsed, state.panUsed);
    addRow(EffectKind::VibratoDepth, state.vibratoUsed, state.vibratoOn);
    addRow(EffectKind::TremoloDepth, state.tremoloUsed, state.tremoloOn);
    addRow(EffectKind::ReverbDepth, state.echoUsed, state.echoOn);
    addRow(EffectKind::PitchWheel, state.pitchUsed, state.pitchUsed);
    return rows;
  }
  // THE NEVERLAND/LUFIA ROWS ARE THE EFFECTS ITS DRIVER CAN EXPRESS — and which those are depends on the
  // game: Lufia 1 has no `$FF 15..18` LFO commands at all (docs/179 §3.3), so a Vibrato/Tremolo row there
  // could only ever be a tab that cannot be true. No ADSR row for either: the driver's `$FF 0B..0E` /
  // `$FF 08..0B` commands exist in the stream but `lufiaToAkao` emits none of them, so a tab would draw a
  // value the audio never uses (the honest refusal is in the header and docs/182).
  if (sequence.driver == akseq::codec::akao::SourceDriver::LufiaSnes) {
    const LufiaLanes state = deriveLufiaLanes(sequence, track);
    std::vector<EffectRackEntry> rows;
    const auto addRow = [&rows](EffectKind kind, bool inUse, bool on) {
      EffectRackEntry row;
      row.kind = kind;
      row.inUse = inUse;
      row.on = on;
      rows.push_back(row);
    };
    addRow(EffectKind::Volume, state.volumeUsed, state.volumeUsed);
    addRow(EffectKind::Pan, state.panUsed, state.panUsed);
    if (isLufia2Document(sequence)) {
      addRow(EffectKind::VibratoDepth, state.vibratoUsed, state.vibratoOn);
      addRow(EffectKind::TremoloDepth, state.tremoloUsed, state.tremoloOn);
    }
    addRow(EffectKind::ReverbDepth, state.echoUsed, state.echoOn);
    addRow(EffectKind::PitchWheel, state.pitchUsed, state.pitchUsed);
    return rows;
  }
  // One row per effect, always, so the rack can ADD one as well as switch one off. A rack that listed
  // only what a track already used could never be the place a user reaches to add an effect.
  // THE CUTOFF/RESONANCE ROWS ARE GATED, not always listed (2026-11-28): AKAO itself has no per-voice filter, so
  // a song from FF7/FF8/FF9/FFT, the SNES families, the NES or the GameCube must not be offered a tab it cannot
  // carry. Only a source that STATES a filter gets the two rows - Impulse Tracker and Conker's N64 driver.
  const EffectKind kinds[] = {EffectKind::Volume,       EffectKind::Pan,
                              EffectKind::VibratoDepth, EffectKind::TremoloDepth,
                              EffectKind::ReverbDepth,  EffectKind::Adsr,
                              EffectKind::Velocity,     EffectKind::SampleOffset,
                              EffectKind::Slur,         EffectKind::Legato,
                              EffectKind::PitchWheel,   EffectKind::Sustaining,
                              EffectKind::Crossfade,    EffectKind::PitchMod,
                              EffectKind::Noise,        EffectKind::Sustain};
  const bool carriesFilter = filterCapability != FilterCapability::Unsupported;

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
  bool cutoffSeen = false;
  bool cutoffOn = false;
  bool resonanceSeen = false;
  bool resonanceOn = false;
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
        // THE TRACKER FILTER (docs/221). The two parameters are continuous, so `on` is simply "the track
        // commands it": there is no off command in IT - a cutoff of 127 and a resonance of 0 are the
        // bypass values, but an explicit 127 still means the track touched the filter.
        case akseq::codec::akao::kFilterCutoffOpcode:
          cutoffSeen = true;
          cutoffOn = true;
          break;
        case akseq::codec::akao::kFilterResonanceOpcode:
          resonanceSeen = true;
          resonanceOn = true;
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
      case EffectKind::Cutoff:
        row.inUse = cutoffSeen;
        row.on = cutoffOn;
        break;
      case EffectKind::Resonance:
        row.inUse = resonanceSeen;
        row.on = resonanceOn;
        break;
      case EffectKind::LfoRate:
      case EffectKind::Portamento:
        // The Capcom V3 rack builds these rows itself; the AKAO path never sees them.
        row.inUse = false;
        row.on = false;
        break;
      case EffectKind::Count:
        break;
    }
    rows.push_back(row);
  }
  // THE TRACKER FILTER, ONLY FOR A SOURCE THAT STATES ONE (2026-11-28): appended after the shared table so the
  // two rows exist exactly when the driver can carry them. A document imported from Impulse Tracker or Conker
  // gets them; every other family is truncated, which is the user's ruling ("other music systems ... should
  // probably be truncated").
  if (carriesFilter) {
    for (const EffectKind kind : {EffectKind::Cutoff, EffectKind::Resonance}) {
      EffectRackEntry row;
      row.kind = kind;
      row.inUse = kind == EffectKind::Cutoff ? cutoffSeen : resonanceSeen;
      row.on = kind == EffectKind::Cutoff ? cutoffOn : resonanceOn;
      rows.push_back(row);
    }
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
      // 0xF8 AlternateVoiceOn takes ONE operand - the release rate the Player latches for the alternate
      // voice (`player.cpp`: `releaseRate = cue.a & 0x1F`). The table had this as a bare byte, which is a
      // width error: the decoder would read the NEXT byte as this operand and the track would desync from
      // there on. 10 is the editor's default release rate; the switch page edits the command as a typed
      // node if the user wants another.
      events.push_back(EffectEvent{0xF8, {10, 0, 0}, 1, "AlternateVoiceOn"});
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
    // THE TRACKER FILTER (docs/221). A cutoff/resonance value is the parameter itself; "on" is the value
    // that makes the filter audible without closing it completely (cutoff mid-range, resonance off).
    case EffectKind::Cutoff:
      events.push_back(EffectEvent{akseq::codec::akao::kFilterCutoffOpcode, {64, 0, 0}, 1,
                                   "FilterCutoff"});
      break;
    case EffectKind::Resonance:
      events.push_back(EffectEvent{akseq::codec::akao::kFilterResonanceOpcode, {0, 0, 0}, 1,
                                   "FilterResonance"});
      break;
    case EffectKind::LfoRate:
    case EffectKind::Portamento:
      // Capcom V3 commands; the AKAO add-event path never writes them.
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
    // THE TRACKER FILTER (docs/221). "Off" means the bypass values the IT documentation names: cutoff
    // fully open (127) and no resonance (0). These are values, not a switch, which is why the rack's
    // Cutoff/Resonance pages are continuous pages and never show a switch.
    case EffectKind::Cutoff:
      events.push_back(EffectEvent{akseq::codec::akao::kFilterCutoffOpcode, {127, 0, 0}, 1,
                                   "FilterCutoff"});
      break;
    case EffectKind::Resonance:
      events.push_back(EffectEvent{akseq::codec::akao::kFilterResonanceOpcode, {0, 0, 0}, 1,
                                   "FilterResonance"});
      break;
    case EffectKind::Volume:
    case EffectKind::Pan:
    case EffectKind::Adsr:
    case EffectKind::Velocity:
    case EffectKind::LfoRate:
    case EffectKind::Portamento:
      // An absolute level or envelope parameter has no off event; switching it off would mean deleting the
      // automation, which is a different edit from "stop the effect here". Empty rather than pretending.
      break;
    case EffectKind::Count:
      break;
  }
  return events;
}

// =============================================================================================
// THE RACK'S ONE VOCABULARY (2026-11-06 note-tools audit)
// =============================================================================================
//
// See the header for the defect this closes: the rack's add path, its page insert gesture and its tab
// delete each carried a private opcode table, and two of the three were not AKAO VERSION_1_0's. These
// three functions are the rest of the switch pages' table (`effectOnEvents`/`effectOffEvents` above),
// so every path the user reaches an effect through now reads the same source of truth.

std::vector<EffectEvent> effectInsertEvents(EffectKind kind, int program) {
  switch (kind) {
    case EffectKind::VibratoDepth:
      // ARMING vibrato is the three-operand 0xB4 (delay, rate, shape). The operands are the editor's own
      // documented defaults - no delay, rate 32, shape 0 - which the modulation page edits. This is the
      // command that makes the tab exist; there is no separate "depth only" on-command in the format.
      return {EffectEvent{0xB4, {0, 32, 0}, 3, "Vibrato"}};
    case EffectKind::TremoloDepth:
      return {EffectEvent{0xB8, {0, 32, 0}, 3, "Tremolo"}};
    case EffectKind::Adsr:
    case EffectKind::Velocity:
    case EffectKind::Count:
      // No single command creates these; see the header. A caller must report it, never invent one.
      return {};
    default:
      return effectOnEvents(kind, program);
  }
}

bool effectValueEvent(EffectKind kind, int value, int slideTicks, EffectEvent* out) {
  if (out == nullptr) return false;
  const int v = std::clamp(value, 0, 127);
  switch (kind) {
    case EffectKind::Volume:
      *out = EffectEvent{0xA3, {static_cast<std::uint8_t>(v), 0, 0}, 1, "Volume"};
      return true;
    case EffectKind::Pan:
      *out = EffectEvent{0xAA, {static_cast<std::uint8_t>(v), 0, 0}, 1, "Pan"};
      return true;
    case EffectKind::PitchWheel: {
      // 0xA4 PitchSlide takes (length in ticks, signed semitones). The same pair the page's own node
      // editor writes, so an inserted point and an edited one carry the same event shape.
      const std::uint8_t length = static_cast<std::uint8_t>(std::clamp(slideTicks, 1, 255));
      *out = EffectEvent{0xA4, {length, static_cast<std::uint8_t>(value & 0xFF), 0}, 2, "PitchSlide"};
      return true;
    }
    case EffectKind::VibratoDepth:
      *out = EffectEvent{0xB5, {static_cast<std::uint8_t>(v), 0, 0}, 1, "VibratoDepth"};
      return true;
    case EffectKind::TremoloDepth:
      *out = EffectEvent{0xB9, {static_cast<std::uint8_t>(v), 0, 0}, 1, "TremoloDepth"};
      return true;
    // THE TRACKER FILTER (docs/221): one operand, the tracker's own 0..127 value.
    case EffectKind::Cutoff:
      *out = EffectEvent{akseq::codec::akao::kFilterCutoffOpcode, {static_cast<std::uint8_t>(v), 0, 0}, 1,
                         "FilterCutoff"};
      return true;
    case EffectKind::Resonance:
      *out = EffectEvent{akseq::codec::akao::kFilterResonanceOpcode,
                         {static_cast<std::uint8_t>(v), 0, 0}, 1, "FilterResonance"};
      return true;
    default:
      return false;
  }
}

bool effectOpcodeMatches(EffectKind kind, std::uint8_t opcode) noexcept {
  switch (kind) {
    case EffectKind::Volume:
      return opcode == 0xA3 || opcode == 0xA8 || opcode == 0xA9;
    case EffectKind::Pan:
      return opcode == 0xAA || opcode == 0xAB || (opcode >= 0xBC && opcode <= 0xBE);
    case EffectKind::VibratoDepth:
      return opcode == 0xB4 || opcode == 0xB5 || opcode == 0xB6 || opcode == 0xDD;
    case EffectKind::TremoloDepth:
      return opcode == 0xB8 || opcode == 0xB9 || opcode == 0xBA || opcode == 0xDE;
    case EffectKind::ReverbDepth:
      return opcode == 0xC2 || opcode == 0xC3 || opcode == 0xEA || opcode == 0xEB;
    case EffectKind::Adsr:
      return (opcode >= 0xAD && opcode <= 0xB3) || opcode == 0xB7 || opcode == 0xBB ||
             opcode == 0xBF;
    case EffectKind::SampleOffset:
      return opcode == 0xF2;
    case EffectKind::Slur:
      return opcode == 0xCC || opcode == 0xCD;
    case EffectKind::Legato:
      return opcode == 0xD0 || opcode == 0xD1;
    case EffectKind::PitchWheel:
      return opcode == 0xA4 || opcode == 0xDA || opcode == 0xDB || opcode == 0xC0 ||
             opcode == 0xC1 || opcode == 0xD8 || opcode == 0xD9;
    case EffectKind::Sustaining:
      return opcode == 0xF8 || opcode == 0xF9;
    case EffectKind::Crossfade:
      return opcode >= 0xF4 && opcode <= 0xF7;
    case EffectKind::PitchMod:
      return opcode == 0xC6 || opcode == 0xC7 || opcode == 0xD2 || opcode == 0xD3;
    case EffectKind::Noise:
      return opcode == 0xC4 || opcode == 0xC5 || opcode == 0xAC || opcode == 0xCE ||
             opcode == 0xCF;
    case EffectKind::Sustain:
      return opcode == akseq::codec::akao::kSustainPedalOpcode;
    case EffectKind::Cutoff:
      return opcode == akseq::codec::akao::kFilterCutoffOpcode;
    case EffectKind::Resonance:
      return opcode == akseq::codec::akao::kFilterResonanceOpcode;
    case EffectKind::Velocity:
    case EffectKind::LfoRate:
    case EffectKind::Portamento:
    case EffectKind::Count:
      return false;
  }
  return false;
}
std::vector<std::uint32_t> effectEventOffsets(const Sequence& sequence, std::uint8_t track,
                                              EffectKind kind) {
  std::vector<std::uint32_t> offsets;
  if (track >= sequence.tracks.size()) return offsets;
  // THE N-SPC AND NEVERLAND DOCUMENTS ARE NOT AKAO BYTES. Their lanes come from the source driver's own
  // dialect (deriveNinSpcLanes / deriveLufiaLanes above); matching AKAO opcode numbers against them would
  // delete something else. That is sharpest for Lufia, where a short note IS a byte in FF7's range (0xC4 =
  // a short note $44, and FF7's NoiseOn) and the driver's `$F2` pan is FF7's ProgramChangeNoAttack — the
  // exact collisions the user's "misfiring opcodes" report is about.
  if (sequence.driver == akseq::codec::akao::SourceDriver::NinSnes ||
      sequence.driver == akseq::codec::akao::SourceDriver::LufiaSnes) {
    return offsets;
  }

  for (const Event& e : sequence.tracks[track].events) {
    if (e.category == Category::Note) continue;
    if (effectOpcodeMatches(kind, e.opcode)) offsets.push_back(e.offset);
  }
  return offsets;
}



// ---------------------------------------------------------------------------
// THE HUB-DRIVEN LANES (2026-11-19, docs/194 §194.21)
// ---------------------------------------------------------------------------
//
// A document whose playback is a HUB SCORE has no AKAO-shaped effect stream: the GameCube JAI import (Super Mario
// Sunshine) builds its `hub::HubScore` from the JAS banks and sequence commands, and the hub's own lanes are the
// authoritative ones - `HubControlPoint` for volume/pan/FX send, `HubVibrato` for depth, `HubPitchSlide` for bends.
// The rack used to read only the AKAO event stream, so a GC song offered NO effect tabs at all (the user's "I am
// noticing there's no velocity, volume, vibrato, pitch bend, reverb tabs or anything"). These two functions read the
// hub instead, and convert its physical units to the rack's dial units ONCE, here:
//   * levels (volume / pan / FX send) are 0..127 with 64 = centre for pan (the rack's own convention);
//   * the pitch wheel is expressed in SEMITONES (the lane draws +-12), taken as the slide's bend against the note
//     sounding at its tick - the same rule the renderer uses;
//   * vibrato depth is the hub's cents mapped onto the 0..127 depth dial (one cent per step), which is a display
//     unit: the engine renders the cents themselves.
[[nodiscard]] std::vector<EffectLane> hubEffectLanes(const akseq::hub::HubTrack& track) {
  std::vector<EffectLane> lanes;
  const auto dial = [](double normalised) {
    return static_cast<int>(std::lround(std::clamp(normalised, 0.0, 1.0) * 127.0));
  };
  // LEVEL LANES: volume, pan and the FX send all arrive as hub control points with an optional ramp.
  const auto levelLane = [&](EffectKind kind, akseq::hub::HubLevelParam param, const auto& convert) {
    EffectLane lane;
    lane.kind = kind;
    double current = param == akseq::hub::HubLevelParam::Pan ? 0.0 : 1.0;
    for (const auto& point : track.controls) {
      if (point.param != param) continue;
      if (point.fadeTicks > 0) {
        EffectPoint start;
        start.tick = point.tick;
        start.value = convert(current);
        start.rawValue = start.value;
        start.fadeStart = true;
        lane.points.push_back(start);
        EffectPoint end;
        end.tick = point.tick + point.fadeTicks;
        end.value = convert(point.value);
        end.rawValue = end.value;
        end.fadeEnd = true;
        lane.points.push_back(end);
      } else {
        EffectPoint at;
        at.tick = point.tick;
        at.value = convert(point.value);
        at.rawValue = at.value;
        lane.points.push_back(at);
      }
      current = point.value;
    }
    if (!lane.points.empty()) lanes.push_back(std::move(lane));
  };
  levelLane(EffectKind::Volume, akseq::hub::HubLevelParam::Volume,
            [&](double level) { return dial(level); });
  levelLane(EffectKind::Pan, akseq::hub::HubLevelParam::Pan,
            [&](double pan) { return dial((std::clamp(pan, -1.0, 1.0) + 1.0) * 0.5); });
  levelLane(EffectKind::ReverbDepth, akseq::hub::HubLevelParam::ReverbSend,
            [&](double send) { return dial(send); });
  // VIBRATO DEPTH: the hub states cents; the dial is 0..127.
  {
    EffectLane lane;
    lane.kind = EffectKind::VibratoDepth;
    for (const auto& vibrato : track.vibratos) {
      EffectPoint point;
      point.tick = vibrato.tick;
      point.value = static_cast<int>(std::lround(std::clamp(vibrato.depthCents, 0.0, 127.0)));
      point.rawValue = point.value;
      lane.points.push_back(point);
      if (vibrato.rateHz > 0.0) lane.banded = true;
    }
    if (!lane.points.empty()) lanes.push_back(std::move(lane));
  }
  // VELOCITY: the hub notes carry the source's own velocity (a GC note names it per note; 1.0 is the default),
  // so the tab shows real per-note levels instead of the editor side table.
  {
    EffectLane lane;
    lane.kind = EffectKind::Velocity;
    for (const auto& note : track.notes) {
      EffectPoint point;
      point.tick = note.startTick;
      point.value = static_cast<int>(std::lround(std::clamp(note.velocity, 0.0, 1.0) * 127.0));
      point.rawValue = point.value;
      lane.points.push_back(point);
    }
    if (!lane.points.empty()) lanes.push_back(std::move(lane));
  }
  // PITCH WHEEL: a slide's bend in semitones against the note sounding at its tick (the renderer's own rule).
  {
    EffectLane lane;
    lane.kind = EffectKind::PitchWheel;
    for (const auto& slide : track.slides) {
      double base = 60.0;
      for (const auto& note : track.notes) {
        if (note.startTick <= slide.tick) base = note.pitch;
      }
      EffectPoint point;
      point.tick = slide.tick;
      point.value = static_cast<int>(std::lround(std::clamp(slide.endPitch - base, -12.0, 12.0)));
      point.rawValue = point.value;
      lane.points.push_back(point);
    }
    if (!lane.points.empty()) lanes.push_back(std::move(lane));
  }
  return lanes;
}

// THE RACK ROWS for a hub track, in the rack's fixed order. A row is in use exactly when its lane has points; the
// switch-style `on` is the last point's value being non-zero (the rack's convention for a level lane).
[[nodiscard]] std::vector<EffectRackEntry> hubEffectRack(const akseq::hub::HubTrack& track) {
  const std::vector<EffectLane> lanes = hubEffectLanes(track);
  std::vector<EffectRackEntry> rows;
  for (const EffectKind kind : {EffectKind::Volume, EffectKind::Pan, EffectKind::VibratoDepth,
                                EffectKind::ReverbDepth, EffectKind::PitchWheel, EffectKind::Velocity}) {
    EffectRackEntry row;
    row.kind = kind;
    for (const EffectLane& lane : lanes) {
      if (lane.kind != kind || lane.points.empty()) continue;
      row.inUse = true;
      row.on = lane.points.back().value != 0;
      break;
    }
    rows.push_back(row);
  }
  return rows;
}

}  // namespace akseq::edit
