// Akao Sequencer — the `.8CT` project file v1 (docs/155).
//
// A self-contained save of the editable song. The v1 container is a RIFF `8CT ` file with a binary manifest
// (chunk table + provenance) and these chunks: the native anchor image, the editable sequence, the AKAO
// sample bank, the editable instrument model, the per-note velocity table, the sequence side tables, and the
// full embedded SoundFont when the session imported one (the user's 2026-11-03 decision).
//
// DESIGN NOTE (v1): the manifest and the metadata chunks are BINARY, not JSON. docs/155 sketched JSON for the
// human-auditable parts; the core has no JSON reader and a correct minimal parser is its own risk surface, so
// v1 keeps every chunk binary and deterministic. A future version can add a JSON chunk beside these without
// changing the container (the chunk table is size-addressed).
//
// EVERY field that changes playback or an export is stored. The bank's measured animations (PWM pulse,
// streamed sample frames, capture summary) are stored too: a reopen must not change how a CT/FFX/SNES song
// sounds. The save report names the byte size and chunk count; a failed save never truncates an existing
// project (temporary file + rename).

#ifndef AKSEQ_PROJECT_PROJECT_FILE_H
#define AKSEQ_PROJECT_PROJECT_FILE_H

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/n64/n64_bank.h"
#include "akseq/config/instrument_model.h"
#include "akseq/edit/effect_lanes.h"  // edit::NoteVelocities (the velocity side table)
#include "akseq/play/akao_bank.h"
#include "akseq/play/gc_material.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace akseq::project {

struct Project {
  codec::akao::Sequence sequence;
  play::AkaoBank bank;  // may be empty: an image-less edit keeps the source bank reference only
  config::InstrumentModel instrumentModel;
  edit::NoteVelocities velocities;  // reconstructed through the public get/set API, not a private dump
  std::vector<std::uint8_t> nativeImage;  // empty = image-less document
  std::vector<std::uint8_t> soundFont;    // the full embedded SF2 bytes, empty when none
  std::string soundFontName;
  std::string sourceDriver;     // "ff7", "ff5", ... ("" when unknown)
  std::string targetDriver;     // the session's writer
  std::string sourceName;       // display only
  std::string sourceContainer;  // the file it came from ("" when unknown)
  bool nativeAnchor = false;    // the native image is byte-faithful and must be preserved
  // OPTIONAL HUB0 PAYLOAD (docs/156 H4): the neutral hub score as JSON (docs/154 schema v0). Empty = the file
  // predates the hub chunk or was saved by a build that had none; the loader must accept both.
  std::string hubJson;
  // SPC0: THE SOURCE SNAPSHOT BYTES for an S-DSP document (docs/189 E). Empty = not an S-DSP session, or a file that
  // predates the chunk. It is what lets a saved project re-open with its ARAM/DIR/echo material, so the native S-DSP
  // engine (and the same-driver SPC export) survive save/load instead of refusing "no SPC material".
  std::vector<std::uint8_t> sourceSnapshot;

  // v3 lossless session chunks (all optional when reading older v1/v2 projects).
  bool embedSamples = true;            // MANF flag bit 32; false strips raw PCM/ADPCM sample bytes
  bool samplesStrippedOnSave = false;  // set on decode when a v3 project was saved with embedSamples == false
  play::AkaoBank sourceBank;           // SBNK: unarranged captured source sample bank (Convert Original)
  std::optional<play::GcNativeMaterial> gcNativeMaterial;  // SMPL: GC/Wii native PCM material
  std::optional<codec::n64::N64NativeBank> n64NativeBank;  // N64B: N64 native PCM material
  std::map<std::string, std::string> sessionState;         // SESS: mixer mutes/solos/reverb/playhead/flags
  bool hasUnarrangedBase = false;                          // BASE: lossless pre-arrange/convert hub + sequence
  std::string unarrangedBaseHubJson;
  codec::akao::Sequence unarrangedBaseSequence;
};

struct SaveReport {
  std::string path;
  std::size_t bytes = 0;
  std::uint32_t chunks = 0;
};

// Save to `path` atomically (temporary file beside it, then rename). Fails with one sentence.
[[nodiscard]] std::optional<SaveReport> saveProject(const std::string& path, const Project& project,
                                                    std::string* error = nullptr);

// Load a v1 project. Rejects a wrong container, a bad CRC, a truncated file, a missing END, and a version
// other than the one this build writes.
[[nodiscard]] std::optional<Project> loadProject(const std::string& path,
                                                 std::string* error = nullptr);

// In-memory helpers (the tests and the future CLI use these; the shell uses the path form).
[[nodiscard]] std::optional<std::vector<std::uint8_t>> encodeProject(const Project& project,
                                                                     std::string* error = nullptr);
[[nodiscard]] std::optional<Project> decodeProject(const std::vector<std::uint8_t>& bytes,
                                                   std::string* error = nullptr);

}  // namespace akseq::project

#endif  // AKSEQ_PROJECT_PROJECT_FILE_H
