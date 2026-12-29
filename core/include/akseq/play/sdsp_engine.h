// Akao Sequencer — the first native S-DSP renderer slice (docs/189 P3a).
//
// WHAT THIS IS. An ENGINE that sounds a `play::HubSchedule` with the Super Famicom S-DSP's own shape: eight
// voices, BRR samples read from their source bytes, a 32 kHz sample domain resampled to the host rate, and a
// per-voice envelope. It does NOT go through the PlayStation SPU core — the point of docs/188's M1/M2 and
// docs/189 D189-2: the target engine owns its voice pool and sample format.
//
// WHY THE CALLER SUPPLIES THE BRR BYTES. Measured 2026-11-13 (docs/189 §189.7): the hub's SNES rows label their
// samples `encoding = "brr"`, but `play::AkaoBank` carries the TRANSCODED PSX ADPCM the bridge plays — the source
// BRR is not retained. An honest engine therefore takes the source bytes explicitly: a `.spc` ARAM record stream
// for an SPC session, the extracted `SnesBrrSample` records for a ROM. Decoding the PSX bank back to BRR would be
// a second conversion, exactly what the user objected to.
//
// WHAT THIS SLICE IMPLEMENTS (the next increments named rather than faked):
//   * eight voices, note-on/note-off scheduling from the plan's tick grid and tempo map;
//   * BRR decoding through the validated `play::decodeBrr`, with the caller's loop block wrapping the position;
//   * pitch as the S-DSP's rate: `sourceRate/hostRate * 2^((note - rootKey)/12)`;
//   * a SECONDS-BASED ADSR envelope from the hub's own ADSR lane (the hub's unit), NOT the S-DSP's rate tables —
//     the chip-rate envelope is the next increment; a track with no ADSR lane gets a documented default;
//   * linear interpolation between decoded samples (the DSP's 4-point Gaussian table is the next increment);
//   * the eight-voice cap: a note with no free voice is COUNTED as dropped (the hardware steals by envelope
//     priority; the steal policy is the next increment).
//   * NOT here yet: echo send (`chip::snes::SnesEcho` wiring), noise, pitch modulation, the per-voice volume
//     registers, pan (a note plays centred; the hub's pan lane is not consumed yet), and the DIR/ARAM reader
//     (the caller's record set is the seam).
//
// The engine is deterministic: same schedule + same sample set -> identical PCM, twice (pinned by its test).

#ifndef AKSEQ_PLAY_SDSP_ENGINE_H
#define AKSEQ_PLAY_SDSP_ENGINE_H

#include "akseq/chip/snes_echo.h"
#include "akseq/chip/snes_dsp_noise.h"
#include "akseq/hub/hub_score.h"
#include "akseq/play/hub_schedule.h"
#include "akseq/play/resonant_filter.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace akseq::play {

// ONE VOICE'S PUBLISHED STATE, for the VU strip (docs/189 P3c-3 part 3): the render thread reads it after each
// block and the UI reads the copy Playback publishes atomically, so the display cannot race the audio.
struct SdspVoiceView {
  bool active = false;
  double envelope = 0.0;  // 0..1, the S-DSP level E / 2047
  int track = -1;         // the plan track the voice is sounding (-1 = none)
  // THE VIBRATO OFFSET THE TRACK LANE APPLIED ON THE LAST RENDERED FRAME, in cents (docs/245):
  // additive diagnostic for the pitch-LFO lane, so a check can measure the swing without guessing from PCM.
  double vibratoCents = 0.0;
  // THE INSTRUMENT'S OWN VIBRATO OSCILLATOR OFFSET on the last rendered frame, in cents (docs/246 §246.2).
  double instrumentVibratoCents = 0.0;
};

// ONE BRR SAMPLE THE ENGINE CAN SOUND, in the caller's numbering: `samples[i]` answers the hub's
// "psx:smp:i" identity (the projections' sample namespace).
struct SdspSampleSource {
  std::span<const std::uint8_t> brr{};  // 9-byte BRR blocks, the end-flagged block last
  std::size_t loopBlock = 0;            // the DIR loop address, in blocks from brr[0] (ignored when !looped)
  bool looped = false;
  // THE SAMPLE'S OWN ARAM SPAN, when it came from the snapshot's DIR table. Two rows can name the same
  // sample (stereo pairs, shared rows); the 64 KiB budget is the UNION of these spans, not the sum of
  // row lengths (the old sum read 143% on Weather Wizard while the engine was inside 64 KiB).
  std::uint32_t aramStart = 0;
  std::uint32_t aramEnd = 0;
  // ALTERNATE MATERIAL FOR A SOFTWARE MIXER (docs/189 P5): already-decoded PCM frames. When `pcm` is non-empty the
  // engine sounds these frames and ignores `brr`; `loopStartSamples`/`loopEndSamples` are sample-domain positions
  // (the caller converts its own byte addresses once). This exists so the seconds-based scheduling/envelope/mix code
  // can serve a target whose samples are not BRR without a second engine, and the caller's format stays the
  // caller's (a PSX-ADPCM bank decoded by the chip's own decoder). `looped` selects whether the loop is used.
  std::span<const std::int16_t> pcm{};
  std::size_t loopStartSamples = 0;
  std::size_t loopEndSamples = 0;
  // THE SOURCE'S OWN PITCH LAW (an Impulse Tracker import). When set, these override the plan's HubSample rate and
  // root key: the frames sound at `sourceRateHz` when the model plays `rootKey`, with `tuneCents` on top. This is
  // what lets the IT mixer sound the module's native c5 speed instead of the PSX bank's rate-folded key.
  double sourceRateHz = 0.0;  // 0 = use the plan's sample rate (the historical behaviour)
  int rootKey = -1;           // -1 = use the plan's root key
  int tuneCents = 0;
  // THE EXACT SOURCE MATERIAL: no encoder grid, no resampling, no fades applied by the caller. The software mixer
  // uses this to skip its click-repair heuristics for rows that are already the module's own waveform.
  bool nativeSource = false;
  // IT'S SUSTAIN LOOP (while the key is held). On key-off the engine switches to the normal loop above, or stops
  // looping and plays the rest of the sample when there is no normal loop (the official driver's
  // `GetLoopInformation` law). `sustainLooped` is ignored when the region is empty.
  bool sustainLooped = false;
  std::size_t sustainStartSamples = 0;
  std::size_t sustainEndSamples = 0;
  std::optional<hub::HubAdsrLane> nativeEnvelope;
};

// READ ONE S-DSP DIR ENTRY OUT OF A SAMPLE-MEMORY IMAGE (docs/189 P3c-2). The S-DSP's DIR register points at a
// page of 256-byte units; each entry is four bytes: start address lo/hi, loop address lo/hi. The sample runs
// from the start address to the block carrying the END flag (9-byte BRR blocks), and the loop address names the
// loop block when the END block's loop flag is set. `aram` is the image (a `.spc` snapshot's 64 KiB ARAM for an
// SPC session, an extracted record image for a ROM). A refusal (`nullopt`) means the entry or its stream leaves
// the image, or no END block exists — the caller reports it by name rather than sounding a truncated sample.
[[nodiscard]] std::optional<SdspSampleSource> sdspSampleFromAram(std::span<const std::uint8_t> aram,
                                                                int directoryPage, int entry) noexcept;

struct SdspEngineConfig {
  unsigned sampleRate = 44100;  // the host's output rate; the S-DSP's own rate is 32000
  int maxVoices = 8;            // the S-DSP's eight; configurable so a check can prove the cap
  std::vector<SdspSampleSource> samples;
  // THE PITCH STEP CEILING. A native source's c5 speed can be far above the host rate (a 117 kHz tracker
  // sample on a 48 kHz device is already 2.4 source frames per output frame), and a high note multiplies it;
  // clamping at the S-DSP-era 64 would play those notes flat instead of decimating. The software mixer raises it.
  double maxPitchStep = 64.0;
  // EXPLICIT HUB SAMPLE IDS (2026-11-14, the GameCube engine): when non-empty, samples[i] answers sampleIds[i]
  // instead of the historical "psx:smp:<i>" ordinal parse. This is how a family whose hub ids are namespaced
  // ("gc:<bank>:<archive>#<wave>") hands the shared scheduler its own material without renaming the hub's ids.
  // Empty = the ordinal rule every existing caller uses, unchanged.
  std::vector<std::string> sampleIds;
  // THE MAIN VOLUME (the engine's MVOL stand-in, applied to the dry voice sum only; the echo return is added
  // after it, as the hardware does). The final output SATURATES at ±1: a real eight-voice plan peaked at 3.79
  // before the output stage existed (docs/189 P3c-3).
  double masterVolume = 0.5;
  bool useStereoMasterVolume = false;
  double masterVolumeLeft = 0.5;
  double masterVolumeRight = 0.5;
  // BSGAME/CT global song gain (DP[$4D] / 255.0), applied only when the plan source driver is "rd" or "ct".
  double songMasterGain = 1.0;
  // THE RELEASE-TIME SCALE, per note: the hub lane's `releaseSeconds` is applied as `releaseSeconds * this`
  // (docs/199). 1.0 is "play the lane's own statement", which is what every existing caller gets; the N64 target
  // sets 0.5 because its release read 2x too long by ear (the user, 2026-11-14: "the release speed might be a bit
  // too long, maybe 2x slower than it should be"). The knob exists on the ENGINE rather than by editing a plan
  // because the lane states the source's seconds and the deviation is the TARGET's law: an exported bank or a
  // PSX playback of the same song must keep the lane's own value, or the export stops matching the source.
  double releaseScale = 1.0;
  // WEIGHT THE AUX SEND BY EACH TRACK'S OWN SEND LEVEL (the JAS reverb register). Off for the S-DSP/N64 paths,
  // whose AUX bus sends every voice; on for the GameCube/Wii engine, where the source states per-track sends
  // (shop04 sends on three of its twelve tracks; kakariko states none and keeps the uniform send).
  bool weightedAuxSend = false;
  // THE AUX SEND IS A CROSSFADE (2026-11-28): the N64 AL's `fxmix` is a wet/dry SPLIT - `n_alSynSetFXMix` sets
  // "the wet fraction", so a channel at full send is FULLY WET and its dry is attenuated. Every other family's aux
  // send is additive (an effect depth), which is why this is a flag and not the default: turning it on for a song
  // whose send is additive would silence its dry mix.
  // whose send is additive would silence its dry mix.
  bool auxSendCrossfade = false;
  // Used only with weightedAuxSend: voices whose source send is zero use this stand-in (0 = dry).
  double auxStandInSend = 0.0;
  // PMON (S-DSP register $2D): bit v (1..7) modulates voice v's pitch by voice v-1's output, using the hardware's
  // documented law (factor = (OUTX SAR 4) + 0x400; step = (step * factor) SAR 10). 0/bit0 are unused by the chip.
  std::uint8_t pitchModulationMask = 0;
  // NON (S-DSP register $3D): bit v = voice v outputs the shared noise generator instead of its BRR sample, and FLG
  // bits 0..4 ($6C) are the ONE noise rate shared by every voice (docs/189 P3c-7).
  std::uint8_t noiseMask = 0;
  int noiseRate = 0;
  // Optional target driver id for cross-driver envelope simulation through the cross-system ADSR matrix.
  // Empty keeps the schedule's source envelope unquantized.
  std::string targetDriver;
  // THE N64 SOURCE-PRIORITY ALLOCATION LAW (2026-12-18, docs/200 §200.17): the source channel's
  // notePriority (default 3 in the OoT driver) is carried by a sounding note and its releasePriority (the
  // OoT `someOtherPriority`, default 1) by a released one. When `sourcePriorityStealing` is on, the pool
  // recycles a released voice first (the hardware's decaying pool), and steals an active voice only when
  // its priority is strictly lower than the incoming note's; with no such voice the new note is dropped.
  // Off by default so every other engine keeps its existing steal rule bit-for-bit.
  bool sourcePriorityStealing = false;
  int defaultNotePriority = 5;
  int defaultReleasePriority = 5;
};

struct SdspEngineStatus {
  std::size_t notesStarted = 0;
  std::size_t notesDropped = 0;  // no free voice: counted, never silently lost
  std::size_t notesEnded = 0;
  std::size_t missingSamples = 0;  // a note whose sample the caller did not supply (counted)
  std::size_t notesStolen = 0;     // no free voice: the lowest-envelope voice was taken (the hardware's rule)
  std::size_t notesKeyClamped = 0;  // key outside every region: the nearest region was used (JAudio's rule)
  // THE ENGINE'S OWN DEFAULT INSTRUMENT: a note that states NO program assignment (scheduleFromHub's "a target
  // engine must use its own default instrument") sounds the caller's sample 0 and is COUNTED here, never
  // dropped and never given another lane's instrument.
  std::size_t notesDefaultInstrument = 0;
  std::size_t activeVoices = 0;
};

class SdspEngine {
 public:
  SdspEngine();
  ~SdspEngine();
  SdspEngine(const SdspEngine&) = delete;
  SdspEngine& operator=(const SdspEngine&) = delete;

  // Copies the plan's scheduling data (the caller's HubSchedule may die); the sample spans stay borrowed for the
  // engine's lifetime, as documented on SdspSampleSource. A named refusal for an unusable plan/config.
  [[nodiscard]] bool configure(const SdspEngineConfig& config, const HubSchedule& schedule,
                               std::string* error = nullptr);

  // Rewind to tick 0 with every voice released. The schedule/sample references stay.
  // A FILTER MOVE (2026-11-28): the source's per-voice resonant low-pass, as a track event. The cutoff is stated
  // EITHER absolutely (`cutoffHz > 0`, Impulse Tracker's Zxx) OR as a KEY-TRACKED offset in semitones from the
  // sounding note - Conker's law, `n_csplayer.c`: `filterPitch = 440 * 2^((cents/100 + CC34 - 64)/12)`, so
  // CC34 = 64 puts the corner on the note. The event applies to every sounding voice of its track AND is
  // remembered, so a note that starts later begins with its channel's current filter state.
  struct FilterEvent {
    std::uint64_t frame = 0;
    int track = -1;
    double cutoffSemitones = 0.0;
    double cutoffHz = 0.0;
    // THE SOURCE'S OWN RESONANCE AMOUNT (Conker's CC33, 0..127). The engine's law is `max(amount,10)/10` for Q
    // and `(26768 - amount*128)/16384` for the coefficient trim, both reproduced from the game's driver source
    // (`n_alFxInitlpfilter_mono`), so the raw amount is what travels - not a normalized stand-in.
    int amount = 0;
    bool enabled = false;
  };
  struct PriorityEvent {
    std::uint64_t frame = 0;
    int track = -1;
    int priority = 5;
    // <0: the release priority follows this event's priority (the pre-existing single-priority form).
    int releasePriority = -1;
  };
  // The track's CURRENT filter state, as last stated by the source (applied to notes that start later).
  struct TrackFilterState {
    bool valid = false;
    bool enabled = false;
    double cutoffSemitones = 0.0;
    double cutoffHz = 0.0;
    int amount = 0;
  };

  void reset() noexcept;
  // PRIME AT AN ABSOLUTE FRAME WITHOUT RENDERING THE WHOLE PREROLL. Replays the plan's state (notes, envelopes,
  // sample cursors, filter and level lanes) up to `targetFrame` by advancing each voice in spans between events,
  // then renders a short settle tail so filters and volume ramps land where a full render would. A jump costs
  // spans rather than one render per frame. Call from the render thread (it mutates the cursors).
  void seekToFrame(std::uint64_t targetFrame) noexcept;
  // A FILTER MOVE, in frame order (2026-11-28). `cutoffSemitones` is the KEY-TRACKED form (Conker: cutoff =
  // note x 2^(semitones/12)); `cutoffHz > 0` states an absolute corner instead (Impulse Tracker). The state is
  // remembered per track, so a note that starts after the event begins with its channel's current filter.
  // Call before the first render()/renderWithSend(); the vector is sorted here, not by the caller.
  void setFilterEvents(std::vector<FilterEvent> events) noexcept {
    filterEvents_ = std::move(events);
    std::stable_sort(filterEvents_.begin(), filterEvents_.end(),
                     [](const FilterEvent& a, const FilterEvent& b) { return a.frame < b.frame; });
    nextFilter_ = 0;
    for (TrackFilterState& state : trackFilters_) state = TrackFilterState{};
  }
  void setPriorityEvents(std::vector<PriorityEvent> events) noexcept {
    priorityEvents_ = std::move(events);
    std::stable_sort(priorityEvents_.begin(), priorityEvents_.end(),
                     [](const PriorityEvent& a, const PriorityEvent& b) { return a.frame < b.frame; });
    nextPriority_ = 0;
    trackPriorities_.fill(config_.defaultNotePriority);
    trackReleasePriorities_.fill(config_.defaultReleasePriority);
  }
  [[nodiscard]] std::size_t filterEventCount() const noexcept { return filterEvents_.size(); }
  // THE FILTER STATE A SEEK LANDS IN, for the seek regression: -1 when the track has never been filtered,
  // otherwise the amount in force (0..127). Reading it after reset() must be -1 and after the pre-roll must be
  // the lane's value again; that is the state the user hears after jumping ahead.
  [[nodiscard]] int filterAmountForTrackForCheck(int track) const noexcept {
    if (track < 0 || static_cast<std::size_t>(track) >= trackFilters_.size()) return -1;
    const TrackFilterState& state = trackFilters_[static_cast<std::size_t>(track)];
    return state.valid ? state.amount : -1;
  }
  // KEY-OFF EVERY SOUNDING VOICE (docs/189 P3c-3 part 4): the renderer's ring-out tail. Each voice releases through
  // its own envelope (the hub's release law), so a pause/stop decays the music instead of cutting it dead.
  void releaseAll() noexcept;
  // MUTE/SOLO: the shell's effective mask. A newly muted track's sounding voices are released and its future
  // note-ons are skipped; unmuting lets the NEXT note start (a held note is not restarted, as on the Player).
  void setMutedTracks(std::uint64_t mask) noexcept {
    mutedTracks_.store(mask, std::memory_order_relaxed);
  }
  // PER-TRACK MIXER OVERRIDES (-1 = the song's own value; 0..127 = mixer override, pan 64 = centre).
  // Atomic so the interface thread can move a fader while the render thread reads it, matching Player.
  void setTrackGain(int track, int gain) noexcept {
    if (track >= 0 && track < 64) {
      trackGainOverride_[static_cast<std::size_t>(track)].store(gain, std::memory_order_relaxed);
    }
  }
  void setTrackPan(int track, int pan) noexcept {
    if (track >= 0 && track < 64) {
      trackPanOverride_[static_cast<std::size_t>(track)].store(pan, std::memory_order_relaxed);
    }
  }
  // THE TRANSPORT'S REVERB BUTTONS (the Player's law is the contract, player.cpp's render chunk): SOLO forces
  // the echo unit on and sounds the wet return only; BYPASS silences the unit (the dry path keeps the song's
  // main volume, the tail freezes); with neither, the unit follows the plan's own enable. Solo wins when both
  // are held. Read once per render call, so a press lands on the next block like it does on the Player.
  void setReverbBypassed(bool bypassed) noexcept {
    reverbBypassed_.store(bypassed, std::memory_order_relaxed);
  }
  void setReverbSoloed(bool soloed) noexcept { reverbSoloed_.store(soloed, std::memory_order_relaxed); }
  [[nodiscard]] std::size_t soundingVoiceCount() const noexcept;
  // THE ECHO RETURN ENERGY the unit has emitted since configure()/reset() (sum of |L|+|R|). Verification access for the
  // preview, whose surfaces must show that the song's S-DSP echo is actually processing audio, not merely configured.
  [[nodiscard]] double echoWetEnergy() const noexcept { return echoWetEnergy_; }

  // Render `frames` stereo frames, ADDING into the buffers (the caller mixes stages). Deterministic.
  void render(float* left, float* right, std::size_t frames) noexcept;
  // Render AND write the voice-sum wet-send bus into `sendLeft`/`sendRight` (post-envelope/pan, PRE main volume — the
  // same tap the S-DSP echo send uses). Added for an engine whose own reverb unit consumes this bus (the N64 AL aux bus,
  // docs/189 189.18): the scheduler/envelope/mix code is shared, and the reverb stays the engine's own. A null send
  // pointer is the ordinary render(). When the send pointers are given, EVERY sounding voice is tapped (the plan carries no
  // per-voice N64 send amount yet; the depth is the reverb unit's own send gain — named, not invented).
  void renderWithSend(float* left, float* right, float* sendLeft, float* sendRight,
                      std::size_t frames) noexcept;

  [[nodiscard]] const SdspEngineStatus& status() const noexcept { return status_; }
  // THE CONFIGURE-TIME RESOLUTION COUNTS (docs/189 P4): how many planned notes there are, and how many of them the
  // plan's sample identities + the caller's material actually resolve to a sample. A caller uses the pair to REFUSE
  // the engine path by name when a family's hub sample ordinals are not DIR slots (rather than shipping a silent
  // "0 started / N missing" session).
  [[nodiscard]] std::size_t plannedNotes() const noexcept { return plannedNotes_; }
  [[nodiscard]] std::size_t plannedNotesWithSample() const noexcept { return plannedNotesWithSample_; }
  [[nodiscard]] std::uint64_t frameAtTick(std::int32_t tick) const noexcept;
  // The plan's song length in ticks (0 when the plan states none): Playback uses it to decide when a finished
  // song restarts, exactly as the Player's own `finished()` does for the PlayStation path.
  [[nodiscard]] std::int32_t lengthTicks() const noexcept { return schedule_.lengthTicks; }
  [[nodiscard]] std::int32_t tickAtFrame(std::uint64_t frame) const noexcept;
  [[nodiscard]] double tickAtFrameF(double frame) const noexcept;
  [[nodiscard]] double secondsAtTick(std::int32_t tick) const noexcept;
  [[nodiscard]] double bpmAtTick(std::int32_t tick) const noexcept;
  // One voice slot's live state (render thread only; Playback publishes the atomic copy for the UI).
  [[nodiscard]] SdspVoiceView voiceView(std::size_t slot) const noexcept;
  [[nodiscard]] std::uint64_t framesRendered() const noexcept { return renderedFrames_; }
  [[nodiscard]] std::size_t voiceCount() const noexcept;

 private:
  struct DecodedSample {
    std::vector<std::int16_t> pcm;
    std::size_t loopStart = 0;
    std::size_t loopEnd = 0;
    bool looping = false;
    double sourceRate = 32000.0;
    double filterRateHz = 0.0;  // source articulation stored rate when PSX bank folded rate into rootKey (0 = sourceRate)
    int rootKey = 60;
    int tuneCents = 0;  // the row's fine tuning, applied to the pitch alongside the key (Player::pitchFor parity)
    // THE SOURCE'S OWN PITCH (an IT import): when true, the plan's HubSample rate/root key do not override these,
    // because the frames are the module's own and `sourceRate` is its c5 speed.
    bool nativePitch = false;
    // True when PCM comes from native IT/GC frames rather than a PSX-ADPCM bank whose `unityKey` folded
    // `storedRateHz` vs 44100 Hz; key-tracked filter cutoff still unfolds `storedRateHz` when false.
    bool nativeSource = false;
    // IT'S SUSTAIN LOOP: used while the key is held; a released voice uses `looping` (the normal loop) or, when
    // there is none, plays the rest of the sample.
    bool sustainLooped = false;
    std::size_t sustainStart = 0;
    std::size_t sustainEnd = 0;
    std::optional<hub::HubAdsrLane> nativeEnvelope;
  };
  struct Voice {
    bool active = false;
    std::uint64_t noteId = 0;
    int sampleIndex = -1;
    int track = -1;  // the plan track this voice is sounding (for the VU strip)
    int priority = 5;
    double position = 0.0;  // in decoded samples
    // WHETHER THE VOICE HAS WRAPPED AT THE LOOP END AT LEAST ONCE. Before the first wrap the resampler's
    // look-behind taps at the loop start are the ATTACK PREFIX's last samples (correct: the hardware plays them);
    // after a wrap they must be the LOOP REGION's last samples (the hardware decoded them immediately before the
    // jump). Reading the prefix there is a step in the interpolation kernel at every pass - a click per loop,
    // the 2026-11-28 "still hearing clicks in sample loops" report.
    bool loopWrapped = false;
    // THE KEY-OFF LOOP SWITCH: set by releaseNote. An IT sample's sustain loop sounds while the key is held; on
    // note-off the voice switches to the normal loop, or (sustain-only) stops looping and plays the sample's tail
    // - the official driver's `GetLoopInformation` law.
    bool loopReleased = false;
    double step = 1.0;
    double vibratoCents = 0.0;  // the last frame's track-vibrato swing (cents), for SdspVoiceView
    // THE INSTRUMENT'S OWN PITCH-LFO (docs/246 §246.2): copied from the instrument that started this voice.
    double instrumentVibratoRateHz = 0.0;
    double instrumentVibratoDepthCents = 0.0;   // peak-to-peak
    double instrumentVibratoDelaySeconds = 0.0;
    double instrumentVibratoCents = 0.0;        // the last frame's offset, for SdspVoiceView
    double baseStep32k = 1.0;  // samples per 32 kHz S-DSP tick at the unmodulated pitch (PMON's base)
    int slot = 0;               // this voice's S-DSP voice number (PMON and the VU strip are per slot)
    double envelope = 0.0;  // 0..1
    double gain = 1.0;      // velocity x the track's volume/expression controls at note start
    double volume = 1.0;    // the track's Volume lane level, LIVE (control events update it mid-note)
    double targetVolume = 1.0;  // the lane's latest command; `volume` ramps to it (2 ms) so per-tick IT
                                // envelope updates do not step the gain (the every-note click report)
    double expression = 1.0;  // the track's Expression lane level, LIVE (the Lufia $F1 lane - was dropped)
    double targetExpression = 1.0;
    double pan = 0.0;       // normalized -1..1 track pan (for live PanLfo modulation)
    double panLeft = 1.0;   // 0..2 linear balance; the centre is 1/1 (the pre-pan level on both sides)
    double panRight = 1.0;
    // THE TRACK'S AUX SEND (the JAS reverb register, 0..1). Only read when config_.weightedAuxSend is on
    // (the GameCube/Wii engine), so the S-DSP/N64 paths keep sending every voice at full weight.
    double reverbSend = 0.0;  // no source send = DRY (the AUX used to default to full, giving every Wii song reverb it never asked for)
    enum class Stage : std::uint8_t { Attack, Decay, Sustain, Release, Done } stage = Stage::Done;
    // A SLUR RETUNE CANCELS A NOTE-OFF THAT LANDED ON THIS VERY FRAME (the previous note's end equals the
    // next note's start). `releaseNote` snapshots the envelope/loop state it is about to change so the
    // retune can restore it: a slur is one sounding voice, not a release followed by a new attack.
    std::uint64_t releaseFrame = 0;
    Stage stageBeforeRelease = Stage::Done;
    double stageSecondsBeforeRelease = 0.0;
    bool loopWrappedBeforeRelease = false;
    double attackSeconds = 0.001;
    // THE ATTACK SHAPE THE SOURCE STATES (docs/200 §200.12): the AKAO/PSX register's attack mode is either a linear
    // ramp or an exponential increase, and the plan carries that flag. Ignoring it made every exponential-attack voice
    // quieter than the hardware for its whole note, which is the measured "quiet on sparse songs" gap.
    bool exponentialAttack = false;
    double decaySeconds = 0.05;
    double sustainLevel = 0.8;
    double sustainDecaySeconds = 0.0;
    double sustainFactor = 1.0;
    double releaseSeconds = 0.1;
    bool linearRelease = false;
    double releaseStep = 0.0;      // per-host-sample linear decrement when linearRelease is true
    double releaseFactor = 0.995;  // the measured GAIN exponential-decay law, per host sample
    double stageSeconds = 0.0;
    std::uint64_t startFrame = 0;
    // THE VOICE'S RESONANT LOW-PASS (2026-11-28): a source's per-voice filter - Conker's CC33/CC34, Impulse
    // Tracker's Zxx - is bypassed unless a filter event enabled it for this track, so every family that drives
    // none renders bit-identically to before this member existed.
    ResonantFilter filter;
    double noteHz = 440.0;  // the note's frequency, for a KEY-TRACKED cutoff (Conker: CC34 = 64 is the note)
    // THE CUTOFF AT THE NOTE'S OWN PITCH, and the modulation factor the engine's law folds into it: the source
    // states `... * pitchBend * vibrato`, so a bend must move the corner with the note rather than leaving it
    // behind (2026-11-28 tuning).
    double filterBaseHz = 0.0;
  };
  // A TIME-VARYING CONTROL MOVE (the level lanes' points, as events). The engine used to sample a track's
  // volume/pan once at each note's start, so a mid-note fade or pan move never sounded; these events apply to
  // every sounding voice of the track as they come due.
  struct ControlEvent {
    std::uint64_t frame = 0;
    int track = -1;
    hub::HubLevelParam param = hub::HubLevelParam::Volume;
    double value = 0.0;
  };
  // An echo-volume (EVOL) automation point from HubEchoState::volumePoints, converted to its frame.
  struct EchoVolumeEvent {
    std::uint64_t frame = 0;
    double volume = 0.0;
  };
  // A TRACK'S ACTIVE VIBRATO (the hub vibrato lane; the Lufia II LFO was projected but never sounded). One
  // state per plan track: while active, a sounding voice's pitch oscillates depth/2 cents either side of its
  // base step at rate Hz, phase-continuous from the moment the lane turned on.
  struct VibratoState {
    bool active = false;
    double rateHz = 0.0;
    double depthCents = 0.0;
    double delaySeconds = 0.0;
    double fadeSeconds = 0.0;
    std::uint64_t sinceFrame = 0;
    int shape = 0;  // 0 = sine, 1 = triangle ($0CBC..$0CC0)
    bool freeRunning = false;
  };
  struct TremoloState {
    bool active = false;
    double rateHz = 0.0;
    double depthDb = 0.0;
    std::uint64_t sinceFrame = 0;
    int shape = 0;
    bool freeRunning = true;
  };
  struct PanLfoState {
    bool active = false;
    double rateHz = 0.0;
    double depth = 0.0;
    int shape = 0;
    std::uint64_t sinceFrame = 0;
  };
  struct NoteOn {
    std::uint64_t frame = 0;
    std::uint64_t noteId = 0;
    int sampleIndex = -1;
    int track = -1;  // copied into Voice::track for the VU strip
    double pitch = 60.0;
    double gain = 1.0;
    double volume = 1.0;     // the track's Volume lane level at the note's start
    double expression = 1.0;  // the track's Expression lane level at the note's start
    double attackSeconds = 0.001;
    // THE ATTACK SHAPE THE SOURCE STATES (docs/200 §200.12): the AKAO/PSX register's attack mode is either a linear
    // ramp or an exponential increase, and the plan carries that flag. Ignoring it made every exponential-attack voice
    // quieter than the hardware for its whole note, which is the measured "quiet on sparse songs" gap.
    bool exponentialAttack = false;
    double decaySeconds = 0.05;
    double sustainLevel = 0.8;
    double sustainDecaySeconds = 0.0;
    double releaseSeconds = 0.1;
    bool linearRelease = false;
    double pan = 0.0;
    double panLeft = 1.0;
    double panRight = 1.0;
    double reverbSend = 0.0;  // no source send = DRY (the AUX used to default to full, giving every Wii song reverb it never asked for)  // the track's AUX send at the note's start
    bool slurred = false;  // retune the track's sounding voice instead of starting a new attack
    bool defaultInstrument = false;  // no program stated: the engine's own default sample was used (counted)
    // THE INSTRUMENT'S OWN VIBRATO (docs/246 §246.2), copied from the HubInstrument this note resolved to.
    double instrumentVibratoRateHz = 0.0;
    double instrumentVibratoDepthCents = 0.0;   // peak-to-peak
    double instrumentVibratoDelaySeconds = 0.0;
  };
  struct NoteOff {
    std::uint64_t frame = 0;
    std::uint64_t noteId = 0;
  };
  // A TRACK PITCH-SLIDE EVENT (the hub pitch lane; JAS/gc pitch bends). The lane's endPitch is absolute, so the
  // configure step converts it to a semitone DELTA from the track's last note; render applies the delta to every
  // sounding voice of the track, which is the same shape the vibrato lane uses.
  struct PitchSlideEvent {
    std::uint64_t frame = 0;
    int track = -1;
    double semitones = 0.0;
  };

  void applyEvents(std::uint64_t frameLimit) noexcept;
  void startNote(const NoteOn& note) noexcept;
  void releaseNote(std::uint64_t noteId) noexcept;
  // Retune the voice a slurred note continues. Returns false when the track has no voice a slur can bend
  // (the first note after SlurOn, or a note after the previous one has fully ended): the caller attacks.
  [[nodiscard]] bool slurRetune(const NoteOn& note) noexcept;
  // The note's pitch -> the voice's step/baseStep32k (one formula for startNote and slurRetune).
  void applyNotePitchToVoice(Voice& voice, const NoteOn& note) noexcept;
  [[nodiscard]] bool renderSample(Voice& voice, float* value) noexcept;
  void updateEnvelope(Voice& voice) noexcept;
  // One voice, `span` frames, no output: the silent counterpart of the per-frame envelope/sample/smoother code.
  void advanceVoiceSilent(Voice& voice, std::uint64_t span, double gainRampAlpha) noexcept;

  SdspEngineConfig config_{};
  HubSchedule schedule_{};
  std::vector<DecodedSample> samples_;
  std::vector<NoteOn> noteOns_;
  std::vector<NoteOff> noteOffs_;
  std::vector<ControlEvent> controlEvents_;
  std::vector<EchoVolumeEvent> echoVolumeEvents_;
  std::size_t nextEchoVolume_ = 0;
  std::vector<FilterEvent> filterEvents_;
  std::size_t nextFilter_ = 0;
  std::array<TrackFilterState, 64> trackFilters_{};
  std::vector<PriorityEvent> priorityEvents_;
  std::size_t nextPriority_ = 0;
  std::array<int, 64> trackPriorities_{};
  std::array<int, 64> trackReleasePriorities_{};
  std::vector<PitchSlideEvent> pitchSlideEvents_;
  std::vector<double> trackPitchDelta_;  // semitones currently in force per plan track
  std::vector<VibratoState> vibratoStates_;  // indexed by plan track id
  // The plan's vibrato lane points, pre-converted to frames per track id (render-thread cursors advance them).
  std::vector<std::vector<std::uint64_t>> vibratoFrames_;
  std::vector<std::size_t> nextVibrato_;
  std::vector<TremoloState> tremoloStates_;  // indexed by plan track id
  std::vector<std::vector<std::uint64_t>> tremoloFrames_;
  std::vector<std::size_t> nextTremolo_;
  std::vector<PanLfoState> panLfoStates_;
  std::vector<std::vector<std::uint64_t>> panLfoFrames_;
  std::vector<std::size_t> nextPanLfo_;
  std::vector<Voice> voices_;
  std::atomic<std::uint64_t> mutedTracks_{0};
  std::array<std::atomic<int>, 64> trackGainOverride_{};
  std::array<std::atomic<int>, 64> trackPanOverride_{};
  std::atomic<bool> reverbBypassed_{false};
  std::atomic<bool> reverbSoloed_{false};
  std::uint64_t muteMaskApplied_ = 0;
  [[nodiscard]] bool isTrackMuted(int track) const noexcept {
    return track >= 0 && track < 64 &&
           (mutedTracks_.load(std::memory_order_relaxed) & (std::uint64_t{1} << track)) != 0;
  }
  [[nodiscard]] int trackGainOverride(int track) const noexcept {
    return track >= 0 && track < 64
               ? trackGainOverride_[static_cast<std::size_t>(track)].load(std::memory_order_relaxed)
               : -1;
  }
  [[nodiscard]] int trackPanOverride(int track) const noexcept {
    return track >= 0 && track < 64
               ? trackPanOverride_[static_cast<std::size_t>(track)].load(std::memory_order_relaxed)
               : -1;
  }
  std::size_t nextNoteOn_ = 0;
  std::size_t nextNoteOff_ = 0;
  std::size_t nextControl_ = 0;
  std::size_t nextPitchSlide_ = 0;
  std::uint64_t renderedFrames_ = 0;
  chip::SnesEcho echo_{};
  chip::snes::SdspNoise noise_{};
  double noiseClock_ = 0.0;  // host-rate accumulator for the 32 kHz noise clock
  // THE S-DSP NOISE ROUTING LANE (HubNoiseState, docs/254): NON (per-voice mask) and FLG.NCK (the one
  // shared rate).  The snapshot's captured registers are only the initial state; a source whose DSP
  // block was not captured (SNESMOD) drives both from the decoded commands instead.
  struct NoiseMaskEvent {
    std::uint64_t frame = 0;
    std::uint8_t mask = 0;
  };
  struct NoiseClockEvent {
    std::uint64_t frame = 0;
    int clock = 0;
  };
  std::vector<NoiseMaskEvent> noiseMaskEvents_;
  std::vector<NoiseClockEvent> noiseClockEvents_;
  std::size_t nextNoiseMask_ = 0;
  std::size_t nextNoiseClock_ = 0;
  std::uint8_t noiseMask_ = 0;
  std::uint8_t initialNoiseMask_ = 0;
  int initialNoiseClock_ = 0;
  // THE S-DSP PMON ROUTING LANE (HubPitchModState, docs/254): S05-S08 set/clear PMON's per-voice mask.
  // A snapshot's captured PMON is the initial state; SNESMOD's all-zero DSP block supplies the lane.
  struct PitchModMaskEvent {
    std::uint64_t frame = 0;
    std::uint8_t mask = 0;
  };
  std::vector<PitchModMaskEvent> pitchModMaskEvents_;
  std::size_t nextPitchModMask_ = 0;
  std::uint8_t pitchModMask_ = 0;
  std::uint8_t initialPitchModMask_ = 0;
  bool echoConfigured_ = false;
  bool planEchoEnabled_ = false;  // the plan's own FLG echo-write enable, restored when solo/bypass let go
  double echoWetEnergy_ = 0.0;
  std::uint8_t echoRoutingMask_ = 0;  // EON: bit v = voice slot v sends to the echo
  // DYNAMIC ECHO ROUTING (2026-12-19): the song's 0xD4/0xD5 (projected ReverbSend lane points) toggle a
  // track's EON bit mid-song. The snapshot's routingMask is only the state at capture time. A track with
  // no ReverbSend lane keeps the static mask bit; a lane-driven track follows its lane (> 0 = send on).
  std::array<std::uint8_t, 64> trackEchoSend_{};
  std::array<std::uint8_t, 64> initialTrackEchoSend_{};
  std::array<std::uint8_t, 64> trackEchoLane_{};
  double dryGain_ = 1.0;  // MVOL/127; the hub carries no MVOL field yet (named gap) so it stays unity
  std::size_t plannedNotes_ = 0;
  std::size_t plannedNotesWithSample_ = 0;
  SdspEngineStatus status_{};
};

}  // namespace akseq::play

#endif  // AKSEQ_PLAY_SDSP_ENGINE_H
