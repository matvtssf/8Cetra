// akseq_debug_seams.h — the ONLY surface the in-app MCP server may use (docs/47 §2.4).
//
// WHY A SEAMS HEADER AT ALL. `akseq_mcp.cpp` is a transport: it parses JSON-RPC, marshals a job to the
// GUI thread and serializes a result. If it could reach into `MainWindow`'s widget tree it would grow a
// second, implicit copy of the shell's state model, and every UI change would become a change to the
// debug server. This header is the whole contract, copied from the reference implementation's
// `tracker_gui_seams.h` pattern (C:\BPS_Engine), for the same reason it was invented there: the seam is
// the product, and a seam with one implementation and one caller can be read in full.
//
// THE RULES THIS FILE ENCODES.
//
//  1. EVERY MEMBER IS CALLED ON THE GUI THREAD. The server marshals; the seam never has to think about
//     threads. It may therefore touch the live `Player`, the widgets, and anything else the shell owns,
//     because it runs on the thread that owns them (docs/03 §3.5).
//
//  2. NOTHING HERE ALLOCATES, LOCKS OR BLOCKS ON THE AUDIO PATH. No member is called from the render
//     callback; the callback writes into `Player`'s own preallocated trace rings, and this file only
//     READS them (from the GUI thread).
//
//  3. THE TRACE IS READ THROUGH THE PLAYER, NOT THROUGH A SECOND COPY. `Player::peekCues` /
//     `peekModulation` are the single source of truth (core/include/akseq/play/player.h), so a fix to
//     the trace is a fix to the tool. There is deliberately no shadow ring here.
//
//  4. A REFUSAL IS A REASON, NOT AN EMPTY SUCCESS. Every method that can fail fills `error` with a
//     sentence naming why — "no song is loaded", "the file is not a PSF" — because "returned nothing"
//     and "there is nothing" look identical to a caller and mean opposite things.
//
//  5. A BIG VALUE IS A HASH. Sample banks, decoded arrays and whole sequences are reported as sizes and
//     digests; the two places that return data (a paged event list, a trace window) are page-bounded.

#pragma once

#include "akseq/play/player.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace akseq::mcp {

// A JSON value the seam can produce. The server's serializer owns the encoding, so a seam returns the
// object's BODY (no enclosing braces) exactly as the reference implementation's tool handlers do — which
// keeps JSON escaping in one file instead of two.
using JsonBody = std::string;

// ---------------------------------------------------------------------------
// status: one call answers "what is playing and is the seam healthy"
// ---------------------------------------------------------------------------
struct StatusInfo {
  bool loaded = false;
  bool playing = false;
  bool paused = false;
  bool stopped = true;
  std::string path;          // the file as opened
  std::string displayName;   // the title the shell shows, if it has one
  std::string format;        // the registry's own generation name: "VERSION_1_0" | "SNES AKAO V3" |
                             // "SNES AKAO V4" | "NES import" | "unknown". Read from the driver registry
                             // rather than written per driver id, which is what stopped FF5 reporting
                             // "SNES V1" and a playing FF6 song reporting "unknown".
  std::string driverId;      // "ff7" | "ff4" | "ff5" | "nes" ...
  std::string bankName;      // "FF7 sample bank" | "preview" | the override's own label
  std::string audioStatus;   // the device's own sentence
  std::int32_t tick = 0;
  std::int32_t lastTick = 0;
  double seconds = 0.0;
  double totalSeconds = 0.0;
  std::uint64_t frames = 0;
  double bpm = 0.0;
  double secondsPerTick = 0.0;
  std::string meter;         // "4/4"
  int tracks = 0;
  bool hasLoop = false;
  bool looping = false;
  std::int32_t loopStartTick = 0;
  std::int32_t loopEndTick = 0;
  std::uint64_t loopCount = 0;
  int masterVolumePercent = 100;
  std::uint64_t mutedMask = 0;
  std::uint64_t soloMask = 0;
  bool traceRecording = false;  // whether the cue ring is live (false when the device is not rendering)
  std::uint64_t cuesRecorded = 0;
};

// ---------------------------------------------------------------------------
// snapshot: the transport plus per-track live state
// ---------------------------------------------------------------------------
struct TrackState {
  int index = 0;
  bool exists = false;
  int declaredProgram = 0;
  int soundingProgram = 0;
  int articulation = 0;
  int volume = 100;       // 0..127, the live gain
  int pan = 64;           // 0..127, 64 = centre
  int muteState = 0;      // 0 none, 1 muted, 2 soloed, 3 muted-by-another-track's-solo
  int transpose = 0;      // semitones, as the driver holds it
  int tuning = 0;         // sixteenths of a semitone
  int currentKey = -1;    // -1 when the track has no voice
  int voice = -1;         // the primary voice, -1 when unassigned
  int pitch = 0;          // that voice's pitch register
  int envelopeLevel = 0;  // 0..32767
  bool sounding = false;  // the voice's own `audible()` test
  bool hasOverlay = false;
  int overlayVoice = -1;
  int overlayArticulation = 0;
  bool hasAlternate = false;
  int alternateVoice = -1;
  int drumKit = -1;
  // Vibrato / tremolo as the RENDER holds them, not as the last cue asked for: `armed` is what is in
  // force, and a song whose 0xB4 was followed by 0xB6 reports armed = false.
  bool vibratoArmed = false;
  double vibratoRateHz = 0.0;
  double vibratoDepth = 0.0;
  bool tremoloArmed = false;
  double tremoloRateHz = 0.0;
  double tremoloDepth = 0.0;
  int adsrFields[8] = {0, 0, 0, 0, 0, 0, 0, 0};
};

struct SnapshotInfo {
  StatusInfo status;
  std::vector<TrackState> tracks;
  std::uint64_t soundingVoiceMask = 0;
};

// ---------------------------------------------------------------------------
// track: the decoded events, paged, with byte offsets
// ---------------------------------------------------------------------------
struct EventInfo {
  std::uint32_t offset = 0;
  std::int32_t tick = 0;
  std::uint8_t opcode = 0;
  std::string mnemonic;
  int category = 0;
  int key = 0;
  int duration = 0;
  int deltaTime = 0;
};

struct TrackInfo {
  int index = 0;
  int trackCount = 0;
  std::uint32_t offset = 0;
  std::int32_t endTick = 0;
  bool reachedEnd = false;
  bool loops = false;
  std::uint32_t loopPoint = 0;
  std::size_t eventCount = 0;
  std::size_t from = 0;
  std::vector<EventInfo> events;
  TrackState state;
};

// A trace window. `skipped` is records that aged out of the ring and is REPORTED rather than dropped
// (docs/47 §3.1) — the caller can always tell "nothing happened" from "you missed it".
//
// `from` AND `to` ARE THE SEQUENCE NUMBERS OF THE RETURNED RECORDS — the half-open range [from, to) — so a
// caller can prove CONTIGUITY between two reads without relying on the records' content. That matters
// because cue content is not unique: thousands of cues in a song share (frame, track, kind, operands), so
// "the second window's records did not appear in the first" is not a usable test, while "the second read
// began exactly where the first ended" is. `to` equals `nextSince`.
struct CueWindow {
  std::vector<akseq::play::Player::CueRecord> records;
  std::uint64_t nextSince = 0;
  std::uint64_t from = 0;
  std::uint64_t to = 0;
  std::uint64_t skipped = 0;
  std::uint64_t totalRecorded = 0;
  bool recording = false;
  std::string kindNames[64]{};  // index = record index, the cue's name, for a readable result
};

struct ModWindow {
  std::vector<akseq::play::Player::ModRecord> records;
  // PARALLEL TO `records`: the sounding row's stored rate and its loop body in SOURCE samples. These turn
  // the register into the numbers a pitch question actually needs: the chip consumes
  // `(pitch/4096) * 44100` STORED frames a second, the row was stored at `storedRateHz` from a 32000 Hz
  // S-DSP source, so the source rate is that times 32000/storedRateHz, and the looped fundamental is the
  // source rate divided by the loop body - the chain that located the looped-END-block pitch error
  // (docs/135 section 6). 0 means unknown (no bank, no row, or a non-BRR row).
  std::vector<std::uint32_t> storedRateHz;
  std::vector<std::uint32_t> loopSourceSamples;
  std::uint64_t nextSince = 0;
  std::uint64_t from = 0;
  std::uint64_t to = 0;
  std::uint64_t skipped = 0;
  bool recording = false;
};

// ---------------------------------------------------------------------------
// The seam
// ---------------------------------------------------------------------------
class DebugSeam {
 public:
  virtual ~DebugSeam() = default;

  // ---- state ----
  virtual StatusInfo status() = 0;
  virtual SnapshotInfo snapshot(const std::vector<int>& tracks) = 0;
  virtual bool track(int index, std::size_t offset, std::size_t limit, TrackInfo* out,
                     std::string* error) = 0;
  virtual std::string songFingerprint(const std::string& pathOrEmpty, std::string* error) = 0;

  // ---- transport ----
  virtual bool loadSong(const std::string& path, std::string* error) = 0;
  virtual bool play(std::string* error) = 0;
  virtual bool pause(std::string* error) = 0;
  virtual bool stop(std::string* error) = 0;
  virtual bool seek(double value, bool bySeconds, std::string* error) = 0;
  virtual bool setLoop(bool on, std::string* error) = 0;
  virtual bool setMute(int track, bool on, std::string* error) = 0;
  virtual bool setSolo(int track, bool on, std::string* error) = 0;
  virtual bool panic(std::string* error) = 0;

  // ---- the traces ----
  // Start/stop recording. Called when the server starts, so `--mcp-port 0` costs nothing.
  virtual void setTraceEnabled(bool on) = 0;
  virtual CueWindow cues(std::uint64_t since, std::size_t limit, int trackFilter) = 0;
  virtual ModWindow modulation(std::uint64_t since, std::size_t limit, int trackFilter) = 0;

  // ---- analysis wrappers: the numbers MUST equal psfinfo's (docs/47 §6 phase 1 item 4) ----
  virtual bool decodeFile(const std::string& path, JsonBody* out, std::string* error) = 0;
  virtual bool coverageFile(const std::string& path, JsonBody* out, std::string* error) = 0;
  virtual bool roundtripFile(const std::string& path, JsonBody* out, std::string* error) = 0;
  virtual bool digestFile(const std::string& path, const std::string& expected, JsonBody* out,
                          std::string* error) = 0;
  virtual bool bankFile(const std::string& path, JsonBody* out, std::string* error) = 0;

  // ---- P2 and beyond, through ONE door ----
  //
  // A single `invoke` rather than forty typed virtuals, and the reason is maintenance rather than
  // brevity: the render/analyze/UI tools take a dozen optional parameters each, and a typed seam for
  // them would be a second copy of every tool's schema that could drift from the first. `name` is the
  // tool's short name and documents `body` is the tool's own JSON object. An unknown name returns false
  // with "not implemented in this build", so a P2 tool listed in tools/list but absent here is a NAMED
  // refusal rather than a silent empty result.
  virtual bool invoke(const std::string& name, const JsonBody& documents, JsonBody* out,
                      std::string* error) = 0;
};

// The implementation, built from the running shell. Declared here and defined in `ui/shell.cpp`, so the
// server file never sees a widget header and the shell never sees the transport.
[[nodiscard]] DebugSeam* makeShellDebugSeam(void* mainWindow);

}  // namespace akseq::mcp
