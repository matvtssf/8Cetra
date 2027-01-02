#include <QString>
#include <QSettings>
#include <thread>
#include "playback.h"

#include "akseq/audio/audio_output.h"
#include "akseq/base/debug_env.h"  // debugEnv: the gated ring-out check
#include "akseq/chip/spu_adsr.h"
#include "akseq/codec/akao/akao_track_consolidate.h"  // fold a >8-track song onto the S-DSP's eight voices
#include "akseq/codec/nes/nes_to_akao.h"  // spuNoiseClockFor: the clock the audition's noise flag carries
#include "akseq/codec/genesis/fm_bake.h"  // FM rows -> PCM when the target has no YM2612
#include "akseq/codec/snes/reverb_to_echo.h"  // a foreign source's echo for an FF4/FF5/FF6 target
#include "akseq/codec/snes/snes_export_base.h"  // the supplied target-game snapshot (PS1 -> SNES playback)
#include "akseq/hub/document.h"  // the ONE document dispatch (docs/189 P3c-3)
#include "akseq/hub/psx_projection.h"
#include <tuple>  // the plan-equivalence audit's per-note triples
#include "akseq/play/hub_schedule.h"  // the target-neutral plan
#include "akseq/play/gc_engine.h"  // the GameCube DSP engine (docs/194/195)
#include "akseq/play/nes_apu_renderer.h"  // the NES APU engine behind play::Renderer (docs/189 P5)
#include "akseq/play/software_mixer_renderer.h"  // the IT/tracker target's own mixer engine (docs/189 P5)
#include "akseq/play/n64_renderer.h"  // the N64 target's own engine (docs/189 189.18)
#include "akseq/play/spc_material.h"  // the shared snapshot -> S-DSP material join (sequencer and preview)
#include "akseq/play/session_build.h"  // the ONE plan + native S-DSP session build (sequencer, preview and probe)
#include "akseq/play/spu2_renderer.h"  // the PS2 SPU2 target's own engine (docs/189 P5, docs/122)
#include "akseq/play/genesis_renderer.h"  // the Sega Genesis family's YM2612/PSG/RF5C164/PWM engine
#include "akseq/play/bank_pcm_material.h"
#include "akseq/config/driver.h"  // driverById/akaoVersionFamily: the pitch-range policy by source family
#include "akseq/driver/driver.h"  // driverSupportsReverb: the reverb-hardware law by output driver
#include "akseq/edit/effect_lanes.h"
#include "akseq/loc/loc.h"  // the bank labels the transport and Song Info pane show (docs/21 Part III)

// THE TARGET BAKE'S RULE FILES (`target_bake.cpp` + `target_bake_ff{4,5,6}.cpp`) belong to the FF4/FF5/FF6
// encoder workstream and are being written against `target_bake.h`, which is already in the tree. The
// header's TYPES are used by this file either way; only the CALL is gated, so the tree never references a
// declared-but-unimplemented symbol. Switch this to 1 when the rule files and their CMake entry land.
#define AKSEQ_PLAYBACK_TARGET_BAKE_LINKED 1
#if AKSEQ_PLAYBACK_TARGET_BAKE_LINKED
#include "akseq/play/target_bake.h"
#endif

namespace {

[[nodiscard]] std::shared_ptr<const akseq::codec::n64::N64NativeBank>
synthesizeN64NativeBankFromAkaoBank(const akseq::play::AkaoBank& bank) {
  auto native = std::make_shared<akseq::codec::n64::N64NativeBank>();
  akseq::play::BankPcmMaterial mat = akseq::play::buildBankPcmMaterial(bank);
  native->samples.resize(bank.articulations.size());
  std::size_t nonEmpty = 0;
  for (std::size_t i = 0; i < bank.articulations.size(); ++i) {
    akseq::codec::n64::N64NativeSample& dst = native->samples[i];
    if (i < mat.pcm.size()) dst.pcm = std::move(mat.pcm[i]);
    if (dst.pcm.empty()) continue;
    ++nonEmpty;
    if (i < mat.sources.size() && mat.sources[i].looped) {
      dst.looped = true;
      dst.loopStartSamples = static_cast<std::uint32_t>(mat.sources[i].loopStartSamples);
      dst.loopEndSamples = static_cast<std::uint32_t>(mat.sources[i].loopEndSamples);
    }
    const akseq::play::AkaoArticulation& art = bank.articulations[i];
    double rate = 44100.0;
    int unity = art.unityKey;
    int fine = art.fineTuneCents;
    while (fine > 49) {
      --unity;
      fine -= 100;
    }
    while (fine < -50) {
      ++unity;
      fine += 100;
    }
    while (unity < 2) {
      unity += 12;
      rate *= 2.0;
    }
    while (unity > 125) {
      unity -= 12;
      rate *= 0.5;
    }
    dst.sourceRateHz = rate;
    dst.rootKey = unity;
    dst.rootKeyFull = static_cast<double>(unity) + static_cast<double>(fine) / 100.0;
  }
  if (nonEmpty == 0) return nullptr;
  return native;
}

[[nodiscard]] std::shared_ptr<const akseq::play::GcNativeMaterial>
synthesizeGcNativeMaterialFromAkaoBank(const akseq::play::AkaoBank& bank) {
  auto material = std::make_shared<akseq::play::GcNativeMaterial>();
  akseq::play::BankPcmMaterial mat = akseq::play::buildBankPcmMaterial(bank);
  material->samples.resize(bank.articulations.size());
  std::size_t nonEmpty = 0;
  for (std::size_t i = 0; i < bank.articulations.size(); ++i) {
    akseq::play::GcNativeSample& dst = material->samples[i];
    dst.id = "psx:smp:" + std::to_string(i);
    if (i < mat.pcm.size()) dst.pcm = std::move(mat.pcm[i]);
    if (dst.pcm.empty()) continue;
    ++nonEmpty;
    if (i < mat.sources.size() && mat.sources[i].looped) {
      dst.looped = true;
      dst.loopStart = mat.sources[i].loopStartSamples;
      dst.loopEnd = mat.sources[i].loopEndSamples;
    }
    dst.sampleRate = 44100u;
    dst.rootKey = bank.articulations[i].unityKey;
  }
  if (nonEmpty == 0) return nullptr;
  material->report.push_back("synthesized " + std::to_string(nonEmpty) +
                             " GC sample(s) from session PSX bank");
  return material;
}

[[nodiscard]] bool renderN64AuditionPcm(
    const akseq::codec::akao::Sequence& seq, const akseq::play::AkaoBank& bank,
    const std::shared_ptr<const akseq::codec::n64::N64NativeBank>& nativeBank, int directArticulation,
    unsigned sampleRate, int reverbSystem, int reverbPreset,
    const std::optional<akseq::play::N64ReverbParameters>& customParams, float reverbSendGain,
    bool reverbBypassed, std::size_t frames, std::vector<std::int16_t>& outPcm,
    const std::shared_ptr<const akseq::codec::n64::ConkerFxParameters>& conkerBus = nullptr) {
  if (nativeBank == nullptr || nativeBank->samples.empty()) return false;
  akseq::hub::PsxProjectionOptions projOpts;
  projOpts.sourceDriver = "n64";
  akseq::hub::PsxProjectionResult proj = akseq::hub::projectPsxSequence(seq, &bank, projOpts);
  if (directArticulation >= 0) {
    const std::string smpId = "psx:smp:" + std::to_string(directArticulation);
    const std::string artId = "psx:art:direct:" + std::to_string(directArticulation);
    akseq::hub::HubInstrument inst;
    inst.id = artId;
    inst.name = artId;
    akseq::hub::HubRegion region;
    region.lowKey = 0;
    region.highKey = 127;
    region.sample = smpId;
    inst.regions.push_back(std::move(region));
    proj.score.instruments.push_back(std::move(inst));
    if (!proj.score.tracks.empty()) {
      for (auto& prog : proj.score.tracks[0].programs) prog.instrumentId = artId;
      if (proj.score.tracks[0].programs.empty()) {
        akseq::hub::HubProgramChange pc;
        pc.tick = 0;
        pc.program = 0;
        pc.instrumentId = artId;
        proj.score.tracks[0].programs.push_back(std::move(pc));
      }
    }
  }
  akseq::play::HubSchedule plan = akseq::play::scheduleFromHub(proj.score);
  akseq::play::N64RendererConfig cfg;
  cfg.sampleRate = sampleRate > 0 ? sampleRate : 44100u;
  cfg.material = nativeBank;
  cfg.targetDriver = "n64";
  cfg.maxVoices = 8;
  cfg.reverbSystem = reverbSystem >= 0 ? static_cast<akseq::play::N64ReverbSystem>(reverbSystem)
                                       : akseq::play::N64ReverbSystem::Sm64;
  cfg.reverbPreset = reverbPreset;
  cfg.customReverbParameters = customParams;
  cfg.reverbSendGain = reverbSendGain;
  // THE SAME UNIT THE SESSION RUNS (2026-11-28): a Conker sound effect is auditioned through the game's own aux
  // bus, not this build's EAL preset, so the preview, the session and the audition cannot describe three rooms.
  cfg.conkerAuxBus = conkerBus;
  akseq::play::N64Renderer renderer(cfg);
  std::string err;
  if (!renderer.configureFromPlan(plan, &err)) return false;
  renderer.setReverbBypassed(reverbBypassed);
  std::vector<float> left(frames, 0.0f);
  std::vector<float> right(frames, 0.0f);
  renderer.render(left.data(), right.data(), frames);
  for (std::size_t i = 0; i < frames; ++i) {
    outPcm[i * 2] = static_cast<std::int16_t>(std::lround(std::clamp(left[i], -1.0f, 1.0f) * 32767.0f));
    outPcm[i * 2 + 1] = static_cast<std::int16_t>(std::lround(std::clamp(right[i], -1.0f, 1.0f) * 32767.0f));
  }
  return true;
}

}  // namespace

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <thread>

namespace akseq::ui {

namespace {
 
// THE TARGET GAME'S BANK, NAMED FOR WHAT IT IS. `Player::bankName()` answers "FF7 sample bank" for ANY
// non-null bank (player.h), because a plain `AkaoBank` cannot name its own game. That is fine for the PS1
// path and wrong for a converted song: the user's "the app still treats FF7 as the bank in use" is that
// string. When playback for a PS1 source runs through the target game's own sample set (derived from the
// supplied reference snapshot, see `Playback::load`), the transport says so instead.
std::string targetGameBankLabel(const std::string& driverId) {
  // THE LABEL IS A CATALOG SENTENCE (docs/21 Part III): it is shown on the transport and the Song Info
  // pane, so it was English prose inside a Japanese window. The VERSION/GAME name is data and stays.
  const std::string game = driverId == "ff4" ? "FF4" : driverId == "ff5" ? "FF5" : driverId == "ff6" ? "FF6" : "";
  if (game.empty()) return akseq::loc::tr("bank.name.target");
  return akseq::loc::tr("bank.name.targetGame", {{"game", game}});
}

// THE RENDER RATE IS NOW A SETTING, AND ONE NUMBER STILL DRIVES BOTH SIDES.
//
// It used to be a compile-time 48000 given to both the Player and the device, and the comment above it
// was right about why: the moment the two disagree, every envelope runs at the wrong speed with
// nothing to show for it. The Preferences pane lets the user pick 44100, 48000 or 96000, so the number
// is now `Playback::audioRate_` — resolved from the desc at the moment the stream is (re)opened and
// read by BOTH `options.sampleRate` and the device desc, so they still cannot drift apart. Everything
// below that used to multiply the constant now multiplies the member for the same reason.
//
// The audition buffers are sized for the HIGHEST rate the pane offers, so a rate change never has to
// reallocate a buffer that a pre-rendered note already lives in; the note's actual length is computed
// from the live rate.
constexpr unsigned kMaxSampleRate = 96000;
// THE AUDITION IS A HELD NOTE: key-on on press, key-off on release (the user's own wording). The source's
// note lasts `kAuditionHoldTicks`, and the pre-rendered buffer is extended in 8-second chunks by a worker
// while the key stays down. The old 1.5-second slot made a held note end on its own; a later key-up then
// found an already-ended slot (or replayed the release from silence), which is the reported bug.
constexpr int kAuditionHoldTicks = 480000;  // ~83 min at the audition's 120 BPM
constexpr double kAuditionInitialSeconds = 0.35;
constexpr double kAuditionExtendChunkSeconds = 8.0;
constexpr double kAuditionExtendMarginSeconds = 2.0;
// THE RING-OUT'S TWO NUMBERS: how long the note sounds in the ring-out buffer before it is released (48 ticks,
// about half a second at the auditioner's tempo), and where the handover starts (one second in, so the note's
// own release has already happened and what the user hears from there is the reverb decaying).
constexpr int kRingOutReleaseTicks = 48;

// ONE RENDERER FOR KEY-ON, HOLD EXTENSION AND KEY-OFF. The lambda copies every input it needs (the
// options, bank/material handles and N64 reverb settings); it touches no Playback member, so it is safe
// to run on the async workers.
[[nodiscard]] std::shared_ptr<const AuditionRenderFn> makeAuditionRenderer(
    const akseq::play::PlayerOptions& options, bool n64Target,
    const std::shared_ptr<const akseq::play::AkaoBank>& bank,
    const std::shared_ptr<const akseq::codec::n64::N64NativeBank>& nativeBank, int directArticulation,
    int audioRate, int n64ReverbSystem, int n64ReverbPreset,
    const std::optional<akseq::play::N64ReverbParameters>& n64ReverbParams, float reverbSendGain,
    int auditionReverb,
    const std::shared_ptr<const akseq::codec::n64::ConkerFxParameters>& conkerBus) {
  auto fn = std::make_shared<AuditionRenderFn>(
      [options, n64Target, bank, nativeBank, directArticulation, audioRate, n64ReverbSystem, n64ReverbPreset,
       n64ReverbParams, reverbSendGain, auditionReverb, conkerBus](const akseq::codec::akao::Sequence& seq,
                                                                   std::size_t frames,
                                                                   const std::atomic<bool>* cancel) {
        std::vector<std::int16_t> pcm(frames * 2, 0);
        bool usedN64 = false;
        // GENESIS-FAMILY ROWS ARE NOT SPU SAMPLES. A DAC/PWM/RF5C164 row lives in
        // `AkaoBank::sourcePcm`, and an FM row is a four-operator patch; the generic Player reads
        // SPU-style sample bytes and would audition both as silence. Render the one-note audition
        // through the same GenesisRenderer the sequencer uses, preserving the stereo image.
        if (bank != nullptr && !bank->genesisPatches.empty()) {
          akseq::hub::DocumentProjectionOptions projectionOptions;
          projectionOptions.sourceDriver = "genesis";
          auto projected = akseq::hub::projectDocument(seq, bank.get(), projectionOptions);
          if (projected.projected) {
            const auto plan = akseq::play::scheduleFromHub(projected.score);
            akseq::play::GenesisRendererConfig config;
            config.sampleRate = static_cast<unsigned>(std::max(1, audioRate));
            config.oversample = 2;
            config.targetDriver = "genesis";
            akseq::play::GenesisRenderer renderer(config, *bank);
            std::string error;
            if (renderer.configureFromPlan(plan, &error)) {
              std::vector<float> left(1024, 0.0f);
              std::vector<float> right(1024, 0.0f);
              std::size_t done = 0;
              while (done < frames) {
                if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) {
                  return std::vector<std::int16_t>{};
                }
                const std::size_t n = std::min<std::size_t>(left.size(), frames - done);
                renderer.render(left.data(), right.data(), n);
                for (std::size_t i = 0; i < n; ++i) {
                  pcm[(done + i) * 2] = static_cast<std::int16_t>(std::clamp<long long>(
                      std::llround(static_cast<double>(left[i]) * 32767.0), -32768, 32767));
                  pcm[(done + i) * 2 + 1] = static_cast<std::int16_t>(std::clamp<long long>(
                      std::llround(static_cast<double>(right[i]) * 32767.0), -32768, 32767));
                }
                done += n;
              }
              return pcm;
            }
          }
        }
        if (n64Target && bank != nullptr && nativeBank != nullptr && !nativeBank->samples.empty()) {
          if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) return std::vector<std::int16_t>{};
          usedN64 = renderN64AuditionPcm(
              seq, *bank, nativeBank, directArticulation, static_cast<unsigned>(audioRate), n64ReverbSystem,
              n64ReverbPreset, n64ReverbParams, reverbSendGain, auditionReverb <= 0, frames, pcm, conkerBus);
        }
        if (!usedN64) {
          akseq::play::Player player(seq, options);
          constexpr std::size_t kChunk = 4096;
          std::size_t done = 0;
          while (done < frames) {
            if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) return std::vector<std::int16_t>{};
            const std::size_t step = std::min(kChunk, frames - done);
            player.render(pcm.data() + done * 2, step);
            done += step;
          }
        }
        return pcm;
      });
  return fn;
}

// Called on the device thread. No allocation, no locking, no I/O (NFR-1), and exactly
// `frames * 2` samples written every time — a short write is a dropout, because the device has
// already been told how much it is getting.
void renderThunk(void* user, std::int16_t* interleaved, std::size_t frames) {
  auto* target = static_cast<Playback::RenderTarget*>(user);
  if (target != nullptr && target->self != nullptr) {
    target->self->renderForDevice(interleaved, frames);
  }
}

// STAMP THE PER-NOTE VELOCITY ONTO A PLAYBACK COPY'S NOTE EVENTS (the ffx/it velocity lane).
//
// WHY THE EVENTS AND NOT A SIDE LOOKUP. The Player builds its NoteOn cues from the model, and its velocity
// lane reads the cue's factor from `Event::operand` when `operandBytes > 0` — the FFX decoder's convention
// for a velocity byte. The Impulse Tracker velocity is a side table (`edit::NoteVelocities`) keyed by the
// note event's byte offset, so the playback copy is where the two meet. The DOCUMENT is untouched: the
// model must not gain bytes a format did not have (the reason the table exists at all).
//
// 127 IS UNITY AND IS NOT STAMPED: leaving `operandBytes == 0` gives the Player's "no velocity data" state
// (-1), whose gain factor is exactly 1, so an untouched note plays bit-identically to before this path
// existed, and a velocity the user really set to 127 means the same thing as "never touched".
void stampNoteVelocityForLane(akseq::codec::akao::Sequence& sequence,
                              const akseq::edit::NoteVelocities& velocities) {
  const std::size_t tracks = std::min<std::size_t>(sequence.tracks.size(), 255);
  for (std::size_t track = 0; track < tracks; ++track) {
    const auto trackId = static_cast<std::uint8_t>(track);
    if (!velocities.hasAny(trackId)) continue;
    for (akseq::codec::akao::Event& event : sequence.tracks[track].events) {
      if (event.category != akseq::codec::akao::Category::Note) continue;
      const int velocity = velocities.get(trackId, event.offset);
      if (velocity == akseq::edit::NoteVelocities::kDefault) continue;
      event.operand = velocity;
      event.operandBytes = 1;
    }
  }
}

// THE SEAMLESS RELOAD'S BLEND. The outgoing song is already in `outgoing`; the incoming one rendered the same
// window into `incoming`; the two are mixed with complementary linear weights across exactly one device
// period. WEIGHTS, NOT A FADE TO SILENCE, and that distinction is the whole point: a fade out and back in
// would leave an audible dip (two buffers = 10-20 ms of missing music), while a blend keeps the programme
// material continuous. It is click-free BY CONSTRUCTION — the first sample is 100 % outgoing, so it joins the
// previous buffer's waveform exactly, and the last is 100 % incoming, so it joins the next buffer's exactly.
// (The two Players are placed at the same tick, so they are the same music a few milliseconds apart at most;
// the weights are what make the seam continuous, not any alignment between them.)
void crossfadeSongs(std::int16_t* outgoing, const std::int16_t* incoming, std::size_t frames) noexcept {
  if (frames == 0) return;
  const float last = static_cast<float>(frames > 1 ? frames - 1 : 1);
  for (std::size_t frame = 0; frame < frames; ++frame) {
    const float t = static_cast<float>(frame) / last;
    for (std::size_t channel = 0; channel < 2; ++channel) {
      const std::size_t i = frame * 2 + channel;
      const float mixed = static_cast<float>(outgoing[i]) * (1.0f - t) + static_cast<float>(incoming[i]) * t;
      outgoing[i] = static_cast<std::int16_t>(std::lround(std::clamp(mixed, -32768.0f, 32767.0f)));
    }
  }
}

// THE TAIL'S DECLICK FADE (pause/stop): a raised-cosine gain from 1 at the tail's first frame to 0 at its
// last. `remaining` is the number of tail frames left INCLUDING this block's first frame; `total` is the
// window length chosen when the tail began. Frames at or past the end are written as silence — the tail is
// a bounded response, so the window's end IS the last audible frame, with no step to silence to click on.
void applyTailFade(std::int16_t* interleaved, std::size_t frames, std::int64_t remaining,
                   std::int64_t total) noexcept {
  if (interleaved == nullptr || frames == 0 || total <= 0) return;
  constexpr double kPi = 3.14159265358979323846;
  for (std::size_t frame = 0; frame < frames; ++frame) {
    const std::int64_t left = remaining - static_cast<std::int64_t>(frame);
    double gain = 0.0;
    if (left > 0) {
      const double progress = 1.0 - static_cast<double>(left) / static_cast<double>(total);
      gain = 0.5 * (1.0 + std::cos(kPi * std::clamp(progress, 0.0, 1.0)));
    }
    interleaved[frame * 2] = static_cast<std::int16_t>(
        std::lround(static_cast<double>(interleaved[frame * 2]) * gain));
    interleaved[frame * 2 + 1] = static_cast<std::int16_t>(
        std::lround(static_cast<double>(interleaved[frame * 2 + 1]) * gain));
  }
}

}  // namespace

akseq::codec::akao::Sequence prepareVelocityForPlayback(
    const akseq::codec::akao::Sequence& sequence,
    const akseq::edit::NoteVelocities& velocities, bool velocityLane) {
  if (velocities.empty()) return sequence;
  if (velocityLane) {
    // ffx / it: keep velocity as its own factor, stamped on the note events for the Player's lane.
    akseq::codec::akao::Sequence stamped = sequence;
    stampNoteVelocityForLane(stamped, velocities);
    return stamped;
  }
  // Every other target: merge the factor into the note's Volume/Expression level.
  return akseq::edit::expandVelocityForPlayback(sequence, velocities);
}

void Playback::beginTail() {
  // THE TAIL HAS TO BE HEARD, not computed and discarded.
  //
  // The first version of this rendered the decay into a scratch buffer and threw it away, which is
  // audibly identical to a hard cut: "when you pause or stop I am not hearing the reverb ring out,
  // instead everything goes instantly silent." It also left the delay lines frozen mid-decay, so the
  // leftover state dumped back in on resume — which is the second half of what was reported.
  //
  // SO THE TAIL IS RENDERED TO THE DEVICE. For the tail window the callback keeps calling
  // `Player::render` into the OUTPUT buffer, which advances the voices and the reverb exactly as
  // playback does. Two things are held back for that window:
  //
  //   * NO NEW NOTES. Every track is muted, and the Player's mute path applies a KEY-OFF — so the
  //     sounding voices release through their own ADSR instead of being cut, which is click-free by
  //     construction, and no further cue can start a note. The song's own mute state is saved and put
  //     back when the window ends.
  //   * THE POSITION DOES NOT MOVE. `heldTick_` is where the user paused, and `resumeSeek` puts the
  //     Player back there when play is pressed, so the cursor the readout shows and the frame the music
  //     resumes from are the same place.
  //
  // This is a SEQUENCER's behaviour, not the hardware's: the tail is allowed to ring for a musical
  // window rather than for whatever the SPU's registers would have produced.
  if (renderTarget_.player == nullptr) return;
  if (tailActive_.load(std::memory_order_relaxed)) return;  // already ringing
  // The playhead's frozen value for this ring-out, captured BEFORE anything clears `heldTick_`.
  tailHeldTick_ = heldTick_;
  savedMuteMask_.store(mutedMask_, std::memory_order_relaxed);
  renderTarget_.player->setMutedTracks(~std::uint64_t{0});  // all 64: key-off everything, start nothing
  const auto fadeFrames = static_cast<std::int64_t>(kTailSeconds * audioRate_);
  tailFramesLeft_.store(fadeFrames, std::memory_order_relaxed);
  tailFadeFrames_.store(fadeFrames, std::memory_order_relaxed);
  tailActive_.store(true, std::memory_order_relaxed);
}

void Playback::renderForDevice(std::int16_t* interleaved, std::size_t frames) {
  if (sandboxPlaying_.load(std::memory_order_relaxed) &&
      !sandboxIsAudition_.load(std::memory_order_relaxed)) {
    std::unique_lock<std::mutex> lock(sandboxMutex_, std::try_to_lock);
    if (lock.owns_lock() && sandboxPlayer_ != nullptr) {
      sandboxPlayer_->render(interleaved, frames);
      int peak = 0;
      for (std::size_t i = 0; i < frames * 2; ++i) {
        peak = std::max(peak, std::abs(static_cast<int>(interleaved[i])));
      }
      sandboxPeak_.store(std::max(sandboxPeak_.load(std::memory_order_relaxed), peak),
                         std::memory_order_relaxed);
      mixMetronome(interleaved, frames);
      mixAudition(interleaved, frames);
      return;
    }
    // THE RENDERER PREVIEW: the target's own engine, rendered as float and quantized into the device buffer. Same
    // duty as the Player branch above (metronome/audition mix, peak for the check), no Player in the signal path.
    if (lock.owns_lock() && sandboxRenderer_ != nullptr) {
      // THE SANDBOX LOOPS LIKE THE LOADED SONG (2026-11-15 parity): the session engine wraps at its loop marks
      // when the transport's loop toggle is on (`sdspLoopRequested_`, default on), and the OLD preview Player did
      // the same (options.loop = true). The renderer sandbox had no loop at all, so an engine preview played the
      // song once through and fell silent where the sequencer kept looping — the user's "no longer playing
      // exactly like the loaded song". The wrap is a seek: reset + silent pre-roll to the loop start, the same
      // cost the session engine's wrap pays (renderSdspBlock). A negative loop end (a sample audition) never wraps.
      const bool loopRequested = sandboxRendererLoopEndTick_ >= 0 &&
                                 sdspLoopRequested_.load(std::memory_order_relaxed);
      const bool marked = sandboxRendererLoopEndTick_ > sandboxRendererLoopStartTick_;
      if (loopRequested && (marked || sandboxRenderer_->lengthTicks() > 0)) {
        const std::int32_t startTick = marked ? sandboxRendererLoopStartTick_ : 0;
        const std::int32_t endTick = marked ? sandboxRendererLoopEndTick_ : sandboxRenderer_->lengthTicks();
        if (endTick > startTick) {
          const std::uint64_t endFrame = sandboxRenderer_->frameAtTick(endTick);
          if (endFrame > 0 &&
              sandboxRendererFrames_.load(std::memory_order_relaxed) >= endFrame) {
            const std::uint64_t startFrame = sandboxRenderer_->frameAtTick(startTick);
            sandboxRenderer_->reset();
            std::uint64_t remaining = startFrame;
            while (remaining > 0) {
              const std::size_t chunk = static_cast<std::size_t>(
                  std::min<std::uint64_t>(remaining, sandboxRendererLeft_.size()));
              std::fill_n(sandboxRendererLeft_.begin(), static_cast<std::ptrdiff_t>(chunk), 0.0f);
              std::fill_n(sandboxRendererRight_.begin(), static_cast<std::ptrdiff_t>(chunk), 0.0f);
              sandboxRenderer_->render(sandboxRendererLeft_.data(), sandboxRendererRight_.data(), chunk);
              remaining -= chunk;
            }
            sandboxRendererFrames_.store(startFrame, std::memory_order_relaxed);
            sandboxRendererWraps_.fetch_add(1, std::memory_order_relaxed);
          }
        }
      } else if (sdspOneShot_.load(std::memory_order_relaxed)) {
        // THE EFFECT PREVIEW IS ONE-SHOT TOO (docs/213): the sandbox renderer has no "finished" flag, so the
        // end is a key-off - without it a looped sample sustained through the whole preview. A preview with no
        // loop marks (a Lufia effect: `HubLoop` start/end -1) still has an end - the renderer's own length -
        // and the first version of this branch required `LoopEndTick >= 0`, so the exact case the user heard
        // was skipped.
        const std::int32_t endTick = sandboxRendererLoopEndTick_ > sandboxRendererLoopStartTick_
                                         ? sandboxRendererLoopEndTick_
                                         : sandboxRenderer_->lengthTicks();
        const std::uint64_t endFrame = sandboxRenderer_->frameAtTick(endTick);
        if (endFrame > 0 && sandboxRendererFrames_.load(std::memory_order_relaxed) >= endFrame &&
            !sandboxOneShotReleased_.exchange(true)) {
          sandboxRenderer_->releaseAll();
        }
      }
      const std::size_t capacity = std::min(frames, sandboxRendererLeft_.size());
      std::fill_n(sandboxRendererLeft_.begin(), capacity, 0.0f);
      std::fill_n(sandboxRendererRight_.begin(), capacity, 0.0f);
      sandboxRenderer_->render(sandboxRendererLeft_.data(), sandboxRendererRight_.data(), capacity);
      std::fill_n(interleaved, frames * 2, std::int16_t{0});
      int peak = 0;
      for (std::size_t frame = 0; frame < capacity; ++frame) {
        const auto quantize = [](float value) {
          return static_cast<std::int16_t>(std::lround(std::clamp(value, -1.0f, 1.0f) * 32767.0f));
        };
        const std::int16_t left = quantize(sandboxRendererLeft_[frame]);
        const std::int16_t right = quantize(sandboxRendererRight_[frame]);
        interleaved[frame * 2] = left;
        interleaved[frame * 2 + 1] = right;
        peak = std::max(peak, std::max(std::abs(static_cast<int>(left)), std::abs(static_cast<int>(right))));
      }
      sandboxPeak_.store(std::max(sandboxPeak_.load(std::memory_order_relaxed), peak),
                         std::memory_order_relaxed);
      sandboxRendererFrames_.fetch_add(capacity, std::memory_order_relaxed);
      mixMetronome(interleaved, frames);
      mixAudition(interleaved, frames);
      return;
    }
  }

  if (playing_.load(std::memory_order_relaxed)) {
    // THE NATIVE S-DSP RENDERER (docs/189 P3c-3 part 2b): when the engine path was enabled at load, this callback
    // renders the session's own plan through play::SdspEngine instead of the Player - no PlayStation SPU in the
    // signal path. The engine owns the block's metronome/audition mixing; the transport's playhead comes from its
    // own frame counter (Playback::currentTick). A buffer bigger than the pre-allocated scratch falls through to
    // the Player for THAT buffer only, which is a named refusal rather than a silent source switch mid-song.
    if (sdspRendererActive_.load(std::memory_order_relaxed)) {
      if (renderSdspBlock(interleaved, frames)) return;
    }
    // ---- THE SEAMLESS RELOAD (a model edit while the song is playing) -------------------------------------
    //
    // `load` published the incoming Player and is waiting for this callback to take it over. The voice handover
    // comes first: an EDIT of the playing song hands its live render state over and the incoming Player renders
    // this buffer from it, so the stream continues SAMPLE-FOR-SAMPLE — held notes keep sounding, the reverb tail
    // keeps ringing, and there is nothing to blend because the audio never stops (the user's second report: "the
    // entire playback stream goes silent until the next notes play... it needs to stay playing").
    //
    // Everything else that reloads while playing (a driver change, an output-target change, a different song)
    // must NOT inherit voices, and falls through to the crossfade below: a click-free seam, with the new
    // performance starting from the incoming Player's own (silent) state.
    akseq::play::Player* const incoming = pendingSwapPlayer_.load(std::memory_order_acquire);
    const bool mayCarry = pendingCarryState_.load(std::memory_order_acquire);
    if (incoming != nullptr && renderTarget_.player != nullptr && frames > 0) {
      akseq::play::Player* const outgoing = renderTarget_.player;
      if (mayCarry) {
        const std::uint64_t handoverFrame = outgoing->positionFrames();
        if (incoming->handoverSoundingStateFrom(*outgoing, handoverFrame)) {
          // THE HANDOVER, at the buffer boundary: the incoming Player now owns the outgoing one's sounding
          // state, so it renders this buffer and the next, and the outgoing Player is never rendered again.
          scheduleMetronome(handoverFrame, frames);
          renderTarget_.player = incoming;
          pendingSwapPlayer_.store(nullptr, std::memory_order_release);
          pendingCarryState_.store(false, std::memory_order_release);
          incoming->render(interleaved, frames);
          mixMetronome(interleaved, frames);
          mixAudition(interleaved, frames);
          swapDone_.store(true, std::memory_order_release);
          return;
        }
        // A REFUSED HANDOVER IS NOT A REASON TO STOP: fall through to the crossfade, which is still click-free.
        pendingCarryState_.store(false, std::memory_order_release);
      }
      if (crossfadeScratch_.size() >= frames * 2) {
        // THE CROSSFADE, for a reload that must not inherit the outgoing performance. The outgoing Player
        // renders this buffer; the incoming one is placed at the same musical tick, rendered alongside into the
        // scratch slot, and the two are blended across exactly this buffer. The swap lands at the buffer
        // boundary, so the next callback continues with the new Player.
        const std::uint64_t startFrames = outgoing->positionFrames();
        const std::int32_t startTick = outgoing->tickAtFrame(startFrames);
        scheduleMetronome(startFrames, frames);
        outgoing->render(interleaved, frames);
        // THE INCOMING SONG STARTS WHERE THE OUTGOING ONE IS. The seek is a request the Player applies at the
        // top of its next render — which is this call — so both Players cover the same tick window.
        incoming->seekToTick(startTick);
        incoming->render(crossfadeScratch_.data(), frames);
        crossfadeSongs(interleaved, crossfadeScratch_.data(), frames);
        // THE HANDOVER, at the buffer boundary. Published only after the blend has been written, so a reader
        // that sees the acknowledgement knows the outgoing Player is no longer being rendered.
        renderTarget_.player = incoming;
        pendingSwapPlayer_.store(nullptr, std::memory_order_release);
        swapDone_.store(true, std::memory_order_release);
        mixMetronome(interleaved, frames);
        mixAudition(interleaved, frames);
        return;
      }
    }
    // THE BEATS ARE PLACED BEFORE THE SONG IS RENDERED, from the frames this buffer is about to cover, so a click lands on
    // the frame of the beat rather than at the start of the buffer that happens to contain it.
    if (renderTarget_.player != nullptr) {
      scheduleMetronome(renderTarget_.player->positionFrames(), frames);
      renderTarget_.player->render(interleaved, frames);
      if (!renderTarget_.player->hasLoop() &&
          sdspLoopRequested_.load(std::memory_order_relaxed) &&
          renderTarget_.player->totalFrames() > 0 &&
          renderTarget_.player->finished()) {
        renderTarget_.player->rewind();
      }
    } else {
      std::fill_n(interleaved, frames * 2, std::int16_t{0});
    }

    // A CLICK IS AUDIBLE OVER THE SONG, which is what auditioning a key while a track plays means. Mixed
    // after the song's own render so the audition is added to it rather than replacing it.
    // THE METRONOME CLICK IS MIXED THE SAME WAY, so the beat is heard over the music rather than instead of it.
    mixMetronome(interleaved, frames);
    mixAudition(interleaved, frames);
    return;
  }

  // PAUSED OR STOPPED: ring the tail into the OUTPUT, and stop when the window closes.
  // THE ENGINE'S OWN TAIL (docs/189 P3c-3 part 4): the voices were keyed off, so keep rendering their release through
  // the engine for the same window the Player path uses. A stop's rewind lands when the window closes, not before.
  if (sdspRendererActive_.load(std::memory_order_relaxed) && sdspTailActive_.load(std::memory_order_relaxed)) {
    // THE TAIL IS ONE BOUNDED, FADED WINDOW for every path: pause and stop key the voices off, then the
    // output is ramped to silence over kTailSeconds. The old engine path ended early when every voice had
    // finished its release — but an instrument with a long (or zero-rate) release kept the tail at full
    // level until the 1.2 s window expired: the user's "a bit of a delay when a user clicks pause". The
    // window now bounds the response itself, whatever the patch's release does.
    const std::int64_t tailLeft = sdspTailFramesLeft_.load(std::memory_order_relaxed);
    if (tailLeft > 0) {
      sdspTailFramesLeft_.store(tailLeft - static_cast<std::int64_t>(frames), std::memory_order_relaxed);
      if (renderSdspBlock(interleaved, frames, /*allowLoop=*/false, tailLeft,
                          tailFadeFrames_.load(std::memory_order_relaxed))) {
        return;
      }
    }
    sdspTailFramesLeft_.store(0, std::memory_order_relaxed);
    sdspTailActive_.store(false, std::memory_order_relaxed);
    const std::int32_t rewindTick = sdspTailRewindTick_.exchange(-1, std::memory_order_relaxed);
    if (sdspTailRewind_.exchange(false, std::memory_order_relaxed) || rewindTick >= 0) {
      sdspSeekToFrame(sdspFrameAtTick(std::max<std::int32_t>(0, rewindTick)));
    }
    // The window is closed: fall through to the silence branch, which writes the buffer and mixes auditions.
  }
  if (tailActive_.load(std::memory_order_relaxed)) {
    const auto left = tailFramesLeft_.load(std::memory_order_relaxed);
    if (left > 0) {
      tailFramesLeft_.store(left - static_cast<std::int64_t>(frames), std::memory_order_relaxed);
      if (renderTarget_.player != nullptr) {
        // Into the OUTPUT buffer, not a scratch one — that is the whole fix. The fade is applied to the
        // music BEFORE the metronome and audition mixes, which are not part of the paused song.
        renderTarget_.player->render(interleaved, frames);
        applyTailFade(interleaved, frames, left, tailFadeFrames_.load(std::memory_order_relaxed));
        mixMetronome(interleaved, frames);
        mixAudition(interleaved, frames);
        return;
      }
    }
    // The window has closed: restore the song's own mute state and apply any stop rewind that was waiting
    // for the ring-out to finish. Both happen HERE, on the render thread, because they must land after the
    // last tail frame and before anything else renders.
    if (renderTarget_.player != nullptr) {
      renderTarget_.player->setMutedTracks(savedMuteMask_.load(std::memory_order_relaxed));
      if (pendingRewind_.exchange(false, std::memory_order_relaxed)) {
        renderTarget_.player->rewind();
      }
    }
    tailFramesLeft_.store(0, std::memory_order_relaxed);
    tailActive_.store(false, std::memory_order_relaxed);
  }

  // Silence, and drain pending requests.
  //
  // `rewind()` and `seekToTick()` are REQUESTS the render thread applies at the top of `Player::render`, so
  // with nothing calling render a stop never actually rewound — the check caught that ("stop: tick=104 FAIL:
  // did not rewind"). `render(nullptr, 0)` performs the drain and has nothing to mix.
  //
  // A PENDING STOP REWIND IS APPLIED HERE TOO, not only where a ring-out ends. Making the rewind depend on
  // a tail having run meant a stop with no tail running left the request pending forever, and the transport
  // reported the tail's end position instead of zero.
  // A COUNT-IN CLICK IS AUDIBLE BEFORE THE SONG STARTS (the user's lead-in): the transport is not playing yet, so this is
  // the silence branch — the click is mixed into the empty buffer and that is all that is heard.
  std::fill(interleaved, interleaved + frames * 2, std::int16_t{0});
  mixMetronome(interleaved, frames);

  if (sdspRendererActive_.load(std::memory_order_relaxed)) {
    const std::int32_t idleSeekTick = sdspSeekTick_.exchange(-1, std::memory_order_relaxed);
    if (idleSeekTick >= 0) {
      sdspSeekToFrame(sdspFrameAtTick(idleSeekTick));
    }
  }
  if (renderTarget_.player != nullptr) {
    // A pending stop rewind is asked for HERE, immediately before the drain that applies it, and never
    // earlier. Asking for it and draining in the same pass is what makes the reset land: a rewind requested
    // in `stop()` on the UI thread is a REQUEST that stays pending until the render thread drains it, and
    // anything that renders in between consumes it while the cursor is only part-way through the tail.
    if (pendingRewind_.exchange(false, std::memory_order_relaxed)) {
      renderTarget_.player->rewind();
    }
    renderTarget_.player->render(nullptr, 0);
  }
  // A STOPPED TRANSPORT STILL AUDITIONS. A key click with the transport stopped is the common case — that
  // is what "audition the instrument" means before you play — and the silence written just above is what
  // the audition is mixed into.
  mixAudition(interleaved, frames);
}

// ---------------------------------------------------------------------------
// Note auditioning
// ---------------------------------------------------------------------------

void Playback::playAudition(int program, int key, int velocity) {
  playAuditionFromBank(bank_, image_, program, key, velocity);
}

void Playback::playAuditionFromBank(const std::shared_ptr<const akseq::play::AkaoBank>& bank,
                                    const std::vector<std::uint8_t>& image, int program, int key,
                                    int velocity, int reverbType, bool noiseFlag,
                                    int volume, int expression, int pan, int transpose, int tuning) {
  // THE BANK IS THE ONLY REQUIREMENT. It and the image are what make a click sound like the instrument
  // rather than like a tone, so without a bank there is nothing honest to render and silence is better than
  // a beep. A PLAYER is not required: the device renders the audition over silence when no song is loaded,
  // which is the state the mapping modal is used in.
  if (bank == nullptr) return;
  // Start the device if nothing has - a preview must be audible before the import creates a Player.
  if (output_ == nullptr) startAudio();
  if (key < 0 || key > 127) return;
  velocity = std::clamp(velocity, akseq::edit::NoteVelocities::kMin, akseq::edit::NoteVelocities::kMax);

  // THE TWO FLAGS THE IMPORT CARRIES, resolved once, here, so the sequence below is built with them:
  //
  //   * the REVERB preset the caller chose, unless the app is bypassing reverb — auditioning through a reverb
  //     the song will not have would be a lie about the import, which is the one thing this column exists to
  //     prevent;
  //   * the NOISE clock for the noise flag, from the same helper the converter uses, at the middle of the
  //     2A03's sixteen period codes.
  const int auditionNoiseClock = akseq::codec::nes::spuNoiseClockFor(8);
  const int auditionReverb = reverbBypassed_ ? -1 : reverbType;

  // A ONE-NOTE SEQUENCE: select the program, then play the key. `0xA1` ProgramChange is the event the
  // Player's cue builder turns into CueKind::Program, and its operand IS the articulation index — so
  // asking for the program by number is asking for exactly the instrument the track is playing.
  akseq::codec::akao::Sequence one;
  one.ppqn = akseq::codec::akao::kPpqn;
  akseq::codec::akao::Track track;
  track.offset = 0;

  akseq::codec::akao::Event programEvent;
  programEvent.offset = 0;
  programEvent.opcode = 0xA1;
  programEvent.operandBytes = 1;
  programEvent.raw[0] = static_cast<std::uint8_t>(program & 0x7F);
  programEvent.category = akseq::codec::akao::Category::Control;
  programEvent.mnemonic = "ProgramChange";
  programEvent.tick = 0;
  programEvent.operand = program & 0x7F;
  track.events.push_back(programEvent);

  if (volume > 0 && volume <= 127) {
    akseq::codec::akao::Event volEv;
    volEv.offset = 0;
    volEv.opcode = 0xA3;
    volEv.operandBytes = 1;
    volEv.raw[0] = static_cast<std::uint8_t>(volume);
    volEv.category = akseq::codec::akao::Category::Control;
    volEv.mnemonic = "Volume";
    volEv.tick = 0;
    volEv.operand = volume;
    track.events.push_back(volEv);
  }
  if (expression > 0 && expression <= 127) {
    akseq::codec::akao::Event expEv;
    expEv.offset = 0;
    expEv.opcode = 0xA8;
    expEv.operandBytes = 1;
    expEv.raw[0] = static_cast<std::uint8_t>(expression);
    expEv.category = akseq::codec::akao::Category::Control;
    expEv.mnemonic = "Expression";
    expEv.tick = 0;
    expEv.operand = expression;
    track.events.push_back(expEv);
  }
  if (pan >= 0 && pan <= 127) {
    akseq::codec::akao::Event panEv;
    panEv.offset = 0;
    panEv.opcode = 0xAA;
    panEv.operandBytes = 1;
    panEv.raw[0] = static_cast<std::uint8_t>(pan);
    panEv.category = akseq::codec::akao::Category::Control;
    panEv.mnemonic = "Pan";
    panEv.tick = 0;
    panEv.operand = pan;
    track.events.push_back(panEv);
  }
  if (transpose != 0) {
    akseq::codec::akao::Event transEv;
    transEv.offset = 0;
    transEv.opcode = 0xC0;
    transEv.operandBytes = 1;
    transEv.raw[0] = static_cast<std::uint8_t>(transpose & 0xFF);
    transEv.category = akseq::codec::akao::Category::Control;
    transEv.mnemonic = "Transpose";
    transEv.tick = 0;
    transEv.operand = transpose;
    track.events.push_back(transEv);
  }
  if (tuning != 0) {
    akseq::codec::akao::Event tuneEv;
    tuneEv.offset = 0;
    tuneEv.opcode = 0xD8;
    tuneEv.operandBytes = 1;
    tuneEv.raw[0] = static_cast<std::uint8_t>(tuning & 0xFF);
    tuneEv.category = akseq::codec::akao::Category::Control;
    tuneEv.mnemonic = "Tuning";
    tuneEv.tick = 0;
    tuneEv.operand = tuning;
    track.events.push_back(tuneEv);
  }

  // THE NOISE FLAG, when the caller asked for it: the same two events the import emits for a noise row
  // (`0xC4 NoiseOn` + `0xAC NoiseClock`), so what the user hears is what the imported song will play. The user:
  // *"we also need to make the noise play when the preview plays if their noise checkboxes are enabled"*. The
  // clock is the middle of the 2A03's sixteen period codes — the audition is one note at a fixed key and the
  // row's own code belongs to the source note rather than to this audition, so a representative code is the
  // honest choice and is named as one.
  if (noiseFlag) {
    akseq::codec::akao::Event noiseOn;
    noiseOn.offset = 0;
    noiseOn.opcode = 0xC4;
    noiseOn.category = akseq::codec::akao::Category::Control;
    noiseOn.mnemonic = "NoiseOn";
    noiseOn.tick = 0;
    track.events.push_back(noiseOn);

    akseq::codec::akao::Event noiseClock;
    noiseClock.offset = 0;
    noiseClock.opcode = 0xAC;
    noiseClock.operandBytes = 1;
    noiseClock.raw[0] = static_cast<std::uint8_t>(auditionNoiseClock);
    noiseClock.category = akseq::codec::akao::Category::Control;
    noiseClock.mnemonic = "NoiseClock";
    noiseClock.tick = 0;
    noiseClock.operand = auditionNoiseClock;
    track.events.push_back(noiseClock);

    akseq::codec::akao::Event noiseVol;
    noiseVol.offset = 0;
    noiseVol.opcode = 0xA3;
    noiseVol.operandBytes = 1;
    noiseVol.raw[0] = 64;
    noiseVol.category = akseq::codec::akao::Category::Control;
    noiseVol.mnemonic = "Volume";
    noiseVol.tick = 0;
    noiseVol.operand = 64;
    track.events.push_back(noiseVol);
  }

  akseq::codec::akao::Event note;
  note.offset = 1;  // The Player reads the CATEGORY, the key and the duration, not the opcode byte — a note's pitch and its
  // length are packed into one opcode in the real stream, and this event is built rather than decoded.
  //
  // THE DURATION IS LONGER THAN THE SLOT, on purpose: the keyboard's key-off is the RELEASE (see
  // `stopAudition`), so the note must still be sustaining when the buffer ends, however long the hold.
  // The old fixed 96-tick note made every key click a one-second blip no matter what the finger did.
  note.opcode = 0x80;
  note.category = akseq::codec::akao::Category::Note;
  note.mnemonic = "Note";
  note.tick = 0;
  note.key = key;
  note.duration = kAuditionHoldTicks;  // the key-up (or the buffer's end) is what ends it
  track.events.push_back(note);

  akseq::codec::akao::Event end;
  end.offset = 2;
  end.opcode = 0xFF;
  end.category = akseq::codec::akao::Category::End;
  end.mnemonic = "End";
  end.tick = kAuditionHoldTicks;
  track.events.push_back(end);
  track.endTick = kAuditionHoldTicks;
  track.reachedEnd = true;
  // THE REVERB SWITCH, at the very front of the track exactly as the import places it: the preset lives in the
  // sequence header (`reverbType`, set on the copy below) and `0xC2 ReverbOn` is what lets the track into it,
  // so an audition needs BOTH or it plays dry while the header claims a preset. The user: *"can you make the
  // reverb apply to the output preview sounds?"*
  if (auditionReverb > 0) {
    akseq::codec::akao::Event reverbOn;
    reverbOn.offset = 0;
    reverbOn.opcode = 0xC2;
    reverbOn.category = akseq::codec::akao::Category::Control;
    reverbOn.mnemonic = "ReverbOn";
    reverbOn.tick = 0;
    track.events.insert(track.events.begin(), reverbOn);
  }
  one.tracks.push_back(std::move(track));
  // The PRESET half, in the header of the sequence the auditioner is built from: `0xC2 ReverbOn` above lets the
  // track into the reverb, and this halfword is which reverb that is. Set on `one` before the velocity pass
  // copies it, so an audition with a non-default velocity cannot lose it.
  if (auditionReverb > 0) one.reverbType = static_cast<std::uint16_t>(auditionReverb);

  // THE VELOCITY IS APPLIED THE WAY THE VELOCITY LANE APPLIES IT, through the one function that owns that
  // arithmetic, so a key clicked quietly sounds the same as a note dragged quiet in the lane. The sequence
  // handed to the auditioner is the RENDER-ONLY expansion; `one` itself is never touched, and nothing here
  // is ever exported.
  akseq::codec::akao::Sequence toPlay = one;
  if (velocity != akseq::edit::NoteVelocities::kDefault) {
    akseq::edit::NoteVelocities auditionVelocity;
    auditionVelocity.set(0, 1, velocity);  // note event offset 1: see `note.offset` above
    toPlay = akseq::edit::expandVelocityForPlayback(one, auditionVelocity);
  }

  akseq::play::PlayerOptions options;
  options.sampleRate = audioRate_;
  options.quality = renderQuality();
  options.bank = bank;
  // The drum kits (0xEC) live in the sequence overlay rather than in the sample bank, so the auditioner
  // gets the same image the song's own Player did.
  options.image = image;
  options.loop = false;
  applySourcePitchPolicy(options, playbackTargetDriverId_, playbackSourceDriverId_);
  const bool n64Target = playbackTargetDriverId_ == "n64";
  if (n64ReverbSystem_ >= 0 || n64Target || playbackSourceDriverId_ == "n64") {
    options.unboundedPitch = true;
  }
  if (auditionReverb > 0 && (n64ReverbSystem_ >= 0 || n64Target)) {
    options.useN64Reverb = true;
    options.n64ReverbSystem = n64ReverbSystem_ >= 0 ? n64ReverbSystem_ : 0;
    options.n64ReverbPreset = n64ReverbPreset_;
    options.n64ReverbParams = n64ReverbParams_;
  }

  std::shared_ptr<const akseq::codec::n64::N64NativeBank> effectiveN64Bank;
  if (n64Target && bank != nullptr && !bank->empty()) {
    effectiveN64Bank = (bank == bank_ && n64NativeBank_ != nullptr && !n64NativeBank_->samples.empty())
                           ? n64NativeBank_
                           : synthesizeN64NativeBankFromAkaoBank(*bank);
  }
  auto renderer = makeAuditionRenderer(
      options, n64Target, bank, effectiveN64Bank, /*directArticulation=*/-1, audioRate_, n64ReverbSystem_,
      n64ReverbPreset_, n64ReverbParams_, static_cast<float>(reverbWet_) / 100.0f, auditionReverb,
      conkerAuxBus_);
  const std::size_t auditionFrames = std::max<std::size_t>(
      1, static_cast<std::size_t>(static_cast<double>(audioRate_) * kAuditionInitialSeconds));
  std::vector<std::int16_t> pcm = (*renderer)(toPlay, auditionFrames, nullptr);

  {
    std::lock_guard<std::mutex> lock(auditionMutex_);
    auditionRingOutPcm_.clear();
    if (auditionReverb > 0) auditionRingOutStart_ = static_cast<std::size_t>(audioRate_);
    auditionReverb_ = auditionReverb;
    // The source is kept for EVERY audition now: the hold extension re-renders the same note, and a
    // dry key-up still applies its ADSR fade to the (extended) buffer.
    auditionSource_ = toPlay;
    hasAuditionSource_ = true;
    auditionBank_ = bank;
    auditionImage_ = image;
    auditionSampleRate_ = audioRate_;
    auditionUsedN64_ = n64Target && effectiveN64Bank != nullptr && !effectiveN64Bank->samples.empty();
    auditionDirectArticulation_ = -1;
    auditionN64Bank_ = effectiveN64Bank;
    auditionN64System_ = n64ReverbSystem_ >= 0 ? n64ReverbSystem_ : 0;
    auditionN64Preset_ = n64ReverbPreset_;
    auditionN64Params_ = n64ReverbParams_;
    auditionN64SendGain_ = static_cast<float>(reverbWet_) / 100.0f;
    auditionRenderer_ = renderer;
  }

  // THE PEAK, taken here because this is the only moment the whole slot is known and this thread owns it.
  // A peak of 0 means the note resolved to nothing — the bank has no sample for this key and program, or the
  // envelope closed before a single frame — and a silent key click is a defect the user cannot distinguish
  // from "the click did nothing".
  int peak = 0;
  for (std::int16_t sample : pcm) peak = std::max(peak, std::abs(static_cast<int>(sample)));

  // PUBLISH THE WHOLE NOTE AND THEN ITS CURSOR, both inside the lock, so the device thread can never read
  // a half-written slot: it sees either the previous note or this one complete. Any superseded background
  // render is cancelled atomically and detached rather than joined on the UI thread.
  {
    std::lock_guard<std::mutex> lock(auditionMutex_);
    if (auditionKeyOffJob_ != nullptr) {
      auditionKeyOffJob_->cancelled.store(true, std::memory_order_relaxed);
      auditionKeyOffJob_.reset();
    }
    if (auditionExtendJob_ != nullptr) {
      auditionExtendJob_->cancelled.store(true, std::memory_order_relaxed);
      auditionExtendJob_.reset();
    }
    auditionKeyOffRewind_ = 0;
    auditionReleaseStarted_ = false;
    auditionPcm_ = std::move(pcm);
    auditionPos_ = 0;
    ++auditionCount_;
    lastAuditionProgram_ = program & 0x7F;
    lastAuditionKey_ = key;
    if (bank != nullptr) {
      const std::size_t artIdx = bank->articulationForProgram(program);
      if (artIdx < bank->articulations.size()) {
        lastAuditionAdsr_ = bank->articulations[artIdx].adsrFields;
        hasAuditionAdsr_ = true;
      } else {
        hasAuditionAdsr_ = false;
      }
    } else {
      hasAuditionAdsr_ = false;
    }
    auditionPeak_ = peak;
    auditionActive_.store(true, std::memory_order_relaxed);
  }
  maintainAuditionHold();

  // AND THE DEVICE HAS TO BE RUNNING, or the buffer is never mixed and the click is silent. Starting it
  // here rather than requiring the user to press play is the whole point of an audition; a machine with no
  // device degrades to silence, which is what `startAudio` already reports in `status_`.
  if (output_ == nullptr || !output_->isRunning()) startAudio();
}

void Playback::playAuditionForSample(int sampleId, int key, int velocity,
                                     const std::array<std::uint8_t, 8>& adsr,
                                     int reverbType, int volume, int pan) {
  playAuditionSampleFromBank(bank_, image_, sampleId, key, velocity, adsr, reverbType, volume, pan);
}

void Playback::playAuditionSampleFromBank(const std::shared_ptr<const akseq::play::AkaoBank>& bank,
                                         const std::vector<std::uint8_t>& image, int sampleId,
                                         int key, int velocity,
                                         const std::array<std::uint8_t, 8>& adsr,
                                         int reverbType, int volume, int pan) {
  if (bank == nullptr) return;
  if (output_ == nullptr) startAudio();
  if (key < 0 || key > 127) return;
  if (sampleId < 0 || static_cast<std::size_t>(sampleId) >= bank->articulationCount()) return;
  velocity = std::clamp(velocity, akseq::edit::NoteVelocities::kMin, akseq::edit::NoteVelocities::kMax);

  akseq::codec::akao::Sequence one;
  one.ppqn = akseq::codec::akao::kPpqn;
  akseq::codec::akao::Track track;
  track.offset = 0;

  akseq::codec::akao::Event programEvent;
  programEvent.offset = 0;
  programEvent.opcode = 0xA1;
  programEvent.operandBytes = 1;
  programEvent.raw[0] = static_cast<std::uint8_t>(sampleId & 0x7F);
  programEvent.category = akseq::codec::akao::Category::Control;
  programEvent.mnemonic = "ProgramChange";
  programEvent.tick = 0;
  programEvent.operand = sampleId & 0x7F;
  track.events.push_back(programEvent);

  int offset = 1;
  auto addAdsr = [&](std::uint8_t opcode, std::uint8_t val) {
    akseq::codec::akao::Event e;
    e.offset = offset++;
    e.opcode = opcode;
    e.operandBytes = 1;
    e.raw[0] = val;
    e.operand = val;
    e.category = akseq::codec::akao::Category::Control;
    e.mnemonic = "Adsr";
    e.tick = 0;
    track.events.push_back(e);
  };

  addAdsr(0xAD, adsr[0]);
  addAdsr(0xAE, adsr[1]);
  addAdsr(0xAF, adsr[2]);
  addAdsr(0xB1, adsr[3]);
  addAdsr(0xB2, adsr[4]);
  addAdsr(0xB7, adsr[5]);
  addAdsr(0xBB, adsr[6]);
  addAdsr(0xBF, adsr[7]);

  if (volume > 0 && volume <= 127) {
    akseq::codec::akao::Event volEv;
    volEv.offset = offset++;
    volEv.opcode = 0xA3;
    volEv.operandBytes = 1;
    volEv.raw[0] = static_cast<std::uint8_t>(volume);
    volEv.category = akseq::codec::akao::Category::Control;
    volEv.mnemonic = "Volume";
    volEv.tick = 0;
    volEv.operand = volume;
    track.events.push_back(volEv);
  }
  if (pan >= 0 && pan <= 127) {
    akseq::codec::akao::Event panEv;
    panEv.offset = offset++;
    panEv.opcode = 0xAA;
    panEv.operandBytes = 1;
    panEv.raw[0] = static_cast<std::uint8_t>(pan);
    panEv.category = akseq::codec::akao::Category::Control;
    panEv.mnemonic = "Pan";
    panEv.tick = 0;
    panEv.operand = pan;
    track.events.push_back(panEv);
  }

  const std::uint32_t noteOffset = static_cast<std::uint32_t>(offset++);
  akseq::codec::akao::Event note;
  note.offset = noteOffset;
  note.opcode = 0x80;
  note.category = akseq::codec::akao::Category::Note;
  note.mnemonic = "Note";
  note.tick = 0;
  note.key = key;
  note.duration = kAuditionHoldTicks;
  track.events.push_back(note);

  akseq::codec::akao::Event end;
  end.offset = offset++;
  end.opcode = 0xFF;
  end.category = akseq::codec::akao::Category::End;
  end.mnemonic = "End";
  end.tick = kAuditionHoldTicks;
  track.events.push_back(end);
  track.endTick = kAuditionHoldTicks;
  track.reachedEnd = true;

  const int auditionReverb = reverbBypassed_ ? -1 : reverbType;
  if (auditionReverb > 0) {
    akseq::codec::akao::Event reverbOn;
    reverbOn.offset = 0;
    reverbOn.opcode = 0xC2;
    reverbOn.category = akseq::codec::akao::Category::Control;
    reverbOn.mnemonic = "ReverbOn";
    reverbOn.tick = 0;
    track.events.insert(track.events.begin(), reverbOn);
    one.reverbType = static_cast<std::uint16_t>(auditionReverb);
  }

  one.tracks.push_back(std::move(track));

  akseq::codec::akao::Sequence toPlay = one;
  if (velocity != akseq::edit::NoteVelocities::kDefault) {
    akseq::edit::NoteVelocities auditionVelocity;
    auditionVelocity.set(0, noteOffset, velocity);
    toPlay = akseq::edit::expandVelocityForPlayback(one, auditionVelocity);
  }

  akseq::play::PlayerOptions options;
  options.sampleRate = audioRate_;
  options.quality = renderQuality();
  options.bank = bank;
  options.image = image;
  options.loop = false;
  options.directArticulation = static_cast<std::size_t>(sampleId);
  applySourcePitchPolicy(options, playbackTargetDriverId_, playbackSourceDriverId_);
  const bool n64Target = playbackTargetDriverId_ == "n64";
  if (n64ReverbSystem_ >= 0 || n64Target || playbackSourceDriverId_ == "n64") {
    options.unboundedPitch = true;
  }
  if (auditionReverb > 0 && (n64ReverbSystem_ >= 0 || n64Target)) {
    options.useN64Reverb = true;
    options.n64ReverbSystem = n64ReverbSystem_ >= 0 ? n64ReverbSystem_ : 0;
    options.n64ReverbPreset = n64ReverbPreset_;
    options.n64ReverbParams = n64ReverbParams_;
  }

  std::shared_ptr<const akseq::codec::n64::N64NativeBank> effectiveN64Bank;
  if (n64Target && bank != nullptr && !bank->empty()) {
    effectiveN64Bank = (bank == bank_ && n64NativeBank_ != nullptr && !n64NativeBank_->samples.empty())
                           ? n64NativeBank_
                           : synthesizeN64NativeBankFromAkaoBank(*bank);
  }
  auto renderer = makeAuditionRenderer(
      options, n64Target, bank, effectiveN64Bank, /*directArticulation=*/sampleId, audioRate_,
      n64ReverbSystem_, n64ReverbPreset_, n64ReverbParams_, static_cast<float>(reverbWet_) / 100.0f,
      auditionReverb, conkerAuxBus_);
  const std::size_t auditionFrames = std::max<std::size_t>(
      1, static_cast<std::size_t>(static_cast<double>(audioRate_) * kAuditionInitialSeconds));
  std::vector<std::int16_t> pcm = (*renderer)(toPlay, auditionFrames, nullptr);

  int peak = 0;
  for (std::int16_t sample : pcm) peak = std::max(peak, std::abs(static_cast<int>(sample)));

  {
    std::lock_guard<std::mutex> lock(auditionMutex_);
    if (auditionKeyOffJob_ != nullptr) {
      auditionKeyOffJob_->cancelled.store(true, std::memory_order_relaxed);
      auditionKeyOffJob_.reset();
    }
    if (auditionExtendJob_ != nullptr) {
      auditionExtendJob_->cancelled.store(true, std::memory_order_relaxed);
      auditionExtendJob_.reset();
    }
    auditionKeyOffRewind_ = 0;
    auditionReleaseStarted_ = false;
    auditionPcm_ = std::move(pcm);
    auditionPos_ = 0;
    ++auditionCount_;
    lastAuditionProgram_ = sampleId;
    lastAuditionKey_ = key;
    lastAuditionAdsr_ = adsr;
    hasAuditionAdsr_ = true;
    auditionPeak_ = peak;
    auditionRingOutPcm_.clear();
    if (auditionReverb > 0) {
      auditionRingOutStart_ = static_cast<std::size_t>(audioRate_);
    }
    auditionReverb_ = auditionReverb;
    auditionSource_ = toPlay;
    hasAuditionSource_ = true;
    auditionBank_ = bank;
    auditionImage_ = image;
    auditionSampleRate_ = audioRate_;
    auditionUsedN64_ = n64Target && effectiveN64Bank != nullptr && !effectiveN64Bank->samples.empty();
    auditionDirectArticulation_ = sampleId;
    auditionN64Bank_ = effectiveN64Bank;
    auditionN64System_ = n64ReverbSystem_ >= 0 ? n64ReverbSystem_ : 0;
    auditionN64Preset_ = n64ReverbPreset_;
    auditionN64Params_ = n64ReverbParams_;
    auditionN64SendGain_ = static_cast<float>(reverbWet_) / 100.0f;
    auditionRenderer_ = renderer;
    auditionActive_.store(true, std::memory_order_relaxed);
  }
  maintainAuditionHold();

  if (output_ == nullptr || !output_->isRunning()) startAudio();
}

void Playback::playAuditionGenesisTimed(const std::shared_ptr<const akseq::play::AkaoBank>& bank,
                                        int key, double holdSeconds, double tailSeconds) {
  if (bank == nullptr || bank->articulationCount() == 0) return;
  if (output_ == nullptr) startAudio();
  key = std::clamp(key, 0, 127);
  holdSeconds = std::clamp(holdSeconds, 0.05, 6.0);
  tailSeconds = std::clamp(tailSeconds, 0.05, 3.0);

  const int rate = static_cast<int>(std::max<unsigned>(8000u, audioRate_));
  const int holdTicks = std::max(1, static_cast<int>(std::lround(holdSeconds * akseq::codec::akao::kPpqn * 2.0)));
  const int totalTicks = holdTicks + std::max(1, static_cast<int>(std::lround(tailSeconds * akseq::codec::akao::kPpqn * 2.0)));
  const std::size_t totalFrames = std::max<std::size_t>(
      1, static_cast<std::size_t>(std::llround((holdSeconds + tailSeconds) * static_cast<double>(rate))));

  akseq::codec::akao::Sequence one;
  one.ppqn = akseq::codec::akao::kPpqn;
  akseq::codec::akao::Track track;
  track.offset = 0;

  akseq::codec::akao::Event programEvent;
  programEvent.offset = 0;
  programEvent.opcode = 0xA1;
  programEvent.operandBytes = 1;
  programEvent.raw[0] = 0;
  programEvent.category = akseq::codec::akao::Category::Control;
  programEvent.mnemonic = "ProgramChange";
  programEvent.tick = 0;
  programEvent.operand = 0;
  track.events.push_back(programEvent);

  akseq::codec::akao::Event note;
  note.offset = 1;
  note.opcode = 0x80;
  note.category = akseq::codec::akao::Category::Note;
  note.mnemonic = "Note";
  note.tick = 0;
  note.key = key;
  note.duration = holdTicks;
  track.events.push_back(note);

  akseq::codec::akao::Event end;
  end.offset = 2;
  end.opcode = 0xFF;
  end.category = akseq::codec::akao::Category::End;
  end.mnemonic = "End";
  end.tick = totalTicks;
  track.events.push_back(end);
  track.endTick = totalTicks;
  track.reachedEnd = true;
  one.tracks.push_back(std::move(track));

  akseq::hub::DocumentProjectionOptions projectionOptions;
  projectionOptions.sourceDriver = "genesis";
  const auto projected = akseq::hub::projectDocument(one, bank.get(), projectionOptions);
  if (!projected.projected) return;
  const auto plan = akseq::play::scheduleFromHub(projected.score);
  akseq::play::GenesisRendererConfig config;
  config.sampleRate = static_cast<unsigned>(rate);
  config.oversample = 2;
  config.targetDriver = "genesis";
  akseq::play::GenesisRenderer renderer(config, *bank);
  std::string error;
  if (!renderer.configureFromPlan(plan, &error)) return;

  std::vector<std::int16_t> pcm(totalFrames * 2, 0);
  std::vector<float> left(1024, 0.0f);
  std::vector<float> right(1024, 0.0f);
  std::size_t done = 0;
  int peak = 0;
  while (done < totalFrames) {
    const std::size_t n = std::min<std::size_t>(left.size(), totalFrames - done);
    renderer.render(left.data(), right.data(), n);
    for (std::size_t i = 0; i < n; ++i) {
      const auto l = static_cast<std::int16_t>(std::clamp<long long>(
          std::llround(static_cast<double>(left[i]) * 32767.0), -32768, 32767));
      const auto r = static_cast<std::int16_t>(std::clamp<long long>(
          std::llround(static_cast<double>(right[i]) * 32767.0), -32768, 32767));
      pcm[(done + i) * 2] = l;
      pcm[(done + i) * 2 + 1] = r;
      peak = std::max(peak, std::max(std::abs(static_cast<int>(l)), std::abs(static_cast<int>(r))));
    }
    done += n;
  }

  {
    std::lock_guard<std::mutex> lock(auditionMutex_);
    if (auditionKeyOffJob_ != nullptr) {
      auditionKeyOffJob_->cancelled.store(true, std::memory_order_relaxed);
      auditionKeyOffJob_.reset();
    }
    if (auditionExtendJob_ != nullptr) {
      auditionExtendJob_->cancelled.store(true, std::memory_order_relaxed);
      auditionExtendJob_.reset();
    }
    auditionKeyOffRewind_ = 0;
    auditionReleaseStarted_ = true;  // finite one-shot: never spawn infinite hold extension
    auditionPcm_ = std::move(pcm);
    auditionPos_ = 0;
    ++auditionCount_;
    lastAuditionProgram_ = 0;
    lastAuditionKey_ = key;
    lastAuditionAdsr_ = bank->articulations[0].adsrFields;
    hasAuditionAdsr_ = true;
    auditionPeak_ = peak;
    auditionRingOutPcm_.clear();
    auditionReverb_ = -1;
    hasAuditionSource_ = false;
    auditionRenderer_.reset();
    auditionSampleRate_ = rate;
    auditionActive_.store(true, std::memory_order_relaxed);
  }

  if (output_ == nullptr || !output_->isRunning()) startAudio();
}

void Playback::debugAdvanceAudition(int frames) {
  if (!akseq::base::debugEnvSet("AKSEQ_AUDITION_FLAG_CHECK")) return;
  const std::size_t count = static_cast<std::size_t>(frames > 0 ? frames : 0);
  if (count == 0) return;
  std::vector<std::int16_t> scratch(count * 2, 0);
  mixAudition(scratch.data(), count);  // the same call the device callback makes, so the cursor moves the same way
}

// HOW MUCH AUDIO IS STILL AHEAD OF THE CURSOR. The gated check prints this after a stop: a reverb audition that
// rang out has seconds of decay left to play, while the dry path's 1/8 s fade leaves almost nothing. A number,
// so "it rings out" is measured rather than asserted.
long long Playback::auditionTailEnergy() {
  std::lock_guard<std::mutex> lock(auditionMutex_);
  if (!auditionActive_.load(std::memory_order_relaxed)) return 0;
  const std::size_t frames = auditionPcm_.size() / 2;
  long long sum = 0;
  for (std::size_t i = auditionPos_; i < frames; ++i) {
    sum += std::abs(static_cast<int>(auditionPcm_[i * 2])) +
           std::abs(static_cast<int>(auditionPcm_[i * 2 + 1]));
  }
  return sum;
}

// THE HELD-NOTE EXTENSION. Called from the UI's 8 ms play/transport poll (before the "no song" early
// return, because a sample audition works with no song loaded). When the pre-rendered slot is within two
// seconds of its end and the key is still down, render eight more seconds of the SAME note on a worker.
// The device thread replaces the buffer when the worker finishes; the prefix is deterministic, so the
// cursor continues without a click. `stopAudition` marks the release started, which stops adoption.
void Playback::maintainAuditionHold() {
  if (!auditionActive_.load(std::memory_order_relaxed)) return;
  std::unique_lock<std::mutex> lock(auditionMutex_, std::try_to_lock);
  if (!lock.owns_lock()) return;
  if (!auditionActive_.load(std::memory_order_relaxed)) return;
  if (auditionReleaseStarted_ || auditionKeyOffJob_ != nullptr) return;
  if (auditionExtendJob_ != nullptr) return;
  if (auditionRenderer_ == nullptr) return;
  const std::size_t rate = std::max<std::size_t>(1, static_cast<std::size_t>(audioRate_));
  const std::size_t available = auditionPcm_.size() / 2;
  const std::size_t pos = auditionPos_;
  const std::size_t margin =
      static_cast<std::size_t>(static_cast<double>(rate) * kAuditionExtendMarginSeconds);
  if (available > pos + margin) return;
  const std::size_t chunk =
      std::max<std::size_t>(rate, static_cast<std::size_t>(
                                      static_cast<double>(rate) * kAuditionExtendChunkSeconds));
  const std::size_t target = std::max(available, pos) + chunk;
  auto renderer = auditionRenderer_;
  auto source = auditionSource_;
  auto job = std::make_shared<AuditionAsyncJob>();
  auditionExtendJob_ = job;
  lock.unlock();
  std::thread([job = std::move(job), renderer = std::move(renderer), source = std::move(source), target]() {
    auto pcm = (*renderer)(source, target, &job->cancelled);
    if (!job->cancelled.load(std::memory_order_relaxed) && !pcm.empty()) {
      job->pcm = std::move(pcm);
      job->ready.store(true, std::memory_order_release);
    }
  }).detach();
}

void Playback::stopAudition() {
  if (sandboxIsAudition_.load(std::memory_order_relaxed) &&
      sandboxPlaying_.load(std::memory_order_relaxed)) {
    std::lock_guard<std::mutex> sLock(sandboxMutex_);
    if (sandboxRenderer_ != nullptr) {
      sandboxRenderer_->releaseAll();
      sandboxOneShotReleased_.store(true, std::memory_order_relaxed);
    }
  }
  // UNIQUE_LOCK, not lock_guard: the key-off re-render below is the expensive part (a full 8 s Player
  // render), and AUDIT UI-04 is that it ran while holding the audio mutex -- stalling the device thread for
  // the whole render, which is audible exactly when the user asked for a smooth ring-out. The render now
  // happens with the mutex RELEASED; all shared state is still read and written only while it is held.
  std::unique_lock<std::mutex> lock(auditionMutex_);
  if (!auditionActive_.load(std::memory_order_relaxed)) return;
  const std::size_t available = auditionPcm_.size() / 2;
  if (available == 0) return;
  // The cursor can sit at the end while a hold extension is still in flight; clamp so the key-off
  // still happens rather than leaving the slot active forever.
  const std::size_t pos = std::min(auditionPos_, available - 1);
  auditionReleaseStarted_ = true;
  if (auditionExtendJob_ != nullptr) {
    auditionExtendJob_->cancelled.store(true, std::memory_order_relaxed);
    auditionExtendJob_.reset();
  }

  // THE RING-OUT FIRST. When this audition is playing through a reverb preset, the stop hands over to the
  // ring-out buffer's tail and leaves the slot ACTIVE, so the device keeps mixing the decay to the end of the
  // slot: the user asked for exactly this — *"the output preview when playing the reverb needs to ring out when
  // a user hits stop"* — and the release fade below is what used to delete it (a 1/8 s ramp, then the buffer is
  // truncated at that point, so there was nothing left to ring).
  // ===================== PLAY IS A KEY ON, STOP IS A KEY OFF =====================
  //
  // The user: *"leave the channel active, and treat the play and stop as key on and key off."* So the source is
  // kept, and a stop re-renders THE SAME audition with its note released exactly at the cursor — the voice's own
  // release and the reverb's own decay then continue from the true state, with no buffer swap and no crossfade
  // to smear. The first `pos` frames of the re-render are identical to what has already been heard (the sequence
  // is unchanged up to the release, and the Player is deterministic), so mixing resumes at `pos` seamlessly.
  if (hasAuditionSource_ && auditionReverb_ > 0) {
    akseq::codec::akao::Sequence released = auditionSource_;
    int noteTicks = 0;
    if (!released.tracks.empty()) {
      // FRAMES TO TICKS at the audition's own tempo: the one-note sequence carries no tempo event, so the
      // Player's default 120 BPM applies and a tick is `1 / (2 * kPpqn)` of a second.
      const double ticksPerFrame =
          static_cast<double>(akseq::codec::akao::kPpqn * 2) / static_cast<double>(audioRate_);
      noteTicks = std::max(1, static_cast<int>(static_cast<double>(pos) * ticksPerFrame));
      for (akseq::codec::akao::Event& event : released.tracks[0].events) {
        if (event.category == akseq::codec::akao::Category::Note) event.duration = noteTicks;
      }
    }
    akseq::play::PlayerOptions options;
    options.sampleRate = auditionSampleRate_;
    options.quality = renderQuality();
    options.bank = auditionBank_;
    options.image = auditionImage_;
    options.loop = false;
    options.directArticulation =
        auditionDirectArticulation_ >= 0 ? static_cast<std::size_t>(auditionDirectArticulation_) : SIZE_MAX;
    applySourcePitchPolicy(options, playbackTargetDriverId_, playbackSourceDriverId_);
    if (n64ReverbSystem_ >= 0 || playbackTargetDriverId_ == "n64" || playbackSourceDriverId_ == "n64") {
      options.unboundedPitch = true;
    }
    if (n64ReverbSystem_ >= 0 || playbackTargetDriverId_ == "n64") {
      options.useN64Reverb = true;
      options.n64ReverbSystem = auditionN64System_;
      options.n64ReverbPreset = auditionN64Preset_;
      options.n64ReverbParams = auditionN64Params_;
    }
    const bool useN64Worker = auditionUsedN64_ && auditionBank_ != nullptr && auditionN64Bank_ != nullptr;
    const int directArt = auditionDirectArticulation_;
    const auto n64BankCopy = auditionN64Bank_;
    const int n64Sys = auditionN64System_;
    const int n64Pre = auditionN64Preset_;
    const auto n64Par = auditionN64Params_;
    const float n64Send = auditionN64SendGain_;
    // AUDIT UI-04, OFF-THREAD. The render used to run here on the GUI thread (first with the audio mutex
    // held, then with it released). Both halves were real: the mutex stalled the device, and the work still
    // froze the window. The render is now launched on a worker and adopted by the DEVICE thread in
    // mixAudition when it is ready. Nothing shared is touched here: the lambda captures copies only, and the
    // pending future is published under the lock so the mixer never sees a half-assigned one.
    const std::size_t rewind = static_cast<std::size_t>(audioRate_) / 32;  // ~31 ms, offsets render-ahead
    // Render through the held cursor and then eight seconds of release/reverb tail. A fixed 8-second
    // buffer from frame 0 could never reach the release point of a long hold.
    const std::size_t auditionFrames =
        pos + static_cast<std::size_t>(options.sampleRate) * 8;
    if (auditionKeyOffJob_ != nullptr) {
      auditionKeyOffJob_->cancelled.store(true, std::memory_order_relaxed);
      auditionKeyOffJob_.reset();
    }
    auto job = std::make_shared<AuditionAsyncJob>();
    auditionKeyOffJob_ = job;
    auditionKeyOffRewind_ = rewind;
    ++auditionRingOuts_;
    lock.unlock();
    std::thread([job = std::move(job), released = std::move(released), options, pos, auditionFrames, useN64Worker,
                 directArt, n64BankCopy, n64Sys, n64Pre, n64Par, n64Send, bus = conkerAuxBus_]() {
      std::vector<std::int16_t> full(auditionFrames * 2, 0);
      bool renderedN64 = false;
      if (useN64Worker && options.bank != nullptr) {
        if (job->cancelled.load(std::memory_order_relaxed)) return;
        renderedN64 = renderN64AuditionPcm(
            released, *options.bank, n64BankCopy, directArt,
            static_cast<unsigned>(options.sampleRate), n64Sys, n64Pre, n64Par,
            n64Send, /*reverbBypassed=*/false, auditionFrames, full, bus);
      }
      if (!renderedN64) {
        akseq::play::Player player(released, options);
        constexpr std::size_t kChunk = 4096;
        std::size_t done = 0;
        while (done < auditionFrames) {
          if (job->cancelled.load(std::memory_order_relaxed)) return;
          const std::size_t step = std::min(kChunk, auditionFrames - done);
          player.render(full.data() + done * 2, step);
          done += step;
        }
      }
      if (job->cancelled.load(std::memory_order_relaxed)) return;
      if (akseq::base::debugEnvSet("AKSEQ_AUDITION_FLAG_CHECK")) {
        long long tail = 0;
        for (std::size_t i = pos; i < full.size() / 2; ++i) {
          tail += std::abs(static_cast<int>(full[i * 2])) +
                  std::abs(static_cast<int>(full[i * 2 + 1]));
        }
        std::fprintf(stderr,
                     "audition key-off: released at frame %zu, tail energy %lld\n",
                     pos, tail);
      }
      job->pcm = std::move(full);
      job->ready.store(true, std::memory_order_release);
    }).detach();
    return;  // the channel stays active; mixAudition swaps in the release/reverb tail when it is ready
  }

  if (auditionReverb_ > 0 && auditionRingOutPcm_.size() / 2 > static_cast<std::size_t>(auditionSampleRate_)) {
    // A CROSSFADE, NOT A JUMP. Handing the slot straight over to the ring-out buffer was a STEP from a loud
    // sustained note to a quiet decaying tail — the user heard exactly that: *"it's when you stop you hard kill
    // the volume so you don't let the reverb ring out"* — and it stayed a step however much tail followed it.
    // So the note is released over `kReleaseCrossfadeFrames` while the tail rises underneath it, which is what a
    // real key-off does.
    const std::size_t noteFrames = available - pos;
    const std::size_t tailStart = static_cast<std::size_t>(auditionSampleRate_);
    const std::size_t tailFrames = auditionRingOutPcm_.size() / 2 - tailStart;
    const std::size_t fade = std::min({noteFrames, tailFrames, static_cast<std::size_t>(auditionSampleRate_) / 8});
    std::vector<std::int16_t> joined((fade + tailFrames) * 2, 0);
    for (std::size_t i = 0; i < fade; ++i) {
      const double g = static_cast<double>(i) / static_cast<double>(fade);  // 0 -> note, 1 -> tail
      for (int ch = 0; ch < 2; ++ch) {
        const double note = static_cast<double>(auditionPcm_[(pos + i) * 2 + ch]) * (1.0 - g);
        const double tail =
            static_cast<double>(auditionRingOutPcm_[(tailStart + i) * 2 + ch]) * g;
        joined[i * 2 + ch] = static_cast<std::int16_t>(std::clamp(note + tail, -32768.0, 32767.0));
      }
    }
    for (std::size_t i = fade; i < fade + tailFrames; ++i) {
      for (int ch = 0; ch < 2; ++ch) {
        joined[i * 2 + ch] = auditionRingOutPcm_[(tailStart + (i - fade)) * 2 + ch];
      }
    }
    // THE JOIN'S BIGGEST SAMPLE STEP, gated: the number that says whether this is a crossfade or a cut. A hard
    // handover's first frame differs from the last frame of the note by the note's own amplitude; a crossfaded
    // one stays close to the waveform's own step.
    if (akseq::base::debugEnvSet("AKSEQ_AUDITION_FLAG_CHECK")) {
      int biggestStep = 0;
      for (std::size_t i = 1; i < joined.size() / 2; ++i) {
        biggestStep = std::max(biggestStep, std::abs(static_cast<int>(joined[i * 2]) -
                                                     static_cast<int>(joined[(i - 1) * 2])));
      }
      std::fprintf(stderr,
                   "audition ring-out: crossfade %zu frames, tail %zu frames, biggest sample step at the join "
                   "= %d (hard cut would be the note's own amplitude)\n",
                   fade, tailFrames, biggestStep);
    }
    auditionPcm_ = std::move(joined);
    auditionRingOutPcm_.clear();
    auditionPos_ = 0;
    ++auditionRingOuts_;
    return;  // still active: the tail plays out
  }

  if (hasAuditionAdsr_) {
    // Stepping the SPU envelope from key-on up to pos, then calling keyOff()
    // and ticking to compute the release curve from the shown ADSR.
    chip::spu::Envelope env;
    env.configure(akseq::play::adsrFromFields(lastAuditionAdsr_.data()));
    env.keyOn();
    for (std::size_t i = 0; i < pos; ++i) {
      env.tick();
    }
    const std::int32_t levelAtKeyOff = env.level;
    env.keyOff();

    std::size_t fade = 0;
    const std::size_t maxRelease = std::min<std::size_t>(available - pos, static_cast<std::size_t>(audioRate_) * 4);
    while (fade < maxRelease && env.isOn() && env.level > 0) {
      const double g = levelAtKeyOff > 0
                           ? (static_cast<double>(env.level) / static_cast<double>(levelAtKeyOff))
                           : 0.0;
      const auto left = static_cast<double>(auditionPcm_[(pos + fade) * 2]) * g;
      const auto right = static_cast<double>(auditionPcm_[(pos + fade) * 2 + 1]) * g;
      auditionPcm_[(pos + fade) * 2] =
          static_cast<std::int16_t>(std::clamp(left, -32768.0, 32767.0));
      auditionPcm_[(pos + fade) * 2 + 1] =
          static_cast<std::int16_t>(std::clamp(right, -32768.0, 32767.0));
      ++fade;
      env.tick();
    }
    if (fade == 0) {
      const std::size_t clickFade =
          std::min<std::size_t>(available - pos, static_cast<std::size_t>(64));
      for (std::size_t i = 0; i < clickFade; ++i) {
        const double g = 1.0 - static_cast<double>(i) / static_cast<double>(clickFade);
        auditionPcm_[(pos + i) * 2] = static_cast<std::int16_t>(auditionPcm_[(pos + i) * 2] * g);
        auditionPcm_[(pos + i) * 2 + 1] =
            static_cast<std::int16_t>(auditionPcm_[(pos + i) * 2 + 1] * g);
      }
      fade = clickFade;
    }
    auditionPcm_.resize((pos + fade) * 2);
    hasAuditionAdsr_ = false;
  } else {
    const std::size_t fade = std::min<std::size_t>(available - pos, static_cast<std::size_t>(audioRate_) / 8);
    for (std::size_t i = 0; i < fade; ++i) {
      const double g = 1.0 - static_cast<double>(i) / static_cast<double>(fade);
      const auto left = static_cast<double>(auditionPcm_[(pos + i) * 2]) * g;
      const auto right = static_cast<double>(auditionPcm_[(pos + i) * 2 + 1]) * g;
      auditionPcm_[(pos + i) * 2] =
          static_cast<std::int16_t>(std::clamp(left, -32768.0, 32767.0));
      auditionPcm_[(pos + i) * 2 + 1] =
          static_cast<std::int16_t>(std::clamp(right, -32768.0, 32767.0));
    }
    auditionPcm_.resize((pos + fade) * 2);
  }
}

void Playback::playSandbox(std::unique_ptr<akseq::play::Player> player) {
  if (player == nullptr) {
    stopSandbox();
    return;
  }
  if (output_ == nullptr || !output_->isRunning()) startAudio();

  // If running headless or without active stream, pre-render a test slice to measure peak
  if (output_ == nullptr || !output_->isRunning()) {
    std::int16_t testBuf[1024];
    std::fill(std::begin(testBuf), std::end(testBuf), std::int16_t{0});
    player->render(testBuf, 512);
    int peak = 0;
    for (std::int16_t s : testBuf) peak = std::max(peak, std::abs(static_cast<int>(s)));
    sandboxPeak_.store(peak, std::memory_order_relaxed);
    player->rewind();
  }

  {
    std::lock_guard<std::mutex> lock(sandboxMutex_);
    sandboxPlayer_ = std::move(player);
    sandboxIsAudition_.store(false, std::memory_order_relaxed);
    sandboxOneShotReleased_.store(false, std::memory_order_relaxed);
    sandboxPlaying_.store(true, std::memory_order_relaxed);
    ++sandboxPlayCount_;
  }
}

void Playback::stopSandbox() {
  std::lock_guard<std::mutex> lock(sandboxMutex_);
  sandboxPlaying_.store(false, std::memory_order_relaxed);
  sandboxIsAudition_.store(false, std::memory_order_relaxed);
  sandboxOneShotReleased_.store(false, std::memory_order_relaxed);
  sandboxPlayer_.reset();
  sandboxRenderer_.reset();
  sandboxRendererLabel_.clear();
  sandboxRendererSampleRate_ = 0;
  sandboxRendererTempoBpm_ = 0.0;
  sandboxRendererLoopStartTick_ = 0;
  sandboxRendererLoopEndTick_ = 0;
  sandboxRendererFrames_.store(0, std::memory_order_relaxed);
  sandboxRendererWraps_.store(0, std::memory_order_relaxed);
}

void Playback::playSandboxRenderer(std::unique_ptr<akseq::play::Renderer> renderer, std::string label,
                                   unsigned sampleRate, double tempoBpm, std::int32_t loopStartTick,
                                   std::int32_t loopEndTick) {
  if (renderer == nullptr) {
    stopSandbox();
    return;
  }
  if (output_ == nullptr || !output_->isRunning()) startAudio();
  const bool isSampleAudition = (loopEndTick < 0 && label == "GC/Wii source sample");
  {
    std::lock_guard<std::mutex> lock(sandboxMutex_);
    // THE CALLBACK'S SCRATCH IS SIZED UNDER THE LOCK BEFORE THE RENDERER IS PUBLISHED (the audio path never allocates).
    if (sandboxRendererLeft_.size() < 8192) sandboxRendererLeft_.assign(8192, 0.0f);
    if (sandboxRendererRight_.size() < 8192) sandboxRendererRight_.assign(8192, 0.0f);
    sandboxPlayer_.reset();
    sandboxRenderer_ = std::move(renderer);
    // THE PREVIEW ANSWERS THE TRANSPORT'S REVERB BUTTONS EXACTLY LIKE THE LOADED SONG (2026-11-15 parity):
    // the session engine is pushed this state at build and live, so a preview that ignored it would sound a
    // different mix. (The buttons keep a SOUNDING sandbox in step through the same setters.)
    sandboxRenderer_->setReverbBypassed(reverbBypassed_);
    sandboxRenderer_->setReverbSoloed(reverbSoloed_);
    sandboxRendererLabel_ = std::move(label);
    sandboxRendererSampleRate_ = sampleRate;
    sandboxRendererTempoBpm_ = tempoBpm;
    sandboxRendererLoopStartTick_ = loopStartTick;
    sandboxRendererLoopEndTick_ = loopEndTick;
    sandboxRendererFrames_.store(0, std::memory_order_relaxed);
    sandboxRendererWraps_.store(0, std::memory_order_relaxed);
    sandboxOneShotReleased_.store(false, std::memory_order_relaxed);
    sandboxIsAudition_.store(isSampleAudition, std::memory_order_relaxed);
    sandboxPlaying_.store(true, std::memory_order_relaxed);
    ++sandboxPlayCount_;
  }
}

bool Playback::updateSandboxGenesisBankLive(
    const std::shared_ptr<const akseq::play::AkaoBank>& bank) {
  if (bank == nullptr) return false;
  std::lock_guard<std::mutex> lock(sandboxMutex_);
  if (!sandboxPlaying_.load(std::memory_order_relaxed) || sandboxRenderer_ == nullptr) {
    return false;
  }
  auto* genesis = dynamic_cast<akseq::play::GenesisRenderer*>(sandboxRenderer_.get());
  if (genesis == nullptr) return false;
  genesis->updateBankLive(*bank);
  return true;
}

std::string Playback::sandboxRendererLabelForCheck() const {
  std::lock_guard<std::mutex> lock(sandboxMutex_);
  return sandboxRenderer_ != nullptr ? sandboxRendererLabel_ : std::string("(no sandbox renderer)");
}

std::string Playback::sandboxRendererReportForCheck() const {
  std::lock_guard<std::mutex> lock(sandboxMutex_);
  if (sandboxRenderer_ == nullptr) return "sandbox-renderer: none";
  const akseq::play::RendererStatus status = sandboxRenderer_->status();
  return "sandbox-renderer: label=\"" + sandboxRendererLabel_ + "\" frames=" +
         std::to_string(sandboxRendererFrames_.load(std::memory_order_relaxed)) + " voices=" +
         std::to_string(sandboxRenderer_->soundingVoiceCount()) + " started=" +
         std::to_string(status.notesStarted) + " ended=" + std::to_string(status.notesEnded) +
         " stolen=" + std::to_string(status.notesStolen) + " missing=" +
         std::to_string(status.missingSamples);
}

bool Playback::isSandboxPlaying() const {
  if (!sandboxPlaying_.load(std::memory_order_relaxed)) return false;
  if (sandboxIsAudition_.load(std::memory_order_relaxed) &&
      playing_.load(std::memory_order_relaxed)) {
    return false;
  }
  return true;
}

std::int32_t Playback::sandboxCurrentTick() const {
  std::lock_guard<std::mutex> lock(sandboxMutex_);
  if (sandboxPlayer_ != nullptr) {
    return sandboxPlayer_->tickAtFrame(sandboxPlayer_->positionFrames());
  }
  return 0;
}

// THE SANDBOX PREVIEW'S VU STATE (the user, 2026-11-03: "Is there a way to make the VU meters play when a
// song is previewing?"). See the declaration's note for why this is GUI-thread only and lock-free.
//
// THE STALE SNAPSHOT IS NOT POSSIBLE IN THE SHIPPED PATH: this is only read while `isSandboxPlaying()` is
// true, and `stopSandbox` clears both the flag and the Player under the mutex in that order, so the whole
// method either sees the running preview's Player or the empty one.
Playback::SandboxMeterSnapshot Playback::sandboxMeterSnapshot() const {
  SandboxMeterSnapshot snapshot;
  snapshot.track.fill(0xFF);
  if (!sandboxPlaying_.load(std::memory_order_relaxed)) return snapshot;
  // THE ENGINE PREVIEW FEEDS THE STRIP FROM ITS OWN VOICES (docs/189 P5): a sounding voice lights its cell; the three
  // levels carry the engine's envelope, which is the only per-voice gain it publishes.
  if (sandboxRenderer_ != nullptr) {
    const akseq::play::RendererStatus status = sandboxRenderer_->status();
    snapshot.dynamicAllocation = sandboxRenderer_->voiceCapacity() > 8;
    for (std::size_t voice = 0; voice < snapshot.track.size(); ++voice) {
      const akseq::play::SdspVoiceView view = sandboxRenderer_->voiceView(voice);
      if (!view.active) continue;
      snapshot.sounding |= (1ull << voice);
      const auto level = static_cast<std::uint16_t>(std::clamp(view.envelope, 0.0, 1.0) * 32767.0);
      snapshot.adsr[voice] = level;
      snapshot.full[voice] = level;
      snapshot.volume[voice] = 32767;
      snapshot.track[voice] = view.track < 0 ? 0xFF : static_cast<std::uint8_t>(view.track & 0xFF);
    }
    snapshot.drops = static_cast<std::uint32_t>(status.notesStolen);
    return snapshot;
  }
  if (sandboxPlayer_ == nullptr) return snapshot;
  const akseq::play::Player& player = *sandboxPlayer_;
  snapshot.sounding = player.soundingVoices();
  snapshot.dynamicAllocation =
      player.allocationPolicy() == akseq::config::ChannelAllocation::LowestPriority;
  snapshot.drops = player.dynamicDrops();
  for (std::size_t voice = 0; voice < snapshot.track.size(); ++voice) {
    // THE THREE LEVELS ARE ALWAYS COPIED: which one the strip draws depends on its ADSR/VOL/FULL mode, and
    // switching modes while a preview plays must not change a cell's height because the data was not read.
    snapshot.adsr[voice] = player.voiceLevel(voice);
    snapshot.volume[voice] = player.voiceVolLevel(voice);
    snapshot.full[voice] = player.voiceFullLevel(voice);
    // THE SERVED TRACK ONLY IN DYNAMIC MODE. In OneToOne the strip labels cells with the hardware channel
    // and never draws the track number, and `voiceStatus` answers that case by scanning the track map once
    // per voice - pointless work on a 125 Hz poll for a label that is not drawn.
    if (snapshot.dynamicAllocation) snapshot.track[voice] = player.voiceStatus(voice).track;
  }
  return snapshot;
}

unsigned Playback::sandboxSampleRate() {
  std::lock_guard<std::mutex> lock(sandboxMutex_);
  if (sandboxPlayer_ != nullptr) return sandboxPlayer_->sampleRate();
  return sandboxRenderer_ != nullptr ? sandboxRendererSampleRate_ : 0u;
}

int Playback::sandboxVoiceCapacity() const {
  std::lock_guard<std::mutex> lock(sandboxMutex_);
  return sandboxRenderer_ != nullptr ? static_cast<int>(sandboxRenderer_->voiceCapacity()) : 0;
}

int Playback::debugRenderSandboxPeak(int frames) {
  if (frames <= 0) return 0;
  std::lock_guard<std::mutex> lock(sandboxMutex_);
  // THE ENGINE PREVIEW RENDERS AS FLOAT; the harness reads the same device-domain peak a Player preview reports.
  if (sandboxRenderer_ != nullptr) {
    std::vector<float> left(static_cast<std::size_t>(frames), 0.0F);
    std::vector<float> right(static_cast<std::size_t>(frames), 0.0F);
    sandboxRenderer_->render(left.data(), right.data(), static_cast<std::size_t>(frames));
    int peak = 0;
    for (std::size_t frame = 0; frame < static_cast<std::size_t>(frames); ++frame) {
      for (const float value : {left[frame], right[frame]}) {
        peak = std::max(peak, std::abs(static_cast<int>(std::lround(std::clamp(value, -1.0F, 1.0F) * 32767.0F))));
      }
    }
    sandboxPeak_.store(std::max(sandboxPeak_.load(std::memory_order_relaxed), peak),
                       std::memory_order_relaxed);
    sandboxRendererFrames_.fetch_add(static_cast<std::uint64_t>(frames), std::memory_order_relaxed);
    return peak;
  }
  if (sandboxPlayer_ == nullptr) return 0;
  std::vector<std::int16_t> buffer(static_cast<std::size_t>(frames) * 2, 0);
  sandboxPlayer_->render(buffer.data(), static_cast<std::size_t>(frames));
  int peak = 0;
  for (const std::int16_t sample : buffer) {
    peak = std::max(peak, std::abs(static_cast<int>(sample)));
  }
  sandboxPeak_.store(std::max(sandboxPeak_.load(std::memory_order_relaxed), peak),
                     std::memory_order_relaxed);
  return peak;
}

void Playback::debugRenderSandboxChannels(int frames, double* leftEnergy, double* rightEnergy) {
  if (leftEnergy != nullptr) *leftEnergy = 0.0;
  if (rightEnergy != nullptr) *rightEnergy = 0.0;
  if (frames <= 0) return;
  std::lock_guard<std::mutex> lock(sandboxMutex_);
  if (sandboxRenderer_ != nullptr) {
    std::vector<float> left(static_cast<std::size_t>(frames), 0.0F);
    std::vector<float> right(static_cast<std::size_t>(frames), 0.0F);
    sandboxRenderer_->render(left.data(), right.data(), static_cast<std::size_t>(frames));
    double engineLeft = 0.0;
    double engineRight = 0.0;
    for (std::size_t frame = 0; frame < static_cast<std::size_t>(frames); ++frame) {
      engineLeft += std::abs(static_cast<double>(left[frame]));
      engineRight += std::abs(static_cast<double>(right[frame]));
    }
    if (leftEnergy != nullptr) *leftEnergy = engineLeft;
    if (rightEnergy != nullptr) *rightEnergy = engineRight;
    return;
  }
  if (sandboxPlayer_ == nullptr) return;
  std::vector<std::int16_t> buffer(static_cast<std::size_t>(frames) * 2, 0);
  sandboxPlayer_->render(buffer.data(), static_cast<std::size_t>(frames));
  double left = 0.0;
  double right = 0.0;
  for (std::size_t i = 0; i < static_cast<std::size_t>(frames); ++i) {
    left += std::abs(static_cast<double>(buffer[i * 2]));
    right += std::abs(static_cast<double>(buffer[i * 2 + 1]));
  }
  if (leftEnergy != nullptr) *leftEnergy = left;
  if (rightEnergy != nullptr) *rightEnergy = right;
}

std::string Playback::debugSandboxSession() {
  std::lock_guard<std::mutex> lock(sandboxMutex_);
  if (sandboxRenderer_ != nullptr) {
    // THE SOURCE MATERIAL FACTS OF THE ENGINE PREVIEW (for the FFX check): a PS2 SPU2 preview keeps the polyphonic voice
    // pool and the measured SPU2 rooms - the engine is that architecture, so these are its own facts, not a Player option.
    std::string facts = "engine=" + sandboxRendererLabel_ + " voices=" +
                        std::to_string(sandboxRenderer_->soundingVoiceCount());
    if (sandboxRendererLabel_.find("SPU2 engine") != std::string::npos) {
      facts += " polyphonic=1 spu2=1";
    }
    return facts;
  }
  if (sandboxPlayer_ == nullptr) return "(no sandbox player)";
  return std::string("polyphonic=") + (sandboxPlayer_->polyphonicTracksEnabled() ? "1" : "0") +
         " spu2=" + (sandboxPlayer_->spu2ReverbActive() ? "1" : "0") +
         " voices=" + std::to_string(sandboxPlayer_->voiceCount());
}

std::string Playback::debugSandboxEffectsSummary() {
  std::lock_guard<std::mutex> lock(sandboxMutex_);
  if (sandboxRenderer_ != nullptr) {
    // THE ECHO IS MEASURED, NOT ASSUMED: the label says whether the plan carries the S-DSP echo state; the energy says
    // whether the unit has actually emitted a wet tail (the N-SPC preview echo check).
    std::string summary = "engine=" + sandboxRendererLabel_;
    if (sandboxRendererLabel_.find("snesEcho[present") != std::string::npos) {
      const auto* sdsp = dynamic_cast<const akseq::play::SdspRenderer*>(sandboxRenderer_.get());
      const double energy = sdsp != nullptr ? sdsp->echoWetEnergy() : 0.0;
      summary += ",audible=" + std::to_string(static_cast<std::uint64_t>(energy));
    }
    return summary;
  }
  if (sandboxPlayer_ == nullptr) return "(no sandbox player)";
  return sandboxPlayer_->effectsDebugSummary();
}

double Playback::debugSandboxBpm() {
  std::lock_guard<std::mutex> lock(sandboxMutex_);
  if (sandboxRenderer_ != nullptr) return sandboxRendererTempoBpm_;
  if (sandboxPlayer_ == nullptr) return 0.0;
  return sandboxPlayer_->bpmAtTick(0);
}

std::string Playback::debugSandboxAllocation() {
  std::lock_guard<std::mutex> lock(sandboxMutex_);
  if (sandboxRenderer_ != nullptr) return "OneToOne";
  if (sandboxPlayer_ == nullptr) return "(no sandbox player)";
  return sandboxPlayer_->allocationPolicy() == akseq::config::ChannelAllocation::LowestPriority
             ? "LowestPriority"
             : "OneToOne";
}

int Playback::debugSandboxVoiceCount() {
  std::lock_guard<std::mutex> lock(sandboxMutex_);
  if (sandboxRenderer_ != nullptr) return static_cast<int>(sandboxRenderer_->soundingVoiceCount());
  if (sandboxPlayer_ == nullptr) return 0;
  return static_cast<int>(sandboxPlayer_->voiceCount());
}

int Playback::debugSandboxArticulationRowForProgram(int program) {
  std::lock_guard<std::mutex> lock(sandboxMutex_);
  if (sandboxPlayer_ == nullptr) return -1;
  return static_cast<int>(sandboxPlayer_->articulationRowForProgram(program));
}

std::string Playback::debugLiveAllocation() const {
  if (player_ == nullptr) return "(no player)";
  return player_->allocationPolicy() == akseq::config::ChannelAllocation::LowestPriority
             ? "LowestPriority"
             : "OneToOne";
}

int Playback::debugLiveVoiceCount() const {
  if (player_ == nullptr) return 0;
  return static_cast<int>(player_->voiceCount());
}

int Playback::debugRenderLivePeak(int frames) {
  if (frames <= 0) return 0;
  // SAFETY, and it is the whole reason this hook exists as a separate call: the device callback renders
  // this Player ONLY while `playing_` is true (or while a ring-out tail is being heard), so refuse to
  // render here in those states - a check must never race the audio thread. An idle loaded engine/Player (the
  // state a headless check measures after a load or a target change) is safe to render on this thread.
  if (playing_.load(std::memory_order_relaxed) || tailActive_.load(std::memory_order_relaxed)) return -1;
  if (sdspRendererActive_.load(std::memory_order_relaxed) && sdspEngine_ != nullptr) {
    const std::uint64_t savedFrame = sdspEngineFrames_;
    sdspEngine_->reset();
    std::vector<float> left(4096, 0.0f);
    std::vector<float> right(4096, 0.0f);
    int peak = 0;
    int remaining = frames;
    while (remaining > 0) {
      const std::size_t chunk = static_cast<std::size_t>(std::min(remaining, 4096));
      std::fill(left.begin(), left.begin() + static_cast<std::ptrdiff_t>(chunk), 0.0f);
      std::fill(right.begin(), right.begin() + static_cast<std::ptrdiff_t>(chunk), 0.0f);
      sdspEngine_->render(left.data(), right.data(), chunk);
      for (std::size_t i = 0; i < chunk; ++i) {
        const float l = std::max(-1.0f, std::min(1.0f, left[i]));
        const float r = std::max(-1.0f, std::min(1.0f, right[i]));
        peak = std::max(peak, static_cast<int>(std::lround(std::fabs(l) * 32767.0f)));
        peak = std::max(peak, static_cast<int>(std::lround(std::fabs(r) * 32767.0f)));
      }
      remaining -= static_cast<int>(chunk);
    }
    if (savedFrame > 0) {
      sdspSeekToFrame(savedFrame);
    } else {
      sdspEngine_->reset();
      sdspEngineFrames_ = 0;
    }
    return peak;
  }
  if (player_ == nullptr) return 0;
  std::vector<std::int16_t> buffer(static_cast<std::size_t>(frames) * 2, 0);
  player_->render(buffer.data(), static_cast<std::size_t>(frames));
  int peak = 0;
  for (const std::int16_t sample : buffer) {
    peak = std::max(peak, std::abs(static_cast<int>(sample)));
  }
  return peak;
}

std::string Playback::debugLiveBakeSummary() const {
  std::string out = "target=" + playbackTargetDriverId_ + " source=" + playbackSourceDriverId_ +
                    " baked=" + (bakeReport_.baked ? "yes" : "no");
  if (bakeReport_.baked) {
    out += " drums=" + std::to_string(bakeReport_.drumHitsBaked) +
           " drumUnmapped=" + std::to_string(bakeReport_.drumHitsUnmapped) +
           " adsr=" + std::to_string(bakeReport_.adsrEventsBaked) +
           " releaseKept=" + std::to_string(bakeReport_.adsrReleaseKept) +
           " slurToPitch=" + std::to_string(bakeReport_.slursToPitchShift) +
           " legatoDropped=" + std::to_string(bakeReport_.legatoDropped) +
           " tremoloToVolume=" + std::to_string(bakeReport_.tremoloBakedToVolume) +
           " dropped=" + std::to_string(bakeReport_.droppedEvents) +
           " tracks=" + std::to_string(bakedTracks());
  }
  return out;
}

int Playback::bakedTracks() const {
  return playbackSequence_ == nullptr ? 0
                                      : static_cast<int>(playbackSequence_->tracks.size());
}

std::size_t Playback::bakedBankArticulations() const {
  return bakedBank_ == nullptr ? 0u : bakedBank_->articulationCount();
}

void Playback::setPlaybackTarget(std::string targetDriverId, std::string sourceDriverId) {
  playbackTargetDriverId_ = std::move(targetDriverId);
  playbackSourceDriverId_ = std::move(sourceDriverId);
}

akseq::play::N64ReverbParameters Playback::effectiveN64ReverbParameters() const noexcept {
  if (n64ReverbParams_.has_value()) return *n64ReverbParams_;
  const auto sys = n64ReverbSystem_ >= 0
                       ? static_cast<akseq::play::N64ReverbSystem>(n64ReverbSystem_)
                       : akseq::play::N64ReverbSystem::Sm64;
  const int presetIdx = n64ReverbPreset_ >= 0 ? n64ReverbPreset_
                                              : akseq::play::n64ReverbDefaultPresetIndex(sys);
  const auto* preset = akseq::play::n64ReverbPreset(sys, presetIdx);
  if (preset != nullptr) return preset->parameters;
  akseq::play::N64ReverbParameters fallback;
  fallback.system = sys;
  return fallback;
}

std::string Playback::debugLiveEffectsSummary() const {
  if (player_ == nullptr) return "(no player)";
  return player_->effectsDebugSummary();
}

namespace {

// A MINIMAL RIFF/WAVE READER for the metronome's three files (16-bit PCM, mono or stereo). The project already writes
// WAVs; this is the only place one is read, and it exists so the metronome needs no new dependency — the app's audio is
// the project's own backend, not a toolkit class (docs/03 section 3.8).
[[nodiscard]] bool readWavPcm16(const std::string& path, std::vector<std::int16_t>* interleavedStereo,
                                int* sourceChannels, int* sourceRate) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (bytes.size() < 44) return false;
  const auto u16 = [&](std::size_t at) {
    return static_cast<std::uint16_t>(static_cast<unsigned char>(bytes[at]) |
                                      (static_cast<unsigned char>(bytes[at + 1]) << 8));
  };
  const auto u32 = [&](std::size_t at) {
    return static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[at]) |
                                      (static_cast<unsigned char>(bytes[at + 1]) << 8) |
                                      (static_cast<unsigned char>(bytes[at + 2]) << 16) |
                                      (static_cast<unsigned char>(bytes[at + 3]) << 24));
  };
  if (std::memcmp(bytes.data(), "RIFF", 4) != 0 || std::memcmp(bytes.data() + 8, "WAVE", 4) != 0) return false;
  int channels = 0;
  int rate = 0;
  int bits = 0;
  std::size_t dataAt = 0;
  std::size_t dataBytes = 0;
  // WALK THE CHUNKS: a `LIST` or `fact` chunk before `data` is legal, so the reader must not assume 44 bytes.
  std::size_t at = 12;
  while (at + 8 <= bytes.size()) {
    const std::size_t size = u32(at + 4);
    if (std::memcmp(bytes.data() + at, "fmt ", 4) == 0 && at + 8 + 16 <= bytes.size()) {
      channels = u16(at + 10);
      rate = static_cast<int>(u32(at + 12));
      bits = u16(at + 22);
    } else if (std::memcmp(bytes.data() + at, "data", 4) == 0) {
      dataAt = at + 8;
      dataBytes = std::min(size, bytes.size() - dataAt);
      break;
    }
    at += 8 + size + (size & 1);
  }
  if (channels < 1 || channels > 2 || rate <= 0 || bits != 16 || dataAt == 0) return false;
  const std::size_t frames = dataBytes / (static_cast<std::size_t>(channels) * 2);
  interleavedStereo->assign(frames * 2, 0);
  for (std::size_t i = 0; i < frames; ++i) {
    const char* p = bytes.data() + dataAt + i * static_cast<std::size_t>(channels) * 2;
    const auto l = static_cast<std::int16_t>(u16(static_cast<std::size_t>(p - bytes.data())));
    const std::int16_t r =
        channels == 2 ? static_cast<std::int16_t>(u16(static_cast<std::size_t>(p - bytes.data()) + 2)) : l;
    (*interleavedStereo)[i * 2] = l;
    (*interleavedStereo)[i * 2 + 1] = r;
  }
  *sourceChannels = channels;
  *sourceRate = rate;
  return true;
}

}  // namespace

void Playback::loadMetronomeSounds(const std::string& folder) {
  if (folder.empty()) return;
  const unsigned target = audioSampleRate();
  for (int i = 0; i < kMetronomeSoundCount; ++i) {
    const std::string path = folder + "/" + metronomeFileName(static_cast<MetronomeSound>(i));
    std::vector<std::int16_t> decoded;
    int channels = 0;
    int rate = 0;
    if (!readWavPcm16(path, &decoded, &channels, &rate) || decoded.empty()) {
      metronomePcm_[i].clear();
      continue;
    }
    // RESAMPLE TO THE LIVE RATE with a linear interpolation, once, here — the device callback must not resample.
    if (static_cast<unsigned>(rate) == target || target == 0) {
      metronomePcm_[i] = std::move(decoded);
      continue;
    }
    const std::size_t inFrames = decoded.size() / 2;
    const double step = static_cast<double>(rate) / static_cast<double>(target);
    const std::size_t outFrames = static_cast<std::size_t>(std::llround(static_cast<double>(inFrames) / step));
    metronomePcm_[i].assign(outFrames * 2, 0);
    for (std::size_t f = 0; f < outFrames; ++f) {
      const double src = static_cast<double>(f) * step;
      const std::size_t a = static_cast<std::size_t>(src);
      const std::size_t b = std::min(a + 1, inFrames - 1);
      const double t = src - static_cast<double>(a);
      for (int ch = 0; ch < 2; ++ch) {
        const double v = static_cast<double>(decoded[a * 2 + static_cast<std::size_t>(ch)]) * (1.0 - t) +
                         static_cast<double>(decoded[b * 2 + static_cast<std::size_t>(ch)]) * t;
        metronomePcm_[i][f * 2 + static_cast<std::size_t>(ch)] = static_cast<std::int16_t>(std::lround(v));
      }
    }
  }
  metronomeLoadFolder_ = folder;
  metronomeLoaded_ = metronomePcm_[0].empty() == false;
}

void Playback::setMetronomeSoundSet(akseq::ui::MetronomeSoundSet set) {
  metronomeSoundSet_ = set;
  if (set == akseq::ui::MetronomeSoundSet::Nostalgic) {
    // Back to the FF5 WAVs. Re-runs the loader from the folder that worked last time, if one did.
    metronomeLoaded_ = false;
    if (!metronomeLoadFolder_.empty()) loadMetronomeSounds(metronomeLoadFolder_);
    return;
  }
  // THE BEEP SET, SYNTHESISED: two short tones at the live rate, the first higher so a downbeat is still
  // distinguishable. No asset, no new dependency — a user who switches the easter egg off still gets a click that is
  // sample-accurate, because it goes through exactly the same render-path scheduling as the WAVs.
  const unsigned rate = std::max(1u, audioSampleRate());
  for (int i = 0; i < kMetronomeSoundCount; ++i) {
    // Beat3_ding is only ever played in 4/4 on beat 3; in the beep set it is simply the downbeat tone again.
    const bool accent = (i == 0 || i == 2);
    const double freq = accent ? 1568.0 : 988.0;  // G6 / B5: a fifth apart, so the bar is audible as a shape
    const double seconds = accent ? 0.055 : 0.040;
    const std::size_t frames = static_cast<std::size_t>(seconds * static_cast<double>(rate));
    metronomePcm_[i].assign(frames * 2, 0);
    for (std::size_t f = 0; f < frames; ++f) {
      const double t = static_cast<double>(f) / static_cast<double>(rate);
      // A SHORT ATTACK AND AN EXPONENTIAL DECAY: a square edge clicks digitally, and a long tone would still be ringing
      // under the next beat at fast tempos.
      const double envelope = std::exp(-t / 0.012) * std::min(1.0, t / 0.0015);
      const double v = std::sin(6.283185307179586 * freq * t) * envelope * 0.55;
      const auto sample = static_cast<std::int16_t>(std::lround(std::clamp(v, -1.0, 1.0) * 32767.0));
      metronomePcm_[i][f * 2] = sample;
      metronomePcm_[i][f * 2 + 1] = sample;
    }
  }
  metronomeLoaded_ = !metronomePcm_[0].empty();
}

void Playback::triggerMetronomeClick(int sound) {
  if (sound < 0 || sound >= kMetronomeSoundCount) return;
  if (metronomePcm_[sound].empty()) return;
  if (output_ == nullptr || !output_->isRunning()) startAudio();
  metronomePending_.store(sound, std::memory_order_relaxed);
  metronomeClickCount_.fetch_add(1, std::memory_order_relaxed);
}

void Playback::setMetronome(bool on, int ticksPerBeat, int beatsPerMeasure) {
  metronomeTicksPerBeat_.store(std::max(1, ticksPerBeat), std::memory_order_relaxed);
  metronomeBeatsPerMeasure_.store(std::max(1, beatsPerMeasure), std::memory_order_relaxed);
  metronomeEnabled_.store(on, std::memory_order_relaxed);
  if (!on) {
    metronomePending_.store(-1, std::memory_order_relaxed);
    // NOT the device thread here, so only the REQUEST is cleared: a click already mixing finishes its buffer and stops.
    metronomeStopRequested_.store(true, std::memory_order_relaxed);
  }
}

int Playback::metronomeFrameOffset(double tickStart, double tickEnd, std::int32_t beatTick,
                                   std::size_t frames) noexcept {
  // THE PLACEMENT, in one place. The buffer's tick span is known exactly (`tickAtFrameF` at both ends), so the beat's
  // position inside it is a linear interpolation — the tempo cannot change meaningfully inside one device buffer, and the
  // player's own tempo map is what the two ends already encode.
  if (frames == 0) return 0;
  const double span = tickEnd - tickStart;
  if (span <= 0.0) return 0;
  const double where = (static_cast<double>(beatTick) - tickStart) / span;
  const int offset = static_cast<int>(std::llround(where * static_cast<double>(frames)));
  if (offset < 0) return 0;
  return std::min(offset, static_cast<int>(frames) - 1);
}

void Playback::scheduleMetronome(const std::uint64_t framesBefore, std::size_t frames) noexcept {
  if (!metronomeEnabled_.load(std::memory_order_relaxed)) return;
  if (frames == 0) return;
  const akseq::play::Renderer* const activeRenderer =
      sdspRendererActive_.load(std::memory_order_relaxed) ? sdspEngine_.get() : nullptr;
  if (activeRenderer == nullptr && renderTarget_.player == nullptr) return;
  const int tpb = std::max(1, metronomeTicksPerBeat_.load(std::memory_order_relaxed));
  const int beats = std::max(1, metronomeBeatsPerMeasure_.load(std::memory_order_relaxed));
  const double tickStart = activeRenderer != nullptr
                               ? activeRenderer->tickAtFrameF(static_cast<double>(framesBefore))
                               : renderTarget_.player->tickAtFrameF(static_cast<double>(framesBefore));
  const double tickEnd = activeRenderer != nullptr
                             ? activeRenderer->tickAtFrameF(static_cast<double>(framesBefore + frames))
                             : renderTarget_.player->tickAtFrameF(static_cast<double>(framesBefore + frames));
  if (tickEnd <= tickStart) return;
  // THE FIRST BEAT STRICTLY INSIDE (tickStart, tickEnd] — `+ 1` after the floor, because a beat exactly at the buffer's
  // first frame belongs to the PREVIOUS buffer and has already sounded.
  long long beat = static_cast<long long>(std::floor(tickStart / static_cast<double>(tpb))) + 1;
  for (; static_cast<double>(beat * tpb) <= tickEnd; ++beat) {
    const auto sound = metronomeSoundForBeat(static_cast<int>(beat % beats), beats);
    if (metronomePcm_[static_cast<int>(sound)].empty()) continue;
    metronomePlaying_ = static_cast<int>(sound);
    metronomePos_ = 0;
    // The frame offset only applies to the FIRST click placed in this buffer; a second beat in the same buffer (a very
    // fast tempo) would have to queue, which this does not do — one click per buffer is the whole practical range.
    metronomeStartFrame_ = static_cast<std::size_t>(
        metronomeFrameOffset(tickStart, tickEnd, static_cast<std::int32_t>(beat * tpb), frames));
    metronomeClickCount_.fetch_add(1, std::memory_order_relaxed);
    return;
  }
}

void Playback::mixMetronome(std::int16_t* interleaved, std::size_t frames) noexcept {
  if (interleaved == nullptr || frames == 0) return;
  if (metronomeStopRequested_.exchange(false, std::memory_order_relaxed)) {
    metronomePlaying_ = -1;
    metronomePos_ = 0;
    metronomeStartFrame_ = 0;
  }
  // A NEW CLICK REPLACES THE ONE PLAYING: a metronome never overlaps itself, and at fast tempos the tail of the previous
  // 0.9-second bell would otherwise still be ringing under the next beat. (This is the UI-triggered path, used by the
  // self-test and by nothing else now that the render path schedules the beats.)
  const int pending = metronomePending_.exchange(-1, std::memory_order_relaxed);
  if (pending >= 0 && pending < kMetronomeSoundCount && !metronomePcm_[pending].empty()) {
    metronomePlaying_ = pending;
    metronomePos_ = 0;
    metronomeStartFrame_ = 0;
  }
  if (metronomePlaying_ < 0) return;
  const std::vector<std::int16_t>& pcm = metronomePcm_[metronomePlaying_];
  const std::size_t total = pcm.size() / 2;
  std::size_t pos = metronomePos_;
  const std::size_t start = std::min(metronomeStartFrame_, frames);
  metronomeStartFrame_ = 0;  // the placement applies to this buffer only
  for (std::size_t f = start; f < frames; ++f) {
    if (pos >= total) {
      metronomePlaying_ = -1;
      break;
    }
    for (int ch = 0; ch < 2; ++ch) {
      const int mixed = static_cast<int>(interleaved[f * 2 + static_cast<std::size_t>(ch)]) +
                        static_cast<int>(pcm[pos * 2 + static_cast<std::size_t>(ch)]);
      interleaved[f * 2 + static_cast<std::size_t>(ch)] =
          static_cast<std::int16_t>(std::clamp(mixed, -32768, 32767));
    }
    ++pos;
  }
  metronomePos_ = pos;
}

int Playback::debugRenderMetronomePeak(int frames) {
  if (frames <= 0) return 0;
  // ON THIS THREAD, with an otherwise silent buffer: the device owns the real one, so a check renders the click alone and
  // measures it. The mixer is what is being checked, not the device.
  std::vector<std::int16_t> buffer(static_cast<std::size_t>(frames) * 2, 0);
  mixMetronome(buffer.data(), static_cast<std::size_t>(frames));
  int peak = 0;
  for (const std::int16_t sample : buffer) peak = std::max(peak, std::abs(static_cast<int>(sample)));
  return peak;
}

void Playback::mixAudition(std::int16_t* interleaved, std::size_t frames) noexcept {
  mixAuditionPcm(interleaved, frames);
  mixSandboxAudition(interleaved, frames);
}

void Playback::mixSandboxAudition(std::int16_t* interleaved, std::size_t frames) noexcept {
  if (!sandboxIsAudition_.load(std::memory_order_relaxed) ||
      !sandboxPlaying_.load(std::memory_order_relaxed)) {
    return;
  }
  std::unique_lock<std::mutex> lock(sandboxMutex_, std::try_to_lock);
  if (!lock.owns_lock() || sandboxRenderer_ == nullptr) return;
  const std::size_t capacity =
      std::min(frames, std::min(sandboxRendererLeft_.size(), sandboxRendererRight_.size()));
  if (capacity == 0) return;

  const std::int32_t endTick = sandboxRenderer_->lengthTicks();
  const std::uint64_t endFrame = endTick > 0 ? sandboxRenderer_->frameAtTick(endTick) : 0;
  if (endFrame > 0 && sandboxRendererFrames_.load(std::memory_order_relaxed) >= endFrame &&
      !sandboxOneShotReleased_.exchange(true, std::memory_order_relaxed)) {
    sandboxRenderer_->releaseAll();
  }

  std::fill_n(sandboxRendererLeft_.begin(), capacity, 0.0f);
  std::fill_n(sandboxRendererRight_.begin(), capacity, 0.0f);
  sandboxRenderer_->render(sandboxRendererLeft_.data(), sandboxRendererRight_.data(), capacity);

  int peak = 0;
  for (std::size_t frame = 0; frame < capacity; ++frame) {
    const auto quantize = [](float value) {
      return static_cast<int>(std::lround(std::clamp(value, -1.0f, 1.0f) * 32767.0f));
    };
    const int addL = quantize(sandboxRendererLeft_[frame]);
    const int addR = quantize(sandboxRendererRight_[frame]);
    peak = std::max(peak, std::max(std::abs(addL), std::abs(addR)));
    const int left = static_cast<int>(interleaved[frame * 2]) + addL;
    const int right = static_cast<int>(interleaved[frame * 2 + 1]) + addR;
    interleaved[frame * 2] = static_cast<std::int16_t>(std::clamp(left, -32768, 32767));
    interleaved[frame * 2 + 1] = static_cast<std::int16_t>(std::clamp(right, -32768, 32767));
  }
  sandboxPeak_.store(std::max(sandboxPeak_.load(std::memory_order_relaxed), peak),
                     std::memory_order_relaxed);
  sandboxRendererFrames_.fetch_add(capacity, std::memory_order_relaxed);

  if (sandboxOneShotReleased_.load(std::memory_order_relaxed) &&
      sandboxRenderer_->soundingVoiceCount() == 0) {
    sandboxPlaying_.store(false, std::memory_order_relaxed);
    sandboxIsAudition_.store(false, std::memory_order_relaxed);
  }
}

void Playback::mixAuditionPcm(std::int16_t* interleaved, std::size_t frames) noexcept {
  if (!auditionActive_.load(std::memory_order_relaxed)) return;
  // TRY-LOCK, NOT LOCK: this is the device thread (see `audio_output.h`). Losing the race to the UI thread
  // costs one buffer of attack, which is inaudible, and blocking here would be a priority inversion on the
  // audio path.
  std::unique_lock<std::mutex> lock(auditionMutex_, std::try_to_lock);
  if (!lock.owns_lock()) return;

  // AUDIT UI-04: ADOPT THE KEY-OFF RENDER WHEN THE WORKER HAS FINISHED. This is the only place the result is
  // taken, so the swap happens on the device thread at a buffer boundary, with the live cursor known.
  const auto adoptKeyOff = [&]() {
    if (auditionKeyOffJob_ == nullptr) return;
    if (!auditionKeyOffJob_->ready.load(std::memory_order_acquire)) return;
    if (!auditionKeyOffJob_->pcm.empty()) {
      auditionPcm_ = std::move(auditionKeyOffJob_->pcm);
      const std::size_t resume = auditionPos_;
      // Resume behind the live cursor by the same rewind the synchronous version used: the device renders a
      // whole buffer ahead of what is heard, so replaying a few milliseconds beats dropping them.
      auditionPos_ = resume > auditionKeyOffRewind_ ? resume - auditionKeyOffRewind_ : 0;
    }
    auditionKeyOffJob_.reset();
  };
  const bool keyOffWasPending = auditionKeyOffJob_ != nullptr;
  adoptKeyOff();
  // THE HOLD EXTENSION. A finished worker's longer buffer replaces the slot's buffer; the prefix is
  // identical, so the live cursor keeps its place and the note simply continues. Never adopt one after
  // a key-off has started (that buffer belongs to the release).
  const auto adoptExtend = [&]() {
    if (auditionExtendJob_ == nullptr) return;
    if (!auditionExtendJob_->ready.load(std::memory_order_acquire)) return;
    auto extended = std::move(auditionExtendJob_->pcm);
    auditionExtendJob_.reset();
    if (auditionReleaseStarted_ || auditionKeyOffJob_ != nullptr) return;
    if (extended.size() >= auditionPcm_.size()) auditionPcm_ = std::move(extended);
  };
  if (!keyOffWasPending) adoptExtend();
  const bool waitingForKeyOff = auditionKeyOffJob_ != nullptr;
  const bool waitingForExtension =
      auditionExtendJob_ != nullptr && !auditionReleaseStarted_;

  const std::size_t available = auditionPcm_.size() / 2;
  const std::size_t pos = auditionPos_;
  if (pos >= available) {
    // If a key-off render or a hold extension is still in flight, keep the slot ACTIVE and silent rather
    // than deactivating it: deactivating here would throw away the tail/next chunk the render exists to
    // produce.
    if (waitingForKeyOff || waitingForExtension) return;
    auditionActive_.store(false, std::memory_order_relaxed);
    return;
  }
  const std::size_t n = std::min(frames, available - pos);
  for (std::size_t i = 0; i < n; ++i) {
    // SATURATED, not wrapped. The audition and the song can both be at full scale, and a wrapped sum is a
    // loud crack rather than a loud chord.
    const int left = static_cast<int>(interleaved[i * 2]) + static_cast<int>(auditionPcm_[(pos + i) * 2]);
    const int right =
        static_cast<int>(interleaved[i * 2 + 1]) + static_cast<int>(auditionPcm_[(pos + i) * 2 + 1]);
    interleaved[i * 2] = static_cast<std::int16_t>(std::clamp(left, -32768, 32767));
    interleaved[i * 2 + 1] = static_cast<std::int16_t>(std::clamp(right, -32768, 32767));
  }
  auditionPos_ += n;
  if (auditionPos_ >= available && auditionKeyOffJob_ == nullptr &&
      !(auditionExtendJob_ != nullptr && !auditionReleaseStarted_)) {
    auditionActive_.store(false, std::memory_order_relaxed);
  }
}

Playback::Playback() {
  // `displayTickSmooth` extrapolates against this clock; a default-constructed QElapsedTimer is
  // invalid and `nsecsElapsed` on one is undefined.
  interpClock_.start();
  mixerGain_.fill(-1);
  mixerPan_.fill(-1);
}

Playback::~Playback() {
  // Stop the device before anything it points at is destroyed. stop() is idempotent and waits, so the
  // callback cannot be running once it returns.
  {
    std::lock_guard<std::mutex> lock(auditionMutex_);
    if (auditionKeyOffJob_ != nullptr) {
      auditionKeyOffJob_->cancelled.store(true, std::memory_order_relaxed);
      auditionKeyOffJob_.reset();
    }
    if (auditionExtendJob_ != nullptr) {
      auditionExtendJob_->cancelled.store(true, std::memory_order_relaxed);
      auditionExtendJob_.reset();
    }
  }
  stopAudio();
}

void Playback::startAudio() {
  // NO PLAYER IS NOT THE SAME AS NO SOUND. The render callback is null-safe: with no Player it writes silence
  // (see `renderForDevice`) and mixes the audition slot into it, which is exactly what an audition before a
  // song is loaded needs. This guard used to make that impossible, and the instrument-mapping modal is the
  // case that proves it: it opens before the song it is about to create exists, so its two preview buttons
  // were silent by construction.
  if (output_ == nullptr) output_ = akseq::audio::createAudioOutput();
  if (output_ == nullptr) {
    status_ = "silent (no device backend)";
    return;
  }
  renderTarget_.self = this;
  renderTarget_.player = player_.get();
  // A SIMULATED DEVICE IS A DEVICE THE CHECK OWNS. Never open the real stream under it — two callback loops
  // rendering one Player is exactly the race the threading rules above exist to prevent, and the check's own
  // loop must resume exactly as a restarted stream would. `renderTarget_` was just re-pointed, so the seam is
  // correct for the simulation too.
  if (simDevice_.load(std::memory_order_relaxed)) {
    simStopping_.store(false, std::memory_order_relaxed);
    status_ = "simulated device (check)";
    return;
  }
  if (output_->isRunning()) {
    status_ = describeAudioStream();
    const std::string negotiated = output_->lastError();
    if (!negotiated.empty()) status_ += " - " + negotiated;
    return;
  }

  // THE DESC COMES FROM THE PREFERENCES. Copy it and force the rate this engine is actually rendering
  // at: `audioRate_` is set from the same desc when the settings are applied, and passing it here as
  // well is what makes "the Player and the device agree" a property of one line rather than of two
  // numbers that happen to match. A mismatch is a pitch/tempo error, not a warning.
  akseq::audio::AudioOutputDesc desc = audioDesc_;
  desc.sampleRate = audioRate_;
  desc.channels = 2;
  // The window handle is ASIO's parent for the driver's own dialogs. Null is legal; the backend falls
  // back to the desktop window and says so.
  if (!output_->start(desc, &renderThunk, &renderTarget_)) {
    status_ = "silent: " + output_->lastError();
    return;
  }
  // WHAT THE BACKEND NEGOTIATED, APPENDED TO THE SUMMARY. The backend puts the interesting half of the
  // answer in its message: "exclusive mode: the device clock runs at N Hz", or the reason High quality
  // fell back to shared mode, or that the Windows converter is in the path. The summary alone would say
  // "24-bit high" for a stream that is neither exclusive nor unconverted, and a settings pane that
  // reports the request instead of the result is the one thing this pane must not do.
  status_ = describeAudioStream();
  const std::string negotiated = output_->lastError();
  if (!negotiated.empty()) status_ += " - " + negotiated;
}

std::string Playback::describeAudioStream() const {
  const bool asio = audioDesc_.driver == akseq::audio::DriverKind::Asio;
#ifdef __APPLE__
  const char* driverLabel = asio ? "ASIO " : "CoreAudio ";
#else
  const char* driverLabel = asio ? "ASIO " : "WASAPI ";
#endif
  std::string text = std::string(driverLabel) + std::to_string(audioRate_) +
                     " Hz stereo " + std::to_string(audioDesc_.bitsPerSample) + "-bit";
  if (audioDesc_.quality == akseq::audio::AudioQuality::High) text += " high";
  return text;
}

bool Playback::audioStats(akseq::audio::AudioStats* out) const {
  if (out == nullptr || output_ == nullptr) return false;
  *out = akseq::audio::AudioStats{};
  // THE STATS PLUGIN IS THE ONE PLACE THE BACKEND PUBLISHES COUNTERS, and it is read here rather than
  // from a downcast so a future backend answers it too. The sink copies the snapshot straight out.
  return akseq::audio::refreshAudioStats(
      const_cast<akseq::audio::AudioOutput*>(output_.get()),
      [](void* user, const akseq::audio::AudioStats& snapshot) {
        *static_cast<akseq::audio::AudioStats*>(user) = snapshot;
      },
      out);
}

void Playback::setAudioOutput(const akseq::audio::AudioOutputDesc& desc) {
  audioDesc_ = desc;
  // A RATE OF 0 MEANS "THE DRIVER'S OWN", which only ASIO offers. The engine still has to render at a
  // concrete rate, so the desc's rate and `audioRate_` are resolved together: 0 becomes the rate the
  // caller resolved from the driver (or 44100 when it could not ask). This is the ONE place the two are
  // allowed to be set apart, and they are set together.
  const unsigned rate = desc.sampleRate == 0 ? 44100u : desc.sampleRate;
  if (rate != audioRate_) {
    audioRate_ = rate;
    // A RUNNING STREAM AT THE OLD RATE MUST NOT KEEP PLAYING, because the Player was built for the old
    // one. The caller re-`load`s the song after this call, which rebuilds the Player at the new rate and
    // starts the device again; stopping here makes the gap between those two steps silent rather than
    // out of tune.
    stopAudio();
  }
  status_ = describeAudioStream();
}

void Playback::stopAudio() {
  debugStopAudioCalls_.fetch_add(1, std::memory_order_relaxed);
  // Unconditional, deliberately. Guarding this on the app's belief about the device is what left a
  // device thread running with a pointer to a Player about to be destroyed in the Win32 shell: the
  // belief and the reality can disagree after a failed start or a lost device.
  //
  // THE SIMULATED DEVICE JOINS LIKE THE REAL ONE. Its render pass is the check's, but the contract `load`
  // relies on is the backend's: `stop()` returning means the callback cannot be inside `renderForDevice` any
  // more, so the Player it was rendering may be destroyed. Refusing to model that would make the simulation
  // lie about the very lifetime rule it is being used to test.
  if (simDevice_.load(std::memory_order_relaxed)) {
    simStopping_.store(true, std::memory_order_release);
    while (simInsideRender_.load(std::memory_order_acquire) > 0) std::this_thread::yield();
    return;
  }
  if (output_ != nullptr) output_->stop();
}

// UI-03: the render thread is the ONLY owner of Player::render while a device callback exists. The UI
// request methods (stop/stopAt/holdAtTick) may only drain a request when no callback is running, i.e. in
// the headless/check paths; otherwise they leave the request for renderForDevice.
bool Playback::deviceRunning() const {
  if (simDevice_.load(std::memory_order_relaxed)) return !simStopping_.load(std::memory_order_relaxed);
  return output_ != nullptr && output_->isRunning();
}

// ---- THE SIMULATED DEVICE (see playback.h; inert unless a check attaches) -----------------------------
void Playback::debugAttachSimulatedDevice() {
  // THE REAL STREAM GOES FIRST. Its callback and the check's loop would otherwise render the same Player on
  // two threads, which is the one thing the threading rules forbid.
  if (output_ != nullptr) output_->stop();
  simStopping_.store(false, std::memory_order_relaxed);
  simDevice_.store(true, std::memory_order_release);
  status_ = "simulated device (check)";
}

void Playback::debugDetachSimulatedDevice() {
  simDevice_.store(false, std::memory_order_release);
  simStopping_.store(false, std::memory_order_release);
}

bool Playback::debugSimRenderBegin() {
  if (simStopping_.load(std::memory_order_acquire)) {
    debugSimRefusals_.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  simInsideRender_.fetch_add(1, std::memory_order_acq_rel);
  // Re-check AFTER the increment: `stopAudio` sets the flag and then waits for the count to reach zero, so a
  // pass that is refused here has already unregistered and cannot be waited on for ever.
  if (simStopping_.load(std::memory_order_acquire)) {
    simInsideRender_.fetch_sub(1, std::memory_order_release);
    debugSimRefusals_.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  return true;
}

void Playback::debugSimRenderEnd() { simInsideRender_.fetch_sub(1, std::memory_order_release); }

void Playback::setNoteVelocities(std::shared_ptr<const akseq::edit::NoteVelocities> velocities) {
  noteVelocities_ = std::move(velocities);
}

namespace {
// THE A/B SWITCH (docs/200 §200.16): `AKSEQ_N64_ENGINE=1` runs the unverified N64 engine for a listening test even
// though `kN64Playback.rendererBuilt` is false. Unset - the default for every user and every test - nothing changes:
// playback and the song-list preview stay on the PS1 SPU fallback. This exists so the engine can be judged by ear on a
// real build without shipping it as the default, which is exactly what went wrong on 2026-11-15.
bool n64EngineForcedByEnvironment() {
#ifdef _WIN32
  char* buffer = nullptr;
  std::size_t size = 0;
  const bool present = _dupenv_s(&buffer, &size, "AKSEQ_N64_ENGINE") == 0 && buffer != nullptr;
  const bool forced = present && buffer[0] != '\0' && buffer[0] != '0';
  std::free(buffer);
  return forced;
#else
  const char* buffer = std::getenv("AKSEQ_N64_ENGINE");
  return buffer != nullptr && buffer[0] != '\0' && buffer[0] != '0';
#endif
}
}  // namespace
bool Playback::load(const akseq::codec::akao::Sequence& seq, const std::vector<std::uint8_t>& image,
                    double playbackSeconds, double fadeSeconds, std::string* error,
                    std::shared_ptr<const akseq::play::AkaoBank> bankOverride,
                    const std::string& bankOverrideLabel, bool carrySoundingState,
                    bool allowPreviewBankWhenNoBank, int n64ReverbSystem, int n64ReverbPreset,
                    std::shared_ptr<const akseq::codec::n64::N64NativeBank> n64NativeBank,
                    std::shared_ptr<const akseq::play::GcNativeMaterial> gcNativeMaterial,
                    int n64NotePoolSize) {
  // A NEW LOAD IS NOT AN EFFECT until the shell's policy says so (docs/213): a music song loaded after an
  // effect must not inherit the one-shot key-off at its end or its forced loop-off.
  const bool wasOneShot = sdspOneShot_.load(std::memory_order_relaxed);
  setSoundEffectOneShot(false);
  if (wasOneShot) {
    sdspLoopRequested_.store(true, std::memory_order_relaxed);
  }
  // later in this call: the native N64 renderer is handed the import's VADPCM-decoded PCM and the AL aux bus system/preset.
  n64NativeBank_ = std::move(n64NativeBank);
  gcNativeMaterial_ = std::move(gcNativeMaterial);
  n64ReverbSystem_ = n64ReverbSystem;
  n64NotePoolSize_ = n64NotePoolSize > 0 ? n64NotePoolSize : 16;
  n64ReverbPreset_ = n64ReverbPreset;
  if (n64ReverbSystem < 0) n64ReverbParams_.reset();
  // THE SEAMLESS RELOAD DECISION IS MADE LOWER DOWN, AFTER EVERYTHING THAT CAN FAIL.
  //
  // A model edit (a note, an effect node, a tempo, a reverb preset) funnels through this call, and the version
  // this comment replaces stopped the audio device and rebuilt the Player on every one of them: `stopAudio()`
  // joins the device thread mid-waveform, the new Player starts with no voices, and the shell then seeks and
  // restarts it. The user hears the whole mix cut and come back — *"when a note or an effect is changed the
  // entire song clicks"* (2026-11-08).
  //
  // When the song is PLAYING and a device is running there is nothing that has to be stopped: the outgoing
  // Player keeps rendering, and `renderForDevice` crossfades the incoming one in inside one device buffer
  // (see the blend there). The stream is never interrupted, so there is no gap to click on.
  //
  // WHY THE DECISION CANNOT BE TAKEN HERE. This function's one failure path — an image with no sample bank —
  // must not half-replace a playing song. The bank is resolved first (below), and only past that point is the
  // outgoing Player taken out of service. Until then the old song keeps playing on the old Player and nothing
  // it needs is touched.
  lastLoadSeamless_ = false;
  // THE NATIVE S-DSP RENDERER'S EXPERIMENT FLAG (docs/189 P3c-3 part 2b). Opt-in, never a silent default: the
  // engine path is enabled per load from `AKSEQ_SDSP_RENDER`, and only when the engine actually builds. A check
  // (and, later, the user) turns it on; until then every surface keeps saying the declared engine is a fallback.
  // DEFAULT ON FOR S-DSP SESSIONS (docs/189 P3c-3 part 3): the native S-DSP engine IS the S-DSP profile's renderer
  // now, so an S-DSP-target session that carries its snapshot's ARAM plays through it. `AKSEQ_SDSP_RENDER_OFF=1` is
  // the escape hatch; a PSX target or a session with no snapshot material keeps the Player path untouched (which is
  // also why the seamless edit reload stays available for every non-S-DSP song).
  // WHICH ENGINE THE TARGET DECLARES drives whether the renderer path is requested at all: the S-DSP needs the
  // snapshot's own ARAM/DIR material, while the NES APU renderer is fed by the plan (synthesized 2A03 voices). The
  // env kill-switch still disables both.
  const akseq::config::PlaybackEngine declaredEngine =
      akseq::config::sessionPlaybackProfileFor(playbackTargetDriverId_, playbackSourceDriverId_).engine;
  sdspLoopStartTick_ = 0;
  sdspLoopEndTick_ = 0;
  sdspFinished_.store(false, std::memory_order_relaxed);

  // A LOAD THAT FAILS MUST NOT LEAVE THE PREVIOUS SONG'S DERIVED STATE BEHIND.
  //
  // This used to reset only the Player and the bank, so `hasTimeline_`, the unrolled timeline, the loop
  // bounds and the model-change copies survived a failed load — and `MainWindow::refreshFromModel` READS
  // them: `refreshExpandedForViews` builds `expandedSeq_` out of `Playback::musicTimeline()` and feeds it to
  // the notation, the piano roll, the score and the effect rack. A failed load therefore painted the
  // PREVIOUS song's events over the new model. The user's 2026-11-03 report is exactly that shape: after an
  // import that could not find a sample bank, "the sequence screen looks like the prelude theme again" while
  // the status line said the MIDI's 21 tracks had landed. Cleared here and set again only at the end of a
  // SUCCESSFUL load, so no view can ever draw a song that is not loaded. (docs/153 §153.11h)
  hasTimeline_ = false;
  musicTimeline_ = akseq::play::ExpandedTimeline{};
  loopStartTick_ = 0;
  loopEndTick_ = 0;
  playbackSequence_.reset();
  playbackSequenceBeforeVelocity_.reset();
  // WHICH DOCUMENT THE NATIVE ENGINE PLANS (2026-11-15, the preview-parity round). The Player and the native
  // engine need DIFFERENT documents by design: the Player speaks the AKAO-shaped model, so the N-SPC / Suzuki /
  // Lufia bridges hand it an approximating COPY, while the native S-DSP engine must project the session's OWN
  // document (the source-byte model the Song List preview also projects). Passing the bridge copy to the engine
  // made a loaded song sound unlike its own preview - the user's "Lufia notes retrigger / drums wrong / no pitch
  // bends / L2 instruments wrong in the sequencer, preview is kind of OK" and "SMRPG drums play as sawtooth".
  // Set in each bridge block below; a bake/velocity copy is NOT a bridge and keeps its current route.
  bridgedPlaybackCopy_ = false;
  bridgedPlaybackBank_.reset();
  bakedBank_.reset();
  bakeReport_ = akseq::play::TargetBakeReport{};
  // KEEP THE OUTGOING ENGINE'S POSITION BEFORE IT IS REPLACED: a reload while playing continues the engine where it
  // was (pre-rolled), and a fresh load starts at zero. The active flag is cleared until THIS load's engine builds.
  // KEEP THE OUTGOING ENGINE'S POSITION ONLY FOR A RELOAD OF A SONG THAT IS ACTUALLY PLAYING. Carrying it across a
  // SWITCH to a different song made the new engine start mid-song: measured through the gate's family audit, CT's
  // load-built engine began at the previous session's frame count, its early notes were consumed by the silent
  // pre-roll, and the first 1.2 s measured as silence. A new open (transport stopped) must start at zero.
  const bool previousSdspActive =
      sdspRendererActive_.load(std::memory_order_relaxed) && playing_.load(std::memory_order_relaxed);
  const std::uint64_t previousSdspFrames = previousSdspActive ? sdspEngineFrames_ : 0;
  // THE OUTGOING ENGINE IS *NOT* DESTROYED HERE (2026-11-20). `renderForDevice` reads `sdspEngine_` through
  // `sdspRendererActive_` on the DEVICE thread, and this function used to reset the engine and its flags at this
  // point — long before `stopAudio()` joins that thread. An edit reload while a device is live therefore freed an
  // object the callback could still be inside: a use-after-free that measured as an access violation
  // (0xC0000005) on the first successful Lufia note edit, because every earlier Lufia edit was refused and never
  // reached this teardown with the native engine live. The teardown now happens after the join, below.

  bank_.reset();
  image_ = image;

  // WHICH BANK. An override is a REPLACEMENT: `AkaoBank::find` is skipped entirely, so the FF7 section is
  // never copied into SPU RAM and there is nothing for the FF4 bank to be overwritten by. Doing this by
  // omission rather than by comparing destinations is the point - see the header.
  const bool replaced = bankOverride != nullptr && !bankOverride->empty();
  bankOverridden_ = replaced;  // reported by `bankWasOverridden()`, which a re-load needs to keep the bank
  if (replaced) {
    bank_ = std::move(bankOverride);
  } else {
    auto found = akseq::play::AkaoBank::find(image_);
    if (!found) {
      if (!allowPreviewBankWhenNoBank) {
        if (error) *error = "no Akao bank in this image";
        status_ = "silent: no bank";
        // THE NAME MUST NOT OUTLIVE THE BANK. `bankName_` is what the transport and the status snapshot show;
        // reporting the previous song's bank over a load that found none is the same lie this file avoids
        // everywhere else (`Player::bankName` is never invented for a replaced bank).
        bankName_.clear();
        return false;
      }
      // THE NAMED CAVEAT PATH (playback.h): a source whose bank is a DEGRADED, named state still opens as a
      // real document; the Player's own documented fallback — the synthetic preview bank — gives it sound at
      // the source's own timing, and `bankName_` says which bank is heard. `bank_` stays null on purpose:
      // nothing may claim the source's samples are loaded.
      bankName_ = bankOverrideLabel.empty() ? std::string("preview bank (source bank unavailable)")
                                            : bankOverrideLabel + " (preview bank)";
      status_ = "playing: preview bank (source bank unavailable)";
    } else {
      bank_ = std::make_shared<const akseq::play::AkaoBank>(std::move(*found));
    }
  }

  // GENESIS / MEGA DRIVE FM ON A SAMPLED TARGET. A YM2612 patch is operator state, not PCM: an
  // IT/PSX/SNES/N64/software-mixer target cannot read `genesisPatches`. Bake every FM row through the
  // same GenesisRenderer the editor plays before the Player and the native target engines are built, so
  // a converted song keeps its FM instruments as samples instead of falling silent. The Genesis-family
  // targets (genesis / genesis32x / segacd) keep their operator state and are NOT baked.
  if (declaredEngine != akseq::config::PlaybackEngine::Genesis && bank_ != nullptr &&
      akseq::codec::genesis::hasUnbakedGenesisFm(*bank_)) {
    const auto preset = akseq::codec::genesis::isSnesDriverId(playbackTargetDriverId_)
                            ? akseq::codec::genesis::FmConversionPreset::SnesAramSaver
                            : akseq::codec::genesis::isPsxDriverId(playbackTargetDriverId_)
                                  ? akseq::codec::genesis::FmConversionPreset::Ps1SpuQuality
                                  : akseq::codec::genesis::FmConversionPreset::HighQualityIt;
    auto plan = akseq::codec::genesis::buildDefaultFmBakePlan(*bank_, &seq, playbackTargetDriverId_, preset);
    akseq::codec::genesis::autoFitFmBakePlanToBudget(*bank_, plan);
    auto baked = akseq::codec::genesis::bakeGenesisBankWithPlan(*bank_, plan);
    if (baked.ok() && baked.value.bakedFmRows > 0) {
      bank_ = std::make_shared<const akseq::play::AkaoBank>(std::move(baked.value.bank));
    }
  }

  // ---- THE PLAYER REPLACEMENT, WITH THE ONE FAILING PATH BEHIND US ----------------------------------------
  //
  // Both halves of the lifetime guarantee are kept: the outgoing Player lives until this scope ends, and in the
  // seamless branch until the render thread has actually swapped away from it (`swapDone_`). The device is
  // stopped ONLY when there is nothing to preserve: no Player, or a transport that is not playing.
  // Evaluated AFTER bank_ resolution so SoftwareMixer and Spu2 inspect the loaded bank, not null.
  const bool engineRenderRequested =
      !akseq::base::debugEnvSet("AKSEQ_SDSP_RENDER_OFF") &&
      ((declaredEngine == akseq::config::PlaybackEngine::Sdsp && hasSdspMaterial()) ||
       declaredEngine == akseq::config::PlaybackEngine::NesApu ||
       (declaredEngine == akseq::config::PlaybackEngine::SoftwareMixer &&
        ((bank_ != nullptr && !bank_->empty()) ||
         (gcNativeMaterial_ != nullptr && !gcNativeMaterial_->samples.empty()))) ||
       (declaredEngine == akseq::config::PlaybackEngine::N64Audio &&
        (akseq::config::kN64Playback.rendererBuilt || n64EngineForcedByEnvironment()) &&
        ((n64NativeBank_ != nullptr && !n64NativeBank_->samples.empty()) ||
         (bank_ != nullptr && !bank_->empty()))) ||
       (declaredEngine == akseq::config::PlaybackEngine::GcDsp &&
        ((gcNativeMaterial_ != nullptr && !gcNativeMaterial_->samples.empty()) ||
         (bank_ != nullptr && !bank_->empty()))) ||
       (declaredEngine == akseq::config::PlaybackEngine::Spu2 && bank_ != nullptr && !bank_->empty()) ||
       (declaredEngine == akseq::config::PlaybackEngine::Genesis && bank_ != nullptr &&
        !bank_->articulations.empty()));
  std::unique_ptr<akseq::play::Player> retired = std::move(player_);
  const bool seamless = retired != nullptr && playing_.load(std::memory_order_relaxed) && deviceRunning() &&
                        !engineRenderRequested;
  lastLoadSeamless_ = seamless;
  if (!seamless) {
    stopAudio();
    playing_.store(false, std::memory_order_relaxed);
    // THE CALLBACK IS JOINED, SO THE OUTGOING ENGINE MAY NOW BE DESTROYED. The flag is cleared first anyway, so a
    // late callback (a backend that delivers one buffer while stopping) chooses silence instead of a freed engine.
    sdspRendererActive_.store(false, std::memory_order_relaxed);
    sdspEngine_.reset();
    sdspEngineFrames_ = 0;
    // THE REPORT BELONGS TO THE SONG THAT JUST LOADED, NOT THE PREVIOUS ONE. `buildSdspEngine` fills these on a
    // successful build; a refusal that left the old summary in place made a session with no engine describe the
    // last song's plan (measured by the preview-parity gate: SMRPG reported SD3's 49 notes and 120.48 BPM).
    sdspEngineBuildSummary_.clear();
    sdspEngineRefusal_.clear();
    sdspPlanFromCarrier_ = false;
    sdspSeekTick_.store(-1, std::memory_order_relaxed);
    sdspTailActive_.store(false, std::memory_order_relaxed);
    sdspTailFramesLeft_.store(0, std::memory_order_relaxed);
    sdspTailRewind_.store(false, std::memory_order_relaxed);
    sdspTailRewindTick_.store(-1, std::memory_order_relaxed);
  } else {
    // THE DEVICE IS STILL RUNNING for this seamless swap, so the outgoing engine stays ALIVE until that swap has
    // happened; only the flag that lets the callback choose it is cleared. It is freed by the next non-seamless
    // load, or by this object's destructor, either of which has joined the device first.
    sdspRendererActive_.store(false, std::memory_order_relaxed);
  }

  akseq::play::PlayerOptions options;
  options.sampleRate = audioRate_;
  // THE MONITOR PATH GETS THE USER'S QUALITY CHOICE. This is the Player the transport renders with,
  // so High quality is heard here first; the auditioners and the WAV export ask the same function.
  options.quality = renderQuality();
  options.bank = bank_;
  // The drum kits (0xEC) live in the sequence overlay rather than the sample bank, so the Player needs
  // the image it was decoded from as well.
  options.image = image_;
  options.playbackSeconds = playbackSeconds;
  options.fadeSeconds = fadeSeconds;
  // Interactive sequencer/editor playback must keep looping at full volume instead of fading out and
  // stopping at the PSF's `length`/`fade` tags; WAV exports construct Player with the default false.
  options.ignoreWindowWhenLooping = true;
  options.reverbWetPercent = reverbWet_;
  // THE OUTPUT DRIVER'S ALLOCATION POLICY (docs/83 §3): FF8/FF9 are lowest-priority dynamic channels,
  // FF7 is one-to-one. The shell sets this from the session driver before calling load.
  // Parasite Eve (AKAO VERSION_2) also uses dynamic voice allocation on hardware so release tails
  // ring across re-keys rather than cutting off mid-phrase.
  options.allocation =
      (playbackSourceDriverId_ == "pe" && allocation_ == akseq::config::ChannelAllocation::OneToOne)
          ? akseq::config::ChannelAllocation::LowestPriority
          : allocation_;
  // Parasite Eve's importer emits 0xFE as Measure markers (0xFC 0x16), not FF9 reserved-voice cues.
  options.reservedVoiceCursor = (playbackSourceDriverId_ == "pe") ? false : reservedVoiceCursor_;
  options.hardwareVoices = hardwareVoices_;
  // POLYPHONIC TRACKS (FFX / SQUARE-PS2): the Square PS2 driver gives every
  // source note its own voice from the 48-voice pool — a piano chord is
  // seven overlapping notes on ONE track. PS1 AKAO is monophonic per track,
  // so the flag stays false there and PS1 output is unchanged. Derived from
  // the SOURCE driver: the polyphony is a property of the material, not of
  // whichever output driver is playing it.
  // GC/WII SOURCES TOO (2026-11-14, user: "gamecube music import ... chorded
  // note playing in tracks is not working, only one note is playing"): a JAS
  // track can carry overlapping notes (the TP corpus has 12 at one tick on
  // track 8), and the AKAO fallback Player is monophonic per track. The GC DSP
  // engine is polyphonic and unaffected; this keeps the FALLBACK (target PSX
  // or a missing native material) from collapsing a chord to one note.
  options.polyphonicTracks = (playbackSourceDriverId_ == "ffx" || playbackSourceDriverId_ == "gc" ||
                              playbackSourceDriverId_ == "wii");
  // THE REVERB/ECHO UNIT IS AN OUTPUT STAGE, NOT A SOURCE PROPERTY (docs/189 D189-7; docs/188 M3 measured the
  // source-selected switches this replaces). The selected output driver DECLARES the playback engine and its
  // reverb stage; the stage's data must also exist in the material — the N64 AL aux bus needs the game's preset
  // catalogue, which only an N64 import carries — so a foreign source keeps the PS1 unit until the target's
  // renderer owns its own stage (docs/189 D189-6's named fallback). Same-id defaults are unchanged: an ffx
  // target runs SPU2, an n64 target carries the AL aux bus, every PSX target keeps the PS1 SPU reverb.
  const akseq::config::PlaybackProfile declaredPlayback =
      akseq::config::playbackProfileForDriver(playbackTargetDriverId_);
  const akseq::config::RunningPlayback playbackUnit =
      akseq::config::runningPlaybackFor(declaredPlayback);
  // THE SPU2 UNIT: the target's engine owns it (and that renderer is built — `runningPlaybackFor` resolves it).
  options.useSpu2Reverb = playbackUnit.running.reverb == akseq::config::PlaybackReverb::Spu2;
  // THE N64 AL AUX BUS BELONGS TO THE MATERIAL, NOT TO THE RENDERER (docs/200 §200.3, 2026-11-14). This used to
  // require the RUNNING stage to be the AL aux bus, and OoT/MM sessions run the PS1 fallback, so an N64 song was
  // rendered through the PS1 preset network and the source's own bus - the thing that spreads a hard-panned voice
  // across both speakers - was never driven. Measured on 36 Dodongo's Cavern (all six tracks hard left at the
  // `unboundedPitch` IS THE SOURCE'S RANGE, NOT THE RENDERER'S (docs/200 §200.8.1, measured 2026-11-15). It used to
  // be set only when the N64 stage RAN, so an OoT song on the PS1 fallback had its notes clamped at the PSX register
  // ceiling: 40 Great Fairy's Fountain plays up to key 75 while its rows' `snesStepLimit` starts at key 64, i.e.
  // ELEVEN semitones of the song's range were clamped - the wrong pitch (and the odd level) on exactly the high
  // harp notes the user reported. An N64 import was authored for the N64's pitch range; the fallback is a rendering
  // choice, so the range follows the source.
  if (n64ReverbSystem >= 0 || declaredPlayback.reverb == akseq::config::PlaybackReverb::N64AlAuxBus) {
    options.unboundedPitch = true;
  }
  if (n64ReverbSystem >= 0) {
    options.useN64Reverb = true;
    options.n64ReverbSystem = n64ReverbSystem;
    options.n64ReverbPreset = n64ReverbPreset;
    options.n64ReverbParams = n64ReverbParams_;
  }
  // THE SUSTAIN PEDAL (model 0xFB SustainPedal, edited in the effect rack's Sustain tab). The Player
  // moves a note-off that lands under the pedal to the pedal-up tick at cue-build time; the option is
  // on by default and exists so a check can prove the flag changes the schedule (ffx_effects does).
  // PER-NOTE VELOCITY LANE (user directive 2026-10-24, expanded 2026-11-11 for N64):
  // Velocity is supported on ffx (Square PS2/SPU2), it (Impulse Tracker), and n64 (Nintendo 64).
  options.noteVelocityLane =
      playbackTargetDriverId_ == "ffx" || playbackTargetDriverId_ == "it" ||
      playbackTargetDriverId_ == "n64";
  // ---- THE PITCH-RANGE POLICY, FROM THE SOURCE WHEN THE SOURCE IS AN S-DSP SONG ----
  //
  // The user, 2026-10-22: "Voice of Lavos' pitch modulation ... it's not working because the pitch is
  // clamped, we really need to get our SNES pitch limits right." A native FF4/FF5/FF6/CT import was written
  // for the S-DSP's 14-bit pitch register: a register value that overflows wraps on hardware, and the
  // driver's pitch modulation multiplies the register, so clamping the base at 4x unity leaves a modulated
  // high note able to swing only downward (and the chip model clips the upward half at 0x4000). So an
  // S-DSP SOURCE (and an S-DSP target, as before) gets `WrapSnes`. A PSX/PS2-only path keeps
  // `ExtendSamples` (octave-up decimated copies where the bank carries them) - and `Clamp` remains what a
  // caller that sets neither gets.
  //
  // THE MATERIAL'S PITCH BEHAVIOUR, in one shared place (see `applySourcePitchPolicy`): the register
  // range and the S-DSP PMON law both follow the SOURCE, and the offline render and the WAV export call
  // the same function so they cannot disagree with what the user hears.
  //
  // (An `isSnesFamily` lambda used to live here and was the predicate's SECOND copy; the policy is
  // `applySourcePitchPolicy` alone, so the dead copy was removed rather than left to drift.)
  applySourcePitchPolicy(options, playbackTargetDriverId_, playbackSourceDriverId_);
  // AN EXPLICIT MARKERS-TAB CHOICE BEATS THE SOURCE-FAMILY DEFAULT (docs/175 WP-H): once the user has
  // ticked/unticked "follow the imported song's own loop jumps", a reload keeps that request instead of
  // silently going back to the import default.
  if (followSongLoopsRequested_.has_value()) options.followSongLoops = *followSongLoopsRequested_;
  options.loop = sdspLoopRequested_.load(std::memory_order_relaxed);
  sdspFollowSongLoops_.store(options.followSongLoops, std::memory_order_relaxed);

  // ---- THE SELECTED OUTPUT DRIVER'S PLAYBACK COPY (the user's 2026-10-18 driver-fidelity report) ------
  //
  // LOAD IS THE FUNNEL EVERY PATH GOES THROUGH (open, a reverb reload, an output-target change), so the
  // target's own conversion is applied HERE, on a COPY: the shell's editing model is never mutated, and
  // every load path gets the same treatment without touching each one.
  //
  // Three facts come from the target, and only for a Super Famicom AKAO target (ff4/ff5/ff6/ct/rd):
  //   * the BAKE (`bakeForTargetDriver`): drums as sequences, ADSR folded into the instrument envelope,
  //     slur/legato/tremolo per that driver's own command set (docs/87 Section 5; another workstream's
  //     rules). A same-game model and a non-SNES target answer `baked=false`;
  //   * the ECHO: `reverbToEcho` for a foreign source (FF7/FF8/FF9/NES); a real FF4/FF5/FF6/CT capture
  //     keeps its own snapshot registers, which are the authority. The PS1 reverb never runs for these
  //     targets - the Player's echo path replaces it whenever `snesEcho.present`. NOTE: `reverbToEcho`
  //     itself only knows ff4/ff5/ff6 and refuses `ct`/`rd` BY NAME, so those two targets keep a foreign
  //     source's own (or absent) echo state rather than acquiring a converted one;
  //   * the VOICE COUNT, already forwarded above as `hardwareVoices_` (8 for the S-DSP).
  // ff7/ff8/ff9 take none of this: `playbackSequence_` stays null and the Player is built from the caller's
  // sequence exactly as before, which is what keeps those paths byte-identical. (The three model-change
  // copies these lines used to clear are now cleared at the TOP of `load`, so a load that fails before this
  // point cannot leave the previous target's bake and prepared sequence behind.)
  // THE TARGETS THAT TAKE THE S-DSP BLOCK BELOW ARE THE ONES THE BAKE OWNS, asked from core
  // (`play::isAkaoSnesBakeTarget`: ff4, ff5, ff6, ct and rd). This used to be a hand-written
  // `ff4 || ff5 || ff6` chain here, and `ct` was missing from it: a Chrono Trigger conversion therefore
  // skipped the whole block -- no target bake, no `reverbToEcho`, no derived target bank -- and played
  // its FF7-shaped model against Chrono Trigger's own library rows. Measured 2026-12-06 on Xenogears
  // `103 Bonds of Sea and Fire`: `target bake target=ct source=xgpsx baked=no`, while the same song on
  // `ff6` reported `baked=yes`. `rd` was missing from this chain too, although core already baked it.
  // ---- SOURCE-DIALECT PLAYBACK BRIDGES (run BEFORE the target bake so foreign opcodes like N-SPC 0xE0
  // ProgramChange are translated into AKAO 0xA1 before the bake sees them) ---------------------------
  if (ninSpcBridge_.has_value()) {
    const akseq::codec::akao::Sequence& source =
        playbackSequence_ != nullptr ? *playbackSequence_ : seq;
    if (source.driver == akseq::codec::akao::SourceDriver::NinSnes) {
      akseq::codec::snes::NinSpcTargetSong bridged = akseq::codec::snes::ninspcToAkao(source, *ninSpcBridge_);
      if (!bridged.sequence.tracks.empty()) {
        ninspcBridgeTally_ = std::move(bridged.tally);
        bridgedPlaybackCopy_ = true;
        playbackSequence_ =
            std::make_shared<const akseq::codec::akao::Sequence>(std::move(bridged.sequence));
      }
    }
  }

  if (suzukiBridge_.has_value()) {
    const akseq::codec::akao::Sequence& source =
        playbackSequence_ != nullptr ? *playbackSequence_ : seq;
    if (source.driver == akseq::codec::akao::SourceDriver::SuzukiSnes) {
      akseq::codec::snes::SuzukiTargetSong bridged =
          akseq::codec::snes::suzukiToAkao(source, *suzukiBridge_);
      if (!bridged.sequence.tracks.empty()) {
        suzukiBridgeTally_ = std::move(bridged.tally);
        bridgedPlaybackCopy_ = true;
        playbackSequence_ =
            std::make_shared<const akseq::codec::akao::Sequence>(std::move(bridged.sequence));
      }
    }
  }

  if (lufiaBridge_.has_value()) {
    const akseq::codec::akao::Sequence& source =
        playbackSequence_ != nullptr ? *playbackSequence_ : seq;
    if (source.driver == akseq::codec::akao::SourceDriver::LufiaSnes) {
      akseq::codec::snes::LufiaTargetSong bridged =
          akseq::codec::snes::lufiaToAkao(source, *lufiaBridge_);
      if (!bridged.sequence.tracks.empty()) {
        lufiaBridgeTally_ = std::move(bridged.tally);
        bridgedPlaybackCopy_ = true;
        playbackSequence_ =
            std::make_shared<const akseq::codec::akao::Sequence>(std::move(bridged.sequence));
      }
    }
  }

  if (mmx2Bridge_.has_value()) {
    const akseq::codec::akao::Sequence& source =
        playbackSequence_ != nullptr ? *playbackSequence_ : seq;
    if (source.driver == akseq::codec::akao::SourceDriver::CapcomSnes) {
      akseq::codec::snes::Mmx2TargetSong bridged =
          akseq::codec::snes::mmx2ToAkao(source, *mmx2Bridge_);
      if (!bridged.sequence.tracks.empty()) {
        mmx2BridgeTally_ = std::move(bridged.tally);
        bridgedPlaybackCopy_ = true;
        playbackSequence_ =
            std::make_shared<const akseq::codec::akao::Sequence>(std::move(bridged.sequence));
      }
    }
  }

  if (konamiSnesBridge_.has_value()) {
    const akseq::codec::akao::Sequence& source =
        playbackSequence_ != nullptr ? *playbackSequence_ : seq;
    if (source.driver == akseq::codec::akao::SourceDriver::KonamiSnes) {
      akseq::codec::snes::KonamiSnesTargetSong bridged =
          akseq::codec::snes::konamiSnesToAkao(source, *konamiSnesBridge_);
      if (!bridged.sequence.tracks.empty()) {
        konamiSnesBridgeTally_ = std::move(bridged.tally);
        bridgedPlaybackCopy_ = true;
        playbackSequence_ =
            std::make_shared<const akseq::codec::akao::Sequence>(std::move(bridged.sequence));
      }
    }
  }

  if (snesModBridge_.has_value()) {
    const akseq::codec::akao::Sequence& source =
        playbackSequence_ != nullptr ? *playbackSequence_ : seq;
    if (source.driver == akseq::codec::akao::SourceDriver::SnesMod) {
      akseq::codec::snes::SnesModTargetSong bridged =
          akseq::codec::snes::snesModToAkao(source, *snesModBridge_);
      if (!bridged.sequence.tracks.empty()) {
        snesModBridgeTally_ = std::move(bridged.tally);
        bridgedPlaybackCopy_ = true;
        playbackSequence_ =
            std::make_shared<const akseq::codec::akao::Sequence>(std::move(bridged.sequence));
      }
    }
  }

  const bool snesPlaybackTarget = akseq::play::isAkaoSnesBakeTarget(playbackTargetDriverId_);
  std::shared_ptr<const akseq::play::AkaoBank> playerBank = bank_;
  if (bridgedPlaybackCopy_ && playerBank != nullptr && playerBank->programMapIsSourceDialect) {
    bridgedPlaybackBank_ = akseq::play::bankForBridgedAkao(
        *playerBank, seq.driver == akseq::codec::akao::SourceDriver::KonamiSnes);
    playerBank = bridgedPlaybackBank_;
    options.bank = playerBank;
  }
  // WHETHER THE PLAYER ENDS UP HOLDING A TARGET GAME'S BANK DERIVED FOR A PS1 SOURCE (see the block below).
  // Declared out here because the transport's bank label is written after the Player is built.
  bool derivedTargetBankUsed = false;
  if (snesPlaybackTarget) {
#if AKSEQ_PLAYBACK_TARGET_BAKE_LINKED
    // ---- THE BANK THE BAKE READS, WHICH IS NOT ALWAYS THE CALLER'S (the user's 2026-10-19 rules) ------
    //
    // Two conversion rules, two banks:
    //
    //   * SNES -> SNES (FF4/FF5/FF6 to a different one): the SOURCE game's sample set is preserved. The
    //     caller hands that bank in (the import keeps it), the bake reads it for the target driver's
    //     percussion rows and envelope folds, and the Player sounds it.
    //   * PS1 -> SNES (FF7/8/9 to ff4/5/6): the TARGET game's samples are what play (the user: "if I import
    //     an FF7 song into FF4, I expect the FF4 samples to be playing"). Until the mapping modal has run
    //     (`replaced` false), the caller's bank is the FF7 bank found in the PS1 image - which has no
    //     percussion rows, so the bake reports `drums=0 drumUnmapped=N` and the transport claims the FF7
    //     bank is playing. Measured on FF7 999 Unused under an ff5 target before this: exactly that line.
    //     Build the target game's bank from 8Cetra's supplied reference snapshot and use it for both the
    //     bake and the Player; the mapping modal still overrides it with the user's own answer.
    // THE SAME QUESTION FOR THE SOURCE, from the same one place (`ct` and `rd` included): a Super Famicom
    // AKAO source keeps its own sample set, so no target bank is derived for it.
    const bool sourceIsSnesWriter = akseq::play::isAkaoSnesBakeTarget(playbackSourceDriverId_);
    std::shared_ptr<const akseq::play::AkaoBank> bakeBank = bank_;
    std::shared_ptr<const akseq::play::AkaoBank> derivedTargetBank;
    if (!sourceIsSnesWriter && !replaced) {
      const std::span<const std::uint8_t> supplied =
          akseq::codec::snes::suppliedSnesExportBase(playbackTargetDriverId_);
      if (!supplied.empty()) {
        derivedTargetBank = akseq::play::buildSnesAutoBankForImport({}, supplied);
        if (derivedTargetBank != nullptr && derivedTargetBank->empty()) derivedTargetBank.reset();
        if (derivedTargetBank != nullptr) {
          bakeBank = derivedTargetBank;
          playerBank = derivedTargetBank;
          derivedTargetBankUsed = true;
        }
      }
    }
    // THE BAKE, ON THE COPY. `bakeForTargetDriver` itself skips a same-game pair, but the gate is also
    // checked here so the rule files are not even entered for a native SNES document.
    if (playbackSourceDriverId_ != playbackTargetDriverId_) {
      const akseq::codec::akao::Sequence& bakeInput =
          playbackSequence_ != nullptr ? *playbackSequence_ : seq;
      akseq::play::TargetBakeResult baked = akseq::play::bakeForTargetDriver(
          bakeInput, bakeBank, playbackTargetDriverId_, playbackSourceDriverId_);
      if (baked.report.baked) {
        bakeReport_ = baked.report;
        playbackSequence_ =
            std::make_shared<const akseq::codec::akao::Sequence>(std::move(baked.sequence));
        if (baked.bank != nullptr && !baked.bank->empty()) {
          bakedBank_ = baked.bank;
          playerBank = baked.bank;
        } else if (derivedTargetBankUsed) {
          playerBank = derivedTargetBank;
        } else {
          // FF5/FF6 bakes keep the caller's bank; the Player must still read the one the bake used.
          playerBank = bakeBank;
        }
      }
    }
#endif
    akseq::codec::akao::Sequence prepared = playbackSequence_ != nullptr ? *playbackSequence_ : seq;
    // ECHO: the bake never touches `snesEcho` (`target_bake.h` states that as the contract) - the header's
    // own echo settings are this module's job, and they must be the TARGET's, never the PS1 reverb's.
    if (!prepared.snesEcho.present) {
      const akseq::codec::snes::ReverbToEchoResult converted =
          akseq::codec::snes::reverbToEcho(prepared, playbackTargetDriverId_);
      if (converted.echo.present) prepared.snesEcho = converted.echo;
    }
    // ---- THE DRIVER'S HARDWARE VOICE COUNT: EIGHT VOICES, AND THE EXTRA TRACKS STAY SILENT --------------
    //
    // The selected output driver governs playback (the user, 2026-10-18: "the VU meters should be 1:1 for
    // tracks to VU hardware meters ... it needs to sound like those games!"), and the rule that matters for a
    // CONVERTED song is the one stated with the later report: tracks beyond the driver's eight voices "stay
    // editable but do not sound and are red on the VU" (2026-10-19, the "clicking Convert does an arrangement"
    // bug). An earlier version FOLDED the extra parts onto the eight voices with `consolidateTracks`, which
    // kept more of the music audible but rearranged it - notes merged onto other channels and some dropped -
    // and that is audibly an arrangement, not a conversion. It is no longer done here: the model is played as
    // written, the player's `OneToOne` allocation sounds tracks 1-8 and leaves 9+ silent, and the VU strip
    // shows those channels red. Folding is still available where the user asks for it explicitly: the export
    // modal's "consolidate the tracks" option (`consolidationRequested_`).
    foldReport_.clear();
    playbackSequence_ =
        std::make_shared<const akseq::codec::akao::Sequence>(std::move(prepared));
    options.bank = playerBank;
  }

  // ---- PER-NOTE VELOCITY: THE RENDER-ONLY EXPANSION (docs/138 §4.6) --------------------------------
  //
  // AKAO has no velocity byte, so the model keeps per-note velocity in a SIDE TABLE
  // (`edit::NoteVelocities`) and the renderer applies it by APPENDING the 0xA3 Volume / 0xA8 Expression
  // pair at every note's tick (`edit::expandVelocityForPlayback`). That copy is for PLAYBACK ONLY and must
  // never be exported — which is exactly why the transformation happens here, after every bake/bridge has
  // produced the model this Player will walk, and on a COPY that only `playbackSequence_` holds.
  //
  // TWO PATHS, AND THE USER'S 2026-10-24 DIRECTIVE IS THE SPLIT ("Velocity should be limited to the Impulse
  // Tracker and the FF10 output drivers (all other drivers will merge it into the volume/expression
  // levels)"):
  //
  //   * ffx / it OUTPUT target -> THE VELOCITY LANE. `PlayerOptions::noteVelocityLane` (set above from the
  //     same target) keeps velocity as its own per-voice gain factor that survives later Volume/Pan writes.
  //     The Player reads the factor from a NoteOn cue built from `Event::operand` when `operandBytes > 0`
  //     (the FFX decoder's convention), so the copy stamps each note's velocity there. Stamping is on the
  //     PLAYBACK copy only: the document model never gains bytes a format did not have, which is what the
  //     Velocity tab's side-table design exists to protect.
  //   * EVERY OTHER TARGET -> THE MERGE. `edit::expandVelocityForPlayback` folds the factor into the note's
  //     Volume/Expression level in the render copy, i.e. exactly the "merge it into the volume/expression
  //     levels" half of the directive.
  //
  // BOTH BRANCHES LIVE IN `prepareVelocityForPlayback`, because the Song List's sandbox preview builds its
  // own Player (an `.it` row, docs/148) and must apply the same law. One implementation is what keeps the
  // audition from playing a different mix than the load.
  //
  // THE COPY IS KEPT TWICE: the untransformed base is remembered for EXPORTS (`playbackSequenceBeforeVelocity`),
  // because an export can choose a different output driver from the session's and must re-prepare the velocity
  // law for ITS writer (docs/138 §4.6; the user's "converted to AKAO drivers it would be summed to the volume").
  // Preparing from the already-transformed copy would double-apply the velocity when target and writer agree.
  if (noteVelocities_ != nullptr && !noteVelocities_->empty()) {
    const akseq::codec::akao::Sequence& base =
        playbackSequence_ != nullptr ? *playbackSequence_ : seq;
    playbackSequenceBeforeVelocity_ = playbackSequence_;
    const bool velocityLane =
        playbackTargetDriverId_ == "it" || playbackTargetDriverId_ == "ffx" ||
        playbackTargetDriverId_ == "n64";
    playbackSequence_ = std::make_shared<const akseq::codec::akao::Sequence>(
        prepareVelocityForPlayback(base, *noteVelocities_, velocityLane));
  }

  player_ = std::make_unique<akseq::play::Player>(
      playbackSequence_ != nullptr ? *playbackSequence_ : seq, options);
  renderTarget_.self = this;
  // THE DEVICE THREAD OWNS `renderTarget_.player` WHILE IT IS RUNNING. A UI-thread write here would be a data
  // race with the callback, and in the seamless branch it would also skip the blend: the render thread swaps
  // the pointer itself, at the buffer boundary, once the crossfade is written.
  if (!seamless) {
    renderTarget_.player = player_.get();
  }
  // THE BANK THE PLAYER ACTUALLY HOLDS. A bake may return a modified bank (FF4's GAIN envelopes are
  // written into a copy, target_bake.h); the transport and a later reload must describe and hand back THAT
  // bank, not the caller's pre-bake pointer.
  if (snesPlaybackTarget && (bakedBank_ != nullptr || derivedTargetBankUsed) &&
      playerBank != nullptr) {
    bank_ = playerBank;
  }
  // THE NATIVE S-DSP ENGINE, FROM THE SESSION'S OWN DOCUMENT (docs/189 P3c-3): built at the same funnel as the Player
  // so every load path (open, reverb reload, target change, edit) gives the engine the same material. IT RUNS AFTER
  // THE BANK IS FINAL - the SNES-target block above can replace `bank_` with the target's derived/baked bank, and an
  // engine built before that point would map the hub's sample ordinals through the WRONG bank (measured: CT's engine
  // silent for 1.2 s while the same mapping from the final bank started its notes).
  hubOverride_ = std::move(pendingHubOverride_);
  pendingHubOverride_.reset();
  // THE SAME MUSIC THE PLAYER WALKS (2026-11-15, preview parity): the engine plans the VELOCITY-PREPARED copy
  // when one exists, not the raw document. The Player above walks `playbackSequence_` (the user's velocity
  // lane / merge law applied at 2235), and the Song List's IT preview applies the same law before its engine —
  // so an engine built from the raw `seq` was the one path in the app that ignored the velocity edits, and a
  // preview of the same module did not sound like the session that had loaded it.
  //
  // BUT A BRIDGED COPY IS NOT A VELOCITY COPY (2026-11-15, the preview-parity measurement). The N-SPC, Suzuki and
  // Lufia bridges exist because the PLAYER cannot speak those drivers; their output is an AKAO-shaped
  // approximation, not the document. The native S-DSP engine is the one consumer that CAN read the source-byte
  // model, and the Song List preview hands it exactly that - so handing it the bridge copy made a loaded Lufia or
  // SMRPG song project different notes, different instruments, a different echo and no pitch bends compared with
  // its own preview (measured: Lufia 2 101 session 342 notes / echo absent vs preview 404 / echo present; SMRPG 116
  // session engine refused entirely and fell back to the Player, whose bridged drum rows are the user's "sawtooth").
  // A bake or a velocity expansion is NOT a bridge and keeps the prepared copy.
  const akseq::codec::akao::Sequence& engineDocument =
      (playbackSequence_ != nullptr && !bridgedPlaybackCopy_) ? *playbackSequence_ : seq;
  const bool velocityPreparedCopy =
      noteVelocities_ != nullptr && !noteVelocities_->empty() &&
      playbackSequence_ != nullptr && !bridgedPlaybackCopy_;
  buildSdspEngine(engineDocument, previousSdspActive ? previousSdspFrames : 0,
                  velocityPreparedCopy ? nullptr : noteVelocities_.get());
  hubOverride_.reset();
  if (engineRenderRequested && sdspEngine_ != nullptr) {
    sdspRendererActive_.store(true, std::memory_order_relaxed);
  }
  // NAMED FOR WHAT IS ACTUALLY PLAYING. `Player::bankName()` answers "FF7 sample bank" whenever it holds
  // any bank, and it cannot know about an override, so the replacement names itself here instead of
  // letting the transport claim the FF7 bank is playing when it is not.
  if (replaced) {
    // The override's own label when the caller supplied one (the NES import does), because the bank
    // cannot name itself and "FF4 sample bank" over the synthesized 2A03 voices is a lie the user
    // rightly read as "the NES tones aren't being used".
    if (!bankOverrideLabel.empty()) {
      bankName_ = bankOverrideLabel;
      // Remembered for the bank's lifetime: a reload that passes no label still describes THIS bank.
      lastOverrideLabel_ = bankOverrideLabel;
    } else {
      // NO GAME NAME IS INVENTED HERE. This read "FF4 sample bank (%zu articulation%s)", which was true when
      // FF4 was the only override this build had -- and became a LIE the moment FF5 could replace one too.
      // Measured twice: `Playback::load` printed `bank="FF4 sample bank (15 articulations)"` for an FF5 song,
      // and a reverb change reloads the Player WITHOUT a label, so the transport reverted to "FF4 sample bank"
      // mid-session for a Super Famicom song playing FF5's samples.
      //
      // The bank genuinely cannot name itself -- it is a plain `AkaoBank` with no idea which game produced it
      // -- so when the caller supplies no label the honest answer names only what is known: a replaced bank,
      // and how many articulations it holds. A caller that knows the driver passes a label (the SNES and NES
      // import paths both do), which is where the game name belongs.
      // A RELOAD OF THE SAME BANK REUSES THE NAME IT ALREADY HAD.
      //
      // A reverb change rebuilds the Player and calls `load` again WITHOUT a label -- the bank is unchanged,
      // only the reverb is -- so the name fell back to a generic one and the transport stopped saying which
      // game's samples were playing. The label describes the BANK, so it belongs to the bank's lifetime and
      // not to one load call: `lastOverrideLabel_` is that memory.
      if (!lastOverrideLabel_.empty()) {
        bankName_ = lastOverrideLabel_;
      } else {
        const long long articulations = static_cast<long long>(bank_->articulationCount());
        bankName_ = akseq::loc::trPlural("bank.name.replaced", articulations,
                                         {{"count", std::to_string(articulations)}});
      }
    }
  } else if (derivedTargetBankUsed) {
    // A PS1 SOURCE PLAYING THROUGH THE TARGET GAME'S OWN SAMPLES: name the target, not the PlayStation
    // image the bank was derived from. This branch is the user's "the app still treats FF7 as the bank in
    // use" fix made visible on the transport.
    bankName_ = targetGameBankLabel(playbackTargetDriverId_);
    lastOverrideLabel_.clear();
  } else {
    // THE CORE'S OWN NAMES MAPPED TO THE CATALOG. `Player::bankName()` is a fixed English string in core
    // (`player.h`), and core stays locale-neutral, so the two values it can return are translated here; a
    // future name the UI does not know is passed through unchanged rather than guessed at.
    const std::string coreBankName = player_->bankName();
    if (coreBankName == "FF7 sample bank") {
      bankName_ = akseq::loc::tr("bank.name.ff7");
    } else if (coreBankName == "preview") {
      bankName_ = akseq::loc::tr("bank.name.preview");
    } else {
      bankName_ = coreBankName;
    }
    lastOverrideLabel_.clear();
  }
  // Cached here rather than read through the Player on demand: these are the render thread's fields, and the
  // transport needs them every frame to draw the loop band. Copied once at load, they cannot race and cannot
  // describe a region the audio is not using — they ARE the region the audio is using, taken from the same
  // object.
  if (sdspRendererActive_.load(std::memory_order_relaxed) && sdspLoopEndTick_ > sdspLoopStartTick_) {
    loopStartTick_ = sdspLoopStartTick_;
    loopEndTick_ = sdspLoopEndTick_;
  } else {
    loopStartTick_ = player_->loopStartTick();
    loopEndTick_ = player_->loopEndTick();
  }
  // THE MUSIC TIMELINE, copied at the same moment and for the same reason: it is the Player's own
  // unrolled events, it never changes until the next load, and the views need it on every paint. Taking
  // it here rather than reaching through the Player per frame keeps the UI thread off an object the
  // render thread is walking, and it is a MOVE rather than a copy of the whole expansion.
  musicTimeline_ = player_->timeline();
  hasTimeline_ = true;
  // Reverb bypass / solo does not persist across loads or sessions.
  reverbBypassed_ = false;
  reverbSoloed_ = false;
  player_->setReverbBypassed(false);
  player_->setReverbSoloed(false);
  player_->setMutedTracks(mutedMask_);

  if (!seamless) {
    startAudio();
    return true;
  }

  // ---- THE SEAMLESS RELOAD'S HANDSHAKE --------------------------------------------------------------------
  //
  // The device is still running the outgoing Player, so the swap cannot be done from this thread: the render
  // callback owns `renderTarget_` right now. Publish the incoming Player and wait for the callback to take it
  // over — it renders one buffer, blends the two Players, and swaps at the buffer boundary.
  //
  // The wait is BOUNDED, and the fall-back is the pre-fix behaviour, because a device that has stopped calling
  // back (suspended, lost, or a stream that failed under us) must not hang an edit. The scratch buffer is
  // sized and written BEFORE the pointer is published: the callback may not allocate (audio_output.h's
  // threading rules), so it must never observe a Player with no room to blend into.
  crossfadeScratch_.assign(kCrossfadeScratchFrames * 2, 0);
  // WHETHER THE INCOMING PLAYER MAY INHERIT THE OUTGOING PERFORMANCE. Published before the pointer, with the
  // same release ordering: the callback reads it only after it has acquired the pointer this belongs to.
  pendingCarryState_.store(carrySoundingState, std::memory_order_release);
  swapDone_.store(false, std::memory_order_release);
  pendingSwapPlayer_.store(player_.get(), std::memory_order_release);
  const auto swapDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
  while (!swapDone_.load(std::memory_order_acquire) &&
         std::chrono::steady_clock::now() < swapDeadline) {
    std::this_thread::yield();
  }
  if (!swapDone_.load(std::memory_order_acquire)) {
    // THE DEVICE NEVER CAME BACK FOR A BUFFER. Stop the stream so no callback can be inside the outgoing
    // Player, do the swap here, and restart it: an edit costs a gap in this rare case, but it cannot hang and
    // it cannot free a Player the render thread is still using.
    pendingSwapPlayer_.store(nullptr, std::memory_order_release);
    stopAudio();
    renderTarget_.player = player_.get();
    if (playing_.load(std::memory_order_relaxed)) startAudio();
  }
  // The render thread is on the incoming Player (or the stream is stopped), so the outgoing one is ours to end.
  retired.reset();
  return true;
}

void Playback::play() {
  if (player_ == nullptr) return;
  stopSandbox();
  if (output_ == nullptr || !output_->isRunning()) {
    startAudio();
  }
  renderTarget_.self = this;
  // THE POINTER IS CURRENT BY NOW in every path that reaches here (a load sets it, a callback swaps it at the
  // buffer boundary, a stop leaves it alone), and `Playback::load` is the only writer while a device callback
  // is running. Writing it again is how the original code kept it honest — and it costs nothing.
  renderTarget_.player = player_.get();
  stopped_ = false;
  // THE NATIVE S-DSP ENGINE'S TRANSPORT (docs/189 P3c-3 part 2b): position, stop and seek are answered from the
  // engine's own frame counter; the Player-specific rewind/mute/held-tick machinery below belongs to the PSX path.
  if (sdspRendererActive_.load(std::memory_order_relaxed)) {
    tailActive_.store(false, std::memory_order_relaxed);
    tailFramesLeft_.store(0, std::memory_order_relaxed);
    sdspTailActive_.store(false, std::memory_order_relaxed);
    sdspTailFramesLeft_.store(0, std::memory_order_relaxed);
    sdspTailRewind_.store(false, std::memory_order_relaxed);
    sdspTailRewindTick_.store(-1, std::memory_order_relaxed);
    const bool wasFinished = sdspFinished_.exchange(false, std::memory_order_relaxed);
    std::int32_t targetTick = heldTick_;
    if (sdspEngine_ != nullptr) {
      const std::int32_t length = sdspEngine_->lengthTicks();
      if (wasFinished || (length > 0 && targetTick >= length)) {
        targetTick = 0;
        heldTick_ = 0;
      }
      sdspEngine_->setMutedTracks(mutedMask_);
    }
    const std::int32_t seekTarget = std::max<std::int32_t>(0, targetTick);
    if (deviceRunning()) {
      sdspSeekTick_.store(seekTarget, std::memory_order_relaxed);
    } else {
      sdspSeekToFrame(sdspFrameAtTick(seekTarget));
    }
    playing_.store(true, std::memory_order_relaxed);
    return;
  }
  // A finished song restarts rather than sitting at its end doing nothing, which is what pressing play on
  // a stopped transport means. A PAUSED song must not: its cursor is exactly where the user left it, and
  // rewinding here would make pause indistinguishable from stop — which is the bug the user reported as
  // "stop replays the song".
  if (player_->finished()) player_->rewind();
  // RESUME FROM THE PAUSE, NOT FROM THE END OF THE TAIL. The tail window advanced the Player's own frame
  // cursor while the reverb decayed, so without this a pause at 1.3s would come back at 2.5s. The seek is
  // a request the render thread applies on the next render, which is the next frame of playback.
  if (heldTick_ > 0) player_->seekToTick(heldTick_);
  // Any ring-out is over: the user has asked for music. Clearing the tail first means the callback takes
  // the playing branch and the stale tail does not interleave with the new playback.
  tailActive_.store(false, std::memory_order_relaxed);
  tailFramesLeft_.store(0, std::memory_order_relaxed);
  if (player_ != nullptr) player_->setMutedTracks(mutedMask_);
  // A pending stop rewind is cancelled by an explicit play: the user changed their mind, and honouring a
  // stale rewind would start the song from zero while the cursor says otherwise.
  if (pendingRewind_.exchange(false, std::memory_order_relaxed)) {
    // The rewind was already applied by stop(); nothing further to do beyond not seeking to `heldTick_`.
  }
  playing_.store(true, std::memory_order_relaxed);
}

void Playback::pause() {
  // PAUSE RINGS OUT. The render path stays live for the tail window, so the reverb decays audibly; the
  // position is held so the cursor and the music agree on where the pause was.
  //
  // `heldTick_` is where the user paused. `beginTail` mutings everything without advancing the reported
  // position, and `play()` seeks back to `heldTick_` — so the tail rings, the cursor stays put, and resume
  // continues from the pause rather than from wherever the tail happened to reach.
  if (!playing_.load(std::memory_order_relaxed)) return;
  // ENGINE PATH: pause holds the playhead and stops rendering. There is no ring-out tail yet (named gap): the
  // engine's voices stay where they are and resume with the transport, rather than decaying into a reverb send.
  if (sdspRendererActive_.load(std::memory_order_relaxed)) {
    heldTick_ = currentTick();
    stopped_ = false;
    playing_.store(false, std::memory_order_relaxed);
    beginSdspTail(/*rewind=*/false);
    return;
  }
  heldTick_ = currentTick();
  stopped_ = false;  // paused, not stopped: the position is held and the playhead shows it
  playing_.store(false, std::memory_order_relaxed);
  beginTail();
}

void Playback::stop() {
  // STOP RINGS OUT TOO, and then rewinds. The rewind is asked for after the ring-out, because asking now
  // would move the cue cursor out from under the tail and silence it.
  //
  // THE ORDER HERE IS LOAD-BEARING. `beginTail()` captures the tick the playhead must hold — and for a stop
  // that is 0, not wherever playback happened to be. Setting `heldTick_ = 0` AFTER the capture left the
  // playhead showing the stop point for the whole ring-out (the check caught it: "transport stop: tick=78
  // FAIL: did not rewind"), so the zeroing comes first.
  // ENGINE PATH: stop rings out through the engine's own release envelopes and lands at zero when the tail window
  // closes (a stop already stopped rewinds immediately, like the Player path).
  if (sdspRendererActive_.load(std::memory_order_relaxed)) {
    const bool wasPlayingEngine = playing_.load(std::memory_order_relaxed);
    stopped_ = true;
    heldTick_ = 0;
    landedTick_ = 0;
    sdspFinished_.store(false, std::memory_order_relaxed);
    playing_.store(false, std::memory_order_relaxed);
    if (wasPlayingEngine) {
      beginSdspTail(/*rewind=*/true);
    } else {
      // A STOP DURING A PAUSE'S RING-OUT CANCELS IT: the tail belongs to the pause the user has now overridden.
      sdspTailActive_.store(false, std::memory_order_relaxed);
      sdspTailFramesLeft_.store(0, std::memory_order_relaxed);
      sdspTailRewind_.store(false, std::memory_order_relaxed);
      sdspTailRewindTick_.store(-1, std::memory_order_relaxed);
      if (deviceRunning()) {
        sdspSeekTick_.store(0, std::memory_order_relaxed);
      } else {
        sdspSeekToFrame(0);
      }
    }
    return;
  }
  const bool wasPlaying = playing_.load(std::memory_order_relaxed);
  stopped_ = true;  // a stopped transport is at zero by definition
  heldTick_ = 0;
  // `stop()` lands at ZERO, so the recorded landing position is zero too — `stopAt` restates it immediately
  // afterwards. Without this, a plain `stop()` would leave `stoppedTick()` reporting wherever an EARLIER
  // `stopAt` had landed, which is a stale answer to a question about the most recent stop.
  landedTick_ = 0;
  playing_.store(false, std::memory_order_relaxed);
  if (wasPlaying) {
    // The rewind is applied when the handoff comes out of the ring-out, NOT here: a rewind now would reset
    // the frame cursor and the tail would then advance it again, leaving the transport reporting wherever
    // the decay happened to reach (the check caught exactly that: "stop: tick=78").
    pendingRewind_.store(true, std::memory_order_relaxed);
    beginTail();
    return;
  }
  // Already stopped: nothing is ringing, so the rewind can be applied immediately and idempotently.
  if (player_ != nullptr) {
    player_->rewind();
    // UI-03: with a device running, the callback drains the rewind request; calling render here would be a
    // second thread inside Player::render.
    if (!deviceRunning()) player_->render(nullptr, 0);
  }
}

void Playback::seekToTick(std::int32_t tick) {
  if (player_ == nullptr && sdspEngine_ == nullptr) return;
  heldTick_ = tick;
  // ENGINE PATH: the seek is a REQUEST the render thread pre-rolls (the engine has no cue cursor), applied when a
  // device callback runs; a headless run applies it here, in the Player path's own idiom.
  if (sdspRendererActive_.load(std::memory_order_relaxed)) {
    sdspFinished_.store(false, std::memory_order_relaxed);
    if (deviceRunning()) {
      sdspSeekTick_.store(tick, std::memory_order_relaxed);
    } else {
      sdspSeekToFrame(sdspFrameAtTick(tick));
    }
    return;
  }
  // A REQUEST: the render thread applies it. Rewriting the cue cursor from the UI thread while the
  // device callback reads it is a data race, not a feature.
  player_->seekToTick(tick);
}

void Playback::stopAt(std::int32_t tick) {
  // STOP, BUT LAND AT `tick` INSTEAD OF ZERO.
  //
  // `stop()` is written for "a stopped transport is at the start by definition", which is true of a fresh
  // load and false of the transport's Stop: the user's Stop returns to where playback last started. Rather
  // than parametrise `stop()` and make every caller think about it, this names the case.
  //
  // THE ORDER IS THE POINT. `stop()` sets `heldTick_ = 0` deliberately (see its comment: the zeroing has to
  // come before `beginTail`, or the playhead shows the stop point for the whole ring-out), so the landing
  // position must be re-stated AFTER it. `tailHeldTick_` is what `displayTick` reads while a ring-out runs,
  // so it is moved too — otherwise the cursor would show 0 during the decay and then jump.
  //
  // THE POSITION IS RECORDED EVEN IF THE PLAYER'S OWN FRAME CURSOR HAS NOT CAUGHT UP. A seek is a request the
  // render thread applies, and in the headless paths there is no render loop to apply it — the check measured
  // the Player's frame cursor and read 0 while the marker was correct. What the user observes is the
  // transport's cursor, which is `stoppedTick()`, so that is made to answer this position rather than the
  // Player's un-advanced frame count. The seek is still issued, and once a device renders it the frame cursor
  // agrees; the two are not allowed to disagree in a way a caller can see.
  stop();
  heldTick_ = tick;
  landedTick_ = tick;
  if (tailActive_.load(std::memory_order_relaxed) || sdspTailActive_.load(std::memory_order_relaxed)) {
    tailHeldTick_ = tick;
  }
  if (sdspRendererActive_.load(std::memory_order_relaxed) && sdspEngine_ != nullptr) {
    sdspFinished_.store(false, std::memory_order_relaxed);
    if (sdspTailActive_.load(std::memory_order_relaxed)) {
      sdspTailRewindTick_.store(tick, std::memory_order_relaxed);
    } else if (deviceRunning()) {
      sdspSeekTick_.store(tick, std::memory_order_relaxed);
    } else {
      sdspSeekToFrame(sdspFrameAtTick(tick));
    }
  }
  if (player_ != nullptr) {
    player_->seekToTick(tick);
    // UI-03: the device callback applies the request; only a headless/no-device run drains it here.
    if (!deviceRunning()) player_->render(nullptr, 0);
  }
}

std::int32_t Playback::currentTick() const {
  if (sdspRendererActive_.load(std::memory_order_relaxed) && sdspEngine_ != nullptr) {
    // THE ENGINE'S OWN POSITION, read from the atomic mirror the device callback publishes (never the
    // render-thread counter directly).
    const std::int64_t frames = sdspFrames_.load(std::memory_order_relaxed);
    return sdspEngine_->tickAtFrame(static_cast<std::uint64_t>(frames < 0 ? 0 : frames));
  }
  if (player_ == nullptr) return 0;
  return player_->tickAtFrame(player_->positionFrames());
}

void Playback::holdAtTick(std::int32_t tick) {
  // The cursor's held position AND the player's, so the readout and the audio agree once a device does render.
  // `landedTick_` is cleared because a hold is not a landing: `stoppedTick()` would otherwise keep reporting a
  // stop that is no longer the most recent position.
  heldTick_ = tick;
  landedTick_ = 0;
  if (tailActive_.load(std::memory_order_relaxed) || sdspTailActive_.load(std::memory_order_relaxed)) {
    tailHeldTick_ = tick;
  }
  if (sdspRendererActive_.load(std::memory_order_relaxed) && sdspEngine_ != nullptr) {
    sdspFinished_.store(false, std::memory_order_relaxed);
    if (sdspTailActive_.load(std::memory_order_relaxed) && sdspTailRewind_.load(std::memory_order_relaxed)) {
      sdspTailRewindTick_.store(tick, std::memory_order_relaxed);
    } else if (deviceRunning()) {
      sdspSeekTick_.store(tick, std::memory_order_relaxed);
    } else {
      sdspSeekToFrame(sdspFrameAtTick(tick));
    }
  }
  if (player_ != nullptr) {
    player_->seekToTick(tick);
    // One zero-frame render applies the request, in the stop path's own idiom: no audio, no time moved.
    // UI-03: not while a device callback owns the Player.
    if (!deviceRunning()) player_->render(nullptr, 0);
  }
}

std::int32_t Playback::stoppedTick() const {
  // WHERE A STOP LANDED. `stop()` always lands at zero, and `displayTick`s first branch says so — but
  // `stopAt()` lands wherever it was told, so the transport needs a way to ask.
  //
  // While a ring-out runs the playhead holds `tailHeldTick_`; after it, the recorded landing position. The
  // Player's own frame cursor is not consulted here: a seek is a request the render thread applies, and in a
  // headless run nothing applies it, so reading the frame count would report 0 for a stop that landed at
  // tick 400. That is a measurement of the wrong thing, which is what the check caught.
  if (!playing_.load(std::memory_order_relaxed) &&
      (tailActive_.load(std::memory_order_relaxed) || sdspTailActive_.load(std::memory_order_relaxed))) {
    return tailHeldTick_;
  }
  return landedTick_;
}

std::int32_t Playback::displayTick() const {  // THE PLAYHEAD, as opposed to the Player's frame cursor. Four cases, and they differ for one reason: the
  // render path has to keep advancing the Player during a ring-out so the reverb and the voices can decay,
  // while the music has stopped.
  //
  //   1. STOPPED: wherever the cursor is HELD. `stop()` holds zero, so a plain stop still reports the start;
  //      `stopAt` and `holdAtTick` hold a position, so a stop-to-marker and a click on the progress bar report
  //      where they moved to. A flat zero here is what made a click on the bar appear to do nothing while the
  //      seek was in fact correct. A stopped transport is at the start by definition.
  //   2. RINGING after a pause: the pause point, because that is where playback will resume.
  //   3. PAUSED with the ring-out OVER: the pause point again. The tail window advanced the raw cursor by
  //      kTailSeconds of frames to decay the reverb, and once `tailActive_` clears there is nothing left to
  //      translate that advance into "this is decay, not music" — falling through to `currentTick()` here is
  //      what made the playhead jump a tail-length forward while silent (the user's report: open the Open
  //      modal over a playing song — which pauses — and the playhead keeps "trying to play", drifting forward
  //      every time a preview hands the device back to the leftover tail). `heldTick_` is where resume starts,
  //      so it is what the playhead shows.
  //   4. otherwise (actually playing): the real cursor.
  if (stopped_) return heldTick_;
  if (!playing_.load(std::memory_order_relaxed) &&
      (tailActive_.load(std::memory_order_relaxed) || sdspTailActive_.load(std::memory_order_relaxed))) {
    return tailHeldTick_;
  }
  if (!playing_.load(std::memory_order_relaxed)) return heldTick_;
  return currentTick();
}

std::int32_t Playback::displayTickSmooth() {
  return static_cast<std::int32_t>(displayTickSmoothF());
}

double Playback::displayTickSmoothF() {
  // Cases 1 and 2 are the same as `displayTick`: a held position is exact already, and extrapolating
  // from a ring-out's cursor would animate a stop. Case 3 — paused with the ring-out over — is too: the
  // raw cursor the tail advanced is a decay artefact, and `heldTick_` is both where the bar sits and
  // where resume starts. The anchor is invalidated here so the first poll after a resume extrapolates
  // from the freshly seeked cursor rather than from a pre-pause frame count.
  if (stopped_) return heldTick_;
  if (!playing_.load(std::memory_order_relaxed) &&
      (tailActive_.load(std::memory_order_relaxed) || sdspTailActive_.load(std::memory_order_relaxed))) {
    return tailHeldTick_;
  }
  if (!playing_.load(std::memory_order_relaxed)) {
    interpAnchored_ = false;
    return heldTick_;
  }
  // THE ENGINE IS THE SOUND (2026-11-14, the user's "playing back the music keeps the progress bar at Measure
  // 0"). A native renderer session (S-DSP / NES / N64 / SPU2 / GC DSP) advances the ENGINE's own frame counter;
  // the Player's cursor stays where the last Player load left it, so extrapolating from `player_->positionFrames()`
  // here pinned the bar and the measure to 0 for the whole song. The atomic mirror the device callback publishes
  // is the one source `currentTick()` already reads for this case.
  if (sdspRendererActive_.load(std::memory_order_relaxed) && sdspEngine_ != nullptr) {
    const std::int64_t raw = sdspFrames_.load(std::memory_order_relaxed);
    const std::uint64_t frames = static_cast<std::uint64_t>(raw < 0 ? 0 : raw);
    const qint64 now = interpClock_.nsecsElapsed();
    double estimate = static_cast<double>(frames);
    constexpr double kMaxExtrapolationSeconds = 0.04;
    if (interpAnchored_ && frames >= static_cast<std::uint64_t>(interpAnchorFrames_)) {
      const double leadSeconds = static_cast<double>(now - interpAnchorNs_) * 1e-9;
      if (leadSeconds >= 0.0 && leadSeconds <= kMaxExtrapolationSeconds) {
        estimate = interpAnchorFrames_ + leadSeconds * audioRate_;
      }
    }
    interpAnchored_ = true;
    interpAnchorFrames_ = static_cast<double>(frames);
    interpAnchorNs_ = now;
    return sdspEngine_->tickAtFrameF(estimate);
  }
  if (player_ == nullptr) return 0.0;

  // The device thread publishes the frame cursor once per period (~480 frames here), so the raw read
  // steps in ~10 ms quanta. A timer that polls it therefore shows the bar advancing 0, 1 or 2 quanta
  // per tick as the timer's phase slides against the device's — the "stutter" no amount of timer
  // tuning removes, because the information itself is quantized. The cure is to hold a (cursor, clock)
  // anchor from the previous call and extrapolate the cursor across the gap: between two periods the
  // rendered count is a straight line at the sample rate, so the estimate is exact to well under a
  // millisecond and every call re-anchors so error cannot accumulate.
  const std::uint64_t frames = player_->positionFrames();
  const qint64 now = interpClock_.nsecsElapsed();
  double estimate = static_cast<double>(frames);
  constexpr double kMaxExtrapolationSeconds = 0.04;  // one poll's lead at most; bounds a stalled producer
  if (interpAnchored_ && frames >= static_cast<std::uint64_t>(interpAnchorFrames_)) {
    const double leadSeconds = static_cast<double>(now - interpAnchorNs_) * 1e-9;
    if (leadSeconds >= 0.0 && leadSeconds <= kMaxExtrapolationSeconds) {
      estimate = interpAnchorFrames_ + leadSeconds * audioRate_;
    }
  }
  // A cursor BELOW the anchor is a loop rewound or a seek applied mid-gesture: answer the raw cursor
  // this once (the bar snaps to the jump) and re-anchor, so the next call extrapolates from the new
  // position rather than across the jump.
  interpAnchored_ = true;
  interpAnchorFrames_ = static_cast<double>(frames);
  interpAnchorNs_ = now;
  return player_->tickAtFrameF(estimate);
}

std::uint64_t Playback::soundingVoices() const {
  // ENGINE PATH: the strip reads the engine's published mask (docs/189 P3c-3 part 3) - the same contract
  // `Player::soundingVoices` provides for the PlayStation path.
  if (sdspRendererActive_.load(std::memory_order_relaxed)) {
    return sdspSoundingMask_.load(std::memory_order_relaxed);
  }
  // Forwarded, not cached: the Player publishes it atomically once per render, so there is nothing to
  // synchronise here and a cache would only add a way for the display to be stale.
  return player_ == nullptr ? 0u : static_cast<std::uint64_t>(player_->soundingVoices());
}

int Playback::activeVirtualVoices() const {
  if (sdspRendererActive_.load(std::memory_order_relaxed)) {
    return static_cast<int>(sdspActiveVirtualVoices_.load(std::memory_order_relaxed));
  }
  return 0;
}

int Playback::virtualVoiceCapacity() const {
  if (sdspRendererActive_.load(std::memory_order_relaxed)) {
    return static_cast<int>(sdspVirtualVoiceCapacity_.load(std::memory_order_relaxed));
  }
  return 0;
}

std::uint16_t Playback::voiceLevel(std::size_t voice) const {
  if (sdspRendererActive_.load(std::memory_order_relaxed)) {
    return voice < sdspVoiceLevels_.size() ? sdspVoiceLevels_[voice].load(std::memory_order_relaxed) : 0;
  }
  return player_ == nullptr ? 0 : player_->voiceLevel(voice);
}

std::uint16_t Playback::voiceVolLevel(std::size_t voice) const {
  if (sdspRendererActive_.load(std::memory_order_relaxed)) {
    return voiceLevel(voice);  // the engine's one envelope; named, not a fabricated second level
  }
  return player_ == nullptr ? 0 : player_->voiceVolLevel(voice);
}

std::uint16_t Playback::voiceFullLevel(std::size_t voice) const {
  if (sdspRendererActive_.load(std::memory_order_relaxed)) {
    return voiceLevel(voice);
  }
  return player_ == nullptr ? 0 : player_->voiceFullLevel(voice);
}

akseq::play::Player::VoiceStatus Playback::voiceStatus(std::size_t voice) const {
  if (sdspRendererActive_.load(std::memory_order_relaxed)) {
    akseq::play::Player::VoiceStatus status;
    if (voice >= sdspVoiceLevels_.size()) return status;
    const std::uint16_t level = sdspVoiceLevels_[voice].load(std::memory_order_relaxed);
    const std::uint8_t track = sdspVoiceTracks_[voice].load(std::memory_order_relaxed);
    status.engaged = (sdspSoundingMask_.load(std::memory_order_relaxed) & (std::uint64_t{1} << voice)) != 0;
    status.level = level;
    status.track = track;
    status.steals = 0;
    return status;
  }
  // Forwarded like the levels: the Player publishes the allocator's state once per render, so a cache
  // here would only be a second, staler answer to the same question (docs/83 §4).
  return player_ == nullptr ? akseq::play::Player::VoiceStatus{} : player_->voiceStatus(voice);
}

std::uint8_t Playback::voiceOfTrack(std::size_t track) const {
  if (sdspRendererActive_.load(std::memory_order_relaxed)) {
    for (std::size_t slot = 0; slot < sdspVoiceTracks_.size(); ++slot) {
      if (sdspVoiceTracks_[slot].load(std::memory_order_relaxed) == track) {
        return static_cast<std::uint8_t>(slot);
      }
    }
    return 0xFF;
  }
  return player_ == nullptr ? 0xFF : player_->voiceOfTrack(track);
}

std::uint32_t Playback::dynamicDrops() const {
  if (sdspRendererActive_.load(std::memory_order_relaxed)) {
    return sdspDropped_.load(std::memory_order_relaxed);
  }
  return player_ == nullptr ? 0u : player_->dynamicDrops();
}

double Playback::displaySeconds() const {
  if (sdspRendererActive_.load(std::memory_order_relaxed) && sdspEngine_ != nullptr) {
    return sdspEngine_->secondsAtTick(displayTick());
  }
  // THE SECONDS THAT MATCH `displayTick`. Converted through the player's own tempo map rather than scaled by
  // `tick / lastTick`, which is a linear approximation and wrong on any song with a tempo change — the
  // transport's Stop was doing exactly that until this existed.
  if (player_ == nullptr) return 0.0;
  return player_->secondsAtTick(displayTick());
}

double Playback::secondsAt(std::int32_t tick) const {
  if (sdspRendererActive_.load(std::memory_order_relaxed) && sdspEngine_ != nullptr) {
    return sdspEngine_->secondsAtTick(tick);
  }
  if (player_ == nullptr) return 0.0;
  return player_->secondsAtTick(tick);
}

double Playback::currentSeconds() const {
  if (sdspRendererActive_.load(std::memory_order_relaxed) && sdspEngine_ != nullptr) {
    const std::int64_t frames = sdspFrames_.load(std::memory_order_relaxed);
    const double rate = audioRate_ > 0.0 ? audioRate_ : 44100.0;
    return static_cast<double>(std::max<std::int64_t>(0, frames)) / rate;
  }
  if (player_ == nullptr) return 0.0;
  return player_->positionSeconds(audioRate_);
}

double Playback::totalSeconds() const {
  if (sdspRendererActive_.load(std::memory_order_relaxed) && sdspEngine_ != nullptr) {
    return sdspEngine_->totalSeconds();
  }
  return player_ == nullptr ? 0.0 : player_->totalSeconds();
}

double Playback::bpmAtPlayhead() const {
  if (sdspRendererActive_.load(std::memory_order_relaxed) && sdspEngine_ != nullptr) {
    return sdspEngine_->bpmAtTick(displayTick());
  }
  // THE PLAYHEAD's tempo, through `displayTick` — not the raw cursor. While the transport is playing the
  // two are the same read; paused, the raw cursor sits a tail-length past the music and the readout would
  // name the tempo of a bar the user never heard.
  if (player_ == nullptr) return 0.0;
  return player_->bpmAtTick(displayTick());
}

bool Playback::finished() const {
  if (sdspRendererActive_.load(std::memory_order_relaxed) && sdspEngine_ != nullptr) {
    return sdspFinished_.load(std::memory_order_relaxed);
  }
  if (player_ == nullptr) return false;
  if (!player_->hasLoop() && sdspLoopRequested_.load(std::memory_order_relaxed) &&
      player_->totalFrames() > 0) {
    return false;
  }
  return player_->finished();
}

void Playback::setSdspMaterial(std::vector<std::uint8_t> aram, int directoryPage,
                              std::vector<std::uint8_t> dspRegisters) {
  // THE MATERIAL IS THE SNAPSHOT'S, NOT A DERIVED BANK (docs/189 P3c-3): ARAM and the DIR register travel
  // together, so a later open can never pair one snapshot's samples with another's directory page.
  sdspAram_ = std::move(aram);
  sdspDirectoryPage_ = directoryPage & 0xFF;
  sdspDspRegisters_ = std::move(dspRegisters);
}

void Playback::clearSdspMaterial() {
  sdspAram_.clear();
  sdspDirectoryPage_ = -1;
  sdspDspRegisters_.clear();
  sdspEngineRefusal_.clear();
  sdspEngine_.reset();
  sdspEngineFrames_ = 0;
  sdspRendererActive_.store(false, std::memory_order_relaxed);
  sdspSeekTick_.store(-1, std::memory_order_relaxed);
  sdspTailActive_.store(false, std::memory_order_relaxed);
  sdspTailFramesLeft_.store(0, std::memory_order_relaxed);
  sdspTailRewind_.store(false, std::memory_order_relaxed);
  sdspTailRewindTick_.store(-1, std::memory_order_relaxed);
  sdspScratchLeft_.clear();
  sdspScratchRight_.clear();
  sdspScratchInterleaved_.clear();
  sdspSoundingMask_.store(0, std::memory_order_relaxed);
  sdspActiveVirtualVoices_.store(0, std::memory_order_relaxed);
  sdspVirtualVoiceCapacity_.store(0, std::memory_order_relaxed);
  sdspAramUsage_ = SdspAramUsage{};
  for (std::size_t slot = 0; slot < sdspVoiceLevels_.size(); ++slot) {
    sdspVoiceLevels_[slot].store(0, std::memory_order_relaxed);
    sdspVoiceTracks_[slot].store(0xFF, std::memory_order_relaxed);
  }
}

void Playback::clearSdspMaterialForOpen() {
  sdspAram_.clear();
  sdspDirectoryPage_ = -1;
  sdspDspRegisters_.clear();
}

Playback::PlanEquivalence Playback::auditPlanAgainstPlayer(const akseq::codec::akao::Sequence& document) {
  // THE NATIVE ANCHOR IS THE ONLY PLACE THIS COMPARISON IS HONEST. A same-driver PS1 session builds the Player from
  // the very sequence the plan is projected from, so a note-for-note disagreement would be a real projection defect.
  // A converted/bridged session has the Player reading a DIFFERENT model (bake, N-SPC/Suzuki/Lufia bridge, velocity
  // expansion), and a session where the native S-DSP engine renders has the Player out of the signal path entirely:
  // both are refused by name rather than compared as if the models were the same.
  PlanEquivalence out;
  if (sdspRendererActive_.load(std::memory_order_relaxed)) {
    out.reason =
        "the native S-DSP engine is the renderer, so the Player's sequence is not what sounds; this audit applies "
        "to PS1-target sessions";
    return out;
  }
  if (playbackSourceDriverId_ != playbackTargetDriverId_) {
    out.reason = "different path: source '" + playbackSourceDriverId_ + "' target '" + playbackTargetDriverId_ +
                 "' - the Player plays a converted/bridged copy, so a plan-vs-Player comparison would be comparing "
                 "different models";
    return out;
  }
  const akseq::codec::akao::Sequence& playerSequence =
      playbackSequence_ != nullptr ? *playbackSequence_ : document;
  if (playbackSequence_ != nullptr) {
    out.reason = "different path: the Player is built from a prepared copy (bake/bridge/velocity expansion), so "
                 "the plan and the Player's model are not the same document";
    return out;
  }
  akseq::hub::DocumentProjectionOptions options;
  options.sourceDriver = playbackSourceDriverId_;
  options.nativeAnchor = true;
  const akseq::hub::DocumentProjectionResult projection =
      akseq::hub::projectDocument(playerSequence, bank_.get(), options);
  if (!projection.projected) {
    out.reason = "plan not projected: " + projection.reason;
    return out;
  }
  const akseq::play::HubSchedule plan = akseq::play::scheduleFromHub(projection.score);
  std::string validatorError;
  out.validatorPassed = akseq::play::validateHubSchedule(plan, &validatorError);
  if (!out.validatorPassed) {
    out.reason = "plan failed validateHubSchedule: " + validatorError;
    return out;
  }
  out.comparable = true;
  out.planTracks = plan.tracks.size();
  out.playerTracks = playerSequence.tracks.size();
  const std::size_t commonTracks = std::min(plan.tracks.size(), playerSequence.tracks.size());
  for (std::size_t trackIndex = 0; trackIndex < commonTracks; ++trackIndex) {
    const akseq::play::ScheduleTrack& planTrack = plan.tracks[trackIndex];
    const akseq::codec::akao::Track& playerTrack = playerSequence.tracks[trackIndex];
    // THE PLAYER'S NOTES, from the same walk the projection uses: every Note event with the driver's own audible
    // length (ties folded), in event order.
    std::vector<std::tuple<std::int32_t, int, std::int32_t>> playerNotes;
    for (std::size_t eventIndex = 0; eventIndex < playerTrack.events.size(); ++eventIndex) {
      const akseq::codec::akao::Event& event = playerTrack.events[eventIndex];
      if (event.category != akseq::codec::akao::Category::Note) continue;
      playerNotes.emplace_back(event.tick, static_cast<int>(event.key),
                               akseq::codec::akao::audibleTicksOfNote(playerTrack, eventIndex));
    }
    out.planNotes += static_cast<int>(planTrack.notes.size());
    out.playerNotes += static_cast<int>(playerNotes.size());
    const std::size_t commonNotes = std::min(planTrack.notes.size(), playerNotes.size());
    for (std::size_t noteIndex = 0; noteIndex < commonNotes; ++noteIndex) {
      const akseq::play::ScheduleNote& planNote = planTrack.notes[noteIndex];
      const auto& [tick, key, duration] = playerNotes[noteIndex];
      bool matched = true;
      if (planNote.startTick != tick) {
        ++out.tickMismatches;
        matched = false;
      }
      if (static_cast<int>(std::lround(planNote.pitch)) != key) {
        ++out.pitchMismatches;
        matched = false;
      }
      if (planNote.durationTicks != duration) {
        ++out.durationMismatches;
        matched = false;
      }
      if (matched) ++out.matchedNotes;
    }
  }
  return out;
}

std::string Playback::sdspMaterialReportForCheck() const {
  if (!hasSdspMaterial()) return "sdsp-material: no SPC material on this session";
  const akseq::play::AkaoBank* bank = bank_.get();
  const std::size_t rows = (bank != nullptr && !bank->articulations.empty()) ? bank->articulations.size() : 0;
  std::size_t slotted = 0;
  std::size_t resolved = 0;
  for (std::size_t row = 0; bank != nullptr && row < rows; ++row) {
    const akseq::play::AkaoArticulation& articulation = bank->articulations[row];
    if (articulation.sourceDirSlot == 0xFFFF) continue;
    ++slotted;
    if (akseq::play::sdspSampleFromAram(sdspAram_, sdspDirectoryPage_,
                                        static_cast<int>(articulation.sourceDirSlot))
            .has_value()) {
      ++resolved;
    }
  }
  return "sdsp-material: rows=" + std::to_string(rows) + " dir-slotted=" + std::to_string(slotted) +
         " resolved=" + std::to_string(resolved);
}

std::vector<akseq::play::SdspSampleSource> Playback::sdspSampleSources() const {
  // THE SHARED JOIN (spc_material.h): the Song List preview builds its S-DSP material with the same function, so a
  // preview and a load can never disagree about which DIR entry a bank row means (docs/189 P4/P5).
  if (!hasSdspMaterial()) return {};
  const akseq::play::SpcSdspMaterial material =
      akseq::play::buildSpcSdspMaterial(sdspAram_, sdspDirectoryPage_, bank_.get(), sdspDspRegisters_);
  return material.samples;
}

void Playback::setHubOverrideForNextLoad(akseq::hub::HubScore score) noexcept {
  pendingHubOverride_ = std::move(score);
}

void Playback::buildSdspEngine(const akseq::codec::akao::Sequence& seq, std::uint64_t startFrame,
                               const akseq::edit::NoteVelocities* velocities) {
  // THE ROUTE (docs/189 P3c-3): the session's own document -> the ONE hub dispatch -> the target-neutral plan ->
  // the native S-DSP engine fed by the snapshot's own ARAM/DIR. Every failure is a NAMED no-engine state, never a
  // silent relabel: the surfaces keep reporting the declared engine as a fallback when this returns early.
  sdspEngine_.reset();
  sdspEngineFrames_ = 0;
  sdspEngineRefusal_.clear();
  sdspActiveVirtualVoices_.store(0, std::memory_order_relaxed);
  sdspVirtualVoiceCapacity_.store(0, std::memory_order_relaxed);
  // WHICH NATIVE RENDERER THE TARGET DECLARES (docs/189 P1/P5). The S-DSP and the NES APU are both real renderers in
  // this build; any other target keeps the Player path, and the surfaces keep reporting the PS1 SPU as running because
  // that is what sounds the song. The engine path must never outlive its target.
  const akseq::config::PlaybackEngine declaredEngine =
      akseq::config::sessionPlaybackProfileFor(playbackTargetDriverId_, playbackSourceDriverId_).engine;
  if (declaredEngine != akseq::config::PlaybackEngine::Sdsp &&
      declaredEngine != akseq::config::PlaybackEngine::NesApu &&
      declaredEngine != akseq::config::PlaybackEngine::SoftwareMixer &&
      declaredEngine != akseq::config::PlaybackEngine::N64Audio &&
      declaredEngine != akseq::config::PlaybackEngine::GcDsp &&
      declaredEngine != akseq::config::PlaybackEngine::Spu2 &&
      declaredEngine != akseq::config::PlaybackEngine::Genesis) {
    sdspEngineRefusal_ = "the selected output driver declares no native renderer engine";
    return;
  }
  // THE PLAN'S SOURCE (docs/189 E+D): normally the document's own projection. When the shell has declared the session's
  // HUB0 authoritative because it DIVERGES from the document, the engine plans THE HUB CARRIER instead - the central
  // format is what sounds, not the stale native document. ONE build (`play::buildSessionPlan`) serves every engine
  // branch below AND the Song List preview, so the plan's options cannot drift between a preview and a load.
  akseq::play::SessionPlanRequest planRequest;
  planRequest.document = &seq;
  planRequest.hubCarrier = hubOverride_.has_value() ? &*hubOverride_ : nullptr;
  planRequest.bank = bank_.get();
  planRequest.velocities = velocities;
  planRequest.sourceDriverId = playbackSourceDriverId_;
  akseq::play::SessionPlan planned = akseq::play::buildSessionPlan(planRequest);
  if (!planned.refusal.empty()) {
    sdspEngineRefusal_ = planned.refusal;
    return;
  }
  sdspPlanFromCarrier_ = hubOverride_.has_value();
  akseq::play::HubSchedule plan = std::move(planned.plan);
  const std::string planSource = planned.source;
  if (plan.loop.kind != akseq::hub::HubLoopKind::None && plan.loop.endTick > plan.loop.startTick) {
    sdspLoopStartTick_ = plan.loop.startTick;
    sdspLoopEndTick_ = plan.loop.endTick;
  } else {
    sdspLoopStartTick_ = 0;
    sdspLoopEndTick_ = 0;
  }
  // THE NES APU RENDERER (docs/189 P5): its material is the PLAN itself (synthesized 2A03 voices), so it needs no SPC
  // snapshot and no DIR samples. It installs into the same `sdspEngine_` slot, so the callback, seek, tail and VU paths
  // are the ones already written against play::Renderer.
  if (declaredEngine == akseq::config::PlaybackEngine::NesApu) {
    auto engine = std::make_unique<akseq::play::NesApuRenderer>(
        audioRate_ > 0.0 ? static_cast<unsigned>(audioRate_) : 44100u);
    std::string engineError;
    if (!engine->configureFromPlan(plan, &engineError)) {
      sdspEngineRefusal_ = engineError;
      return;
    }
    std::size_t planNotes = 0;
    for (const akseq::play::ScheduleTrack& track : plan.tracks) planNotes += track.notes.size();
    sdspEngineBuildSummary_ = "plan source: " + planSource + "; plan " + std::to_string(planNotes) +
                              " note(s), " + std::to_string(plan.tracks.size()) + " track(s), length " +
                              std::to_string(plan.lengthTicks) + "; engine NES 2A03 APU";
    for (const std::string& line : engine->report()) sdspEngineBuildSummary_ += "; " + line;
    sdspEngine_ = std::move(engine);
    pushTransientStateToEngine();
    sdspAramUsage_ = SdspAramUsage{};
    sdspSoundingMask_.store(0, std::memory_order_relaxed);
    for (std::size_t slot = 0; slot < sdspVoiceLevels_.size(); ++slot) {
      sdspVoiceLevels_[slot].store(0, std::memory_order_relaxed);
      sdspVoiceTracks_[slot].store(0xFF, std::memory_order_relaxed);
    }
    sdspDropped_.store(0, std::memory_order_relaxed);
    sdspScratchLeft_.assign(8192, 0.0f);
    sdspScratchRight_.assign(8192, 0.0f);
    sdspScratchInterleaved_.assign(8192 * 2, 0);
    sdspFrames_.store(0, std::memory_order_relaxed);
    if (startFrame > 0) sdspSeekToFrame(startFrame);
    return;
  }
  // THE GENESIS / MEGA DRIVE FAMILY RENDERER: the YM2612 four-operator synth,
  // SN76489 PSG, and the Sega CD RF5C164 / 32X PWM sample channels.  Its
  // material is the session bank (FM patches + source PCM), and the plan is
  // the same hub plan every other native engine consumes.
  if (declaredEngine == akseq::config::PlaybackEngine::Genesis) {
    if (bank_ == nullptr || bank_->articulations.empty()) {
      sdspEngineRefusal_ = "the Genesis renderer has no session bank material";
      return;
    }
    akseq::play::GenesisRendererConfig genesisConfig;
    genesisConfig.sampleRate = audioRate_ > 0.0 ? static_cast<unsigned>(audioRate_) : 44100u;
    genesisConfig.oversample = 2;
    genesisConfig.targetDriver = playbackTargetDriverId_;
    const bool genesisSource =
        playbackSourceDriverId_.empty() || playbackSourceDriverId_ == "genesis" ||
        playbackSourceDriverId_ == "segacd" || playbackSourceDriverId_ == "genesis32x" ||
        playbackSourceDriverId_ == "segacd32x";
    bool hasSourceSamples = false;
    if (bank_ != nullptr) {
      hasSourceSamples = !bank_->samples.empty();
      if (!hasSourceSamples) {
        for (const auto& sp : bank_->sourcePcm) {
          if (!sp.pcm.empty()) {
            hasSourceSamples = true;
            break;
          }
        }
      }
      if (!hasSourceSamples) {
        for (const auto& art : bank_->articulations) {
          if (art.sourceBrrOffset > 0 && art.sourceBrrBytes >= 18) {
            hasSourceSamples = true;
            break;
          }
        }
      }
    }
    // Never play defaultFmPatch() placeholder sounds for an unconverted sample-based song.
    genesisConfig.allowPlaceholderFallback = genesisSource || !hasSourceSamples;
    auto engine = std::make_unique<akseq::play::GenesisRenderer>(genesisConfig, *bank_);
    std::string engineError;
    if (!engine->configureFromPlan(plan, &engineError)) {
      sdspEngineRefusal_ = engineError;
      return;
    }
    std::size_t planNotes = 0;
    for (const akseq::play::ScheduleTrack& track : plan.tracks) planNotes += track.notes.size();
    sdspEngineBuildSummary_ = "plan source: " + planSource + "; plan " + std::to_string(planNotes) +
                              " note(s), " + std::to_string(plan.tracks.size()) + " track(s), length " +
                              std::to_string(plan.lengthTicks) + "; engine Genesis YM2612 + PSG (" +
                              std::to_string(engine->voiceCapacity()) + " VU cells); " +
                              std::to_string(engine->plannedNotesWithVoice()) + "/" +
                              std::to_string(engine->plannedNotes()) + " planned note(s) voiced";
    for (const std::string& line : engine->report()) sdspEngineBuildSummary_ += "; " + line;
    sdspEngine_ = std::move(engine);
    pushTransientStateToEngine();
    sdspAramUsage_ = SdspAramUsage{};
    sdspSoundingMask_.store(0, std::memory_order_relaxed);
    for (std::size_t slot = 0; slot < sdspVoiceLevels_.size(); ++slot) {
      sdspVoiceLevels_[slot].store(0, std::memory_order_relaxed);
      sdspVoiceTracks_[slot].store(0xFF, std::memory_order_relaxed);
    }
    sdspDropped_.store(0, std::memory_order_relaxed);
    sdspScratchLeft_.assign(8192, 0.0f);
    sdspScratchRight_.assign(8192, 0.0f);
    sdspScratchInterleaved_.assign(8192 * 2, 0);
    sdspFrames_.store(0, std::memory_order_relaxed);
    if (startFrame > 0) sdspSeekToFrame(startFrame);
    return;
  }
  // THE PS2 SPU2 RENDERER (docs/189 P5, docs/122): the FFX target's own engine. Material = the session bank's PSX-ADPCM
  // sample sections (the SPU-ADPCM family both PlayStation units share); the reverb is the MEASURED SPU2 unit with the
  // song's own preset (`Sequence::reverbType` - the same value the Player reads). Core 1's unit is configured but not fed
  // (the plan has no per-core voice routing); the engine's report names that and the ADSR-table gap.
  if (declaredEngine == akseq::config::PlaybackEngine::Spu2) {
    if (bank_ == nullptr || bank_->empty()) {
      sdspEngineRefusal_ = "the SPU2 renderer has no session bank material";
      return;
    }
    akseq::play::Spu2RendererConfig spu2Config;
    spu2Config.sampleRate = audioRate_ > 0.0 ? static_cast<unsigned>(audioRate_) : 48000u;
    spu2Config.bank = *bank_;
    spu2Config.reverbPreset = seq.reverbType;
    spu2Config.targetDriver = playbackTargetDriverId_;
    auto engine = std::make_unique<akseq::play::Spu2Renderer>(spu2Config);
    std::string engineError;
    if (!engine->configureFromPlan(plan, &engineError)) {
      sdspEngineRefusal_ = engineError;
      return;
    }
    std::size_t planNotes = 0;
    for (const akseq::play::ScheduleTrack& track : plan.tracks) planNotes += track.notes.size();
    sdspEngineBuildSummary_ = "plan source: " + planSource + "; plan " + std::to_string(planNotes) +
                              " note(s), " + std::to_string(plan.tracks.size()) + " track(s), length " +
                              std::to_string(plan.lengthTicks) + "; engine PS2 SPU2 (software core); " +
                              std::to_string(engine->nativeSamples()) + " bank sample(s) decoded, " +
                              std::to_string(engine->plannedNotesWithSample()) + "/" +
                              std::to_string(engine->plannedNotes()) + " planned note(s) resolve; reverb preset " +
                              std::to_string(engine->reverbPreset()) + " (measured SPU2 unit, core 0)";
    for (const std::string& line : engine->report()) sdspEngineBuildSummary_ += "; " + line;
    sdspEngine_ = std::move(engine);
    pushTransientStateToEngine();
    sdspAramUsage_ = SdspAramUsage{};
    sdspSoundingMask_.store(0, std::memory_order_relaxed);
    for (std::size_t slot = 0; slot < sdspVoiceLevels_.size(); ++slot) {
      sdspVoiceLevels_[slot].store(0, std::memory_order_relaxed);
      sdspVoiceTracks_[slot].store(0xFF, std::memory_order_relaxed);
    }
    sdspDropped_.store(0, std::memory_order_relaxed);
    sdspScratchLeft_.assign(8192, 0.0f);
    sdspScratchRight_.assign(8192, 0.0f);
    sdspScratchInterleaved_.assign(8192 * 2, 0);
    sdspFrames_.store(0, std::memory_order_relaxed);
    if (startFrame > 0) sdspSeekToFrame(startFrame);
    return;
  }
  // THE N64 ENGINE (docs/189 189.18): the target's own N64 audio renderer, fed the import's NATIVE VADPCM-decoded PCM
  // (parallel to the bank rows) and the set's own AL aux reverb system/preset. The plan is the hub's. A session with no
  // native material (a degraded N64 bank) REFUSES by name here, and the declared-vs-running surface keeps saying so.
  // THE ENGINE IS ALWAYS THE DECLARED ONE, EXCEPT WHERE THE TREE SAYS ITS RENDERER IS UNBUILT (2026-11-15, the
  // user's report on the 1e045ef0 package: "output is horribly regressed, lots of echo. some notes and pitches are
  // all wrong"). Until this line the N64 renderer ran whenever the native material existed, whatever
  // `kN64Playback.rendererBuilt` said - so flipping that flag back was not a revert: the engine kept running and the
  // session merely RELABELLED it as the fallback. The flag is the gate it was always meant to be: an unbuilt engine
  // leaves the PS1 SPU fallback in place, which is what "rendererBuilt = false" states.
  if (declaredEngine == akseq::config::PlaybackEngine::N64Audio &&
      (akseq::config::kN64Playback.rendererBuilt || n64EngineForcedByEnvironment())) {
    std::shared_ptr<const akseq::codec::n64::N64NativeBank> effectiveN64Bank = n64NativeBank_;
    if ((effectiveN64Bank == nullptr || effectiveN64Bank->samples.empty()) &&
        bank_ != nullptr && !bank_->empty()) {
      effectiveN64Bank = synthesizeN64NativeBankFromAkaoBank(*bank_);
    }
    if (effectiveN64Bank == nullptr || effectiveN64Bank->samples.empty()) {
      sdspEngineRefusal_ = "the N64 renderer has no native material (the bank path did not build)";
      return;
    }
    akseq::play::N64RendererConfig n64Config;
    n64Config.sampleRate = audioRate_ > 0.0 ? static_cast<unsigned>(audioRate_) : 44100u;
    n64Config.material = effectiveN64Bank;
    n64Config.targetDriver = playbackTargetDriverId_;
    n64Config.filterMoves = n64FilterMoves_;
    n64Config.priorityMoves = n64PriorityMoves_;
    n64Config.conkerAuxBus = conkerAuxBus_;
  // THE SOURCE'S POOL, not the renderer's default (docs/200 §200.9): OoT/MM say 24 notes in their audio spec, and
  // a 16-voice engine steals/mutes the difference (measured: 16 of 20 notes on a synthetic chord vs 20 of 20).
  n64Config.maxVoices = n64NotePoolSize_;
    n64Config.reverbSystem = n64ReverbSystem_ >= 0
                                 ? static_cast<akseq::play::N64ReverbSystem>(n64ReverbSystem_)
                                 : akseq::play::N64ReverbSystem::Sm64;
    n64Config.reverbPreset = n64ReverbPreset_;
    // An aux-bus game template (Conker/GoldenEye/Banjo/DK64/Banjo-Tooie) is rendered by the game's own
    // AL aux bus, not by the EAD ring-buffer unit; never hand the ring unit a non-matching custom block.
    if (!akseq::play::n64ReverbSystemUsesAuxBus(n64Config.reverbSystem)) {
      n64Config.customReverbParameters = n64ReverbParams_;
    }
    n64Config.reverbSendGain = static_cast<float>(reverbWet_) / 100.0f;
    auto engine = std::make_unique<akseq::play::N64Renderer>(n64Config);
    std::string engineError;
    if (!engine->configureFromPlan(plan, &engineError)) {
      sdspEngineRefusal_ = engineError;
      return;
    }
    std::size_t planNotes = 0;
    for (const akseq::play::ScheduleTrack& track : plan.tracks) planNotes += track.notes.size();
    sdspEngineBuildSummary_ = "plan source: " + planSource + "; plan " + std::to_string(planNotes) +
                              " note(s), " + std::to_string(plan.tracks.size()) + " track(s), length " +
                              std::to_string(plan.lengthTicks) + "; engine N64 RSP audio engine; " +
                              std::to_string(engine->nativeSamples()) + " native sample(s), " +
                              std::to_string(engine->plannedNotesWithSample()) + "/" +
                              std::to_string(engine->plannedNotes()) + " planned note(s) resolve";
    for (const std::string& line : engine->report()) sdspEngineBuildSummary_ += "; " + line;
    sdspEngine_ = std::move(engine);
    sdspVirtualVoiceCapacity_.store(
        static_cast<std::uint16_t>(std::clamp(n64Config.maxVoices, 0, 65535)),
        std::memory_order_relaxed);
    pushTransientStateToEngine();
    sdspAramUsage_ = SdspAramUsage{};
    sdspSoundingMask_.store(0, std::memory_order_relaxed);
    sdspActiveVirtualVoices_.store(0, std::memory_order_relaxed);
    for (std::size_t slot = 0; slot < sdspVoiceLevels_.size(); ++slot) {
      sdspVoiceLevels_[slot].store(0, std::memory_order_relaxed);
      sdspVoiceTracks_[slot].store(0xFF, std::memory_order_relaxed);
    }
    sdspDropped_.store(0, std::memory_order_relaxed);
    sdspScratchLeft_.assign(8192, 0.0f);
    sdspScratchRight_.assign(8192, 0.0f);
    sdspScratchInterleaved_.assign(8192 * 2, 0);
    sdspFrames_.store(0, std::memory_order_relaxed);
    if (startFrame > 0) sdspSeekToFrame(startFrame);
    return;
  }
  // THE SOFTWARE-MIXER RENDERER (docs/189 P5): the IT/tracker target's own engine. Its material is the SESSION BANK's
  // PSX-ADPCM sample sections (the one conversion the import already made), decoded here by the chip's own decoder; the
  // plan is the hub's, and the same seconds-based envelope/level code the S-DSP engine uses keeps the two engines from
  // disagreeing about a hub envelope. Named limits: no reverb bus, and the module's own envelope/NNA structures are not
  // re-imported (the projection's report states that).
  if (declaredEngine == akseq::config::PlaybackEngine::SoftwareMixer) {
    const bool hasGcNative = gcNativeMaterial_ != nullptr && !gcNativeMaterial_->samples.empty();
    if (!hasGcNative && (bank_ == nullptr || bank_->empty())) {
      sdspEngineRefusal_ = "the software mixer has no session bank material";
      return;
    }
    akseq::play::SoftwareMixerConfig mixerConfig;
    mixerConfig.sampleRate = audioRate_ > 0.0 ? static_cast<unsigned>(audioRate_) : 44100u;
    mixerConfig.maxVoices = (playbackTargetDriverId_ == "it" || playbackSourceDriverId_ == "it") ? 256 : 64;
    mixerConfig.targetDriver = playbackTargetDriverId_;
    if (hasGcNative) mixerConfig.nativeMaterial = gcNativeMaterial_;
    const akseq::play::AkaoBank emptyBank;
    auto engine = std::make_unique<akseq::play::SoftwareMixerRenderer>(
        mixerConfig, bank_ != nullptr ? *bank_ : emptyBank);
    std::string engineError;
    if (!engine->configureFromPlan(plan, &engineError)) {
      sdspEngineRefusal_ = engineError;
      return;
    }
    std::size_t planNotes = 0;
    for (const akseq::play::ScheduleTrack& track : plan.tracks) planNotes += track.notes.size();
    sdspEngineBuildSummary_ = "plan source: " + planSource + "; plan " + std::to_string(planNotes) +
                              " note(s), " + std::to_string(plan.tracks.size()) + " track(s), length " +
                              std::to_string(plan.lengthTicks) + "; engine software mixer (" +
                              std::to_string(mixerConfig.maxVoices) + " voices); " +
                              std::to_string(engine->nativeSamples()) + " native PCM sample(s), " +
                              std::to_string(engine->decodedSamples()) + " bank row(s) decoded, " +
                              std::to_string(engine->plannedNotesWithSample()) + "/" +
                              std::to_string(engine->plannedNotes()) + " planned note(s) resolve; no reverb bus (named)";
    sdspEngine_ = std::move(engine);
    pushTransientStateToEngine();
    sdspAramUsage_ = SdspAramUsage{};
    sdspSoundingMask_.store(0, std::memory_order_relaxed);
    sdspActiveVirtualVoices_.store(0, std::memory_order_relaxed);
    sdspVirtualVoiceCapacity_.store(static_cast<std::uint16_t>(mixerConfig.maxVoices), std::memory_order_relaxed);
    for (std::size_t slot = 0; slot < sdspVoiceLevels_.size(); ++slot) {
      sdspVoiceLevels_[slot].store(0, std::memory_order_relaxed);
      sdspVoiceTracks_[slot].store(0xFF, std::memory_order_relaxed);
    }
    sdspDropped_.store(0, std::memory_order_relaxed);
    sdspScratchLeft_.assign(8192, 0.0f);
    sdspScratchRight_.assign(8192, 0.0f);
    sdspScratchInterleaved_.assign(8192 * 2, 0);
    sdspFrames_.store(0, std::memory_order_relaxed);
    if (startFrame > 0) sdspSeekToFrame(startFrame);
    return;
  }
  // THE GAMECUBE DSP ENGINE (2026-11-14, the user's "if the gamecube output driver does not exist, create it").
  // Its material is the import's decoded ADPCM4 PCM, not the PSX-baked bank; it is a SIMULATOR of the GC's music
  // system (the user: "not creating an emulator ... just trying to sound like it"), so the shared scheduler,
  // hub envelope lane and mixer do the work and every approximation is in the engine's own report. It installs in
  // the same native-engine slot as the S-DSP/N64/SPU2 renderers, so the callback, seek, tail and VU paths are the
  // ones already written against play::Renderer.
  if (declaredEngine == akseq::config::PlaybackEngine::GcDsp) {
    std::shared_ptr<const akseq::play::GcNativeMaterial> effectiveGcMaterial = gcNativeMaterial_;
    const akseq::play::HubSchedule* activeGcPlan = &plan;
    akseq::play::HubSchedule synthesizedGcPlan;
    if ((effectiveGcMaterial == nullptr || effectiveGcMaterial->samples.empty()) &&
        bank_ != nullptr && !bank_->empty()) {
      effectiveGcMaterial = synthesizeGcNativeMaterialFromAkaoBank(*bank_);
      synthesizedGcPlan = plan;
      for (akseq::hub::HubSample& sample : synthesizedGcPlan.samples) {
        if (sample.id.rfind("psx:smp:", 0) != 0 || sample.id.size() <= 8) continue;
        bool allDigits = true;
        std::size_t idx = 0;
        for (std::size_t p = 8; p < sample.id.size(); ++p) {
          const unsigned char ch = static_cast<unsigned char>(sample.id[p]);
          if (ch < '0' || ch > '9') {
            allDigits = false;
            break;
          }
          idx = idx * 10 + static_cast<std::size_t>(ch - '0');
        }
        if (allDigits && idx < bank_->articulations.size()) {
          sample.sampleRate = 44100u;
          sample.rootKey = bank_->articulations[idx].unityKey;
          sample.tuneCents = bank_->articulations[idx].fineTuneCents;
          sample.storedRateHz = bank_->articulations[idx].storedRateHz;
        }
      }
      activeGcPlan = &synthesizedGcPlan;
    }
    if (effectiveGcMaterial == nullptr || effectiveGcMaterial->samples.empty()) {
      sdspEngineRefusal_ = "the GC DSP renderer has no native material (no decoded ADPCM4 sample)";
      return;
    }
    akseq::play::GcDspEngineConfig gcConfig;
    // PER-DOCUMENT AUX EFFECT (2026-11-15): the source states the send amount but not delay-vs-reverb, so the
    // Song Info row stores the choice; "off" disables the AUX bus entirely.
    const QString auxKey = QStringLiteral("gc/auxEffect2/") + QString::fromStdString(gcDocumentKey_);
    const QString auxEffect = QSettings().value(auxKey, QStringLiteral("room")).toString();
    if (auxEffect == QStringLiteral("off")) {
      gcConfig.auxReverb = false;
    } else {
      gcConfig.auxEffect = auxEffect == QStringLiteral("room")
                               ? akseq::play::GcDspEngineConfig::AuxEffect::Room
                               : akseq::play::GcDspEngineConfig::AuxEffect::Delay;
      // AN EXPLICIT CHOICE ON A SONG WITH NO SOURCE SEND (the Wii Shop carries none anywhere in its archive):
      // apply the clean-room stand-in send. Un-chosen songs (no key) stay dry when their source sends nothing,
      // so Mega Man 9 still has no reverb. The value is the stand-in level, not a source measurement.
      if (QSettings().contains(auxKey)) gcConfig.auxStandInSend = 0.35;
    }
    gcConfig.sampleRate = audioRate_ > 0.0 ? static_cast<unsigned>(audioRate_) : 44100u;
    gcConfig.maxVoices = 320;  // the software pool, sized to the measured peak (Zora 258); docs/195
    gcConfig.material = effectiveGcMaterial;
    gcConfig.targetDriver = playbackTargetDriverId_;
    auto engine = std::make_unique<akseq::play::GcDspRenderer>(gcConfig);
    std::string engineError;
    if (!engine->configureFromPlan(*activeGcPlan, &engineError)) {
      sdspEngineRefusal_ = engineError;
      return;
    }
    std::size_t planNotes = 0;
    for (const akseq::play::ScheduleTrack& track : plan.tracks) planNotes += track.notes.size();
    sdspEngineBuildSummary_ = "plan source: " + planSource + "; plan " + std::to_string(planNotes) +
                              " note(s), " + std::to_string(plan.tracks.size()) + " track(s), length " +
                              std::to_string(plan.lengthTicks) + "; engine GC DSP; " +
                              std::to_string(engine->nativeSamples()) + " native sample(s), " +
                              std::to_string(engine->plannedNotesWithSample()) + "/" +
                              std::to_string(engine->plannedNotes()) + " planned note(s) resolve; " +
                              std::to_string(engine->voiceCapacity()) +
                              "-voice software pool, envelopes approximated, AX AUX delay stand-in (named), "
                              "per-track AUX send" +
                              std::string("; AUX effect per song: ") +
                              (gcConfig.auxReverb
                                   ? (gcConfig.auxEffect == akseq::play::GcDspEngineConfig::AuxEffect::Room ? "reverb"
                                                                                                        : "delay")
                                   : "off") +
                              " (key '" + gcDocumentKey_ + "')";
    for (const std::string& line : engine->report()) sdspEngineBuildSummary_ += "; " + line;
    sdspEngine_ = std::move(engine);
    pushTransientStateToEngine();
    sdspAramUsage_ = SdspAramUsage{};
    sdspSoundingMask_.store(0, std::memory_order_relaxed);
    for (std::size_t slot = 0; slot < sdspVoiceLevels_.size(); ++slot) {
      sdspVoiceLevels_[slot].store(0, std::memory_order_relaxed);
      sdspVoiceTracks_[slot].store(0xFF, std::memory_order_relaxed);
    }
    sdspDropped_.store(0, std::memory_order_relaxed);
    sdspScratchLeft_.assign(8192, 0.0f);
    sdspScratchRight_.assign(8192, 0.0f);
    sdspScratchInterleaved_.assign(8192 * 2, 0);
    sdspFrames_.store(0, std::memory_order_relaxed);
    if (startFrame > 0) sdspSeekToFrame(startFrame);
    return;
  }
  if (!hasSdspMaterial()) {
    sdspEngineRefusal_ = "the session carries no SPC material (no ARAM/DIR snapshot to sound)";
    return;
  }
  // THE ONE SESSION BUILD (docs/189 P3c-3; 2026-11-15 "the preview and sequencer must be exactly the same"): the plan
  // (already built above by `buildSessionPlan`), the snapshot material read through the shared DIR join, and the engine
  // configured from the material's own PMON/NON/FLG/MVOL are ONE function - `play::buildSdspSession`. The Song List
  // preview calls the same function with the same request shape, so a preview cannot assemble a different engine.
  akseq::play::SdspSessionRequest sessionRequest;
  sessionRequest.plan = planRequest;
  sessionRequest.targetDriverId = playbackTargetDriverId_;
  sessionRequest.material.aram = sdspAram_;
  sessionRequest.material.directoryPage = sdspDirectoryPage_;
  sessionRequest.material.dspRegisters = sdspDspRegisters_;
  sessionRequest.sampleRate = audioRate_ > 0.0 ? audioRate_ : 44100.0;
  akseq::play::SdspSessionBuild built = akseq::play::buildSdspSession(sessionRequest);
  if (!built.renderer) {
    sdspEngineRefusal_ = built.refusal;
    return;
  }
  sdspEngineBuildSummary_ = built.summary;
  sdspEngine_ = std::move(built.renderer);
  pushTransientStateToEngine();
  // WHAT THE ENGINE TOOK FROM THE SNAPSHOT (docs/189 P3c-3 part 3): the resolved DIR rows' BRR bytes plus the echo
  // delay line the plan's own echo state needs (EDL x 16 ms units x 2048 bytes). The ARAM pane prints these when
  // this engine is the running unit, instead of the PS1 SPU's 512 KiB.
  sdspAramUsage_ = SdspAramUsage{};
  sdspAramUsage_.brrBytes = built.brrBytes;
  sdspAramUsage_.dirSamples = built.dirSamples;
  sdspAramUsage_.echoBytes = built.echoBytes;
  sdspSoundingMask_.store(0, std::memory_order_relaxed);
  for (std::size_t slot = 0; slot < sdspVoiceLevels_.size(); ++slot) {
    sdspVoiceLevels_[slot].store(0, std::memory_order_relaxed);
    sdspVoiceTracks_[slot].store(0xFF, std::memory_order_relaxed);
  }
  sdspDropped_.store(0, std::memory_order_relaxed);
  // THE CALLBACK'S SCRATCH, allocated HERE and never in the device callback. 8192 frames is far above any
  // shipped device period; a bigger buffer makes renderSdspBlock fall through to the Player for that buffer.
  sdspScratchLeft_.assign(8192, 0.0f);
  sdspScratchRight_.assign(8192, 0.0f);
  sdspScratchInterleaved_.assign(8192 * 2, 0);
  sdspFrames_.store(0, std::memory_order_relaxed);
  // A RELOAD THAT CONTINUES A PLAYING SONG keeps the engine where the outgoing one was, by pre-rolling the plan
  // (the same cost a seek pays); a fresh load starts at zero.
  if (startFrame > 0) sdspSeekToFrame(startFrame);
}

void Playback::sdspSeekToFrame(std::uint64_t frame) {
  if (sdspEngine_ == nullptr) return;
  // THE ENGINE PRIMES ITSELF: it replays the plan's state at span granularity and renders only a short settle
  // tail, instead of this caller rendering the whole pre-roll one chunk at a time.
  sdspEngine_->seekToFrame(frame);
  sdspEngineFrames_ = frame;
  sdspFrames_.store(static_cast<std::int64_t>(frame), std::memory_order_relaxed);
}

void Playback::beginSdspTail(bool rewind) {
  // THE RING-OUT TAIL (docs/189 P3c-3 part 4): key off every sounding voice and let each release through its own
  // envelope while the callback keeps rendering. The window is the same short one for pause and stop and the
  // render path fades its output to silence across it — the measured Lufia stop (1207 ms) and the user's pause
  // ("a bit of a delay when a user clicks pause") both came from letting the PATCH's release set the response
  // time. The gate measures the boundary from both verbs.
  if (sdspEngine_ == nullptr) return;
  tailHeldTick_ = heldTick_;
  sdspEngine_->releaseAll();
  const double rate = audioRate_ > 0.0 ? audioRate_ : 44100.0;
  const auto fadeFrames = static_cast<std::int64_t>(kTailSeconds * rate);
  sdspTailFramesLeft_.store(fadeFrames, std::memory_order_relaxed);
  tailFadeFrames_.store(fadeFrames, std::memory_order_relaxed);
  sdspTailRewind_.store(rewind, std::memory_order_relaxed);
  sdspTailRewindTick_.store(rewind ? 0 : -1, std::memory_order_relaxed);
  sdspTailActive_.store(true, std::memory_order_relaxed);
}

std::uint64_t Playback::sdspFrameAtTick(std::int32_t tick) const {
  return sdspEngine_ == nullptr ? 0 : sdspEngine_->frameAtTick(tick);
}

std::uint64_t Playback::playerFrameAtTickForCheck(std::int32_t tick) const {
  return player_ == nullptr ? 0 : player_->frameAtTick(tick);
}

bool Playback::renderSdspBlock(std::int16_t* interleaved, std::size_t frames, bool allowLoop,
                               std::int64_t fadeRemaining, std::int64_t fadeTotal) {
  if (sdspEngine_ == nullptr || interleaved == nullptr || frames == 0) return false;
  if (frames > sdspScratchLeft_.size()) return false;  // NAMED fall-through: bigger than the callback scratch
  const std::int32_t seekTick = sdspSeekTick_.exchange(-1, std::memory_order_relaxed);
  if (seekTick >= 0) {
    sdspFinished_.store(false, std::memory_order_relaxed);
    sdspSeekToFrame(sdspFrameAtTick(seekTick));
  }
  // THE LOOP BRACKETS, APPLIED BY THE ENGINE PATH (docs/189 P3c-3 part 3): when looping is requested and
  // followSongLoops permits, the engine wraps at the marked loop end back to the marked start (or the whole
  // song's length when there is no marked range).
  if (sdspEngine_ != nullptr) {
    const bool followLoop = sdspFollowSongLoops_.load(std::memory_order_relaxed);
    const bool loopReq = sdspLoopRequested_.load(std::memory_order_relaxed);
    const bool marked = sdspLoopEndTick_ > sdspLoopStartTick_;
    const std::int32_t startTick = marked ? sdspLoopStartTick_ : 0;
    const std::int32_t endTick = marked ? sdspLoopEndTick_ : sdspEngine_->lengthTicks();
    const bool shouldWrap = allowLoop && loopReq && (!marked || followLoop) && endTick > startTick;
    if (shouldWrap) {
      const std::uint64_t endFrame = sdspFrameAtTick(endTick);
      if (endFrame > 0 && sdspEngineFrames_ >= endFrame) {
        sdspSeekToFrame(sdspFrameAtTick(startTick));
      }
    } else if (allowLoop && !shouldWrap) {
      const std::int32_t songEndTick = sdspEngine_->lengthTicks();
      const std::uint64_t endFrame = sdspFrameAtTick(songEndTick);
      if (songEndTick > 0 && endFrame > 0 && sdspEngineFrames_ >= endFrame) {
        // ONE-SHOT SOUND EFFECT (docs/213): key every voice off at the plan's end. A looped BRR sample never
        // releases itself, so before this the effect sustained for ever and the transport stayed playing at
        // the end tick (measured on Lufia 1 effect 0: tick 14/14 at 1.2 s and 3.2 s).
        if (sdspOneShot_.load(std::memory_order_relaxed) && !sdspOneShotReleased_.exchange(true)) {
          sdspEngine_->releaseAll();
        }
        if (sdspEngine_->soundingVoiceCount() == 0) {
          sdspFinished_.store(true, std::memory_order_relaxed);
        }
      }
    }
  }
  std::fill(sdspScratchLeft_.begin(), sdspScratchLeft_.begin() + static_cast<std::ptrdiff_t>(frames), 0.0f);
  std::fill(sdspScratchRight_.begin(), sdspScratchRight_.begin() + static_cast<std::ptrdiff_t>(frames), 0.0f);
  // THE CLICK IS PLACED FROM THE ENGINE'S OWN CURSOR, so the metronome and the music agree.
  scheduleMetronome(sdspEngineFrames_, frames);
  sdspEngine_->render(sdspScratchLeft_.data(), sdspScratchRight_.data(), frames);
  const auto toPcm = [](float value) {
    const double scaled = std::clamp(static_cast<double>(value), -1.0, 1.0) * 32767.0;
    return static_cast<std::int16_t>(std::lround(scaled));
  };
  for (std::size_t i = 0; i < frames; ++i) {
    interleaved[i * 2] = toPcm(sdspScratchLeft_[i]);
    interleaved[i * 2 + 1] = toPcm(sdspScratchRight_[i]);
  }
  sdspEngineFrames_ += static_cast<std::uint64_t>(frames);
  sdspFrames_.store(static_cast<std::int64_t>(sdspEngineFrames_), std::memory_order_relaxed);
  // PUBLISH THE VU STATE (UI thread reads these atomics; the engine's own voices never race the strip).
  {
    const std::size_t vvCap = static_cast<std::size_t>(sdspVirtualVoiceCapacity_.load(std::memory_order_relaxed));
    if (vvCap > 64) {
      // IT 256-virtual-voice path: aggregate active virtual voices by tracker channel (0..63) so the
      // 64-channel VU strip displays the peak envelope per pattern channel while tracking total active VVs.
      std::uint64_t mask = 0;
      std::array<std::uint16_t, 64> peakByChannel{};
      std::uint16_t activeVirtual = 0;
      for (std::size_t slot = 0; slot < vvCap; ++slot) {
        const akseq::play::SdspVoiceView view = sdspEngine_->voiceView(slot);
        if (!view.active) continue;
        ++activeVirtual;
        if (view.track < 0 || view.track >= 64) continue;
        const std::size_t ch = static_cast<std::size_t>(view.track);
        const auto level = static_cast<std::uint16_t>(std::clamp(view.envelope, 0.0, 1.0) * 32767.0);
        mask |= (std::uint64_t{1} << ch);
        if (level > peakByChannel[ch]) peakByChannel[ch] = level;
      }
      for (std::size_t ch = 0; ch < 64; ++ch) {
        sdspVoiceLevels_[ch].store(peakByChannel[ch], std::memory_order_relaxed);
        sdspVoiceTracks_[ch].store(
            (mask & (std::uint64_t{1} << ch)) != 0 ? static_cast<std::uint8_t>(ch) : 0xFF,
            std::memory_order_relaxed);
      }
      sdspSoundingMask_.store(mask, std::memory_order_relaxed);
      sdspActiveVirtualVoices_.store(activeVirtual, std::memory_order_relaxed);
    } else {
      std::uint64_t mask = 0;
      std::uint16_t activeCount = 0;
      for (std::size_t slot = 0; slot < sdspVoiceLevels_.size(); ++slot) {
        const akseq::play::SdspVoiceView view = sdspEngine_->voiceView(slot);
        if (view.active) {
          ++activeCount;
          mask |= (std::uint64_t{1} << slot);
          sdspVoiceLevels_[slot].store(
              static_cast<std::uint16_t>(std::clamp(view.envelope, 0.0, 1.0) * 32767.0),
              std::memory_order_relaxed);
          sdspVoiceTracks_[slot].store(
              static_cast<std::uint8_t>(view.track >= 0 && view.track < 255 ? view.track : 0xFF),
              std::memory_order_relaxed);
        } else {
          sdspVoiceLevels_[slot].store(0, std::memory_order_relaxed);
          sdspVoiceTracks_[slot].store(0xFF, std::memory_order_relaxed);
        }
      }
      sdspSoundingMask_.store(mask, std::memory_order_relaxed);
      sdspActiveVirtualVoices_.store(activeCount, std::memory_order_relaxed);
    }
    sdspDropped_.store(static_cast<std::uint32_t>(sdspEngine_->status().notesStolen +
                                                  sdspEngine_->status().missingSamples),
                       std::memory_order_relaxed);
  }
  // THE TAIL FADE GOES UNDER THE METRONOME/AUDITION, like the Player path: those are not the paused song.
  if (fadeRemaining > 0 && fadeTotal > 0) applyTailFade(interleaved, frames, fadeRemaining, fadeTotal);
  mixMetronome(interleaved, frames);
  mixAudition(interleaved, frames);
  return true;
}

bool Playback::renderSdspBlockForCheck(std::int16_t* interleaved, std::size_t frames) {
  if (!sdspRendererActive_.load(std::memory_order_relaxed)) return false;
  return renderSdspBlock(interleaved, frames, /*allowLoop=*/true);
}

void Playback::resetSdspEngineForCheck() {
  if (sdspEngine_ == nullptr) return;
  sdspEngine_->reset();
  sdspEngineFrames_ = 0;
  sdspFrames_.store(0, std::memory_order_relaxed);
}

std::size_t Playback::dropoutRepairsForCheck() const {
  const auto* mixer = dynamic_cast<const akseq::play::SoftwareMixerRenderer*>(sdspEngine_.get());
  return mixer != nullptr ? mixer->dropoutRepairsForCheck() : 0;
}

bool Playback::renderSdspForCheck(std::int16_t* interleaved, std::size_t frames) {  if (sdspEngine_ == nullptr || interleaved == nullptr || frames == 0) return false;
  std::vector<float> left(frames, 0.0f);
  std::vector<float> right(frames, 0.0f);
  sdspEngine_->render(left.data(), right.data(), frames);
  sdspEngineFrames_ += static_cast<std::uint64_t>(frames);
  sdspFrames_.store(static_cast<std::int64_t>(sdspEngineFrames_), std::memory_order_relaxed);
  const auto toPcm = [](float value) {
    const double scaled = std::clamp(static_cast<double>(value), -1.0, 1.0) * 32767.0;
    return static_cast<std::int16_t>(std::lround(scaled));
  };
  for (std::size_t i = 0; i < frames; ++i) {
    interleaved[i * 2] = toPcm(left[i]);
    interleaved[i * 2 + 1] = toPcm(right[i]);
  }
  return true;
}

void Playback::setLooping(bool on) {
  // Pushed, never rebuilt: a loop toggle that restarted the song would be indistinguishable from a
  // stop.
  sdspLoopRequested_.store(on, std::memory_order_relaxed);  // the engine path applies the brackets itself
  if (player_ != nullptr) player_->setLooping(on);
  // THE SANDBOX PREVIEW'S PLAYER IS A SECOND PLAYER (docs/213): `playSandbox` keeps it in `sandboxPlayer_`,
  // not `player_`, so this switch never reached a preview that fell back to the Player path. The user's
  // "still looping when I preview ... in the song list modal" is this and the modal-row kind above.
  {
    std::lock_guard<std::mutex> lock(sandboxMutex_);
    if (sandboxPlayer_ != nullptr) sandboxPlayer_->setLooping(on);
  }
}

void Playback::setSoundEffectOneShot(bool on) {
  // Pushed to the live render paths, like the loop switches: no rebuild, no restart.
  sdspOneShot_.store(on, std::memory_order_relaxed);
  sdspOneShotReleased_.store(false, std::memory_order_relaxed);
  sandboxOneShotReleased_.store(false, std::memory_order_relaxed);
}

void Playback::setFollowSongLoops(bool on) {
  // THE MARKERS TAB'S POLICY (docs/175 WP-H), pushed to the live player exactly like `setLooping`: the
  // range is recomputed inside the Player (`loopEnabled_ = loopRequested_ && followSongLoops_ && hasLoop()`),
  // so turning it on/off changes whether the song wraps WITHOUT rebuilding or restarting the song.
  followSongLoopsRequested_ = on;
  sdspFollowSongLoops_.store(on, std::memory_order_relaxed);
  if (player_ != nullptr) player_->setFollowSongLoops(on);
  {
    std::lock_guard<std::mutex> lock(sandboxMutex_);
    if (sandboxPlayer_ != nullptr) sandboxPlayer_->setFollowSongLoops(on);
  }
}

bool Playback::followSongLoops() const {
  if (sdspRendererActive_.load(std::memory_order_relaxed)) {
    return sdspFollowSongLoops_.load(std::memory_order_relaxed);
  }
  if (player_ != nullptr) return player_->followSongLoops();
  return followSongLoopsRequested_.value_or(true);
}

void Playback::setPwmPulseSettings(double dutyMin, double dutyMax, double lfoHz, double updateHz) {
  if (player_ != nullptr) player_->setPwmPulseSettings(dutyMin, dutyMax, lfoHz, updateHz);
  if (bank_ != nullptr && bank_->pwmPulse.has_value()) {
    // Keep the bank in step for project saving and reloads
    auto mutableBank = std::make_shared<akseq::play::AkaoBank>(*bank_);
    mutableBank->pwmPulse->dutyMin = dutyMin;
    mutableBank->pwmPulse->dutyMax = dutyMax;
    mutableBank->pwmPulse->lfoHz = lfoHz;
    mutableBank->pwmPulse->updateHz = updateHz;
    bank_ = std::move(mutableBank);
    bankOverridden_ = true;
  }
}

bool Playback::hasPwmPulse() const {
  if (player_ != nullptr && player_->pwmPulse().has_value()) return true;
  return bank_ != nullptr && bank_->pwmPulse.has_value();
}

std::optional<akseq::play::AkaoBank::PwmPulse> Playback::pwmPulse() const {
  if (player_ != nullptr && player_->pwmPulse().has_value()) return player_->pwmPulse();
  if (bank_ != nullptr && bank_->pwmPulse.has_value()) return bank_->pwmPulse;
  return std::nullopt;
}

bool Playback::hasLoop() const {
  if (sdspRendererActive_.load(std::memory_order_relaxed) && sdspLoopEndTick_ > sdspLoopStartTick_) {
    return true;
  }
  return player_ != nullptr && player_->hasLoop();
}

bool Playback::canLoop() const {
  if (sdspRendererActive_.load(std::memory_order_relaxed) && sdspEngine_ != nullptr) {
    return sdspEngine_->lengthTicks() > 0 || sdspLoopEndTick_ > sdspLoopStartTick_;
  }
  return player_ != nullptr && player_->totalFrames() > 0;
}

bool Playback::looping() const {
  if (sdspRendererActive_.load(std::memory_order_relaxed)) {
    const bool marked = sdspLoopEndTick_ > sdspLoopStartTick_;
    const bool hasRange = marked || (sdspEngine_ != nullptr && sdspEngine_->lengthTicks() > 0);
    return sdspLoopRequested_.load(std::memory_order_relaxed) && (!marked || sdspFollowSongLoops_.load(std::memory_order_relaxed)) &&
           hasRange;
  }
  if (player_ == nullptr) return false;
  if (player_->hasLoop()) return player_->looping();
  return sdspLoopRequested_.load(std::memory_order_relaxed) && player_->totalFrames() > 0;
}

void Playback::setMutedMask(std::uint64_t mask) {
  mutedMask_ = mask;
  if (player_ != nullptr) player_->setMutedTracks(mask);
  // THE NATIVE ENGINE PATH HAS ITS OWN VOICES. Solo/mute used to be a Player-only setting, so with GC DSP (or any
  // native renderer) the S/M buttons changed nothing. Push the same effective mask to the renderer, if one exists.
  if (sdspEngine_ != nullptr) sdspEngine_->setMutedTracks(mask);
}

void Playback::pushTransientStateToEngine() {
  // THE STATE A FRESHLY BUILT ENGINE STARTS WITH (2026-11-15): the mixer's mute/solo mask and the transport's
  // reverb bypass/solo. Without the reverb half, an engine built while the button was held (a reverb reload,
  // a target change, an edit) sounded the echo whatever the button said — the same defect the live forwards
  // in `setReverbBypassed`/`setReverbSoloed` fix for a running engine.
  if (sdspEngine_ == nullptr) return;
  sdspEngine_->setMutedTracks(mutedMask_);
  for (int track = 0; track < 64; ++track) {
    sdspEngine_->setTrackGain(track, mixerGain_[static_cast<std::size_t>(track)]);
    sdspEngine_->setTrackPan(track, mixerPan_[static_cast<std::size_t>(track)]);
  }
  sdspEngine_->setReverbBypassed(reverbBypassed_);
  sdspEngine_->setReverbSoloed(reverbSoloed_);
}

void Playback::setTrackGain(int track, int gain) {
  if (track >= 0 && track < 64) mixerGain_[static_cast<std::size_t>(track)] = gain;
  if (player_ != nullptr) player_->setTrackGain(track, gain);
  if (sdspEngine_ != nullptr) sdspEngine_->setTrackGain(track, gain);
  std::lock_guard<std::mutex> lock(sandboxMutex_);
  if (sandboxRenderer_ != nullptr) sandboxRenderer_->setTrackGain(track, gain);
}

void Playback::setTrackPan(int track, int pan) {
  if (track >= 0 && track < 64) mixerPan_[static_cast<std::size_t>(track)] = pan;
  if (player_ != nullptr) player_->setTrackPan(track, pan);
  if (sdspEngine_ != nullptr) sdspEngine_->setTrackPan(track, pan);
  std::lock_guard<std::mutex> lock(sandboxMutex_);
  if (sandboxRenderer_ != nullptr) sandboxRenderer_->setTrackPan(track, pan);
}

void Playback::setReverbBypassed(bool bypassed) {
  reverbBypassed_ = bypassed;
  if (player_ != nullptr) player_->setReverbBypassed(bypassed);
  // THE NATIVE ENGINE PATH HAS ITS OWN REVERB STAGE (2026-11-15: the buttons used to move state on a Player
  // that no longer renders — the S-DSP echo / GC AUX / SPU2 / N64 aux kept sounding whatever the button said).
  // The session renderer gets the same law the Player gets, and so does a sounding preview's sandbox renderer
  // (the preview must answer the buttons exactly like the loaded song does).
  if (sdspEngine_ != nullptr) sdspEngine_->setReverbBypassed(bypassed);
  {
    std::lock_guard<std::mutex> lock(sandboxMutex_);
    if (sandboxRenderer_ != nullptr) sandboxRenderer_->setReverbBypassed(bypassed);
  }
}

void Playback::setReverbSoloed(bool soloed) {
  reverbSoloed_ = soloed;
  if (player_ != nullptr) player_->setReverbSoloed(soloed);
  if (sdspEngine_ != nullptr) sdspEngine_->setReverbSoloed(soloed);
  {
    std::lock_guard<std::mutex> lock(sandboxMutex_);
    if (sandboxRenderer_ != nullptr) sandboxRenderer_->setReverbSoloed(soloed);
  }
}

void Playback::setReverbWet(int percent) { reverbWet_ = percent; }


void applySourcePitchPolicy(akseq::play::PlayerOptions& options, const std::string& targetDriverId,
                            const std::string& sourceDriverId) {
  // =============================================================================
  // THE SOUNDING HARDWARE, NOT THE AKAO VERSION FAMILY (2026-10-25, the vibrato audit)
  // =============================================================================
  //
  // These options describe the CHIP a song was written for. The predicate used to be
  // `akaoVersionFamily(driver->akaoVersion) == Snes`, which asks a DIFFERENT question: "is this one of
  // AKAO's SNES generations?". The N-SPC family (actraiser/actraiser2/smw/smas) runs on the very same
  // S-DSP as ff4/ff5/ff6/ct but was never an AKAO driver, so its version is
  // `AkaoVersion::NinSpcSpc700` and the family answers `None`. The result was an N-SPC session rendered
  // with the PlayStation rules: `ExtendSamples` instead of the S-DSP's 14-bit wrapping register, no
  // S-DSP PMON law, and the PS1 reverb instead of the snapshot's own S-DSP echo -- even though the
  // bridge had already carried that echo onto the sequence. That is the "PlayStation LFO/pitch rules
  // for an S-DSP song" defect the user's vibrato report sits on top of.
  //
 // The Suzuki SPC700 engines (sd3/smrpg, `AkaoVersion::SuzukiSnes`; sd2 is an AkaoVersion::SnesV3
 // row) are the same physical chip and JOINED below on 2026-11-07, when their round measured the
 // three facts this switch asks about (echo registers, 14-bit pitch register, PMON) in the drivers'
 // own code (docs/134 follow-up).
  const auto isSdspHardware = [](const std::string& id) {
    const akseq::config::MusicSystemDriver* driver = akseq::config::driverById(id);
    if (driver == nullptr) return false;
    switch (driver->akaoVersion) {
      case akseq::config::AkaoVersion::SnesV1:
      case akseq::config::AkaoVersion::SnesV2:
      case akseq::config::AkaoVersion::SnesV3:
      case akseq::config::AkaoVersion::SnesV4:
      case akseq::config::AkaoVersion::NinSpcSpc700:
      case akseq::config::AkaoVersion::SuzukiSnes:
      case akseq::config::AkaoVersion::LufiaSnes:
      case akseq::config::AkaoVersion::SnesMod:
        // THE SUZUKI ENGINES JOINED 2026-11-07, the round that measured their laws (docs/134
        // follow-up): the drivers' own SPC700 code shows the same physical S-DSP everywhere —
        // the $FC handler writes EDL/ESA/EFB/EVOL directly and $FA/$FB write EON, so the
        // captured DSP registers ARE the song's echo; the pitch handler writes the 14-bit
        // register from the $1802 semitone table; the $CB/$CC handlers write the PMON register.
        // An sd3/smrpg target now plays the snapshot's echo (the user's "I am hearing Reverb.
        // I should be hearing echo") instead of the PS1 network the bridge's reverb header
        // stood up, and a Suzuki source gets the wrapping pitch register and the S-DSP PMON law.
        return true;
      default:
        // PS1/PS2/NDS/IT rows.
        return false;
    }
  };
  // THE DRIVER-LAW SWITCH is a different question and keeps its old answer: `snesAdditivePitchSlide`
  // says the SOURCE DRIVER's own slide arithmetic is additive in the pitch register (Chrono Trigger's
  // measured `$C8` law), which is a fact about a driver, not about a chip. The N-SPC family's `$F9` is
  // a target-note slide and nothing measures it as additive, so an N-SPC source keeps `false` here.
  const auto isSnesAkaoFamily = [](const std::string& id) {
    const akseq::config::MusicSystemDriver* driver = akseq::config::driverById(id);
    return driver != nullptr &&
           akseq::config::akaoVersionFamily(driver->akaoVersion) ==
               akseq::config::AkaoVersionFamily::Snes;
  };
  // AN S-DSP SONG WAS WRITTEN FOR THE 14-BIT PITCH REGISTER: it wraps on hardware, so clamping the base at
  // 4x unity leaves a modulated high note able to swing only one way. The target also decides for a
  // converted song (an S-DSP target wraps). Square PSX drivers (FF7/FF8/FF9/CC/PE/FFT/XG) mask VxPitch with
  // `andi ..., 0x3FFF` (modulo 0x4000) before storing it to the SPU, so those sources use `WrapPsx`; other
  // non-SNES paths keep `ExtendSamples`.
  const auto isPsxWrapDriver = [](const std::string& id) {
    const akseq::config::MusicSystemDriver* driver = akseq::config::driverById(id);
    return driver != nullptr && akseq::config::wrapsPsxPitchRegister(driver->akaoVersion);
  };
  if (isSdspHardware(targetDriverId) || isSdspHardware(sourceDriverId)) {
    options.pitchRange = akseq::play::PitchRange::WrapSnes;
  } else if (isPsxWrapDriver(sourceDriverId)) {
    options.pitchRange = akseq::play::PitchRange::WrapPsx;
  } else {
    options.pitchRange = akseq::play::PitchRange::ExtendSamples;
  }
  // AND THE S-DSP'S OWN PMON LAW FOR AN S-DSP SOURCE. The PSX chip law clips the modulated step at 4x unity;
  // the S-DSP does not (Mesen's DspVoice.cpp Step3c: `Pitch += ((OutX[x-1] >> 5) * Pitch) >> 10`, then the
  // interpolation position saturates at 0x7FFF). The register it multiplies is proportional to the voice's
  // pitch - i.e. to the sample rate - which is the rate-relative depth the user remembers. This is the ONE
  // tuning shared by every S-DSP driver, exactly as the user asked, so it follows the SOURCE family.
  options.snesPitchModulation = isSdspHardware(sourceDriverId);
  // AND THE S-DSP DRIVER'S ADDITIVE PITCH-SLIDE LAW. A `$C8` slide from an S-DSP driver is additive in the
  // 14-bit pitch register (measured from four CT sites, docs/135 section 2: countdown L+1, target
  // P0*2^(S/12), constant register step), while the model's `0xA4` is a linear-in-sixteenths ramp. An
  // S-DSP-authored song's slides were produced by the additive law, so the same SOURCE-family rule decides
  // it; a PSX song keeps the historical ramp byte-identically.
  options.snesAdditivePitchSlide = isSnesAkaoFamily(sourceDriverId);
  // AND THE FF5-CLASS DRIVER'S VIBRATO DEPTH RAMP (docs/175 WP-D, measured 2026-11-11 on the
  // spcplay oracle): only the V3 driver (ff5/sd2) is measured to bring its vibrato depth in over
  // ~2x(rate+1) raw ticks after the delay. V1/V4/N-SPC keep the instant depth until their own
  // drivers are measured the same way.
  {
    const akseq::config::MusicSystemDriver* sourceDriver = akseq::config::driverById(sourceDriverId);
    options.ff5VibratoDepthRamp = sourceDriver != nullptr &&
                                  sourceDriver->akaoVersion == akseq::config::AkaoVersion::SnesV3;
  }
  // AND WHETHER THE MODEL'S S-DSP ECHO IS THE EFFECT FOR THIS SESSION. The echo is the TARGET's
  // effect vocabulary: a SNES target (ff4/ff5/ff6/ct/sd2, and now the N-SPC writers actraiser/
  // actraiser2/smw/smas, whose bridge carries the snapshot's own echo) plays the snapshot's echo; a
  // PlayStation target plays the PS1 reverb. Without this line an FF5/SD2 import switched to ff7 kept the
  // S-DSP echo and the player disabled the PS1 reverb — the user's "echos in FF7 driver mode".
  options.snesEchoFromModel = isSdspHardware(targetDriverId);
  // AND WHETHER THERE IS REVERB HARDWARE TO ROUTE INTO AT ALL (the user's 2026-11-06 item 1: "remove
  // reverb playback for output drivers that doesn't support it"). The `it` module and the NDS rows have
  // no reverb unit, so a song played under them stays dry whatever the model carries — the reverb cues
  // go inert in the Player (player.cpp's CueKind::Reverb gate), which also covers models carrying the
  // 0xC2 sends the ReverbDialog injected for dry imports.
  options.reverbSupported = akseq::driver::driverSupportsReverb(targetDriverId);
  // AND WHETHER PLAYBACK FOLLOWS THE IMPORTED SONG'S OWN SONG-LEVEL LOOP (docs/175 WP-H). The user's
  // requirement: the sequencer must SHOW every loop point but IGNORE them for playback by default -- play
  // straight through the entire song -- with the Markers tab's checkbox simulating the game's own loop
  // management. OFF for an AKAO SNES source (ff4/ff5/ff6/ct/sd2: their decoders carry the game's own
  // `$F6`/`$F4` back-edge as `Track::loops`, including CT 102's ending continuation); TRUE otherwise, which
  // is every existing caller's behaviour and keeps a native FF7/PSX sequence looping as the transport asks.
  options.followSongLoops = !isSnesAkaoFamily(sourceDriverId);
}

}  // namespace akseq::ui
