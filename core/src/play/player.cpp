#include "akseq/chip/snes_noise.h"  // the S-DSP noise clock law: an exact APU rate, not a PSX clock
#include "akseq/play/lfo_forms.h"
#include "akseq/play/player.h"

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace akseq::play {
namespace {

// THE MODULATION STEP. Vibrato is a waveform and has to be sampled often enough to be one: 64 frames
// at 44.1 kHz is 1.45 ms, which is 0.7% of the period of even a 20 Hz rate. The render loop only
// takes steps this short while something is actually modulating.
//
// THE VALUE LIVES IN THE HEADER now (`Player::kModulationStepFrames`) because the MCP layer needs it to
// interpret a pitch trajectory: a value that moves once per 64 frames is quantised, and a caller that
// assumed per-frame movement would read aliasing as noise. Defined once there and aliased here, so the two
// cannot drift.
constexpr std::size_t kModulationStep = Player::kModulationStepFrames;

using codec::akao::Category;
using codec::akao::Event;
using codec::akao::Sequence;
using chip::spu::VoiceVolume;

constexpr unsigned kBlocksPerCycle = 8;
constexpr unsigned kCycleSamples = kBlocksPerCycle * 28;  // 224 samples per waveform cycle
constexpr std::uint32_t kBankStartBlock = 0x100;          // byte 0x1000, the usual sample area
constexpr std::uint8_t kLoopStartFlag = 0x04;             // flags bit 2
constexpr std::uint8_t kLoopEndRepeatFlags = 0x03;        // flags bits 0 and 1
constexpr std::int32_t kVolumeUnity = 0x3FFF;             // per spu_voice.h

// PER-NOTE VELOCITY AS THE MEASURED f() RATIO (docs/123 §123.4): the real driver feeds
// velocity, volume and expression through ONE function — VOLL = f(vel)·f(vol)·f(expr)/f(127)²,
// f(x) ≈ 43.02x + 42 for x>0 (residual ≤2 LSB), f(0)=0, f(127)=5505 — all three inputs agree
// exactly on the measured points. This returns the RATIO f(vel)/f(127), so 127 is exactly
// unity (a full-velocity note under the lane is bit-identical to lane-off output) and 0 is
// silence, the driver's own answer for a zero-velocity note.
double velocityScalar(int vel) noexcept {
  if (vel <= 0) return 0.0;
  if (vel >= 127) return 1.0;
  return (43.02 * static_cast<double>(vel) + 42.0) / (43.02 * 127.0 + 42.0);
}

// A modulation start time, in seconds, for an LFO that has been ARMED BUT HAS NOT PLAYED A NOTE YET.
// The start is `noteOn + delay`, and there is no note-on to count from, so no delay has begun: an
// armed-and-unplayed vibrato must modulate nothing. Large enough that every `seconds - start` the
// render ever computes is negative, and finite so no arithmetic here sees an infinity.
constexpr double kModulationNeverStarted = 1.0e18;

// A waveform as a fraction in [-1, 1]. Six shapes so different programs are audibly different.
double shape(int which, double x) {
  switch (which % 6) {
    case 0: return std::sin(2.0 * 3.14159265358979323846 * x);
    case 1: return 1.0 - 4.0 * std::fabs(x - 0.5);                       // triangle
    case 2: return 2.0 * x - 1.0;                                        // saw
    case 3: return x < 0.5 ? 1.0 : -1.0;                                 // square
    case 4: return x < 0.25 ? 1.0 : -1.0;                                // pulse
    default: {
      const double a = std::sin(2.0 * 3.14159265358979323846 * x);
      const double b = std::sin(4.0 * 3.14159265358979323846 * x);
      return 0.75 * a + 0.25 * b;                                        // brighter
    }
  }
}

// The 4-bit signed value the decoder will produce at position `index` of waveform `which`.
std::int8_t nibbleAt(int which, unsigned index) {
  const double x = static_cast<double>(index) / static_cast<double>(kCycleSamples);
  long value = std::lround(7.0 * shape(which, x));
  if (value > 7) value = 7;
  if (value < -8) value = -8;
  return static_cast<std::int8_t>(value);
}

// Envelope registers for the six preview instruments, chosen to be audibly distinct: two pads, an
// organ, a plucked shape and two percussive ones. These are our own values, not FF7's.
chip::spu::EnvelopeRegister adsrFor(std::size_t which) {
  chip::spu::EnvelopeRegister r{};
  switch (which % 6) {
    case 0:  // slow pad
      r.attackShift = 12; r.attackStep = 2; r.decayShift = 6; r.sustainLevel = 10; r.releaseShift = 12;
      break;
    case 1:  // medium pad
      r.attackShift = 10; r.attackStep = 2; r.decayShift = 5; r.sustainLevel = 8; r.releaseShift = 10;
      break;
    case 2:  // organ: near-instant attack, long sustain
      r.attackShift = 6; r.attackStep = 3; r.decayShift = 4; r.sustainLevel = 14; r.releaseShift = 9;
      break;
    case 3:  // plucked
      r.attackShift = 5; r.attackStep = 3; r.decayShift = 3; r.sustainLevel = 6; r.releaseShift = 8;
      break;
    case 4:  // percussive
      r.attackShift = 4; r.attackStep = 3; r.decayShift = 2; r.sustainLevel = 2; r.releaseShift = 7;
      break;
    default:  // short blip
      r.attackShift = 4; r.attackStep = 3; r.decayShift = 2; r.sustainLevel = 0; r.releaseShift = 6;
      break;
  }
  return r;
}

}  // namespace

const std::vector<PreviewInstrument>& previewInstruments() noexcept {
  static const std::vector<PreviewInstrument> instruments = [] {
    static const char* names[] = {"sine", "triangle", "saw", "square", "pulse", "bright"};
    std::vector<PreviewInstrument> out;
    for (std::size_t i = 0; i < 6; ++i) {
      PreviewInstrument inst;
      inst.name = names[i];
      inst.startBlock = kBankStartBlock + static_cast<std::uint32_t>(i) * kBlocksPerCycle;
      inst.cycleSamples = kCycleSamples;
      inst.adsr = adsrFor(i);
      out.push_back(inst);
    }
    return out;
  }();
  return instruments;
}

void uploadPreviewBank(chip::spu::Ram& ram) noexcept {
  const auto& instruments = previewInstruments();
  for (std::size_t which = 0; which < instruments.size(); ++which) {
    const PreviewInstrument& inst = instruments[which];
    for (unsigned block = 0; block < kBlocksPerCycle; ++block) {
      std::uint8_t bytes[16]{};
      // Filter 0 and shift 0: the decoder's output is exactly nibble << 12, so the waveform written
      // here is the waveform heard. That makes this bank checkable by reading it back.
      bytes[0] = 0x00;
      std::uint8_t flags = 0;
      if (block == 0) flags |= kLoopStartFlag;                       // record the repeat address
      if (block + 1 == kBlocksPerCycle) flags |= kLoopEndRepeatFlags;  // loop end, repeat
      bytes[1] = flags;
      for (unsigned k = 0; k < 14; ++k) {
        const unsigned n0 = block * 28 + k * 2;
        const unsigned n1 = n0 + 1;
        const auto hi = static_cast<std::uint8_t>(nibbleAt(static_cast<int>(which), n0) & 0x0F);
        const auto lo = static_cast<std::uint8_t>(nibbleAt(static_cast<int>(which), n1) & 0x0F);
        bytes[2 + k] = static_cast<std::uint8_t>((hi << 4) | lo);
      }
      ram.writeFileBlock(inst.startBlock + block, bytes);
    }
  }
}

std::uint16_t pitchFor(int key, const PreviewInstrument& instrument,
                       unsigned sampleRate) noexcept {
  if (instrument.cycleSamples == 0) return chip::spu::kPitchUnity;
  const double unityHz = static_cast<double>(sampleRate) / static_cast<double>(instrument.cycleSamples);
  const double noteHz = 440.0 * std::pow(2.0, (static_cast<double>(key) - 69.0) / 12.0);
  long value = std::lround(static_cast<double>(chip::spu::kPitchUnity) * (noteHz / unityHz));
  if (value < 1) value = 1;
  if (value >= chip::spu::kPitchMax) value = chip::spu::kPitchMax - 1;
  return static_cast<std::uint16_t>(value);
}

Player::Player(const Sequence& sequence, const PlayerOptions& options) {
  // -1 is "no override", so the song's own volume and pan drive everything until the user moves a
  // control.
  for (auto& g : gainOverride_) g.store(-1, std::memory_order_relaxed);
  for (auto& p : panOverride_) p.store(-1, std::memory_order_relaxed);
  // THE CHANNEL-ALLOCATION POLICY COMES FROM THE OUTPUT DRIVER (docs/83 §3): FF8/FF9 ask for
  // `LowestPriority`, FF7 for `OneToOne`. The default keeps every existing caller byte-identical.
  allocationPolicy_ = options.allocation;
  pitchRange_ = options.pitchRange;
  unboundedPitch_ = options.unboundedPitch;
  // THE CHIP'S PMON LAW FOLLOWS THE SOURCE (see PlayerOptions::snesPitchModulation): one flag, one depth
  // trim, shared by every S-DSP-family source as the user asked, and off by default so a PSX or NES render
  // is byte-identical to before.
  chip_.snesPitchModulation = options.snesPitchModulation;
  chip_.snesPitchModulationScalePercent = options.snesPitchModulationScalePercent;
  // AND THE S-DSP DRIVER'S OWN PITCH-SLIDE SHAPE for a converted slide. Off by default: an FF7/PSX
  // sequence keeps the historical linear-in-sixteenths ramp byte-identically (snesAdditiveSlideSeries).
  snesAdditivePitchSlide_ = options.snesAdditivePitchSlide;
  // AND THE FF5-CLASS DRIVER'S VIBRATO DEPTH RAMP (PlayerOptions::ff5VibratoDepthRamp, docs/175 WP-D).
  ff5VibratoDepthRamp_ = options.ff5VibratoDepthRamp;
  // THE REVERB-HARDWARE GATE (driver.h's driverSupportsReverb, set by the shell from the chosen output
  // driver). False makes every reverb cue inert — the `it` module and the NDS rows have no reverb unit,
  // so a send event must not be able to enable one (the user's 2026-11-06 item 1).
  reverbSupported_ = options.reverbSupported;
  for (auto& track : voiceTrack_) track.store(0xFF, std::memory_order_relaxed);
  for (auto& steals : voiceSteals_) steals.store(0, std::memory_order_relaxed);
  sampleRate_ = options.sampleRate;
  // TELL THE CHIP THE RATE THE CALLER ACTUALLY CONSUMES, and this line is LOAD-BEARING, not tidiness.
  //
  // The chip's default output rate is `spu::kDefaultOutputRate` = 48000 (spu_rate.h), while
  // `PlayerOptions::sampleRate` defaults to 44100 - which is what psfinfo, the tests and this app's
  // playback path actually consume. The ADSR envelope and the noise frame step are hardware WALL-CLOCK
  // quantities, so the chip clocks its native 44100 Hz against `outputRate` rather than ticking once per
  // output frame. Left unset, every ADSR segment runs 48000/44100 = 8.81% fast: an attack that reaches
  // the ceiling in 8192 frames at 44100 takes 8917 at 48000 (8916.5 expected).
  //
  // `oversample` is deliberately NOT left to the chip's default here any more, and the reason is the
  // quality switch rather than a change of mind about hard-coding: `RenderQuality::Faithful` keeps the
  // 2x the shipped renders already use (so every pinned render stays byte-identical), while `High`
  // asks for the 4x the decimator's 127-tap filter set was designed for. The interpolation upgrade is
  // the larger part of the improvement; the extra oversampling keeps the chip's own 16-bit saturation
  // from folding back into the band on loud passages.
  chip_.outputRate = options.sampleRate;
  chip_.oversample = options.quality == RenderQuality::High ? 4u : 2u;
  chip_.interpolation = options.quality == RenderQuality::High ? chip::spu::Interpolation::Sinc
                                                              : chip::spu::Interpolation::Hardware;
  // Build the sinc bank on the calling thread, before any audio callback can reach it: the table is a
  // ~98 KB windowed sinc computed once, and paying for it inside the first render would be an audible
  // gap at the start of the first High-quality song.
  if (options.quality == RenderQuality::High) (void)chip::spu::sincBank();
  // The reverb send scratch bus is allocated ONCE, here, so the render path only ever writes into it.
  // See the member's comment for why it is not an inline array.
  reverbSendBus_.assign(kReverbSendChunkFrames * 2, 0);
  // AND THE SECOND CORE'S BUS, for the SPU2 profile. Allocated here for the same reason (no
  // allocation on the audio path); only a `useSpu2Reverb_` session ever passes it to the chip.
  reverbSendBusCore1_.assign(kReverbSendChunkFrames * 2, 0);
  isOwa_ = (sequence.id == 82);
  // HOW MANY TRACKS THIS PLAYER RUNS. The ceiling is the OUTPUT DRIVER's allocation policy, not one
  // number: `LowestPriority` (FF8/FF9) is a dynamic allocator, so the music may be written in the model's
  // full 32 parts and every note competes for the same 24 voices (docs/78 §78.3.1, docs/82 §82.3.1).
  // `OneToOne` (FF7) keeps the old clamp to the voice count: that driver sounds one static channel per
  // track, so track 25 has no channel to own. The user's instruction is exactly this distinction —
  // "we need to ensure that we use the dynamic channel priority ... keeping the tracks".
  //
  // AND THE DRIVER'S OWN VOICE COUNT CAPS THE ONE-TO-ONE CASE (the user's 2026-10-18 report: an SNES target
  // must sound like the S-DSP's eight voices, not the PlayStation's 24). A converted 16-track FF7 song played
  // with an FF4/FF5/FF6 target therefore sounds its first eight tracks — the same eight the exported `.spc`
  // would carry — and the strip's red 9-24 cells say which ones are not sounded.
  //
  // UNSET MEANS PS1, NOT "EVERY VOICE THE CHIP HAS": since kVoiceCount became 48 (the two-core PS2
  // profile), falling through to it would silently double every unset caller's capacity — the 25th
  // dynamic note stopped being refused and overlay layers grew past the 24 the tests (and every PS1
  // session) count on. A PS2 session sets `hardwareVoices` explicitly from its profile (48).
  const std::size_t hardwareVoiceCeiling =
      options.hardwareVoices > 0
          ? std::min<std::size_t>(static_cast<std::size_t>(options.hardwareVoices), chip::spu::kVoiceCount)
          : static_cast<std::size_t>(config::kPs1Profile.voices);
  // KEPT FOR THE SECOND-VOICE PATHS. `trackCeiling` below clamps the TRACKS; the 0xF4 overlay layer and
  // the 0xF8 alternate voice are allocated by their own mechanisms in `apply`/the render and must be
  // clamped to the same ceiling, or a converted FF7 song under an FF4/FF5/FF6 target still keys the
  // PlayStation engine's voices 8..23 that the S-DSP does not have.
  hardwareVoiceCeiling_ = hardwareVoiceCeiling;
  const std::size_t trackCeiling =
      allocationPolicy_ == config::ChannelAllocation::LowestPriority
          ? static_cast<std::size_t>(codec::akao::kMaxModelTracks)
          : hardwareVoiceCeiling;
  const std::size_t trackCount = std::min<std::size_t>(sequence.tracks.size(), trackCeiling);
  tracks_ = trackCount;
  modulation_.assign(trackCount, Modulation{});
  // -1 is "this track has not keyed since the song started", the same sentinel the modulation uses for
  // `noteOnSeconds`. A snapshot of a track that has not played must say so rather than report key 0, which
  // is a real key (C-1) and would read as a defect.
  lastNoteKeyOfTrack_.assign(trackCount, -1);
  noiseSplitOfTrack_.assign(trackCount, -1);
  noiseZoneShiftOfTrack_.assign(trackCount, 0);
  voiceBasePitch_.assign(trackCount, 0);
  voiceBaseLeft_.assign(trackCount, 0);
  voiceBaseRight_.assign(trackCount, 0);
  altVoiceBasePitch_.assign(trackCount, 0);
  altVoiceBaseLeft_.assign(trackCount, 0);
  altVoiceBaseRight_.assign(trackCount, 0);
  programOfTrack_.assign(trackCount, 0);
  noAttackOfTrack_.assign(trackCount, false);
  adsrOfTrack_.assign(trackCount, std::array<std::uint8_t, 8>{});
  // WHETHER A SEQUENCE ADSR EVENT HAS OVERRIDDEN THIS TRACK'S ENVELOPE SINCE THE LAST PROGRAM CHANGE.
  //
  // This exists because the PREVIEW path used to ignore the track's fields entirely: its note-on composed
  // `inst.adsr` (the synthetic instrument's own register) and the ADSR cue handler bailed out entirely when
  // no bank was loaded (`if (!bank_ || bank_->empty()) break;`). So an FF6 import played WITHOUT a sample
  // bank -- which is exactly what a ROM import is when no FF7 image is open -- had every slot envelope
  // silently dropped, while the same sequence exported to a PSF DID carry it. The user's report, verbatim:
  // "even the pizz envelopes are still not working". A bank is not required for the sequence to shape its
  // own envelope; it is required only for the articulation's DEFAULT fields.
  adsrOverrideOfTrack_.assign(trackCount, false);
  if (options.bank && !options.bank->empty()) {
    // Seed every track from articulation 0, which is the program the tracks start on.
    for (std::size_t i = 0; i < trackCount; ++i) adsrOfTrack_[i] = options.bank->articulations[0].adsrFields;
  }
  voiceOfTrack_.resize(trackCount);
  gainOfTrack_.assign(trackCount, kVolumeUnity);
  panOfTrack_.assign(trackCount, 64);
  // NO TRACK SENDS TO THE REVERB UNTIL ITS OWN 0xC2 SAYS SO, which is the cleared EON the conversion's
  // tracks 5/6 rely on (they open with a 0xC3). Sized here so the cue handler and the getter never have
  // to grow it mid-render.
  reverbOnOfTrack_.assign(trackCount, false);
  // IN DYNAMIC MODE A TRACK HAS NO VOICE UNTIL ITS FIRST NOTE IS ALLOCATED ONE, exactly as the measured
  // drivers keep `track+0xF4` / `track+0x118` at 24 until the allocator grants a voice. Seeding the
  // identity here would let a Program or Volume cue for a track that has not played yet write into a
  // voice another track has already been granted, so the identity seed is a OneToOne fact only.
  if (allocationPolicy_ == config::ChannelAllocation::LowestPriority) {
    for (std::size_t i = 0; i < trackCount; ++i) voiceOfTrack_[i] = 0xFF;
  } else {
    for (std::size_t i = 0; i < trackCount; ++i) voiceOfTrack_[i] = static_cast<std::uint8_t>(i);
  }
  // THE OVERLAY LAYER STARTS CLOSED ON EVERY TRACK. 0xF4 is the only thing that opens one, so a song
  // without it - which is every song in the collection except 104 Anxious Heart - takes exactly the code
  // path it took before this feature existed.
  overlayVoiceOfTrack_.assign(trackCount, kNoOverlayVoice);
  overlayProgramOfTrack_.assign(trackCount, 0);
  overlayOnOfTrack_.assign(trackCount, false);
  overlayBalanceOfTrack_.assign(trackCount, 64);

  // Check if sequence uses 0xF4 overlay voices (Anxious Heart).
  // For songs with 0xF4, primary voice allocation is on-demand so 0xF4 layers can sit at 5..9.
  // For all other songs (including Tifa's Theme), primary voices are mapped 1-to-1 to voiceOfTrack_[i] = i
  // immediately, ensuring rest-heavy tracks like Track 1 (the flute) do not lose voice 0 to earlier tracks.
  bool usesOverlay = false;
  for (const auto& tr : sequence.tracks) {
    for (const auto& ev : tr.events) {
      if (ev.opcode == 0xF4) {
        usesOverlay = true;
        break;
      }
    }
    if (usesOverlay) break;
  }

  primaryAssigned_.assign(trackCount, !usesOverlay);
  // THE ON-DEMAND CLAIM IS A ONETOONE FEATURE. In dynamic mode every note onset allocates its own voice
  // through the measured rule, so "this track's primary has been taken" is not a separate fact; marking
  // all true keeps the overlay-layer path (which tests it) working without a second claim mechanism.
  if (allocationPolicy_ == config::ChannelAllocation::LowestPriority) {
    primaryAssigned_.assign(trackCount, true);
  }
  // The reserved-voice cursor is FF9's mechanism, and it is the OUTPUT driver's choice - see the option.
  reservedVoiceCursor_ = options.reservedVoiceCursor;
  noiseOfTrack_.assign(trackCount, false);
  pitchModOfTrack_.assign(trackCount, false);
  pmonSourceOfTrack_.assign(trackCount, false);
  pendingLayerKey_.assign(trackCount, -1);
  pendingLayerVoice_.assign(trackCount, kNoOverlayVoice);
  overlayDisabled_ = options.disableOverlay;
  directArticulation_ = options.directArticulation;
  // ---- POLYPHONIC TRACKS (FFX / SQUARE-PS2) -------------------------------------------------------
  // Cached from the option so the render path reads one bool; the per-track
  // active-note list is sized here alongside the other per-track state.
  polyphonicTracks_ = options.polyphonicTracks;
  sustainEnabled_ = options.sustainEnabled;
  activeNotesOfTrack_.assign(trackCount, {});
  // Sustain pedal state, sized with the track state (render-time; see setSustainEnabled).
  pedalDownOfTrack_.assign(trackCount, false);
  pedalHeldVoices_.assign(trackCount, {});
  // ---- PER-NOTE VELOCITY LANE (ffx/it output only; user directive 2026-10-24) ---------------------
  noteVelocityLane_ = options.noteVelocityLane;
  velocityOfVoice_.fill(127);  // unity: every voice starts as if vel=127 until a key-on says otherwise
  // ---- THE SESSION'S REVERB UNIT (item 5) ----------------------------------------------------------
  useSpu2Reverb_ = options.useSpu2Reverb;

  alternateVoiceOfTrack_.assign(trackCount, kNoAlternateVoice);
  alternateOnOfTrack_.assign(trackCount, false);
  nextNoteUseAlternateOfTrack_.assign(trackCount, true);
  alternateReleaseOfTrack_.assign(trackCount, 0);
  lastNoteVoiceOfTrack_.assign(trackCount, 0);

  // Allocate alternate voices for tracks that use 0xF8 (starting after primary tracks)
  std::size_t nextAltVoice = trackCount;
  // BOUND BY `trackCount`, NOT BY THE SEQUENCE: a 32-track model in a OneToOne session is clamped to 24
  // (the ceiling above), and this table is sized to the clamp. Walking `sequence.tracks` would write past
  // the end of `alternateVoiceOfTrack_` for a dynamic song opened under the FF7 driver.
  for (std::size_t t = 0; t < trackCount; ++t) {
    bool hasAlt = false;
    for (const auto& ev : sequence.tracks[t].events) {
      if (ev.opcode == 0xF8) {
        hasAlt = true;
        break;
      }
    }
    if (hasAlt && nextAltVoice < hardwareVoiceCeiling_) {
      alternateVoiceOfTrack_[t] = static_cast<std::uint8_t>(nextAltVoice++);
    }
  }

  drumKitOfTrack_.assign(trackCount, -1);
  // Drum kits (0xEC). The operand is a relative offset, computed from the byte AFTER its two
  // operands, to a kit in the same overlay as the sequence - not in the sample bank, which is why
  // the flattened image is needed here. Parse each distinct kit once; several DrumOn events in one
  // song routinely point at the same kit.
  if (!options.image.empty()) {
    for (const auto& track : sequence.tracks) {
      for (const auto& e : track.events) {
        if (e.opcode != 0xEC) continue;
        const auto rel = static_cast<std::int16_t>(e.raw[0] | (e.raw[1] << 8));
        const std::int64_t target = static_cast<std::int64_t>(e.offset) + 3 + rel;
        if (target < 0) continue;
        bool known = false;
        for (const auto& kit : drumKits_) {
          if (kit.target == static_cast<std::uint32_t>(target)) {
            known = true;
            break;
          }
        }
        if (known) continue;
        const std::int64_t at = static_cast<std::int64_t>(sequence.offset) + target;
        // VERSION_2 (Parasite Eve) writes six-byte records — the sixth is the record's own reverb flag.
        // The stride rides on the model so this parse cannot disagree with the model's own kit decode.
        const std::size_t stride = sequence.drumKitRecordBytes >= 5 ? sequence.drumKitRecordBytes : 5;
        if (at < 0 ||
            at + static_cast<std::int64_t>(12 * stride) > static_cast<std::int64_t>(options.image.size())) {
          continue;
        }
        DrumKit kit;
        kit.target = static_cast<std::uint32_t>(target);
        for (int k = 0; k < 12; ++k) {
          const std::size_t o = static_cast<std::size_t>(at) + static_cast<std::size_t>(k) * stride;
          DrumRecord record;
          record.articulation = options.image[o + 0];
          record.relUnityKey = options.image[o + 1];
          record.attenuation = static_cast<std::uint16_t>(options.image[o + 2] |
                                                          (options.image[o + 3] << 8));
          record.pan = static_cast<std::uint8_t>(options.image[o + 4] & 0x7F);
          if (stride >= 6) record.reverb = options.image[o + 5] != 0;
          bool allZero = true;
          for (std::size_t b = 0; b < stride; ++b) {
            if (options.image[o + b] != 0) {
              allZero = false;
              break;
            }
          }
          record.used = !allZero && !(stride >= 6 && record.articulation == 0 && record.attenuation == 0);
          kit.records[static_cast<std::size_t>(k)] = record;
        }
        drumKits_.push_back(kit);
      }
    }
  }

  bank_ = options.bank;
  if (bank_ && !bank_->empty()) {
    // Write a PS1-authentic silent looping ADPCM block at 0x0000 and 0x1000 before uploading the real
    // bank so unpopulated articulation slots never fall through into the synthetic preview sine wave.
    std::uint8_t silentBlock[chip::spu::kBlockBytes]{};
    silentBlock[1] = kLoopStartFlag | kLoopEndRepeatFlags;
    chip_.ram.writeFileBlock(0, silentBlock);
    chip_.ram.writeFileBlock(kBankStartBlock, silentBlock);
    bank_->upload(chip_.ram);  // the real samples replace any silent placeholder when spuDest overlaps
    pwmPulse_ = bank_->pwmPulse;
    // THE STREAMED-SAMPLE ANIMATIONS, copied here for the same reason as the pulse: the render thread must
    // not touch the shared bank. A bank with no measured animation leaves the vector empty and the render
    // loop does not wake for it (`hasStreamedSamples()` is the one question both places ask).
    streamedSamples_ = bank_->streamedSamples;
  } else {
    uploadPreviewBank(chip_.ram);
  }

  const std::int32_t mainLevel = static_cast<std::int32_t>(
      std::clamp(options.masterGain, 0.0, 1.0) * static_cast<double>(kVolumeUnity));
  chip_.mainVolumeLeft = mainLevel;
  chip_.mainVolumeRight = mainLevel;

  // Tempo: the FIRST Tempo event sets the rate for the whole song. Later tempo changes are NOT
  // honoured, because cues carry absolute frame positions and a mid-song tempo change would move
  // every later cue. Documented rather than silently ignored.
  //
  // An AKAO VERSION_1_0 Tempo operand is NOT a BPM. It is a 16-bit period that has to be converted
  // through the SPU clock. Formula taken from the reference implementation
  // (VGMTrans AkaoSeq::getTempoInBPM, VERSION_1_0 branch):
  //
  //   freq = 0x43D1, clock = 33868800 / 8
  //   bpm  = 60 / (ppqn * (65536 / tempo) * (freq / clock))
  //
  // which at ppqn 48 is bpm = tempo * 0.0046512, i.e. roughly tempo / 215. The operands of the 93
  // FF7 songs run 6570..41172, giving about 30..191 BPM.
  //
  // This code previously read `e.operand`, which is ONE byte. That truncated the 16-bit value, and
  // the leftover low byte happened to fall inside the old 20..400 plausibility window — so the check
  // meant to reject nonsense ACCEPTED the low byte as a BPM. 15330 (0x3BE2) was read as 226 BPM, a
  // factor of 3.2 out. Songs with a tempo event played at the wrong speed entirely.
  const double ppqn = sequence.ppqn > 0 ? static_cast<double>(sequence.ppqn) : 48.0;

  // ---- counted per-track loops, expanded BEFORE anything measures the song ------------------
  //
  // AKAO's LoopStart (0xC8) .. LoopUntil (0xC9, count) repeats its body `count` times, PER TRACK, and
  // loops NEST - the reference keeps a four-deep stack. The decoder walks each byte exactly once, which
  // is right for the MODEL and wrong for playback: a repeated phrase would sound once, and every later
  // event on that track would land early relative to the notes it has to line up with. Measured over
  // the FF7 set: 62 of 90 songs, 1225 LoopUntil events, counts from 2 to 208.
  //
  // THE WALK NOW LIVES IN `akseq::play::buildExpandedTimeline` AND IS CALLED, NOT INLINED. It was
  // lifted out verbatim - every comment below this point in that file is the history of a real defect -
  // because the EDITOR needs the same timeline: the transport, the playhead and `secondsAtTick` are all
  // in the music's time, so a view that drew the decoded ticks put its playhead somewhere the notes
  // were not as soon as it passed the first counted loop. One implementation, so the picture and the
  // audio cannot disagree about how many times a phrase plays.
  //
  // THIS RUNS BEFORE maxTick, and that ordering is the point. Deriving the song's length from the
  // un-expanded events made the timeline stop at the ORIGINAL end, so the extra passes were built and
  // then never rendered. A synthetic LoopUntil(5) reporting 3 notes exposed it; a song whose loops
  // fill it would simply have sounded short.
  timeline_ = buildExpandedTimeline(sequence);
  // A LOCAL ALIAS, not a copy. Every use below wants the unrolled events of ONE track, and each is
  // `timeline_.tracks[t].events`; spelling it out at each site is what keeps a 400,000-event expansion
  // from being duplicated into a second vector on every song load.
  const auto expandedEvents = [this](std::size_t t) -> const std::vector<Event>& {
    static const std::vector<Event> kEmpty;
    return t < timeline_.tracks.size() ? timeline_.tracks[t].events : kEmpty;
  };

  // The song's length, from the EXPANDED timeline - the extra passes are part of the music. Read off
  // the timeline the walk returned rather than re-scanned here: it is the same maximum over the same
  // events, and computing it twice is a second place for the two to disagree.
  // THE SONG'S DECLARED LENGTH IS THE MUSIC'S OWN LENGTH, NOT THE PADDED TIMELINE'S.
  //
  // `timeline_.lastTick` is the maximum over the EXPANDED events, and for a song with an infinite track
  // loop the expansion pads that track out to `musicLastTick` and then cuts the padding at the event
  // boundary -- so a note that STARTS just before the cut can extend a little past it, and `lastTick` ends
  // up a few dozen ticks longer than the music. That overhang is not music; it is the cut's own edge.
  //
  // MEASURED on `218 The Silent Beyond` after the FF5 true-start fix: the model's one pass ends at 21,696
  // ticks, the reference MIDI at 21,694, and the padded `lastTick` was 21,790 -- 94 ticks of overhang that
  // made the transport report 313.78 s against the reference's 312.40 s. The loop end already reads
  // `musicLastTick` for exactly this reason (see below); the length has to agree with it.
  //
  // A sequence with no infinite loop has `musicLastTick == lastTick`, so nothing changes for it.
  std::int32_t maxTick = timeline_.musicLastTick > 0 ? timeline_.musicLastTick : timeline_.lastTick;

  // --- the tempo map -----------------------------------------------------------------------
  //
  // AKAO gives the tempo as a 16-bit period, not a BPM, so it has to be converted through the SPU
  // clock (VGMTrans AkaoSeq::getTempoInBPM, VERSION_1_0 branch):
  //
  //   freq = 0x43D1, clock = 33868800 / 8
  //   bpm  = 60 / (ppqn * (65536 / tempo) * (freq / clock))
  //
  // which at ppqn 48 is bpm = tempo * 0.0046512, i.e. roughly tempo / 215. The operands of the 90 FF7
  // songs run 6570..41172, giving about 30..191 BPM.
  //
  // This previously read `e.operand`, which is ONE byte. That truncated the 16-bit value, and the
  // leftover low byte happened to fall inside the 20..400 plausibility window - so the check meant to
  // reject nonsense ACCEPTED the low byte as a BPM. 15330 (0x3BE2) was read as 226 BPM, a factor of
  // 3.2 out.
  //
  // EVERY tempo event is kept, not just the first. 16 of the 90 songs change tempo mid-song and the
  // shapes are musical rather than noise: 203 "Good Night, Until Tomorrow!" is a ritardando, 204 "On
  // That Day, 5 Years Ago" an accelerando-decelerando swell, 201 "Main Theme" a four-step flourish.
  // Using only the first event does not produce a small error - it makes every cue after the first
  // change land at the wrong time, so the song drifts further out of time the longer it plays.
  tempoMap_.clear();
  {
    std::vector<std::pair<std::int32_t, std::uint16_t>> points;
    for (const auto& track : sequence.tracks) {
      for (const Event& e : track.events) {
        if (e.opcode != 0xE8) continue;
        const auto period = static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8));
        if (period != 0) points.emplace_back(e.tick, period);
      }
    }
    std::sort(points.begin(), points.end());

    // Returns the BPM for a period, or 0 when it is outside the plausible range.
    //
    // The expression below IS the BPM - not seconds per tick. The first version of this tested the
    // range against `60 / (bpm * ppqn)`, which is seconds per tick, so every tempo event looked
    // implausible and was rejected: every song silently fell back to the 120 BPM default while still
    // reporting a period. The check has to be applied to the quantity it describes.
    const auto bpmFor = [&](std::uint16_t period) -> double {
      constexpr double kFreqV1 = 0x43D1;
      constexpr double kClockPer8 = 33868800.0 / 8.0;
      const double bpm =
          60.0 / (ppqn * (65536.0 / static_cast<double>(period)) * (kFreqV1 / kClockPer8));
      if (bpm < 20.0 || bpm > 400.0) return 0.0;
      return bpm;
    };

    TempoPoint initial;
    initial.tick = 0;
    initial.bpm = options.defaultBpm;
    initial.secondsPerTick = 60.0 / (initial.bpm * ppqn);
    tempoMap_.push_back(initial);

    for (const auto& [tick, period] : points) {
      const double bpm = bpmFor(period);
      if (bpm <= 0.0) continue;
      if (tick < 0) continue;
      const double perTick = 60.0 / (bpm * ppqn);
      if (tempoMap_.back().tick == tick) {
        // Several tracks can set the tempo on the same tick; the last one read wins, which matches
        // the order the events are applied in.
        tempoMap_.back().secondsPerTick = perTick;
        tempoMap_.back().bpm = bpm;
      } else if (tick > tempoMap_.back().tick) {
        TempoPoint point;
        point.tick = tick;
        point.secondsPerTick = perTick;
        point.bpm = bpm;
        tempoMap_.push_back(point);
      }
    }

    // Prefix sums, so a position can be found by binary search rather than by re-integrating.
    double seconds = 0.0;
    for (std::size_t i = 0; i < tempoMap_.size(); ++i) {
      if (i > 0) {
        seconds += static_cast<double>(tempoMap_[i].tick - tempoMap_[i - 1].tick) *
                   tempoMap_[i - 1].secondsPerTick;
      }
      tempoMap_[i].startSeconds = seconds;
      tempoMap_[i].startFrame = static_cast<std::uint64_t>(seconds * sampleRate_ + 0.5);
    }
  }
  // The song's opening tempo, for anything that wants one number. `bpmAtTick` gives the tempo in
  // force at a position, which is what a transport should show while playing.
  secondsPerTick_ = tempoMap_.front().secondsPerTick;
  bpm_ = tempoMap_.front().bpm;
  totalSeconds_ = secondsAtTick(maxTick);
  // The reverb's preset comes from the SEQUENCE HEADER - `reverbType`, which is 1..4 across the FF7
  // set - and indexes the driver's own table of seven standard PSX presets. Configured here, on every
  // build, so a rebuild for a song with a different type cannot keep the previous room. It starts
  // DISABLED: the songs turn it on with 0xC2, which is also what the driver does.
  {
    const chip::spu::ReverbPreset* preset = chip::spu::reverbPresetForType(sequence.reverbType);
    reverb_.configure(preset, static_cast<double>(sampleRate_));
    // The user's wet level, on top of whatever the sequence's own 0xEA asks for.
    reverb_.setWetPercent(options.reverbWetPercent);
    // THE HIGH-QUALITY WET PATH, when the caller asked for a High render. The hardware's two-sample
    // hold of this 22050 Hz output is what puts an image of every tail component at 22050-f, and at
    // full wet that image is mixed into the music; the sinc reconstruction removes it. Faithful keeps
    // the hold, which is the byte-identical hardware behaviour.
    reverb_.setHighQuality(options.quality == RenderQuality::High);
    // ---- THE SPU2 UNITS (item 5) --------------------------------------------------------------------
    // Configured BESIDE the PS1 unit — both architectures exist, one is routed (useSpu2Reverb_).
    // ONE UNIT PER CORE: the FFX driver's own area window + the standard Studio Large coefficients,
    // all measured (chip/spu2_reverb.h carries the extraction provenance; the per-core send split
    // and its oracle evidence are in scratch/ps2/reverb_cores.py). Starts disabled; 0xC2 turns it
    // on exactly as the PS1 unit does.
    if (useSpu2Reverb_) {
      // HEAP ALLOCATED HERE, NOT AN INLINE MEMBER: two Spu2Reverb units are ~2.2 KB, and every
      // play::Player that does not run an SPU2 session (every PS1/SNES/IT song) should not carry
      // them. The allocation also keeps Player's own size down: playback_window.cpp builds dozens of
      // Players in one 1 MB thread stack, and the inline array tipped that frame into a stack overflow.
      spu2Reverbs_ =
          std::make_unique<std::array<chip::spu::Spu2Reverb, chip::spu::kSpu2ReverbCores>>();
      // THE SONG'S OWN ROOM, not one fixed room for every FFX song. The driver configures a preset
      // per song (measured: 68 of 92 keep the startup Studio Large, 24 switch the whole area to Hall
      // - square_ps2_reverb.h carries the table and its provenance), and the import stores the
      // measured preset in `sequence.reverbType`. The generator reproduces the two measured windows
      // field for field (tests/spu_reverb.cpp): Studio Large = 0xFC810/0xC810, Hall = 0xFA910/0xA910.
      // A sequence that names no usable preset keeps the driver's startup default (Studio Large, 3).
      const int roomPreset =
          (sequence.reverbType >= 1 && sequence.reverbType < 7) ? sequence.reverbType : 3;
      for (std::size_t core = 0; core < spu2Reverbs_->size(); ++core) {
        spu2ReverbConfigs_[core] =
            chip::spu::spu2ReverbConfigForPreset(roomPreset, static_cast<int>(core));
        (*spu2Reverbs_)[core].configure(&spu2ReverbConfigs_[core],
                                        static_cast<double>(sampleRate_));
        (*spu2Reverbs_)[core].setWetPercent(options.reverbWetPercent);
      }
    }
    // ---- THE N64 ENGINE'S OWN REVERB UNIT (2026-11-10, docs/167 §167.5.9, docs/168 N3) --------------
    // An N64 import replaces BOTH PlayStation units with the source engine's own bus: SM64's session
    // preset (window samples + Q15 per-pass gain) or Zelda64's sReverbSettings row (window/decay/leak/
    // 8-tap low-pass). Configured once here; the render path then routes the same wet-send bus it already
    // builds for the PSX unit into `n64Reverb_`. A preset/rate the module refuses leaves the PSX unit as
    // the fallback (null never claims the N64 bus), and the caller's report still names the engine.
    if (options.useN64Reverb) {
      auto unit = std::make_unique<N64Reverb>();
      const auto system = static_cast<N64ReverbSystem>(options.n64ReverbSystem);
      // Named `n64Preset` because this function already has a `preset` (C4456: a shadowed name is a warning, and the
      // bar is zero warnings).
      const int n64Preset = options.n64ReverbPreset >= 0
                                ? options.n64ReverbPreset
                                : n64ReverbDefaultPresetIndex(system);
      const bool configured =
          options.n64ReverbParams.has_value()
              ? unit->configure(*options.n64ReverbParams, static_cast<int>(sampleRate_))
              : unit->configure(system, n64Preset, static_cast<int>(sampleRate_));
      if (configured) {
        n64Reverb_ = std::move(unit);
        n64ReverbSend_.assign(kReverbSendChunkFrames * 2, 0.0f);
        n64ReverbMix_.assign(kReverbSendChunkFrames * 2, 0.0f);
        // The user's wet level scales the engine's fixed output gain exactly as it scales the PSX unit.
        n64Reverb_->setMasterSendGain(static_cast<float>(options.reverbWetPercent) / 100.0f);
      }
    }
  }
  // AND THE S-DSP ECHO, WHEN THE MODEL CARRIES ONE. FF4/FF5/FF6 imports fill `Sequence::snesEcho` from
  // the snapshot's own registers (docs/31, docs/44 section 5.2, docs/50); every PlayStation source
  // leaves it absent, so for those songs this block configures an inert unit and the PS1 reverb above is
  // the only effect - the render path is byte-identical to before this feature existed.
  //
  // THE WHOLE ECHO DECISION IS THE MODEL FIELD, GATED BY THE TARGET'S PERMISSION. Presence alone
  // used to select the S-DSP unit — which meant an FF5/SD2 import forced to the ff7 target kept the
  // SNES echo AND disabled the PS1 reverb (the user's "echos in FF7 driver mode"). `snesEchoFromModel`
  // defaults true so every existing caller is unchanged; the shell clears it for a PlayStation-family
  // target, and then this block configures an inert unit and the PS1 reverb above is the only effect.
  snesEchoAllowed_ = options.snesEchoFromModel;
  snesEchoModelPresent_ = sequence.snesEcho.present;
  snesEchoModelEnabled_ = sequence.snesEcho.present && sequence.snesEcho.enabled && snesEchoAllowed_;
  if (snesEchoAllowed_) {
    snesEcho_.configure(sequence.snesEcho, static_cast<double>(sampleRate_));
    // The Preferences "Echo wet level" is the same user scale the PS1 path applies to its depth.
    snesEcho_.setWetPercent(options.reverbWetPercent);
  }
  // Loop range, in ticks.
  //
  // `loopPoint` and `loopEnd` are BYTE offsets within the sequence. The previous code assigned the
  // byte offset straight to a tick variable and then never read it, so songs played through and
  // stopped. The conversion is the whole point: find the event at each byte offset and take its
  // tick, which is what the player schedules in.
  //
  // THE TICK HAS TO COME FROM THE EXPANDED TIMELINE, which is the timeline the cues are scheduled in.
  // It used to read `sequence.tracks[].events` - the DECODED ticks - and for 102a that is a loop start
  // of 2160 while the music at that loop point actually happens at 8256: the wrap jumped back 6096
  // ticks, a minute and a quarter, to a bar the song had already passed. The two timelines differ by
  // exactly the repeated passes, so a loop point read from the decoded one is wrong in every song that
  // repeats anything before its loop point.
  //
  // Two details that make the lookup exact:
  //   * a track's loop point can BE a `0xC8 LoopStart`, which the expansion above consumes rather than
  //     emits, so the probe is the FIRST event at or after it - the body that LoopStart opens;
  //   * that probe event is then looked up by byte offset in the expanded stream, and the FIRST
  //     occurrence is the first pass, which is the one the loop restarts at.
  {
    std::optional<std::int32_t> start;
    std::int32_t end = 0;
    // A loop closed by a FOR-EVER back-edge (`0xCA LoopAgain`) does NOT continue into the events after it:
    // the reader returns to the enclosing `0xC8` for ever, so the music after the close is unreachable from
    // inside the loop. That is what makes a CT continuation (docs/175 WP-H: 102 Chrono Trigger's ending)
    // expressible in this model at all: the decoded coda sits after the game's loop close, and the loop
    // range must end at the close, not at the end of the ending. A `0xC9 LoopUntil` is the opposite case --
    // counted, with code after it that belongs to the music -- and keeps the "loop to the music's end" rule.
    std::int32_t endForever = 0;
    for (std::size_t t = 0; t < trackCount; ++t) {
      const auto& track = sequence.tracks[t];
      if (!track.loops) continue;
      std::int32_t closingTick = 0;
      bool closesForever = false;
      for (const auto& e : track.events) {
        if (e.offset == track.loopEnd) {
          closingTick = std::max(closingTick, e.tick + std::max(e.duration, 1));
          if (e.opcode == 0xCA) closesForever = true;
        }
      }
      end = std::max(end, closingTick);
      if (closesForever) endForever = std::max(endForever, closingTick);
      std::uint32_t probe = 0;
      bool haveProbe = false;
      for (const auto& e : track.events) {
        if (e.offset >= track.loopPoint) {
          probe = e.offset;
          haveProbe = true;
          break;
        }
      }
      if (haveProbe) {
        for (const auto& e : expandedEvents(t)) {
          if (e.offset == probe) {
            // THE LARGEST, NOT THE SMALLEST. The loop is the first instant at which EVERY looping
            // track stands on its own loop point, and a track whose loop starts earlier is already
            // inside its body by then, so taking the minimum resets the whole song to a moment the
            // later tracks are not at a loop point in.
            //
            // MEASURED (Gau's theme, `scratch/ff6/looprange.py`): the six melodic tracks loop from
            // tick 3072 while the two nylon guitars loop from 48, and the old minimum made the song
            // loop 48..6096 -- replaying the cello statement, which the cartridge plays ONCE as an
            // intro. The maximum gives 3072..6096, which is the period the cartridge loops.
            start = start ? std::max(*start, e.tick) : e.tick;
            break;
          }
        }
      }
    }
    // The guard has to be against the EXPANDED length, for the same reason the tick itself is: a
    // decoded loopEnd tick and an expanded loopStart tick are in different timelines, and comparing
    // them dropped the loop entirely for a song whose repeat sits before its loop point.
    if (start && maxTick > *start) {
      loopStartTick_ = *start;
      // THE LOOP ENDS WHERE THE MUSIC ENDS, NOT WHERE THE LoopUntil SITS.
      //
      // This was `loopEndTick_ = end`, the tick of the 0xC9 that closes the repeat. `psfinfo --loops`
      // now reports how many looping tracks carry music PAST that tick, and across the whole FF7 set
      // the answer is all of them:
      //
      //   101 The Prelude    loop 3072..6144 of 10049 ticks  [13/13 tracks loop, 13 play past]
      //   111 Fanfare        loop  432..1008 of  2401 ticks  [16/16 tracks loop, 16 play past]
      //
      // So a song loop closing at the LoopUntil discarded everything after it - 39% of The Prelude,
      // never played more than once and then skipped on every repeat. That is the "songs go out of
      // sync" report, and it is a truncation rather than a repeat problem.
      //
      // The decoder's own comment settles which reading is right: "the code after the LoopUntil IS the
      // rest of the music". A file does not carry 39% unreachable content on purpose. The loop is
      // therefore taken from the repeat point to the END of the sequence, which is also the standard
      // PSF model.
      //
      // THE MUSIC'S END, NOT THE PADDED TIMELINE'S. A track whose `0xC8`..`0xCA` loops for ever is now
      // padded up to `musicLastTick` (timeline_expand.cpp) so those two agree today; the field is read
      // anyway because the loop end is what defines the cut, and deriving it from the padded maximum
      // would let padding stretch the loop it was bounded by.
      //
      // A FOR-EVER CLOSE IS THE BOUND (docs/175 WP-H, CT 102): when any looping track closes with a
      // `0xCA LoopAgain`, the loop ends at that back-edge's tick even when the sequence carries music
      // after it, because that music is the game's ending, not part of the loop. Without this the imported
      // CT 102 looped 1584..9456 (over the ending) instead of the game's 1584..4656.
      loopEndTick_ = endForever > 0 ? endForever : std::max(end, timeline_.musicLastTick);
    }
    // THE LOOP POLICY IS THE PRODUCT OF TWO SWITCHES (docs/175 WP-H): the transport's end-loop request
    // (`PlayerOptions::loop`, toggled live by `setLooping`) and the Markers tab's "follow the imported
    // song's own loop jumps" (`PlayerOptions::followSongLoops`, toggled by `setFollowSongLoops`). The
    // range is still computed when either is off, so `hasLoop()`/`loopStartTick()` can SHOW it.
    loopRequested_ = options.loop;
    followSongLoops_ = options.followSongLoops;
    loopEnabled_ = loopRequested_ && followSongLoops_ && loopEndTick_ > loopStartTick_;
    loopStartFrame_ = frameAtTick(loopStartTick_);
    loopEndFrame_ = frameAtTick(loopEndTick_);
  }

  // Every cue is positioned through the tempo map, so a song that changes tempo lands its cues at the
  // times the sequence asks for rather than at the times the opening tempo would have produced.
  const auto frameOf = [this](std::int32_t tick) -> std::uint64_t { return frameAtTick(tick); };

  cues_.reserve(sequence.tracks.size() * 64);

  // THE SOURCE DRIVER'S OWN SLIDE TRAJECTORIES, when the decoder recorded any (see
  // `akai::DriverPitchSlide` and `snesDriverSlideSeries`). Empty for every AKAO/PSX/NES source, so the
  // `0xA4` path below is unchanged for them.
  const auto& driverSlides = sequence.driverPitchSlides;

  // Where each track's currently-sounding note will be stopped, so a tie can move it later. One
  // entry per track; a value past the end of cues_ means "nothing pending", which is also the state
  // after a tie that had no note to extend.
  std::vector<std::size_t> pendingNoteOff(tracks_, static_cast<std::size_t>(-1));
  const bool honourAdsr = options.honourSequenceAdsr;

  // In AKAO, Volume (0xA3) and Expression (0xA8) are SEPARATE controllers that MULTIPLY, exactly as
  // MIDI CC7 and CC11 do. Treating them as one value that the later event overwrites is wrong: a
  // track that sets Volume 100 and then Expression 80 should play at 100*80/127, not at 80. These
  // track both, per track, so the fade steps below can also start from the right place.
  std::vector<int> volumeOfTrack(trackCount, 127);
  std::vector<int> expressionOfTrack(trackCount, 127);
  std::vector<int> panStateOfTrack(trackCount, 64);
  // The 0xF6 overlay balance, tracked at BUILD time. The render keeps its own copy; this one exists only
  // because an 0xF7 fade is emitted as a run of ABSOLUTE values, and the first of them has to be the
  // balance actually in force - the same reason `expressionOfTrack` and `panStateOfTrack` are here.
  std::vector<int> overlayBalanceOfTrack(trackCount, 64);
  // The vibrato and tremolo DEPTHS, tracked per track for the same reason: 0xDD/0xDE are fades that
  // slide the depth to a target, and a slide needs to know where it starts. Every fade in the
  // collection is preceded by a 0xB5/0xB9 that sets the depth explicitly, so the initial value here is
  // never actually used - it is 0 rather than 127 because "no vibrato depth has been set" is the
  // honest starting state, not "maximum depth".
  std::vector<int> vibratoDepthOfTrack(trackCount, 0);
  std::vector<int> tremoloDepthOfTrack(trackCount, 0);
  // THE 0xB4 SHAPE IN FORCE per track, so the 0xDD fade knows whether it is the S-DSP software LFO's
  // per-note fade-in (see `CueKind::SdspVibratoFade`) or the FF7 driver's fade-to-target.
  std::vector<int> vibratoShapeOfTrack(trackCount, 0);
  std::vector<int> pitchSlideOfTrack(trackCount, 0);
  std::vector<bool> hasExplicitA4(trackCount, false);
  // WHETHER ANY `0xA4`/`0xC0` CUE HAS EVER DRIVEN THIS TRACK'S RENDER PITCH, and it is a separate fact
  // from `pitchSlideOfTrack` on purpose. The render's bend lives in `Modulation::pitchSlide`, which only
  // a `CueKind::PitchSlide` cue writes; `pitchSlideOfTrack` is the BUILDER's "where the next ramp
  // starts" and a note-on resets it immediately. So a track whose slide has run keeps a bent RENDER while
  // the builder's value is back at 0 - and the reset cue has to be emitted on that state, not on the
  // builder's value. 20 Fabul is the report: notes 1..5 are covered by `$D6`, `$E6` frees notes 6..37,
  // and every note after the disarm sounded two semitones sharp because `pitchSlideOfTrack` was already
  // 0 when they keyed on while the render was still bent.
  std::vector<bool> slideCuedOnTrack(trackCount, false);
  // The 0xC0 TRANSPOSE in force, kept separately from the slide state above. Every note-on resets the
  // slide back to this value, so a slide cannot leak into the next note while a transposed passage
  // stays transposed. See the note at the note-on path.
  std::vector<int> transposeOfTrack(trackCount, 0);
  // ---- THE SOURCE EFFECT PLAYER'S SLIDE-AT-KEY-ON, when the sequence says so ------------------------
  //
  // `sequence.snesSfxFirstSlideAtKeyOn` is set by the CT resident-SFX decoder (measured on 00.spc: the
  // note's own base is 5,716 but the first audible PITCH is 7,030, exactly one `$C8` step in). The four
  // facts below implement it in the cue builder:
  //   * `noteSeenOnTrack`: a slide is pre-stepped only when it is armed BEFORE the track's first note;
  //   * `preStepArmed`/`preStepOffset`: the series' first entry becomes the note-on's pitch reset value,
  //     and the remaining steps slide one tick earlier (tick+k instead of tick+k+1);
  //   * `transposeAtPreStep` guards against a slide whose `start` already carries another offset.
  const bool sfxPreStepAtKeyOn = sequence.snesSfxFirstSlideAtKeyOn;
  std::vector<bool> noteSeenOnTrack(trackCount, false);
  std::vector<bool> preStepArmed(trackCount, false);
  std::vector<int> preStepOffset(trackCount, 0);
  std::vector<int> transposeAtPreStep(trackCount, 0);
  std::vector<int> panDepthOfTrack(trackCount, 0);
  // 0xCC SlurOn / 0xCD SlurOff, sticky per track like every other driver register.
  std::vector<bool> slurOfTrack(trackCount, false);
  // 0xDA PortamentoOn / 0xDB PortamentoOff, and 0xDA's operand: a glide length in TICKS.
  //
  // Slur is already "portamento at the highest speed" - it retunes the sounding voice in one frame
  // (see the note in the NoteOn case). Portamento is the same glide with a DURATION, which is why it
  // needs exactly one piece of state that slur does not: the pitch the track is currently sounding
  // at, because a glide has to start somewhere. `portamentoFromKey` is that, in note-key units so it
  // composes with the note stream rather than with a register value.
  std::vector<bool> portamentoOfTrack(trackCount, false);
  std::vector<int> portamentoSpeedOfTrack(trackCount, 0);
  std::vector<int> portamentoFromKey(trackCount, -1);
  // Where the previous note on this track ends. A slur bends the note that is ALREADY SOUNDING into
  // the next key, so it needs one: the first note after SlurOn must play normally, because there is
  // nothing to bend from. Getting this wrong slurred the first note too, which silenced it entirely -
  // slurred 0 of the 2 notes rather than 1 of 2.
  std::vector<std::int32_t> prevNoteEndOfTrack(trackCount, -1);

  // The cue build reads the EXPANDED timeline, so the extra loop passes get their cues too.
  for (std::size_t t = 0; t < trackCount; ++t) {
    // THE EVENT LIST IS NOT ALWAYS IN TICK ORDER. The FF4 sound-effect decoder writes a `$F2` channel
    // volume fade as a run of instant `0xA3 Volume` steps at FUTURE ticks (the model has one Expression
    // dimension and the note envelope needs it, so the channel volume - an independent multiplier on the
    // chip - lives on Volume; see the decoder's 0xF2 handler). Those steps are appended where the fade
    // command stands, i.e. BEFORE the stream events that follow it, and the cue build tracks controller
    // STATE while it walks: in list order every note after a fade run was built against the run's FINAL
    // volume - measured on effect 98, whose 0 -> 127 fade made its first note full volume and the
    // fixture's two-second crescendo inaudible. The build therefore walks in TICK order. Songs are
    // already tick-ordered, so the check short-circuits and they are byte-for-byte unchanged.
    const std::vector<Event>& trackEvents = expandedEvents(t);
    std::vector<Event> tickOrdered;
    if (!std::is_sorted(trackEvents.begin(), trackEvents.end(),
                        [](const Event& a, const Event& b) { return a.tick < b.tick; })) {
      tickOrdered = trackEvents;
      std::stable_sort(tickOrdered.begin(), tickOrdered.end(),
                       [](const Event& a, const Event& b) { return a.tick < b.tick; });
    }
    const std::vector<Event>& eventsForCues = tickOrdered.empty() ? trackEvents : tickOrdered;
    // THE IMMEDIATELY PRECEDING EVENT, for per-note articulation attachment (Cue::art below): a
    // NoteOn takes the program of a `0xA1`/`0xF2` that comes right before it at the same tick.
    // Tracked by hand because the body uses `continue` for the slur/portamento state opcodes, so
    // an end-of-body assignment would miss events.
    const Event* previousEvent = nullptr;
    for (const Event& e : eventsForCues) {
      const Event* const previous = previousEvent;
      previousEvent = &e;
      const auto track = static_cast<std::uint8_t>(t);
      switch (e.opcode) {
        case 0xA1:  // ProgramChange
          cues_.push_back(Cue{frameOf(e.tick), CueKind::Program, track, e.operand, 0});
          break;
        case 0xF2:  // ProgramChangeNoAttack (sample offset: starts at loop point instead of attack)
          cues_.push_back(Cue{frameOf(e.tick), CueKind::Program, track, e.operand, 1});
          break;
        // Overlay Voice On (With Program Change). VGMTrans `AkaoTrack::readEvent`,
        // `case EVENT_OVERLAY_VOICE_ON`: it takes TWO program numbers - "Program Number for Primary Voice"
        // and "Program Number for Secondary Voice" - sets `parentSeq->bUsesIndividualArts = true`, and
        // issues a program change for the PRIMARY number. That flag is what `AkaoInstrSet::useColl` gates
        // on, and under it EVERY articulation in the collection becomes its own instrument numbered
        // `starting_art_id + i` - so a program number IS an articulation index, which is the mapping this
        // player already uses.
        //
        // WHY IT MATTERS: this event is how a song reaches an articulation it never names with `0xA1`.
        // One-Winged Angel issues NO `ProgramChange` to 44 - "choir", and articulation 44 of the 93 we
        // load - while eleven other songs do. It reaches the choir through this opcode instead, and the
        // event was previously decoded, named, and dropped, so the track kept whatever program it had.
        //
        // THE SECONDARY VOICE IS NOW MODELLED, and this comment used to say the opposite: *"Only the
        // primary program is applied: the secondary voice is a second concurrent voice, which this
        // player does not model."* That was true, and it was the largest single audible gap in the
        // collection - docs/21, docs/22 item 2.1. Both operands are read now: the primary still rides
        // in the Program cue below (unchanged, so the path that selects it keeps its existing tests),
        // and the secondary goes out as an OverlayOn cue that opens a SECOND chip voice for the track.
        //
        // The primary cue is deliberately left in place rather than folded into OverlayOn. For this
        // song it changes nothing - the primary is already in force, which is why docs/11 section
        // 11.20.2 could call the old handler a no-op - and leaving it untouched means the overlay work
        // cannot regress the program path that every other song in the collection depends on.
        case 0xF4: {  // OverlayVoiceOn: primary program, secondary program
          cues_.push_back(Cue{frameOf(e.tick), CueKind::Program, track, e.raw[0], 0});
          cues_.push_back(Cue{frameOf(e.tick), CueKind::OverlayOn, track, e.raw[1], 0});
          break;
        }
        case 0xF5: {  // OverlayVoiceOff: close the second voice, keep the primary sounding
          cues_.push_back(Cue{frameOf(e.tick), CueKind::OverlayOff, track, 0, 0});
          break;
        }
        case 0xF6: {  // OverlayVolumeBalance: one operand, the balance between the two layers
          overlayBalanceOfTrack[t] = e.operand & 0x7F;
          cues_.push_back(Cue{frameOf(e.tick), CueKind::OverlayBalance, track,
                              overlayBalanceOfTrack[t], 0});
          break;
        }
        // 0xF7 is the same fade shape as 0xA9/0xAB, and it is emitted the same way: a run of absolute
        // values rather than a ramp the render has to interpolate. Anxious Heart repeats it 85 times to
        // make the pad breathe (docs/21 section 3), so the ramp has to land on real intermediate values
        // or the "breathing" is a staircase.
        case 0xF7: {  // OverlayVolumeBalanceFade: length in ticks, then the target balance
          const int length = e.raw[0] == 0 ? 256 : static_cast<int>(e.raw[0]);
          const int target = static_cast<int>(e.raw[1] & 0x7F);
          const int start = overlayBalanceOfTrack[t];
          const int steps = std::clamp(length, 1, 64);
          for (int s = 1; s <= steps; ++s) {
            const int value = start + (target - start) * s / steps;
            const std::int32_t tick = e.tick + (length * s) / steps;
            cues_.push_back(Cue{frameOf(tick), CueKind::OverlayBalance, track, value, 0});
          }
          overlayBalanceOfTrack[t] = target;
          break;
        }
        case 0xF8: {  // AlternateVoiceOn: operand is release rate
          cues_.push_back(Cue{frameOf(e.tick), CueKind::AlternateVoiceOn, track, e.operand, 0});
          break;
        }
        case 0xF9: {  // AlternateVoiceOff: release alternate voice
          cues_.push_back(Cue{frameOf(e.tick), CueKind::AlternateVoiceOff, track, 0, 0});
          break;
        }
        case 0xEC: {  // DrumOn: switch this track onto a drum kit
          const auto rel = static_cast<std::int16_t>(e.raw[0] | (e.raw[1] << 8));
          const std::int64_t target = static_cast<std::int64_t>(e.offset) + 3 + rel;
          int kitIndex = -1;
          for (std::size_t k = 0; k < drumKits_.size(); ++k) {
            if (target >= 0 && drumKits_[k].target == static_cast<std::uint32_t>(target)) {
              kitIndex = static_cast<int>(k);
              break;
            }
          }
          cues_.push_back(Cue{frameOf(e.tick), CueKind::Drum, track, kitIndex, 0});
          break;
        }
        case 0xED:  // DrumOff: back to the melodic program
          cues_.push_back(Cue{frameOf(e.tick), CueKind::Drum, track, -1, 0});
          break;
        case 0xA3:  // Volume
          volumeOfTrack[t] = e.operand & 0x7F;
          // `b` always carries the expression in force, never 0-means-unset: a real expression of 0
          // IS silence, and a sentinel would silently turn it into full volume.
          cues_.push_back(Cue{frameOf(e.tick), CueKind::Volume, track, volumeOfTrack[t],
                              expressionOfTrack[t]});
          break;
        case 0xA8:  // Expression
          expressionOfTrack[t] = e.operand & 0x7F;
          cues_.push_back(Cue{frameOf(e.tick), CueKind::Volume, track, volumeOfTrack[t],
                              expressionOfTrack[t]});
          break;
        // A fade is a linear slide to a target over `length` ticks (a raw length of 0 means 256).
        // The player has no ramp machinery and does not need any: emitting the slide as a run of
        // instant values at ~15 ms spacing produces the same audible result with no change to the
        // audio path, which is where a new mechanism would be riskiest.
        case 0xA9:  // Expression fade
        case 0xAB:  // Pan fade
        {
          const int length = e.raw[0] == 0 ? 256 : static_cast<int>(e.raw[0]);
          const int target = static_cast<int>(e.raw[1] & 0x7F);
          const bool isPan = e.opcode == 0xAB;
          const int start = isPan ? panStateOfTrack[t] : expressionOfTrack[t];
          const int steps = std::clamp(length, 1, 64);
          for (int s = 1; s <= steps; ++s) {
            const int value = start + (target - start) * s / steps;
            const std::int32_t tick = e.tick + (length * s) / steps;
            if (isPan) {
              cues_.push_back(Cue{frameOf(tick), CueKind::Pan, track, value, 0});
            } else {
              cues_.push_back(Cue{frameOf(tick), CueKind::Volume, track, volumeOfTrack[t], value});
            }
          }
          if (isPan) {
            panStateOfTrack[t] = target;
          } else {
            expressionOfTrack[t] = target;
          }
          break;
        }
        case 0xAA:  // Pan
          panStateOfTrack[t] = e.operand & 0x7F;
          cues_.push_back(Cue{frameOf(e.tick), CueKind::Pan, track, panStateOfTrack[t], 0});
          break;
        case 0xE8:  // Tempo (applied globally above)
          break;
        // The sequence's own ADSR events override the articulation's envelope field by field.
        // Ignoring them left every instrument on its stored envelope, so a part written staccato
        // or with a long release simply did not get it.
        case 0xAD:  // Attack Rate (0..127)
        case 0xAE:  // Decay Rate (0..15)
        case 0xAF:  // Sustain Level (0..15)
        case 0xB1:  // Sustain Rate (0..127)
        case 0xB2:  // Release Rate (0..127)
        case 0xB7:  // Attack Mode
        case 0xBB:  // Sustain Mode
        case 0xBF:  // Release Mode
          if (honourAdsr) {
            cues_.push_back(Cue{frameOf(e.tick), CueKind::Adsr, track, e.opcode, e.raw[0]});
          }
          break;
        case 0xB0:  // Decay Rate and Sustain Level, in one event
          if (honourAdsr) {
            cues_.push_back(Cue{frameOf(e.tick), CueKind::Adsr, track, e.opcode,
                                static_cast<std::int32_t>(e.raw[0]) |
                                    (static_cast<std::int32_t>(e.raw[1]) << 8)});
          }
          break;
        case 0xB3:  // Reset ADSR: back to the articulation's own fields
          if (honourAdsr) {
            cues_.push_back(Cue{frameOf(e.tick), CueKind::Adsr, track, e.opcode, 0});
          }
          break;
        // --- modulation ---------------------------------------------------------------------
        //
        // THE CUE FIRES AT THE OPCODE AND CARRIES THE DELAY. It used to be placed `delay` ticks
        // later, which made the delay a one-off at the opcode: the LFO started `delay` after the
        // 0xB4 and then free-ran across every later note. The delay is a per-NOTE delay (measured;
        // see Modulation in player.h), so the arm event has to fire where it is written and the
        // delay has to survive as a number. It is converted to frames through the tempo map - by
        // taking the frame the old placement would have used and subtracting - so it stays exactly
        // as tempo-aware as every other tick-to-frame conversion in this file.
        // 0xB4 Vibrato: delay, rate, SHAPE. Not depth - the depth arrives in 0xB5, and reading the
        // shape as a depth both lost the shape and overwrote the real depth. docs/10 has the census.
        case 0xB4: {
          const std::uint64_t at = frameOf(e.tick);
          const std::uint64_t expires = frameOf(e.tick + std::max<int>(e.raw[0], 0));
          Cue cue{at, CueKind::Vibrato, track, e.raw[1], e.raw[2]};
          cue.c = static_cast<std::int32_t>(expires - at);
          cues_.push_back(cue);
          vibratoShapeOfTrack[t] = e.raw[2];
          break;
        }
        case 0xB5:  // Vibrato depth, on its own
          vibratoDepthOfTrack[t] = e.raw[0];
          cues_.push_back(Cue{frameOf(e.tick), CueKind::VibratoDepth, track, e.raw[0], 0});
          break;
        case 0xB6:  // Vibrato off
          cues_.push_back(Cue{frameOf(e.tick), CueKind::VibratoOff, track, 0, 0});
          break;
        // 0xB8 Tremolo: delay, rate, SHAPE - the same three operands as vibrato, and the same
        // correction applies: the depth is 0xB9's, not this one's. The per-note delay is applied to
        // it too, on the strength of that identical operand structure and the shared render path -
        // NO SEPARATE RECORDING MEASURES THE TREMOLO, and tests/vibrato_note_delay.cpp says so.
        case 0xB8: {
          const std::uint64_t at = frameOf(e.tick);
          const std::uint64_t expires = frameOf(e.tick + std::max<int>(e.raw[0], 0));
          Cue cue{at, CueKind::Tremolo, track, e.raw[1], e.raw[2]};
          cue.c = static_cast<std::int32_t>(expires - at);
          cues_.push_back(cue);
          break;
        }
        case 0xB9:  // Tremolo depth, on its own
          tremoloDepthOfTrack[t] = e.raw[0];
          cues_.push_back(Cue{frameOf(e.tick), CueKind::TremoloDepth, track, e.raw[0], 0});
          break;
        case 0xBA:  // Tremolo off
          cues_.push_back(Cue{frameOf(e.tick), CueKind::TremoloOff, track, 0, 0});
          break;
        // 0xBC PanLfo: rate and SHAPE, TWO operands - unlike 0xB4/0xB8 there is no delay, which the
        // reference confirms (it reads raw_rate then type). 0xBD is the depth, 0xBE turns it off.
        // 20 and 15 events across four songs.
        case 0xBC:
          cues_.push_back(Cue{frameOf(e.tick), CueKind::PanLfo, track, e.raw[0], e.raw[1]});
          break;
        case 0xBD:  // Pan LFO depth, on its own (optional raw[1]: per-note fade-in in 10 ms units)
          panDepthOfTrack[t] = e.raw[0];
          cues_.push_back(Cue{frameOf(e.tick), CueKind::PanLfoDepth, track, e.raw[0],
                              e.raw.size() >= 2 ? e.raw[1] : 0});
          break;
        case 0xBE:  // Pan LFO off
          cues_.push_back(Cue{frameOf(e.tick), CueKind::PanLfoOff, track, 0, 0});
          break;
        // 0xD8 TUNING (absolute): a signed byte spanning ONE OCTAVE, so it is divided by 128 rather
        // than scaled against the SPU's pitch register. 59 events across 19 songs, and the values that
        // occur - 60 and 196 in 309 Wutai - are about +5.6 and -5.6 semitones.
        //
        // docs/11 11.18.3 dismissed this as inaudible at "0.09 cents", which assumed the byte fed the
        // 16.16 pitch register. Wrong unit, and wrong by a factor of sixty.
        //
        // Carried in sixteenths of a semitone, like every other pitch offset here, so the sub-semitone
        // values the set actually uses (255, 254, 253 ... = -1, -2, -3 units) survive the conversion.
        //
        // The reference's comment says 0x80 is -1 octave but its arithmetic divides negatives by 256,
        // which would make it -0.5. The two disagree and these magnitudes cannot separate them, so the
        // DOCUMENTED range is used - symmetric, divide by 128 - and the discrepancy is recorded rather
        // than silently picked.
        case 0xD8:
        {
          const int raw = static_cast<int>(static_cast<std::int8_t>(e.raw[0]));
          const long rounded = std::lround(static_cast<double>(raw) / 128.0 * 12.0 * 16.0);
          cues_.push_back(Cue{frameOf(e.tick), CueKind::Tuning, track,
                              static_cast<std::int32_t>(rounded), 0});
          break;
        }
        // THE PLAYSTATION HARDWARE FEATURES. These were decoded and then dropped on the floor: the
        // opcode table had names for all of them and nothing in `play/` consumed them, so the chip's
        // noise generator and pitch modulation were implemented, known-answer tested and UNREACHABLE
        // from any song. Measured over the FF7 set: `0xC6`/`0xC7` fire once each, in `214 J-E-N-O-V-A`,
        // and `0xC4`/`0xC5`/`0xAC` fire zero times - so the pitch modulation has real music behind it
        // and the noise path is proven synthetically.
        //
        // The masks are per-voice register bits and the cue carries the TRACK; `apply` maps it through
        // `voiceOfTrack_`. NoiseClock is chip-wide and carries its operand.
        case 0xC4:  // NoiseOn
          cues_.push_back(Cue{frameOf(e.tick), CueKind::NoiseOn, track, 0, 0});
          break;
        case 0xC5:  // NoiseOff
          cues_.push_back(Cue{frameOf(e.tick), CueKind::NoiseOff, track, 0, 0});
          break;
        case 0xC6:  // PitchModOn
          cues_.push_back(Cue{frameOf(e.tick), CueKind::PitchModOn, track, 0, 0});
          break;
        case 0xC7:  // PitchModOff
          cues_.push_back(Cue{frameOf(e.tick), CueKind::PitchModOff, track, 0, 0});
          break;
        case 0xAC:  // NoiseClock: the SPUCNT clock, or the S-DSP's own NCK under bit 7
          // BIT 7 IS PART OF THE OPERAND. A converted SNES song carries the S-DSP's FLG.NCK there (the
          // V4 and V3 converters emit `0x80 | nck`, see `akseq/chip/snes_noise.h`), and `apply` below
          // branches on that bit. Masking it here made the value fall through to the PSX-clock branch,
          // where the NUMERIC value was read as an SPUCNT clock: `999 Voice of Lavos`'s NCK 16 (500 Hz)
          // became PSX clock 16 (21.5 Hz), and NCK 19 (1000 Hz) became PSX clock 19 (86 Hz) -- the
          // user's "the clock speed of the noise generator for the CT driver ... not playing the right
          // pitch", reported three times against an earlier build that masked here. An FF7 song's
          // operand is already 0..0x3F, so widening the mask changes nothing for it.
          cues_.push_back(Cue{frameOf(e.tick), CueKind::NoiseClock, track, e.operand & 0xFF, 0});
          break;
        // 0xDD/0xDE: a DEPTH FADE - slide the vibrato or tremolo depth to a target over `length`
        // ticks, with a raw length of 0 meaning 256, exactly like the 0xA9/0xAB fades above.
        //
        // The operands were recorded in docs/08 8 as (36, 0) in all 14 events and are really
        // `length 36, target 0`: every occurrence is preceded by a depth of maximum, so the driver is
        // asking for a strong vibrato that decays to nothing as the note settles. Emitted the same way
        // as the other fades - a run of instant values rather than a new ramp in the audio path.
        case 0xDD:  // Vibrato depth fade
        case 0xDE:  // Tremolo depth fade
        {
          const int length = e.raw[0] == 0 ? 256 : static_cast<int>(e.raw[0]);
          const int target = static_cast<int>(e.raw[1] & 0x7F);
          const bool isTremolo = e.opcode == 0xDE;
          // THE S-DSP SOFTWARE LFO'S FADE IS A PER-NOTE FADE-IN, not a fade to a target: over
          // `length` ticks after each note's LFO starts the depth ramps as k*floor(depth/length) and
          // reaches the set depth at k = length (measured on ActRaiser 13 Satan: depth 120, fade 60).
          // The bridge therefore emits 0xDD with the S-DSP shape armed and zero in the target field;
          // it becomes one cue and the render does the ramp. Anything else keeps the stepped fade
          // below byte-identically.
          if (!isTremolo && vibratoShapeOfTrack[t] == kSdspSoftwareLfoShape) {
            cues_.push_back(Cue{frameOf(e.tick), CueKind::SdspVibratoFade, track, length, 0});
            break;
          }
          const int start = isTremolo ? tremoloDepthOfTrack[t] : vibratoDepthOfTrack[t];
          const int steps = std::clamp(length, 1, 64);
          for (int s = 1; s <= steps; ++s) {
            const int value = start + (target - start) * s / steps;
            const std::int32_t tick = e.tick + (length * s) / steps;
            cues_.push_back(Cue{frameOf(tick),
                                isTremolo ? CueKind::TremoloDepth : CueKind::VibratoDepth, track, value,
                                0});
          }
          if (isTremolo) {
            tremoloDepthOfTrack[t] = target;
          } else {
            vibratoDepthOfTrack[t] = target;
          }
          break;
        }
        case akseq::codec::akao::kSustainPedalOpcode:  // model 0xE0 SustainPedal (FFX 0x3C)
          // The PEDAL ITSELF IS A CUE, not a note-duration bake: the render holds a note-off that
          // arrives while the pedal is down and releases those voices at the pedal-up (the measured
          // driver law). That keeps the switch live (`Player::setSustainEnabled`).
          cues_.push_back(Cue{frameOf(e.tick), CueKind::SustainPedal, track, e.operand != 0 ? 1 : 0, 0});
          break;
        // 0xA4 PITCHSLIDE: glide the note's pitch BY `semitones` over `length` ticks. 164 events across
        // 12 songs, and the common shape is `length 42, semitones 12` - a full octave. The operand is
        // SIGNED (the set contains -24 and -5), so it is read through int8_t.
        //
        // THE OPERAND IS A DELTA, and that is measured rather than assumed: docs/21 §17.1 traces the
        // driver's own siren in `318` (operands `+7 +5 -4 -3 +2 -7`) and the pitch register lands at
        // +7.00, +12.00, +8.00 semitones — so each slide ADDS to the offset already in force. Reading it
        // as an absolute target made the driver's files draw a wobble around the note where the hardware
        // walks the siren, and it is what made an NES import's slides leave the following notes flat:
        // FF3's `$F8` sweeps reach -24 semitones and none of them were ever given back.
        case 0xA4:
        {
          hasExplicitA4[t] = true;
          const int length = e.raw[0] == 0 ? 256 : static_cast<int>(e.raw[0]);
          const int start = pitchSlideOfTrack[t];
          const int semitones = static_cast<int>(static_cast<std::int8_t>(e.raw[1]));
          const int target = start + semitones * 16;
          // A new note-on clears the track's pitch slide offset, so no step from this slide may fire after
          // the next note's tick (`stepTick > nextNoteTick`). In PARTICULAR, `snesAdditiveSlideSeries` and
          // `snesDriverSlideSeries` emit `length + 1` steps at `e.tick + 1 .. e.tick + length + 1`: when a
          // delayed slide ends at the note boundary (`e.tick + length == nextNoteTick`, as in FF4's "34 Land
          // of Dwarves" dbass track: 48-tick note, 24-tick head, 24-tick `-11` slide), step `k = length`
          // lands at `nextNoteTick + 1` — one tick AFTER the next note's key-on reset — and re-bends the new
          // note by `-11` semitones.
          std::int32_t nextNoteTick = std::numeric_limits<std::int32_t>::max();
          const std::size_t currentIdx = static_cast<std::size_t>(&e - eventsForCues.data());
          for (std::size_t look = currentIdx + 1; look < eventsForCues.size(); ++look) {
            if (eventsForCues[look].category == Category::Note && eventsForCues[look].key >= 0 &&
                eventsForCues[look].tick > e.tick) {
              nextNoteTick = eventsForCues[look].tick;
              break;
            }
          }
          if (snesAdditivePitchSlide_) {
            // THE DRIVER'S OWN TRAJECTORY, WHEN THE DECODER RECORDED ONE (docs/94 section 6C2). Its target is
            // computed through the driver's pitch table with a 16-bit shift that WRAPS, so it is not
            // `P0*2^(S/12)`: for Voice of Lavos' `C8 0D 4E` (+78) the driver aims at 64,256 where the ratio
            // model aims at ~457,600. Reproduce the driver's register-space ramp instead; the write side
            // masks the 14-bit register (`writePitch`'s WrapSnes path).
            const akseq::codec::akao::DriverPitchSlide* driverSlide = nullptr;
            for (const auto& candidate : driverSlides) {
              if (candidate.track == t && candidate.tick == e.tick && candidate.length == e.raw[0]) {
                driverSlide = &candidate;
                break;
              }
            }
            if (driverSlide != nullptr && driverSlide->base > 0) {
              const std::vector<std::int32_t> driverSeries =
                  snesDriverSlideSeries(driverSlide->base, driverSlide->from, driverSlide->to,
                                        static_cast<int>(driverSlide->length));
              // THE CT EFFECT PLAYER'S SLIDE-AT-KEY-ON also applies here: the SFX decoder records a
              // driver-space slide for the effect, and the measured fact (00.spc's saved PITCH 7,030 with
              // KON pending, one step above the note's 5,716 base) says the first step is already in force
              // when the note keys on. The first entry becomes the note-on's pitch reset value and the
              // remaining steps land one tick earlier.
              const bool preStep = sfxPreStepAtKeyOn && !noteSeenOnTrack[t] && !preStepArmed[t] &&
                                   !driverSeries.empty() && start == transposeOfTrack[t];
              if (preStep) {
                preStepArmed[t] = true;
                transposeAtPreStep[t] = transposeOfTrack[t];
                preStepOffset[t] = driverSeries.front() - transposeOfTrack[t];
                for (std::size_t k = 1; k < driverSeries.size(); ++k) {
                  const std::int32_t stepTick = e.tick + static_cast<std::int32_t>(k);
                  if (stepTick >= nextNoteTick) break;
                  cues_.push_back(Cue{frameOf(stepTick),
                                      CueKind::PitchSlide, track, driverSeries[k], 0});
                }
              } else {
                for (std::size_t k = 0; k < driverSeries.size(); ++k) {
                  const std::int32_t stepTick = e.tick + static_cast<std::int32_t>(k + 1);
                  if (stepTick >= nextNoteTick) break;
                  cues_.push_back(Cue{frameOf(stepTick),
                                      CueKind::PitchSlide, track, driverSeries[k], 0});
                }
              }
              pitchSlideOfTrack[t] =
                  driverSeries.empty() ? start : driverSeries.back();
              slideCuedOnTrack[t] = true;
              break;
            }
            // THE S-DSP DRIVER'S `$C8` SHAPE, MEASURED RATHER THAN ASSUMED. The cartridge adds a CONSTANT
            // amount to the 14-bit pitch register on each of L+1 driver ticks (`pitch(k) = floor(P0 +
            // k*(target-P0)/(L+1))`, target = P0*2^(S/12)), which is geometric in time; this model's
            // pitch offset is linear in sixteenths of a semitone, so each cue converts one hardware tick's
            // register ratio back into that unit. See snesAdditiveSlideSeries (player.h) for the law, the
            // four measured sites and the conversion. The last cue lands exactly on the full delta, so
            // `pitchSlideOfTrack` and the next note's base agree with the old path.
            //
            // A tick is one sequencer tick: the cues land one tick apart (`e.tick + k`), which is exactly
            // how often the real driver updates the register.
            //
            // THE CT EFFECT PLAYER'S SLIDE-AT-KEY-ON (measured on 00.spc; see
            // `Sequence::snesSfxFirstSlideAtKeyOn`). For an effect whose slide is armed BEFORE the track's
            // first note, the driver has already advanced one step when it keys the note on, so the note's
            // first audible pitch is step 1: the series' first entry must land ON the note-on's frame (as
            // the reset value the note-on pushes), and the rest slide at tick+k instead of tick+k+1.
            // Without this the effect starts one step (≈3.6 semitones on Cursor) flat for its first tick.
            const std::vector<std::int32_t> series = snesAdditiveSlideSeries(semitones, length);
            const bool preStep =
                sfxPreStepAtKeyOn && !noteSeenOnTrack[t] && !preStepArmed[t] && !series.empty() &&
                start == transposeOfTrack[t];
            if (preStep) {
              preStepArmed[t] = true;
              transposeAtPreStep[t] = transposeOfTrack[t];
              preStepOffset[t] = start + series.front() - transposeOfTrack[t];
              // k = 1.. => hardware step 2.. at tick + 1, + 2, ...
              for (std::size_t k = 1; k < series.size(); ++k) {
                const std::int32_t stepTick = e.tick + static_cast<std::int32_t>(k);
                if (stepTick >= nextNoteTick) break;
                cues_.push_back(Cue{frameOf(stepTick), CueKind::PitchSlide,
                                    track, start + series[k], 0});
              }
            } else {
              for (std::size_t k = 0; k < series.size(); ++k) {
                const std::int32_t stepTick = e.tick + static_cast<std::int32_t>(k + 1);
                if (stepTick >= nextNoteTick) break;
                cues_.push_back(Cue{frameOf(stepTick),
                                    CueKind::PitchSlide, track, start + series[k], 0});
              }
            }
            pitchSlideOfTrack[t] = target;
            slideCuedOnTrack[t] = true;
            break;
          }
          const int steps = std::clamp(length, 1, 64);
          for (int s = 1; s <= steps; ++s) {
            const int value = start + (target - start) * s / steps;
            const std::int32_t tick = e.tick + (length * s) / steps;
            if (tick > nextNoteTick) break;
            cues_.push_back(Cue{frameOf(tick), CueKind::PitchSlide, track, value, 0});
          }
          pitchSlideOfTrack[t] = target;
          slideCuedOnTrack[t] = true;
          break;
        }
        // 0xC0 TRANSPOSE (absolute): a signed semitone offset applied at once rather than glided. The
        // FF7 set uses it to reset to 0 and to restore -1 around loop bodies - "value 255" is -1 read
        // as a signed byte - and 5 events of it are in 103 Mako Reactor. Until now the Player applied
        // NO transpose at all, so the passage after the reset played a semitone high.
        //
        // It shares the PitchSlide state deliberately, and it is the ABSOLUTE member of the pair: `0xA4`
        // glides BY its operand, `0xC0` jumps TO its own, and both write the same accumulated offset.
        case 0xC0:
        {
          // A SECOND OPERAND BYTE, WHEN PRESENT, IS A FRACTION in sixteenths of a semitone (0..15) added to the
          // whole-semitone byte. Only the Lufia bridge emits it (its `$F6` detune is a ratio, not a semitone
          // count); every AKAO source carries one operand, so their transpose is unchanged.
          const int target = static_cast<int>(static_cast<std::int8_t>(e.raw[0])) * 16 +
                             (e.operandBytes >= 2 ? static_cast<int>(e.raw[1] & 0x0F) : 0);
          // Recorded SEPARATELY as well as in the slide state. Both are the same absolute quantity, so
          // 0xA4 and 0xC0 share `pitchSlideOfTrack` at the moment they are applied - but a note-on has
          // to know which of the two put the offset there. A slide belongs to one note and is cleared
          // by the next; a transpose belongs to the track and survives it.
          transposeOfTrack[t] = target;
          pitchSlideOfTrack[t] = target;
          slideCuedOnTrack[t] = true;
          cues_.push_back(Cue{frameOf(e.tick), CueKind::PitchSlide, track, target, 0});
          break;
        }
        // The SPU reverb. `a` is 1 for on and 0 for off, and 2 for "leave that alone" so a depth
        // change does not also switch the effect on. `b` is the depth, or -1 to leave it.
        case 0xC2:  // ReverbOn
          cues_.push_back(Cue{frameOf(e.tick), CueKind::Reverb, track, 1, -1});
          break;
        case 0xC3:  // ReverbOff
          cues_.push_back(Cue{frameOf(e.tick), CueKind::Reverb, track, 0, -1});
          break;
        case 0xEA:  // ReverbDepth: a 16-bit value in two operands, little-endian
          cues_.push_back(Cue{frameOf(e.tick), CueKind::Reverb, track, 2,
                              static_cast<std::int32_t>(e.raw[0]) |
                                  (static_cast<std::int32_t>(e.raw[1]) << 8)});
          break;
        // ---- FF9's reserved-voice commands, when the output driver says they mean that -----------------
        //
        // `0xFE` is a SUB-OPCODE space, not one command: in FF7's own sequences it is the measure marker
        // (a u16 measure number), while FF9 gives `10`/`11`/`1D`/`1E` the cursor and permission meanings
        // docs/82 §82.2.8 decoded. Whether these bytes mean the FF9 thing is a property of the driver the
        // user chose, never of the song, so the cues are built ONLY for a LowestPriority session that set
        // PlayerOptions::reservedVoiceCursor. Every FF7 session takes the old path untouched.
        case 0xFE: {
          if (allocationPolicy_ != config::ChannelAllocation::LowestPriority ||
              !options.reservedVoiceCursor) {
            break;
          }
          const std::uint8_t sub = e.raw[0];
          if (sub == 0x10 || sub == 0x11) {  // FE 10 N sets the cursor, FE 11 clears it
            cues_.push_back(Cue{frameOf(e.tick), CueKind::ReservedVoices, track, sub, e.raw[1]});
          } else if (sub == 0x1D || sub == 0x1E) {  // per-track permission to use the reserved block
            cues_.push_back(Cue{frameOf(e.tick), CueKind::ReservedVoices, track, sub, 0});
          }
          break;
        }
        default:
          break;
      }
      // Slur is a STATE, not an event: 0xCC turns it on and 0xCD off, and every note between them is
      // slurred. Read here, where the events are walked in order, so the flag on each NoteOn is the
      // state as of that note.
      if (e.opcode == 0xCC) {
        slurOfTrack[t] = true;
        continue;
      }
      if (e.opcode == 0xCD) {
        slurOfTrack[t] = false;
        continue;
      }
      // Portamento is a STATE too, and it has to be read in the same in-order walk so each note sees
      // the state as of itself. 0xDA's operand is a glide length in ticks (a raw 0 meaning 256, as
      // the format does elsewhere).
      if (e.opcode == 0xDA) {
        portamentoOfTrack[t] = true;
        portamentoSpeedOfTrack[t] = e.raw[0] == 0 ? 256 : static_cast<int>(e.raw[0]);
        continue;
      }
      if (e.opcode == 0xDB) {
        portamentoOfTrack[t] = false;
        continue;
      }
      if (e.category == Category::Note && e.key >= 0) {
        const std::int32_t hold = std::max(e.duration, 1);
        const bool slurred = slurOfTrack[t] && prevNoteEndOfTrack[t] >= e.tick;
        // PORTAMENTO (0xDA/0xDB): glide from the pitch this track is already sounding at to this
        // note's pitch, over `speed` ticks. Slur is the special case of this at one frame, so the
        // relationship to the code below is deliberate rather than duplicated: a slur JUMPS (one
        // retune, no new attack), a portamento GLIDES (a short run of retunes, then the note-on).
        //
        // The glide is emitted as a run of RETUNE cues - each is a NoteOn carrying `slur = true`, which
        // is precisely "retune the sounding voice without re-attacking it". That reuses the slur path
        // exactly, so the glide lands on the same pitches a slur would.
        //
        // WHY NOT PitchSlide, which looks like the obvious fit: PitchSlide's payload is SIXTEENTHS OF A
        // SEMITONE (apply() divides it by 16), while a note key is a note key. Emitting keys as
        // PitchSlide payloads produces a glide displaced by a factor of 16 - a silent, gross detune.
        // The first version of this did exactly that; the payload convention is what caught it.
        //
        // A glide needs a note to glide FROM. The first note after PortamentoOn has nothing, so it
        // plays normally: starting a glide from an invented pitch would detune the first note of a
        // phrase, which is the same mistake the slur path records having made.
        const bool gliding = portamentoOfTrack[t] && portamentoFromKey[t] >= 0 &&
                             portamentoFromKey[t] != e.key && !slurred;
        if (gliding) {
          const int fromKey = portamentoFromKey[t];
          const std::int32_t glideTicks = std::max(portamentoSpeedOfTrack[t], 1);
          const std::uint64_t startFrame = frameOf(e.tick);
          const std::uint64_t endFrame = frameOf(e.tick + glideTicks);
          // Steps are spread across the glide and CAPPED, for the same reason the 0xA4 fade caps its
          // steps: a long glide must not turn into thousands of cues, and the ear cannot hear the
          // difference between a smooth ramp and a finely-stepped one at this spacing.
          constexpr int kMaxGlideSteps = 64;
          const std::uint64_t span = endFrame > startFrame ? endFrame - startFrame : 0;
          const int steps = static_cast<int>(
              std::min<std::uint64_t>(span, static_cast<std::uint64_t>(kMaxGlideSteps)));
          if (steps > 0) {
            const double delta = static_cast<double>(e.key - fromKey) / static_cast<double>(steps);
            for (int s = 1; s < steps; ++s) {  // the last step is the note-on itself
              const int key = fromKey + static_cast<int>(std::lround(delta * s));
              if (key == fromKey) continue;
              const std::uint64_t frame =
                  startFrame + (span * static_cast<std::uint64_t>(s)) /
                                   static_cast<std::uint64_t>(steps);
              // b = −1: a glide/retune is not a new attack, so no velocity rides it — the
              // ringing voice keeps the factor its own key-on set (velocity lane).
              Cue glide{frame, CueKind::NoteOn, track, key, -1};
              glide.slur = true;  // retune, no new attack - the same path a slur uses
              cues_.push_back(glide);
            }
          }
        }
        portamentoFromKey[t] = e.key;
        // THE PITCH OFFSET IS CLEARED BY A NEW NOTE. This is the "sliding to the wrong notes" bug.
        //
        // `pitchSlideOfTrack` is an OFFSET FROM THE NOTE'S OWN KEY, and 0xA4/0xC0 set it as an
        // absolute quantity. But nothing ever reset it when the next note started, so the NEXT note
        // inherited the previous note's displacement and was played permanently sharp or flat by it.
        //
        // "318 You Can Hear the Cry of the Planet", track 8, is the clean case. Its A4 run is
        // +7 +5 -4 -3 +2 -7, and those operands are offsets from the note's key - the driver's own
        // register trace confirms each one lands on 2^(semitones/12) from the note. Measured:
        //
        //     first note   0 semitones  -> correct
        //     after +7     +7 semitones  -> correct
        //     after +5    +12 semitones  -> a fifth too high, and every note after it wrong
        //
        // That is exactly the reported symptom: "the first and second note play correctly, all the
        // rest do not". The third note is the first one whose starting pitch is wrong.
        //
        // Reset ONLY the slide. 0xC0 Transpose shares this state on purpose (both are the same
        // absolute quantity - see the note on 0xC0), and a transposed passage is meant to stay
        // transposed across its notes, so this must not clear a 0xC0 that is still in force. The
        // distinction that matters for a note is whether the offset came from a SLIDE (which belongs
        // to one note) or from a TRANSPOSE (which belongs to the track).
        pitchSlideOfTrack[t] = transposeOfTrack[t];
        // ---- AND THE RESET HAS TO REACH THE RENDER, AND IT HAS TO BE DECIDED ON THE RENDER'S STATE ----
        //
        //        // "the bends work but you have to reset the pitch when the next note plays or the next notes will
        // be too low pitched or high pitched depending on the direction of the slide."
        //
        // The assignment above used to BE the whole reset, and it was invisible to the audio. The
        // modulation state that actually bends a voice (`Modulation::pitchSlide`, applied as
        // `2^(pitchSlide/12)` in `applyModulation`) is only ever written by a `CueKind::PitchSlide` cue,
        // and a note-on pushed a NoteOn cue alone. So once a `0xA4` ramp had run to its target the render
        // kept that offset: every following note on the track played six semitones flat after The Fierce
        // Battle's down slide and six sharp after its up slide, until the NEXT slide cue happened to
        // arrive. The variable above only ever decided where the next ramp STARTS.
        //
        // AND THE CONDITION CANNOT BE "the builder's value changed", which is what the first version of
        // this cue used and what the user's Fabul report found still broken: "you're not resetting the
        // pitch back to 0 when the notes that don't bend are played." The builder's `pitchSlideOfTrack`
        // is reset by the note that follows a ramp, so by the next note it already reads 0 while the
        // RENDER is still bent - Fabul's note at tick 768 keyed on with `pitchSlideOfTrack == 0` and a
        // render still two semitones sharp, so no cue was emitted and every note after `$E6` stayed
        // bent. The fact that decides it is "a slide cue has ever driven this track", which is sticky.
        //
        // The cue goes out at the note's own frame; a track that has never seen a slide gains none. The
        // sort is stable and keeps this after the ramp's final step when they share a frame, so the note
        // attacks at its written pitch.
        // And the CT EFFECT player's slide-at-key-on, measured on 00.spc: when the slide was armed before
        // this track's first note, the driver keys the note on already one step into the slide, so the
        // note-on's pitch reset carries that first step instead of the bare transpose. The remaining steps
        // were scheduled one tick earlier by the 0xA4 branch above. Cleared here so only the first note of
        // the effect gets it.
        int resetOffset = transposeOfTrack[t];
        if (preStepArmed[t]) {
          resetOffset = transposeAtPreStep[t] + preStepOffset[t];
          preStepArmed[t] = false;
        }
        if (slideCuedOnTrack[t]) {
          cues_.push_back(Cue{frameOf(e.tick), CueKind::PitchSlide, track, resetOffset, 0});
        }
        noteSeenOnTrack[t] = true;
        // NOTE VELOCITY IN `b` (−1 = the source note carries none). The SquarePS2 decoder
        // puts the 0x11/0x12/0x13 byte on Event::operand; every other importer leaves
        // operandBytes=0 and keeps the historical b=0 cue — the Player's velocity lane
        // (PlayerOptions::noteVelocityLane, set for ffx/it OUTPUT drivers only, user
        // directive 2026-10-24) ignores those. -1 rather than 0 so a source that really
        // says velocity 0 (f(0)=0, silent by the measured law) is distinguishable from
        // "no velocity data".
        Cue noteOn{frameOf(e.tick), CueKind::NoteOn, track, e.key,
                   e.operandBytes > 0 ? std::clamp(e.operand, 0, 127) : -1};
        noteOn.slur = slurred;
        // PER-NOTE ARTICULATION: a ProgramChange IMMEDIATELY before this note at the SAME tick
        // belongs to this note, not merely to the track. Same-frame cues are applied grouped by
        // kind, and Program sorts before NoteOn, so without this the last Program of the frame
        // would be the one every same-tick note resolved to - which made FFX's stereo-pair halves
        // (and ac92a40's per-note chord art) play the wrong sample. See Cue::art in player.h.
        if (previous != nullptr && previous->tick == e.tick &&
            (previous->opcode == 0xA1 || previous->opcode == 0xF2)) {
          noteOn.art = static_cast<std::int16_t>(std::clamp(previous->operand, 0, 0x7FFF));
        }
        cues_.push_back(noteOn);
        // A SLUR IS ONE VOICE, SO IT GETS ONE NOTE-OFF. The note-off already scheduled for the note
        // being slurred away from is RETARGETED to the end of this note, and no second one is pushed.
        //
        // Without this the previous note's own note-off still arrived - on the slurred note's own frame,
        // or before it - and CUT the voice the slur had just bent. The mechanism counted as working
        // because a slurred note does not retrigger, which is exactly what the test checked; what it
        // SOUNDED like was the note being cut. Reported against "Still More Fighting", where the dguit
        // line slurs and the note dies instead of carrying: a test that only counts note-ons cannot see a
        // note-off that should not be there.
        if (slurred && pendingNoteOff[track] < cues_.size()) {
          cues_[pendingNoteOff[track]].frame = frameOf(e.tick + hold);
          cues_[pendingNoteOff[track]].a = e.key;
        } else {
          cues_.push_back(Cue{frameOf(e.tick + hold), CueKind::NoteOff, track, e.key, 0});
          pendingNoteOff[track] = cues_.size() - 1;
        }
        prevNoteEndOfTrack[t] = e.tick + hold;
      } else if (e.category == Category::Tie && pendingNoteOff[track] < cues_.size()) {
        // A TIE HAS NO SOUND OF ITS OWN: it extends the note before it by its own delta. The
        // decoder gives it its own category and the player only handled Category::Note, so every
        // tied note was played for its first delta and then stopped - which is the report "I have
        // notes that are stopping playing". 0x86 alone occurs 5,128 times in the FF7 set, and this
        // is what every held string and brass line is built from.
        //
        // The new end comes from the tempo map like every other tick-to-frame conversion, so a tie
        // across a tempo change lands where the music does rather than where a fixed rate would.
        cues_[pendingNoteOff[track]].frame =
            static_cast<std::uint64_t>(frameOf(e.tick + std::max(e.deltaTime, 0)));
      }
    }
  }

  // Fallback for raw/unrealized Genesis sequences carrying `sequence.sourcePitchSlides`
  // without explicit `0xA4` events in `track.events`.
  if (!sequence.sourcePitchSlides.empty()) {
    struct NoteSpan {
      std::int32_t start = 0;
      std::int32_t end = 0;
      double pitch = 60.0;
    };
    for (std::size_t t = 0; t < trackCount; ++t) {
      if (hasExplicitA4[t]) continue;
      std::vector<NoteSpan> spans;
      for (const Event& e : sequence.tracks[t].events) {
        if (e.category == Category::Note && e.key >= 0) {
          spans.push_back(NoteSpan{e.tick, e.tick + std::max(e.duration, 1),
                                   static_cast<double>(e.key)});
        }
      }
      if (spans.empty()) continue;
      std::sort(spans.begin(), spans.end(),
                [](const NoteSpan& a, const NoteSpan& b) { return a.start < b.start; });
      const std::uint8_t trackId = static_cast<std::uint8_t>(t);
      const int baseTranspose = transposeOfTrack[t];
      bool emittedAny = false;
      std::int32_t lastBentNoteStart = -1;
      for (const auto& s : sequence.sourcePitchSlides) {
        if (s.track != trackId) continue;
        // Find the active note span containing s.tick.
        const NoteSpan* owner = nullptr;
        for (const auto& n : spans) {
          if (n.start <= s.tick && s.tick < n.end) {
            owner = &n;
            break;
          }
          if (n.start <= s.tick) owner = &n;
        }
        if (owner == nullptr) continue;
        const int offsetSixteenths = static_cast<int>(
            std::lround((s.endPitch - owner->pitch) * 16.0)) + baseTranspose;
        cues_.push_back(Cue{frameOf(s.tick), CueKind::PitchSlide, trackId, offsetSixteenths, 0});
        emittedAny = true;
        if (owner->start != lastBentNoteStart) {
          // Ensure the next note resets back to baseTranspose even if it had no 0xA4 reset cue.
          for (const auto& n : spans) {
            if (n.start > owner->start) {
              cues_.push_back(Cue{frameOf(n.start), CueKind::PitchSlide, trackId, baseTranspose, 0});
              break;
            }
          }
          lastBentNoteStart = owner->start;
        }
      }
      if (emittedAny) {
        slideCuedOnTrack[t] = true;
      }
    }
  }

  // Sorted by frame, then track, then cue kind. The KEY is the kind's enum order — which is why that
  // order is documented on the enum and not here.
  //
  // This comment used to claim "a NoteOff that shares a frame with a NoteOn must not silence the new
  // note, so NoteOff is emitted before NoteOn", while the enum ordered NoteOn first and the
  // comparison below therefore did the opposite. The comment described the intent and the code
  // encoded its negation, so a monophonic line whose off coincided with the next on went silent from
  // that point on. Found by a synthetic sequence: the level was fine for three tenths of a second and
  // then zero, which reads like a fade bug and is not one.
  // ---- THE SOURCE DRIVER'S PER-NOTE VOLUME ENVELOPE (FF4's 0xDC) --------------------------------
  //
  // One entry per note whose 0xDC program ends in a decay (the driver's stepper clears ADSR1 at the
  // program's final 0x00, so the voice decays on its GAIN byte while the gate is open - docs/27, driver
  // `$11F7` in the everything8215/ff4 disassembly). It arrives as MODEL data rather than stream bytes
  // because a same-tick control event before a note makes the AKAO encoder push that note forward
  // (measured: Main Theme track 5 note 26 landed 45 ticks late; `ff4_spc_export` guards that invariant).
  //
  // Each entry becomes the same run of instant Volume cues an explicit 0xA9 produces, which the render
  // already applies to a SOUNDING voice. The first cue restores the program's first level on the note's own
  // tick: expression is not a state a key-on resets, so without it the previous note's decay would silence
  // this one. The decay itself is exponential in the hardware; this run is linear over the note's span to
  // the level the exponential has actually reached at its end, which is what the ear keys on.
  for (const auto& decay : sequence.driverExpressionDecays) {
    const int decayTrack = static_cast<int>(decay.track);
    if (decayTrack < 0 || static_cast<std::size_t>(decayTrack) >= trackCount) continue;
    const int start = static_cast<int>(decay.from);
    const int target = static_cast<int>(decay.to);
    const int length = std::max<int>(1, static_cast<int>(decay.length));
    const std::uint8_t trackId = static_cast<std::uint8_t>(decayTrack);
    const std::size_t trackIndex = static_cast<std::size_t>(decayTrack);
    expressionOfTrack[trackIndex] = start;
    cues_.push_back(Cue{frameOf(decay.tick), CueKind::Volume, trackId,
                        volumeOfTrack[trackIndex], start});
    const int steps = std::clamp(length, 1, 64);
    // THE HARDWARE'S GAIN DECAY IS EXPONENTIAL IN AMPLITUDE (see
    // `Sequence::driverExpressionDecaysExponential`): a sound-effect import asks for geometric
    // interpolation between the two recorded levels, which is the same curve in the expression domain
    // because the player's VOLL law is affine in expression; a song keeps the linear ramp it was
    // calibrated with.
    if (sequence.driverExpressionDecaysExponential && start > 0 && target > 0 && target < start) {
      const double logRatio = std::log(static_cast<double>(target) / static_cast<double>(start));
      for (int step = 1; step <= steps; ++step) {
        const double shaped = static_cast<double>(start) *
                              std::exp(logRatio * static_cast<double>(step) / steps);
        const int value = std::clamp(static_cast<int>(std::lround(shaped)), 1, start);
        const std::int32_t tick = decay.tick + (length * step) / steps;
        cues_.push_back(Cue{frameOf(tick), CueKind::Volume, trackId,
                            volumeOfTrack[trackIndex], value});
      }
    } else {
      for (int step = 1; step <= steps; ++step) {
        const int value = start + (target - start) * step / steps;
        const std::int32_t tick = decay.tick + (length * step) / steps;
        cues_.push_back(Cue{frameOf(tick), CueKind::Volume, trackId,
                            volumeOfTrack[trackIndex], value});
      }
    }
    expressionOfTrack[trackIndex] = target;
  }

  std::stable_sort(cues_.begin(), cues_.end(), [](const Cue& a, const Cue& b) {
    if (a.frame != b.frame) return a.frame < b.frame;
    if (a.track != b.track) return a.track < b.track;
    return static_cast<int>(a.kind) < static_cast<int>(b.kind);
  });

  // ---- WHICH TRACKS ARE PMON MODULATORS, decided from the cue stream and NOT from runtime state ----------
  //
  // The user's rule (Voice of Lavos, 2026-10-20): "If a channel is silent but is still a modulator wave, it
  // should still be affecting the carrier wave." A muted track must therefore stay KEYED so its envelope
  // (the PMON input) keeps running. But the mute decision is made when the NOTE is applied, while the
  // carrier's 0xC6 may be applied later in the same frame -- so consulting `pitchModOfTrack_` there would
  // miss the first note. This table is built once, from the sorted cue stream: a 0xC6 on track U marks the
  // track below it as a modulator, which is the driver's ordered pairing and the OneToOne voice map.
  for (const Cue& cue : cues_) {
    if (cue.kind != CueKind::PitchModOn) continue;
    if (cue.track > 0 && cue.track < pmonSourceOfTrack_.size()) pmonSourceOfTrack_[cue.track - 1] = true;
  }

  // What each track DECLARES as its instrument, from its earliest program change, for labelling a
  // track list before anything has played. The cues are sorted by frame above, so the first Program
  // cue seen per track is its earliest.
  //
  // Normalised exactly as apply() normalises it, so the label names the articulation that will
  // actually sound rather than the raw byte.
  declaredProgram_.assign(trackCount, 0);
  {
    std::vector<bool> seen(trackCount, false);
    for (const Cue& cue : cues_) {
      if (cue.kind != CueKind::Program) continue;
      if (cue.track >= trackCount || seen[cue.track]) continue;
      seen[cue.track] = true;
      const std::int32_t program = cue.a < 0 ? 0 : cue.a;
      declaredProgram_[cue.track] = static_cast<std::uint8_t>(resolveProgram(program));
    }
  }

  // The PSF's declared playback window. When one is given it REPLACES the sequence's own end: the
  // file is saying how long to play, and for a looping song that is longer than the sequence - 101 The
  // Prelude declares 4:19 against a 2:34 sequence, so it is meant to loop and then fade.
  ignoreWindowWhenLooping_ = options.ignoreWindowWhenLooping;
  if (options.playbackSeconds > 0.0) {
    windowLengthFrames_ = static_cast<std::uint64_t>(options.playbackSeconds *
                                                     static_cast<double>(options.sampleRate));
    fadeFrames_ = options.fadeSeconds > 0.0
                      ? static_cast<std::uint64_t>(options.fadeSeconds *
                                                   static_cast<double>(options.sampleRate))
                      : 0;
    totalFrames_ = windowLengthFrames_ + fadeFrames_;
  } else {
    windowLengthFrames_ = 0;
    fadeFrames_ = 0;
    totalFrames_ = static_cast<std::uint64_t>(totalSeconds_ * options.sampleRate);
  }
}

// --- the dynamic-engagement getters the VU meters read --------------------------------------
//
// These are the ONLY source of the transport's channel display (docs/83 §4): no second model, no
// UI-side allocation. In OneToOne mode they report the fixed mapping, so the meters behave exactly as
// they did before this feature existed; in LowestPriority mode the allocator publishes `voiceTrack_`.
std::string Player::effectsDebugSummary() const {
  // BOTH EFFECT FAMILIES, because "the preview has no echo" means different things depending on which one
  // the song should be running. A PS1 song has no S-DSP state (the reverb is the effect); a SNES song has
  // the S-DSP echo and the PS1 reverb is inert. A SNES IMPORT UNDER A PS1 TARGET is the third case: the
  // model still carries the echo, but the target forbids the path, so the summary says so rather than
  // claiming either family is running it.
  std::string out = "snesEcho[";
  if (snesEchoModelPresent_ && !snesEchoAllowed_) {
    out += "present,not-allowed-by-target";
  } else if (snesEcho_.present()) {
    out += snesEcho_.enabled() ? "present,enabled" : "present,disabled";
    out += ",steps=" + std::to_string(snesEcho_.processedSteps());
    out += ",audible=" + std::to_string(snesEcho_.audibleSteps());
    out += ",volume=" + std::to_string(snesEcho_.volume());
  } else {
    out += "absent";
  }
  out += "] psxReverb[";
  out += reverbUnitEnabled() ? "enabled" : "disabled";
  out += ",songOn=" + std::to_string(songReverbEnabled_ ? 1 : 0);
  out += "]";
  return out;
}

Player::VoiceStatus Player::voiceStatus(std::size_t voice) const noexcept {
  VoiceStatus status;
  if (voice >= chip::spu::kVoiceCount) return status;
  const std::uint64_t mask = soundingVoices_.load(std::memory_order_relaxed);
  status.level = voiceLevels_[voice].load(std::memory_order_relaxed);
  status.track = voiceTrack_[voice].load(std::memory_order_relaxed);
  status.steals = voiceSteals_[voice].load(std::memory_order_relaxed);
  if (allocationPolicy_ == config::ChannelAllocation::LowestPriority) {
    // ENGAGED MEANS THE ALLOCATOR HOLDS THE VOICE, which is what the dynamic strip's labels describe:
    // published at the grant and cleared by the detach, so a voice newly granted (envelope still 0) is
    // already engaged and a released one stays engaged while its tail rings.
    status.engaged = status.track != 0xFF;
    return status;
  }
  status.engaged = ((mask >> voice) & 1u) != 0u;
  if (status.track == 0xFF) {
    // OneToOne: the fixed primary mapping. Overlay (0xF4) and alternate (0xF8) layers are reported by
    // their own getters, so a strip can show them without this one claiming the track's number.
    for (std::size_t track = 0; track < voiceOfTrack_.size(); ++track) {
      if (voiceOfTrack_[track] == voice) {
        status.track = static_cast<std::uint8_t>(track);
        break;
      }
    }
  }
  return status;
}

std::uint8_t Player::voiceOfTrack(std::size_t track) const noexcept {
  if (track >= voiceOfTrack_.size()) return 0xFF;
  if (allocationPolicy_ != config::ChannelAllocation::LowestPriority) {
    return voiceOfTrack_[track];
  }
  for (std::size_t voice = 0; voice < voiceTrack_.size(); ++voice) {
    if (voiceTrack_[voice].load(std::memory_order_relaxed) == track) {
      return static_cast<std::uint8_t>(voice);
    }
  }
  return 0xFF;
}

// --- the tempo map -----------------------------------------------------------------------
//
// A linear scan is fine for a handful of points (the busiest FF7 song has 27) and is clearer than a
// binary search whose boundary conditions would need their own test. These run once per cue when the
// song is built and once per UI frame for the playhead.

std::uint64_t Player::frameAtTick(std::int32_t tick) const noexcept {
  if (tempoMap_.empty() || tick <= 0) return 0;
  std::size_t index = 0;
  for (std::size_t i = 1; i < tempoMap_.size(); ++i) {
    if (tempoMap_[i].tick <= tick) {
      index = i;
    } else {
      break;
    }
  }
  const TempoPoint& point = tempoMap_[index];
  const double frames = static_cast<double>(point.startFrame) +
                        static_cast<double>(tick - point.tick) * point.secondsPerTick *
                            static_cast<double>(sampleRate_);
  return static_cast<std::uint64_t>(frames < 0.0 ? 0.0 : frames);
}

std::int32_t Player::tickAtFrame(std::uint64_t frame) const noexcept {
  if (tempoMap_.empty()) return 0;
  std::size_t index = 0;
  for (std::size_t i = 1; i < tempoMap_.size(); ++i) {
    if (tempoMap_[i].startFrame <= frame) {
      index = i;
    } else {
      break;
    }
  }
  const TempoPoint& point = tempoMap_[index];
  const double framesPerTick = point.secondsPerTick * static_cast<double>(sampleRate_);
  if (framesPerTick <= 0.0) return point.tick;
  const double ticks = static_cast<double>(frame - point.startFrame) / framesPerTick;
  return point.tick + static_cast<std::int32_t>(ticks);
}

double Player::tickAtFrameF(double frame) const noexcept {
  if (tempoMap_.empty() || frame <= 0.0) return 0.0;
  std::size_t index = 0;
  for (std::size_t i = 1; i < tempoMap_.size(); ++i) {
    if (static_cast<double>(tempoMap_[i].startFrame) <= frame) {
      index = i;
    } else {
      break;
    }
  }
  const TempoPoint& point = tempoMap_[index];
  const double framesPerTick = point.secondsPerTick * static_cast<double>(sampleRate_);
  if (framesPerTick <= 0.0) return static_cast<double>(point.tick);
  return static_cast<double>(point.tick) +
         (frame - static_cast<double>(point.startFrame)) / framesPerTick;
}

double Player::secondsAtTick(std::int32_t tick) const noexcept {
  if (tempoMap_.empty() || tick <= 0) return 0.0;
  std::size_t index = 0;
  for (std::size_t i = 1; i < tempoMap_.size(); ++i) {
    if (tempoMap_[i].tick <= tick) {
      index = i;
    } else {
      break;
    }
  }
  const TempoPoint& point = tempoMap_[index];
  return point.startSeconds + static_cast<double>(tick - point.tick) * point.secondsPerTick;
}

double Player::bpmAtTick(std::int32_t tick) const noexcept {
  if (tempoMap_.empty()) return bpm_;
  std::size_t index = 0;
  for (std::size_t i = 1; i < tempoMap_.size(); ++i) {
    if (tempoMap_[i].tick <= tick) {
      index = i;
    } else {
      break;
    }
  }
  return tempoMap_[index].bpm;
}

void Player::applyRewind() noexcept {
  nextCue_ = 0;
  framesRendered_ = 0;
  elapsedFrames_ = 0;
  finished_ = false;
  notesTriggered_ = 0;
  notesEnded_ = 0;
  cuesApplied_ = 0;
  // Per-track state is part of "the song from the start" too. Leaving it alone meant a rewind kept
  // whatever program, volume, pan and envelope the END of the song had left behind, and the music
  // would start on the wrong instrument unless an event happened to reset it at tick 0.
  std::fill(programOfTrack_.begin(), programOfTrack_.end(), static_cast<std::uint8_t>(0));
  std::fill(noAttackOfTrack_.begin(), noAttackOfTrack_.end(), false);
  std::fill(gainOfTrack_.begin(), gainOfTrack_.end(), kVolumeUnity);
  std::fill(panOfTrack_.begin(), panOfTrack_.end(), 64);
  std::fill(drumKitOfTrack_.begin(), drumKitOfTrack_.end(), -1);
  std::fill(alternateOnOfTrack_.begin(), alternateOnOfTrack_.end(), false);
  std::fill(nextNoteUseAlternateOfTrack_.begin(), nextNoteUseAlternateOfTrack_.end(), true);
  for (auto& fields : adsrOfTrack_) {
    fields = (bank_ && !bank_->empty()) ? bank_->articulations[0].adsrFields
                                        : std::array<std::uint8_t, 8>{};
  }
  // Modulation is part of "the song from the start" too, and leaving it alone was a bug: a track that
  // had vibrato armed kept it across a rewind, with a start time pointing at a position the song no
  // longer occupied. The captured note values go with it, because a stale one would be applied to a
  // voice that has not been keyed yet.
  for (Modulation& m : modulation_) m = Modulation{};
  std::fill(noiseSplitOfTrack_.begin(), noiseSplitOfTrack_.end(), -1);
  std::fill(noiseZoneShiftOfTrack_.begin(), noiseZoneShiftOfTrack_.end(), 0);
  std::fill(voiceBasePitch_.begin(), voiceBasePitch_.end(), static_cast<std::uint16_t>(0));
  std::fill(voiceBaseLeft_.begin(), voiceBaseLeft_.end(), 0);
  std::fill(voiceBaseRight_.begin(), voiceBaseRight_.end(), 0);
  std::fill(altVoiceBasePitch_.begin(), altVoiceBasePitch_.end(), static_cast<std::uint16_t>(0));
  std::fill(altVoiceBaseLeft_.begin(), altVoiceBaseLeft_.end(), 0);
  std::fill(altVoiceBaseRight_.begin(), altVoiceBaseRight_.end(), 0);
  // NON and PMON are chips registers rather than per-note state, so they are part of "the song from the
  // start" as well: a track that had 0xC6 PitchModOn and no matching 0xC7 would keep modulating for
  // ever after a rewind. Cleared here and re-established by the state cues the rewind replays. The
  // noise CLOCK is deliberately NOT cleared - the chip's `resetState` keeps it, because a rewind
  // restarts the generator rather than losing the driver's setting.
  noiseMask_ = 0;
  pitchModMask_ = 0;
  chip_.setNoiseMask(0);
  chip_.setPitchModulationMask(0);
  // AND THE DYNAMIC ALLOCATOR IS PART OF "THE SONG FROM THE START". A rewind restarts playback, so the
  // grants, the FF9 cursor/permission and the two cumulative counters (steals and drops, documented as
  // "since playback started") all go back to their initial state, exactly like notesTriggered_. The cue
  // stream then re-allocates every note from the beginning.
  if (dynamicAllocation()) resetDynamicVoiceState(true);
  std::fill(noiseOfTrack_.begin(), noiseOfTrack_.end(), false);
  std::fill(pitchModOfTrack_.begin(), pitchModOfTrack_.end(), false);
  // THE ECHO SEND IS A REGISTER TOO. A rewind restarts the song, and a track that had turned its echo
  // off by the end would otherwise still be dry at the start (or wet, in the other direction). Cleared
  // here; the cues replayed from tick 0 are what set it back.
  std::fill(reverbOnOfTrack_.begin(), reverbOnOfTrack_.end(), false);
  songReverbEnabled_ = false;
  setReverbEnabled(false);
  chip_.setReverbSendMask(0);
  refreshModulationArmed();
  for (auto& voice : chip_.voices) {
    voice.on = false;
    voice.envelope = chip::spu::Envelope{};
    voice.pitchCounter = chip::spu::Pitch{};
    voice.history = chip::spu::History{};
    voice.loop = chip::spu::LoopState{};
    voice.hasSamples = false;
    voice.reverbSend = false;
  }
  // AND THE OUTPUT STAGE. It is NOT per-voice - the decimation delay line, the chip clock's carried
  // remainder and the noise shift register still hold samples from the pass that just ended, so a
  // replay of the same span is not identical to the first play. Measured: 58 samples differed between
  // a play and a replay without this, 0 with it. It deliberately does not reset the voices, which made
  // the replay worse (232 samples) rather than better.
  chip_.resetRenderState();
}

double lfoRateHzForCode(int code, int shape) noexcept {
  const int divisor = code <= 0 ? 1 : code;
  const LfoForm* form = lfoForm(static_cast<unsigned>(shape));
  const double loopLength = (form != nullptr && form->count > 3)
      ? static_cast<double>(form->count - 3 - form->loopStart)
      : 39.0;
  const double effectiveLoop = loopLength > 0.0 ? loopLength : 39.0;
  // In the FF7 SPU driver (0x8002EE44/0x8002EF14), the LFO table is advanced by 1 entry
  // every `code` driver ticks (~243.75 Hz = kAkaoVibratoRate1Hz * 39).
  // Therefore the LFO cycle frequency in Hz is (kAkaoVibratoRate1Hz * 39.0) / (code * loopLength).
  return (kAkaoVibratoRate1Hz * 39.0) / (static_cast<double>(divisor) * effectiveLoop);
}

void Player::applyVoiceStepLimit(chip::spu::Voice& voice, std::uint32_t storedRateHz) noexcept {
  // THE CHIP'S PHYSICAL CEILING, per voice, from the sample's stored rate - not from the pitch register.
  //
  // THE GEOMETRY BELONGS TO THE SOURCE: an S-DSP-authored voice (PitchRange::WrapSnes marks that session) is
  // rendered by a chip that cannot advance more than one four-sample BRR group
  // per 32 kHz DSP sample: the ceiling is 0x4000 source samples-per-DSP-sample in REGISTER units, which in
  // this model's per-output-sample pitch units is 0x4000 * storedRateHz / outputRate (derivation in
  // chip::spu::snesStepLimit, spu_pitch.h). That is 11889 at 44100 Hz output for a 32000-Hz-stored BRR
  // row (10923 at the app's 48000 Hz output), NOT 0x7FFF - the 0x7FFF of the first PM fix was the
  // interpolation position's saturation, which let a PM carrier advance up to twice the hardware rate
  // (measured p99 932 cents sharp).
  //
  // The property belongs to the VOICE (its sample's stored rate), so it is set here at key-on and left
  // alone by the pitch LFO. A non-S-DSP session keeps the PSX SPU's own 0x4000, which is exactly what the
  // chip already enforced, so PSX output is byte-identical.
  voice.stepLimit = pitchRange_ == PitchRange::WrapSnes
                        ? chip::spu::snesStepLimit(storedRateHz, sampleRate_)
                        : (unboundedPitch_ ? static_cast<std::uint16_t>(0xFFFFu)
                                           : chip::spu::kPitchMax);
}

void Player::applyModulationCue(const Cue& cue) noexcept {
  // One implementation, used by both the live cue path and the seek/loop state replay. A seek that
  // restored the instrument and volume but not the vibrato would land in the middle of a phrase with
  // the modulation of wherever the playhead happened to be.
  Modulation& m = modulation_[cue.track];
  switch (cue.kind) {
    case CueKind::Vibrato:
      // a is the rate CODE, b is the SHAPE. The depth is deliberately NOT touched here: it belongs to
      // the separate 0xB5 cue, and setting it from this one was the bug docs/10 describes.
      //
      // The rate is a tick divisor on the driver's ~243.75 Hz LFO clock. lfoRateHzForCode converts the
      // rate code and shape to the cycle frequency in Hz: for Shape 6 (loop length 39), it is 6.25 / code Hz;
      // for 2-step flutter shapes (Shape 3/5), rate 3 produces ~40.6 Hz.
      if (cue.b > 0) m.vibratoShape = cue.b;
      if (cue.a > 0) {
        m.vibratoRateHz = lfoRateHzForCode(cue.a, m.vibratoShape);
        if (m.vibratoShape == kSdspSoftwareLfoShape) {
          // THE S-DSP SOFTWARE LFO IS TICK-LOCKED, NOT CLOCKED: `rate` counts 1/256 of a phase cycle
          // per DRIVER TICK, so its frequency depends on the tick length in force at this cue (the
          // tempo map answers it). Nothing else emits this shape, so no existing path changes.
          const std::int32_t tick = tickAtFrame(cue.frame);
          const double tickSeconds =
              std::max(secondsAtTick(tick + 1) - secondsAtTick(tick),
                       1.0 / static_cast<double>(sampleRate_));
          m.vibratoRateHz = static_cast<double>(cue.a) / (256.0 * tickSeconds);
          m.vibratoTickSeconds = tickSeconds;
        }
      }
      m.vibrato = true;
      // The delay is carried in frames and counted from the LAST KEY-ON, not from this cue. See
      // Modulation in player.h for the measurement: the user's recording of a real SPU player shows
      // the delay restarting at every note (Tifa's Theme, delay 96 = 1.47 s, dead flat from each
      // onset). A 0xB4 that arrives strictly INSIDE a sounding note re-times that note's LFO from the
      // note's own onset with the new delay - and the FF7 set cannot contradict that choice, because
      // it contains no such event: of 1086 0xB4/0xB8 arm events over the 90 songs, 795 land before the
      // track's first note, 268 at a note's onset and 23 in a gap, and ZERO strictly inside a sounding
      // note (scratch/vib_census.py).
      m.vibratoDelaySeconds = static_cast<double>(cue.c) / static_cast<double>(sampleRate_);
      // THE FF5-CLASS DRIVER'S DEPTH RAMP (docs/175 WP-D): the envelope is THREE LFO CYCLES long,
      // in four steps of 1/4, 1/2, 3/4 and full amplitude. That is the driver's own annotation of
      // `$0d17` ("calculate vibrato/tremolo amplitude") in ff5spc.asm:
      //
      //   ; |       delay      envelope (3 cycles)                              |
      //   ; |   |<--------->|<----->|<----->|<----->|<----->|<----->|<----->|  |
      //   ; |                  1/4     1/2     3/4     full    full           |
      //
      // and the code matches it: `$0d17` takes the low bits of the LFO phase counter in `$34`, and
      // bit 0 halves twice (`lsr a` twice = x1/4), bit 1 once (x1/2), bit 2 gives x3/4, clearing
      // each as it goes; `$34 == 0` is the full amplitude. Measured against the spcplay oracle on
      // Sealed Away and Lenna's Theme: the swing reaches 1/4 at ~0.35 s after the delayed onset,
      // 1/2 at ~0.5 s, 3/4 at ~0.65 s and full at ~0.85 s — one LFO period per step, 3 periods in
      // all (0.57 s at the corpus's 5.3 Hz), which is the "3 cycles" above.
      //
      // Ours used to jump straight to full depth the moment the delay expired, which reached the
      // cartridge's full swing in half its time — the user's "FF5 vibrato delay 2x too fast".
      if (ff5VibratoDepthRamp_ && m.vibratoRateHz > 0.0) {
        m.vibratoRampSeconds = 3.0 / m.vibratoRateHz;  // three LFO cycles
      }
      break;
    case CueKind::VibratoDepth:
      if (cue.a >= 0) m.vibratoDepth = static_cast<double>(cue.a);
      break;
    case CueKind::VibratoOff:
      m.vibrato = false;
      break;
    case CueKind::Tremolo:
      if (cue.b > 0) m.tremoloShape = cue.b;
      if (cue.a > 0) {
        m.tremoloRateHz = lfoRateHzForCode(cue.a, m.tremoloShape);
        if (m.tremoloShape == kSdspSoftwareLfoShape) {
          // Same tick-locked conversion as the vibrato above (N-SPC $EB's rate operand).
          const std::int32_t tick = tickAtFrame(cue.frame);
          const double tickSeconds =
              std::max(secondsAtTick(tick + 1) - secondsAtTick(tick),
                       1.0 / static_cast<double>(sampleRate_));
          m.tremoloRateHz = static_cast<double>(cue.a) / (256.0 * tickSeconds);
        }
      }
      m.tremolo = true;
      // Per-note delay, exactly as the vibrato above, and inferred from the identical 0xB8 operand
      // layout rather than from a measurement of its own.
      m.tremoloDelaySeconds = static_cast<double>(cue.c) / static_cast<double>(sampleRate_);
      break;
    case CueKind::TremoloDepth:
      if (cue.a >= 0) m.tremoloDepth = static_cast<double>(cue.a);
      break;
    case CueKind::TremoloOff:
      m.tremolo = false;
      break;
    case CueKind::SdspVibratoFade:
      // THE S-DSP DRIVER'S $F0 FADE-IN (N-SPC): over `length` ticks after every note's LFO start the
      // depth ramps from 0 to the depth the 0xB5 set, then holds. The render applies it in
      // `applyModulation`; nothing is stepped at build time.
      if (cue.a > 0) m.vibratoFadeTicks = cue.a;
      break;
    case CueKind::PanLfo:
      // a is the rate, b is the SHAPE, and there is no delay - 0xBC carries two operands, which the
      // reference confirms by reading raw_rate then type and nothing else.
      if (cue.b > 0) m.panShape = cue.b;
      if (cue.a > 0) m.panRateHz = lfoRateHzForCode(cue.a, m.panShape);
      m.panLfo = true;
      m.panStartSeconds = static_cast<double>(cue.frame) / static_cast<double>(sampleRate_);
      break;
    case CueKind::PanLfoDepth:
      if (cue.a >= 0) m.panDepth = static_cast<double>(cue.a);
      m.panFadeSeconds = cue.b > 0 ? static_cast<double>(cue.b) * 0.01 : 0.0;
      break;
    case CueKind::PanLfoOff:
      m.panLfo = false;
      break;
    case CueKind::Tuning:
      // Absolute, so it replaces rather than accumulates. Kept apart from pitchSlide so a 0xC0
      // transpose reset cannot wipe out a detune.
      m.tuning = static_cast<double>(cue.a) / 16.0;
      break;
    case CueKind::PitchSlide: {
      const double next = static_cast<double>(cue.a) / 16.0;
      const bool returningToBase = (m.pitchSlide != 0.0 && next == 0.0);
      m.pitchSlide = next;
      // When a slide returns to 0.0 with no vibrato or tuning active, applyModulation skips the
      // voice (pitchSlide == 0.0 and slideRatio == 1.0), leaving voice.pitch stuck at the
      // penultimate step (e.g. every D6 02 note in 216 Awakening track 13 froze halfway between
      // previousKey and newKey). Restore the note's written base pitch immediately.
      if (returningToBase && !m.vibrato && m.tuning == 0.0 &&
          cue.track < voiceOfTrack_.size() && cue.track < voiceBasePitch_.size()) {
        const std::size_t v = voiceOfTrack_[cue.track];
        if (v < chip::spu::kVoiceCount && voiceBasePitch_[cue.track] > 0) {
          chip_.voices[v].pitch = voiceBasePitch_[cue.track];
        }
        const std::uint8_t alt = alternateVoiceOfTrack_[cue.track];
        if (alt != kNoAlternateVoice && alt < chip::spu::kVoiceCount &&
            altVoiceBasePitch_[cue.track] > 0) {
          chip_.voices[alt].pitch = altVoiceBasePitch_[cue.track];
        }
      }
      break;
    }

    // The reverb lives here rather than in its own handler because this function is the one thing both
    // the live cue path and the seek/loop state replay call. Putting it anywhere else is how a seek
    // ends up restoring the instrument and the vibrato but not the reverb.
    case CueKind::Reverb:
      // THE HARDWARE GATE FIRST: the selected output driver (`it`, the NDS rows) may have no reverb unit
      // at all, and then no send the model carries — native or injected by the ReverbDialog — may enable
      // one. `songReverbEnabled_` stays false and the render chunk's `setReverbEnabled` keeps the unit
      // off for the whole session (driver.h's driverSupportsReverb states the law).
      if (!reverbSupported_) break;
      // `0xC2`/`0xC3` name a TRACK, and the real FF7 driver sets the echo-send (EON) bit of that track's
      // VOICE: a stock FF7 song carries one `0xC2` per track, and the driver's EON mask grows bit by bit
      // as the voices key on. TWO FACTS FOLLOW, and the old comment here stopped after the first:
      //
      //   * whether the reverb unit RUNS at all is the OR across tracks (`songReverbEnabled_`);
      //   * the WET INPUT is per voice - only the voices whose own bit is set feed it. The engine used
      //     to take the full dry mix as the reverb input, so one channel's EchoOff was inaudible while
      //     any other channel still asked for echo. That is the user's "it's not shutting off the
      //     reverb send in the sequencer", on The Final Battle's late `EB`s.
      //
      // Both are updated here and the per-voice half is applied by `applyTrackReverbSend`, so the seek /
      // loop replay (which calls this function) restores the same registers the live path set.
      if (cue.a == 0 || cue.a == 1) {
        if (cue.track >= 0) {
          if (static_cast<std::size_t>(cue.track) >= reverbOnOfTrack_.size()) {
            reverbOnOfTrack_.resize(static_cast<std::size_t>(cue.track) + 1, false);
          }
          reverbOnOfTrack_[static_cast<std::size_t>(cue.track)] = (cue.a == 1);
          applyTrackReverbSend(static_cast<std::size_t>(cue.track));
        }
        songReverbEnabled_ = std::any_of(reverbOnOfTrack_.begin(), reverbOnOfTrack_.end(),
                                         [](bool on) { return on; });
        // The SNES echo's wet return is decided per RENDER CHUNK, not here (bypass/solo are read there
        // and the 0xC2 detail above is the only per-track fact it needs), so this line belongs to the PS1
        // path only. Writing it unconditionally would be harmless for the S-DSP unit - the chunk overrides
        // it - but keeping it here makes the PS1 render byte-identical to before `snesEcho` existed.
        if (!(snesEcho_.present() && snesEchoAllowed_)) setReverbEnabled(songReverbEnabled_);
      }
      if (cue.b >= 0) {
        // THE DEPTH CUE IS THE SONG'S OWN ECHO VOLUME in SNES terms: the FF4/FF5/FF6 converters write
        // `$D4`/`$F5`/`$F2 EchoVolume` here as EVOL scaled onto PSX's full-wet range. The S-DSP unit
        // inverts that scale; the PS1 path keeps using it as a wet depth.
        if (snesEcho_.present() && snesEchoAllowed_) {
          snesEcho_.setVolumeFromDepth(static_cast<std::uint16_t>(cue.b));
        } else {
          setReverbDepth(static_cast<std::uint16_t>(cue.b));
        }
      }
      break;
    // This switch is PARTIAL BY DESIGN: only the modulation cues reach this function, and the others
    // are handled in apply(). The default is therefore required here, and it is what stops C4062 from
    // firing - which is correct, because the enum telling us "Program is not handled" would be noise.
    //
    // apply() and resetToFrame() are the switches that must be exhaustive, and with C4062 enabled as
    // an error (core/CMakeLists.txt) an omitted case there is a COMPILE ERROR. That is the guard this
    // round added, after a new cue kind went missing from one of them and silently did nothing.
    default:
      break;
  }
  refreshModulationArmed();
}

void Player::refreshModulationArmed() noexcept {
  bool any = false;
  for (const Modulation& m : modulation_) {
    if (m.vibrato || m.tremolo || m.pitchSlide != 0.0 || m.panLfo || m.tuning != 0.0) {
      any = true;
      break;
    }
  }
  modulationArmed_.store(any, std::memory_order_relaxed);
}

// Vibrato moves the voice's pitch; tremolo moves its per-side volume. Both are applied to the note's
// own values, captured when it started, so a step can be recomputed from scratch rather than
// compounding on the previous one.
void Player::applyModulation(std::uint64_t frame) noexcept {
  const double seconds = static_cast<double>(frame) / static_cast<double>(sampleRate_);
  // The depth scale is a percentage so it can be changed while a song is playing. It is the one
  // inferred quantity in the player, and listening is the only way to settle it.
  const double scale = static_cast<double>(modulationScale()) / 100.0;
  for (std::size_t t = 0; t < modulation_.size(); ++t) {
    const Modulation& m = modulation_[t];
    if (!m.vibrato && !m.tremolo && m.pitchSlide == 0.0 && !m.panLfo && m.tuning == 0.0) continue;
    const std::size_t voiceIndex = voiceOfTrack_[t];
    if (voiceIndex >= chip::spu::kVoiceCount) continue;
    auto& voice = chip_.voices[voiceIndex];
    // Each modulator keeps its own rate, shape and start. They used to share ONE wave:
    // `isTremolo` was `tremolo && !vibrato`, so a track with both armed took the vibrato's shape, rate
    // and phase and used them for the tremolo as well - the two were locked together, not merely
    // sharing a number. 1043 of the 1114 modulation spans in the FF7 set never turn off, so this is
    // not a rare overlap.
    //
    // The delay is now per modulator too. There was one early `if (since < 0) continue`, which skipped
    // a whole TRACK while its vibrato was still delayed - including a tremolo or pan LFO that was
    // already running.
    //
    // AND THE DELAY IS COUNTED FROM THE TRACK'S LAST KEY-ON, not from the 0xB4's own frame. That is
    // the fix this round: the LFO's phase zero is `noteOn + delay`, so every new note restarts both
    // the delay and the waveform (which is what the user's reference recording shows - see Modulation
    // in player.h). While the track has not played a note since it was armed, `noteOnSeconds` is -1
    // and the start is pushed out of reach, so an armed-but-unplayed vibrato modulates NOTHING rather
    // than starting at time zero. A tie or a slur never reaches the key-on path, so it carries on.
    const double vibratoStart =
        m.noteOnSeconds < 0.0 ? kModulationNeverStarted : m.noteOnSeconds + m.vibratoDelaySeconds;
    const double tremoloStart =
        m.noteOnSeconds < 0.0 ? kModulationNeverStarted : m.noteOnSeconds + m.tremoloDelaySeconds;
    const double vibratoSince = seconds - vibratoStart;
    const double tremoloSince = seconds - tremoloStart;
    // The waveform is the driver's OWN table, not a sine. Each form is a sequence of amplitudes with a
    // loop point, and several of them - including shape 6, which 976 of the 1077 FF7 vibrato events
    // select - are RAMPS that play once and then repeat their loudest sub-cycle. See lfo_forms.h.
    //
    // The phase advances by `rate * loopLength` entries per second. RATE IS IN CYCLES PER SECOND.
    const auto lfoWave = [](const LfoForm* form, double rateHz, double elapsed) {
      if (form != nullptr && form->count > 3) {
        const double loopLength = static_cast<double>(form->count - 3 - form->loopStart);
        if (loopLength > 0.0) {
          const double phase = elapsed * rateHz * loopLength;
          const double bounded = phase < 4.0e9 ? phase : 4.0e9;  // a long note must not overflow
          return static_cast<double>(form->value(static_cast<std::uint32_t>(bounded))) / 32768.0;
        }
      }
      // An index this build does not carry. A sine is a better answer than silence, and the shape
      // indices that occur in the FF7 set are all carried.
      return std::sin(6.283185307179586 * rateHz * elapsed);
    };
    const double wave =
        vibratoSince >= 0.0 ? lfoWave(lfoForm(m.vibratoShape), m.vibratoRateHz, vibratoSince) : 0.0;
    double tremoloWave =
        tremoloSince >= 0.0 ? lfoWave(lfoForm(m.tremoloShape), m.tremoloRateHz, tremoloSince) : 0.0;
    if (m.tremoloShape == kSdspSoftwareLfoShape && tremoloSince >= 0.0) {
      // THE S-DSP DRIVER'S TRIANGLE for tremolo (the same phase/index law as the vibrato above: the
      // N-SPC driver's tremolo shares the oscillator). The AMPLITUDE law stays FF7's symmetric
      // `depth/128` until the S-DSP volume registers are measured - one ACT $EB site and eight SMW
      // $E5 sites exist, and the capture round measured the RATE only. That residual is named in the
      // N-SPC LFO audit's report, not hidden.
      const double phaseValue = std::fmod(tremoloSince * m.tremoloRateHz * 256.0, 256.0);
      const int phase = static_cast<int>(std::floor(phaseValue)) & 0xFF;
      int index = (phase << 2) & 0xFF;
      if ((phase & 0x40) != 0) index ^= 0xFF;
      const double magnitude = static_cast<double>(index) / 256.0;
      tremoloWave = (phase & 0x80) != 0 ? -magnitude : magnitude;
    }
    // The 0xA4 slide DISPLACES the note rather than modulating it, so it applies whether or not a
    // vibrato is armed - which is why this branch no longer tests `m.vibrato` alone. Combined into one
    // ratio so the two compose instead of one overwriting the other.
    const double slideRatio = m.pitchSlide != 0.0 ? std::pow(2.0, m.pitchSlide / 12.0) : 1.0;
    // 0xD8 tuning composes with the transpose: they are separate registers in the driver, so a track
    // with both gets both.
    const double tuningRatio = m.tuning != 0.0 ? std::pow(2.0, m.tuning / 12.0) : 1.0;
    // THE MODULATORS ARE THE TRACK'S; THE BASE EACH ONE BENDS IS THE VOICE'S OWN. A track with 0xF8
    // sounds TWO voices alternating notes, so a single shared base and an absolute register copy
    // cannot serve both: the old tail of this function copied the primary's absolute pitch onto the
    // alternate AND recomputed the primary's pitch from a base that the alternate's key-on had just
    // overwritten, which retuned whichever voice had not keyed last onto the note that had. On the
    // Prelude's harp arpeggio (0xF8 on tracks 11-13, 0xB4 vibrato armed) each note was heard twice
    // - the sequence's C-D-E-G came out as C-C-E-E. The ratio below is computed once per track, and
    // applied to each voice from that voice's own base.
    const bool pitchModActive =
        (m.vibrato && vibratoSince >= 0.0) || slideRatio != 1.0 || tuningRatio != 1.0;
    // DEPTH — the driver's own integer law, measured to the unit against the real FF7 driver
    // (docs/82 §1.3; depth 48/127/0xFF all match the traced PITCH registers exactly):
    //
    //   depth16 = ((d & 0x7F) * ((pitch*15) >> 8)) >> 7        (bit 7 clear)
    //   depth16 = ((d & 0x7F) * pitch)            >> 7        (bit 7 set: coarse range)
    //   offset  = (depth16 * v) >> 16   (arithmetic, floor)
    //   written = offset < 0 ? offset : offset * 2            (positive doubled)
    //
    // where pitch is the voice's base PITCH register and v the table value. Two consequences the
    // old centsRange model missed: the excursion is PITCH-RELATIVE (constant-ish in cents across
    // the keyboard, not a fixed cents range), and the waveform is ASYMMETRIC BY DESIGN - positive
    // offsets doubled, so the note sits ~a third of the swing sharp on average. The old model
    // rendered depth 10 as 10.17 cents at every pitch and centred the swing; the driver renders
    // +28/-15 register units at base 1362.
    double semitones = 0.0;
    if (m.vibrato && vibratoSince >= 0.0 && voiceBasePitch_[t] > 0) {
      const int raw = static_cast<int>(m.vibratoDepth);
      if (m.vibratoShape == kSdspSoftwareLfoShape) {
        // THE S-DSP DRIVER'S OWN VIBRATO (the N-SPC family), transcribed from the driver in the
        // snapshot and measured against Mesen (docs/82 section 3; scratch/nspc_audit2/vibrato):
        //   ticks  = ticks since this note's LFO started (rateHz*256 is driver ticks per second)
        //   phase  = (phaseZero + rate*ticks) mod 256, phaseZero = (fadeTicks & 1) << 7
        //   index  = (phase << 2) & 0xFF, inverted when phase bit 6 is set
        //   offset = (depthEffective * index) >> 8          driver PITCH-WORD units
        //   sign   = + while phase bit 7 is clear, - after it (a symmetric triangle in CENTS)
        //   depthEffective = k*floor(depth/fadeLen) while a fade is ramping (k < fadeLen), else the
        //                    set depth, with depth >= 0xF1 masked to its low nibble
        // ONE PITCH-WORD UNIT IS 1/256 OF A SEMITONE (the note word's high byte is the key on both
        // bases), so the excursion is constant in cents across octaves and symmetric about the note -
        // measured: depth 100 -> 75.6 cents p-p at base registers 1605/2406/4842 alike. FF7's depth
        // law is pitch-relative and doubles positive offsets, which is exactly what this replaces.
        const int depthOperand = raw & 0xFF;
        const int fadeTicks = m.vibratoFadeTicks;
        const double tickSeconds = m.vibratoTickSeconds > 0.0
            ? m.vibratoTickSeconds
            : 1.0 / static_cast<double>(sampleRate_);
        const int ticks = static_cast<int>(std::floor(std::max(vibratoSince, 0.0) / tickSeconds));
        int depthEffective = depthOperand;
        if (fadeTicks > 0) {
          const int step = depthOperand / fadeTicks;
          depthEffective = ticks >= fadeTicks ? depthOperand : ticks * step;
        }
        if (depthEffective >= 0xF1) depthEffective &= 0x0F;
        const int phaseZero = (fadeTicks & 1) << 7;
        const double phaseValue = std::fmod(
            static_cast<double>(phaseZero) + m.vibratoRateHz * 256.0 * std::max(vibratoSince, 0.0),
            256.0);
        const int phase = static_cast<int>(std::floor(phaseValue)) & 0xFF;
        int index = (phase << 2) & 0xFF;
        if ((phase & 0x40) != 0) index ^= 0xFF;
        int offsetWord = (depthEffective * index) >> 8;
        if ((phase & 0x80) != 0) offsetWord = -offsetWord;
        semitones = (static_cast<double>(offsetWord) / 256.0) * scale;
      } else {
      const double d = static_cast<double>(raw & 0x7F);
      const double baseReg = static_cast<double>(voiceBasePitch_[t]);
      const double factor = (raw & 0x80) != 0
          ? baseReg
          : static_cast<double>(static_cast<int>(baseReg * 15.0) >> 8);
      const double depth16 = std::floor(d * factor / 128.0);
      // THE FF5 DEPTH RAMP (docs/175 WP-D): the cartridge's vibrato GROWS into its swing over the
      // driver's three-cycle envelope, in the QUANTISED steps `$0d17` produces (1/4, 1/2, 3/4,
      // full — one step per LFO cycle) rather than as a straight line. Every other driver renders
      // 1.0 here — the ramp field stays 0 and the render is byte-identical to before.
      double ramp = 1.0;
      if (m.vibratoRampSeconds > 0.0) {
        // One step per LFO cycle: 1/4 during the first, 1/2 during the second, 3/4 during the
        // third, full from the fourth on. The oracle's swing reaches 1/4 at the delayed onset,
        // 1/2 one period later (0.19 s at 5.3 Hz), 3/4 the period after that, full after three.
        const double step = std::floor(std::clamp(vibratoSince / m.vibratoRampSeconds, 0.0, 1.0) * 3.0);
        ramp = std::clamp((step + 1.0) / 4.0, 0.0, 1.0);
      }
      const double v = wave * 32768.0;
      double offsetUnits = std::floor(depth16 * v / 65536.0);
      if (offsetUnits >= 0.0) offsetUnits *= 2.0;
      // The multiplicative application below multiplies baseReg by 2^(semitones/12); solving for
      // the register ratio the driver writes gives the exact semitone count.
      semitones = 12.0 * std::log2((baseReg + offsetUnits) / baseReg) * scale * ramp;
      }
    }
    // THE ZONE CROSSING (AkaoBank::noiseKeySplits): a slide moves the effective note, and when it
    // crosses into another zone the register must switch to that zone row's. Each zone is its own
    // recording at its own unity, so the switch is the ratio between the baked shift and the desired
    // zone's shift (both measured from the base row's unity); combined with the slide ratio it lands
    // the note on the register the desired zone's own unity computes.
    double zoneRatio = 1.0;
    if (noiseSplitOfTrack_[t] >= 0 && bank_ != nullptr &&
        static_cast<std::size_t>(noiseSplitOfTrack_[t]) < bank_->noiseKeySplits.size() &&
        t < lastNoteKeyOfTrack_.size() && m.pitchSlide != 0.0) {
      const AkaoBank::NoiseKeySplit& split =
          bank_->noiseKeySplits[static_cast<std::size_t>(noiseSplitOfTrack_[t])];
      const int effectiveNote =
          lastNoteKeyOfTrack_[t] + static_cast<int>(std::lround(m.pitchSlide + m.tuning));
      const int baseUnity =
          split.baseArticulation >= 0 &&
                  static_cast<std::size_t>(split.baseArticulation) < bank_->articulations.size()
              ? static_cast<int>(bank_->articulations[static_cast<std::size_t>(split.baseArticulation)].unityKey)
              : 0;
      const std::size_t desiredArt = bank_->noiseZoneArticulation(
          split, AkaoBank::noiseZoneForNote(split, effectiveNote));
      const int desiredShift =
          desiredArt < bank_->articulations.size()
              ? baseUnity - static_cast<int>(bank_->articulations[desiredArt].unityKey)
              : 0;
      zoneRatio = std::pow(2.0, (desiredShift - noiseZoneShiftOfTrack_[t]) / 12.0);
    }
    const double ratio = std::pow(2.0, semitones / 12.0) * slideRatio * tuningRatio * zoneRatio;
    // THE REGISTER WRITE, NOT A CLAMP, FOR AN S-DSP SONG. A native SNES song was written for the S-DSP's
    // 14-bit pitch register: the driver computes a wider value and the chip stores 14 bits, so an over-range
    // slide WRAPS on hardware. Clamping at the 16-bit maximum (the PSX model's old behaviour) pinned
    // `999 Voice of Lavos`' carrier at 65535 for the whole song - the user's "the choir sample ... is being
    // clamped" - and left the S-DSP pitch modulation nothing to swing around. The measured hardware trace
    // shows the carrier's register moving over ~4,500 cents, which only a wrapped register can do. Non-S-DSP
    // paths keep the clamp, byte-identically.
    const auto writePitch = [this](chip::spu::Voice& target, std::uint16_t base, double pitchRatio) {
      const double pitched = static_cast<double>(base) * pitchRatio;
      if (pitchRange_ == PitchRange::WrapSnes) {
        // THE 14-BIT REGISTER'S WRAP, in this model's pitch units. The S-DSP stores the driver's 16-bit pitch
        // position MASKED to 14 bits, so an over-range slide cycles on hardware instead of stopping. This
        // model's pitch unit is the register scaled by the sample's stored rate (`P = V * storedRate /
        // outputRate`), so the mask's modulus in these units is `0x4000 * storedRate/outputRate` -- which is
        // exactly `voice.stepLimit`, set at key-on by `applyVoiceStepLimit`. Using the raw 0x3FFF here was a
        // dimension error: it masks a 56000-Hz-stored row 1.27x too early, and with the driver's real target
        // (Lavos' 64,256) the ramp must wrap, not clamp. A missing limit keeps the old ceiling as a fallback.
        const double modulus = static_cast<double>(target.stepLimit);
        if (modulus > 1.0) {
          double wrapped = std::fmod(pitched, modulus);
          if (wrapped < 0.0) wrapped += modulus;
          if (wrapped < 1.0) wrapped = 1.0;
          target.pitch = static_cast<std::uint16_t>(std::clamp(wrapped, 1.0, 65535.0));
        } else {
          target.pitch = static_cast<std::uint16_t>(
              std::clamp(pitched, 1.0, static_cast<double>(0x3FFF)));
        }
      } else if (pitchRange_ == PitchRange::WrapPsx) {
        // Square PSX drivers (FF7/FF8/FF9/CC/PE/FFT/XG) mask VxPitch with `andi ..., 0x3FFF` before
        // storing it to the SPU. Convert the 0x4000 native modulus into this model's output-rate pitch units.
        const double rateScale =
            sampleRate_ > 0
                ? static_cast<double>(chip::spu::kSpuNativeRate) / static_cast<double>(sampleRate_)
                : 1.0;
        const double modulus = static_cast<double>(chip::spu::kPitchMax) * rateScale;
        if (modulus > 1.0) {
          double wrapped = std::fmod(pitched, modulus);
          if (wrapped < 0.0) wrapped += modulus;
          if (wrapped < 1.0) wrapped = 1.0;
          target.pitch = static_cast<std::uint16_t>(std::clamp(wrapped, 1.0, 65535.0));
        } else {
          target.pitch = static_cast<std::uint16_t>(
              std::clamp(pitched, 1.0, static_cast<double>(0x3FFF)));
        }
      } else {
        target.pitch = static_cast<std::uint16_t>(std::clamp(pitched, 1.0, 65535.0));
      }
    };
    if (pitchModActive && voiceBasePitch_[t] > 0) {
      writePitch(voice, voiceBasePitch_[t], ratio);
    }
    // Tremolo depth modulates volume symmetrically around base volume, as proven by driver
    // routine 0x8002EDE4 and measured in SPU volume registers (0x1F801C00/02). The swing is
    // computed once per track and applied per voice below, for the same reason the pitch ratio is.
    const double tremoloSwing =
        m.tremolo && tremoloSince >= 0.0
            ? (static_cast<double>(static_cast<int>(m.tremoloDepth) & 0x7F) / 128.0) * scale *
                  tremoloWave
            : 0.0;
    if (m.tremolo && tremoloSince >= 0.0) {
      voice.volumeLeft.level = static_cast<std::int32_t>(
          std::clamp(static_cast<double>(voiceBaseLeft_[t]) * (1.0 + tremoloSwing), 0.0,
                     static_cast<double>(kVolumeUnity)));
      voice.volumeRight.level = static_cast<std::int32_t>(
          std::clamp(static_cast<double>(voiceBaseRight_[t]) * (1.0 + tremoloSwing), 0.0,
                     static_cast<double>(kVolumeUnity)));
    }
    // A pan LFO is a BALANCE modulation, so it scales the two sides in OPPOSITE directions. It is
    // applied as a ratio on the note's own per-side volumes rather than by rewriting an absolute pan,
    // which keeps it working around whatever pan the track set.
    //
    // Its own rate, shape and start are used, not the vibrato's: sharing them is a pre-existing
    // defect in this struct and a third modulator should not inherit it.
    //
    // The depth is divided by 128 (driver's power-of-two arithmetic). Like the tremolo swing, the
    // pan swing is computed once per track and applied per voice.
    double panSwing = 0.0;
    const bool panModActive = m.panLfo && m.panDepth > 0.0 &&
                              (seconds - m.panStartSeconds) >= 0.0;
    if (m.panLfo && m.panDepth > 0.0) {
      const double panSince = seconds - m.panStartSeconds;
      if (panSince >= 0.0) {
        double panWave = 0.0;
        const LfoForm* panForm = lfoForm(m.panShape);
        if (panForm != nullptr && panForm->count > 3) {
          const double loopLength = static_cast<double>(panForm->count - 3 - panForm->loopStart);
          if (loopLength > 0.0) {
            const double phase = panSince * m.panRateHz * loopLength;
            const double bounded = phase < 4.0e9 ? phase : 4.0e9;
            panWave = static_cast<double>(panForm->value(static_cast<std::uint32_t>(bounded))) / 32768.0;
          }
        } else {
          panWave = std::sin(6.283185307179586 * m.panRateHz * panSince);
        }
        const double panFade =
            m.panFadeSeconds > 0.0 ? std::clamp(panSince / m.panFadeSeconds, 0.0, 1.0) : 1.0;
        panSwing = (m.panDepth / 128.0) * panWave * panFade * scale;
      }
    }
    if (panModActive) {
      const double leftScale = std::clamp(1.0 - panSwing, 0.0, 1.0);
      const double rightScale = std::clamp(1.0 + panSwing, 0.0, 1.0);
      voice.volumeLeft.level = static_cast<std::int32_t>(
          std::clamp(static_cast<double>(voiceBaseLeft_[t]) * leftScale, 0.0,
                     static_cast<double>(kVolumeUnity)));
      voice.volumeRight.level = static_cast<std::int32_t>(
          std::clamp(static_cast<double>(voiceBaseRight_[t]) * rightScale, 0.0,
                     static_cast<double>(kVolumeUnity)));
    }
    // AND THE ALTERNATE VOICE, modulated from ITS OWN base exactly as the primary is from its.
    // There is deliberately NO copy of the primary's absolute registers here any more: with 0xF8
    // the two voices carry different notes, so an absolute copy is a retune onto the wrong note,
    // not a modulation - it is what turned the Prelude's arpeggio into C-C-E-E. (The LFO phase is
    // still per TRACK - one shared state, restarted at the last key-on of either voice. That is
    // the same per-track approximation the overlay layer's modulation gap records; settling it per
    // voice needs a per-voice Modulation, which is a different change than this one.)
    const std::uint8_t alt = alternateVoiceOfTrack_[t];
    if (alt != kNoAlternateVoice && alt < chip::spu::kVoiceCount) {
      auto& altVoice = chip_.voices[alt];
      if (pitchModActive && altVoiceBasePitch_[t] > 0) {
        writePitch(altVoice, altVoiceBasePitch_[t], ratio);
      }
      if (m.tremolo && tremoloSince >= 0.0) {
        altVoice.volumeLeft.level = static_cast<std::int32_t>(
            std::clamp(static_cast<double>(altVoiceBaseLeft_[t]) * (1.0 + tremoloSwing), 0.0,
                       static_cast<double>(kVolumeUnity)));
        altVoice.volumeRight.level = static_cast<std::int32_t>(
            std::clamp(static_cast<double>(altVoiceBaseRight_[t]) * (1.0 + tremoloSwing), 0.0,
                       static_cast<double>(kVolumeUnity)));
      }
      if (panModActive) {
        const double leftScale = std::clamp(1.0 - panSwing, 0.0, 1.0);
        const double rightScale = std::clamp(1.0 + panSwing, 0.0, 1.0);
        altVoice.volumeLeft.level = static_cast<std::int32_t>(
            std::clamp(static_cast<double>(altVoiceBaseLeft_[t]) * leftScale, 0.0,
                       static_cast<double>(kVolumeUnity)));
        altVoice.volumeRight.level = static_cast<std::int32_t>(
            std::clamp(static_cast<double>(altVoiceBaseRight_[t]) * rightScale, 0.0,
                       static_cast<double>(kVolumeUnity)));
      }
    }
  }
}

// THE PWM DUTY LFO, WRITTEN INTO SOUND RAM. The law is the MEASURED one and lives on the bank's PwmPulse:
// a triangle, one step per emulated frame, period 19.716 frames (3.048 Hz), duty 33/64..63/64. It was
// re-derived 2026-10-20 from a dense per-frame Mesen trace of "313 World Revolution" (15,116 polls over 3,753
// frames): the driver rewrites the resident payload EVERY frame, and the old 1.15 Hz sine was an alias of
// that staircase through a ~13-frame poll (see AkaoBank::PwmPulse). The bank precomputed the driver's 31
// duty frames; this picks the one nearest the law's duty and copies the four loop blocks (the attack block
// stays silent). Writing only the loop means the voice keeps its phase, pitch and envelope: the sample's
// start block is unchanged, so nothing retriggers.
void Player::applyPwmFrame(std::uint64_t elapsedFrames) noexcept {
  if (!pwmPulse_.has_value() || pwmPulse_->frames.empty()) return;
  const AkaoBank::PwmPulse& pwm = *pwmPulse_;
  const std::vector<std::vector<std::uint8_t>>& frames = pwm.frames;
  const double seconds = static_cast<double>(elapsedFrames) / static_cast<double>(sampleRate_);
  const double duty = pwm.dutyAt(seconds);
  const double span = pwm.dutyMax - pwm.dutyMin;
  const double normalised = span > 0.0 ? (std::clamp(duty, pwm.dutyMin, pwm.dutyMax) - pwm.dutyMin) / span
                                       : 0.0;
  const std::size_t index = static_cast<std::size_t>(
      std::llround(normalised * static_cast<double>(frames.size() - 1)));
  const std::vector<std::uint8_t>& frame = frames[std::min(index, frames.size() - 1)];
  const std::size_t loopBytes = frame.size() > pwm.attackBytes ? frame.size() - pwm.attackBytes : 0;
  if (loopBytes == 0) return;
  chip_.ram.writeBlock(pwm.loopAddress / 16u, frame.data() + pwm.attackBytes, loopBytes);
}

// THE STREAMED-SAMPLE ANIMATOR, the second case of the same idea (see AkaoBank::StreamedSample and docs/94
// section 6D4). Each entry is one articulation the driver was MEASURED rewriting: the bank carries the
// successive payloads as PSX-ADPCM runs and the measured update rate; this copies the run the current
// moment selects into SPU RAM at the row's loop address. Only the loop bytes are rewritten, so the attack
// block, the pitch, the envelope, the pan and the voice's phase are untouched -- nothing retriggers, exactly
// as for the pulse. Frames are written in CAPTURE order and repeat: the capture is a finite window of a
// driver's data, not a generator, so the Player reproduces the measured sequence's character, which is the
// honest approximation and is stated in 6D4 rather than presented as the exact hardware stream.
void Player::applyStreamedSampleFrame(std::uint64_t elapsedFrames) noexcept {
  if (streamedSamples_.empty()) return;
  const double seconds = static_cast<double>(elapsedFrames) / static_cast<double>(sampleRate_);
  for (const AkaoBank::StreamedSample& sample : streamedSamples_) {
    if (sample.frames.empty()) continue;
    const std::size_t index = sample.frameIndexAt(seconds);
    const std::vector<std::uint8_t>& frame = sample.frames[std::min(index, sample.frames.size() - 1)];
    if (frame.empty()) continue;
    chip_.ram.writeBlock(sample.loopAddress / 16u, frame.data(), frame.size());
  }
}


std::size_t Player::resolveProgram(std::int32_t program) const noexcept {
  // CORE-17: a direct articulation is a caller-supplied index into the bank (or the six-entry preview
  // table when there is no bank). It is validated here rather than trusted: the only current caller
  // bounds it first, but a second caller would otherwise index out of range, and a future bank with
  // more than 256 articulations also silently wraps the uint8 field it is stored in.
  if (directArticulation_.has_value()) {
    const std::size_t direct = *directArticulation_;
    const std::size_t limit =
        (bank_ && !bank_->empty()) ? bank_->articulationCount() : static_cast<std::size_t>(6);
    if (direct < limit) return direct;
  }
  const std::size_t p = static_cast<std::size_t>(program < 0 ? 0 : program);
  if (!bank_ || bank_->empty()) return p % 6;
  // ONE DERIVATION, IN THE BANK. `articulationForProgram` handles the One-Winged Angel choir override
  // (id 82, programs 53..58 -> articulations 93..98), `programMap` when present, and `program % count`.
  return bank_->articulationForProgram(program, isOwa_ ? 82 : 0);
}

std::size_t Player::resolveNoiseZoneForNote(std::size_t track, std::size_t artIndex, int key) noexcept {
  if (!bank_ || bank_->empty() || bank_->noiseKeySplits.empty()) {
    if (track < noiseSplitOfTrack_.size()) noiseSplitOfTrack_[track] = -1;
    return artIndex;
  }
  const int splitIndex = bank_->noiseSplitIndexForArticulation(artIndex);
  if (splitIndex < 0) {
    if (track < noiseSplitOfTrack_.size()) noiseSplitOfTrack_[track] = -1;
    return artIndex;
  }
  const AkaoBank::NoiseKeySplit& split =
      bank_->noiseKeySplits[static_cast<std::size_t>(splitIndex)];
  const int zone = AkaoBank::noiseZoneForNote(split, key);
  const std::size_t zoneArt = bank_->noiseZoneArticulation(split, zone);
  if (track < noiseSplitOfTrack_.size()) {
    noiseSplitOfTrack_[track] = splitIndex;
    // THE SHIFT THE BAKED BASE CARRIES: the difference between the base row's unity and the zone
    // row's (the zone samples are recorded at their own pitches, so the shift is whatever the pitch
    // law put on the row, not a fixed interval). applyModulation reads it back when a slide moves
    // the effective note into another zone.
    const int baseUnity =
        split.baseArticulation >= 0 &&
                static_cast<std::size_t>(split.baseArticulation) < bank_->articulations.size()
            ? static_cast<int>(bank_->articulations[static_cast<std::size_t>(split.baseArticulation)].unityKey)
            : 0;
    const int zoneUnity = zoneArt < bank_->articulations.size()
                              ? static_cast<int>(bank_->articulations[zoneArt].unityKey)
                              : baseUnity;
    noiseZoneShiftOfTrack_[track] = baseUnity - zoneUnity;
  }
  return zoneArt < bank_->articulations.size() ? zoneArt : artIndex;
}

// ---- THE OVERLAY LAYER (0xF4): allocation, and the balance gain --------------------------------------

bool Player::voiceIsFree(std::size_t voice) const noexcept {
  // A VOICE THE OUTPUT TARGET DOES NOT HAVE IS NEVER FREE. This is the one gate that keeps the 0xF4
  // overlay layer out of the PlayStation engine's voices 8..23 when the session's target is an S-DSP
  // (user's 2026-10-18 report: playback voices above 8 for FF4/FF5/FF6-targeted songs).
  if (voice >= hardwareVoiceCeiling_) return false;
  // A PRIMARY ONLY OCCUPIES ITS VOICE ONCE IT HAS BEEN CLAIMED - see the header. Counting every track's
  // static index here is what put the layers at 15..19 instead of the measured 5..9.
  for (std::size_t i = 0; i < voiceOfTrack_.size() && i < primaryAssigned_.size(); ++i) {
    if (primaryAssigned_[i] && static_cast<std::size_t>(voiceOfTrack_[i]) == voice) return false;
  }
  for (const std::uint8_t v : overlayVoiceOfTrack_) {
    if (v != kNoOverlayVoice && static_cast<std::size_t>(v) == voice) return false;
  }
  for (const std::uint8_t v : alternateVoiceOfTrack_) {
    if (v != kNoAlternateVoice && static_cast<std::size_t>(v) == voice) return false;
  }
  // IN DYNAMIC MODE a voice is free exactly when the allocator holds nothing on it AND its live envelope
  // is 0 - the same rule the allocator itself uses. The layer is a second voice on the SAME 24, so it must
  // not take a granted voice, nor a release tail that has been detached from its track but is still
  // sounding: that tail is the one the stagger exists to let ring.
  if (dynamicAllocation()) {
    if (voice >= chip::spu::kVoiceCount) return false;
    if (voiceTrack_[voice].load(std::memory_order_relaxed) != 0xFF) return false;
    if (((dynamicHeld_ >> voice) & 1u) != 0u) return false;
    if (chip_.voices[voice].envelope.level != 0) return false;
  }
  return true;
}

// ---- THE DYNAMIC (LOWEST-PRIORITY) ALLOCATOR (docs/83 §3) -------------------------------------------
//
// The rule is docs/78 §78.2.3-78.2.5 and docs/82 §82.2.3-82.2.5, measured instruction by instruction:
//
//   1. a note that starts while its track still holds a sounding voice keys that voice off first, and is
//      given a DIFFERENT voice; the released voice stays occupied until its live envelope reaches 0;
//   2. else the lowest-numbered free voice in the scan range (free == live envelope level 0);
//   3. else steal the voice with the strictly smallest signed priority < 0x7FFF, lowest index on ties --
//      the priority IS the live envelope level, read here at the instant of the decision;
//   4. else drop the note, count it, and key nothing.
//
// A stolen voice is detached from its track and hard-cut (no KOFF): the note-on path reprograms every
// register from the new track's cached state and keys it on, so the victim's sample position and envelope
// are replaced rather than released -- which is the measured "hard cut/inherit, not a release".
bool Player::allocateDynamicVoice(std::size_t track) noexcept {
  // 1. THE FLUSH. The previous voice is released, NOT reused, and NOT detached from the hardware: it
  //    keeps its registers and runs its own ADSR release while no track points at it. Only the
  //    ownership is cleared, so the voice is a tail the allocator may later find free (level 0) or steal
  //    (quietest level). This is what staggers the channel assignment across notes.
  //
  //    THE FLUSH IS SKIPPED IN POLYPHONIC MODE (FFX / SQUARE-PS2). A piano chord is several notes on
  //    one track: each NoteOn must get a FRESH voice that rings alongside the others, not key-off the
  //    previous one. The previous voice keeps its ownership (voiceTrack_ still names this track) and
  //    its place in activeNotesOfTrack_, so the next NoteOff can release it by key. voiceOfTrack_[track]
  //    is still overwritten at the end of this function with the NEW grant — that slot is "the voice
  //    control cues address", and the full list is activeNotesOfTrack_.
  const std::size_t previous = voiceOfTrack_[track];
  if (previous < chip::spu::kVoiceCount && !polyphonicTracks_) {
    auto& tail = chip_.voices[previous];
    if (tail.envelope.phase != chip::spu::Phase::Off &&
        tail.envelope.phase != chip::spu::Phase::Release) {
      tail.keyOff();
    }
    if (voiceTrack_[previous].load(std::memory_order_relaxed) == track) {
      voiceTrack_[previous].store(0xFF, std::memory_order_relaxed);
    }
    voiceOfTrack_[track] = 0xFF;
  }
  // THE SCAN RANGE. FF9's cursor is the only thing that makes this start anywhere but 0: a track the
  // sequence marked with FE 1D may use the reserved block (scan from 0), every other track starts at the
  // FE 10 cursor and can neither allocate from nor steal the reserved block below it (docs/82 §82.2.8).
  const std::size_t start = dynamicScanStart(track);
  std::size_t chosen = chip::spu::kVoiceCount;
  // ---- THE PMON PAIRING RULE, dynamic path (docs/94 section 8) ------------------------------------
  //
  // The S-DSP's PMON bit v means "voice v is pitch-modulated by voice v-1": the modulator is always the
  // voice BELOW the carrier. CT uses that law literally (measured on `999 Voice of Lavos`: masks
  // 42 -> 10 -> 2 -> 0 as its three pairs release, i.e. pairs (1<-0), (3<-2), (5<-4), and voice 0 runs in
  // NON mode as a noise modulator), and the model carries it as `0xC6 PitchModOn` on the CARRIER track.
  // A OneToOne session seeds track t -> voice t, so a source ordered modulator, carrier keeps the hardware
  // pairing for free -- but a LOWEST-PRIORITY session hands out whichever voice is free, which can put a
  // carrier on an even voice and modulate it by an unrelated track. That is not a cosmetic difference: the
  // chip would apply a modulation the cartridge never asked for. So a carrier track is only granted an
  // ODD voice, where voice-1 is the seat the driver's own ordering gives the modulator; if every odd
  // voice is busy the note drops (counted by the existing drop path) rather than producing wrong sound.
  const bool carrierTrack = track < pitchModOfTrack_.size() && pitchModOfTrack_[track];
  for (std::size_t v = start; v < hardwareVoiceCeiling_; ++v) {
    if (carrierTrack && (v & 1u) == 0u) continue;  // PMON modulates the voice BELOW the carrier
    if (voiceIsSecondary(v)) continue;
    if (((dynamicHeld_ >> v) & 1u) != 0u) continue;  // the driver's 0x7FFF stamp for this pass
    if (chip_.voices[v].envelope.level == 0) {
      chosen = v;
      break;
    }
  }
  // 2. THE STEAL. `best` starts at 0x7FFF and only a STRICTLY smaller value replaces it, so a voice whose
  //    envelope is at full scale is unstealable -- exactly the measured `slt` comparison -- and an exact
  //    tie keeps the first (lowest-index) voice found. The priority is the live envelope level read here,
  //    not a copy: the audio path has just advanced it.
  bool stolen = false;
  if (chosen >= chip::spu::kVoiceCount) {
    std::int32_t best = 0x7FFF;
    for (std::size_t v = start; v < hardwareVoiceCeiling_; ++v) {
      if (carrierTrack && (v & 1u) == 0u) continue;  // the same pairing rule on the steal path
      if (voiceIsSecondary(v)) continue;
      if (((dynamicHeld_ >> v) & 1u) != 0u) continue;
      const std::int32_t priority = chip_.voices[v].envelope.level;
      if (priority < best) {
        best = priority;
        chosen = v;
      }
    }
    stolen = chosen < chip::spu::kVoiceCount;
  }
  // 3. THE DROP. Every voice in the scan range is at full scale or was granted this pass: the measured
  //    drivers set the "no voice" player flag and keep the track sounding nothing new. Counted, because
  //    this is audible loss and the VU strip shows the number (docs/83 §4).
  if (chosen >= chip::spu::kVoiceCount) {
    ++dynamicDrops_;
    return false;
  }
  // THE VICTIM'S DETACH, BEFORE THE GRANT: it stops being any track's voice, and the registers a track
  // mask had put on it (NON/PMON) go with it -- the hard cut. No key-off here, deliberately. The detach
  // runs for a FREE voice too: the only way a "free" voice (ENVX 0) can still have an owner is the
  // slow-attack case, where the ageing pass would have detached it as well.
  detachDynamicVoice(chosen);
  // A steal is counted when the voice was taken from the STOLEN path, whether or not it still had an owner
  // at that instant: most measured victims are ownerless release tails (docs/78 §78.3.3, docs/82 §82.3.3),
  // and a counter that only saw detached-note victims would miss them.
  if (stolen) ++voiceSteals_[chosen];
  voiceOfTrack_[track] = static_cast<std::uint8_t>(chosen);
  voiceTrack_[chosen].store(static_cast<std::uint8_t>(track), std::memory_order_relaxed);
  dynamicHeld_ |= std::uint64_t{1} << chosen;
  return true;
}

void Player::detachDynamicVoice(std::size_t voice) noexcept {
  if (voice >= chip::spu::kVoiceCount) return;
  const std::uint8_t owner = voiceTrack_[voice].load(std::memory_order_relaxed);
  if (owner != 0xFF && owner < voiceOfTrack_.size() && voiceOfTrack_[owner] == voice) {
    voiceOfTrack_[owner] = 0xFF;
  }
  // POLYPHONIC MODE: a stolen or aged-off voice must leave the owner's
  // active-note list too, or a later NoteOff for that key would key-off a
  // voice now ringing someone else's note.
  if (owner != 0xFF && polyphonicTracks_ && owner < activeNotesOfTrack_.size()) {
    auto& notes = activeNotesOfTrack_[owner];
    for (std::size_t i = notes.size(); i-- > 0;) {
      if (notes[i].voice == voice) notes.erase(notes.begin() + static_cast<long>(i));
    }
  }
  voiceTrack_[voice].store(0xFF, std::memory_order_relaxed);
  // The register masks are per TRACK and are expanded onto whichever voice the track holds, so a voice
  // that stops serving a track loses the previous owner's bits. Without this a stolen voice would keep
  // playing noise (0xC4 NON) for the thief.
  const std::uint64_t bit = std::uint64_t{1} << voice;
  if ((noiseMask_ & bit) != 0) {
    noiseMask_ &= ~bit;
    chip_.setNoiseMask(noiseMask_);
  }
  if ((pitchModMask_ & bit) != 0) {
    pitchModMask_ &= ~bit;
    chip_.setPitchModulationMask(pitchModMask_);
  }
}

void Player::resetDynamicVoiceState(bool resetCounters) noexcept {
  for (std::size_t t = 0; t < voiceOfTrack_.size(); ++t) voiceOfTrack_[t] = 0xFF;
  for (auto& published : voiceTrack_) published.store(0xFF, std::memory_order_relaxed);
  dynamicHeld_ = 0;
  reservedVoiceStart_ = 0;
  reservedVoicePermission_ = 0;
  for (auto& notes : activeNotesOfTrack_) notes.clear();
  velocityOfVoice_.fill(127);  // rewound voices carry no note's velocity any more
  if (resetCounters) {
    for (auto& steals : voiceSteals_) steals.store(0, std::memory_order_relaxed);
    dynamicDrops_.store(0, std::memory_order_relaxed);
  }
}

bool Player::voiceIsSecondary(std::size_t voice) const noexcept {
  for (const std::uint8_t layer : overlayVoiceOfTrack_) {
    if (layer != kNoOverlayVoice && static_cast<std::size_t>(layer) == voice) return true;
  }
  for (const std::uint8_t alt : alternateVoiceOfTrack_) {
    if (alt != kNoAlternateVoice && static_cast<std::size_t>(alt) == voice) return true;
  }
  return false;
}

std::size_t Player::dynamicScanStart(std::size_t track) const noexcept {
  if (!reservedVoiceCursor_) return 0;
  if (track < 32 && ((reservedVoicePermission_ >> track) & 1u) != 0u) return 0;
  return std::min<std::size_t>(reservedVoiceStart_, chip::spu::kVoiceCount);
}

void Player::applyDynamicVoiceMasks(std::size_t track, std::size_t voice) noexcept {
  if (track >= noiseOfTrack_.size() || voice >= chip::spu::kVoiceCount) return;
  const std::uint64_t bit = std::uint64_t{1} << voice;
  const std::uint64_t wantedNoise = noiseOfTrack_[track] ? (noiseMask_ | bit) : (noiseMask_ & ~bit);
  if (wantedNoise != noiseMask_) {
    noiseMask_ = wantedNoise;
    chip_.setNoiseMask(noiseMask_);
  }
  const std::uint64_t wantedPitchMod =
      pitchModOfTrack_[track] ? (pitchModMask_ | bit) : (pitchModMask_ & ~bit);
  if (wantedPitchMod != pitchModMask_) {
    pitchModMask_ = wantedPitchMod;
    chip_.setPitchModulationMask(pitchModMask_);
  }
}

void Player::overlayGains(std::size_t track, std::int32_t* primary, std::int32_t* secondary) const noexcept {
  // THE DIVISOR IS 127, NOT 256, AND IT IS THE ONE JUDGEMENT CALL IN THIS FEATURE.
  //
  // VGMTrans states the arithmetic as `primary_percent = (127 - balance) * 100 / 256` and
  // `secondary_percent = balance * 100 / 256` (docs/21 section 3). Its RATIO is used here; its DIVISOR is
  // not. `127 - balance` and `balance` already sum to 127, so dividing the pair by 127 makes the two
  // layers sum to the track's own gain - while dividing by 256 makes them sum to 49.6% of it.
  //
  // The 256 is a percentage conversion inside a MIDI exporter (a byte-scale constant there, not a
  // statement about an SPU voice's volume register). Taken literally it would HALVE Anxious Heart's string
  // section the moment this feature turned on - an audible regression on the one song it applies to. A
  // balance trades one layer against the other; it should not change the part's loudness.
  //
  // Recorded rather than buried because it is the only inferred quantity in the feature, and it is one
  // constant to change if the literal VGMTrans reading sounds right by ear.
  constexpr double kBalanceScale = 127.0;
  const std::int32_t gain = std::clamp(gainOfTrack_[track], 0, kVolumeUnity);
  const std::int32_t balance = std::clamp(overlayBalanceOfTrack_[track], 0, 127);
  // THE SENSE IS INVERTED AGAINST VGMTrans, AND THAT IS MEASURED, NOT PREFERRED.
  //
  // VGMTrans states `primary_percent = (127 - balance) * 100 / 256`, so a LOW balance favours the
  // primary. The hardware does the opposite. Read from PSF-SPU-Player's raw register trace
  // (tools/spu_volume_trace.py, 720 per-voice snapshots over 12 s), the primary:layer volume RATIO -
  // which is the balance itself, since both layers scale by the same track gain - runs 0.34 to 2.76
  // across the opening 8 s. The song sends `F6 32` at tick 0 and fades to 96 over 180 ticks, and those
  // two operands land on the two measured extremes:
  //
  //   balance 32 -> measured ratio 0.35 at t=0.25 s   (LAYER loudest)
  //   balance 96 -> measured ratio 2.76 at t=4.00 s   (PRIMARY loudest)
  //
  // Under VGMTrans's sense, balance 32 predicts 2.97 - the ratio the hardware shows at its OTHER end.
  // So the balance weights the PRIMARY directly. It fits both points to two decimal places, and it is
  // the reason this feature sounded wrong while every other measurement of it was correct: the two
  // layers were crossfading on exactly the right clock, in exactly the wrong direction.
  *primary = static_cast<std::int32_t>(static_cast<double>(gain) *
                                      (static_cast<double>(balance) / kBalanceScale));
  *secondary = static_cast<std::int32_t>(static_cast<double>(gain) *
                                         (static_cast<double>(127 - balance) / kBalanceScale));
}

void Player::applyOverlayBalance(std::size_t track) noexcept {
  const std::uint8_t layer = overlayVoiceOfTrack_[track];
  if (layer == kNoOverlayVoice || layer >= chip::spu::kVoiceCount) return;
  std::int32_t primaryGain = 0;
  std::int32_t secondaryGain = 0;
  overlayGains(track, &primaryGain, &secondaryGain);
  const std::int32_t pan = panOfTrack_[track];
  const double leftGain = pan <= 64 ? 1.0 : static_cast<double>(127 - pan) / 63.0;
  const double rightGain = pan >= 64 ? 1.0 : static_cast<double>(pan) / 64.0;
  const auto side = [&](std::int32_t g, double s) {
    return std::clamp(static_cast<std::int32_t>(static_cast<double>(g) * s), 0, kVolumeUnity);
  };
  const std::size_t primaryIndex = voiceOfTrack_[track];
  if (primaryIndex < chip::spu::kVoiceCount) {
    auto& sounding = chip_.voices[primaryIndex];
    sounding.volumeLeft.level = side(primaryGain, leftGain);
    sounding.volumeRight.level = side(primaryGain, rightGain);
    // The modulation base follows the SOUNDING voice, exactly as the Volume cue does, or a tremolo would
    // modulate from the level the note started at instead of the faded one.
    voiceBaseLeft_[track] = sounding.volumeLeft.level;
    voiceBaseRight_[track] = sounding.volumeRight.level;
  }
  auto& layerVoice = chip_.voices[layer];
  layerVoice.volumeLeft.level = side(secondaryGain, leftGain);
  layerVoice.volumeRight.level = side(secondaryGain, rightGain);
}

// THE PER-TRACK ECHO SEND, ON EVERY VOICE THE TRACK OWNS. `0xC2`/`0xC3` name a track; the chip's EON
// register names voices. This is the one place that translation happens, so the live cue, the seek /
// loop state replay and the note-on all put the same bit on the same voices.
//
// ALL THREE VOICES, not just the primary: a track can alternate its notes between two voices (0xF8) and
// can key a second layer (0xF4), and the reverb send belongs to the TRACK - the driver's EON bit is set
// per channel, whichever SPU voice that channel's note happens to occupy. Setting only
// `voiceOfTrack_[track]` would leave a layer wet when its track had asked to be dry.
bool Player::trackFeedsCarrier(std::size_t track) const noexcept {
  if (track >= voiceOfTrack_.size()) return false;
  if (track < pmonSourceOfTrack_.size() && pmonSourceOfTrack_[track]) return true;
  const std::size_t voice = voiceOfTrack_[track];
  if (voice >= chip::spu::kVoiceCount) return false;
  for (std::size_t carrier = 0; carrier < pitchModOfTrack_.size(); ++carrier) {
    if (!pitchModOfTrack_[carrier]) continue;
    if (carrier == track) continue;
    if (carrier < voiceOfTrack_.size() && voiceOfTrack_[carrier] == voice + 1) return true;
  }
  return false;
}

void Player::silenceTrackLevels(std::size_t track) noexcept {
  if (track >= voiceOfTrack_.size()) return;
  const std::size_t primary = voiceOfTrack_[track];
  if (primary < chip::spu::kVoiceCount) {
    chip_.voices[primary].volumeLeft.level = 0;
    chip_.voices[primary].volumeRight.level = 0;
  }
  if (track < voiceBaseLeft_.size()) {
    voiceBaseLeft_[track] = 0;
    voiceBaseRight_[track] = 0;
  }
  const std::uint8_t alternate = alternateVoiceOfTrack_[track];
  if (alternate != kNoAlternateVoice && alternate < chip::spu::kVoiceCount) {
    chip_.voices[alternate].volumeLeft.level = 0;
    chip_.voices[alternate].volumeRight.level = 0;
    altVoiceBaseLeft_[track] = 0;
    altVoiceBaseRight_[track] = 0;
  }
  const std::uint8_t layer = overlayVoiceOfTrack_[track];
  if (layer != kNoOverlayVoice && layer < chip::spu::kVoiceCount) {
    chip_.voices[layer].volumeLeft.level = 0;
    chip_.voices[layer].volumeRight.level = 0;
  }
}

void Player::restoreTrackLevels(std::size_t track) noexcept {
  if (track >= voiceOfTrack_.size()) return;
  // The same arithmetic the Pan cue and the note-on path use, so unmuting restores exactly what the song's
  // own volume, expression and pan ask for -- not the level the note happened to start at.
  const std::int32_t pan = panOfTrack_[track];
  const double leftGain = pan <= 64 ? 1.0 : static_cast<double>(127 - pan) / 63.0;
  const double rightGain = pan >= 64 ? 1.0 : static_cast<double>(pan) / 64.0;
  std::int32_t gain = gainOfTrack_[track];
  if (const int mixerGain = trackGain(static_cast<int>(track)); mixerGain >= 0) gain = mixerGain;
  const auto side = [gain](double scale) {
    return std::clamp(static_cast<std::int32_t>(static_cast<double>(gain) * scale), 0, kVolumeUnity);
  };
  const std::size_t primary = voiceOfTrack_[track];
  if (primary < chip::spu::kVoiceCount) {
    chip_.voices[primary].volumeLeft.level = side(leftGain);
    chip_.voices[primary].volumeRight.level = side(rightGain);
    voiceBaseLeft_[track] = chip_.voices[primary].volumeLeft.level;
    voiceBaseRight_[track] = chip_.voices[primary].volumeRight.level;
  }
  const std::uint8_t alternate = alternateVoiceOfTrack_[track];
  if (alternate != kNoAlternateVoice && alternate < chip::spu::kVoiceCount) {
    chip_.voices[alternate].volumeLeft.level = side(leftGain);
    chip_.voices[alternate].volumeRight.level = side(rightGain);
    altVoiceBaseLeft_[track] = chip_.voices[alternate].volumeLeft.level;
    altVoiceBaseRight_[track] = chip_.voices[alternate].volumeRight.level;
  }
  if (overlayVoiceOfTrack_[track] != kNoOverlayVoice) applyOverlayBalance(track);
}

void Player::applyTrackReverbSend(std::size_t track) noexcept {
  if (track >= reverbOnOfTrack_.size()) return;
  const bool on = reverbOnOfTrack_[track];
  const std::size_t primary = track < voiceOfTrack_.size() ? voiceOfTrack_[track] : 0xFF;
  if (primary < chip_.voices.size()) chip_.voices[primary].reverbSend = on;
  if (track < alternateVoiceOfTrack_.size()) {
    const std::uint8_t alt = alternateVoiceOfTrack_[track];
    if (alt != kNoAlternateVoice && alt < chip::spu::kVoiceCount) chip_.voices[alt].reverbSend = on;
  }
  if (track < overlayVoiceOfTrack_.size()) {
    const std::uint8_t layer = overlayVoiceOfTrack_[track];
    if (layer != kNoOverlayVoice && layer < chip::spu::kVoiceCount) {
      chip_.voices[layer].reverbSend = on;
    }
  }
}

// ============================================================================
// THE CUE TRACE (docs/47 §2.3) — what the render thread emitted, frame-stamped
// ============================================================================

// The names, in `CueKind` order. A table rather than a switch so that a kind whose name is forgotten is a
// visible hole in this list rather than a silently-defaulting branch. Kept private to this file and exposed
// through `cueKindName` so the core's own tests and the MCP server name a cue the same way.
namespace {
constexpr const char* kCueKindNames[] = {
    "Program",        "Adsr",           "Drum",          "SustainPedal",  "OverlayOff",
    "OverlayOn",
    "OverlayBalance", "AlternateVoiceOff", "AlternateVoiceOn", "Volume",    "Pan",
    "NoteOff",        "NoteOn",         "Tempo",         "Vibrato",       "VibratoOff",
    "Tremolo",        "TremoloOff",     "VibratoDepth",  "TremoloDepth",  "Reverb",
    "PitchSlide",     "PanLfo",         "PanLfoOff",     "PanLfoDepth",   "Tuning",
    "NoiseOn",        "NoiseOff",       "PitchModOn",    "PitchModOff",   "NoiseClock",
    "ReservedVoices", "SdspVibratoFade",
};
static_assert(std::size(kCueKindNames) == 33,
              "the CueKind enum grew or shrank: add the name here in enum order");
}  // namespace

const char* cueKindName(std::uint8_t kind) noexcept {
  return kind < std::size(kCueKindNames) ? kCueKindNames[kind] : "Unknown";
}

// ONE CUES'S EMISSION, RECORDED. RENDER THREAD ONLY, and only while tracing is on.
//
// This is the one place this feature touches the audio path, so its cost is stated rather than assumed:
// one relaxed atomic load, one acquire load, a mask and an index, eleven plain stores, then one release
// store. No allocation, no lock, no syscall, no branch on anything but the enable flag. It is called once
// per applied cue — tens of times a second on a dense song — not once per sample.
void Player::recordCue(const Cue& cue, std::uint64_t frame) noexcept {
  if (!cueTraceOn_.load(std::memory_order_acquire)) return;
  // THE POINTER IS READ ONCE. `startCueTrace` is the only thing that allocates it and it runs on the GUI
  // thread before recording is enabled, so a null here means tracing was never asked for — the branch that
  // makes an ordinary run free.
  auto* ring = cueTrace_.get();
  if (ring == nullptr) return;
  const std::uint64_t seq = cueTraceSeq_.load(std::memory_order_relaxed);
  const std::size_t slot = static_cast<std::size_t>(seq % kCueTraceCapacity);
  CueRecord& r = (*ring)[slot];
  r.frame = frame;
  r.kind = static_cast<std::uint8_t>(cue.kind);
  r.track = cue.track;
  // THE VOICE THE CUE LANDED ON, read from the same map `apply()` wrote. 0xFF when the track has no voice
  // (a Program cue before the track's first note, or a cue for a track that never sounded) — reported as
  // "none" rather than as voice 0, which would be a lie about which channel made the sound.
  const std::uint8_t v = cue.track < voiceOfTrack_.size() ? voiceOfTrack_[cue.track] : 0xFF;
  r.voice = v;
  r.flags = cue.slur ? 1 : 0;
  r.a = cue.a;
  r.b = cue.b;
  // THE REGISTERS AS THEY STAND NOW, which is why this is called AFTER `apply()`: the point of the second
  // view is the state the cue PRODUCED, not the state it replaced.
  if (v < chip::spu::kVoiceCount) {
    const auto& voice = chip_.voices[v];
    // ENCODE THE TWO WRITES, which is the inverse of what `EnvelopeRegister::fromRegister` decodes. Written
    // out rather than kept as the decoded struct so the value reported is the register value.
    const auto& reg = voice.envelope.reg;
    r.adsrLow = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(reg.attackShift & 0x1Fu) << 10) |
        (static_cast<std::uint16_t>(reg.attackStep & 0x3u) << 8) |
        (reg.attackExponential ? 0x8000u : 0u) |
        (static_cast<std::uint16_t>(reg.decayShift & 0xFu) << 4) |
        static_cast<std::uint16_t>(reg.sustainLevel & 0xFu));
    r.adsrHigh = static_cast<std::uint16_t>(
        (reg.sustainExponential ? 0x8000u : 0u) | (reg.sustainDecreasing ? 0x4000u : 0u) |
        (static_cast<std::uint16_t>(reg.sustainShift & 0x1Fu) << 8) |
        (static_cast<std::uint16_t>(reg.sustainStep & 0x3u) << 6) |
        (reg.releaseExponential ? 0x20u : 0u) |
        static_cast<std::uint16_t>(reg.releaseShift & 0x1Fu));
    r.pitch = voice.pitch;
    r.volumeLeft = static_cast<std::int16_t>(voice.volumeLeft.level);
    r.volumeRight = static_cast<std::int16_t>(voice.volumeRight.level);
    r.envelopeLevel = static_cast<std::uint16_t>(std::clamp(voice.envelope.level, 0, 32767));
  } else {
    r.adsrLow = 0;
    r.adsrHigh = 0;
    r.pitch = 0;
    r.volumeLeft = 0;
    r.volumeRight = 0;
    r.envelopeLevel = 0;
  }
  // THE RELEASE STORE PUBLISHES THE SLOT. A reader that has seen seq N may read record N-1; the fields
  // above are therefore visible before the record is.
  cueTraceSeq_.store(seq + 1, std::memory_order_release);
}

std::size_t Player::peekCues(std::uint64_t cursor, CueRecord* out, std::size_t max,
                             std::uint64_t* next, std::uint64_t* skipped) const noexcept {
  if (next != nullptr) *next = cursor;
  if (skipped != nullptr) *skipped = 0;
  if (out == nullptr || max == 0) return 0;
  const auto* ring = cueTrace_.get();
  if (ring == nullptr) return 0;

  const std::uint64_t seq = cueTraceSeq_.load(std::memory_order_acquire);
  if (seq == 0) return 0;
  // THE OLDEST RECORD STILL RETAINED. The ring holds the most recent kCueTraceCapacity records, so this is
  // the smallest sequence number whose slot has not been overwritten.
  const std::uint64_t oldest = seq > kCueTraceCapacity ? seq - kCueTraceCapacity : 0;
  std::uint64_t from = cursor;
  if (from < oldest) {
    // AGED OUT, AND REPORTED. docs/47 §3.1: records no longer retained are counted, never silently dropped
    // — a caller that has been away must be able to tell "nothing happened" from "you missed it".
    if (skipped != nullptr) *skipped = oldest - from;
    from = oldest;
  }
  if (from >= seq) return 0;

  const std::size_t want = static_cast<std::size_t>(
      std::min<std::uint64_t>(seq - from, std::min<std::uint64_t>(max, kCueTraceMaxRead)));
  for (std::size_t i = 0; i < want; ++i) {
    const std::uint64_t s = from + i;
    out[i] = (*ring)[static_cast<std::size_t>(s % kCueTraceCapacity)];
  }
  // CORE-09: a seqlock needs the reader's second check. Without it a reader lapped by the writer copied
  // a slot mid-overwrite (half old record, half new), which is a data race, not merely a stale record.
  // If the sequence moved while copying, discard the batch: the caller retries and nothing torn escapes.
  if (cueTraceSeq_.load(std::memory_order_acquire) != seq) {
    if (next != nullptr) *next = cursor;
    if (skipped != nullptr) *skipped = 0;
    return 0;
  }
  if (next != nullptr) *next = from + want;
  return want;
}

// ONE MODULATION STEP'S EFFECT, RECORDED. RENDER THREAD ONLY, and only while tracing is on. One record per
// modulating track per step — see the header for why this is a separate ring from the cue trace.
void Player::recordModulation(std::size_t track, std::size_t voice, std::uint64_t frame, bool vibrato,
                              bool tremolo, bool pitchSlide, bool panLfo) noexcept {
  if (!modTraceOn_.load(std::memory_order_acquire)) return;
  auto* ring = modTrace_.get();
  if (ring == nullptr) return;
  const std::uint64_t seq = modTraceSeq_.load(std::memory_order_relaxed);
  ModRecord& r = (*ring)[static_cast<std::size_t>(seq % kModTraceCapacity)];
  r.frame = frame;
  r.track = static_cast<std::uint8_t>(track);
  r.vibrato = vibrato;
  r.tremolo = tremolo;
  r.pitchSlide = pitchSlide;
  r.panLfo = panLfo;
  if (voice < chip::spu::kVoiceCount) {
    const auto& v = chip_.voices[voice];
    r.voice = static_cast<std::uint8_t>(voice);
    r.pitch = v.pitch;
    r.volumeLeft = static_cast<std::int16_t>(v.volumeLeft.level);
    r.volumeRight = static_cast<std::int16_t>(v.volumeRight.level);
  } else {
    r.voice = 0xFF;
    r.pitch = 0;
    r.volumeLeft = 0;
    r.volumeRight = 0;
  }
  modTraceSeq_.store(seq + 1, std::memory_order_release);
}

std::size_t Player::peekModulation(std::uint64_t cursor, ModRecord* out, std::size_t max,
                                   std::uint64_t* next, std::uint64_t* skipped) const noexcept {
  if (next != nullptr) *next = cursor;
  if (skipped != nullptr) *skipped = 0;
  if (out == nullptr || max == 0) return 0;
  const auto* ring = modTrace_.get();
  if (ring == nullptr) return 0;
  const std::uint64_t seq = modTraceSeq_.load(std::memory_order_acquire);
  if (seq == 0) return 0;
  const std::uint64_t oldest = seq > kModTraceCapacity ? seq - kModTraceCapacity : 0;
  std::uint64_t from = cursor;
  if (from < oldest) {
    if (skipped != nullptr) *skipped = oldest - from;
    from = oldest;
  }
  if (from >= seq) return 0;
  const std::size_t want = static_cast<std::size_t>(
      std::min<std::uint64_t>(seq - from, std::min<std::uint64_t>(max, kCueTraceMaxRead)));
  for (std::size_t i = 0; i < want; ++i) {
    out[i] = (*ring)[static_cast<std::size_t>((from + i) % kModTraceCapacity)];
  }
  // CORE-09, same second check as peekCues: discard a batch the writer lapped mid-copy.
  if (modTraceSeq_.load(std::memory_order_acquire) != seq) {
    if (next != nullptr) *next = cursor;
    if (skipped != nullptr) *skipped = 0;
    return 0;
  }
  if (next != nullptr) *next = from + want;
  return want;
}

void Player::apply(const Cue& cue) noexcept {
  if (cue.track >= tracks_) return;
  const bool dynamic = dynamicAllocation();
  // CLAIM THE PRIMARY BEFORE THE REFERENCE BELOW IS TAKEN. Doing it here rather than inside the NoteOn
  // case is what keeps this change small: `voice` is a reference and cannot be re-seated, so a claim
  // made after the binding would leave every write in the note-on path aimed at the previous voice. The
  // kind is already known, so the claim happens exactly when a note needs it and never earlier - which
  // is the whole point, because a Program cue must NOT claim: all fifteen tracks carry a tick-0 program,
  // so claiming there would reserve 0..14 and reproduce the very arrangement that was measured wrong.
  // IN ONETOONE MODE ONLY: a LowestPriority session allocates every onset through the measured rule below.
  if (!dynamic && cue.kind == CueKind::NoteOn && !primaryAssigned_[cue.track]) {
    for (std::size_t v = 0; v < hardwareVoiceCeiling_; ++v) {
      if (voiceIsFree(v)) {
        voiceOfTrack_[cue.track] = static_cast<std::uint8_t>(v);
        break;
      }
    }
    primaryAssigned_[cue.track] = true;
  }
  // ---- THE DYNAMIC ALLOCATOR, AT THE NOTE ONSET (docs/83 §3) -------------------------------------
  //
  // The measured drivers run this in their 240 Hz voice-sync pass; here every onset asks, which is the
  // same ordering because a cue IS the onset. A SLUR is a retune of the sounding voice, not a new note,
  // so it must not allocate (the same reason its branch below never reaches `keyOn`); a MUTED note is not
  // going to be keyed either, so it must not spend a voice. A DROP returns with nothing keyed at all —
  // not even the overlay layer, whose key state is recorded below.
  if (dynamic && cue.kind == CueKind::NoteOn && !cue.slur &&
      (!isTrackMuted(cue.track) || trackFeedsCarrier(cue.track))) {
    if (!allocateDynamicVoice(cue.track)) return;
  }
  // A NOTE ON A TRACK WITH THE OVERLAY ARMED REMEMBERS ITS KEY, and the layer is keyed at the end of the
  // frame - see `flushPendingLayers` and the header. The layer voice is deliberately NOT allocated yet:
  // doing it here, inside the note-on, interleaves notes and layers per track and yields primaries
  // 0,2,4,6,8 with layers 1,3,5,7,9. The hardware keys the primaries first and the layers second.
  if (cue.kind == CueKind::NoteOn && overlayOnOfTrack_[cue.track]) {
    pendingLayerKey_[cue.track] = cue.a;
  }
  std::size_t voiceIndex = voiceOfTrack_[cue.track];
  // THE 0xF8 ALTERNATE VOICE IS A ONETOONE MECHANISM. It exists so a track's successive notes can use two
  // voices and let the previous release ring, which is exactly what the dynamic allocator now does for
  // every note of every track; running both would let one allocator hand out the other's voice. The
  // alternate voice stays RESERVED out of the primary pool (voiceIsSecondary), so nothing leaks.
  if (!dynamic && cue.kind == CueKind::NoteOn && alternateOnOfTrack_[cue.track]) {
    const std::uint8_t alt = alternateVoiceOfTrack_[cue.track];
    if (alt != kNoAlternateVoice && alt < chip::spu::kVoiceCount) {
      if (!cue.slur) {
        if (nextNoteUseAlternateOfTrack_[cue.track]) {
          voiceIndex = alt;
          nextNoteUseAlternateOfTrack_[cue.track] = false;
        } else {
          voiceIndex = voiceOfTrack_[cue.track];
          nextNoteUseAlternateOfTrack_[cue.track] = true;
        }
      } else {
        voiceIndex = lastNoteVoiceOfTrack_[cue.track];
      }
    }
  }
  if (cue.kind == CueKind::NoteOn) {
    lastNoteVoiceOfTrack_[cue.track] = static_cast<std::uint8_t>(voiceIndex);
  }
  // A TRACK MAY HAVE NO VOICE IN DYNAMIC MODE — before its first note, after a steal, or after a drop.
  // The cues that only change TRACK state (program, volume, pan, reverb, ADSR, overlay) still have to run,
  // or a program or a fade written in such a gap is lost; they write no voice register, and the ones that
  // would are guarded by `hasVoice` below. In OneToOne a track always has one, so this is the old path.
  const bool hasVoice = voiceIndex < chip::spu::kVoiceCount;
  if (!hasVoice && !dynamic) return;
  // `voice` is a reference and cannot be re-seated, so it is bound to the granted voice when there is one
  // and to a harmless placeholder when there is not: every write to it below is behind `hasVoice`.
  auto& voice = chip_.voices[hasVoice ? voiceIndex : 0];
  const auto& instruments = previewInstruments();

  switch (cue.kind) {
    case CueKind::Program: {
      const std::int32_t program = cue.a < 0 ? 0 : cue.a;
      noAttackOfTrack_[cue.track] = (cue.b != 0);
      if (bank_ && !bank_->empty()) {
        programOfTrack_[cue.track] = static_cast<std::uint8_t>(resolveProgram(program));
        // THE ZONE STATE FOLLOWS THE PROGRAM: the next note re-resolves it from the new program's own
        // articulation (a stale split would bend the next note's modulation onto the old zone rows).
        if (cue.track < noiseSplitOfTrack_.size()) noiseSplitOfTrack_[cue.track] = -1;
        const AkaoArticulation& art = bank_->articulations[programOfTrack_[cue.track]];
        // POLYPHONIC TRACKS (FFX): the voice-register writes are SKIPPED while
        // the track holds notes. A program change arrives immediately before
        // its note in FFX's stream; writing startBlock/ADPCM-loop to
        // voiceOfTrack_ here would reconfigure the PREVIOUS note's ringing
        // voice mid-release. The NoteOn path already does
        // voice.configure(adsrFromFields(adsrOfTrack_)) with the fields this
        // cue just stored, so the next note still gets the right envelope —
        // the only thing skipped is the write to an already-sounding voice.
        if (hasVoice && !polyphonicTracks_) {
          const std::uint32_t startAddr = (noAttackOfTrack_[cue.track] && art.spuLoop >= art.spuStart)
                                              ? art.spuLoop
                                              : art.spuStart;
          voice.startBlock = static_cast<std::uint16_t>(startAddr / 16u);
          voice.configure(art.adsr);
          voice.loop.repeatAddress = art.spuLoop / 16u;
        }
        // A program change resets the track's envelope to the new articulation's own fields.
        adsrOfTrack_[cue.track] = art.adsrFields;
        adsrOverrideOfTrack_[cue.track] = false;
      } else {
        programOfTrack_[cue.track] = static_cast<std::uint8_t>(resolveProgram(program));
        const PreviewInstrument& inst =
            instruments[static_cast<std::size_t>(programOfTrack_[cue.track])];
        // Same polyphonic skip as the bank path above: a program change must
        // not reconfigure a ringing chord note's voice.
        if (hasVoice && !polyphonicTracks_) {
          voice.startBlock = static_cast<std::uint16_t>(inst.startBlock);
          voice.configure(inst.adsr);
        }
        // AND THE SAME RESET ON THE PREVIEW PATH, which has no articulation to copy fields from: clearing the
        // override means the synthetic instrument's own register is the default again until the sequence's
        // next ADSR event edits it. Without this a `$DC` would keep the previous program's shaped envelope.
        adsrOverrideOfTrack_[cue.track] = false;
      }
      const std::uint8_t alt = alternateVoiceOfTrack_[cue.track];
      if (hasVoice && !polyphonicTracks_ && alt != kNoAlternateVoice && alt < chip::spu::kVoiceCount) {
        chip_.voices[alt].startBlock = voice.startBlock;
        chip_.voices[alt].configure(voice.envelope.reg);
        chip_.voices[alt].loop.repeatAddress = voice.loop.repeatAddress;
      }
      break;
    }
    // ---- THE OVERLAY LAYER (0xF4/0xF5/0xF6/0xF7) ---------------------------------------------------
    case CueKind::OverlayOn: {
      // A differential render turns the layer off entirely here, so the primary keeps the track's full
      // gain - which is exactly the pre-feature behaviour, not an approximation of it. See
      // PlayerOptions::disableOverlay for why that subtraction is the only measure that isolates the
      // crossfade: brightness over time is dominated by the arrangement, and the control proved it.
      if (overlayDisabled_) break;
      overlayProgramOfTrack_[cue.track] = static_cast<std::uint8_t>(resolveProgram(cue.a));
      overlayOnOfTrack_[cue.track] = true;
      // ONLY IF THE TRACK'S PRIMARY IS ALREADY CLAIMED. At tick 0 the overlay cue runs BEFORE its own
      // note, so nothing is claimed yet and allocating here would hand the layer voice 0 - the measured
      // arrangement demands the layers come after all five primaries. For a later 0xF4 re-arm the primary
      // is claimed already, so this allocates immediately and the pair stays put.
      if (primaryAssigned_[cue.track] && overlayVoiceOfTrack_[cue.track] == kNoOverlayVoice) {
        // THE LOWEST FREE VOICE, where "free" is tested against BOTH maps: a voice already carrying some
        // other track's note is not available however tidy its number looks.
        //
        // `voiceOfTrack_[track] + 1` is tried first so the pair is CONSECUTIVE when it can be - the shape
        // docs/22 3.4.2 asks for, because the SPU pairs voice N with N+1 for PMON and a group that starts
        // adjacent never has to be rearranged later. For Anxious Heart it cannot be: voices 1..14 are
        // every one of them already a primary, so its five layers take 15..19. That is what the strip
        // shows, and it is the correct hardware answer rather than a fallback.
        const std::size_t preferred = static_cast<std::size_t>(voiceOfTrack_[cue.track]) + 1;
        int chosen = -1;
        if (preferred < hardwareVoiceCeiling_ && voiceIsFree(preferred)) {
          chosen = static_cast<int>(preferred);
        } else {
          for (std::size_t v = 0; v < hardwareVoiceCeiling_; ++v) {
            if (voiceIsFree(v)) {
              chosen = static_cast<int>(v);
              break;
            }
          }
        }
        if (chosen < 0) {
          // NO FREE VOICE. The layer does not open - the honest outcome when the 25th voice is asked for
          // - and it is COUNTED, so a song wanting more layers than exist reads as a number rather than
          // as unexplained silence.
          ++overlayVoicesRefused_;
          overlayOnOfTrack_[cue.track] = false;
          break;
        }
        overlayVoiceOfTrack_[cue.track] = static_cast<std::uint8_t>(chosen);
        // A LAYER ALLOCATED AFTER THE TRACK'S LAST 0xC2/0xC3 has to inherit that track's send bit, or
        // an Anxious-Heart-style layer opened late in a dry section would still feed the reverb.
        applyTrackReverbSend(cue.track);
      }
      break;
    }
    case CueKind::OverlayOff: {
      // ONE LAYER OFF, THE OTHER STILL SOUNDING. docs/22 3.4.2 lists this among the hard parts: the two
      // voices carry the same note, so the release must reach only the second one while the primary keeps
      // running its own envelope.
      //
      // The voice is RELEASED BUT NOT RETURNED to the pool. A 0xF5/0xF4 pair can repeat, and handing it
      // back on every off would let a later track take it - so a re-arm would land somewhere else and the
      // layer would change channel mid-song, which the 24-cell strip would show as a channel hopping for
      // no musical reason.
      const std::uint8_t layer = overlayVoiceOfTrack_[cue.track];
      if (layer != kNoOverlayVoice && layer < chip::spu::kVoiceCount) {
        chip_.voices[layer].keyOff();
      }
      overlayOnOfTrack_[cue.track] = false;
      break;
    }
    case CueKind::OverlayBalance: {
      overlayBalanceOfTrack_[cue.track] = std::clamp(cue.a, 0, 127);
      // AND THE VOICES ALREADY SOUNDING, for the reason the Volume case below spells out at length: a
      // voice's level is latched when the note starts, so setting the balance alone would take effect
      // only on the NEXT note-on. All 85 of Anxious Heart's 0xF7 fades would then be inaudible on the
      // sustained pad they exist to shape - exactly the fault 0xA9 ExpressionFade had.
      if (overlayOnOfTrack_[cue.track]) applyOverlayBalance(cue.track);
      break;
    }
    case CueKind::AlternateVoiceOn: {
      alternateOnOfTrack_[cue.track] = true;
      const std::uint8_t releaseRate = static_cast<std::uint8_t>(cue.a & 0x1F);
      alternateReleaseOfTrack_[cue.track] = releaseRate;
      adsrOfTrack_[cue.track][4] = releaseRate;
      adsrOfTrack_[cue.track][7] = 0;  // linear release
      break;
    }
    case CueKind::AlternateVoiceOff: {
      alternateOnOfTrack_[cue.track] = false;
      const std::uint8_t alt = alternateVoiceOfTrack_[cue.track];
      if (alt != kNoAlternateVoice && alt < chip::spu::kVoiceCount) {
        chip_.voices[alt].keyOff();
      }
      break;
    }
    case CueKind::NoteOn: {
      // A muted track is heard no more, but it still receives every OTHER cue: muting during a held
      // note must let that note's NoteOff stop it rather than leaving it ringing, and unmuting
      // mid-phrase works at once because the track's program, volume and pan never went stale.
      // A MUTED TRACK THAT MODULATES A CARRIER IS STILL PLAYED -- silent, but running, so its
      // ADSR keeps feeding the carrier's PMON (the user's rule; see trackFeedsCarrier). Every other
      // muted track keeps the old skip: it must not sound and must not spend a voice.
      const bool mutedTrack = isTrackMuted(cue.track);
      if (mutedTrack && !trackFeedsCarrier(cue.track)) break;
      // THE KEY THIS TRACK IS NOW PLAYING, for `akseq_snapshot` (docs/47 §3.1). Recorded AFTER the mute
      // check on purpose: a muted track that receives a note-on is NOT playing that key, so a snapshot of a
      // muted track showing the key it would have played would be a lie of exactly the kind this tool exists
      // to catch. A SLUR is recorded too, because a slur retunes the sounding voice.
      lastNoteKeyOfTrack_[cue.track] = cue.a;
      // SLUR (0xCC/0xCD). The user's description is exact - "it plays the starting note, then instantly
      // pitch bends to the next note the frame it is triggered on" - which is portamento at the highest
      // speed. So the glide completes in the frame the note arrives: the already-sounding voice is
      // retuned, and nothing else about it changes. No keyOn, so the attack does not restart and the
      // sample does not jump back to its start; no ++notesTriggered_, because a slur is not a new note.
      //
      // The pitch uses the SAME call the melodic path below uses, on purpose: a slur must land on exactly
      // the pitch the note would have had, or the bend arrives somewhere the player would not have
      // played.
      if (cue.slur) {
        // A SLUR WITH NO VOICE IS SILENCE. It is a retune of whatever the track is sounding, so when the
        // dynamic allocator has taken that voice away (or the track has not keyed yet) there is nothing to
        // bend; writing the placeholder voice here would retune another track's note.
        if (!hasVoice) break;
        // THE PITCH MUST BE COMPUTED EXACTLY AS THE NORMAL NOTE-ON WOULD, ON WHICHEVER PATH APPLIES.
        //
        // The first version of this used the PREVIEW formula unconditionally and behind a `bank_` guard,
        // which was wrong twice over: with a real bank it applied the wrong formula, and with no bank it
        // set NOTHING - so the retrigger was suppressed (the note did not re-attack, which is what the
        // tests checked) while the pitch never moved. The melody came out on the previous note's pitch.
        //
        // Measured, not reasoned: a slurred key-60 -> key-72 pair rendered 392.5 Hz then 397.5 Hz, a
        // ratio of 1.01 where an octave is 2.00. THE SLUR HAD NEVER WORKED. Three earlier checks and an
        // A/B on a real song all passed, because none of them looked at pitch - and a note that does not
        // retrigger is not a slur, it is a tied note.
        const std::size_t artIndex = programOfTrack_[cue.track];
        if (bank_ && !bank_->empty()) {
          // The rate is passed because the register is a step per OUTPUT sample - see the note on
          // AkaoBank::pitchFor. Without it the bank path is 147 cents sharp at 48000 Hz. The zone
          // resolution is the SAME call a note-on makes, so the slur lands on exactly the pitch the
          // note would have had -- on whichever zone row the slurred key falls in.
          voice.pitch = bank_->pitchFor(cue.a, resolveNoiseZoneForNote(cue.track, artIndex, cue.a),
                                        sampleRate_, pitchRange_ == PitchRange::WrapSnes,
                                        unboundedPitch_, pitchRange_ == PitchRange::WrapPsx);
        } else {
          voice.pitch = pitchFor(cue.a, instruments[artIndex], sampleRate_);
        }
        // Keep the modulation base in step, or a vibrato would bend from the pitch of the note BEFORE
        // the slur and drag the whole phrase out of tune. A slur continues on WHICHEVER voice the
        // track was alternating on (`lastNoteVoiceOfTrack_`, which `voiceIndex` still holds), so the
        // base that moves is that voice's base - the other voice's note must keep its own.
        if (alternateVoiceOfTrack_[cue.track] != kNoAlternateVoice &&
            voiceIndex == alternateVoiceOfTrack_[cue.track]) {
          altVoiceBasePitch_[cue.track] = voice.pitch;
        } else {
          voiceBasePitch_[cue.track] = voice.pitch;
        }
        // AND THE VIBRATO RESTARTS ON THE SLURRED NOTE. The user's observation: "the vibrato does restart
        // itself when slur notes play (so the vibrato doesn't play all over the slur)". `applyModulation`
        // takes the LFO's phase zero from `noteOnSeconds + delay`, so moving that stamp to this frame makes
        // every retune restart both the delay and the waveform -- the same thing a key-on does, which is why
        // the assignment below is character-for-character the one the key-on path makes. It is deliberately
        // NOT reached by the pitch-only part above: the base pitch and the LFO's phase are different facts.
        //
        // THIS COVERS BOTH DRIVERS. A slur cue is driver-agnostic -- it comes from FF7's own `0xCC` and from
        // the FF6 converter's `0xCC` -- so a fix here is a fix for FF6 and FF7 at once.
        if (cue.track < modulation_.size()) {
          modulation_[cue.track].noteOnSeconds =
              static_cast<double>(cue.frame) / static_cast<double>(sampleRate_);
        }
        break;
      }
      // A drum note is not a pitch: 0xEC switches the track onto a kit, the octave is ignored, and
      // the note's position within its octave selects one of twelve records. The model's key is
      // octave*12 + relative, so the relative part is key % 12 and the drum key is 24 + that.
      std::int32_t gain = gainOfTrack_[cue.track];
      std::int32_t pan = panOfTrack_[cue.track];
      // The mixer, where the user has touched it, wins over the song's own volume and pan events.
      if (const int g = trackGain(static_cast<int>(cue.track)); g >= 0) gain = g;
      if (const int p = trackPan(static_cast<int>(cue.track)); p >= 0) pan = p;
      bool drumHandled = false;
      // VERSION_2's kit record carries its own reverb flag; it is applied to this note's voice below,
      // after the track's state has been written, so the record wins for the hit and nothing else.
      bool drumReverbOverride = false;
      bool drumReverbValue = false;
      const int kitIndex = drumKitOfTrack_[cue.track];
      if (bank_ && !bank_->empty() && kitIndex >= 0 &&
          static_cast<std::size_t>(kitIndex) < drumKits_.size()) {
        const int drumKey = ((cue.a % 12) + 12) % 12;
        const DrumRecord& rec =
            drumKits_[static_cast<std::size_t>(kitIndex)].records[static_cast<std::size_t>(drumKey)];
        if (rec.used && rec.articulation < bank_->articulationCount()) {
          const AkaoArticulation& art = bank_->articulations[rec.articulation];
          if (!(bank_->spuDest > 0 && art.spuStart == 0 && art.spuLoop == 0)) {
            voice.startBlock = static_cast<std::uint16_t>(art.spuStart / 16u);
            // A drum kit record carries no ADSR of its own in VERSION_1_0, so the instrument's
            // envelope is the right one here - not the track's, which belongs to the melodic program.
            voice.configure(art.adsr);
            // The drum's pitch comes from the record's own relative unity key, not from the key
            // played: a kick is a kick whatever note triggered it.
            voice.pitch = bank_->pitchFor(rec.relUnityKey != 0 ? rec.relUnityKey : 60, rec.articulation,
                                          sampleRate_);
            applyVoiceStepLimit(voice, art.storedRateHz);
            voice.loop.repeatAddress = art.spuLoop / 16u;
            // Attenuation is 0..127*128 in the record; 0 means no attenuation rather than silence.
            const double attenuation =
                rec.attenuation == 0 ? 1.0 : static_cast<double>(rec.attenuation) / (127.0 * 128.0);
            gain = std::clamp(static_cast<std::int32_t>(static_cast<double>(gain) * attenuation), 0,
                              kVolumeUnity);
            pan = rec.pan;
            drumReverbOverride = true;
            drumReverbValue = rec.reverb;
            drumHandled = true;
            // A drum note is not on the melodic program any more: the zone state a previous melodic
            // note left behind must not bend this hit's modulation.
            if (cue.track < noiseSplitOfTrack_.size()) noiseSplitOfTrack_[cue.track] = -1;
            ++drumNotes_;
          }
        }
      }
      if (!drumHandled && drumKitOfTrack_[cue.track] >= 0) {
        // A drum key with no record is silence, not a melodic note played at that pitch: falling
        // back would put a piano on the drum part, which is worse than an empty slot.
        break;
      }

      if (!drumHandled) {
        // PER-NOTE ARTICULATION (Cue::art): this NOTE's own program when the event stream placed
        // an 0xA1 immediately before it at its tick (FFX stereo pairs and per-note chord art).
        // -1 means "the track's current program", i.e. the pre-existing behaviour for every
        // source whose notes carry no such neighbour.
        const std::size_t noteProgram =
            cue.art >= 0 ? resolveProgram(cue.art)
                         : static_cast<std::size_t>(programOfTrack_[cue.track]);
        if (bank_ && !bank_->empty()) {
          // ---- THE PITCH-RANGE POLICY (PlayerOptions::PitchRange) ----
          //
          // WrapSnes: the S-DSP's 14-bit pitch register wraps above 0x4000, so the hardware cycles to a low
          // pitch; the register write below masks instead of clamping.
          // ExtendSamples: a PSX/PS2 target cannot represent the note, so pick an octave-up decimated copy
          // (bank articulations carrying `octaveCopyOf`) and play it 12/24 semitones lower. The absolute
          // pitch is unchanged and the register stays inside its range. Clamp keeps the historical
          // behaviour for every caller that did not ask.
          std::size_t artIndex = noteProgram;
          int noteKey = cue.a;
          // THE MULTI-ZONE NOISE INSTRUMENT: the note plays the zone row its key falls in
          // (AkaoBank::noiseKeySplits) -- the plan's fix for low notes rumbling at 0.06x of the
          // recording and high notes reaching a pitch ceiling. The rows share their bytes, so this is
          // a unity-key change only; the shift it bakes is what applyModulation reads when a slide
          // crosses a zone boundary. It runs BEFORE the pitch-range extension below: the zone rows'
          // registers are already inside the ceiling, so an octave copy is not needed for them.
          artIndex = resolveNoiseZoneForNote(cue.track, artIndex, noteKey);
          if (pitchRange_ == PitchRange::ExtendSamples) {
            const AkaoArticulation& baseArt = bank_->articulations[artIndex];
            for (int octave = 1; octave <= 2; ++octave) {
              std::size_t copy = bank_->articulations.size();
              for (std::size_t i = 0; i < bank_->articulations.size(); ++i) {
                const AkaoArticulation& candidate = bank_->articulations[i];
                if (candidate.octaveCopyOf == static_cast<std::int16_t>(artIndex) &&
                    candidate.octaveShift == octave) {
                  copy = i;
                  break;
                }
              }
              if (copy >= bank_->articulations.size()) continue;
              // ---- THE COPY'S PLAYING KEY, FROM THE TWO UNITY KEYS ----
              //
              // A copy is the base waveform decimated 2^octave, so its recorded rate is not the base's
              // (measured on FF4's residents: base 56000 Hz, copy 44100 Hz). Its unity key already carries
              // that rate difference on top of the 12*octave content shift:
              //     unityCopy - unityBase = 12*octave + 12*log2(baseRate/copyRate)
              // Playing the copy at the same key is therefore SHARP by the rate term. The spectral-peak
              // render measured it: key 101 through the clamp is 1574 Hz, through the copy 2676 Hz, where
              // the true 5.4x pitch is 2125 Hz - sharp by 2^(4.1/12). Removing the rate term
              //     key - (unityCopy - unityBase - 12*octave)
              // puts the copy at the base's absolute pitch while its register lands at
              // baseRegister / 2^octave: range without detuning.
              const int correctedKey =
                  noteKey - (static_cast<int>(bank_->articulations[copy].unityKey) -
                             static_cast<int>(baseArt.unityKey) - 12 * octave);
              if (bank_->pitchFor(correctedKey, copy, sampleRate_) < chip::spu::kPitchMax - 1) {
                artIndex = copy;
                noteKey = correctedKey;
                break;
              }
            }
          }
          const AkaoArticulation& art = bank_->articulations[artIndex];
          if (bank_->spuDest > 0 && art.spuStart == 0 && art.spuLoop == 0) {
            break;
          }
          const std::uint32_t startAddr = (noAttackOfTrack_[cue.track] && art.spuLoop >= art.spuStart)
                                              ? art.spuLoop
                                              : art.spuStart;
          voice.startBlock = static_cast<std::uint16_t>(startAddr / 16u);
          // Compose from the TRACK's fields, which a sequence ADSR event may have changed since the
          // program change - not from the articulation's stored register. WITH A PER-NOTE
          // ARTICULATION the note belongs to its own articulation, so the fields of THAT
          // articulation are the right ones (they are what its Program cue would have installed
          // before the note if the frame's cue ordering did not group all Program cues first).
          voice.configure(adsrFromFields((cue.art >= 0 ? art.adsrFields : adsrOfTrack_[cue.track])
                                             .data()));
          // The rate is passed because the register is a step per OUTPUT sample - see the note on
          // AkaoBank::pitchFor. Without it the bank path is 147 cents sharp at 48000 Hz.
          voice.pitch = bank_->pitchFor(noteKey, artIndex, sampleRate_,
                                        pitchRange_ == PitchRange::WrapSnes, unboundedPitch_,
                                        pitchRange_ == PitchRange::WrapPsx);
          // The sample's own stored rate sets the chip's physical step ceiling for this voice (the
          // S-DSP decodes one four-sample BRR group per DSP sample; see snesStepLimit).
          applyVoiceStepLimit(voice, art.storedRateHz);
          // The loop address lives in the ARTICULATION RECORD, not in the sample data: the driver
          // latches it into the voice's repeat-address register and the blocks only carry the
          // loop-end/repeat flags. Measured on the real bank, the block at the articulation's loop
          // point has the "repeat" flag and the block at the end has "loop end | repeat", but NO
          // block anywhere carries the "loop start" flag that would set the repeat address.
          //
          // So without this the repeat address stays at its default of 0 and every looped sample
          // jumps to SPU address 0 — silent RAM. That is heard as "the sample does not loop and cuts
          // off almost immediately", and it is exactly what was reported.
          voice.loop.repeatAddress = art.spuLoop / 16u;
          // A CHRONO TRIGGER PERCUSSION ROW OWNS ITS NOTE'S PAN. The driver's percussion table entry is
          // `[SRCN, key, pan]` and the driver writes that pan into the voice's pan shadow as it loads the
          // drum, i.e. over the track's pan and for that note only. Putting it on the row (rather than
          // emitting `0xAA Pan` from the sequence) keeps the next melodic note on the track's own pan, and
          // it is the only form in which the `.spc` and cartridge banks can state it identically. -1 means
          // the entry's pan byte asked to leave the pan alone (bit 7 set).
          if (art.percussionPan >= 0) pan = art.percussionPan;
        } else {
          // Per-note art (FFX pairs) is meaningless without a bank, but the index must stay in range;
          // with no per-note art this is exactly the old `programOfTrack_` lookup (inert default).
          const std::size_t previewIndex =
              cue.art >= 0 ? noteProgram % instruments.size()
                           : static_cast<std::size_t>(programOfTrack_[cue.track]);
          const PreviewInstrument& inst = instruments[previewIndex];
          voice.startBlock = static_cast<std::uint16_t>(inst.startBlock);
          // THE SEQUENCE'S OWN ENVELOPE WINS ON THIS PATH TOO. It used to compose `inst.adsr` here, so a
          // song's ADSR events reached the voice only when a sample bank was loaded -- which is why an
          // imported FF6 song (played without one, when no FF7 image is open) kept the synthetic
          // instrument's envelope and the user heard "even the pizz envelopes are still not working".
          // `adsrOverrideOfTrack_` is set by the ADSR cue handler and cleared by a program change, so the
          // synthetic default still applies until the sequence says otherwise.
          if (adsrOverrideOfTrack_[cue.track]) {
            voice.configure(adsrFromFields(adsrOfTrack_[cue.track].data()));
          } else {
            auto env = inst.adsr;
            if (alternateOnOfTrack_[cue.track]) {
              env.releaseShift = alternateReleaseOfTrack_[cue.track];
              env.releaseExponential = false;
            }
            voice.configure(env);
          }
          voice.pitch = pitchFor(cue.a, inst, sampleRate_);
          // No articulation on this path, so the stored rate is unknown: snesStepLimit falls back to the
          // S-DSP's own 32000 Hz cartridge rate for an SNES session and to 0x4000 for a PSX one.
          applyVoiceStepLimit(voice, 0);
        }
      }
      voice.pitchCounter = chip::spu::Pitch{};
      // Per-voice volumes from the current gain and pan.
      const double leftGain = pan <= 64 ? 1.0 : static_cast<double>(127 - pan) / 63.0;
      const double rightGain = pan >= 64 ? 1.0 : static_cast<double>(pan) / 64.0;
      // ---- PER-NOTE VELOCITY, TWO TIERS (user directive 2026-10-24) --------------------------------
      // "Velocity should be limited to the Impulse Tracker and the FF10 output drivers
      // (all other drivers will merge it into the volume/expression levels)."
      //   * EVERY target: the note's own f(vel)/f(127) scales the keyon gain when the note
      //     carries one — that is the merge: velocity influences the level the note starts
      //     at, and later Volume/Pan writes (which carry no velocity) take over, exactly as
      //     a driver with no velocity lane behaves.
      //   * Lane (ffx/it output): the factor is ALSO stored per voice, so every later
      //     Volume/Pan write re-applies it — the oracle's persistent product
      //     VOLL = f(vel)·f(vol)·f(expr)/f(127)² (docs/123 §123.4) through a fade.
      // A source note with no velocity (cue.b < 0) resets the voice to unity — a fresh
      // key-on never inherits the previous note's velocity — and a velocity-0 note is
      // silent (f(0)=0), the driver's own answer.
      if (voiceIndex < velocityOfVoice_.size()) {
        velocityOfVoice_[voiceIndex] =
            cue.b >= 0 ? static_cast<std::uint8_t>(std::clamp(cue.b, 0, 127)) : std::uint8_t{127};
      }
      const double velFactor = cue.b >= 0 ? velocityScalar(cue.b) : 1.0;
      // WHERE THE OVERLAY IS IN FORCE THE PRIMARY IS NO LONGER AT FULL GAIN: the 0xF6 balance splits the
      // track's own gain between the two layers, so `gain` becomes the pair's total and each side takes
      // its share. With no layer open the two assignments below are character-for-character what they
      // were before this feature existed, which is what keeps the other 89 songs bit-identical.
      //
      // A DRUM NOTE NEVER LAYERS. `0xEC` selects a kit and the note plays a drum RECORD rather than the
      // track's articulation, so there is no second articulated layer for it to double - keying the
      // secondary articulation over a kick would put a string sample on a drum part.
      const std::uint8_t layerIndex = overlayVoiceOfTrack_[cue.track];
      const bool layered = !drumHandled && overlayOnOfTrack_[cue.track] &&
                           layerIndex != kNoOverlayVoice && layerIndex < chip::spu::kVoiceCount;
      std::int32_t primaryGain = gain;
      std::int32_t secondaryGain = 0;
      if (layered) overlayGains(cue.track, &primaryGain, &secondaryGain);
      voice.volumeLeft.level =
          std::clamp(static_cast<std::int32_t>(static_cast<double>(primaryGain) * velFactor * leftGain),
                     0, kVolumeUnity);
      voice.volumeRight.level =
          std::clamp(static_cast<std::int32_t>(static_cast<double>(primaryGain) * velFactor * rightGain),
                     0, kVolumeUnity);
      // THE SEND IS A VOICE REGISTER TOO, so a note keyed on a voice that was claimed after the track's
      // last `0xC2`/`0xC3` still gets the track's current state. (The cue path sets it on the voices
      // that existed when the command arrived; this covers one claimed later - the on-demand primary
      // allocation, the 0xF8 alternate, and a layer keyed at the end of the frame.)
      voice.reverbSend = cue.track < reverbOnOfTrack_.size() && reverbOnOfTrack_[cue.track];
      if (drumReverbOverride) voice.reverbSend = drumReverbValue;
      voice.keyOn(chip_.ram);
      // POLYPHONIC TRACKS (FFX): record this note (voice + key) so the NoteOff
      // for `cue.a` releases exactly this voice, and a later chord note does
      // not flush it. voiceOfTrack_[track] already points at `voice` (set by
      // allocateDynamicVoice); this list is the full set the NoteOff searches.
      if (polyphonicTracks_ && cue.track < activeNotesOfTrack_.size()) {
        activeNotesOfTrack_[cue.track].push_back(
            ActiveNote{static_cast<std::uint8_t>(voiceIndex), static_cast<std::uint8_t>(cue.a)});
      }
      // A voice the dynamic allocator has just granted carries the TRACK's NON/PMON bits, not whatever the
      // previous owner left there (see applyDynamicVoiceMasks). OneToOne never needs this: its voice is
      // the track's own and the register bits were written by the track's own cues.
      if (dynamic) applyDynamicVoiceMasks(cue.track, voiceIndex);
      // ---- THE SECOND LAYER: its own chip voice, its own articulation -----------------------------
      //
      // THE SAME NOTE, THE SAME PITCH, A DIFFERENT ARTICULATION. docs/21 measured the pair as the same
      // sample at the same base pitch (0x1702), differing only in TIMBRE - art 84 is a low-passed copy of
      // art 83, correlation +0.936 - so this is not a detune and must not be given one. Everything that
      // makes this note what it is (start block, loop address, envelope, pitch) comes from the SECONDARY
      // articulation exactly as the primary's comes from the primary's.
      //
      // NOT MODULATED YET: vibrato and tremolo still drive the primary voice only, because
      // `applyModulation` works per TRACK and the track owns one modulation state. The hardware would
      // bend both. Left as a recorded gap rather than guessed at, since nothing in docs/21 or docs/22
      // settles whether the driver's LFO reaches the overlay voice.
      // ---- THE PREVIEW PATH, AND THIS BLOCK IS THE BUG FIX -------------------------------------------
      //
      // THE LAYER USED TO BE KEYED ONLY WHEN A BANK WAS LOADED, and that is what the user was seeing:
      // "anxious heart is not firing the extra channels yet". With no bank the layer was ALLOCATED but
      // never KEYED, so `overlayLayersOpen()` reported 1 while not one extra channel lit - allocated and
      // sounding are different states and only one of them is visible on the strip. The user reported it
      // before any test did; tests/overlay_voice.cpp section [6] reproduces it, showing 3 channels where
      // a working layer gives 4.
      //
      // This mirrors exactly what the PRIMARY voice already does when there is no bank. For this song the
      // two layers resolve to DIFFERENT preview instruments (art 84 -> 0, art 83 -> 5), so the doubling
      // is still two different samples rather than the same one played twice.
      if (layered && (!bank_ || bank_->empty())) {
        auto& layer = chip_.voices[layerIndex];
        const PreviewInstrument& inst =
            instruments[static_cast<std::size_t>(overlayProgramOfTrack_[cue.track])];
        layer.startBlock = static_cast<std::uint16_t>(inst.startBlock);
        layer.configure(inst.adsr);
        layer.pitch = pitchFor(cue.a, inst, sampleRate_);
        applyVoiceStepLimit(layer, 0);  // preview instrument: stored rate unknown (see snesStepLimit)
        layer.pitchCounter = chip::spu::Pitch{};
        layer.volumeLeft.level =
            std::clamp(static_cast<std::int32_t>(static_cast<double>(secondaryGain) * leftGain), 0,
                       kVolumeUnity);
        layer.volumeRight.level =
            std::clamp(static_cast<std::int32_t>(static_cast<double>(secondaryGain) * rightGain), 0,
                       kVolumeUnity);
        // THE LAYER IS THE SAME TRACK, so it carries the same EON bit (see applyTrackReverbSend).
        layer.reverbSend = cue.track < reverbOnOfTrack_.size() && reverbOnOfTrack_[cue.track];
        layer.keyOn(chip_.ram);
      }
      if (layered && bank_ && !bank_->empty()) {
        const std::size_t secondaryArt = overlayProgramOfTrack_[cue.track];
        if (secondaryArt < bank_->articulationCount()) {
          const AkaoArticulation& art = bank_->articulations[secondaryArt];
          auto& layer = chip_.voices[layerIndex];
          const std::uint32_t startAddr =
              (noAttackOfTrack_[cue.track] && art.spuLoop >= art.spuStart) ? art.spuLoop : art.spuStart;
          layer.startBlock = static_cast<std::uint16_t>(startAddr / 16u);
          layer.configure(art.adsr);
          layer.pitch = bank_->pitchFor(cue.a, secondaryArt, sampleRate_);
          applyVoiceStepLimit(layer, art.storedRateHz);
          layer.loop.repeatAddress = art.spuLoop / 16u;
          layer.pitchCounter = chip::spu::Pitch{};
          layer.volumeLeft.level =
              std::clamp(static_cast<std::int32_t>(static_cast<double>(secondaryGain) * leftGain), 0,
                         kVolumeUnity);
          layer.volumeRight.level =
              std::clamp(static_cast<std::int32_t>(static_cast<double>(secondaryGain) * rightGain), 0,
                         kVolumeUnity);
          layer.reverbSend = cue.track < reverbOnOfTrack_.size() && reverbOnOfTrack_[cue.track];
          layer.keyOn(chip_.ram);
        }
      }
      // Remember the note's own pitch and per-side volumes, so modulation has a base to move from
      // rather than compounding on its own last output. THE BASE BELONGS TO THE VOICE THE NOTE
      // KEYED ON: with 0xF8 the two voices alternate notes, so a key-on on the alternate must not
      // replace the primary's base - the modulation pass recomputes the primary's pitch from its
      // base every step, and the Prelude's arpeggio collapsed into "every pitch twice" when the
      // alternate's note was what that base held.
      {
        const std::uint8_t altVoice = alternateVoiceOfTrack_[cue.track];
        const bool landedOnAlt =
            altVoice != kNoAlternateVoice && voiceIndex == altVoice;
        if (landedOnAlt) {
          altVoiceBasePitch_[cue.track] = voice.pitch;
          altVoiceBaseLeft_[cue.track] = voice.volumeLeft.level;
          altVoiceBaseRight_[cue.track] = voice.volumeRight.level;
        } else {
          voiceBasePitch_[cue.track] = voice.pitch;
          voiceBaseLeft_[cue.track] = voice.volumeLeft.level;
          voiceBaseRight_[cue.track] = voice.volumeRight.level;
        }
      }
      // AND THE KEY-ON TIME, which is where a modulation delay is counted from. Set for every real
      // key-on whether or not a modulator is armed, because the 0xB4 may arrive later in the frame
      // (or later in the song) and still has to know when this note began. Reached by the drum path
      // too - a drum note is still a key-on. THE SLUR PATH SETS IT TOO, higher up: the user's reference
      // recording has the vibrato restarting on slurred notes ("the vibrato does restart itself when slur
      // notes play, so the vibrato doesn't play all over the slur"), so a retune moves the LFO's phase zero
      // exactly as a key-on does.
      if (cue.track < modulation_.size()) {
        Modulation& m = modulation_[cue.track];
        m.noteOnSeconds = static_cast<double>(cue.frame) / static_cast<double>(sampleRate_);
        // XG's pan LFO depth ramp (0xEB) restarts from 0 on every note-on. Non-fading 0xBC songs
        // leave panFadeSeconds == 0 and keep their continuous phase byte-identically.
        if (m.panLfo && m.panFadeSeconds > 0.0) m.panStartSeconds = m.noteOnSeconds;
      }
      ++notesTriggered_;
      break;
    }
    case CueKind::SustainPedal:
      // THE PEDAL (model 0xE0). Down: later NoteOffs are HELD instead of released (the measured driver
      // law: all held notes release together at the pedal-up, a re-strike keys a second voice, and a
      // pedal never raised releases at the track end via the normal end-of-track release). Up: release
      // every voice this track's pedal is holding, at this frame. `sustainEnabled_` is read live, so the
      // Sustain tab's switch applies without rebuilding the Player.
      if (cue.track < pedalDownOfTrack_.size()) {
        if (cue.a != 0) {
          pedalDownOfTrack_[cue.track] = true;
        } else {
          pedalDownOfTrack_[cue.track] = false;
          if (cue.track < pedalHeldVoices_.size()) {
            for (const std::uint8_t held : pedalHeldVoices_[cue.track]) {
              if (held < chip_.voices.size()) chip_.voices[held].keyOff();
              ++notesEnded_;
            }
            pedalHeldVoices_[cue.track].clear();
          }
        }
      }
      break;
    case CueKind::NoteOff: {
      // POLYPHONIC TRACKS (FFX): release EVERY voice this track holds for
      // `cue.a` (the key), not just the newest. A piano chord is several
      // notes on one track; each has its own voice in activeNotesOfTrack_,
      // and each NoteOff releases the one whose key matches. A note already
      // stolen is not in the list, so its NoteOff is a no-op rather than a
      // key-off of whoever now owns the voice — the same rule the monophonic
      // path gets from the `hasVoice` guard.
      // THE PEDAL TURNS THIS RELEASE INTO A HOLD. The voice keeps sounding (no keyOff) and is released
      // by the pedal-up cue; that is the measured driver law, and it is what makes the Sustain switch a
      // live flag rather than a rebuild.
      const bool pedalHolds = sustainEnabled_ && cue.track < pedalDownOfTrack_.size() &&
                              pedalDownOfTrack_[cue.track];
      if (polyphonicTracks_ && cue.track < activeNotesOfTrack_.size()) {
        auto& notes = activeNotesOfTrack_[cue.track];
        for (std::size_t i = notes.size(); i-- > 0;) {
          if (notes[i].key != cue.a) continue;
          if (pedalHolds) {
            if (notes[i].voice < chip::spu::kVoiceCount && cue.track < pedalHeldVoices_.size()) {
              pedalHeldVoices_[cue.track].push_back(notes[i].voice);
              ++sustainDeferredOffs_;
            }
          } else if (notes[i].voice < chip::spu::kVoiceCount) {
            chip_.voices[notes[i].voice].keyOff();
          }
          notes.erase(notes.begin() + static_cast<long>(i));
        }
      } else if (hasVoice) {
        // WITH NO VOICE THERE IS NOTHING TO KEY OFF. Dynamic mode detaches a track whose voice was stolen,
        // and the measured driver's release pass then has no mapping for it - the victim is silently cut and
        // its old owner cannot KOFF the voice the thief is now using. This guard is that rule.
        if (pedalHolds && voiceIndex < chip::spu::kVoiceCount && cue.track < pedalHeldVoices_.size()) {
          pedalHeldVoices_[cue.track].push_back(static_cast<std::uint8_t>(voiceIndex));
          ++sustainDeferredOffs_;
        } else {
          voice.keyOff();
        }
      }
      if (!pedalHolds) {
        const std::uint8_t alt = alternateVoiceOfTrack_[cue.track];
        if (alt != kNoAlternateVoice && alt < chip::spu::kVoiceCount) {
          chip_.voices[alt].keyOff();
        }
      }
      // THE SECOND LAYER RELEASES WITH THE FIRST. docs/22 3.4.2 lists this among the hard parts: the two
      // voices carry the same note, so its off has to stop both. Releasing only the primary would leave
      // the bright layer ringing on past the note - on a string pad, a tail that never ends.
      //
      // NOT GATED ON `overlayOnOfTrack_`. If an 0xF5 arrived while this note was held, the layer was
      // already released by that cue; a second release on an already-released voice is harmless, whereas
      // testing the flag here would leave a layer sounding if the flag were ever cleared by anything else.
      if (!pedalHolds) {
        const std::uint8_t layer = overlayVoiceOfTrack_[cue.track];
        if (layer != kNoOverlayVoice && layer < chip::spu::kVoiceCount) {
          chip_.voices[layer].keyOff();
        }
      }
      if (!pedalHolds) ++notesEnded_;
      break;
    }

    case CueKind::Volume: {
      // Volume x Expression, then scaled to the chip's unity. AKAO's 0xA3 and 0xA8 are separate
      // controllers that multiply, as MIDI CC7 and CC11 do; treating them as one value that the
      // later event overwrites is wrong. Both arrive in every Volume cue.
      const std::int32_t volume = std::clamp(cue.a, 0, 127);
      const std::int32_t expression = std::clamp(cue.b, 0, 127);
      const double combined = static_cast<double>(volume) / 127.0 *
                              (static_cast<double>(expression) / 127.0);
      gainOfTrack_[cue.track] = static_cast<std::int32_t>(combined * kVolumeUnity);

      // AND THE VOICE THAT IS ALREADY SOUNDING.
      //
      // Setting the gain alone only affects the NEXT note-on: the volume is latched into the voice when
      // it starts. So a volume or expression change during a HELD note did nothing at all, and that is
      // why 0xA9 ExpressionFade - the opcode behind every fade in the game - was inaudible. The cue build
      // emitted the whole ramp and the render filed it away.
      //
      // MEASURED, after three rounds of getting this wrong by reasoning: a note with a fade to silence
      // and the same note without one were IDENTICAL TO THE DIGIT, 5094 / 5093 / 5092 / 5091. The cue
      // build was confirmed to be emitting 64 Volume cues (127 -> 0 over 96 ticks) with a temporary
      // print, which left the render as the only place the ramp could be lost.
      //
      // The same arithmetic the note-on path uses, and the base volumes are updated with it so a tremolo
      // modulates from the faded level rather than from the level the note started at.
      // This case used to index `chip_.voices[cue.track]` directly instead of using the `voiceIndex`
      // already resolved at the top of apply(). That is equivalent ONLY while `voiceOfTrack_` is the
      // identity - which it is, seeded at line 180 - so it was correct and silently fragile. The
      // multi-voice work (docs/22 3.4) is exactly what stops the mapping being the identity, so this
      // uses the resolved index now rather than adding a second copy of the same lookup.
      if (voiceIndex < chip_.voices.size()) {
        const std::int32_t pan = panOfTrack_[cue.track];
        const double leftGain = pan <= 64 ? 1.0 : static_cast<double>(127 - pan) / 63.0;
        const double rightGain = pan >= 64 ? 1.0 : static_cast<double>(pan) / 64.0;
        // VELOCITY STAYS IN THE PRODUCT: this voice's own f(vel)/f(127) rides every Volume
        // write under the lane, the oracle's VOLL = f(vel)·f(vol)·f(expr)/f(127)² shape —
        // a fade re-scales the note, it does not erase its velocity. Lane off (or a voice
        // never keyed under it) the factor is unity and the arithmetic below is unchanged.
        const double velFactor =
            noteVelocityLane_ && voiceIndex < velocityOfVoice_.size()
                ? velocityScalar(velocityOfVoice_[voiceIndex])
                : 1.0;
        auto& soundingVoice = chip_.voices[voiceIndex];
        soundingVoice.volumeLeft.level = std::clamp(
            static_cast<std::int32_t>(static_cast<double>(gainOfTrack_[cue.track]) * velFactor * leftGain),
            0, kVolumeUnity);
        soundingVoice.volumeRight.level = std::clamp(
            static_cast<std::int32_t>(static_cast<double>(gainOfTrack_[cue.track]) * velFactor * rightGain),
            0, kVolumeUnity);
        voiceBaseLeft_[cue.track] = soundingVoice.volumeLeft.level;
        voiceBaseRight_[cue.track] = soundingVoice.volumeRight.level;
      }
      // POLYPHONIC TRACKS (FFX): a fade or expression change must move EVERY
      // note the track is holding, not just the newest. The chord's four
      // held voices all take the same gain — the same arithmetic the single
      // write above uses, applied to each entry in the active list.
      if (polyphonicTracks_ && cue.track < activeNotesOfTrack_.size()) {
        const std::int32_t pan = panOfTrack_[cue.track];
        const double leftGain = pan <= 64 ? 1.0 : static_cast<double>(127 - pan) / 63.0;
        const double rightGain = pan >= 64 ? 1.0 : static_cast<double>(pan) / 64.0;
        for (const auto& held : activeNotesOfTrack_[cue.track]) {
          if (held.voice >= chip_.voices.size()) continue;
          // EACH HELD NOTE KEEPS ITS OWN VELOCITY: the chord's notes may have been keyed
          // at different velocities, and the fade scales every one by its own factor.
          const double heldVel =
              noteVelocityLane_ && held.voice < velocityOfVoice_.size()
                  ? velocityScalar(velocityOfVoice_[held.voice])
                  : 1.0;
          auto& other = chip_.voices[held.voice];
          other.volumeLeft.level = std::clamp(
              static_cast<std::int32_t>(static_cast<double>(gainOfTrack_[cue.track]) * heldVel * leftGain),
              0, kVolumeUnity);
          other.volumeRight.level = std::clamp(
              static_cast<std::int32_t>(static_cast<double>(gainOfTrack_[cue.track]) * heldVel * rightGain),
              0, kVolumeUnity);
        }
      }
      // AND THE SECOND LAYER. `applyOverlayBalance` recomputes BOTH voices from the track's gain and the
      // 0xF6 balance, so with a layer open this one call is the whole of what the split needs - and it is
      // CALLED rather than the arithmetic repeated here, because this file has already been bitten once by
      // the same gain working existing in two places (see the long comment above).
      if (overlayOnOfTrack_[cue.track]) applyOverlayBalance(cue.track);
      break;
    }
    case CueKind::Pan: {
      // A PAN IS A VOICE-REGISTER WRITE, NOT A VALUE LATCHED AT KEY-ON, and it is applied here for that
      // reason as well as for the ordering fix above it. Storing the track's pan alone was enough for the
      // NEXT note and did nothing to a note already sounding, so a `0xAB PanFade` (which the Player emits
      // as a run of Pan cues) never moved the note it was fading, and the `0xAA` written immediately before
      // a `Note` was still applied after the note had latched the old pan: The Final Battle's L/R bounce
      // arrived one note late, which is the user's "it bounces out of order". This mirrors the Volume case
      // below, including the modulation bases, because a tremolo or pan LFO recomputes both sides from them.
      panOfTrack_[cue.track] = std::clamp(cue.a, 0, 127);
      const std::int32_t pan = panOfTrack_[cue.track];
      const double leftGain = pan <= 64 ? 1.0 : static_cast<double>(127 - pan) / 63.0;
      const double rightGain = pan >= 64 ? 1.0 : static_cast<double>(pan) / 64.0;
      const std::int32_t gain = gainOfTrack_[cue.track];
      // VELOCITY FACTOR PER VOICE (lane): each side() call folds the voice's own
      // f(vel)/f(127), so a pan write keeps the note's velocity exactly as Volume does.
      // Default 1.0 = the pre-velocity arithmetic, which is what every lane-off session gets.
      const auto side = [gain](double scale, double vel = 1.0) {
        return std::clamp(static_cast<std::int32_t>(static_cast<double>(gain) * vel * scale), 0,
                          kVolumeUnity);
      };
      if (voiceIndex < chip_.voices.size()) {
        auto& sounding = chip_.voices[voiceIndex];
        const double vf =
            noteVelocityLane_ && voiceIndex < velocityOfVoice_.size()
                ? velocityScalar(velocityOfVoice_[voiceIndex])
                : 1.0;
        sounding.volumeLeft.level = side(leftGain, vf);
        sounding.volumeRight.level = side(rightGain, vf);
        voiceBaseLeft_[cue.track] = sounding.volumeLeft.level;
        voiceBaseRight_[cue.track] = sounding.volumeRight.level;
      }
      // POLYPHONIC TRACKS (FFX): a pan change moves every held note of the
      // track, same as Volume — each with its own velocity factor.
      if (polyphonicTracks_ && cue.track < activeNotesOfTrack_.size()) {
        for (const auto& held : activeNotesOfTrack_[cue.track]) {
          if (held.voice >= chip_.voices.size()) continue;
          const double heldVel =
              noteVelocityLane_ && held.voice < velocityOfVoice_.size()
                  ? velocityScalar(velocityOfVoice_[held.voice])
                  : 1.0;
          auto& other = chip_.voices[held.voice];
          other.volumeLeft.level = side(leftGain, heldVel);
          other.volumeRight.level = side(rightGain, heldVel);
        }
      }
      // THE ALTERNATE VOICE THE TRACK ALTERNATES ONTO (0xF8) holds the note that is sounding from the
      // OTHER side of the pair, so it gets the same two levels and its own modulation bases.
      const std::uint8_t alt = alternateVoiceOfTrack_[cue.track];
      if (alt != kNoAlternateVoice && alt < chip::spu::kVoiceCount) {
        auto& alternate = chip_.voices[alt];
        alternate.volumeLeft.level = side(leftGain);
        alternate.volumeRight.level = side(rightGain);
        altVoiceBaseLeft_[cue.track] = alternate.volumeLeft.level;
        altVoiceBaseRight_[cue.track] = alternate.volumeRight.level;
      }
      if (overlayOnOfTrack_[cue.track]) applyOverlayBalance(cue.track);
      break;
    }
    case CueKind::Vibrato:
    case CueKind::VibratoOff:
    case CueKind::Tremolo:
    case CueKind::TremoloOff:
    case CueKind::VibratoDepth:
    case CueKind::TremoloDepth:
    case CueKind::PitchSlide:
    case CueKind::PanLfo:
    case CueKind::PanLfoOff:
    case CueKind::PanLfoDepth:
    case CueKind::SdspVibratoFade:
    case CueKind::Tuning:
    case CueKind::Reverb:
      applyModulationCue(cue);
      break;
    case CueKind::Drum:
      drumKitOfTrack_[cue.track] = cue.a;
      break;
    case CueKind::Tempo:
      break;
    // FF9's reserved-voice state (docs/82 §82.2.8). It is positional state, like the reverb and the
    // modulation, so a seek restores it by replaying these cues — see resetToFrame.
    case CueKind::ReservedVoices: {
      if (cue.a == 0x10) {
        reservedVoiceStart_ =
            static_cast<std::uint8_t>(std::clamp<std::int32_t>(cue.b, 0, chip::spu::kVoiceCount));
      } else if (cue.a == 0x11) {
        reservedVoiceStart_ = 0;
      } else if (cue.track < 32) {
        const std::uint64_t bit = std::uint64_t{1} << cue.track;
        if (cue.a == 0x1D) {
          reservedVoicePermission_ |= bit;
        } else if (cue.a == 0x1E) {
          reservedVoicePermission_ &= ~bit;
        }
      }
      break;
    }
    // THE HARDWARE REGISTERS. NON and PMON are one bit per VOICE, and the driver's command names a
    // TRACK, so the bit is the track's voice. Bit 0 of PMON is ignored on hardware - voice 0 has no
    // predecessor to be modulated by - and the chip drops it too, so a 0xC6 on track 1 is a no-op
    // rather than a wrong bit.
    case CueKind::NoiseOn:
      // THE TRACK'S MASK IS RECORDED EVEN WITH NO VOICE. The driver's command names a TRACK and the chip
      // register is one bit per VOICE; the bit is written here when the track has a voice and re-applied
      // by applyDynamicVoiceMasks when the next note is granted one, so a 0xC4 in a gap is not lost.
      if (cue.track < noiseOfTrack_.size()) noiseOfTrack_[cue.track] = true;
      if (hasVoice) {
        noiseMask_ |= 1ull << voiceIndex;
        chip_.setNoiseMask(noiseMask_);
      }
      break;
    case CueKind::NoiseOff:
      if (cue.track < noiseOfTrack_.size()) noiseOfTrack_[cue.track] = false;
      if (hasVoice) {
        noiseMask_ &= ~(1ull << voiceIndex);
        chip_.setNoiseMask(noiseMask_);
      }
      break;
    case CueKind::PitchModOn:
      if (cue.track < pitchModOfTrack_.size()) pitchModOfTrack_[cue.track] = true;
      if (hasVoice) {
        pitchModMask_ |= 1ull << voiceIndex;
        chip_.setPitchModulationMask(pitchModMask_);
      }
      break;
    case CueKind::PitchModOff:
      if (cue.track < pitchModOfTrack_.size()) pitchModOfTrack_[cue.track] = false;
      if (hasVoice) {
        pitchModMask_ &= ~(1ull << voiceIndex);
        chip_.setPitchModulationMask(pitchModMask_);
      }
      break;
    case CueKind::NoiseClock:
      // CHIP-WIDE, not per-voice: SPUCNT bits 8..13. One track setting it changes the generator for
      // every noise voice, which is what the register does.
      //
      // TWO ENCODINGS, ONE REGISTER. An FF7 song's `0xAC` operand is the PSX clock. A converted SNES song's
      // operand sets bit 7 and carries the S-DSP's own FLG.NCK in the low five bits (see
      // `akseq/chip/snes_noise.h`): the PSX clock grid cannot reach 500 Hz or 1000 Hz within five
      // semitones, so the model keeps the APU's clock and the generator runs at the APU's rate. That is the
      // noise MODULATOR's timbre in songs like `999 Voice of Lavos`, where voice 0 runs NON=1 and PMON
      // modulates voice 1 with it.
      if (cue.a >= 0 && (cue.a & 0x80) != 0) {
        chip_.setSnesNoiseRate(chip::snesNoiseRateHz(static_cast<std::uint32_t>(cue.a & 0x1F)));
      } else {
        chip_.setNoiseClock(static_cast<std::uint32_t>(cue.a));
      }
      break;
    case CueKind::Adsr: {
      // NO BANK IS REQUIRED. This used to `break` when no bank was loaded, which silently dropped every
      // sequence ADSR event in a bank-less render -- the preview path the app uses when no FF7 image is
      // open. The sequence shapes its own envelope; the bank only supplies the default fields.
      auto& fields = adsrOfTrack_[cue.track];
      if (!adsrOverrideOfTrack_[cue.track]) {
        // The first edit of this stretch starts from whatever the voice is holding NOW, so a one-field
        // command such as `0xAD AdsrAttackRate` changes that field and leaves the rest of the loaded
        // envelope alone -- which is the driver's own behaviour and what the bank path gets by seeding
        // the fields from the articulation at the program change.
        const std::size_t currentVoice = voiceOfTrack_[cue.track];
        if (currentVoice < chip_.voices.size()) {
          fields = fieldsFromRegister(chip_.voices[currentVoice].adsrRegister);
        }
        adsrOverrideOfTrack_[cue.track] = true;
      }
      switch (cue.a) {
        case 0xB3:  // Reset ADSR
          if (bank_ && !bank_->empty()) {
            fields = bank_->articulations[programOfTrack_[cue.track]].adsrFields;
          } else {
            const std::size_t resetVoice = voiceOfTrack_[cue.track];
            if (resetVoice < chip_.voices.size()) {
              fields = fieldsFromRegister(chip_.voices[resetVoice].adsrRegister);
            }
          }
          adsrOverrideOfTrack_[cue.track] = false;
          break;
        case 0xB0:  // Decay Rate (low byte) and Sustain Level (high byte)
          fields[1] = static_cast<std::uint8_t>(cue.b & 0x0F);
          fields[2] = static_cast<std::uint8_t>((cue.b >> 8) & 0x0F);
          break;
        case 0xAD: fields[0] = static_cast<std::uint8_t>(cue.b & 0x7F); break;
        case 0xAE: fields[1] = static_cast<std::uint8_t>(cue.b & 0x0F); break;
        case 0xAF: fields[2] = static_cast<std::uint8_t>(cue.b & 0x0F); break;
        case 0xB1: fields[3] = static_cast<std::uint8_t>(cue.b & 0x7F); break;
        case 0xB2: fields[4] = static_cast<std::uint8_t>(cue.b & 0x7F); break;
        case 0xB7: fields[5] = static_cast<std::uint8_t>(cue.b); break;
        case 0xBB: fields[6] = static_cast<std::uint8_t>(cue.b); break;
        case 0xBF: fields[7] = static_cast<std::uint8_t>(cue.b); break;
        default: break;
      }
      // Stored only; the register is composed at note-on.
      //
      // EXCEPT WHEN THE NOTE IS ALREADY SOUNDING: THE HARDWARE APPLIES THE WRITE IMMEDIATELY (2026-10-27).
      // The old sentence here was an assumption ("changing a sounding note's envelope mid-flight would
      // restart its attack") and it cost the reported Quiet Beach ADSR. That song's $1F80 page is the
      // NEUTRAL pair for every program, so its envelopes exist only as sequence commands: on the slot-2
      // tracks the sustain-rate command arrives 12 ticks AFTER the note-on (measured with
      // tools/ff6_spc_dump: track 0 tick 64 note / tick 76 `$E0`), and because it was stored without ever
      // reaching the voice, every Quiet Beach note held on the neutral envelope instead of the shaped one.
      // An S-DSP ADSR register write changes the RATE of the current segment; it does not reset the level
      // or restart the attack, so applying it here is the hardware behaviour, not a retrigger. The chip
      // primitive used is `configure` + `updateRamp` (which touch reg/ramp only), NOT `keyOn`.
      {
        const std::size_t currentVoice = voiceOfTrack_[cue.track];
        if (currentVoice < chip_.voices.size() && chip_.voices[currentVoice].envelope.isOn()) {
          auto& sounding = chip_.voices[currentVoice];
          sounding.adsrRegister = adsrFromFields(fields.data());
          sounding.envelope.configure(sounding.adsrRegister);
          sounding.envelope.updateRamp();
        }
      }
      break;
    }
  }

  // A MUTED MODULATOR THAT A CUE JUST WROTE LEVELS FOR IS SILENCED AGAIN. The cues above (Volume, Pan, the
  // overlay balance, a note-on) write voice levels from the song's own state; for a modulator the track must
  // stay silent while still running, so the zero is enforced after every cue it receives.
  if (cue.track < voiceOfTrack_.size() && isTrackMuted(cue.track) && trackFeedsCarrier(cue.track)) {
    silenceTrackLevels(cue.track);
  }
}

void Player::resetToLoopStart() noexcept {
  // AND THE SONG IS NOT FINISHED ANY MORE. `finished_` is an atomic the front end reads to stop its transport,
  // and a wrap that left it set would stop playback on the one hand while the render continued on the other.
  // The end-of-song guard no longer sets it for a looping song, but clearing it here keeps the wrap correct on
  // its own terms rather than by the guard's grace.
  finished_.store(false, std::memory_order_relaxed);
  resetToFrame(loopStartFrame_);
}

void Player::primeAtFrame(std::uint64_t frame) noexcept {
  if (frame > totalFrames_) frame = totalFrames_;
  framesRendered_ = frame;
  // Both clocks move on a priming: the playhead is now at this position in the song, and this much of the
  // file's declared window has been used up. Moving only the cue cursor would make the fade start at the
  // wrong moment after a seek, which is a way to make the ending depend on where the user clicked.
  elapsedFrames_ = frame;
  finished_ = false;
  // Leaving the loop sequence resets the wrap count: it counts how many times playback has come round since
  // the playhead was last placed. (A sounding handover restores the outgoing Player's count afterwards.)
  loopCount_ = 0;
  resetToFrame(frame);
}

void Player::applySeek(std::int32_t tick) noexcept {
  if (tick < 0) tick = 0;
  // Through the tempo map, not by multiplying: with a tempo change in the song, "seconds per tick" is not one
  // number, so a multiplication would land the playhead somewhere the user did not click.
  primeAtFrame(frameAtTick(tick));
}

bool Player::handoverSoundingStateFrom(Player& donor, std::uint64_t frame) noexcept {
  if (&donor == this) return false;
  // THE SAME PERFORMANCE LAYOUT, OR NO HANDOVER. Each of these is a refusal rather than an approximation for
  // the reason spelled out in the header: carrying voices across a layout they do not belong to is worse than
  // the momentary silence this call exists to remove.
  if (tracks_ != donor.tracks_) return false;
  if (dynamicAllocation() || donor.dynamicAllocation()) return false;
  if (polyphonicTracks_ || donor.polyphonicTracks_) return false;
  if (useSpu2Reverb_ != donor.useSpu2Reverb_) return false;
  if ((spu2Reverbs_ == nullptr) != (donor.spu2Reverbs_ == nullptr)) return false;
  if (snesEchoModelPresent_ != donor.snesEchoModelPresent_) return false;
  if (snesEchoAllowed_ != donor.snesEchoAllowed_) return false;
  if (snesEchoModelEnabled_ != donor.snesEchoModelEnabled_) return false;

  // PRIME THE EDITED SCHEDULE AT THE FRAME THE OUTGOING PLAYER REACHED. This replays the state cues before it
  // and silences the voices; the swap below is what puts the sounding ones back.
  primeAtFrame(frame);
  // The monotonic clocks are the outgoing Player's: an edit is not a restart, so elapsed time, the loop count
  // and the last keyed note continue rather than being reset by the priming.
  elapsedFrames_ = donor.elapsedFrames_;
  loopCount_ = donor.loopCount_;

  // THE LIVE RENDER STATE, MOVED OVER. `chip_` carries the voices AND the sample RAM they point into, which is
  // why the vectors are swapped (O(1), no allocation) rather than element-copied.
  std::swap(chip_, donor.chip_);
  // The reverb and echo units keep THIS Player's configuration and take the outgoing Player's tails: an edited
  // reverb preset is audible at once, and the old tail rings out through it instead of being cut.
  reverb_.adoptTailFrom(donor.reverb_);
  snesEcho_.adoptTailFrom(donor.snesEcho_);
  if (spu2Reverbs_ != nullptr && donor.spu2Reverbs_ != nullptr) {
    std::swap(spu2Reverbs_, donor.spu2Reverbs_);
  }
  // The modulation trajectory is positional in absolute frames (vibrato/tremolo start and phase, pitch slides),
  // so the outgoing Player's continues; the pedal is positional too.
  std::swap(modulation_, donor.modulation_);
  std::swap(pedalHeldVoices_, donor.pedalHeldVoices_);
  std::swap(pedalDownOfTrack_, donor.pedalDownOfTrack_);
  std::swap(lastNoteKeyOfTrack_, donor.lastNoteKeyOfTrack_);
  std::swap(noiseSplitOfTrack_, donor.noiseSplitOfTrack_);
  std::swap(noiseZoneShiftOfTrack_, donor.noiseZoneShiftOfTrack_);
  return true;
}

void Player::resetToFrame(std::uint64_t frame) noexcept {
  // Silence everything: the loop re-triggers the section's notes, and any voice that is not
  // re-keyed would otherwise drone through the repeat.
  for (auto& voice : chip_.voices) {
    voice.on = false;
    voice.envelope = chip::spu::Envelope{};
    voice.pitchCounter = chip::spu::Pitch{};
    voice.history = chip::spu::History{};
    voice.loop = chip::spu::LoopState{};
    voice.hasSamples = false;
    // EON is per-voice state the replay below re-establishes from the `0xC2`/`0xC3` cues already
    // passed; leaving the previous pass's bits would keep a channel wet that turned dry at the loop
    // point. The per-track flags and the song-level enable are cleared with it further down.
    voice.reverbSend = false;
  }
  // AND THE OUTPUT STAGE, which is NOT per-voice: the decimation delay line, the chip clock's carried
  // remainder and the noise shift register hold samples from the pass that just ended. Without this
  // call a loop wrap replays about 0.33 ms of the previous pass - measured as 58 samples that differ
  // between a first play and a replay of the same pass, and 0 with it. As in applyRewind it resets the
  // output stage only; resetting the voices too made the replay worse, 232 samples instead of 58.
  chip_.resetRenderState();
  // THE PEDAL IS POSITIONAL TOO: the state cues replayed below re-arm it, and a held voice list from the
  // previous pass would release voices the replay has not re-keyed.
  for (auto& held : pedalHeldVoices_) held.clear();
  std::fill(pedalDownOfTrack_.begin(), pedalDownOfTrack_.end(), false);
  // THE DYNAMIC ALLOCATOR'S STATE IS POSITIONAL TOO. The grants and the per-pass held mask describe the
  // instant the playhead was at, and the FF9 cursor/permission are driver registers set by events before
  // it; both are rebuilt by the state cues replayed below and by the notes the cursor will trigger. A
  // OneToOne session leaves them alone: its fixed mapping is not positional, and re-running the on-demand
  // overlay claim would move voices under a seek.
  if (dynamicAllocation()) resetDynamicVoiceState(false);

  // Restore the per-track state that was in force AT THE LOOP POINT, not the song's initial state.
  // Half the songs loop from a point that is not tick 0, so replaying the state-setting cues up to
  // that frame is the difference between looping correctly and looping into the wrong instrument
  // at the wrong volume. Only state cues are replayed - nothing is rendered and no note is
  // triggered, because the notes will be re-triggered by the cue cursor below.
  std::fill(programOfTrack_.begin(), programOfTrack_.end(), static_cast<std::uint8_t>(0));
  std::fill(noAttackOfTrack_.begin(), noAttackOfTrack_.end(), false);
  std::fill(gainOfTrack_.begin(), gainOfTrack_.end(), kVolumeUnity);
  std::fill(panOfTrack_.begin(), panOfTrack_.end(), 64);
  std::fill(drumKitOfTrack_.begin(), drumKitOfTrack_.end(), -1);
  std::fill(alternateOnOfTrack_.begin(), alternateOnOfTrack_.end(), false);
  std::fill(nextNoteUseAlternateOfTrack_.begin(), nextNoteUseAlternateOfTrack_.end(), true);
  // The hardware register bits are per-track state too, so a seek or a wrap rebuilds them from the cues
  // up to the target frame exactly as the program and volume are. Without this a loop back to a point
  // before the 0xC6 would keep modulating on every repeat, and a noise mask would survive a seek into a
  // section that never asked for it.
  noiseMask_ = 0;
  pitchModMask_ = 0;
  chip_.setNoiseMask(0);
  chip_.setPitchModulationMask(0);
  for (auto& fields : adsrOfTrack_) {
    fields = (bank_ && !bank_->empty()) ? bank_->articulations[0].adsrFields
                                        : std::array<std::uint8_t, 8>{};
  }
  // AND THE MODULATION, which this function used to leave alone while clearing everything else - the
  // same omission applyRewind had already been fixed for ("Modulation is part of 'the song from the
  // start' too"). WHICH FIELDS THAT MATTERS FOR IS NOT UNIFORM, and it was measured rather than
  // assumed: a stale vibrato/tremolo START is `noteOn + delay`, and after a seek or a wrap BACK that
  // start lies in the future, so the LFO stays silent anyway (the seek test in
  // tests/vibrato_note_delay.cpp reads the same either way). A stale `tuning` or `pitchSlide` has no
  // start at all and applies the moment it is set, which is the audible half: section [4] measures a
  // +5.625-semitone 0xD8 still bending the note after a seek back past it (1.386x), and 1.000x with
  // this line. Clearing first makes the replay below the ONLY thing that decides the modulation state,
  // and it drops `noteOnSeconds` with it: a note-on from the previous pass is not this pass's.
  for (Modulation& m : modulation_) m = Modulation{};
  songReverbEnabled_ = false;
  std::fill(reverbOnOfTrack_.begin(), reverbOnOfTrack_.end(), false);
  setReverbEnabled(false);
  std::size_t index = 0;
  while (index < cues_.size() && cues_[index].frame < frame) {
    const Cue& cue = cues_[index];
    switch (cue.kind) {
      case CueKind::Program:
      // THE OVERLAY LAYER IS POSITIONAL STATE TOO. Leaving it out here would repeat the fault this
      // function has already been fixed for twice - see the two comments above about Modulation and the
      // hardware registers. Without these three cases, a seek INTO Anxious Heart past its tick-0 `0xF4`
      // would leave the string tracks single-layered and sitting on the wrong balance, because the layer
      // only comes into existence when the cue is replayed and a seek starts from the sequence's state
      // rather than from the cues that already went past.
      case CueKind::OverlayOn:
      case CueKind::OverlayOff:
      case CueKind::OverlayBalance:
      case CueKind::AlternateVoiceOn:
      case CueKind::AlternateVoiceOff:
        apply(cue);
        break;
      case CueKind::Adsr:
      case CueKind::Drum:
      case CueKind::Volume:
      case CueKind::Pan:
      case CueKind::Tempo:
      // The hardware registers belong with the other replayed state, for the same reason: they are
      // registers in force at a POSITION, so a seek has to restore the ones set before it.
      case CueKind::NoiseOn:
      case CueKind::NoiseOff:
      case CueKind::PitchModOn:
      case CueKind::PitchModOff:
      case CueKind::NoiseClock:
      // The FF9 reserved-voice cursor and permission are driver registers in exactly the same sense: a
      // seek past an `FE 10` has to restore the cursor that was in force where it landed, or the notes
      // after the seek allocate against the song's opening state.
      case CueKind::ReservedVoices:
        apply(cue);
        break;
      case CueKind::Vibrato:
      case CueKind::VibratoOff:
      case CueKind::Tremolo:
      case CueKind::TremoloOff:
      case CueKind::VibratoDepth:
      case CueKind::TremoloDepth:
      case CueKind::PitchSlide:
      case CueKind::PanLfo:
      case CueKind::PanLfoOff:
      case CueKind::PanLfoDepth:
      case CueKind::SdspVibratoFade:
      case CueKind::Tuning:
      case CueKind::Reverb:
        applyModulationCue(cue);
        break;
      case CueKind::NoteOn:
      case CueKind::NoteOff:
        break;  // replay state only; the section's notes fire from the cursor
      default:
        // ALTERNATE VOICE CUES LAND HERE, AND THIS BRANCH EXISTS BECAUSE THE ENUM DECLARES THEM.
        //
        // `CueKind::AlternateVoiceOff` and `AlternateVoiceOn` are in the enum but NOTHING produces or handles
        // them: they appear in no switch and in no producer anywhere in `core/`. That is a half-wired feature,
        // and with `/we4062` a switch that does not name every enumerator is a BUILD ERROR here, so the tree did
        // not compile at all until this branch was added.
        //
        // An explicit `default` rather than the two named cases ON PURPOSE: it keeps compiling if more
        // enumerators are added, which is the opposite of what `/we4062` is for. If the alternate-voice feature
        // is finished, replace this with the two named cases and handle them — that is the point at which the
        // warning becomes useful again, and this comment is the note that says so.
        break;
    }
    ++index;
  }
  nextCue_ = index;
}

void Player::render(std::int16_t* interleaved, std::size_t frames) noexcept {
  // A seek supersedes a rewind: applying both would place the playhead twice, and the second one
  // would win for reasons the user cannot see.
  if (seekRequested_.exchange(false, std::memory_order_relaxed)) {
    rewindRequested_.store(false, std::memory_order_relaxed);
    applySeek(seekRequestTick_.load(std::memory_order_relaxed));
  } else if (rewindRequested_.exchange(false, std::memory_order_relaxed)) {
    applyRewind();
  }

  // A MUTE MUST SILENCE WHAT IS ALREADY SOUNDING, NOT ONLY THE NEXT NOTE.
  //
  // `isTrackMuted` is consulted when a NoteOn cue is applied, so a mask that arrives during a HELD note
  // left that note at full level until its own note-off. MEASURED (tests/mute_solo.cpp): soloing a track
  // while another track held its note left the muted track contributing +41.5% over the soloed track's
  // own RMS in 12 of 12 quarter-seconds of the window, i.e. for the whole note - which is exactly what
  // "solo doesn't work" sounds like on any pad or string line. The app's mask and hit-test were checked
  // and are correct; this was the place the mask was lost.
  //
  // A KEY-OFF, not a zeroed level: the voice's own ADSR release does the fading, so the mute is
  // click-free by construction rather than by a fade written for this one case. It is applied when the
  // MASK CHANGES rather than every call, and only to the tracks that just became muted, so unmuting
  // costs nothing and a track muted before the note is still handled by the NoteOn check.
  {
    const std::uint64_t mask = mutedTracks();
    if (mask != muteMaskApplied_) {
      const std::uint64_t changed = mask ^ muteMaskApplied_;
      for (std::size_t t = 0; t < voiceOfTrack_.size() && t < 64; ++t) {
        if ((changed & (std::uint64_t{1} << t)) == 0) continue;
        const bool nowMuted = (mask & (std::uint64_t{1} << t)) != 0;
        if (!nowMuted) {
          // A modulator that comes back gets its song levels straight back (its voice was never unkeyed).
          if (trackFeedsCarrier(t)) restoreTrackLevels(t);
          continue;
        }
        if (trackFeedsCarrier(t)) {
          // SILENCED, NOT KEYED OFF: the envelope and the sample keep running so PMON keeps its input.
          silenceTrackLevels(t);
          continue;
        }
        const std::size_t voiceIndex = voiceOfTrack_[t];
        if (voiceIndex < chip::spu::kVoiceCount) chip_.voices[voiceIndex].keyOff();
      }
      muteMaskApplied_ = mask;
    }
  }

  // A ring-out request, applied BEFORE the end check so the extra frames exist for it. The voices are
  // released and the render's end is pushed out: their ADSR releases run and the reverb decays into the
  // tail instead of the device being stopped under a sound that is still going.
  //
  // It EXTENDS totalFrames_ rather than special-casing the render, which leaves the end-of-song
  // behaviour above untouched - a song that simply finishes still ends in silence, as it must.
  //
  // (The reverb BYPASS used to be applied here, once per call. It is applied per chunk instead, just
  // before the reverb is processed - see the block in the render loop for why.)

  if (ringOutRequested_.exchange(false, std::memory_order_relaxed)) {
    // THE DRY SIGNAL STOPS NOW; ONLY THE REVERB TAILS.
    //
    // This used to call keyOff() and nothing else, which starts each voice's own ADSR RELEASE - and these
    // samples have releases measured in seconds, so a stop faded the notes out over that long. The user
    // asked for the REVERB to ring out, not the notes: "stopping a song keeps it playing for a few
    // seconds before it stops."
    //
    // Zeroing the voice levels silences the dry signal at once. The reverb's tail is ALREADY IN ITS OWN
    // BUFFER, so it decays into the extended frames on its own - and that is the part that was asked for.
    // KEY OFF, AND LET THE ADSR RELEASE DO ITS JOB.
    //
    // This was briefly changed to zero the voice levels outright, on a MISDIAGNOSIS: the report was "it
    // keeps playing for a few seconds", which sounded like a slow release. The user corrected it - "the
    // notes ringing out using their release in the ADSR would work too, it's just the sound didn't act
    // like key offs, they acted like it clicked quiet then continued playing, then abruptly stopped".
    //
    // THAT IS A DIFFERENT BUG AND IT WAS NEVER IN THIS LOOP. The notes were released, kept sounding
    // through their release, and then THE DEVICE WAS STOPPED ON A WALL-CLOCK TIMER by the application -
    // which cut whatever was still ringing. Zeroing the levels made it worse by adding the click.
    //
    // So: release the voices here, and let the ring-out run until the RENDER says it has finished rather
    // than until a clock says so.
    // STOP THE MUSIC, NOT JUST THE SOUNDING NOTES.
    //
    // Releasing the voices was not enough, and the user heard exactly why: "it basically played music for
    // 3 seconds after you hit stop, and then stopped." The CUE STREAM kept running, so the next note
    // fired a moment later and the song simply carried on. A ring-out that only mutes what is currently
    // sounding is not a stop.
    //
    // Jumping the cue cursor past the end is what actually stops it. The voices are released below and
    // the reverb decays into the extended frames, which is the tail that was asked for - and no new cue
    // can arrive to interrupt it. A seek or a rewind resets the cursor, so pause-then-resume still works.
    nextCue_ = cues_.size();
    for (auto& voice : chip_.voices) {
      voice.keyOff();
    }
    const double seconds = ringOutSeconds_.load(std::memory_order_relaxed);
    if (seconds > 0.0 && sampleRate_ > 0) {
      const auto extra = static_cast<std::uint64_t>(seconds * static_cast<double>(sampleRate_));
      if (elapsedFrames_ + extra > totalFrames_) totalFrames_ = elapsedFrames_ + extra;
      ringOutActive_.store(true, std::memory_order_relaxed);
      finished_.store(false, std::memory_order_relaxed);
    }
  }

  // Past the end of the song: silence. Rendering the decaying voices further would leave a drone
  // hanging on the last chord, which is exactly what "the song ended" must not sound like.
  //
  // Measured against ELAPSED frames: the window is how long the file says to play, and a loop must not
  // be able to postpone the end of the song for ever.
  //
  // A LOOPING SONG HAS NOT ENDED WHEN ITS FIRST PASS HAS, AND THAT IS THE USER'S BUG: "certain sequences are
  // not looping when they should". `elapsedFrames_` is the monotonic PLAYED clock and the loop deliberately
  // does not rewind it -- only `framesRendered_`, the cue timeline, is rewound by `loopEndFrame_ -
  // loopStartFrame_` in the wrap below -- so one pass in this guard fired and every later `render` call took
  // the silence path. The song looped once and then played nothing at all, for ever.
  //
  // MEASURED on `303 The Fierce Battle` (song 44, the one that names the 7thpulse sample): at t=70 s
  // `loops=1, finished=1, cues=4642` and `cues` never moved again; every one of the eight voices had note
  // onsets in the first pass and ZERO after the wrap. The user hears a song that stops instead of looping.
  //
  // A LOOP STILL CANNOT RUN FOR EVER IN AN EXPORTED FILE: the wrap itself tests
  // `elapsedFrames_ + done < loopLimit`, and `loopLimit` is the declared window when there is one, so a file
  // with a length tag ends exactly when it said it would. Only the untagged case -- a ROM song played in the
  // app -- loops without end, which is what looping means.
  if (songEnded()) {
    std::memset(interleaved, 0, frames * 2 * sizeof(std::int16_t));
    framesRendered_ += frames;
    elapsedFrames_ += frames;
    finished_ = true;
    return;
  }

  std::size_t done = 0;
  // THE CUE-TIMELINE CURSOR FOR THIS BUFFER (audit CORE-05). It is advanced by each rendered chunk and
  // rewound on a loop wrap, unlike `framesRendered_`, which is only written at the end of the call.
  // Using `framesRendered_ + done` in the wrap test subtracted the loop length from the START-OF-CALL
  // value: a single call that crossed the loop end (renderPcm renders the whole song in one call)
  // underflowed the uint64, and after the wrap the overshoot was added twice because `resetToLoopStart`
  // set the cursor to the loop start while `done` still carried the whole buffer.
  std::uint64_t cueCursor = framesRendered_;
  // The ELAPSED frame this buffer starts at. Monotonic, so it is the same whether the caller renders
  // the whole song in one call or a thousand frames at a time - which is the property the export
  // depends on.
  const std::uint64_t bufferStart = elapsedFrames_;

  while (done < frames) {
    // Loop the song's counted loop. Checked at the top of each chunk so the wrap lands on a cue
    // boundary and the section re-enters exactly where the driver would: rewind by one loop length,
    // which keeps any overshoot, then restore the state that was in force at the loop point.
    // The loop only runs inside the declared window, measured on the ELAPSED clock: past it the song
    // is fading, and wrapping back would contradict the file's own length tag.
    const std::uint64_t loopLimit =
        (windowLengthFrames_ > 0 && !windowSuppressedForLoop())
            ? windowLengthFrames_
            : ~static_cast<std::uint64_t>(0);
    if (loopEnabled_ && loopEndFrame_ > loopStartFrame_ &&
        elapsedFrames_ + done < loopLimit && cueCursor >= loopEndFrame_) {
      // KEEP THE OVERSHOOT: the section re-enters at the loop start plus however far past the loop end
      // this chunk already is. `resetToLoopStart` restores the voice/cue state and sets the cursor to
      // the loop start; the cursor is then re-seated with the overshoot, and the rest of this buffer
      // renders from there.
      const std::uint64_t overshoot = cueCursor - loopEndFrame_;
      ++loopCount_;
      resetToLoopStart();
      cueCursor = static_cast<std::uint64_t>(loopStartFrame_) + overshoot;
      framesRendered_ = cueCursor;
      continue;
    }
    const std::uint64_t current = cueCursor;
    // THE DRIVER'S 0x7FFF STAMP IS PER PASS. docs/78 §78.2.7 / docs/82 §82.2.6: an allocation stamps
    // 0x7FFF and the next ageing pass replaces it with the live ENVX. Our cue batch IS the pass, so the
    // held mask is cleared here, before this batch's onsets: a voice granted earlier in the SAME batch is
    // neither free nor stealable even though its envelope is still 0 because it was keyed on a moment ago.
    if (dynamicAllocation()) dynamicHeld_ = 0;
    while (nextCue_ < cues_.size() && cues_[nextCue_].frame <= current) {
      apply(cues_[nextCue_]);
      // RECORD AFTER APPLYING, and with `current` rather than the cue's own frame: `apply` has just written
      // the voice registers the trace reports, and `current` is the frame the render is at. The two differ
      // only by the within-chunk offset, which is bounded by the chunk and is reported as what it is.
      recordCue(cues_[nextCue_], current);
      ++nextCue_;
      ++cuesApplied_;
    }
    // ---- THE LAYER PASS, AFTER THE FRAME'S CUES ---------------------------------------------------
    //
    // WHY IT IS HERE RATHER THAN INSIDE THE NOTE-ON. The cue sort is track-major, so a layer keyed
    // inline interleaves with the other tracks' notes and produces primaries 0,2,4,6,8 with layers
    // 1,3,5,7,9. MEASURED against PSF-SPU-Player's MCP, Anxious Heart's opening chord is primaries 0-4
    // and layers 5-9 - all five primaries taken BEFORE any layer - and this pass is what produces that:
    // by the time it runs every note-on of the frame has claimed its primary, so the layers take the
    // next five free voices, and tracks 6-15 pick up 10-19 when they eventually sound.
    for (std::size_t t = 0; t < pendingLayerKey_.size(); ++t) {
      const std::int32_t layerKey = pendingLayerKey_[t];
      if (layerKey < 0) continue;
      pendingLayerKey_[t] = -1;
      if (!overlayOnOfTrack_[t]) continue;
      std::size_t layer = overlayVoiceOfTrack_[t];
      if (layer == kNoOverlayVoice || layer >= hardwareVoiceCeiling_) {
        layer = chip::spu::kVoiceCount;
        for (std::size_t v = 0; v < hardwareVoiceCeiling_; ++v) {
          if (voiceIsFree(v)) {
            layer = v;
            break;
          }
        }
        if (layer >= chip::spu::kVoiceCount) {
          // NO FREE VOICE: counted, not silent, exactly as the overlay cue path counts it.
          ++overlayVoicesRefused_;
          continue;
        }
        overlayVoiceOfTrack_[t] = static_cast<std::uint8_t>(layer);
      }
      std::int32_t primaryGain = 0;
      std::int32_t secondaryGain = 0;
      overlayGains(t, &primaryGain, &secondaryGain);
      const std::int32_t pan = panOfTrack_[t];
      const double leftGain = pan <= 64 ? 1.0 : static_cast<double>(127 - pan) / 63.0;
      const double rightGain = pan >= 64 ? 1.0 : static_cast<double>(pan) / 64.0;
      auto& layerVoice = chip_.voices[layer];
      if (bank_ && !bank_->empty()) {
        const std::size_t art = overlayProgramOfTrack_[t];
        if (art >= bank_->articulationCount()) continue;
        const AkaoArticulation& a = bank_->articulations[art];
        const std::uint32_t startAddr =
            (noAttackOfTrack_[t] && a.spuLoop >= a.spuStart) ? a.spuLoop : a.spuStart;
        layerVoice.startBlock = static_cast<std::uint16_t>(startAddr / 16u);
        layerVoice.configure(a.adsr);
        layerVoice.pitch = bank_->pitchFor(layerKey, art, sampleRate_);
        applyVoiceStepLimit(layerVoice, a.storedRateHz);
        layerVoice.loop.repeatAddress = a.spuLoop / 16u;
      } else {
        const PreviewInstrument& inst =
            previewInstruments()[static_cast<std::size_t>(overlayProgramOfTrack_[t])];
        layerVoice.startBlock = static_cast<std::uint16_t>(inst.startBlock);
        layerVoice.configure(inst.adsr);
        layerVoice.pitch = pitchFor(layerKey, inst, sampleRate_);
        applyVoiceStepLimit(layerVoice, 0);  // preview instrument: stored rate unknown
      }
      layerVoice.pitchCounter = chip::spu::Pitch{};
      layerVoice.volumeLeft.level = std::clamp(
          static_cast<std::int32_t>(static_cast<double>(secondaryGain) * leftGain), 0, kVolumeUnity);
      layerVoice.volumeRight.level = std::clamp(
          static_cast<std::int32_t>(static_cast<double>(secondaryGain) * rightGain), 0, kVolumeUnity);
      layerVoice.reverbSend = t < reverbOnOfTrack_.size() && reverbOnOfTrack_[t];
      layerVoice.keyOn(chip_.ram);
    }
    std::size_t chunk = frames - done;
    if (nextCue_ < cues_.size()) {
      const std::uint64_t next = cues_[nextCue_].frame;
      if (next > current) {
        chunk = std::min<std::size_t>(chunk, static_cast<std::size_t>(next - current));
      }
    }
    if (chunk == 0) chunk = 1;  // never spin on a cue we just applied
    // THE WET SEND BUS IS ONE CHUNK AHEAD, NOT ONE SONG AHEAD. `reverbSendBus_` is a member sized for
    // `kReverbSendChunkFrames`, so a long cue-free stretch is rendered in pieces of at most that many
    // frames. The chip is chunk-invariant (test_spu_determinism) and the reverb processes one frame at a
    // time from its own state, so this is the same audio - it just bounds the scratch buffer.
    chunk = std::min<std::size_t>(chunk, kReverbSendChunkFrames);
    // Modulation is applied once per step, and a step of a whole cue-length chunk would be slower
    // than the vibrato it is meant to produce - a 5 Hz wave sampled every 250 ms is not a wave.
    if (modulationArmed_.load(std::memory_order_relaxed) || pwmPulse_.has_value() ||
        !streamedSamples_.empty()) {
      // The step boundary is ABSOLUTE - a multiple of kModulationStep in elapsed frames, not 64
      // frames from wherever this call happened to start. Relative steps made the LFO's sample
      // points depend on how the caller chopped the render, so the exported file differed from what
      // the device played: 5,646 samples of it, in the test that caught this.
      const std::uint64_t at = elapsedFrames_ + done;
      const std::size_t toBoundary =
          static_cast<std::size_t>(kModulationStep - (at % kModulationStep));
      chunk = std::min<std::size_t>(chunk, toBoundary);
    }
    const std::uint64_t endLimit =
        windowSuppressedForLoop()
            ? (loopEnabled_ ? ~static_cast<std::uint64_t>(0) : sequenceEndFrames())
            : totalFrames_;
    if (elapsedFrames_ + done >= endLimit) {
      // Clamp the final chunk to the song's end so the tail is exact, not overrun. On the ELAPSED
      // clock, because that is the clock the end is defined on.
      const std::size_t remaining =
          static_cast<std::size_t>(endLimit - (elapsedFrames_ + done));
      chunk = std::min<std::size_t>(chunk, std::max<std::size_t>(remaining, 1));
    }
    // THE CHIP RENDERS ONE DRY MIX AND (ON THE SPU2 PROFILE) TWO WET SEND BUSES. Core 1's pointer
    // is passed only for an SPU2 session, so a PS1 render is the same four-argument call it always
    // was: no second decimator configured, no second sum accumulated, bit-identical output.
    if (useSpu2Reverb_) {
      chip::spu::render(chip_, interleaved + done * 2, chunk, reverbSendBus_.data(),
                        reverbSendBusCore1_.data());
    } else {
      chip::spu::render(chip_, interleaved + done * 2, chunk, reverbSendBus_.data());
    }
    // THE BYPASS IS RE-ASSERTED EVERY CHUNK, NOT READ ONCE PER render() CALL.
    //
    // It used to be checked once, at the top of this function, which made it a no-op for any 0xC2 the
    // music itself applies inside the same call: the cue turned the reverb back on and nothing turned
    // it off again. MEASURED by the audit, on the same sequence: with the device's own 512-frame
    // chunking, wet vs dry differs in 174142 of 176400 samples and wet+bypassed vs dry differs in 0 -
    // correct; with a SINGLE render() call, wet vs bypassed differs in 0 samples, i.e. the bypass did
    // nothing at all. The old comment claimed a press "takes effect at once instead of at the next
    // 0xC2" - true only when the caller happened to render in chunks.
    //
    // Checked HERE, after this chunk's cues have been applied and immediately before the reverb is
    // processed, the flag wins within a call as well, and it is still a live read of the atomic so a
    // press from the UI thread lands on the next chunk rather than the next render call.
    const bool soloed = reverbSoloed_.load(std::memory_order_relaxed);
    const bool bypassed = reverbBypassed_.load(std::memory_order_relaxed);
    // THE INPUT OF BOTH EFFECTS IS THE SEND BUS, NOT THE DRY MIX. On the PS1 side this is the per-voice
    // EON the report was about: a voice whose track sent `0xC3` contributes nothing here while the voices
    // that still send keep their tail. On the S-DSP side the same bus IS the hardware's EON: the SNES
    // converters emit a track's `$EA`/`$EB` as `0xC2`/`0xC3`, so a track's echo send is its own bit. With
    // every voice sending, the bus equals the dry mix sample for sample (see `chip::spu::render`).
    //
    // On the SPU2 profile there is ONE SEND BUS PER CORE (chip/spu_voice.h's `reverbSendCore1`), so
    // each core's room is fed only by that core's voices; the three branches below spell out the three
    // architectures (S-DSP echo, SPU2 per-core, PS1 unit). In every case the dry signal is added back
    // per frame and clamped, because the wet can push a loud passage past full scale and wrapping there
    // would be audible as a click rather than as clipping.
    if (n64Reverb_ != nullptr) {
      // ---- THE N64 ENGINE'S OWN REVERB (2026-11-10, docs/167 §167.5.9, docs/168 N3) -----------------
      // The input is the SAME wet-send bus the PSX branch uses: the chip summed every sending voice
      // (a track's 0xC2/0xC3 EON bit, its 0xEA depth). The module adds its wet output to the dry mix
      // in place; `soloed` renders the wet only (dry zeroed before the add) and `bypassed` feeds zeros so
      // the tail freezes rather than sounding, matching the reverb controls' contract on the PSX path.
      const bool unitRunning = soloed || (!bypassed && songReverbEnabled_);
      std::int16_t* out = interleaved + done * 2;
      const std::int16_t* send = reverbSendBus_.data();
      float* sendF = n64ReverbSend_.data();
      float* mix = n64ReverbMix_.data();
      // The song's own send amount, in the PSX depth scale the model carries (full wet = 10240). The
      // import maps a channel's N64 `reverbVol`/127 onto it, so this is the source engine's wet level.
      const float wetAmount =
          std::clamp(static_cast<float>(n64ReverbDepth_) / 10240.0f, 0.0f, 1.0f);
      const float sendScale = unitRunning ? (wetAmount / 32768.0f) : 0.0f;
      for (std::size_t f = 0; f < chunk; ++f) {
        // THE AUX SEND IS A MONO SUM, NOT THE STEREO DRY MIX (docs/200 §200.3, measured 2026-11-14). The chip's
        // send bus is pan-applied like the dry mix, so a hard-panned voice sends only into its own side's tank;
        // the source engine's AL aux bus sums the channels and drives BOTH tanks, which is exactly what spreads a
        // hard-left dry voice across the speakers. Measured consequence of the stereo send: 36 Dodongo's Cavern
        // (six tracks, all initially hard left) rendered with a COMPLETELY SILENT right channel for all ten
        // seconds through this bus (R -200 dB) while the PS1 unit's internal cross-feed gave R -43.2 dB. The AL
        // row for this system has no leak, so nothing else would ever put energy in the right tank.
        const float mono = 0.5f * (static_cast<float>(send[f * 2]) + static_cast<float>(send[f * 2 + 1])) *
                           sendScale;
        sendF[f * 2] = mono;
        sendF[f * 2 + 1] = mono;
        mix[f * 2] = soloed ? 0.0f : static_cast<float>(out[f * 2]) / 32768.0f;
        mix[f * 2 + 1] = soloed ? 0.0f : static_cast<float>(out[f * 2 + 1]) / 32768.0f;
      }
      n64Reverb_->process(sendF, mix, chunk);

      for (std::size_t f = 0; f < chunk * 2; ++f) {
        out[f] = static_cast<std::int16_t>(std::clamp(
            static_cast<int>(mix[f] * 32768.0f), -32768, 32767));
      }
    } else if (snesEcho_.present() && snesEchoAllowed_) {
      // THE S-DSP ECHO REPLACES THE PS1 REVERB ENTIRELY for a song whose model carries one AND whose
      // TARGET allows it (`snesEchoFromModel`); a PlayStation-family target falls through to the PS1
      // reverb below instead. The PS1 unit
      // above is inert for such a song (`reverbType` still indexes the table, but nothing processes it),
      // and the enabling rule is the PS1 path's: solo forces it on, bypass forces it off, otherwise the
      // song's own per-track sends decide. The SNES gain is the model's EVOL, so a track's `0xC2` only
      // routes it - it does not turn the whole effect on for the song.
      const bool echoOn = snesEchoModelEnabled_ && (soloed || (!bypassed && songReverbEnabled_));
      snesEcho_.setEnabled(echoOn);
      std::int16_t* out = interleaved + done * 2;
      const std::int16_t* send = reverbSendBus_.data();
      // THE S-DSP MAIN VOLUME LAW (docs/175 WP-G, measured against the oracle 2026-11-11). The hardware's
      // output stage is `out = MVOL * voiceSum + echoReturn`: MVOL ($0C/$1C, carried on the model) scales
      // the DRY path only, while the echo send is tapped before it and the wet return is added unscaled.
      // The chip's main volume here is the USER's trim (`options.masterGain`), never the song's MVOL, so
      // the dry has to be scaled by the snapshot's own value. That is what puts the echo at the level a
      // listener hears on the cartridge: FF6 316 The Prelude runs MVOL 63/128 (-6.16 dB), and without this
      // line its echo/dry balance measured -12.49 dB against the oracle's -6.70 dB. Solo is the wet only
      // (already unscaled), and bypass only removes the wet: the dry keeps the song's main volume either
      // way, exactly as the hardware would.
      const float dryGain = static_cast<float>(snesEcho_.mainVolume()) / 127.0f;
      for (std::size_t f = 0; f < chunk; ++f) {
        const float dryL = static_cast<float>(out[f * 2]) / 32768.0f;
        const float dryR = static_cast<float>(out[f * 2 + 1]) / 32768.0f;
        float wetL = 0.0f;
        float wetR = 0.0f;
        snesEcho_.process(static_cast<float>(send[f * 2]) / 32768.0f,
                          static_cast<float>(send[f * 2 + 1]) / 32768.0f, &wetL, &wetR);
        const float mixL = soloed ? wetL : (dryL * dryGain + wetL);
        const float mixR = soloed ? wetR : (dryR * dryGain + wetR);
        out[f * 2] = static_cast<std::int16_t>(std::clamp(
            static_cast<int>(mixL * 32768.0f), -32768, 32767));
        out[f * 2 + 1] = static_cast<std::int16_t>(std::clamp(
            static_cast<int>(mixR * 32768.0f), -32768, 32767));
      }
    } else if (useSpu2Reverb_ && spu2Reverbs_ != nullptr) {
      // ---- THE SPU2 PATH: ONE UNIT PER CORE, EACH FED ITS OWN SEND BUS ----------------------------
      //
      // The chip filled `reverbSendBus_` with the sum over core-0 voices (0..23) and
      // `reverbSendBusCore1_` with core 1's (24..47); see chip/spu_voice.h's `reverbSendCore1`.
      // Each core's room processes only its own bus and the two WET outputs are summed, which is
      // the hardware's structure (two independent reverb units). The defect this replaced was one
      // global room: core-1 voices fed core 0's reverb, so 110/221/412 got the wrong core's tail.
      //
      // ENABLING keeps the 0xC2/0xC3 command path: a track's send turns the room of ITS core on.
      // `chip_.voices[].reverbSend` is the per-voice EON bit the Player writes from those cues, so
      // "some voice in this core sends" is read off exactly the register the chip summed. A core
      // with no sending voice has an exactly-zero bus, so gating its unit off cannot change the
      // output - and it saves the work on the 89 core-0-only songs. Solo and bypass still override
      // the music, as on the PS1 path.
      bool anyCoreSend[chip::spu::kSpu2ReverbCores] = {false, false};
      for (std::size_t voice = 0; voice < chip_.voices.size(); ++voice) {
        if (chip_.voices[voice].reverbSend) {
          anyCoreSend[voice / chip::spu::kVoicesPerCore] = true;
        }
      }
      const bool reverbRunning = soloed || (!bypassed && songReverbEnabled_);
      for (std::size_t core = 0; core < spu2Reverbs_->size(); ++core) {
        (*spu2Reverbs_)[core].setEnabled(reverbRunning && anyCoreSend[core]);
      }
      std::int16_t* out = interleaved + done * 2;
      const std::int16_t* send0 = reverbSendBus_.data();
      const std::int16_t* send1 = reverbSendBusCore1_.data();
      for (std::size_t f = 0; f < chunk; ++f) {
        const float dryL = static_cast<float>(out[f * 2]) / 32768.0f;
        const float dryR = static_cast<float>(out[f * 2 + 1]) / 32768.0f;
        float wetL = 0.0f;
        float wetR = 0.0f;
        float unitL = 0.0f;
        float unitR = 0.0f;
        (*spu2Reverbs_)[0].process(static_cast<float>(send0[f * 2]) / 32768.0f,
                                   static_cast<float>(send0[f * 2 + 1]) / 32768.0f, &unitL, &unitR);
        wetL += unitL;
        wetR += unitR;
        (*spu2Reverbs_)[1].process(static_cast<float>(send1[f * 2]) / 32768.0f,
                                   static_cast<float>(send1[f * 2 + 1]) / 32768.0f, &unitL, &unitR);
        wetL += unitL;
        wetR += unitR;
        const float mixL = soloed ? wetL : (dryL + wetL);
        const float mixR = soloed ? wetR : (dryR + wetR);
        out[f * 2] = static_cast<std::int16_t>(std::clamp(
            static_cast<int>(mixL * 32768.0f), -32768, 32767));
        out[f * 2 + 1] = static_cast<std::int16_t>(std::clamp(
            static_cast<int>(mixR * 32768.0f), -32768, 32767));
      }
    } else {
      if (soloed) {
        setReverbEnabled(true);
      } else if (bypassed) {
        setReverbEnabled(false);
      } else {
        setReverbEnabled(songReverbEnabled_);
      }
      if (reverbUnitEnabled()) {
        std::int16_t* out = interleaved + done * 2;
        const std::int16_t* send = reverbSendBus_.data();
        for (std::size_t f = 0; f < chunk; ++f) {
          const float dryL = static_cast<float>(out[f * 2]) / 32768.0f;
          const float dryR = static_cast<float>(out[f * 2 + 1]) / 32768.0f;
          float wetL = 0.0f;
          float wetR = 0.0f;
          processReverb(static_cast<float>(send[f * 2]) / 32768.0f,
                          static_cast<float>(send[f * 2 + 1]) / 32768.0f, &wetL, &wetR);
          const float mixL = soloed ? wetL : (dryL + wetL);
          const float mixR = soloed ? wetR : (dryR + wetR);
          out[f * 2] = static_cast<std::int16_t>(std::clamp(
              static_cast<int>(mixL * 32768.0f), -32768, 32767));
          out[f * 2 + 1] = static_cast<std::int16_t>(std::clamp(
              static_cast<int>(mixR * 32768.0f), -32768, 32767));
        }
      } else {
        // Still advance the reverb's input history even when it is off, so that switching it on mid-song
        // does not start with a step change - and so the downsampler's window is warm.
        float wetL = 0.0f;
        float wetR = 0.0f;
        const std::int16_t* send = reverbSendBus_.data();
        for (std::size_t f = 0; f < chunk; ++f) {
          processReverb(static_cast<float>(send[f * 2]) / 32768.0f,
                          static_cast<float>(send[f * 2 + 1]) / 32768.0f, &wetL, &wetR);
        }
      }
    }
    done += chunk;
    cueCursor += chunk;
    // Advance the modulation to the frame the next chunk starts at - but ONLY when that frame is a
    // step boundary. A caller's chunk can end mid-step, and applying the LFO there would sample it
    // at a point that depends on where the call happened to stop.
    if (const std::uint64_t at = elapsedFrames_ + done; at % kModulationStep == 0) {
      applyModulation(at);
      if (pwmPulse_.has_value()) applyPwmFrame(at);
      if (!streamedSamples_.empty()) applyStreamedSampleFrame(at);
      // THE TRAJECTORY, recorded after the step so the registers are the ones it produced. Only while the
      // GUI side has asked for it: `recordModulation` re-checks the flag, so an ordinary run pays one atomic
      // load per step and nothing else.
      if (modTraceOn_.load(std::memory_order_acquire)) {
        for (std::size_t t = 0; t < modulation_.size(); ++t) {
          const Modulation& m = modulation_[t];
          if (!m.vibrato && !m.tremolo && m.pitchSlide == 0.0 && !m.panLfo && m.tuning == 0.0) continue;
          recordModulation(t, voiceOfTrack_[t], at, m.vibrato, m.tremolo, m.pitchSlide != 0.0, m.panLfo);
        }
      }
    }
  }
  // The fade the PSF's own `fade` tag asks for, applied to the finished mix so it is one linear ramp
  // per sample and cannot interact with anything the sequence does. Past the window it is silence
  // rather than a decaying tail: "the song ended" must not leave a drone hanging on the last chord.
  if (fadeFrames_ > 0 && !windowSuppressedForLoop()) {
    const std::uint64_t start = bufferStart;
    for (std::size_t i = 0; i < frames; ++i) {
      const std::uint64_t at = start + i;
      if (at < windowLengthFrames_) continue;
      const std::uint64_t into = at - windowLengthFrames_;
      if (into >= fadeFrames_) {
        interleaved[i * 2] = 0;
        interleaved[i * 2 + 1] = 0;
        continue;
      }
      const double gain = 1.0 - static_cast<double>(into) / static_cast<double>(fadeFrames_);
      interleaved[i * 2] = static_cast<std::int16_t>(static_cast<double>(interleaved[i * 2]) * gain);
      interleaved[i * 2 + 1] =
          static_cast<std::int16_t>(static_cast<double>(interleaved[i * 2 + 1]) * gain);
    }
  }
  // THE HARDWARE CHANNEL MASK. Which of the 24 SPU voices are producing output RIGHT NOW, as one bit per
  // voice, published for the transport's channel visualizer.
  //
  // WHY AN ATOMIC COUNTER AND NOT A GETTER OVER `chip_.voices`. `chip_` is the render thread's; a visualizer
  // polling it from the interface thread would be a data race on 24 voices' worth of envelope state. The
  // Player already reports this way for `framesRendered_`, `notesTriggered_` and `finished_`, so the mask
  // follows the established pattern rather than inventing a lock.
  //
  // `audible()` is `on && envelope.level != 0`, which is the hardware's own test — so this is what the VOICES
  // are doing, not what the tracks asked for. That distinction is the whole point of the display: a track can
  // be silent while its voice still rings out its release, and a track can be playing while its voice has
  // already been stolen.
  {
    // THE AGEING PASS'S RECLAIM HALF (docs/78 §78.2.7 / docs/82 §82.2.6). A voice whose envelope has
    // returned to Off is finished: the measured drivers detach it from every track once its live level
    // reads 0, and that detach is what makes its track's next note allocate a fresh voice. Doing it here
    // — after the chunk has been rendered, before anything is published — keeps the ownership map and the
    // levels describing the same instant. Only a voice that has genuinely FINISHED is detached: a voice
    // whose attack has not left level 0 yet is still its track's note.
    if (dynamicAllocation()) {
      for (std::size_t v = 0; v < chip_.voices.size(); ++v) {
        if (chip_.voices[v].envelope.phase == chip::spu::Phase::Off &&
            voiceTrack_[v].load(std::memory_order_relaxed) != 0xFF) {
          detachDynamicVoice(v);
        }
      }
    }
    std::uint64_t mask = 0;
    for (std::size_t v = 0; v < chip_.voices.size() && v < 64; ++v) {
      if (chip_.voices[v].audible()) mask |= (std::uint64_t{1} << v);
    }
    soundingVoices_.store(mask, std::memory_order_relaxed);
    // THE PER-VOICE LEVELS, so the transport's meters can show how loud each channel is. Published here rather
    // than read from the interface thread for the same reason as the mask: `chip_` belongs to this thread.
    //
    // Read from the envelope's own level, which is already the amplitude the voice is applying — not a second
    // measurement that could disagree with the audio. Clamped to 16 bits because that is the envelope's range.
    for (std::size_t v = 0; v < voiceLevels_.size(); ++v) {
      if (v < chip_.voices.size()) {
        const auto& voice = chip_.voices[v];
        const std::uint16_t level = static_cast<std::uint16_t>(
            std::clamp(voice.envelope.level, 0, 32767));
        const int vl = std::abs(voice.volumeLeft.level);
        const int vr = std::abs(voice.volumeRight.level);
        const double volFrac =
            std::clamp(static_cast<double>(std::max(vl, vr)) / static_cast<double>(kVolumeUnity), 0.0, 1.0);
        const std::uint16_t vol = static_cast<std::uint16_t>(volFrac * 32767.0);
        // Actual output audio amplitude of this voice across the rendered chunk:
        const std::uint16_t full = static_cast<std::uint16_t>(voice.peakLevel);
        chip_.voices[v].peakLevel = 0;
        voiceLevels_[v].store(level, std::memory_order_relaxed);
        voiceVolLevels_[v].store(vol, std::memory_order_relaxed);
        voiceFullLevels_[v].store(full, std::memory_order_relaxed);
      } else {
        voiceLevels_[v].store(0, std::memory_order_relaxed);
        voiceVolLevels_[v].store(0, std::memory_order_relaxed);
        voiceFullLevels_[v].store(0, std::memory_order_relaxed);
      }
    }
    // And the pitch register, for the same reason and in the same pass. This is the value the chip is
    // actually playing at, so a pitch effect can be asserted on rather than estimated from audio.
    for (std::size_t v = 0; v < voicePitches_.size(); ++v) {
      voicePitches_[v].store(
          v < chip_.voices.size() ? chip_.voices[v].pitch : static_cast<std::uint16_t>(0),
          std::memory_order_relaxed);
    }
  }
  framesRendered_ = cueCursor;
  elapsedFrames_ += frames;
  if (songEnded()) finished_ = true;
}

// ONE ANSWER TO "HAS THE SONG ENDED?", BECAUSE TWO PLACES ASKED IT AND ONLY ONE OF THEM KNEW ABOUT LOOPS.
//
// The end-of-song guard in `render` and the flag update at the end of the traced render both tested
// `elapsedFrames_ >= totalFrames_` alone. `elapsedFrames_` is the monotonic PLAYED clock and a loop wrap does
// NOT rewind it -- only the cue timeline (`framesRendered_`) is rewound -- so one pass in, the flag went true
// and stayed true even though the loop kept rendering music. MEASURED on `303 The Fierce Battle` before the
// fix: `loops=1, finished=1` with the cue cursor frozen at 4642 and ZERO note onsets on all eight voices after
// the wrap; the user's report is "certain sequences are not looping when they should".
//
// A looping song has ended only when its declared window is used up. The wrap itself already refuses to run
// past `loopLimit`, so an exported file with a length tag still ends exactly when it said it would, and only
// the untagged case -- a ROM song in the app -- loops without end.
bool Player::songEnded() const noexcept {
  if (windowSuppressedForLoop()) {
    if (loopEnabled_) return false;
    return elapsedFrames_ >= sequenceEndFrames();
  }
  if (elapsedFrames_ < totalFrames_) return false;
  if (!loopEnabled_) return true;
  return windowLengthFrames_ > 0 && elapsedFrames_ >= windowLengthFrames_;
}

std::vector<std::int16_t> renderPcm(const Sequence& sequence, const PlayerOptions& options,
                                    double maxSeconds) {
  Player player(sequence, options);
  const double seconds = std::max(0.0, std::min(player.totalSeconds(), maxSeconds));
  const std::size_t frames =
      static_cast<std::size_t>(seconds * static_cast<double>(options.sampleRate)) +
      static_cast<std::size_t>(options.sampleRate) / 10;  // a little tail for the release
  std::vector<std::int16_t> pcm(frames * 2, 0);
  if (frames > 0) player.render(pcm.data(), frames);
  return pcm;
}

bool writeWav(const std::string& path, const std::vector<std::int16_t>& pcm,
              unsigned sampleRate) {
  std::ofstream out(path, std::ios::binary);
  if (!out) return false;

  // CORE-20: RIFF sizes are 32-bit. Reject an oversized render instead of truncating the header and
  // writing a file whose payload disagrees with its own length fields (~3 h of 44.1 kHz stereo).
  const std::uint64_t dataBytes64 =
      static_cast<std::uint64_t>(pcm.size()) * sizeof(std::int16_t);
  if (dataBytes64 > 0xFFFFFFFFull - 36u) return false;
  const std::uint32_t dataBytes = static_cast<std::uint32_t>(dataBytes64);
  const std::uint32_t riffBytes = 36u + dataBytes;
  const std::uint16_t channels = 2;
  const std::uint16_t bitsPerSample = 16;
  const std::uint32_t byteRate = sampleRate * channels * (bitsPerSample / 8);
  const std::uint16_t blockAlign = static_cast<std::uint16_t>(channels * (bitsPerSample / 8));

  const auto write32 = [&](std::uint32_t v) {
    const std::uint8_t b[4] = {static_cast<std::uint8_t>(v & 0xFF),
                               static_cast<std::uint8_t>((v >> 8) & 0xFF),
                               static_cast<std::uint8_t>((v >> 16) & 0xFF),
                               static_cast<std::uint8_t>((v >> 24) & 0xFF)};
    out.write(reinterpret_cast<const char*>(b), 4);
  };
  const auto write16 = [&](std::uint16_t v) {
    const std::uint8_t b[2] = {static_cast<std::uint8_t>(v & 0xFF),
                               static_cast<std::uint8_t>((v >> 8) & 0xFF)};
    out.write(reinterpret_cast<const char*>(b), 2);
  };

  out.write("RIFF", 4);
  write32(riffBytes);
  out.write("WAVE", 4);
  out.write("fmt ", 4);
  write32(16);            // PCM chunk size
  write16(1);             // PCM
  write16(channels);
  write32(sampleRate);
  write32(byteRate);
  write16(blockAlign);
  write16(bitsPerSample);
  out.write("data", 4);
  write32(dataBytes);
  out.write(reinterpret_cast<const char*>(pcm.data()),
            static_cast<std::streamsize>(pcm.size() * sizeof(std::int16_t)));
  return out.good();
}

}  // namespace akseq::play
