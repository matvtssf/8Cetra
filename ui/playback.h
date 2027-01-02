// Playback — the transport, ported from the Win32 shell's player management.
//
// This is what Q3 replaces the temporary tick counter with. The playhead reads the Player's own frame
// cursor (`tickAtFrame(positionFrames())`), so what is on screen is what is being rendered rather than
// a parallel clock that drifts away from the audio. That property is the whole point of
// docs/08-playback-fidelity.md, and a UI that counts its own ticks loses it silently.
//
// The audio device is the project's own WASAPI backend (app/audio), not a Qt audio class: docs/03
// §3.8 is explicit that the toolkit does not own the audio thread.
//
// Lifecycle rules carried over from the Win32 shell, both of which were bugs there first:
//   * The Player is NOT rebuilt to change mute, solo, mixer, reverb bypass or loop. Rebuilding
//     restarts the song underneath the user's cursor.
//   * When a rebuild IS needed, the device is stopped and the old Player is kept alive until the end
//     of the operation. `stopAudio()` clears the render callback and waits, and holding `retired`
//     until scope exit is the second half of that guarantee — the AddressSanitizer report in the
//     Win32 shell proved the device thread could otherwise be inside Player::render on freed memory.

#pragma once

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/konami_to_akao.h"
#include "akseq/codec/snes/lufia_to_akao.h"
#include "akseq/codec/snes/mmx2_to_akao.h"
#include "akseq/codec/snes/ninspc_to_akao.h"
#include "akseq/codec/snes/snesmod_to_akao.h"
#include "akseq/codec/snes/suzuki_to_akao.h"
#include "akseq/config/driver.h"
#include "akseq/edit/effect_lanes.h"  // NoteVelocities / expandVelocityForPlayback (docs/138 §4.6)
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"
#include "akseq/play/n64_renderer.h"  // N64RendererConfig::FilterMove: the N64 filter automation (2026-11-28)
#include "akseq/play/renderer.h"  // the renderer boundary Playback relays the plan through (docs/189 P1)
#include "akseq/play/sdsp_engine.h"  // the native S-DSP renderer (docs/189 P3c-3)
#include "akseq/play/target_bake.h"  // TargetBakeReport: what the loaded Player's bake did

#include <cstdint>
#include <array>
#include <future>
#include <memory>
#include <span>
#include "metronome.h"

#include <string>
#include <atomic>
#include <cstddef>
#include <functional>
#include <mutex>
#include <vector>

#include <QElapsedTimer>

#include <akseq/audio/audio_output.h>
#include <akseq/audio/audio_stats.h>

namespace akseq::audio {
class AudioOutput;
}

namespace akseq::codec::n64 {
struct N64NativeBank;
}

namespace akseq::play {
struct GcNativeMaterial;
}

namespace akseq::ui {

// Render one audition buffer (a one-note sequence) for the current target. Shared by the initial
// key-on render, the hold extension and the key-off render so all three use the same engine and
// options; the lambda is pure (copies only), so a worker thread can call it safely.
using AuditionRenderFn = std::function<std::vector<std::int16_t>(
    const akseq::codec::akao::Sequence&, std::size_t, const std::atomic<bool>*)>;

struct AuditionAsyncJob {
  std::atomic<bool> ready{false};
  std::atomic<bool> cancelled{false};
  std::vector<std::int16_t> pcm;
};

// APPLY THE SOURCE-SONG PITCH POLICY TO A PLAYER OPTIONS BLOCK.
//
// Two facts belong to the material, not to the output device: an S-DSP song was written for the S-DSP's
// 14-bit pitch register and its PMON law. This is the ONE place that decides them, so the monitor path
// (`Playback::load`), the MCP offline render (`akseq_render`) and the WAV export cannot drift apart - a
// render that clamped where the monitor wrapped was how a "fix" could be verified against the wrong audio.
// `sourceDriverId` is the loaded song's own driver; `targetDriverId` the selected output driver (either may
// be empty). It sets:
//   * `pitchRange` - WrapSnes when EITHER side is an S-DSP family driver (the register wraps on hardware),
//     ExtendSamples otherwise (the PSX/PS2 path keeps a high note with an octave-up copy);
//   * `snesPitchModulation` - true for an S-DSP SOURCE: the chip then uses the S-DSP PMON law
//     (ChipState::snesPitchModulation), shared by every S-DSP driver as the user asked.
void applySourcePitchPolicy(akseq::play::PlayerOptions& options, const std::string& targetDriverId,
                            const std::string& sourceDriverId);

// THE RENDER-ONLY PER-NOTE VELOCITY EXPANSION (docs/138 §4.6), for any Player built outside
// `Playback::load`.
//
// WHY IT IS PUBLIC. AKAO has no velocity byte, so the model keeps per-note velocity in a SIDE TABLE
// (`edit::NoteVelocities`) and the Player can only read it from the note events of the sequence it is
// handed: the ffx/it lane reads `Event::operand`, and every other target folds the factor into the
// Volume/Expression level. `Playback::load` builds that playback copy for the transport; the Song List's
// SANDBOX PREVIEW builds its own Player (`previewPlaySong`), and without this call an Impulse Tracker
// preview would play the notes at unity while opening the same row keeps the module's dynamics - a
// preview that auditions a different mix is the "preview does not sound like the load" defect this
// project keeps paying for. ONE implementation, so the two cannot drift.
//
// The input sequence is not modified: a prepared copy is returned. An empty table returns the sequence
// unchanged (the ordinary case for every driver that has no velocity extension).
[[nodiscard]] akseq::codec::akao::Sequence prepareVelocityForPlayback(
    const akseq::codec::akao::Sequence& sequence, const akseq::edit::NoteVelocities& velocities,
    bool velocityLane);

class Playback {
 public:
  // THE MCP OFFLINE RENDER'S FIXED RATE - NOT THE LIVE ONE. Live audio (the transport, the auditions and the
  // Song List sandbox previews) runs at `audioSampleRate()`, resolved from the user's audio settings, and
  // every live Player must be constructed with THAT. Using this constant for a live Player is a pitch/tempo
  // error rather than a cosmetic difference: measured 2026-10-18, with the output configured at 44100 Hz a
  // preview built at 48000 played 8.84 % slow and flat. The only remaining caller is the headless
  // `akseq_render` seam, which writes the rate it used into the WAV header it produces.
  static constexpr unsigned kSampleRate = 48000;

  Playback();
  ~Playback();

  Playback(const Playback&) = delete;
  Playback& operator=(const Playback&) = delete;

  // Build a Player for this song and point the device at it. Returns false with `error` set when the
  // bank or the device is unavailable; `playing` stays false in that case and the UI still works,
  // because a machine with no audio device should degrade rather than fail.
  //
  // A FAILED LOAD CLEARS THE PER-SONG STATE, TOO. `hasTimeline_`, the unrolled timeline, the loop bounds,
  // the bank's name and the model-change copies (`playbackSequence_`, the bake) are reset when the call
  // starts and written again only at the end of a SUCCESSFUL load. `MainWindow::refreshFromModel` reads all
  // of them, so without that reset an import that found no bank left the notation/roll/score drawing the
  // PREVIOUS song's timeline over the new model (docs/153 §153.11h).
  //
  // `bankOverride` IS THE USER'S "Replace Soundbank" BUTTON. Non-null means REPLACE, and replace is done by
  // OMISSION rather than by precedence: `AkaoBank::find` is not called at all, so nothing from the FF7
  // image is ever uploaded and every voice resolves inside the supplied bank's section. That matters
  // because `AkaoBank::upload` copies sections into SPU RAM and two sections that overlap are decided by
  // upload order - a merge would be a race between two address ranges, which is exactly what the user did
  // not ask for. The FF7 image is still kept in `image_`, because the drum kits (0xEC) live in the
  // sequence overlay rather than in the bank and the Player needs it for those.
  //
  // Null (the default) is the FF7 path: find the bank in `image`. A MODEL CHANGE THAT HAS NO IMAGE OF ITS
  // OWN — New Song, and every MIDI import — must hand the session's already-loaded bank in as this override,
  // because there is nothing in `image` to find; the shell does exactly that at those two call sites
  // (docs/153 §153.11h).
  bool load(const akseq::codec::akao::Sequence& seq, const std::vector<std::uint8_t>& image,
            double playbackSeconds, double fadeSeconds, std::string* error,
            std::shared_ptr<const akseq::play::AkaoBank> bankOverride = nullptr,
            // WHAT THE OVERRIDE IS, for the transport's bank line. The bank used to name itself, which
            // made a NES import report "FF4 sample bank" while it was actually playing the synthesized
            // 2A03 voices — the user's "the NES tones aren't being used", read off a label that was
            // simply wrong. Empty keeps the FF4 wording for the original caller.
            const std::string& bankOverrideLabel = std::string(),
            // WHETHER THE PLAYER BEING REPLACED IS THE SAME PERFORMANCE, so a live edit can hand its sounding
            // state over (see `Player::handoverSoundingStateFrom`). The EDIT funnel passes true and every other
            // load leaves it false: a different song, output target or sample bank must not inherit the old
            // performance's voices, and those loads are not edits of what is playing. Only the seamless reload
            // can use it; a stopped transport has nothing to carry.
            bool carrySoundingState = false,
            // OPEN A SOURCE WHOSE BANK IS A NAMED DEGRADED STATE. The N64 import is the first source that can
            // be complete as a DOCUMENT and have no transcoded bank (a Zelda64 set before its soundfont
            // transcode applies says so by name); refusing the whole open withholds a real song, while
            // pretending it plays the game's samples would be a lie. With this true, a load that finds no bank
            // falls back to the Player's own documented SYNTHETIC PREVIEW BANK and the bank line is labelled
            // `bankOverrideLabel + " (preview bank)"`, so the transport says which bank is heard. Default
            // false: every existing caller keeps the "no Akao bank in this image" refusal.
            bool allowPreviewBankWhenNoBank = false,
            // THE N64 ENGINE'S OWN REVERB (docs/167 §167.5.9, docs/168 N3; docs/189 D189-7): -1 keeps every
            // non-N64 session byte-identical. A value >= 0 makes the AL aux bus AVAILABLE, read as
            // `N64ReverbSystem` (0 = SM64, 1 = Zelda64); `n64ReverbPreset` is the engine's preset index or -1
            // for the engine default. Since docs/189 the unit is chosen by the OUTPUT driver's declared
            // playback engine, not by the source: the shell passes both from the set's ABI, and a load whose
            // selected target does not own the AL aux bus keeps that target's own stage (the PS1 SPU reverb
            // while the engine is a fallback).
  int n64ReverbSystem = -1, int n64ReverbPreset = -1,
            // THE SOURCE ENGINE'S OWN RENDERER MATERIAL (docs/189 189.18): the N64 import's VADPCM-decoded PCM, parallel
            // to the bank rows. nullptr for every other family and for a degraded N64 bank; the native N64 renderer
            // REFUSES BY NAME without it rather than playing silence.
            std::shared_ptr<const akseq::codec::n64::N64NativeBank> n64NativeBank = nullptr,
            // THE GAMECUBE DSP RENDERER'S MATERIAL (2026-11-14): the GC import's ADPCM4 frames decoded to PCM.
            // nullptr for every other family; the GC engine REFUSES BY NAME without it and the PS1 fallback runs.
            std::shared_ptr<const akseq::play::GcNativeMaterial> gcNativeMaterial = nullptr,
            // THE SOURCE'S NOTE POOL (docs/200 §200.9): OoT/MM 24 (gAudioSpecs[0]), else 16. The N64 renderer is
            // sized from it; 0 = keep the renderer's default.
            int n64NotePoolSize = 16);

  // WHETHER THE LAST `load` KEPT THE SONG PLAYING ACROSS THE RELOAD — the seamless edit path.
  //
  // `load` cannot always keep the stream: with no Player, or a paused/stopped transport, there is nothing to
  // preserve. When it can (a model edit while the song is playing) the device is NOT stopped, the outgoing
  // Player keeps rendering until the incoming one has been crossfaded in inside the callback, and the
  // transport stays at its position with `playing_` still true. The shell's edit funnel reads this so it
  // knows it must NOT re-seek and re-start: doing either would undo the continuity the reload preserved.
  [[nodiscard]] bool lastLoadSeamless() const noexcept { return lastLoadSeamless_; }

  void play();
  void pause();
  void stop();                       // returns to the start, like the Win32 shell's stop
  // STOP AND HOLD A POSITION. `stop()` above always lands at zero, which is right for a fresh load and wrong
  // for the transport's Stop — that one returns to where playback last started. This is the same stop with
  // the landing position named, and it exists as its own method because the ORDER matters: `stop()` clears
  // `heldTick_` and rings out, so the target has to be passed in rather than seeked to afterwards.
  void stopAt(std::int32_t tick);
  void seekToTick(std::int32_t tick);

  // The atomic, not a copy. The device thread reads this every callback, so the UI's view of "are we
  // playing" has to be the same value the render path acts on — otherwise the button and the audio can
  // disagree, which is what "pause doesn't work" looked like from the outside.
  [[nodiscard]] bool isPlaying() const { return playing_.load(std::memory_order_relaxed); }
  [[nodiscard]] bool isPaused() const { return !stopped_ && !playing_.load(std::memory_order_relaxed); }
  [[nodiscard]] bool isStopped() const { return stopped_; }
  [[nodiscard]] bool hasPlayer() const { return player_ != nullptr; }
  // THE PLAYER ITSELF, read-only, for the one question this class does not forward: the shell resolves the
  // program in force at the playhead from the sequence and falls back to the Player's own live program,
  // because a track that has not played its first 0xA1 yet knows nothing from the event scan alone. Null
  // when no song is loaded; the pointer is invalidated by the next `load`.
  [[nodiscard]] const akseq::play::Player* player() const { return player_.get(); }
  // The position, from the Player's own cursor. 0 when there is no Player.
  [[nodiscard]] std::int32_t currentTick() const;
  // The tick the PLAYHEAD should show. Same as `currentTick()` except during a ring-out, when the render
  // path is advancing the Player's frame cursor to decay the reverb but the music has stopped — a cursor
  // that kept moving while nothing was playing would be a lie about what is happening.
  [[nodiscard]] std::int32_t displayTick() const;
  // THE PLAYHEAD AT FRAME RATE, not at timer rate. The Player's frame cursor advances once per device
  // period (~480 frames ≈ 10 ms), so polling it with a timer shows the bar advancing in irregular
  // quanta: two periods on one poll, none on the next, decided by timer jitter the music knows nothing
  // about. This reads the same atomic cursor but extrapolates it against a monotonic clock, so
  // consecutive calls answer a straight line between device periods. Not const: each call re-anchors,
  // so the estimate can never drift more than one poll away from the truth; a rewind (a loop, a seek)
  // is detected as the cursor moving backwards and answers the raw cursor for that one call. The
  // stopped and ring-out cases match `displayTick` exactly — interpolation is only for a cursor that
  // is actually running.
  [[nodiscard]] std::int32_t displayTickSmooth();
  // The same read WITHOUT the truncation to whole ticks. A bar drawn from the integer read steps one
  // tick at a time — several pixels at a working zoom — which is the jerkiness no amount of timer
  // tuning removes. The overlay draws from this; the integer read stays for the readouts, the follow
  // logic and the self-test, which all reason in whole ticks.
  [[nodiscard]] double displayTickSmoothF();
  // WHERE A STOP LANDED. `displayTick` returns 0 whenever `stopped_`, because that is where a stop normally
  // lands — but `stopAt` lands elsewhere, so the transport needs a way to ask. Returned without the stopped
  // short-circuit and otherwise identical, so a caller cannot get a different answer than the playhead shows.
  [[nodiscard]] std::int32_t stoppedTick() const;
  // MOVE THE CURSOR TO A TICK WHILE STOPPED, and have the playhead report it.
  //
  // `seekToTick` alone is not enough, and that is the whole reason this exists: a seek is a REQUEST the render
  // thread applies, so with nothing rendering — a stopped transport, or a headless run with no device stream —
  // the cursor never moves and `displayTick` keeps answering 0. Clicking the progress bar therefore did nothing
  // visible even though the seek logic was correct. The user reported it twice, and the self-test reproduced it
  // exactly: `transport seek quarter: expected~2512 landed=0`.
  void holdAtTick(std::int32_t tick);
  // WHICH OF THE 24 HARDWARE CHANNELS ARE SOUNDING, one bit per SPU voice. Forwarded from the Player, which
  // publishes it atomically from the render thread — see Player::soundingVoices(). The transport's channel
  // visualizer is the only consumer, and it wants the VOICES rather than the tracks: a released note still
  // lights its channel while the envelope decays.
  [[nodiscard]] std::uint64_t soundingVoices() const;
  [[nodiscard]] int activeVirtualVoices() const;
  [[nodiscard]] int virtualVoiceCapacity() const;
  // A hardware voice's envelope level, 0..32767. Forwarded from the Player like the mask.
  [[nodiscard]] std::uint16_t voiceLevel(std::size_t voice) const;
  [[nodiscard]] std::uint16_t voiceVolLevel(std::size_t voice) const;
  [[nodiscard]] std::uint16_t voiceFullLevel(std::size_t voice) const;
  // THE SESSION'S CHANNEL-ALLOCATION POLICY (docs/83 §3). Set by the shell from the session driver before
  // a load; the Player then allocates voices with that policy. OneToOne is the default so every existing
  // caller is unchanged. Changing it needs a reload to take effect, which `MainWindow` does by loading the
  // current song again.
  void setChannelAllocation(akseq::config::ChannelAllocation allocation) { allocation_ = allocation; }

  // ===========================================================================================
  // PER-NOTE VELOCITY (docs/138 §4.6) — the editor's extension, switched on for IT
  // ===========================================================================================
  //
  // WHY HERE AND NOT AT THE CALL SITES. The shell has ~40 `playback_.load(...)` call sites (open, an edit,
  // a reverb change, a target change, mute/solo reload, a seek…), and the user's velocity edits must reach
  // EVERY one of them: a velocity that plays only after reopening the song is the "two opinions" failure
  // this project keeps paying for. Load is the funnel every path already goes through, so the expansion is
  // applied HERE, from a table the shell sets once and keeps current (a shared_ptr: the table is small, and
  // the copy keeps the render path from observing a table the UI thread is editing).
  //
  // A null or empty table is the ordinary case and costs the existing paths nothing: the caller's sequence
  // is handed to the Player exactly as before, so FF7/FF8/FF9/SNES/NES playback stays byte-identical.
  void setNoteVelocities(std::shared_ptr<const akseq::edit::NoteVelocities> velocities);
  [[nodiscard]] bool hasNoteVelocities() const noexcept { return noteVelocities_ != nullptr; }
  // The velocity editing state the transport last applied, for a self-check / status line. Empty when the
  // session has none.
  [[nodiscard]] const akseq::edit::NoteVelocities* noteVelocities() const noexcept {
    return noteVelocities_.get();
  }
  // WHETHER 0xFE 10/11/1D/1E MEAN FF9'S RESERVED-VOICE CURSOR in this session (docs/82, docs/83 §3).
  // Set from the OUTPUT driver, never from song content: true for FF9, false for FF7 and FF8 (FF8 does not
  // use the mechanism; its identically numbered ops have no retail use). Needs a reload to take effect.
  void setReservedVoiceCursor(bool on) { reservedVoiceCursor_ = on; }
  // THE SELECTED DRIVER'S OWN HARDWARE VOICE COUNT (8 for the S-DSP, 24 for the PlayStation SPU; 0 means
  // the chip's full count). Set from the output driver's budget.channels before a load, exactly like the
  // allocation policy, and forwarded to PlayerOptions::hardwareVoices (the user's 1:1/8-voice report).
  void setHardwareVoices(unsigned voices) { hardwareVoices_ = voices; }
  [[nodiscard]] unsigned hardwareVoices() const { return hardwareVoices_; }
  [[nodiscard]] akseq::config::ChannelAllocation channelAllocation() const { return allocation_; }
  // THE SELECTED OUTPUT DRIVER'S PLAYBACK COPY (the user's 2026-10-18 driver-fidelity report).
  //
  // The shell sets BOTH ids from the output target before a load: what the session is TARGETING and what
  // the document CAME FROM. `load` uses them to prepare the Player: a SNES writer bakes the model
  // (`bakeForTargetDriver`, another workstream's rules) and gives it the target's own S-DSP echo
  // (`codec::snes::reverbToEcho` for a foreign source; a same-game snapshot's echo is the authority) and
  // the target's hardware voice count. The EDITING model is never mutated; the prepared copy is kept in
  // `playbackSequence_` so the transport/VU and the headless checks read what is actually playing.
  void setPlaybackTarget(std::string targetDriverId, std::string sourceDriverId);
  // THE GC AUX EFFECT IS CHOSEN PER DOCUMENT (2026-11-15, the user: "songs that should have reverb are playing
  // delay now, and songs that should have delay were playing reverb before"). The archive states the send amount,
  // never the effect, so the effect is a per-song choice stored under `gc/auxEffect/<document>` and read when the
  // engine is built.
  void setGcDocumentKey(std::string key) { gcDocumentKey_ = std::move(key); }
  [[nodiscard]] std::string playbackTargetDriver() const { return playbackTargetDriverId_; }
  [[nodiscard]] std::string playbackSourceDriver() const { return playbackSourceDriverId_; }
  // THE N-SPC BRIDGE OPTIONS (docs/132 section 4). An N-SPC document lands with its own bytes; the
  // Player speaks the AKAO-shaped model, so `load` bridges at playback time through
  // `ninspcToAkao`. The shell sets this from the decode's tables BEFORE the load (it is the only
  // place that holds the `NinSpcSong`); an empty optional means the session holds no N-SPC song
  // and `load` behaves exactly as before. The DOCUMENT is never converted — only the Player's copy.
  void setNinSpcBridge(const akseq::codec::snes::NinSpcTargetOptions& options) {
    ninSpcBridge_ = options;
  }
  void clearNinSpcBridge() { ninSpcBridge_.reset(); }
  [[nodiscard]] const std::optional<akseq::codec::snes::NinSpcTargetOptions>& ninSpcBridge() const {
    return ninSpcBridge_;
  }
  // What the last load's bridge decided, named (the tally channel; empty when none ran).
  [[nodiscard]] const std::vector<std::string>& ninspcBridgeTally() const {
    return ninspcBridgeTally_;
  }
  // THE SUZUKI BRIDGE OPTIONS (docs/134 section 6). Identical contract to the N-SPC pair
  // above, for `SourceDriver::SuzukiSnes` documents and `suzukiToAkao`. Each bridge only fires
  // for ITS OWN driver id, so a stale option from the other family can never convert a song it
  // was not built for.
  void setSuzukiBridge(const akseq::codec::snes::SuzukiTargetOptions& options) {
    suzukiBridge_ = options;
  }
  void clearSuzukiBridge() { suzukiBridge_.reset(); }
  [[nodiscard]] const std::optional<akseq::codec::snes::SuzukiTargetOptions>& suzukiBridge() const {
    return suzukiBridge_;
  }
  [[nodiscard]] const std::vector<std::string>& suzukiBridgeTally() const {
    return suzukiBridgeTally_;
  }
  void setLufiaBridge(const akseq::codec::snes::LufiaTargetOptions& options) {
    lufiaBridge_ = options;
  }
  void clearLufiaBridge() { lufiaBridge_.reset(); }
  [[nodiscard]] const std::optional<akseq::codec::snes::LufiaTargetOptions>& lufiaBridge() const {
    return lufiaBridge_;
  }
  [[nodiscard]] const std::vector<std::string>& lufiaBridgeTally() const {
    return lufiaBridgeTally_;
  }
  // THE MEGA MAN X2 PLAYBACK BRIDGE (docs/237), the lufia bridge's contract.
  void setMmx2Bridge(const akseq::codec::snes::Mmx2TargetOptions& options) {
    mmx2Bridge_ = options;
  }
  void clearMmx2Bridge() { mmx2Bridge_.reset(); }
  [[nodiscard]] const std::optional<akseq::codec::snes::Mmx2TargetOptions>& mmx2Bridge() const {
    return mmx2Bridge_;
  }
  [[nodiscard]] const std::vector<std::string>& mmx2BridgeTally() const {
    return mmx2BridgeTally_;
  }
  // THE KONAMI SNES (V1-V6) PLAYBACK BRIDGE (docs/252), the mmx2 bridge's contract.
  void setKonamiSnesBridge(const akseq::codec::snes::KonamiSnesTargetOptions& options) {
    konamiSnesBridge_ = options;
  }
  void clearKonamiSnesBridge() { konamiSnesBridge_.reset(); }
  [[nodiscard]] const std::optional<akseq::codec::snes::KonamiSnesTargetOptions>&
  konamiSnesBridge() const {
    return konamiSnesBridge_;
  }
  [[nodiscard]] const std::vector<std::string>& konamiSnesBridgeTally() const {
    return konamiSnesBridgeTally_;
  }
  // THE SNESMOD PLAYBACK BRIDGE (docs/254), the same contract for Impulse Tracker modules in an SPC.
  void setSnesModBridge(const akseq::codec::snes::SnesModTargetOptions& options) {
    snesModBridge_ = options;
  }
  void clearSnesModBridge() { snesModBridge_.reset(); }
  [[nodiscard]] const std::optional<akseq::codec::snes::SnesModTargetOptions>& snesModBridge() const {
    return snesModBridge_;
  }
  [[nodiscard]] const std::vector<std::string>& snesModBridgeTally() const {
    return snesModBridgeTally_;
  }
  // The prepared sequence's track count (0 when the Player was built from the caller's sequence unchanged)
  // and the bank's articulation count. Read by a check so "the bake ran" is a number rather than an
  // inference from two models happening to be equal.
  [[nodiscard]] int bakedTracks() const;
  [[nodiscard]] std::size_t bakedBankArticulations() const;
  // THE PREPARED (BAKED) SEQUENCE the Player is actually playing, or null when the Player was built from the
  // caller's sequence unchanged. The export check compares the file's re-decode against THIS, not against the
  // editing model, so "the exported sequence plays like the sequencer" is measured on the same events.
  [[nodiscard]] const akseq::codec::akao::Sequence* playbackSequence() const {
    return playbackSequence_.get();
  }
  // THE SAME PREPARED COPY, BEFORE THE PER-NOTE VELOCITY TRANSFORM (docs/138 §4.6). `playbackSequence()`
  // above is the copy the Player walks, with velocity expanded for the SESSION's output target; an export can
  // pick a DIFFERENT output driver, and its writer must receive the model prepared for ITS OWN velocity
  // capability (lane-stamped for ffx, the table alongside for it, merged into volume/expression for every
  // AKAO-shaped writer). This is the bake/bridge model before that last step; null when no copy was made, in
  // which case the caller's own sequence is the base.
  [[nodiscard]] const akseq::codec::akao::Sequence* playbackSequenceBeforeVelocity() const {
    return playbackSequenceBeforeVelocity_.get();
  }
  // DYNAMIC-ENGAGEMENT STATE for the VU meters, forwarded from the Player: per-voice status (engaged,
  // live level, the track it serves, steals), the voice a track currently holds, and the notes the
  // allocator had to drop. Lock-free reads of the audio thread's published state, like the mask above.
  [[nodiscard]] akseq::play::Player::VoiceStatus voiceStatus(std::size_t voice) const;
  [[nodiscard]] std::uint8_t voiceOfTrack(std::size_t track) const;
  [[nodiscard]] std::uint32_t dynamicDrops() const;
  // THE ELAPSED TIME THE PLAYHEAD IS SHOWING — the seconds counterpart of `displayTick`.
  //
  // `currentSeconds()` below reads the player's raw frame cursor, which KEEPS ADVANCING through the ring-out
  // after a pause or a stop so the reverb can decay. The tick readout already held its position, so the two
  // disagreed and the progress bar carried on animating after a stop — the user's report, "the song progress
  // bar keeps animating after a song has stopped or paused". One of the two had to move, and it is the one
  // measuring the wrong thing.
  [[nodiscard]] double displaySeconds() const;
  // SECONDS AT AN ARBITRARY TICK, through the player's tempo map. Exposed because the transport has to place
  // its readout at a tick it chose (a stop's landing position) and scaling by `tick / lastTick` is a linear
  // approximation that is wrong the moment a song changes tempo.
  [[nodiscard]] double secondsAt(std::int32_t tick) const;
  [[nodiscard]] double currentSeconds() const;
  [[nodiscard]] double totalSeconds() const;
  [[nodiscard]] double bpmAtPlayhead() const;
  [[nodiscard]] bool finished() const;

  void setLooping(bool on);
  // docs/175 WP-H: the Markers-tab "follow the imported song's own loop jumps" policy. The DEFAULT comes
  // from the source family in `applySourcePitchPolicy` (OFF for an AKAO SNES import: play straight through);
  // this stores an explicit user request so a reload keeps the user's choice, and applies it live to the
  // running Player so toggling the box changes playback without restarting the song.
  void setFollowSongLoops(bool on);
  [[nodiscard]] bool followSongLoops() const;
  // A SOUND EFFECT PLAYS ONCE (docs/213). Looping/loop marks are not enough: an effect's sample is often a
  // LOOPED BRR, so even a sequence that ends at tick N sustains for ever - measured on Lufia 1 effect 0, the
  // transport stayed `playing=1 tick=14/14` at 1.2 s and 3.2 s and the user heard the effect "loop". With this
  // set, the engine path and the sandbox preview key every voice off when the plan's end is reached, so the
  // release tail is the last thing heard. Cleared by every `load`.
  void setSoundEffectOneShot(bool on);
  void setPwmPulseSettings(double dutyMin, double dutyMax, double lfoHz, double updateHz);
  [[nodiscard]] bool hasPwmPulse() const;
  [[nodiscard]] std::optional<akseq::play::AkaoBank::PwmPulse> pwmPulse() const;
  [[nodiscard]] bool hasLoop() const;
  [[nodiscard]] bool canLoop() const;
  [[nodiscard]] bool loopRequested() const noexcept {
    return sdspLoopRequested_.load(std::memory_order_relaxed);
  }
  // THE UNROLLED MUSIC TIMELINE the Player actually schedules on: every counted 0xC8..0xC9 loop expanded
  // into the passes that play. Copied out of the Player at load, because the transport, the playhead and
  // `secondsAtTick` all live on THIS axis while the decoded sequence's ticks are a different, shorter one
  // — measured on 101 The Prelude, `tick 0 / 10048` beside `02:34.13`. A view that draws a timeline needs
  // this or its playhead falls out of line with the notes under it as soon as a song passes a repeat.
  [[nodiscard]] const akseq::play::ExpandedTimeline& musicTimeline() const { return musicTimeline_; }
  [[nodiscard]] bool hasMusicTimeline() const { return hasTimeline_; }
  [[nodiscard]] std::int32_t musicLastTick() const {
    return hasTimeline_ ? musicTimeline_.lastTick : 0;
  }
  [[nodiscard]] bool looping() const;
  // THE LOOP BOUNDS, cached at load for the same reason `bankName_` is: the transport wants to draw the loop
  // region, and reaching through for it once per frame would read the Player's fields from the UI thread
  // while the render thread uses them. These are set in `load` and never change until the next load.
  [[nodiscard]] std::int32_t loopStartTick() const { return loopStartTick_; }
  [[nodiscard]] std::int32_t loopEndTick() const { return loopEndTick_; }

  void setMutedMask(std::uint64_t mask);
  [[nodiscard]] std::uint64_t mutedMask() const noexcept { return mutedMask_; }
  void setTrackGain(int track, int gain);
  void setTrackPan(int track, int pan);
  void setReverbBypassed(bool bypassed);
  void setReverbSoloed(bool soloed);
  [[nodiscard]] bool reverbSoloed() const { return reverbSoloed_; }
  void setReverbWet(int percent);
  // THE SUSTAIN GATE. Default on; the pedal itself is edited in the effect rack's Sustain tab (model
  // 0xFB events), so this exists for checks and for a caller that wants a dry render. Live, not next-load.
  void setSustainEnabled(bool enabled) {
    sustainEnabled_ = enabled;
    // LIVE, not next-load: the Player holds the pedal at render time, so the switch takes effect on the
    // next rendered block without a rebuild (a rebuild from inside an MCP-dispatched click wedged the
    // window, measured 2026-10-24 - that is why this is a forwarding setter).
    if (player_ != nullptr) player_->setSustainEnabled(enabled);
  }
  [[nodiscard]] bool sustainEnabled() const { return sustainEnabled_; }
  // The level currently in force, as the Preferences pane's control needs to show it.
  [[nodiscard]] int reverbWetPercent() const { return reverbWet_; }

  [[nodiscard]] const std::string& status() const { return status_; }
  [[nodiscard]] const std::string& bankName() const { return bankName_; }

  // -----------------------------------------------------------------------------------------------
  // THE AUDIO OUTPUT SETTINGS, from the Preferences pane.
  //
  // `setAudioOutput` STORES the desc and adopts its rate as the engine's render rate. It does NOT open
  // a device on its own: a rate change means the Player has to be rebuilt at the new rate, and that is
  // the caller's `load`. Stopping the old stream here (which it does, when the rate changed) is what
  // makes the gap silent rather than out of tune.
  //
  // THE RATE IS NOT A COSMETIC SETTING. Every tick/frame conversion in this file uses it, and the
  // Player is constructed with it, so a stream at 96 kHz whose Player rendered at 48 kHz would play at
  // half speed. That is why the desc's rate and `audioRate_` are assigned together and why `startAudio`
  // re-states the rate on the desc it hands the device.
  void setAudioOutput(const akseq::audio::AudioOutputDesc& desc);
  // THE APPLICATION WINDOW, FOR ASIO. An ASIO driver is handed an HWND at `init` and some drivers
  // (the SSL interfaces among them) fail with ASE_HWMalfunction when they get the desktop window
  // instead of the application's own — which reads as "hardware fault" for a driver that is simply
  // being told the wrong thing. WASAPI ignores it. Not owned; null is legal and the backend falls
  // back to the desktop window.
  void setAudioWindowHandle(void* handle) { audioDesc_.windowHandle = handle; }
  [[nodiscard]] const akseq::audio::AudioOutputDesc& audioOutputDesc() const { return audioDesc_; }
  // The rate the engine is rendering at. Equal to `audioOutputDesc().sampleRate` except when that is 0
  // ("the ASIO driver's own"), which is resolved to a concrete number here.
  [[nodiscard]] unsigned audioSampleRate() const { return audioRate_; }
  // THE RENDER QUALITY THE PREFERENCE ASKS FOR, as the Player's own enum. One place translates the
  // device setting into the synthesis setting, so playback, auditions and export cannot disagree about
  // which rendering path the user chose.
  [[nodiscard]] akseq::play::RenderQuality renderQuality() const {
    return audioDesc_.quality == akseq::audio::AudioQuality::High ? akseq::play::RenderQuality::High
                                                                  : akseq::play::RenderQuality::Faithful;
  }
  // The one-line description of the running stream, for the pane and the transport.
  [[nodiscard]] std::string describeAudioStream() const;

  // THE DEVICE'S OWN COUNTERS, so the transport can say "the audio is stuttering because this
  // machine cannot keep up" instead of leaving the user to guess why the song crackles.
  //
  // `underruns` is the audible one: a device period that found no audio ready and had to be given
  // silence. A user hearing that has a real problem and a fix (a larger buffer, a lower rate or
  // quality), and the warning they get names both. Returns false when the backend cannot report at
  // all — the portable stub, or no device — which is NOT the same as "no dropouts".
  [[nodiscard]] bool audioStats(akseq::audio::AudioStats* out) const;

  // The parsed sample bank, so the instrument/sample panes can describe it. Null when no song has been
  // loaded or its image carried no bank. Exposed rather than copied because the bank is large and the
  // model is derived from it, not from a duplicate.
  [[nodiscard]] const akseq::play::AkaoBank* bank() const { return bank_.get(); }
  // The shared owner, for callers that hand the bank to something outliving the call — `io_dialogs`'s
  // WAV export takes a `shared_ptr` because it builds its own Player for the render, and that Player must
  // not be left holding a pointer into a bank this object could release. Exposing the owner rather than
  // only the raw pointer is what makes that safe rather than lucky.
  [[nodiscard]] const std::shared_ptr<const akseq::play::AkaoBank>& sharedBank() const {
    return bank_;
  }
  // Bank adapted for bridged AKAO playback/export sequences (identity `programMap` and Konami drum unity
  // normalized to 60). Falls back to `bank_` when no source-dialect bridge is active.
  [[nodiscard]] const std::shared_ptr<const akseq::play::AkaoBank>& sharedBankForAkaoExport() const {
    return bridgedPlaybackBank_ != nullptr ? bridgedPlaybackBank_ : bank_;
  }
  [[nodiscard]] const std::shared_ptr<const akseq::codec::n64::N64NativeBank>& n64NativeBank() const noexcept {
    return n64NativeBank_;
  }
  [[nodiscard]] const std::shared_ptr<const akseq::play::GcNativeMaterial>& gcNativeMaterial() const noexcept {
    return gcNativeMaterial_;
  }
  [[nodiscard]] int n64ReverbSystem() const noexcept { return n64ReverbSystem_; }
  [[nodiscard]] int n64ReverbPreset() const noexcept { return n64ReverbPreset_; }
  void setN64ReverbParameters(std::optional<akseq::play::N64ReverbParameters> params) {
    n64ReverbParams_ = std::move(params);
  }
  [[nodiscard]] const std::optional<akseq::play::N64ReverbParameters>& n64ReverbParameters() const noexcept {
    return n64ReverbParams_;
  }
  [[nodiscard]] akseq::play::N64ReverbParameters effectiveN64ReverbParameters() const noexcept;
  // THE SONG'S PER-VOICE FILTER AUTOMATION (2026-11-28): Conker's CC33/CC34 timeline, in plan ticks, handed to
  // whichever N64 renderer a load builds. Empty for every other family, which is why a session that drives no
  // filter sounds exactly as it did before this member existed.
  void setN64FilterMoves(std::vector<akseq::play::N64RendererConfig::FilterMove> moves) {
    n64FilterMoves_ = std::move(moves);
  }
  [[nodiscard]] const std::vector<akseq::play::N64RendererConfig::FilterMove>& n64FilterMoves() const noexcept {
    return n64FilterMoves_;
  }
  void setN64PriorityMoves(std::vector<akseq::play::N64RendererConfig::PriorityMove> moves) {
    n64PriorityMoves_ = std::move(moves);
  }
  [[nodiscard]] const std::vector<akseq::play::N64RendererConfig::PriorityMove>& n64PriorityMoves() const noexcept {
    return n64PriorityMoves_;
  }
  // CONKER'S OWN AUX BUS (2026-11-28): the two delay networks the cartridge's 66-int blocks describe, handed to
  // whichever N64 renderer a load builds. Null for every other family, so their preset unit is unchanged.
  void setConkerAuxBus(std::shared_ptr<const akseq::codec::n64::ConkerFxParameters> bus) {
    conkerAuxBus_ = std::move(bus);
  }
  [[nodiscard]] const std::shared_ptr<const akseq::codec::n64::ConkerFxParameters>& conkerAuxBus() const noexcept {
    return conkerAuxBus_;
  }
  [[nodiscard]] int n64NotePoolSize() const noexcept { return n64NotePoolSize_; }
  // WHETHER `sharedBank()` CAME FROM AN OVERRIDE OR WAS FOUND IN THE IMAGE. A caller that re-loads the same
  // song (an edit rebuilds the Player) must hand the override back or `AkaoBank::find` takes over and the
  // imported bank is lost — but handing back a bank that was FOUND would take the override path and misname it
  // "FF4 sample bank". The distinction only exists inside `load`, so it is reported from there rather than
  // guessed by a caller that cannot see which branch ran.
  [[nodiscard]] bool bankWasOverridden() const { return bankOverridden_; }
  // WHAT THE OUTPUT TARGET'S BAKE DID on the last load: the counts and the target driver's own conversion
  // lines (`target_bake.h`). The transport already shows the line for a human; this exposes the same report
  // so `--report` and the headless convert check assert what the loaded Player is actually doing rather than
  // re-deriving it.
  [[nodiscard]] const akseq::play::TargetBakeReport& bakeReport() const { return bakeReport_; }
  // The label the CURRENT replaced bank was loaded with. A reverb change reloads the same
  // bank without a label, and without this the transport stops naming the game whose samples
  // are playing -- measured: an FF5 bank was reported as the FF4 one. Cleared when a load
  // carries no override, so a name cannot outlive its bank.
  std::string lastOverrideLabel_;

  // ---------------------------------------------------------------------------
  // ---- THE METRONOME (the user, 2026-10-24) -----------------------------------------------------------
//
// The three sounds live in the song's `sound/` folder (Beat1.wav, Beat2.wav, Beat3_ding.wav — the FF5 metronome, which
// is why the user called it an easter egg). They are DECODED ONCE into the live audio rate and mixed into whatever the
// render path is producing, so a click is heard over the song, over an audition and over a ring-out instead of replacing
// them — the same rule `mixAudition` follows.
//
// The mixing happens on the device thread and takes no lock: the decoded buffers are written once, before any click can
// be asked for, and only the PENDING index is atomic. A new click REPLACES the one playing, because a metronome that
// overlapped itself would be a mistake, not a feature.
// THE BEAT CLOCK MOVED INTO THE RENDER PATH (the user, 2026-10-24: "are we sure it's following the timing of the song?
// like it sounds like it's dragging sometimes.. the metronome is the one sound that needs to be exact").
//
// It used to be scheduled from the UI's 8 ms poll off the SMOOTHED playhead tick, then mixed at the start of whatever
// device buffer came next. Two error terms: the poll's own jitter, and the wait for the boundary. Both are gone now —
// the click is placed INSIDE the buffer at the frame the beat falls on, computed from the Player's own
// `tickAtFrameF()` on the exact frames this buffer renders. Nothing on the UI thread can move it.
void setMetronome(bool on, int ticksPerBeat, int beatsPerMeasure);
// Which sound set the click uses. Switching reloads the three buffers: the WAVs for `Nostalgic`, two synthesised tones
// for `Beep`. Called from Preferences and at startup.
void setMetronomeSoundSet(akseq::ui::MetronomeSoundSet set);
[[nodiscard]] akseq::ui::MetronomeSoundSet metronomeSoundSet() const noexcept { return metronomeSoundSet_; }
[[nodiscard]] bool metronomeEnabled() const noexcept {
  return metronomeEnabled_.load(std::memory_order_relaxed);
}
// Where inside a buffer a beat falls, in frames. Split out because it is the arithmetic that makes the click exact, and
// a check can drive it without a device: `tickStart`/`tickEnd` are the buffer's own tick span, `beatTick` the beat.
[[nodiscard]] static int metronomeFrameOffset(double tickStart, double tickEnd, std::int32_t beatTick,
                                             std::size_t frames) noexcept;

void loadMetronomeSounds(const std::string& folder);
[[nodiscard]] bool hasMetronomeSounds() const noexcept { return metronomeLoaded_; }
// `sound` is the index of `MetronomeSound` (see ui/metronome.h).
void triggerMetronomeClick(int sound);
// How many clicks have been STARTED, for the self-test: a trigger that never reached the mixer is otherwise invisible.
[[nodiscard]] int metronomeClickCount() const noexcept {
  return metronomeClickCount_.load(std::memory_order_relaxed);
}
// Render `frames` of the metronome ALONE on the calling thread and return the peak, so a check can prove the samples
// are audible without a device. 0 when nothing has been triggered.
[[nodiscard]] int debugRenderMetronomePeak(int frames);

// NOTE AUDITIONING (a piano-key click)
  // ---------------------------------------------------------------------------
  //
  // A KEY CLICK MUST SOUND, and it must sound like the instrument the selected track is playing at the
  // playhead: that program's own sample, pitch and envelope, not a beep. So nothing is synthesised here
  // either. A one-note `Sequence` is built, a real `Player` is constructed over it with THIS object's
  // loaded `bank_` and `image_`, and one second of PCM is rendered into a slot the device callback mixes.
  //
  // WHY A SLOT RATHER THAN A SECOND OUTPUT, which is what the Win32 shell did (`app/main.cpp`'s
  // `auditionPianoKey`): the device callback here is one function over one `RenderTarget`, and repointing
  // it at an auditioner — or rebuilding the song's Player to hold a second sequence — is exactly the class
  // of change that produced a use-after-free in the Win32 shell. Mixing preallocated PCM into the buffer
  // the callback already owns touches the song's Player not at all, so a click cannot disturb playback,
  // and the note still leaves through the same device, so the keyboard cannot lie about how the song
  // sounds.
  //
  // THE MUTEX IS TRY-LOCKED ON THE DEVICE THREAD, deliberately. A render callback must not block
  // (`audio_output.h`'s threading rules), so if the UI thread happens to be publishing a new note at that
  // instant the callback skips the audition for one buffer and starts it at the beginning of the next.
  // The cost is a click landing up to one buffer late; the alternative is a priority inversion on the
  // audio path.
  //
  // `program` is an articulation index, the operand of the sequence's own `0xA1` ProgramChange.
  void playAudition(int program, int key, int velocity = 100);

  // THE SAME AUDITION, RENDERED THROUGH A NAMED BANK. The instrument-mapping modal auditions TWO banks - the
  // FF4 source it is importing FROM and the FF7 target it maps TO - and the loaded bank is only ever one of
  // them, so "preview this row" cannot be expressed through `playAudition` alone. `image` is passed with the
  // bank for the same reason the member is: the drum kits (0xEC) live in the sequence overlay, not the bank.
  //
  // One slot, shared with `playAudition`: starting either stops the other, because a mapping preview and a
  // keyboard click are the same act on the same device.
  //
  // `reverbType` and `noiseFlag` make the audition sound like the IMPORT it is auditioning, which is the point
  // of the output column: the user asked for both — *"can you make the reverb apply to the output preview
  // sounds?"* and *"we also need to make the noise play when the preview plays if their noise checkboxes are
  // enabled"*. -1 / false (the defaults, and what the input column and the keyboard pass) leave the note dry,
  // because the source is not processed and the input column must keep sounding like the chip.
  void playAuditionFromBank(const std::shared_ptr<const akseq::play::AkaoBank>& bank,
                            const std::vector<std::uint8_t>& image, int program, int key,
                            int velocity = 100, int reverbType = -1, bool noiseFlag = false,
                            int volume = 127, int expression = 127, int pan = 64,
                            int transpose = 0, int tuning = 0);

  // Audition a specific sample (articulation id) with the given ADSR fields.
  void playAuditionForSample(int sampleId, int key, int velocity,
                             const std::array<std::uint8_t, 8>& adsr,
                             int reverbType = -1, int volume = 127, int pan = 64);
  void playAuditionSampleFromBank(const std::shared_ptr<const akseq::play::AkaoBank>& bank,
                                  const std::vector<std::uint8_t>& image, int sampleId, int key,
                                  int velocity, const std::array<std::uint8_t, 8>& adsr,
                                  int reverbType = -1, int volume = 127, int pan = 64);
  // Finite timed audition rendered synchronously through GenesisRenderer: plays the complete
  // attack + hold + key-off release cleanly without infinite hold-extension or 0.35s stutter.
  void playAuditionGenesisTimed(const std::shared_ptr<const akseq::play::AkaoBank>& bank, int key,
                                double holdSeconds, double tailSeconds = 0.55);
  // Called from the UI timer while a key is held: if the pre-rendered audition is about to run out,
  // render an extension of the same note on a worker so the note sustains until key-up.
  void maintainAuditionHold();
  void stopAudition();
  [[nodiscard]] bool isReverbBypassed() const noexcept { return reverbBypassed_; }
  [[nodiscard]] const std::vector<std::uint8_t>& image() const noexcept { return image_; }

  // THE NATIVE S-DSP ENGINE'S MATERIAL (docs/189 P3c-3): a `.spc` route's own ARAM and the DSP DIR page, captured
  // by the shell at open so the S-DSP renderer can sound the session's own BRR samples. The LIVE audio path still
  // renders through the Player until the engine is wired into the callback; these accessors feed the check
  // readback that proves the route on a real document.
  void setSdspMaterial(std::vector<std::uint8_t> aram, int directoryPage,
                       std::vector<std::uint8_t> dspRegisters = {});
  void clearSdspMaterial();
  // DROP ONLY THE STORED SNAPSHOT BUFFERS, NOT THE LIVE ENGINE: the audio thread may still be inside
  // `sdspEngine_` while the UI starts opening another file. Playback::load safely stops/joins the device and
  // destroys the outgoing engine afterwards. Use this at the top of an open path; use clearSdspMaterial()
  // when the engine itself must be torn down as part of a conversion.
  void clearSdspMaterialForOpen();
  [[nodiscard]] bool hasSdspMaterial() const noexcept {
    return !sdspAram_.empty() && sdspDirectoryPage_ >= 0;
  }
  [[nodiscard]] const std::vector<std::uint8_t>& sdspAram() const noexcept { return sdspAram_; }
  [[nodiscard]] int sdspDirectoryPage() const noexcept { return sdspDirectoryPage_; }
  // THE SESSION'S 128 CAPTURED S-DSP REGISTERS, as one value: `play::buildSdspSession` takes the material (ARAM + DIR
  // page + these) as a unit, so a caller building the session's engine cannot pair one snapshot's samples with
  // another's registers. The individual register readers below stay for the surfaces that print one field.
  [[nodiscard]] const std::vector<std::uint8_t>& sdspDspRegisters() const noexcept { return sdspDspRegisters_; }
  // WHETHER THE RUNNING ENGINE PLANNED THE AUTHORITATIVE HUB CARRIER rather than the document (docs/158 D158-4). The
  // probe and the surfaces use this to plan the SAME source the engine did; reading the string out of a summary instead
  // made a check depend on prose.
  [[nodiscard]] bool sdspEnginePlanFromCarrierForCheck() const noexcept { return sdspPlanFromCarrier_; }
  // PMON (S-DSP $2D, bits 1..7): the snapshot's own pitch-modulation routing, handed to the engine's config.
  // NON/FLG (S-DSP $3D / $6C low 5 bits): the snapshot's noise routing and its one shared noise rate.
  [[nodiscard]] std::uint8_t sdspNoiseMask() const noexcept {
    return sdspDspRegisters_.size() > 0x3D ? sdspDspRegisters_[0x3D] : 0;
  }
  [[nodiscard]] int sdspNoiseRate() const noexcept {
    return sdspDspRegisters_.size() > 0x6C ? (sdspDspRegisters_[0x6C] & 0x1F) : 0;
  }
  [[nodiscard]] bool sdspHasMasterVolume() const noexcept {
    return sdspDspRegisters_.size() > 0x1C && (sdspDspRegisters_[0x0C] != 0 || sdspDspRegisters_[0x1C] != 0);
  }
  [[nodiscard]] double sdspMasterVolumeLeft() const noexcept {
    if (!sdspHasMasterVolume()) return 0.5;
    const int mvolL = static_cast<int>(static_cast<std::int8_t>(sdspDspRegisters_[0x0C]));
    const int mvolR = static_cast<int>(static_cast<std::int8_t>(sdspDspRegisters_[0x1C]));
    if (((mvolL < 0 && mvolR > 0) || (mvolL > 0 && mvolR < 0)) && std::abs(mvolL) != std::abs(mvolR)) {
      const double avgMag = 0.5 * (static_cast<double>(std::abs(mvolL)) + static_cast<double>(std::abs(mvolR)));
      return (mvolL < 0 ? -avgMag : avgMag) / 127.0;
    }
    return static_cast<double>(mvolL) / 127.0;
  }
  [[nodiscard]] double sdspMasterVolumeRight() const noexcept {
    if (!sdspHasMasterVolume()) return 0.5;
    const int mvolL = static_cast<int>(static_cast<std::int8_t>(sdspDspRegisters_[0x0C]));
    const int mvolR = static_cast<int>(static_cast<std::int8_t>(sdspDspRegisters_[0x1C]));
    if (((mvolL < 0 && mvolR > 0) || (mvolL > 0 && mvolR < 0)) && std::abs(mvolL) != std::abs(mvolR)) {
      const double avgMag = 0.5 * (static_cast<double>(std::abs(mvolL)) + static_cast<double>(std::abs(mvolR)));
      return (mvolR < 0 ? -avgMag : avgMag) / 127.0;
    }
    return static_cast<double>(mvolR) / 127.0;
  }
  [[nodiscard]] double sdspSongMasterGain() const noexcept {
    return (sdspAram_.size() > 0x4D && sdspAram_[0x4D] != 0)
               ? (static_cast<double>(sdspAram_[0x4D]) / 255.0)
               : 1.0;
  }
  // WHY THE ENGINE PATH IS NOT ACTIVE, when it is not (docs/189 P4): a NAMED refusal for the probe/surfaces, never a
  // silent "the engine exists but starts no notes" session.
  [[nodiscard]] const std::string& sdspEngineRefusalReason() const noexcept { return sdspEngineRefusal_; }
  [[nodiscard]] const std::string& sdspEngineBuildSummary() const noexcept { return sdspEngineBuildSummary_; }
  // THE PREVIEW ENGINE'S TIME BASE, for a direct comparison (the Song List preview runs the Player, and the user's
  // 2026-11-15 report is that the preview sounds right while the sequencer does not). Returns the frame the Player puts a
  // tick on, in the same units as `sdspFrameAtTick`; 0 when no Player is loaded.
  [[nodiscard]] std::uint64_t playerFrameAtTickForCheck(std::int32_t tick) const;
  // THE S-DSP MATERIAL JOIN, for a check: how many bank rows name a DIR slot and how many resolve through the snapshot's
  // directory (docs/189 P4). A bank whose rows lack the join (Lufia before 2026-11-15) reports dir-slotted=0 - the exact
  // defect the user heard as "Lufia does not play correctly".
  [[nodiscard]] std::string sdspMaterialReportForCheck() const;
  // Whether a stop/pause ring-out window is still open (the transport's rewind waits for it). A check measures how long it
  // stays open after a stop, which is what the user feels as "lagging on its stop".
  [[nodiscard]] bool sdspTailActiveForCheck() const noexcept {
    return sdspTailActive_.load(std::memory_order_relaxed);
  }
  // The engine's side of the same comparison (the private accessor the engine path uses internally).
  [[nodiscard]] std::uint64_t sdspFrameAtTickForCheck(std::int32_t tick) const { return sdspFrameAtTick(tick); }
  [[nodiscard]] std::uint8_t sdspPitchModulationMask() const noexcept {
    return sdspDspRegisters_.size() > 0x2D ? static_cast<std::uint8_t>(sdspDspRegisters_[0x2D] & 0xFE) : 0;
  }

  // THE NATIVE S-DSP ENGINE, BUILT AT LOAD FROM THE SESSION'S OWN DOCUMENT (docs/189 P3c-3). No PlayStation SPU
  // in the route: the document -> the one hub dispatch -> the target-neutral plan -> play::SdspEngine fed by the
  // snapshot's own ARAM/DIR. `renderSdspForCheck` renders through the SAME engine the live callback will use, so
  // the route is verified on the real song before it is made audible.
  [[nodiscard]] bool hasSdspEngineForCheck() const noexcept { return sdspEngine_ != nullptr; }
  // Rewind the LIVE engine for an offline capture (the MCP mixer render): reset() clears every voice and
  // lane cursor, and the frame counter follows. The transport itself is not moved.
  void resetSdspEngineForCheck();
  [[nodiscard]] std::size_t dropoutRepairsForCheck() const;
  bool renderSdspForCheck(std::int16_t* interleaved, std::size_t frames);
  // RENDER THROUGH Playback::renderSdspBlock (the live callback's own function, INCLUDING its loop brackets and seek
  // handling) for a check: the loop-wrap behaviour lives there, so a loop assertion that drove only the engine would
  // not be measuring it (docs/189 P4).
  bool renderSdspBlockForCheck(std::int16_t* interleaved, std::size_t frames);
  // WHETHER THE LIVE CALLBACK IS RENDERING THROUGH THE ENGINE (docs/189 P3c-3 part 2b): enabled at load from the
  // `AKSEQ_SDSP_RENDER` experiment flag, and only when the engine actually built. False keeps the Player path.
  [[nodiscard]] bool sdspRendererActiveForCheck() const noexcept {
    return sdspRendererActive_.load(std::memory_order_relaxed);
  }
  // WHETHER THE PLAYER IS WALKING A BRIDGE'S CONVERSION RATHER THAN THE DOCUMENT (N-SPC, Suzuki, Lufia). Those
  // families cannot be played as their own bytes, so `load` converts them; the piano roll then draws the
  // CONVERSION, whose event list is not the model's. Every note tool has to resolve through the binding the
  // bridge stamps, so a check that asks "did this converted note bind to its model note" needs this answer:
  // a bridged document with no binding is a defect, not a song that happens not to exercise it.
  [[nodiscard]] bool bridgedPlaybackCopy() const noexcept { return bridgedPlaybackCopy_; }
  [[nodiscard]] bool sdspRendererActive() const noexcept { return sdspRendererActiveForCheck(); }
  // WHAT THE ENGINE LOADED FROM THE SNAPSHOT'S OWN SAMPLE MEMORY (docs/189 P3c-3 part 3): the BRR bytes of the
  // DIR rows it resolved plus the S-DSP echo delay line the plan's echo state needs. The ARAM pane prints THESE
  // numbers when the engine is the running unit, instead of the PS1 SPU's 512 KiB.
  struct SdspAramUsage {
    std::size_t brrBytes = 0;
    std::size_t echoBytes = 0;
    std::size_t dirSamples = 0;
    [[nodiscard]] std::size_t total() const noexcept { return brrBytes + echoBytes; }
  };
  [[nodiscard]] SdspAramUsage sdspAramUsage() const noexcept { return sdspAramUsage_; }
  // THE AUTHORITATIVE HUB FOR THE NEXT LOAD (docs/189 E+D): set by the shell when a loaded project's HUB0 diverges from
  // its document AND the target declares the S-DSP engine, so `buildSdspEngine` plans the HUB CARRIER instead of the
  // document. Consumed by the next `load` and cleared, so it can never leak into a later session.
  void setHubOverrideForNextLoad(akseq::hub::HubScore score) noexcept;
  // THE HUB SAMPLE ORDINALS -> THE SNAPSHOT'S DIR ENTRIES (docs/189 P4's named next step). The bank's articulations
  // carry `sourceDirSlot` when the bank was built from a `.spc` snapshot, so hub ordinal i (the hub's "psx:smp:i", the
  // bank's row order) maps to ITS DIR entry; a row with no recorded slot falls back to its own ordinal only when that
  // entry exists (the Suzuki/N-SPC case), and otherwise stays EMPTY - never another sample shifted into its place.
  [[nodiscard]] std::vector<akseq::play::SdspSampleSource> sdspSampleSources() const;

  // THE PLAN-EQUIVALENCE AUDIT (docs/189 P3c-8). On the NATIVE ANCHOR (a same-driver PS1 session, where the Player
  // is built from the very sequence the plan is projected from) the two must agree note-for-note: same track count,
  // same note count, same start ticks, pitches and audible durations. A converted/bridged session, or a session
  // where the native S-DSP engine is the renderer, is REFUSED by name instead of comparing different models.
  struct PlanEquivalence {
    bool comparable = false;
    std::string reason;
    std::size_t planTracks = 0;
    std::size_t playerTracks = 0;
    int planNotes = 0;
    int playerNotes = 0;
    int matchedNotes = 0;
    int tickMismatches = 0;
    int pitchMismatches = 0;
    int durationMismatches = 0;
    bool validatorPassed = false;
  };
  [[nodiscard]] PlanEquivalence auditPlanAgainstPlayer(const akseq::codec::akao::Sequence& document);

  // ---------------------------------------------------------------------------
  // SANDBOX PREVIEW PLAYBACK (Song List tab)
  // ---------------------------------------------------------------------------
  // Plays a preview song in an isolated Player without modifying the editor's
  // Sequence, Player, cursor or history.
  void playSandbox(std::unique_ptr<akseq::play::Player> player);
  // THE PREVIEW THROUGH THE TARGET'S OWN ENGINE (docs/189 P5; user, 2026-11-16: "the preview and sequencer music should
  // be the same, we shouldn't be using the old engine"). A Song List row builds the same hub plan and the same
  // play::Renderer the sequencer uses and hands it here; a null renderer stops the preview. `label` is what the surfaces
  // report (never a Player name when an engine is sounding). `loopStartTick`/`loopEndTick` are the plan's own loop marks
  // (the session engine wraps at exactly these; 0/0 wraps the whole length — the session's own rule for a song
  // with no marked range — all under the transport's loop toggle, `sdspLoopRequested_`, exactly as the session
  // is governed). A NEGATIVE `loopEndTick` plays once and never wraps: a sample audition is not a song row.
  void playSandboxRenderer(std::unique_ptr<akseq::play::Renderer> renderer, std::string label,
                           unsigned sampleRate, double tempoBpm = 0.0,
                           std::int32_t loopStartTick = 0, std::int32_t loopEndTick = 0);
  // Hot-swap the Genesis bank on a currently playing sandbox GenesisRenderer without
  // restarting playback.  Returns false if no Genesis sandbox is currently playing.
  bool updateSandboxGenesisBankLive(const std::shared_ptr<const akseq::play::AkaoBank>& bank);
  [[nodiscard]] std::string sandboxRendererLabelForCheck() const;
  // The renderer preview's own facts for a check: its label, frames rendered, and the engine's counters.
  [[nodiscard]] std::string sandboxRendererReportForCheck() const;
  // HOW MANY TIMES the sandbox renderer wrapped at its loop brackets (the preview-parity check reads it: a
  // preview rendered past the loop end with the loop toggle on must have wrapped, not fallen silent).
  [[nodiscard]] std::uint32_t sandboxRendererWrapsForCheck() const {
    return sandboxRendererWraps_.load(std::memory_order_relaxed);
  }
  // THE PER-SONG GC AUX KEY the preview's engine build reads (the loaded song reads the same key in
  // `buildSdspEngine`; a preview that answered a different key would audition a different effect).
  [[nodiscard]] const std::string& gcDocumentKeyForCheck() const noexcept { return gcDocumentKey_; }
  void stopSandbox();
  [[nodiscard]] bool isSandboxPlaying() const;
  [[nodiscard]] std::int32_t sandboxCurrentTick() const;
  // THE SANDBOX PREVIEW'S METER STATE, for the transport's hardware channel strip (the user, 2026-11-03:
  // "Is there a way to make the VU meters play when a song is previewing?").
  //
  // WHY THE STRIP NEEDS THIS AT ALL. The VU strip was fed exclusively from the editor's main Player
  // (`player_`): `voiceStatus`/`voiceLevel`/`soundingVoices` below are all that one. A Song List preview does
  // NOT play through that Player - it builds its own sandbox Player - and `previewPlaySong` pauses the main
  // transport first, so during an audition the strip was fed a paused Player and stayed dark. That is the
  // state the user asked about: meters that do not move while the only sound in the app is a preview.
  //
  // WHAT IT RETURNS. One snapshot of the sandbox Player's own published atomics - the mask of sounding voices,
  // the three level tables (envelope / channel volume / full volume), the track each voice serves in dynamic
  // allocation mode, and the allocator's policy and drop counter. It is the same data the strip already shows
  // for main playback, taken from the Player that is actually making the sound.
  //
  // GUI THREAD ONLY, AND DELIBERATELY LOCK-FREE. `sandboxPlayer_` is created, replaced and destroyed only by
  // the GUI thread (`playSandbox`/`stopSandbox` and the code that reaches them); the audio thread only ever
  // dereferences it while holding `sandboxMutex_`. Taking that mutex here would make the audio callback's
  // `try_lock` fail for a display refresh — and a failed try_lock means a skipped buffer, i.e. an audible gap
  // for a meter refresh. The values themselves are lock-free atomics written by the render thread, the same
  // contract the main Player's meter getters use. Returns the default (silent) snapshot when no preview is
  // playing, so a caller may compare it without checking `isSandboxPlaying()` first.
  struct SandboxMeterSnapshot {
    std::uint64_t sounding = 0;                 // one bit per hardware voice / tracker channel
    std::array<std::uint16_t, 64> adsr{};       // envelope level 0..32767 per voice/channel
    std::array<std::uint16_t, 64> volume{};     // channel-volume level per voice/channel
    std::array<std::uint16_t, 64> full{};       // full (post-ADSR x volume) level per voice/channel
    std::array<std::uint8_t, 64> track{};       // the track a voice serves; 0xFF = none (dynamic mode only)
    bool dynamicAllocation = false;             // the preview Player's allocator policy is LowestPriority
    std::uint32_t drops = 0;                    // notes the allocator could not place
  };
  [[nodiscard]] SandboxMeterSnapshot sandboxMeterSnapshot() const;
  [[nodiscard]] int sandboxPlayCount() const { return sandboxPlayCount_; }
  [[nodiscard]] int sandboxPeak() const {
    return sandboxPeak_.load(std::memory_order_relaxed);
  }
  // A CHECK HOOK: the rate the currently-playing sandbox preview was built at, or 0 when nothing is
  // playing. It exists because the preview Player is constructed by the caller, and a caller that hands it a
  // rate other than `audioSampleRate()` produces audio the device plays at the wrong speed. That is not a
  // hypothetical: the Song List preview hard-coded 48000 while the engine and device ran at the configured
  // rate (measured 2026-10-18: settings 44100 Hz, preview 48000 Hz, 8.84 % slow and flat), so the check that
  // verifies previews has to read the rate the preview actually renders at, not the rate it was supposed to.
  // Non-const because it takes the sandbox lock; a check calls it on the GUI thread.
  [[nodiscard]] unsigned sandboxSampleRate();
  [[nodiscard]] int sandboxVoiceCapacity() const;
  // A CHECK HOOK: render `frames` from the sandbox preview on the calling thread and return the peak
  // sample (0 when nothing is playing). It advances the preview, so the caller must be done with it.
  //
  // WHY THE COUNT AND THE PEAK ARE BOTH HERE. `sandboxPlayCount` proves a request REACHED `playSandbox`
  // (the wiring); `sandboxPeak` is filled by the device callback, and a headless check has no device - so
  // before this hook the only way to ask "did the preview produce AUDIO" was to infer it from
  // `isSandboxPlaying`, which is true for a Player whose bank resolves to silence too. The audition slot
  // has exactly the same pair (`auditionCount` / `auditionPeak`) and the mapping modal's gated check is
  // the precedent; this is the sandbox's version of it. The user's report - "FF8 and FF9 music previewing
  // in the song list ... are not previewing music" - is a silence report, so the check that verifies the
  // fix has to measure sound, not a flag.
  [[nodiscard]] int debugRenderSandboxPeak(int frames);
  // PER-CHANNEL ENERGY OF THE SANDBOX PREVIEW, for the songlist-preview gate: a preview that plays the
  // stereo pair's right half only is audible in the peak check but wrong, and the user's report was
  // exactly that ("all I can hear is the right channel"). Renders `frames` and sums |L| and |R|.
  void debugRenderSandboxChannels(int frames, double* leftEnergy, double* rightEnergy);
  // WHAT THE SANDBOX WAS BUILT AS, from the Player itself (polyphonic=, spu2=), so a check can fail when
  // the preview forgot the source material flags rather than only when it is silent.
  [[nodiscard]] std::string debugSandboxSession();
  // A CHECK HOOK: what the sandbox preview's Player says about its effects ("snesEcho[...] psxReverb[...]"),
  // or "(no sandbox player)". The preview Player is constructed by the shell, so this is how a check tells
  // "the model carries no echo" apart from "the echo is present but never audible" - the user's "the preview
  // sandbox ... is not playing the echo" report needs those separated before a fix is chosen.
  [[nodiscard]] std::string debugSandboxEffectsSummary();
  // A CHECK HOOK: the tempo the sandbox preview's Player actually plays at, at tick 0. The Song List
  // effect rows are standalone SFX whose driver ignores the stream tempo; without the bridge's fixed
  // period the audition honoured the composer default and played ~16% slow. This reads the Player's
  // own tempo map, so a check fails when the preview's bridge option is missing rather than when a
  // number in the test is wrong.
  [[nodiscard]] double debugSandboxBpm();
  // A CHECK HOOK: the CHANNEL-ALLOCATION POLICY the currently-playing sandbox preview's Player was built
  // with ("OneToOne" / "LowestPriority"), or "(no sandbox player)". The preview Player is constructed by
  // the shell from the SELECTED output driver, so this is how a check proves the selection reached the
  // Player's allocator instead of being a label on a combo box: the output driver IS its allocation policy
  // (docs/83 §3), and FF8/FF9 targets must preview with the dynamic, staggered voice assignment.
  [[nodiscard]] std::string debugSandboxAllocation();
  // A CHECK HOOK: how many tracks the sandbox Player runs (the one-to-one signal clipped to the target's
  // hardware voice count), so "SNES music is eight voices, not twenty-four" is a number.
  [[nodiscard]] int debugSandboxVoiceCount();
  // A CHECK HOOK: the bank row a program resolves to in the sandbox preview's Player, or -1 when
  // no sandbox Player exists. Used to prove the Song List preview received the same bridged bank
  // mapping as the session (a remapped SNESMOD kick program must reach the actual kick row).
  [[nodiscard]] int debugSandboxArticulationRowForProgram(int program);
  // The same three for the LOADED song's Player, plus a bounded render so the effect account can be read
  // after the music has actually been through the mixer (the user's driver-fidelity report is about loaded
  // playback as much as about the preview):
  //   * `debugLiveAllocation` - the Player's own policy, "OneToOne"/"LowestPriority";
  //   * `debugLiveVoiceCount` - the tracks the Player runs after the target's hardware-voice clamp;
  //   * `debugRenderLivePeak` - render `frames` on THIS thread and return the peak, or -1 when the transport
  //     is playing/ringing (the device thread owns the Player then, and a check must never race it).
  [[nodiscard]] std::string debugLiveAllocation() const;
  [[nodiscard]] int debugLiveVoiceCount() const;
  // The hardware voice count the loaded Player was built with (the target's budget.channels; 8 for a SNES
  // target). Read separately from the Player's track count so "one voice per track OVER EIGHT VOICES" can
  // be asserted as two independent numbers.
  [[nodiscard]] unsigned debugLiveHardwareVoices() const noexcept { return hardwareVoices_; }
  [[nodiscard]] int debugRenderLivePeak(int frames);
  // WHAT THE TARGET BAKE DID for the loaded Player ("bake=off target=ff7 source=ff7", or the report's counts
  // and the prepared track count). Read by a check so an unbaked reload cannot masquerade as a baked one.
  [[nodiscard]] std::string debugLiveBakeSummary() const;
  // The same for the loaded song's Player, so a preview can be compared with the transport that plays it.
  [[nodiscard]] std::string debugLiveEffectsSummary() const;
  // HOW A SONG WITH MORE TRACKS THAN THE TARGET HAS VOICES WAS FOLDED FOR PLAYBACK (empty when it fit).
  // The S-DSP sounds eight voices, so a 16-track converted song is merged onto eight channels before the
  // Player is built (codec::akao::consolidateTracks) - the music stays audible and the sequencer sounds
  // like the selected driver instead of going silent on tracks 9+. The editor model is untouched.
  [[nodiscard]] std::string debugLiveFoldSummary() const { return foldReport_; }
  [[nodiscard]] int liveGainOfTrack(std::size_t track) const noexcept {
    return player_ ? player_->liveGainOfTrack(track) : -1;
  }
  [[nodiscard]] int livePanOfTrack(std::size_t track) const noexcept {
    return player_ ? player_->livePanOfTrack(track) : -1;
  }
  // WHETHER AN AUDITION IS STILL SOUNDING, AND HOW MANY HAVE BEEN STARTED. The count exists so a headless
  // check can prove the WIRING — that a click reaches this call in the shipped path — rather than only the
  // mechanism, which is the distinction AGENTS.md §5 records being got wrong here before.
  [[nodiscard]] bool auditionActive() const { return auditionActive_.load(std::memory_order_relaxed); }
  [[nodiscard]] int auditionCount() const { return auditionCount_; }
  [[nodiscard]] int lastAuditionProgram() const { return lastAuditionProgram_; }
  [[nodiscard]] int lastAuditionKey() const { return lastAuditionKey_; }
  // THE PEAK SAMPLE OF THE LAST AUDITION SLOT, 0..32767.
  //
  // The count above proves a click REACHED this call; this proves the call produced AUDIO. A note rendered
  // through a bank that resolves to nothing — the failure the Win32 shell's "no sample" path exists for —
  // would leave every other check green and the key silent, which is the exact shape of defect the user
  // reported about the piano roll. The peak is taken while the slot is built, on the UI thread.
  [[nodiscard]] int auditionPeak() const { return auditionPeak_; }
  [[nodiscard]] std::vector<std::int16_t> debugAuditionPcmForCheck() {
    std::lock_guard<std::mutex> lock(auditionMutex_);
    return auditionPcm_;
  }
  // HOW MUCH AUDIO IS STILL AHEAD OF THE CURSOR, and how many stops handed over to a reverb tail. Read by the
  // mapping modal's gated check so "it rings out on stop" is a number rather than a claim about a speaker; public
  // for the same reason `auditionPeak` is.
  [[nodiscard]] long long auditionTailEnergy();
  [[nodiscard]] int auditionRingOuts() const { return auditionRingOuts_; }
  // A CHECK HOOK, inert unless AKSEQ_AUDITION_FLAG_CHECK is set: consume the audition exactly as the device
  // callback would, so the key-off can be tested at a cursor a REAL session would have. Without it every headless
  // stop happens at frame 0 — there is no device thread to move the cursor — and "does the release work where
  // the user's finger stops" goes unanswered.
  void debugAdvanceAudition(int frames);

  // ---------------------------------------------------------------------------------------------------------
  // A SIMULATED DEVICE, SO AN AUDIO DEFECT CAN BE MEASURED (AGENTS.md §5)
  // ---------------------------------------------------------------------------------------------------------
  //
  // WHY THIS EXISTS. The click the user reported on every note or effect edit — "the entire song clicks" — is
  // produced by the DEVICE CALLBACK's seam: the edit used to stop the stream and start it again. A check that
  // reads flags can never see that; only the PCM can. `renderForDevice` is already public because the device
  // callback is a free function, so these calls let a check BE the device for the length of one measurement:
  // it stops the real stream, runs its own render loop, and keeps every buffer it produced.
  //
  // The loop brackets each pass with `debugSimRenderBegin` / `debugSimRenderEnd` and calls `renderForDevice`
  // between them, exactly as the backend does. `stopAudio()` then waits for a pass to leave, just as the real
  // backend joins its thread, so `load`'s stop/start and reload paths behave against the simulation the way
  // they do against hardware. Nothing in the product calls these; every one is inert until
  // `debugAttachSimulatedDevice` runs, and `deviceRunning()` reports the simulation as a running device so
  // the UI-side request paths keep their real-device behaviour (no render from the UI thread).
  void debugAttachSimulatedDevice();   // stops the real stream first, then stands in for it
  void debugDetachSimulatedDevice();
  [[nodiscard]] bool debugSimulatedDevice() const { return simDevice_.load(std::memory_order_relaxed); }
  // HOW OFTEN THE STREAM WAS STOPPED, and how often the simulated device found it stopped. Two counters because
  // "the reload stops the device" and "the check's loop sees the stop" are different facts, and a measurement
  // that conflates them can report a clean seam while the audio was cut.
  [[nodiscard]] int debugStopAudioCalls() const { return debugStopAudioCalls_.load(std::memory_order_relaxed); }
  [[nodiscard]] int debugSimRefusals() const { return debugSimRefusals_.load(std::memory_order_relaxed); }
  // False while a stop is being simulated: the check's loop must idle for that pass, exactly as the real
  // device thread does between `stop()` and the next `start()`.
  bool debugSimRenderBegin();
  void debugSimRenderEnd();

  // PUBLIC because the device callback is a free function and has to name the type. It is not part of the
  // intended API, which is what this comment is for.
  //
  // The callback target holds the Playback for the paused flag AND the Player to render, which is why it
  // is a POD rather than the bare `Player*` the first version passed: given only a Player there was
  // nothing to ask whether we were paused, so `playing_` was written in four places and read in NONE —
  // pause stopped nothing, kept the audio playing, and let the cursor run on behind it.
  struct RenderTarget {
    Playback* self = nullptr;
    akseq::play::Player* player = nullptr;
  };
  // Called by the device callback.
  void renderForDevice(std::int16_t* interleaved, std::size_t frames);
  // True while a pause or stop is ringing out, on either render path (the Player's tail or the native
  // engine's). The UI uses it so the playhead does not advance during the tail — the music has stopped
  // even though the reverb has not.
  [[nodiscard]] bool tailRinging() const {
    return tailActive_.load(std::memory_order_relaxed) ||
           sdspTailActive_.load(std::memory_order_relaxed);
  }

 private:
  void startAudio();
  // THE ENGINE IS BUILT FROM THE DOCUMENT ARGUMENT (the caller's own sequence), not from the bridged playback
  // copy: the hub projection dispatches on the DOCUMENT's source family, exactly as the session probe does.
  void buildSdspEngine(const akseq::codec::akao::Sequence& seq, std::uint64_t startFrame,
                       const akseq::edit::NoteVelocities* velocities = nullptr);
  // THE TRANSIENT STATE A FRESHLY BUILT ENGINE STARTS WITH: the mixer's mute/solo mask AND the transport's
  // reverb bypass/solo (2026-11-15: an engine built while the reverb was bypassed still sounded the echo).
  // Called once per engine install in `buildSdspEngine`, and by `setMutedMask`/`setReverb*` for the live one.
  void pushTransientStateToEngine();
  // THE LIVE ENGINE BLOCK (docs/189 P3c-3 part 2b): render one device period through the engine, applying the
  // pending seek request and the loop wrap, and mixing the metronome/audition the Player path mixes. Returns
  // false only for a buffer larger than the engine scratch (a NAMED fall-through to the Player for that buffer).
  bool renderSdspBlock(std::int16_t* interleaved, std::size_t frames, bool allowLoop = true,
                       std::int64_t fadeRemaining = -1, std::int64_t fadeTotal = 0);
  void beginSdspTail(bool rewind);
  void sdspSeekToFrame(std::uint64_t frame);
  [[nodiscard]] std::uint64_t sdspFrameAtTick(std::int32_t tick) const;
  void stopAudio();
  // True when a real device callback is running. The UI-side request methods must NOT call
  // Player::render when it is: the callback is already inside render on the device thread and Player is
  // not thread-safe (UI-03). With no device (headless checks) the request is drained here instead.
  [[nodiscard]] bool deviceRunning() const;
  // Mix the audition slot into an already-rendered buffer. Called on the device thread from EVERY branch of
  // `renderForDevice`, so a click is heard whether the transport is playing, ringing out after a pause, or
  // stopped. Non-blocking: see the try-lock note on `playAudition`.
  void mixAudition(std::int16_t* interleaved, std::size_t frames) noexcept;
  void mixAuditionPcm(std::int16_t* interleaved, std::size_t frames) noexcept;
  void mixSandboxAudition(std::int16_t* interleaved, std::size_t frames) noexcept;
  // Start the ring-out: key everything off and let the voices and the reverb decay INTO THE OUTPUT for
  // `kTailSeconds`. The tail is heard, not computed and discarded — the first version made that mistake
  // and it was audibly identical to a hard cut.
  void beginTail();
  // THE RING-OUT WINDOW, shared by pause and stop on BOTH render paths. The output is faded to silence
  // across this window (a raised cosine), so the response is bounded by the window instead of by the
  // instrument's release: the previous 1.2 s let a long (or zero-rate) release stay at full level and was
  // the user's "a bit of a delay when a user clicks pause". 250 ms still lets the release and its reverb
  // be heard before the fade reaches zero.
  static constexpr double kTailSeconds = 0.25;
  // The window length the active tail fades over (frames). Written when a tail begins, read by the
  // audio callback — the fade's 1.0 comes from the frame count, never from a wall clock.
  std::atomic<std::int64_t> tailFadeFrames_{0};

  // Guards the transport state across threads: the UI writes it, the device thread reads it every callback.
  std::atomic<bool> playing_{false};
  // Ring-out state. `tailFramesLeft_` is decremented by the device thread; when it reaches zero the
  // callback restores the song's own mute mask and goes quiet.
  std::atomic<bool> tailActive_{false};
  std::atomic<std::int64_t> tailFramesLeft_{0};
  std::atomic<bool> pendingRewind_{false};
  // UI-13: written on the device thread, read by the UI/MCP. All the sibling state in this class is atomic;
  // these three were the exceptions, and a compiler is entitled to cache a plain field across the loop.
  std::atomic<std::uint64_t> savedMuteMask_{0};
  // Where the user paused. The tail advances the Player's own frame cursor while it rings, so resume has to
  // seek back here or a pause at 1.3s would come back at 2.5s.
  std::int32_t heldTick_ = 0;
  // WHERE THE LAST STOP LANDED. stop() sets it to 0, stopAt() to the tick it was given, and
  // stoppedTick() reports it — because the Player's own frame cursor is not advanced until a render
  // applies the seek, and a headless run has none.
  std::int32_t landedTick_ = 0;
  // What the PLAYHEAD shows while a ring-out runs. Separate from `heldTick_` because they answer different
  // questions: `heldTick_` is where playback must resume from, `tailHeldTick_` is what the cursor must show
  // — and a STOP ring-out shows 0 while resuming must start from 0 too, whereas a PAUSE ring-out shows the
  // pause point and resumes there. Captured when the tail begins, because `stop()` clears `heldTick_`.
  std::int32_t tailHeldTick_ = 0;
  // TRUE FROM A STOP UNTIL THE NEXT PLAY, and it is what the reported position is measured against.
  //
  // A stopped transport is at zero by definition — that is what stop means — so the readout says so rather
  // than reporting the Player's internal cursor. That cursor is not zero during a ring-out (the tail has to
  // advance it to decay the reverb) and was not zero after one either, because the rewind is a request the
  // render thread applies and its timing relative to the last tail frame turned out to be fragile: four
  // separate attempts to have the request land left the transport reporting the tail's end. Making the
  // transport's own state authoritative removes the dependency instead of tuning it.
  bool stopped_ = true;
  RenderTarget renderTarget_;

  // ---- THE SEAMLESS RELOAD'S HANDSHAKE (a model edit while the song is playing) -------------------------
  //
  // `load` publishes the incoming Player and waits; the render thread finishes the current buffer with the
  // outgoing Player while rendering the incoming one alongside it into `crossfadeScratch_`, blends the two,
  // and only then swaps `renderTarget_.player`. `swapDone_` is the acknowledgement that the outgoing Player is
  // no longer being rendered, which is what lets `load` destroy it without a use-after-free on the device
  // thread — the same guarantee `stopAudio()` used to give by stopping the stream entirely.
  std::atomic<akseq::play::Player*> pendingSwapPlayer_{nullptr};
  std::atomic<bool> swapDone_{false};
  // WHETHER THE INCOMING PLAYER MAY TAKE OVER THE OUTGOING ONE'S SOUNDING STATE, published with the pointer.
  // An edit does (the song is the same performance); a driver/target/bank change does not.
  std::atomic<bool> pendingCarryState_{false};
  // THE INCOMING PLAYER'S BUFFER FOR THE BLEND. Allocated by `load` BEFORE the pointer is published: the device
  // callback may not allocate (audio_output.h's threading rules). 16384 frames is far above any device period
  // this engine asks for; a period larger than that is swapped without a blend rather than failing silently.
  static constexpr std::size_t kCrossfadeScratchFrames = 16384;
  std::vector<std::int16_t> crossfadeScratch_;  // kCrossfadeScratchFrames * 2 samples
  bool lastLoadSeamless_ = false;               // UI thread only

  // ---- THE SIMULATED DEVICE (see the public block above; inert until a check attaches) ------------------
  std::atomic<bool> simDevice_{false};
  std::atomic<bool> simStopping_{false};
  std::atomic<int> simInsideRender_{0};
  std::atomic<int> debugStopAudioCalls_{0};
  std::atomic<int> debugSimRefusals_{0};

  // `displayTickSmooth`'s anchor: the frame cursor and clock reading of the last call. UI-thread only
  // (the play timer and the headless checks), so plain fields; `interpClock_` runs from construction.
  QElapsedTimer interpClock_;
  bool interpAnchored_ = false;
  double interpAnchorFrames_ = 0.0;
  qint64 interpAnchorNs_ = 0;

  std::unique_ptr<akseq::audio::AudioOutput> output_;
  // The stream's configuration, from the Preferences pane. `audioRate_` is the resolved render rate
  // (see `setAudioOutput`); it is the number BOTH the Player and the device are given.
  akseq::audio::AudioOutputDesc audioDesc_;
  unsigned audioRate_ = 48000;
  std::shared_ptr<const akseq::play::AkaoBank> bank_;
  // THE N64 TARGET'S OWN MATERIAL AND AL AUX BUS FACTS (docs/189 189.18): set by `load` from the N64 import, consumed by
  // the native N64 engine build. nullptr/-1 on every other family, where they are never read.
  std::shared_ptr<const akseq::codec::n64::N64NativeBank> n64NativeBank_;
  // THE GC ENGINE'S MATERIAL (2026-11-14): set by `load` from the GC import, consumed by the GC engine build.
  // nullptr on every other family, where it is never read.
  std::shared_ptr<const akseq::play::GcNativeMaterial> gcNativeMaterial_;
  int n64ReverbSystem_ = -1;
  // THE SOURCE'S NOTE POOL (docs/200 §200.9): OoT/MM 24, everything else 16. The N64 renderer is sized from it so
  // an OoT song keeps the eight notes the game's spec gives it instead of stealing them.
  int n64NotePoolSize_ = 16;
  int n64ReverbPreset_ = -1;
  std::optional<akseq::play::N64ReverbParameters> n64ReverbParams_;
  std::vector<akseq::play::N64RendererConfig::FilterMove> n64FilterMoves_;
  std::vector<akseq::play::N64RendererConfig::PriorityMove> n64PriorityMoves_;
  std::shared_ptr<const akseq::codec::n64::ConkerFxParameters> conkerAuxBus_;
  // Set by `load`: true when the bank was handed in rather than found, so `bankWasOverridden()` can answer
  // without a caller having to remember which call site it used.
  bool bankOverridden_ = false;
  std::unique_ptr<akseq::play::Player> player_;
  // The Markers-tab policy as the USER asked for it (docs/175 WP-H). Empty = no explicit request yet, so
  // every load uses the source-family default `applySourcePitchPolicy` writes.
  std::optional<bool> followSongLoopsRequested_;
  std::vector<std::uint8_t> image_;
  std::vector<std::uint8_t> sdspAram_;  // the .spc snapshot's ARAM (docs/189 P3c-3); empty when not captured
  int sdspDirectoryPage_ = -1;          // its DSP DIR register, 0xFF page
  std::vector<std::uint8_t> sdspDspRegisters_;  // the snapshot's 128 DSP registers (PMON lives at $2D)
  std::string gcDocumentKey_;
  std::string sdspEngineRefusal_;  // named reason the engine path is inactive (docs/189 P4)
  std::string sdspEngineBuildSummary_;  // what the LOAD-BUILT engine resolved, for the probe's diagnostics
  // True when the running engine's plan came from the authoritative hub carrier (docs/158 D158-4), so the probe plans
  // the same source instead of re-projecting a document the engine deliberately ignored.
  bool sdspPlanFromCarrier_ = false;
  // THE HUB AUTHORITY FOR ONE LOAD (docs/189 E+D): `pendingHubOverride_` is set by the shell before a load;
  // `hubOverride_` holds it while `buildSdspEngine` runs, then both are cleared so it cannot leak into a later session.
  std::optional<akseq::hub::HubScore> pendingHubOverride_;
  std::optional<akseq::hub::HubScore> hubOverride_;
  std::unique_ptr<akseq::play::Renderer> sdspEngine_;  // built at load when the session has SPC material
  std::uint64_t sdspEngineFrames_ = 0;                  // frames rendered through it (render thread only)
  std::atomic<bool> sdspRendererActive_{false};         // the live callback renders the engine, not the Player
  std::atomic<std::int64_t> sdspFrames_{0};             // UI-thread mirror of sdspEngineFrames_
  std::atomic<std::int32_t> sdspSeekTick_{-1};          // a seek request the render thread applies, like the Player's
  std::vector<float> sdspScratchLeft_;                  // scratch for one device period (no allocation in the callback)
  std::vector<float> sdspScratchRight_;
  std::vector<std::int16_t> sdspScratchInterleaved_;
  SdspAramUsage sdspAramUsage_{};
  // THE VU STRIP'S ENGINE-PATH STATE (docs/189 P3c-3 part 3): published from the render thread after each block,
  // so `voiceStatus`/`voiceLevel`/`soundingVoices` answer with the engine's own voices while it is the renderer.
  std::atomic<std::uint64_t> sdspSoundingMask_{0};
  std::array<std::atomic<std::uint16_t>, 64> sdspVoiceLevels_{};
  std::array<std::atomic<std::uint8_t>, 64> sdspVoiceTracks_{};
  std::atomic<std::uint16_t> sdspActiveVirtualVoices_{0};
  std::atomic<std::uint16_t> sdspVirtualVoiceCapacity_{0};
  std::atomic<bool> sdspLoopRequested_{true};
  std::atomic<bool> sdspFollowSongLoops_{true};
  std::int32_t sdspLoopStartTick_{0};
  std::int32_t sdspLoopEndTick_{0};
  std::atomic<bool> sdspFinished_{false};
  std::atomic<bool> sdspOneShot_{false};
  std::atomic<bool> sdspOneShotReleased_{false};
  std::atomic<bool> sandboxOneShotReleased_{false};
  std::atomic<std::uint32_t> sdspDropped_{0};
  // THE RING-OUT TAIL (docs/189 P3c-3 part 4): pause/stop key off every engine voice and keep rendering the release
  // for kTailSeconds, exactly the window the Player path rings its reverb out for. A stop's rewind is deferred until
  // the tail window closes, as the Player path does.
  std::atomic<bool> sdspTailActive_{false};
  std::atomic<std::int64_t> sdspTailFramesLeft_{0};
  std::atomic<bool> sdspTailRewind_{false};
  std::atomic<std::int32_t> sdspTailRewindTick_{-1};
  // ---- the audition slot -------------------------------------------------------------------------
  //
  // ONE BUFFER, NOT A RING. A click replaces whatever was sounding: the user is asking to hear THIS key,
  // and a queue would play the previous note first. The UI thread publishes the whole buffer under
  // `auditionMutex_` and then points the cursor at its start, so the device thread can never see a
  // half-written note.
  std::mutex auditionMutex_;
  std::vector<std::int16_t> auditionPcm_;  // interleaved stereo, kAuditionFrames long
  // THE RING-OUT SLOT: the same note RELEASED EARLY, so its reverb decays through the rest of the buffer. A stop
  // hands over to this buffer's tail instead of fading the sustain away, because the reverb is the thing the
  // user is listening to — *"the output preview when playing the reverb needs to ring out when a user hits
  // stop"* — and a 1/8 s fade deletes exactly that. `auditionRingOutStart_` is the frame where the note is
  // already released, so the handover never re-strikes it.
  std::vector<std::int16_t> auditionRingOutPcm_;
  std::size_t auditionRingOutStart_ = 0;
  int auditionReverb_ = -1;  // the preset this audition plays through; < 0 means a dry audition
  int auditionRingOuts_ = 0;  // stops that handed over to the tail: UI thread only, for the gated check
  // AUDIT UI-04, the off-thread half. The key-off re-render used to run on the GUI thread; it now runs on a
  // cancellable detached worker and the DEVICE thread adopts the finished buffer here. Guarded by
  // auditionMutex_; discarding a superseded job sets `cancelled` and drops the handle without blocking the
  // UI thread (unlike `~std::future()` from `std::async`).
  std::shared_ptr<AuditionAsyncJob> auditionKeyOffJob_;
  std::size_t auditionKeyOffRewind_ = 0;  // frames to rewind from the live cursor when the buffer is adopted
  // THE HELD-NOTE EXTENSION: the source/renderer are kept for every audition (not only a reverb one),
  // and the device thread adopts a longer buffer when the worker finishes. `auditionReleaseStarted_`
  // stops an in-flight extension from overwriting the key-off buffer.
  std::shared_ptr<const AuditionRenderFn> auditionRenderer_;
  std::shared_ptr<AuditionAsyncJob> auditionExtendJob_;
  bool auditionReleaseStarted_ = false;
  // THE AUDITION'S OWN SOURCE, kept so that a stop can be a real KEY OFF rather than a buffer swap: the same
  // sequence is re-rendered with its note released exactly at the cursor, which reproduces the voice's release
  // and the reverb's decay from the true state. The user: *"leave the channel active, and treat the play and stop
  // as key on and key off."*
  akseq::codec::akao::Sequence auditionSource_;
  bool hasAuditionSource_ = false;
  std::shared_ptr<const akseq::play::AkaoBank> auditionBank_;
  std::vector<std::uint8_t> auditionImage_;
  int auditionSampleRate_ = 44100;
  bool auditionUsedN64_ = false;
  int auditionDirectArticulation_ = -1;
  std::shared_ptr<const akseq::codec::n64::N64NativeBank> auditionN64Bank_;
  int auditionN64System_ = 0;
  int auditionN64Preset_ = -1;
  std::optional<akseq::play::N64ReverbParameters> auditionN64Params_;
  float auditionN64SendGain_ = 1.0f;
  // HOW MUCH AUDIO IS STILL AHEAD OF THE CURSOR, for the gated check that a stop with a reverb rings out instead
  // of going silent: a number, rather than a claim about a speaker.
  //
  // (Declared PUBLIC because the mapping modal's gated check reads it, the same way it reads `auditionPeak`.)
  std::size_t auditionPos_ = 0;            // the device thread's cursor, guarded by the mutex
  std::atomic<bool> auditionActive_{false};
  // THE METRONOME's decoded sounds, at `audioRate_`, interleaved stereo. Written once by the UI thread before any click
  // exists and read only by the device thread afterwards.
  std::vector<std::int16_t> metronomePcm_[kMetronomeSoundCount];
  bool metronomeLoaded_ = false;
  std::string metronomeLoadFolder_;
  std::atomic<int> metronomePending_{-1};   // the sound the UI asked for, -1 when none (the self-test's path)
  std::atomic<bool> metronomeEnabled_{false};
  std::atomic<bool> metronomeStopRequested_{false};
  akseq::ui::MetronomeSoundSet metronomeSoundSet_ = akseq::ui::MetronomeSoundSet::Nostalgic;
  std::atomic<int> metronomeTicksPerBeat_{48};
  std::atomic<int> metronomeBeatsPerMeasure_{4};
  // DEVICE THREAD ONLY: the frame inside the CURRENT buffer where the click starts, when a beat was placed in this
  // buffer rather than by the UI.
  std::size_t metronomeStartFrame_ = 0;
  // Schedule the beats that fall inside this buffer, at their exact frames.
  void scheduleMetronome(const std::uint64_t framesBefore, std::size_t frames) noexcept;
  std::atomic<int> metronomeClickCount_{0}; // started clicks
  // DEVICE THREAD ONLY: which buffer is playing and how far into it, in frames.
  int metronomePlaying_ = -1;
  std::size_t metronomePos_ = 0;
  void mixMetronome(std::int16_t* interleaved, std::size_t frames) noexcept;

  int auditionCount_ = 0;       // UI thread only
  int lastAuditionProgram_ = 0;  // UI thread only, for the headless check's verdict line
  int lastAuditionKey_ = 0;
  std::array<std::uint8_t, 8> lastAuditionAdsr_{};
  bool hasAuditionAdsr_ = false;
  int auditionPeak_ = 0;  // the last slot's peak sample, so "it played" can be told from "it was silent"
  bool sustainEnabled_ = true;
  bool reverbBypassed_ = false;
  bool reverbSoloed_ = false;
  int reverbWet_ = 100;
  // The session driver's channel-allocation policy, applied to the Player on the next load (docs/83 §3).
  akseq::config::ChannelAllocation allocation_ = akseq::config::ChannelAllocation::OneToOne;
  bool reservedVoiceCursor_ = false;
  unsigned hardwareVoices_ = 0;
  // THE TARGET THE SESSION IS PREPARING PLAYBACK FOR, and the provenance of the loaded document. Written
  // by the shell from the output-target resolution, READ IN `load` (the one funnel every load path goes
  // through), never by the editor.
  std::string playbackTargetDriverId_ = "ff7";
  std::string playbackSourceDriverId_ = "ff7";
  std::optional<akseq::codec::snes::NinSpcTargetOptions> ninSpcBridge_;
  std::vector<std::string> ninspcBridgeTally_;
  std::optional<akseq::codec::snes::SuzukiTargetOptions> suzukiBridge_;
  std::vector<std::string> suzukiBridgeTally_;
  std::optional<akseq::codec::snes::LufiaTargetOptions> lufiaBridge_;
  std::vector<std::string> lufiaBridgeTally_;
  std::optional<akseq::codec::snes::Mmx2TargetOptions> mmx2Bridge_;
  std::vector<std::string> mmx2BridgeTally_;
  std::optional<akseq::codec::snes::KonamiSnesTargetOptions> konamiSnesBridge_;
  std::vector<std::string> konamiSnesBridgeTally_;
  std::optional<akseq::codec::snes::SnesModTargetOptions> snesModBridge_;
  std::vector<std::string> snesModBridgeTally_;
  // THE PREPARED COPY HANDED TO THE PLAYER, when the target needed one (a SNES writer). Null for
  // ff7/ff8/ff9, whose Player is built from the caller's sequence exactly as before - that is what keeps
  // the PS1 paths byte-identical.
  std::shared_ptr<const akseq::codec::akao::Sequence> playbackSequence_;
  // WHETHER `playbackSequence_` CAME FROM A SOURCE-BYTE BRIDGE (N-SPC / Suzuki / Lufia; 2026-11-15). Those bridges
  // produce the AKAO-shaped approximation the PS1 Player can walk, NOT the document: the native S-DSP engine must
  // keep projecting the session's own source-byte model (the one the Song List preview projects), or a loaded song
  // and its own preview disagree. A bake/velocity copy leaves this false and keeps the prepared-copy route.
  bool bridgedPlaybackCopy_ = false;
  // The prepared copy BEFORE the velocity transform (see the getter above): kept so an export whose writer
  // differs from the session's output target can re-prepare the velocity law for the writer it will use.
  std::shared_ptr<const akseq::codec::akao::Sequence> playbackSequenceBeforeVelocity_;
  // THE PER-NOTE VELOCITY TABLE THIS SESSION IS PLAYING (docs/138 §4.6). Null or empty means "no velocity
  // extension", so `load` hands the caller's sequence through unchanged. Set by the shell when an IT song
  // is opened and on every velocity edit; the expanded copy is built in `load`, never here, because the
  // table is UI-thread state and the expansion is per-load.
  std::shared_ptr<const akseq::edit::NoteVelocities> noteVelocities_;
  std::shared_ptr<const akseq::play::AkaoBank> bakedBank_;
  std::shared_ptr<const akseq::play::AkaoBank> bridgedPlaybackBank_;
  akseq::play::TargetBakeReport bakeReport_;
  std::string foldReport_;
  std::uint64_t mutedMask_ = 0;
  std::array<int, 64> mixerGain_{};
  std::array<int, 64> mixerPan_{};
  std::string status_ = "audio not started";
  std::string bankName_ = "preview";
  // The loop bounds as the Player has them, copied at load. Zero/zero means "no loop", which is what
  // `hasLoop()` reports too.
  std::int32_t loopStartTick_ = 0;
  std::int32_t loopEndTick_ = 0;
  // The Player's own unrolled events, taken once at load. Held here rather than reached through the
  // Player on demand, because the render thread is walking that same object and the views want the
  // timeline on every paint.
  akseq::play::ExpandedTimeline musicTimeline_;
  bool hasTimeline_ = false;

  // Sandbox playback state
  mutable std::mutex sandboxMutex_;  // mutable: the renderer sandbox read-only checks take it
  std::unique_ptr<akseq::play::Player> sandboxPlayer_;
  // THE RENDERER SANDBOX: the preview's own engine and its label, guarded by `sandboxMutex_` with the Player slot.
  std::unique_ptr<akseq::play::Renderer> sandboxRenderer_;
  std::string sandboxRendererLabel_;
  unsigned sandboxRendererSampleRate_ = 0;
  double sandboxRendererTempoBpm_ = 0.0;  // the plan's own tempo, so the readout matches what the engine plays
  std::atomic<std::uint64_t> sandboxRendererFrames_{0};
  // The callback's float scratch (resized before the renderer is published, so the audio path never allocates).
  std::vector<float> sandboxRendererLeft_;
  std::vector<float> sandboxRendererRight_;
  // THE SANDBOX'S LOOP BRACKETS (the plan's own marks, set by playSandboxRenderer): the session engine wraps
  // at exactly these ticks when the loop toggle is on, and the preview does the same — the callback reads
  // `sdspLoopRequested_` for both.
  std::int32_t sandboxRendererLoopStartTick_ = 0;
  std::int32_t sandboxRendererLoopEndTick_ = 0;
  std::atomic<bool> sandboxPlaying_{false};
  // True when `sandboxRenderer_` holds a sample/instrument audition rather than a Song List song preview:
  // sample auditions mix over playing music inside `mixAudition()` instead of preempting `playing_`.
  std::atomic<bool> sandboxIsAudition_{false};
  int sandboxPlayCount_ = 0;
  std::atomic<int> sandboxPeak_{0};
  std::atomic<std::uint32_t> sandboxRendererWraps_{0};
};

}  // namespace akseq::ui
