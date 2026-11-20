// Akao Sequencer — Wind Waker / JAI v1 (JAudio 1) bank data: the `JaiInit.aaf` container and its IBNK/WSYS chunks.
//
// THE FORMAT (measured against wwsynth's JAI v1 reference and the Wind Waker (USA) disc):
//   AAF: a list of chunk types. For each type id: u32 count is implied by (offset, size[, id]) records terminated
//        by offset == 0; type 0 ends the file. type 2 = IBNK (bank), type 3 = WSYS (wave system), type 1/5/6/7 = other
//        (skipped). The IBNK record's `id` is the WSYS id the bank uses.
//   WSYS: "WSYS", file size, wsys id, unknown, winf offset, wbct offset. WINF holds groups; each group names an
//        `.aw` file (0x70-byte name) and lists waves. Each wave: format, base key, sample rate (float), wave-data
//        offset/size in that `.aw`, loop flag/start/end, sample count. WBCT/SCNE/C-DF maps each wave to (aw id,
//        wave id).
//   IBNK: "IBNK", size, wsys id, ... "BANK" at +0x20, then 245 instrument offsets. INST: volume/pitch floats,
//        oscillator offset, key-region count/offsets; each key region has a max key and velocity regions, each
//        velocity region names (aw id, wave id), max velocity, volume, pitch. PER2: percussion, 128 key offsets.
//
// Wave data: format 0 = 4-bit ADPCM (9-byte frames, the same AFC law as the AST decoder), 2 = PCM8, 3 = PCM16
// (big-endian). The bank never carries the samples; they are at the offsets inside the named `.aw` file.
#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/gc/gc_audio_archive.h"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::gc {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

struct JaiWaveInfo {
  std::uint32_t wsysId = 0;  // the WSYS chunk this wave belongs to (a bank selects its waves by this id)
  // WHICH WAVE SYSTEM (AAF type-3 record, 0-based in file order) this wave came from. The early-JAI containers
  // (Super Mario Sunshine) put three wave systems in ONE id, so a bank's samples have to be resolved inside a
  // chosen system rather than across the container; the ordinal is what makes that choice addressable.
  std::uint32_t systemIndex = 0;
  // WHICH GROUP of that system (WINF order): a system may hold many `.aw` archives, and the wave id space is
  // shared across them (the scene banks). The game's own loader keys one table per system and the most recently
  // loaded group wins a colliding id; the first group that owns an id is recorded here for resolution.
  std::uint32_t groupIndex = 0;
  std::string awFile;  // the 0x70-byte name, NUL-terminated
  std::uint32_t dataOffset = 0;
  std::uint32_t dataSize = 0;
  std::uint8_t format = 0;  // 0 ADPCM4, 2 PCM8, 3 PCM16
  std::uint8_t baseKey = 60;
  float sampleRate = 44100.0F;
  bool looped = false;
  std::uint32_t loopStart = 0;
  std::uint32_t loopEnd = 0;
  std::uint32_t sampleCount = 0;
  std::uint16_t awId = 0;
  std::uint16_t waveId = 0;
};

struct JaiVelocityRegion {
  std::uint8_t maxVel = 127;
  std::uint16_t awId = 0;
  std::uint16_t waveId = 0;
  float volume = 1.0F;
  float pitch = 1.0F;
};

struct JaiKeyRegion {
  std::uint8_t maxKey = 127;
  float volume = 1.0F;
  float pitch = 1.0F;
  std::vector<JaiVelocityRegion> keys;
};

struct JaiInstrument {
  bool percussion = false;
  bool present = false;
  float volume = 1.0F;
  float pitch = 1.0F;
  std::vector<JaiKeyRegion> regions;
  // THE INSTRUMENT'S VOLUME ENVELOPE, fitted from the JAS oscillator the INST record points at (+0x10). JAI v1
  // instruments carry the same 0x1C-byte oscillator record the v2 banks do: target 1 = volume, envelope tables
  // relative to the IBNK base. `valid=false` means the instrument states none and the engine default applies —
  // the measured reason a JAI song's notes used to stop dead instead of releasing (docs/194 §194.18).
  GcAdsr envelope;
  int otherOscillators = 0;     // Pitch/Pan/FX oscillator records (named, not sounded in this increment)
  int modulatedOscillators = 0;  // ...of which state a real curve (not the unity-constant shape): a vibrato source
};

inline constexpr std::size_t kJaiInstrumentCount = 245;

struct JaiBank {
  std::uint32_t wsysId = 0;
  std::uint32_t aafId = 0xFFFFFFFF;  // the AAF chunk record id (the id a sequence bank-select names)
  std::array<JaiInstrument, kJaiInstrumentCount> instruments{};
};

// ONE ROW OF THE SEQUENCE ARCHIVE TABLE (the AAF's type-4 `BARC` chunk): a BMS document's name and the byte
// range it occupies inside the archive `sequenceArchive` names. Measured on Super Mario Sunshine (docs/194
// §194.16): `BARC` + `----`, u32 (0), u32 entry count, char[0x10] archive name, then entry count x 0x20 bytes:
// char[0x10] document name, u32 (0), u32 (flags), u32 offset, u32 size. The offsets are relative to the
// sequence archive file's start — the file is a raw SeqBank (all BMS bodies back to back), not a RARC.
struct JaiSequenceEntry {
  std::string name;      // "k_dolpic.com" — the game's own document name
  std::uint32_t offset = 0;
  std::uint32_t size = 0;
};

struct JaiAaf {
  std::vector<JaiBank> banks;
  std::vector<JaiWaveInfo> waves;
  std::vector<std::string> report;
  // THE SEQUENCE ARCHIVE TABLE, when the AAF carries one (type 4). `sequenceArchive` is the file name the table
  // indexes ("sequence.arc"); empty when the AAF has no such chunk (Wind Waker keeps its sequences in a RARC).
  std::string sequenceArchive;
  std::vector<JaiSequenceEntry> sequences;
};

// Parse JaiInit.aaf (or any JAI v1 `.aaf`). Every count/offset is bounded and a malformed file is a named error.
[[nodiscard]] Result<JaiAaf> parseJaiAaf(std::span<const std::uint8_t> bytes);

// Decode one wave's samples to mono int16 PCM from its `.aw` file bytes (format 0/2/3). `awBytes` is the whole
// `.aw` file's contents; the wave's offset/size select the payload.
[[nodiscard]] Result<std::vector<std::int16_t>> decodeJaiWave(const JaiWaveInfo& wave,
                                                             std::span<const std::uint8_t> awBytes);

}  // namespace akseq::codec::gc
