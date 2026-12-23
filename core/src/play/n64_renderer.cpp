// Akao Sequencer — the N64 renderer implementation. See the header for the contract and the named limits.

#include "akseq/play/n64_renderer.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace akseq::play {

N64Renderer::N64Renderer(const N64RendererConfig& config) : config_(config), material_(config.material) {}

bool N64Renderer::configureFromPlan(const HubSchedule& schedule, std::string* error) {
  const auto fail = [error](std::string message) {
    if (error != nullptr) *error = std::move(message);
    return false;
  };
  if (material_ == nullptr || material_->samples.empty()) {
    return fail("the N64 renderer has no native material (the bank path did not build)");
  }
  SdspEngineConfig engineConfig;
  engineConfig.sampleRate = config_.sampleRate;
  engineConfig.maxVoices = config_.maxVoices;
  // THE FAMILY'S MIX HEADROOM (2026-11-28): a family whose mix has no headroom of its own states it on the
  // material, and the caller's master volume is scaled by it here - so the user's volume control still works and
  // every path that renders this bank is calibrated. GoldenEye: 0.5 x 0.12 = 0.06, where "Intro Eye" clips 0% of
  // its samples and its RMS is 0.138 against the USF oracle's 0.137 (at 0.5 it clipped 31.47%).
  const double familyHeadroom = (config_.material != nullptr) ? config_.material->mixHeadroom : 1.0;
  engineConfig.masterVolume = config_.masterVolume * familyHeadroom;
  // THE N64 RELEASE-SPEED LAW (docs/199): the plan's lane carries the source's release seconds, and this target
  // plays them at `config_.releaseScale` (0.5 by default - the user's measured-by-ear "2x too long" report). The
  // engine applies the product when it schedules each note, so the measured GAIN rate follows it.
  engineConfig.releaseScale = config_.releaseScale;
  // THE SOURCE'S NOTE-ALLOCATION PRIORITIES (docs/200 §200.17): the OoT/MM driver defaults are
  // notePriority 3 and someOtherPriority 1 (decomp seqplayer.c:294-295), and a released note carries the
  // second priority. The plan's priority lane overrides these per channel and tick.
  engineConfig.sourcePriorityStealing = true;
  engineConfig.defaultNotePriority = 3;
  engineConfig.defaultReleasePriority = 1;
  engineConfig.weightedAuxSend = true;
  engineConfig.auxStandInSend = 0.0;
  // CONKER'S AUX SEND IS A CROSSFADE (xmix = the wet fraction): its dry is attenuated as the send rises, so the
  // bus adds to a mix instead of doubling it. Only when the cartridge's own bus is in use - an EAL song's send is
  // an additive depth and must keep its dry at full.
  engineConfig.auxSendCrossfade = config_.conkerAuxBus != nullptr;
  engineConfig.targetDriver = config_.targetDriver;
  engineConfig.samples.resize(material_->samples.size());
  nativeSamples_ = 0;
  std::size_t nativeEnvelopeSamples = 0;
  for (std::size_t index = 0; index < material_->samples.size(); ++index) {
    const codec::n64::N64NativeSample& native = material_->samples[index];
    if (native.pcm.empty()) continue;
    SdspSampleSource& source = engineConfig.samples[index];
    source.pcm = native.pcm;
    if (native.looped && native.loopEndSamples > native.loopStartSamples + 1) {
      source.looped = true;
      source.loopStartSamples = native.loopStartSamples;
      source.loopEndSamples = std::min<std::size_t>(native.loopEndSamples, native.pcm.size());
      if (source.loopEndSamples <= source.loopStartSamples + 1) source.looped = false;
    }
    if (native.hasNativeEnvelope) {
      hub::HubAdsrLane nativeEnv;
      nativeEnv.attackSeconds = native.attackSeconds;
      nativeEnv.decaySeconds = native.decaySeconds;
      nativeEnv.sustainLevel = native.sustainLevel;
      nativeEnv.releaseSeconds = native.releaseSeconds;
      nativeEnv.exponentialAttack = false;
      nativeEnv.sustainDecaySeconds = 0.0;
      nativeEnv.linearRelease = true;
      source.nativeEnvelope = nativeEnv;
      ++nativeEnvelopeSamples;
    }
    ++nativeSamples_;
  }
  std::string engineError;
  // THE MATERIAL'S OWN PITCH DECLARATION (docs/200 §200.6). The plan states each row at the PSX copy's rate and
  // unity key; the material this engine sounds is the SOURCE-rate VADPCM decode, and `N64NativeSample::rootKeyFull`
  // is the key at which it plays at its own rate (the two engines' speeds equated). Declaring it on a COPY of the
  // plan is what makes the native render agree with the PlayStation one instead of transposing the corpus.
  HubSchedule nativePlan = schedule;
  std::size_t declaredSamples = 0;
  std::size_t skippedRows = 0;  // rows whose material cannot sound them (they keep the PSX declaration)
  for (hub::HubSample& sample : nativePlan.samples) {
    const std::size_t colon = sample.id.rfind(':');
    if (colon == std::string::npos || colon + 1 >= sample.id.size()) continue;
    int ordinal = 0;
    bool digits = true;
    for (std::size_t i = colon + 1; i < sample.id.size(); ++i) {
      if (sample.id[i] < '0' || sample.id[i] > '9') {
        digits = false;
        break;
      }
      ordinal = ordinal * 10 + (sample.id[i] - '0');
    }
    if (!digits || ordinal < 0 || static_cast<std::size_t>(ordinal) >= material_->samples.size()) continue;
    const codec::n64::N64NativeSample& native = material_->samples[static_cast<std::size_t>(ordinal)];
    if (native.pcm.empty() || !std::isfinite(native.rootKeyFull) || !(native.sourceRateHz > 0.0)) {
      // A ROW THE MATERIAL CANNOT SOUND KEEPS THE PSX DECLARATION (docs/200 §200.11). That is a WRONG-PITCH row, not a
      // silent one: it plays at 2^((pitch-unity)/12) over the source-rate PCM instead of at the native root. Counted
      // and named, so it can never hide behind "N row(s) declared" again - one such row put a whole song 23.47
      // semitones out.
      ++skippedRows;
      continue;
    }
    sample.sampleRate = static_cast<std::uint32_t>(std::lround(std::max(1.0, native.sourceRateHz)));
    // ROUND THE KEY, THEN STATE THE SIGNED RESIDUE - NEVER FLOOR PLUS A POSITIVE RESIDUE (2026-11-15, measured with the
    // single-note probe, docs/200 §200.11). `rootKeyFull` is 38.999999 in floating point for a row whose true root is
    // 39: flooring it to 38 and pairing it with +100 cents means, in the engine's law
    // (`2^((pitch-root)/12) * 2^(cents/1200)`), an effective root of 37 - TWO SEMITONES SHARP, which is exactly the
    // +224 cents the probe measured between the engine's note and the material's own fundamental. Note the sign:
    // `step ∝ 2^((pitch - rootKey)/12) * 2^(tuneCents/1200)`, so `tuneCents = round((rootKey - rootKeyFull) * 100)`.
    const int rootKey = static_cast<int>(std::lround(native.rootKeyFull));
    sample.rootKey = rootKey;
    sample.tuneCents = static_cast<int>(std::lround((static_cast<double>(rootKey) - native.rootKeyFull) * 100.0));
    sample.storedRateHz = 0;  // native.rootKeyFull already unfolded encodedRate vs 44100 Hz
    ++declaredSamples;
  }
  for (ScheduleTrack& track : nativePlan.tracks) {
    for (hub::HubAdsrLane& lane : track.envelopes) {
      lane.linearRelease = true;
    }
  }
  if (!engine_.configure(engineConfig, nativePlan, &engineError)) {
    return fail("the N64 engine refused the plan: " + engineError);
  }
  // THE SONG'S FILTER AUTOMATION (2026-11-28): the tick-domain moves become the engine's frame-domain events,
  // resolved through the plan's own tempo map (the same `frameAtTick` the notes use, so a filter move and a note
  // at the same tick land on the same frame). An empty list is the ordinary case and leaves the engine unfiltered.
  if (!config_.filterMoves.empty()) {
    std::vector<SdspEngine::FilterEvent> filterEvents;
    filterEvents.reserve(config_.filterMoves.size());
    for (const N64RendererConfig::FilterMove& move : config_.filterMoves) {
      SdspEngine::FilterEvent event;
      event.frame = engine_.frameAtTick(move.tick);
      event.track = move.track;
      event.cutoffSemitones = move.cutoffSemitones;
      event.cutoffHz = move.cutoffHz;
      event.amount = move.amount;
      event.enabled = move.enabled;
      filterEvents.push_back(event);
    }
    engine_.setFilterEvents(std::move(filterEvents));
    report_.push_back("filter: " + std::to_string(config_.filterMoves.size()) +
                      " move(s) of the source's per-voice low-pass (key-tracked cutoff, resonance from the "
                      "source's own amount)");
  }
  if (!config_.priorityMoves.empty()) {
    std::vector<SdspEngine::PriorityEvent> priorityEvents;
    priorityEvents.reserve(config_.priorityMoves.size());
    for (const N64RendererConfig::PriorityMove& move : config_.priorityMoves) {
      SdspEngine::PriorityEvent event;
      event.frame = engine_.frameAtTick(move.tick);
      event.track = move.track;
      event.priority = move.priority;
      priorityEvents.push_back(event);
    }
    engine_.setPriorityEvents(std::move(priorityEvents));
  }
  // THE N64 AL AUX BUS (docs/167 §167.5.9, docs/171): the measured unit for the set's own system/preset. A refusal
  // leaves the dry voice mix (the report says so) rather than pretending a bus exists.
  reverb_.reset();
  auxBus_.reset();
  musyxReverb_.reset();
  const N64ReverbSystem requestedSystem = config_.customReverbParameters.has_value()
                                              ? config_.customReverbParameters->system
                                              : config_.reverbSystem;
  const bool auxSystem = n64ReverbSystemUsesAuxBus(requestedSystem);
  // THE ENGINE DEFAULT PRESET when the caller passed -1 (the Player resolves the same way): n64ReverbPreset refuses a
  // negative index, so resolving it here is what makes the AL aux bus actually configure instead of falling back to dry.
  const int reverbPreset =
      config_.reverbPreset >= 0 ? config_.reverbPreset : n64ReverbDefaultPresetIndex(config_.reverbSystem);
  bool musyxConfigured = false;
  if (requestedSystem == N64ReverbSystem::MusyX) {
    N64ReverbParameters params = config_.customReverbParameters.value_or(N64ReverbParameters{});
    if (!config_.customReverbParameters.has_value()) {
      if (const N64ReverbPreset* preset = n64ReverbPreset(requestedSystem, 0)) params = preset->parameters;
    }
    musyxConfigured = musyxReverb_.configure(params, static_cast<int>(config_.sampleRate));
  }
  const bool reverbConfigured =
      auxSystem || requestedSystem == N64ReverbSystem::MusyX
          ? false
          : (config_.customReverbParameters.has_value()
                 ? reverb_.configure(*config_.customReverbParameters, static_cast<int>(config_.sampleRate))
                 : reverb_.configure(config_.reverbSystem, reverbPreset,
                                     static_cast<int>(config_.sampleRate)));
  // CONKER'S OWN BUS REPLACES THE PRESET UNIT when the caller located one in the cartridge: the ROM's two
  // `n_alFxNew` blocks are the machine this music actually plays through, and the EAL preset catalogue describes a
  // different one. A refusal here leaves the preset path in place rather than silence.
  if (reverbConfigured) {
    reverb_.setMasterSendGain(config_.reverbSendGain);
  }
  report_.clear();
  report_.push_back("engine: N64 RSP audio (software model, " + std::to_string(config_.maxVoices) +
                    "-voice AL channel pool)");
  bool auxConfigured = false;
  codec::n64::ConkerFxParameters fallbackBus;
  std::shared_ptr<const codec::n64::ConkerFxParameters> auxSource = config_.conkerAuxBus;
  if (auxSource == nullptr && auxSystem &&
      n64AuxBusParametersForSystem(requestedSystem, &fallbackBus)) {
    auxSource = std::make_shared<const codec::n64::ConkerFxParameters>(fallbackBus);
  }
  if (auxSource != nullptr) {
    if (auxBus_.configure(*auxSource, static_cast<double>(config_.sampleRate))) {
      auxConfigured = true;
      // THE TRANSPORT'S REVERB MIX REACHES THE GAME'S BUS TOO (2026-11-28): the same `reverbSendGain` the preset
      // unit takes, so the user's Reverb control can balance it - the report was all-or-nothing before because
      // the only way to change it was muting. The base 0.5 is deliberate: the two buses' returns are SUMMED where
      // the source mixes each at 0.707, and at unity every song in the catalogue measured at the ceiling (song 61:
      // 32767 with the bus against 15398 without it).
      auxBus_.setMasterSendGain(static_cast<double>(config_.reverbSendGain));
      // AND THE BUS THE SONG'S CHANNELS NAME (CC92), not both: the source pulls a bus only for the voices that
      // select it, so mixing both is what made every song carry an echo under its reverb.
      auxBus_.setActiveBus(auxSource->activeBus);
      report_.push_back(auxBus_.report());
    } else {
      report_.push_back("conker aux bus: REFUSED (the located block has no sections); the preset unit stays");
    }
  }
  {
    // WHAT THE ENGINE WILL ACTUALLY READ (docs/200 §200.11): the first rewritten declaration, so a mismatch between
    // the plan's PSX row and the native root is visible instead of inferred.
    std::string firstDeclared;
    for (const hub::HubSample& sample : nativePlan.samples) {
      if (sample.sampleRate == 0) continue;
      firstDeclared = sample.id + " rate " + std::to_string(sample.sampleRate) + " root " +
                      std::to_string(sample.rootKey) + " cents " + std::to_string(sample.tuneCents);
      break;
    }
    report_.push_back("pitch first: " + firstDeclared);
  }
  report_.push_back("pitch: " + std::to_string(declaredSamples) +
                        " row(s) declared at the native material's own root key (docs/200 §200.6), " +
                        std::to_string(skippedRows) + " row(s) LEFT ON THE PSX DECLARATION (no material)");
  report_.push_back("native material: " + std::to_string(nativeSamples_) +
                    " VADPCM-decoded sample(s), parallel to the bank rows (no PSX re-encode in this audio path)");
  std::size_t priorityTracks = 0;
  for (const ScheduleTrack& track : nativePlan.tracks) {
    if (!track.priorities.empty()) ++priorityTracks;
  }
  report_.push_back("priority: " + std::to_string(priorityTracks) +
                    " track(s) carry the source's notePriority/releasePriority lane; the pool recycles "
                    "released voices first and steals an active voice only when its priority is lower "
                    "(OoT Audio_AllocNote law)");
  if (musyxConfigured) {
    report_.push_back("reverb: Factor 5 MusyX REE, " + std::to_string(musyxReverb_.parameters().musyxDelayMs) +
                      " ms tap, " + std::to_string(musyxReverb_.parameters().musyxLengthMs) +
                      " ms delay buffer, 4-point FIR feedback");
  } else if (auxConfigured) {
    report_.push_back("reverb: " + std::string(n64ReverbSystemDisplayName(requestedSystem)) +
                      " AL aux bus template");
  } else if (reverbConfigured) {
    const std::string presetName = config_.customReverbParameters.has_value()
                                       ? std::string("custom AL aux parameters")
                                       : [&]() {
                                           const int presetIndex = config_.reverbPreset >= 0
                                                                       ? config_.reverbPreset
                                                                       : n64ReverbDefaultPresetIndex(config_.reverbSystem);
                                           const N64ReverbPreset* preset =
                                               n64ReverbPreset(config_.reverbSystem, presetIndex);
                                           return preset != nullptr ? preset->name : std::string("unnamed preset");
                                         }();
    report_.push_back("reverb: " + presetName +
                      " on the AL aux bus, " + std::to_string(reverb_.delaySamples()) +
                      " sample(s) of delay");
  } else {
    report_.push_back("reverb: REFUSED by the AL aux bus model (dry voice mix)");
  }
  report_.push_back("reverb send: per-voice hub ReverbSend * " + std::to_string(config_.reverbSendGain) +
                    " master bus gain (docs/200 §200.12)");
  if (nativeEnvelopeSamples > 0) {
    report_.push_back("envelope native: " + std::to_string(nativeEnvelopeSamples) +
                      " sample(s) use exact N64 envelope segments with linear key-off release");
  } else {
    report_.push_back("envelope source: hub seconds-based ADSR lane with linear key-off release");
  }
  {
    const int percent =
        static_cast<int>(std::lround(std::max(0.0, config_.releaseScale) * 100.0));
    report_.push_back("envelope: linear release played at " + std::to_string(percent) +
                      "% of N64 release time");
  }
  return true;
}

void N64Renderer::reset() noexcept {
  // CLEARING THE TAILS ONLY (2026-11-28): `reset()` used to carry a copy of `configureFromPlan`'s preset resolution
  // and re-run `reverb_.configure(...)` - an allocation inside a `noexcept` function, and a second place that could
  // disagree with the configured unit. Resetting is what it says: the engine, the preset unit and now Conker's own
  // bus (which without this kept its delay lines across a transport seek, so a seek could sound the previous
  // position's tail).
  engine_.reset();
  reverb_.reset();
  auxBus_.reset();
  musyxReverb_.reset();
}

void N64Renderer::releaseAll() noexcept { engine_.releaseAll(); }

void N64Renderer::render(float* left, float* right, std::size_t frames) noexcept {
  if (left == nullptr || right == nullptr || frames == 0) return;
  // THE TRANSPORT'S REVERB BUTTONS (the Player's N64-branch law; see Renderer::setReverbBypassed): bypass
  // feeds the aux bus nothing so the tail freezes rather than sounding, solo sounds the wet return only.
  const bool reverbSolo = reverbSoloed_.load(std::memory_order_relaxed);
  const bool reverbBypass = reverbBypassed_.load(std::memory_order_relaxed);
  const bool conkerBus = auxBus_.configured();
  const bool musyxBus = musyxReverb_.configured();
  const bool auxRunning = (conkerBus || reverb_.configured() || musyxBus) &&
                          (reverbSolo || !reverbBypass);
  if (dryLeft_.size() < frames) {
    dryLeft_.assign(frames, 0.0f);
    dryRight_.assign(frames, 0.0f);
    sendLeft_.assign(frames, 0.0f);
    sendRight_.assign(frames, 0.0f);
    sendInterleaved_.assign(frames * 2, 0.0f);
    stereoInterleaved_.assign(frames * 2, 0.0f);
  }
  std::fill_n(dryLeft_.begin(), frames, 0.0f);
  std::fill_n(dryRight_.begin(), frames, 0.0f);
  engine_.renderWithSend(dryLeft_.data(), dryRight_.data(), sendLeft_.data(), sendRight_.data(), frames);
  for (std::size_t frame = 0; frame < frames; ++frame) {
    // THE AUX SEND IS THE AL'S SUMMED BUS, NOT THE STEREO DRY MIX (docs/200 §200.3, measured on the shipping path
    // 2026-11-15). The engine's per-voice send is pan-applied, so a song whose tracks are hard-panned left drives only
    // the left tank: 36 Dodongo's Cavern rendered with a COMPLETELY SILENT right channel (R -200 dB) on this path,
    // and 42 Jabu-Jabu sat 15.6 dB left-heavy. The source engine sums the channels into one aux bus and drives both
    // tanks, which is what spreads a hard-panned dry voice - the same fix the Player's N64 branch needed.
    const float aux = 0.5f * (sendLeft_[frame] + sendRight_[frame]) * static_cast<float>(config_.masterVolume);
    sendInterleaved_[frame * 2] = aux;
    sendInterleaved_[frame * 2 + 1] = aux;
    // SOLO SOUNDS THE WET ONLY (the Player's `mix = soloed ? 0 : dry` before the unit adds its return).
    stereoInterleaved_[frame * 2] = reverbSolo ? 0.0f : dryLeft_[frame];
    stereoInterleaved_[frame * 2 + 1] = reverbSolo ? 0.0f : dryRight_[frame];
  }
  if (auxRunning) {
    // CONKER'S OWN BUS WINS WHEN IT CONFIGURED (2026-11-28): the cartridge's two delay networks replace this
    // build's EAL preset unit, which describes a machine this music never plays on.
    if (conkerBus) {
      auxBus_.process(sendInterleaved_.data(), stereoInterleaved_.data(), frames);
    } else if (musyxBus) {
      musyxReverb_.process(sendInterleaved_.data(), stereoInterleaved_.data(), frames);
    } else {
      reverb_.process(sendInterleaved_.data(), stereoInterleaved_.data(), frames);
    }
  }
  for (std::size_t frame = 0; frame < frames; ++frame) {
    left[frame] += std::clamp(stereoInterleaved_[frame * 2], -1.0f, 1.0f);
    right[frame] += std::clamp(stereoInterleaved_[frame * 2 + 1], -1.0f, 1.0f);
  }
}

std::uint64_t N64Renderer::frameAtTick(std::int32_t tick) const noexcept { return engine_.frameAtTick(tick); }

std::int32_t N64Renderer::tickAtFrame(std::uint64_t frame) const noexcept { return engine_.tickAtFrame(frame); }

double N64Renderer::tickAtFrameF(double frame) const noexcept { return engine_.tickAtFrameF(frame); }

double N64Renderer::secondsAtTick(std::int32_t tick) const noexcept { return engine_.secondsAtTick(tick); }

double N64Renderer::bpmAtTick(std::int32_t tick) const noexcept { return engine_.bpmAtTick(tick); }

std::int32_t N64Renderer::lengthTicks() const noexcept { return engine_.lengthTicks(); }

std::size_t N64Renderer::soundingVoiceCount() const noexcept { return engine_.soundingVoiceCount(); }

SdspVoiceView N64Renderer::voiceView(std::size_t slot) const noexcept { return engine_.voiceView(slot); }

RendererStatus N64Renderer::status() const noexcept {
  const SdspEngineStatus& engineStatus = engine_.status();
  RendererStatus out;
  out.notesStarted = engineStatus.notesStarted;
  out.notesStolen = engineStatus.notesStolen;
  out.missingSamples = engineStatus.missingSamples;
  out.notesEnded = engineStatus.notesEnded;
  out.activeVoices = engineStatus.activeVoices;
  return out;
}

std::size_t N64Renderer::plannedNotes() const noexcept { return engine_.plannedNotes(); }

std::size_t N64Renderer::plannedNotesWithSample() const noexcept { return engine_.plannedNotesWithSample(); }

}  // namespace akseq::play
