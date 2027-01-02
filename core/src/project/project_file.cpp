// Akao Sequencer — the `.8CT` project file v1 (docs/155).
//
// Container: RIFF `8CT ` with a binary manifest and these chunks:
//   MANF  version, provenance strings, and a chunk table {id, offset, size, crc32}
//   NIMG  native anchor image bytes
//   SEQ0  editable sequence (all Event/Track/Sequence fields the editor and writers read)
//   BANK  AkaoBank (samples, articulations, collections, animations, layout)
//   IMOD  InstrumentModel (samples/instruments/regions/drum records)
//   NVEL  per-note velocity entries (reconstructed through the public get/set API)
//   SIDE  the sequence side tables that are not fields of Sequence (kept for the future; currently the
//         snesEcho lives inside Sequence, so this chunk is a version marker with a reserved word)
//   HUB0  OPTIONAL neutral hub score JSON (docs/154 schema; docs/156 H4). A v1 file without it still loads.
//   SF2F  the full embedded SoundFont bytes (the user's 2026-11-03 decision)
//   END   empty, so a truncated file is distinguishable from a complete one
//
// Every chunk is length- and CRC-checked; a reader never trusts a count to be sane and never reads past a
// chunk. Saving writes `<path>.tmp-<pid>` then renames over the target, so a failure cannot truncate an
// existing project.

#include "akseq/project/project_file.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <vector>

namespace akseq::project {
namespace {

// 3: Lossless session chunks: embedSamples manifest bit 32, SBNK (source bank), SMPL (GC/Wii native PCM),
// N64B (N64 native PCM), SESS (mixer/transport/flags state map), BASE (unarranged lossless hub+sequence).
// Version-1 and version-2 project files continue to load cleanly with embedSamples defaulted to true.
// v4: YM2612 FM patches and Genesis family bank material (docs/250).
// v5: absolute, fractional source-driver pitch bends (SoR's pitch-register trajectory).
// v6: per-track Genesis chip routing (the Sample-to-FM workbench's PSG/FM routing).
constexpr std::uint32_t kProjectVersion = 6;
constexpr std::size_t kMaxChunkCount = 32;
constexpr std::size_t kMaxStringBytes = 1u << 24;
constexpr std::uint64_t kMaxChunkBytes = 1ull << 31;

// ---------------------------------------------------------------------------------------------
// readers/writers
// ---------------------------------------------------------------------------------------------

struct Writer {
  std::vector<std::uint8_t> bytes;

  void u8(std::uint8_t value) { bytes.push_back(value); }
  void u16(std::uint16_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value & 0xFF));
    bytes.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
  }
  void u32(std::uint32_t value) {
    for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<std::uint8_t>((value >> (i * 8)) & 0xFF));
  }
  void u64(std::uint64_t value) {
    for (int i = 0; i < 8; ++i) bytes.push_back(static_cast<std::uint8_t>((value >> (i * 8)) & 0xFF));
  }
  void i32(std::int32_t value) { u32(static_cast<std::uint32_t>(value)); }
  void i64(std::int64_t value) { u64(static_cast<std::uint64_t>(value)); }
  void i16(std::int16_t value) { u16(static_cast<std::uint16_t>(value)); }
  void f64(double value) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    u64(bits);
  }
  void b(bool value) { u8(value ? 1 : 0); }
  void raw(const std::uint8_t* data, std::size_t size) {
    if (size != 0) bytes.insert(bytes.end(), data, data + size);
  }
  void blob(const std::vector<std::uint8_t>& data) {
    u32(static_cast<std::uint32_t>(data.size()));
    raw(data.data(), data.size());
  }
  void str(const std::string& value) {
    u32(static_cast<std::uint32_t>(value.size()));
    raw(reinterpret_cast<const std::uint8_t*>(value.data()), value.size());
  }
};

struct Reader {
  std::span<const std::uint8_t> bytes;
  std::size_t pos = 0;
  bool ok = true;
  std::string error;

  bool need(std::size_t count) {
    if (!ok) return false;
    if (pos + count > bytes.size()) {
      ok = false;
      error = "Malformed project: a chunk ends in the middle of a field";
      return false;
    }
    return true;
  }
  std::uint8_t u8() { return need(1) ? bytes[pos++] : 0; }
  std::uint16_t u16() {
    if (!need(2)) return 0;
    const std::uint16_t value = static_cast<std::uint16_t>(bytes[pos] | (bytes[pos + 1] << 8));
    pos += 2;
    return value;
  }
  std::uint32_t u32() {
    if (!need(4)) return 0;
    std::uint32_t value = 0;
    for (int i = 0; i < 4; ++i) value |= static_cast<std::uint32_t>(bytes[pos + i]) << (i * 8);
    pos += 4;
    return value;
  }
  std::uint64_t u64() {
    if (!need(8)) return 0;
    std::uint64_t value = 0;
    for (int i = 0; i < 8; ++i) value |= static_cast<std::uint64_t>(bytes[pos + i]) << (i * 8);
    pos += 8;
    return value;
  }
  std::int32_t i32() { return static_cast<std::int32_t>(u32()); }
  std::int64_t i64() { return static_cast<std::int64_t>(u64()); }
  std::int16_t i16() { return static_cast<std::int16_t>(u16()); }
  double f64() {
    const std::uint64_t bits = u64();
    double value = 0.0;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
  }
  bool b() { return u8() != 0; }
  std::vector<std::uint8_t> blob() {
    const std::uint32_t size = u32();
    if (!ok) return {};
    if (size > kMaxChunkBytes || !need(size)) return {};
    std::vector<std::uint8_t> out(bytes.begin() + static_cast<std::ptrdiff_t>(pos),
                                  bytes.begin() + static_cast<std::ptrdiff_t>(pos + size));
    pos += size;
    return out;
  }
  std::string str() {
    const std::uint32_t size = u32();
    if (!ok) return {};
    if (size > kMaxStringBytes || !need(size)) {
      ok = false;
      error = "Malformed project: a string length is out of bounds";
      return {};
    }
    std::string out(reinterpret_cast<const char*>(bytes.data() + pos), size);
    pos += size;
    return out;
  }
  bool atEnd() const { return pos == bytes.size(); }
  std::size_t remaining() const noexcept { return pos <= bytes.size() ? bytes.size() - pos : 0; }
  bool canFit(std::uint64_t count, std::size_t minElementBytes) const noexcept {
    if (!ok) return false;
    return minElementBytes == 0 || count <= static_cast<std::uint64_t>(remaining() / minElementBytes);
  }
};

std::uint32_t crc32(const std::uint8_t* data, std::size_t size) {
  static const std::array<std::uint32_t, 256> table = [] {
    std::array<std::uint32_t, 256> out{};
    for (std::uint32_t i = 0; i < 256; ++i) {
      std::uint32_t c = i;
      for (int k = 0; k < 8; ++k) c = (c & 1u) != 0 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
      out[i] = c;
    }
    return out;
  }();
  std::uint32_t crc = 0xFFFFFFFFu;
  for (std::size_t i = 0; i < size; ++i) {
    crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
  }
  return crc ^ 0xFFFFFFFFu;
}

void appendChunk(std::vector<std::uint8_t>& out, const char id[4], const std::vector<std::uint8_t>& data) {
  out.insert(out.end(), id, id + 4);
  Writer size;
  size.u32(static_cast<std::uint32_t>(data.size()));
  out.insert(out.end(), size.bytes.begin(), size.bytes.end());
  out.insert(out.end(), data.begin(), data.end());
  if (data.size() % 2 != 0) out.push_back(0);  // RIFF word alignment
}

// ---------------------------------------------------------------------------------------------
// sequence
// ---------------------------------------------------------------------------------------------

void writeVibratoShape(Writer& out, const codec::akao::VibratoShape& shape) {
  out.i32(shape.delayTicks);
  out.i32(shape.amplitude);
  out.i32(shape.levels);
  out.f64(shape.rateHz);
  out.b(shape.loops);
}

void writeEvent(Writer& out, const codec::akao::Event& event) {
  out.u32(event.offset);
  out.u8(event.opcode);
  out.u8(event.operandBytes);
  for (const std::uint8_t byte : event.raw) out.u8(byte);
  out.u8(static_cast<std::uint8_t>(event.category));
  out.i32(event.tick);
  out.i32(event.deltaTime);
  out.i32(event.duration);
  out.i32(event.key);
  out.i32(event.operand);
  out.i32(event.signedOperand);
  out.u32(event.target);
  out.b(event.hasVibrato);
  writeVibratoShape(out, event.vibrato);
}

void writeSequence(Writer& out, const codec::akao::Sequence& seq) {
  out.u32(seq.offset);
  out.u32(seq.vma);
  out.u16(seq.id);
  out.u16(seq.size);
  out.u16(seq.reverbType);
  out.u64(seq.trackBits);
  for (const std::uint8_t byte : seq.timestamp) out.u8(byte);
  out.u32(seq.length);
  out.i32(seq.ppqn);
  out.u8(static_cast<std::uint8_t>(seq.driver));
  // THE ECHO STATE, WITH THE S-DSP MAIN VOLUME BIT-PACKED INTO THE `present` WORD (no format bump).
  // `present` used to be the whole i32 (0/1). The upper byte now carries `mainVolume + 1` -- +1 so 0 means
  // "this file predates the field" and reads back as 127 (unity, exactly the old rendering behaviour),
  // while an MVOL of 0 (a hard-muted dry path) still survives as 1. A version-1 reader sees any nonzero
  // word as "echo present", which is right for every file this build writes: the packed word is only
  // nonzero when `present` is true, so an absent state still writes 0. The chunk size and field count are
  // unchanged, so old project files load and no version bump is needed (docs/175 WP-G).
  out.i32(seq.snesEcho.present
              ? ((static_cast<std::int32_t>(seq.snesEcho.mainVolume) + 1) << 8) | 1
              : 0);
  out.i32(seq.snesEcho.present ? static_cast<std::int32_t>(seq.snesEcho.delay) : 0);
  out.i32(seq.snesEcho.present ? static_cast<std::int32_t>(seq.snesEcho.feedback) : 0);
  out.i32(seq.snesEcho.present ? static_cast<std::int32_t>(seq.snesEcho.volume) : 0);
  for (const std::uint8_t byte : seq.snesEcho.fir) out.u8(byte);
  out.u8(seq.snesEcho.routingMask);
  out.b(seq.snesEcho.enabled);
  out.str(seq.snesEcho.source);

  out.u32(static_cast<std::uint32_t>(seq.driverPitchSlides.size()));
  for (const codec::akao::DriverPitchSlide& slide : seq.driverPitchSlides) {
    out.i32(slide.tick);
    out.u8(slide.track);
    out.u8(slide.length);
    out.u16(slide.base);
    out.u16(slide.from);
    out.u16(slide.to);
  }
  out.u32(static_cast<std::uint32_t>(seq.driverExpressionDecays.size()));
  for (const codec::akao::Sequence::DriverExpressionDecay& decay : seq.driverExpressionDecays) {
    out.i32(decay.tick);
    out.u8(decay.track);
    out.u8(decay.from);
    out.u8(decay.to);
    out.u16(decay.length);
  }
  out.b(seq.driverExpressionDecaysExponential);
  out.b(seq.snesSfxFirstSlideAtKeyOn);
  // THE SOURCE DRIVER'S PER-NOTE PITCH CURVE (Super Metroid's `playNote`). It rides on the model
  // because the hub projection and the bridge both read it, so a saved project that dropped it would
  // reopen with every low note up to 15 cents sharp.
  out.b(seq.ninspcNoteCurve);
  // ---- v2: LUFIA HEADER FACTS (docs/189 189.22) ----
  out.b(seq.headTempoPeriod.has_value());
  out.u16(seq.headTempoPeriod.value_or(0));
  out.u32(static_cast<std::uint32_t>(seq.percussionMapping.size()));
  for (const codec::akao::Sequence::PercussionMapping& mapping : seq.percussionMapping) {
    out.u8(mapping.note);
    out.u16(static_cast<std::uint16_t>(mapping.articulation));
    out.u8(mapping.pan);
  }

  out.u32(static_cast<std::uint32_t>(seq.tracks.size()));
  for (const codec::akao::Track& track : seq.tracks) {
    out.u32(track.offset);
    out.i32(track.endTick);
    out.b(track.reachedEnd);
    out.b(track.loops);
    out.u8(static_cast<std::uint8_t>(track.voiceKind));
    out.u32(track.loopPoint);
    out.u32(track.loopEnd);
    out.u64(track.notesBeforeOctave);
    out.u32(static_cast<std::uint32_t>(track.events.size()));
    for (const codec::akao::Event& event : track.events) writeEvent(out, event);
  }
  out.u32(static_cast<std::uint32_t>(seq.diagnostics.size()));
  for (const std::string& line : seq.diagnostics) out.str(line);
  out.u64(seq.noteCount);
  out.u32(static_cast<std::uint32_t>(seq.markers.size()));
  for (const codec::akao::SequenceMarker& marker : seq.markers) {
    out.i32(marker.tick);
    out.str(marker.name);
    out.str(marker.description);
  }
  out.u32(static_cast<std::uint32_t>(seq.sourcePitchSlides.size()));
  for (const codec::akao::SourcePitchSlide& slide : seq.sourcePitchSlides) {
    out.i32(slide.tick);
    out.i32(slide.durationTicks);
    out.f64(slide.endPitch);
    out.u8(slide.track);
  }
}

bool readVibratoShape(Reader& in, codec::akao::VibratoShape& shape) {
  shape.delayTicks = in.i32();
  shape.amplitude = in.i32();
  shape.levels = in.i32();
  shape.rateHz = in.f64();
  shape.loops = in.b();
  return in.ok;
}

bool readEvent(Reader& in, codec::akao::Event& event) {
  event.offset = in.u32();
  event.opcode = in.u8();
  event.operandBytes = in.u8();
  for (std::uint8_t& byte : event.raw) byte = in.u8();
  const std::uint8_t category = in.u8();
  if (category > static_cast<std::uint8_t>(codec::akao::Category::Unknown)) {
    in.ok = false;
    in.error = "Malformed project: an event has an unknown category";
    return false;
  }
  event.category = static_cast<codec::akao::Category>(category);
  event.mnemonic = category == static_cast<std::uint8_t>(codec::akao::Category::Note)
                       ? "Note"
                       : (category == static_cast<std::uint8_t>(codec::akao::Category::Tie)
                              ? "Tie"
                              : (category == static_cast<std::uint8_t>(codec::akao::Category::Rest)
                                     ? "Rest"
                                     : codec::akao::opcodeMnemonic(event.opcode)));
  event.tick = in.i32();
  event.deltaTime = in.i32();
  event.duration = in.i32();
  event.key = in.i32();
  event.operand = in.i32();
  event.signedOperand = in.i32();
  event.target = in.u32();
  event.hasVibrato = in.b();
  return readVibratoShape(in, event.vibrato);
}

bool readSequence(Reader& in, codec::akao::Sequence& seq, std::uint32_t version) {
  seq.offset = in.u32();
  seq.vma = in.u32();
  seq.id = in.u16();
  seq.size = in.u16();
  seq.reverbType = in.u16();
  seq.trackBits = in.u64();
  for (std::uint8_t& byte : seq.timestamp) byte = in.u8();
  seq.length = in.u32();
  seq.ppqn = in.i32();
  const std::uint8_t driver = in.u8();
  // SourceDriver is a project-owned enum: an out-of-range value would be a corrupt file. Check against the
  // highest enumerator this build knows without naming it (the header's enumerators are append-only).
  if (driver > 15) {
    in.ok = false;
    in.error = "Malformed project: unknown source driver";
    return false;
  }
  seq.driver = static_cast<codec::akao::SourceDriver>(driver);
  // The packed echo word: bit 0 is `present`, the upper byte is `mainVolume + 1` (0 = the field was not in
  // the file, i.e. a project written before it existed -> unity, the old behaviour). See writeSequence.
  const std::int32_t echoWord = in.i32();
  const bool echoPresent = (echoWord & 0xFF) != 0;
  const int mainVolumeField = (echoWord >> 8) & 0xFF;
  seq.snesEcho.mainVolume = static_cast<std::uint8_t>(mainVolumeField == 0 ? 127 : mainVolumeField - 1);
  seq.snesEcho.present = echoPresent;
  seq.snesEcho.delay = static_cast<std::uint8_t>(in.i32());
  seq.snesEcho.feedback = static_cast<std::uint8_t>(in.i32());
  seq.snesEcho.volume = static_cast<std::uint8_t>(in.i32());
  for (std::uint8_t& byte : seq.snesEcho.fir) byte = in.u8();
  seq.snesEcho.routingMask = in.u8();
  seq.snesEcho.enabled = in.b();
  seq.snesEcho.source = in.str();

  const std::uint32_t slideCount = in.u32();
  if (!in.ok || slideCount > 1'000'000 || !in.canFit(slideCount, 12)) {
    if (in.ok) in.error = "Malformed project: implausible pitch-slide count";
    in.ok = false;
    return false;
  }
  seq.driverPitchSlides.resize(slideCount);
  for (auto& slide : seq.driverPitchSlides) {
    slide.tick = in.i32();
    slide.track = in.u8();
    slide.length = in.u8();
    slide.base = in.u16();
    slide.from = in.u16();
    slide.to = in.u16();
  }
  const std::uint32_t decayCount = in.u32();
  if (!in.ok || decayCount > 1'000'000 || !in.canFit(decayCount, 9)) {
    in.ok = false;
    return false;
  }
  seq.driverExpressionDecays.resize(decayCount);
  for (auto& decay : seq.driverExpressionDecays) {
    decay.tick = in.i32();
    decay.track = in.u8();
    decay.from = in.u8();
    decay.to = in.u8();
    decay.length = in.u16();
  }
  seq.driverExpressionDecaysExponential = in.b();
  seq.snesSfxFirstSlideAtKeyOn = in.b();
  seq.ninspcNoteCurve = in.b();
  // ---- v2: LUFIA HEADER FACTS (docs/189 189.22); absent in version-1 files ----
  if (version >= 2) {
    const bool hasHeadTempo = in.b();
    const std::uint16_t headTempoPeriod = in.u16();
    if (hasHeadTempo) seq.headTempoPeriod = headTempoPeriod;
    const std::uint32_t mappingCount = in.u32();
    if (!in.ok || mappingCount > 256 || !in.canFit(mappingCount, 4)) {
      in.error = "Malformed project: the Lufia percussion mapping is implausibly long";
      in.ok = false;
      return false;
    }
    seq.percussionMapping.resize(mappingCount);
    for (codec::akao::Sequence::PercussionMapping& mapping : seq.percussionMapping) {
      mapping.note = in.u8();
      mapping.articulation = static_cast<std::int16_t>(in.u16());
      mapping.pan = in.u8();
    }
  }

  const std::uint32_t trackCount = in.u32();
  if (!in.ok || trackCount > 256 || !in.canFit(trackCount, 31)) {
    in.ok = false;
    in.error = "Malformed project: implausible track count";
    return false;
  }
  seq.tracks.resize(trackCount);
  for (auto& track : seq.tracks) {
    track.offset = in.u32();
    track.endTick = in.i32();
    track.reachedEnd = in.b();
    track.loops = in.b();
    const std::uint8_t kind = in.u8();
    track.voiceKind = kind == static_cast<std::uint8_t>(codec::akao::VoiceKind::Percussion)
                          ? codec::akao::VoiceKind::Percussion
                          : codec::akao::VoiceKind::Melodic;
    track.loopPoint = in.u32();
    track.loopEnd = in.u32();
    track.notesBeforeOctave = static_cast<std::size_t>(in.u64());
    const std::uint32_t eventCount = in.u32();
    if (!in.ok || eventCount > 10'000'000 || !in.canFit(eventCount, 48)) {
      in.ok = false;
      in.error = "Malformed project: implausible event count";
      return false;
    }
    track.events.resize(eventCount);
    for (auto& event : track.events) {
      if (!readEvent(in, event)) return false;
    }
  }
  const std::uint32_t diagnosticCount = in.u32();
  if (!in.ok || diagnosticCount > 100000 || !in.canFit(diagnosticCount, 4)) {
    in.ok = false;
    return false;
  }
  seq.diagnostics.clear();
  seq.diagnostics.reserve(diagnosticCount);
  for (std::uint32_t i = 0; i < diagnosticCount; ++i) {
    seq.diagnostics.push_back(in.str());
    if (!in.ok) return false;
  }
  seq.noteCount = static_cast<std::size_t>(in.u64());
  const std::uint32_t markerCount = in.u32();
  if (!in.ok || markerCount > 100000 || !in.canFit(markerCount, 12)) {
    in.ok = false;
    return false;
  }
  seq.markers.resize(markerCount);
  for (auto& marker : seq.markers) {
    marker.tick = in.i32();
    marker.name = in.str();
    marker.description = in.str();
    if (!in.ok) return false;
  }
  // v5 appended the source-bend lane at the very end of SEQ0. A relabelled newer payload (the v2
  // compatibility check), or any future downgrade-only reader, still sees that trailing lane; a
  // genuine older sequence has no bytes left and keeps the empty lane.
  if (version >= 5 || !in.atEnd()) {
    const std::uint32_t sourceSlideCount = in.u32();
    if (!in.ok || sourceSlideCount > 1'000'000 || !in.canFit(sourceSlideCount, 17)) {
      if (in.ok) in.error = "Malformed project: implausible source pitch-slide count";
      in.ok = false;
      return false;
    }
    seq.sourcePitchSlides.resize(sourceSlideCount);
    for (auto& slide : seq.sourcePitchSlides) {
      slide.tick = in.i32();
      slide.durationTicks = in.i32();
      slide.endPitch = in.f64();
      slide.track = in.u8();
    }
  }
  return in.ok;
}

// ---------------------------------------------------------------------------------------------
// bank
// ---------------------------------------------------------------------------------------------

void writeArticulation(Writer& out, const play::AkaoArticulation& art) {
  out.u32(art.spuStart);
  out.u32(art.spuLoop);
  out.u8(art.adsr.attackShift);
  out.u8(art.adsr.attackStep);
  out.b(art.adsr.attackExponential);
  out.u8(art.adsr.decayShift);
  out.u8(art.adsr.sustainLevel);
  out.b(art.adsr.sustainExponential);
  out.b(art.adsr.sustainDecreasing);
  out.u8(art.adsr.sustainShift);
  out.u8(art.adsr.sustainStep);
  out.b(art.adsr.releaseExponential);
  out.u8(art.adsr.releaseShift);
  for (const std::uint8_t byte : art.adsrFields) out.u8(byte);
  out.i32(art.unityKey);
  out.i32(art.fineTuneCents);
  out.i32(art.drumUnityKey);
  out.i16(art.percussionPan);
  out.i16(art.percussionIndex);
  out.i16(art.octaveCopyOf);
  out.u8(art.octaveShift);
  out.u32(art.sourceBrrBytes);
  out.u32(art.sourceBrrOffset);
  out.u32(art.sourceBrrLoop);
  out.u16(art.sourceDirSlot);
  out.u32(art.storedRateHz);
}

bool readArticulation(Reader& in, play::AkaoArticulation& art) {
  art.spuStart = in.u32();
  art.spuLoop = in.u32();
  art.adsr.attackShift = in.u8();
  art.adsr.attackStep = in.u8();
  art.adsr.attackExponential = in.b();
  art.adsr.decayShift = in.u8();
  art.adsr.sustainLevel = in.u8();
  art.adsr.sustainExponential = in.b();
  art.adsr.sustainDecreasing = in.b();
  art.adsr.sustainShift = in.u8();
  art.adsr.sustainStep = in.u8();
  art.adsr.releaseExponential = in.b();
  art.adsr.releaseShift = in.u8();
  for (std::uint8_t& byte : art.adsrFields) byte = in.u8();
  art.unityKey = in.i32();
  art.fineTuneCents = in.i32();
  art.drumUnityKey = in.i32();
  art.percussionPan = in.i16();
  art.percussionIndex = in.i16();
  art.octaveCopyOf = in.i16();
  art.octaveShift = in.u8();
  art.sourceBrrBytes = in.u32();
  art.sourceBrrOffset = in.u32();
  art.sourceBrrLoop = in.u32();
  art.sourceDirSlot = in.u16();
  art.storedRateHz = in.u32();
  return in.ok;
}

bool writeArtCount(Writer& out, std::size_t count) {
  if (count > 1000000) return false;
  out.u32(static_cast<std::uint32_t>(count));
  return true;
}

void writeFmPatch(Writer& out, const config::FmPatch& patch) {
  for (const config::FmOperator& op : patch.operators) {
    out.u8(op.mul);
    out.u8(op.detune);
    out.u8(op.totalLevel);
    out.u8(op.rateScaling);
    out.u8(op.attackRate);
    out.u8(op.decayRate);
    out.u8(op.sustainRate);
    out.u8(op.releaseRate);
    out.u8(op.sustainLevel);
    out.u8(op.ssgEg);
    out.b(op.amplitudeModulation);
  }
  out.u8(patch.algorithm);
  out.u8(patch.feedback);
  out.b(patch.lfoEnabled);
  out.u8(patch.lfoRate);
  out.u8(patch.ams);
  out.u8(patch.pms);
}

bool readFmPatch(Reader& in, config::FmPatch& patch) {
  for (config::FmOperator& op : patch.operators) {
    op.mul = in.u8();
    op.detune = in.u8();
    op.totalLevel = in.u8();
    op.rateScaling = in.u8();
    op.attackRate = in.u8();
    op.decayRate = in.u8();
    op.sustainRate = in.u8();
    op.releaseRate = in.u8();
    op.sustainLevel = in.u8();
    op.ssgEg = in.u8();
    op.amplitudeModulation = in.b();
  }
  patch.algorithm = in.u8();
  patch.feedback = in.u8();
  patch.lfoEnabled = in.b();
  patch.lfoRate = in.u8();
  patch.ams = in.u8();
  patch.pms = in.u8();
  if (!in.ok) return false;
  patch.algorithm &= 7u;
  patch.feedback &= 7u;
  patch.lfoRate &= 7u;
  patch.ams &= 3u;
  patch.pms &= 7u;
  return true;
}

void writeBank(Writer& out, const play::AkaoBank& bank, std::uint32_t version) {
  out.u16(bank.id);
  out.u32(bank.spuDest);
  out.u32(bank.sampleOffsetInImage);
  out.u32(bank.sampleSize);
  out.blob(bank.samples);
  out.u32(bank.articulationTableOffsetInImage);
  out.u32(static_cast<std::uint32_t>(bank.collections.size()));
  for (const play::AkaoSampleCollection& collection : bank.collections) {
    out.u32(collection.spuDest);
    out.u32(collection.sampleOffsetInImage);
    out.u32(collection.sampleSize);
    out.blob(collection.samples);
    out.u32(collection.tableOffsetInImage);
    out.u32(collection.startingArtId);
    out.u32(static_cast<std::uint32_t>(collection.articulations.size()));
    for (const auto& art : collection.articulations) writeArticulation(out, art);
  }
  out.u32(static_cast<std::uint32_t>(bank.articulations.size()));
  for (const auto& art : bank.articulations) writeArticulation(out, art);
  out.u32(static_cast<std::uint32_t>(bank.programMap.size()));
  for (const std::int32_t value : bank.programMap) out.i32(value);
  out.u32(static_cast<std::uint32_t>(bank.articulationNames.size()));
  for (const std::string& name : bank.articulationNames) out.str(name);
  out.u32(static_cast<std::uint32_t>(bank.instrumentLayout.size()));
  for (const config::BankInstrumentLayout& layout : bank.instrumentLayout) {
    out.str(layout.name);
    out.b(layout.drum);
    out.u32(static_cast<std::uint32_t>(layout.regions.size()));
    for (const config::BankRegionLayout& region : layout.regions) {
      out.i32(region.articulation);
      out.i32(region.keyLow);
      out.i32(region.keyHigh);
      out.i32(region.pan);
      out.i32(region.rawPan);
    }
  }
  out.b(bank.pwmPulse.has_value());
  if (bank.pwmPulse.has_value()) {
    const auto& pulse = *bank.pwmPulse;
    out.u32(pulse.startAddress);
    out.u32(pulse.loopAddress);
    out.u64(pulse.attackBytes);
    out.f64(pulse.lfoHz);
    out.f64(pulse.updateHz);
    out.f64(pulse.dutyMin);
    out.f64(pulse.dutyMax);
    out.u32(static_cast<std::uint32_t>(pulse.frames.size()));
    for (const auto& frame : pulse.frames) out.blob(frame);
  }
  out.u32(static_cast<std::uint32_t>(bank.streamedSamples.size()));
  for (const play::AkaoBank::StreamedSample& sample : bank.streamedSamples) {
    out.u32(sample.startAddress);
    out.u32(sample.loopAddress);
    out.u64(sample.attackBytes);
    out.f64(sample.updateHz);
    out.u64(sample.staticFrame);
    out.u32(static_cast<std::uint32_t>(sample.frames.size()));
    for (const auto& frame : sample.frames) out.blob(frame);
  }
  out.b(bank.streamedCapture.has_value());
  if (bank.streamedCapture.has_value()) {
    const auto& capture = *bank.streamedCapture;
    out.str(capture.title);
    out.str(capture.game);
    out.u32(capture.framesCovered);
    out.u32(capture.samples);
    out.u16(capture.playedSlots);
    out.u16(capture.staticPlayedSlots);
    out.u64(capture.animatedDirPayloads);
    out.f64(capture.residentPwmHz);
    out.u64(capture.residentPwmStates);
  }
  out.u64(bank.percussionRows);
  out.u64(bank.percussionFirstRow);
  out.b(bank.programMapIsPerSong);
  if (version >= 4) {
    // GENESIS FAMILY: voice-class / FM patch metadata and raw PCM source rows.
    out.u32(static_cast<std::uint32_t>(bank.genesisPatches.size()));
    for (const config::GenesisPatch& patch : bank.genesisPatches) {
      out.u8(static_cast<std::uint8_t>(patch.kind));
      out.b(patch.hasFm);
      writeFmPatch(out, patch.fm);
      out.u8(patch.psgNoiseControl);
      out.u8(patch.psgEnvelope);
      out.i32(patch.sourceChannel);
    }
    out.u32(static_cast<std::uint32_t>(bank.sourcePcm.size()));
    for (const play::AkaoBank::SourcePcm& pcm : bank.sourcePcm) {
      out.u32(static_cast<std::uint32_t>(pcm.pcm.size()));
      for (const std::int16_t sample : pcm.pcm) out.u16(static_cast<std::uint16_t>(sample));
      out.u32(pcm.loopStart);
      out.u32(pcm.loopEnd);
      out.b(pcm.looped);
      out.b(pcm.pingPong);
      out.u32(pcm.sustainStart);
      out.u32(pcm.sustainEnd);
      out.b(pcm.sustainLooped);
      out.b(pcm.pingPongSustain);
      out.u32(pcm.sampleRate);
      out.i32(pcm.rootKey);
      out.i32(pcm.tuneCents);
    }
    if (version >= 6) {
      out.u32(static_cast<std::uint32_t>(bank.genesisTrackRoutes.size()));
      for (const play::AkaoBank::GenesisTrackRoute& route : bank.genesisTrackRoutes) {
        out.b(route.active);
        out.u8(static_cast<std::uint8_t>(route.kind));
        out.u8(route.psgPatch.psgNoiseControl);
        out.u8(route.psgPatch.psgEnvelope);
        out.i32(route.psgPatch.sourceChannel);
        out.i32(route.psgPatch.psgPitchOffsetCents);
        out.f64(route.psgPatch.psgNoiseHz);
        out.f64(route.psgPatch.psgGain);
        out.b(route.psgPatch.psgEnvActive);
        out.f64(route.psgPatch.psgAttackSec);
        out.f64(route.psgPatch.psgDecaySec);
        out.f64(route.psgPatch.psgSustainLevel);
        out.f64(route.psgPatch.psgSustainDecaySec);
        out.f64(route.psgPatch.psgReleaseSec);
      }
    }
  }
}

bool readBank(Reader& in, play::AkaoBank& bank, std::uint32_t version) {
  bank.id = in.u16();
  bank.spuDest = in.u32();
  bank.sampleOffsetInImage = in.u32();
  bank.sampleSize = in.u32();
  bank.samples = in.blob();
  bank.articulationTableOffsetInImage = in.u32();
  const std::uint32_t collectionCount = in.u32();
  if (!in.ok || collectionCount > 4096 || !in.canFit(collectionCount, 28)) {
    in.ok = false;
    in.error = "Malformed project: implausible collection count";
    return false;
  }
  bank.collections.resize(collectionCount);
  for (auto& collection : bank.collections) {
    collection.spuDest = in.u32();
    collection.sampleOffsetInImage = in.u32();
    collection.sampleSize = in.u32();
    collection.samples = in.blob();
    collection.tableOffsetInImage = in.u32();
    collection.startingArtId = in.u32();
    const std::uint32_t artCount = in.u32();
    if (!in.ok || artCount > 1000000 || !in.canFit(artCount, 60)) {
      in.ok = false;
      in.error = "Malformed project: implausible articulation count";
      return false;
    }
    collection.articulations.resize(artCount);
    for (auto& art : collection.articulations) {
      if (!readArticulation(in, art)) return false;
    }
  }
  const std::uint32_t artCount = in.u32();
  if (!in.ok || artCount > 1000000 || !in.canFit(artCount, 60)) {
    in.ok = false;
    in.error = "Malformed project: implausible articulation count";
    return false;
  }
  bank.articulations.resize(artCount);
  for (auto& art : bank.articulations) {
    if (!readArticulation(in, art)) return false;
  }
  const std::uint32_t programMapCount = in.u32();
  if (!in.ok || programMapCount > 1000000 || !in.canFit(programMapCount, 4)) {
    in.ok = false;
    return false;
  }
  bank.programMap.resize(programMapCount);
  for (std::int32_t& value : bank.programMap) value = in.i32();
  const std::uint32_t namesCount = in.u32();
  if (!in.ok || namesCount > 1000000 || !in.canFit(namesCount, 4)) {
    in.ok = false;
    return false;
  }
  bank.articulationNames.resize(namesCount);
  for (std::string& name : bank.articulationNames) {
    name = in.str();
    if (!in.ok) return false;
  }
  const std::uint32_t layoutCount = in.u32();
  if (!in.ok || layoutCount > 100000 || !in.canFit(layoutCount, 9)) {
    in.ok = false;
    return false;
  }
  bank.instrumentLayout.resize(layoutCount);
  for (auto& layout : bank.instrumentLayout) {
    layout.name = in.str();
    layout.drum = in.b();
    const std::uint32_t regionCount = in.u32();
    if (!in.ok || regionCount > 1000000 || !in.canFit(regionCount, 20)) {
      in.ok = false;
      return false;
    }
    layout.regions.resize(regionCount);
    for (auto& region : layout.regions) {
      region.articulation = in.i32();
      region.keyLow = in.i32();
      region.keyHigh = in.i32();
      region.pan = in.i32();
      region.rawPan = in.i32();
    }
  }
  const bool hasPulse = in.b();
  if (hasPulse) {
    play::AkaoBank::PwmPulse pulse;
    pulse.startAddress = in.u32();
    pulse.loopAddress = in.u32();
    pulse.attackBytes = static_cast<std::size_t>(in.u64());
    pulse.lfoHz = in.f64();
    pulse.updateHz = in.f64();
    pulse.dutyMin = in.f64();
    pulse.dutyMax = in.f64();
    const std::uint32_t frameCount = in.u32();
    if (!in.ok || frameCount > 100000 || !in.canFit(frameCount, 4)) {
      in.ok = false;
      return false;
    }
    pulse.frames.resize(frameCount);
    for (auto& frame : pulse.frames) {
      frame = in.blob();
      if (!in.ok) return false;
    }
    bank.pwmPulse = std::move(pulse);
  }
  const std::uint32_t streamedCount = in.u32();
  if (!in.ok || streamedCount > 100000 || !in.canFit(streamedCount, 36)) {
    in.ok = false;
    return false;
  }
  bank.streamedSamples.resize(streamedCount);
  for (auto& sample : bank.streamedSamples) {
    sample.startAddress = in.u32();
    sample.loopAddress = in.u32();
    sample.attackBytes = static_cast<std::size_t>(in.u64());
    sample.updateHz = in.f64();
    sample.staticFrame = static_cast<std::size_t>(in.u64());
    const std::uint32_t frameCount = in.u32();
    if (!in.ok || frameCount > 100000 || !in.canFit(frameCount, 4)) {
      in.ok = false;
      return false;
    }
    sample.frames.resize(frameCount);
    for (auto& frame : sample.frames) {
      frame = in.blob();
      if (!in.ok) return false;
    }
  }
  const bool hasCapture = in.b();
  if (hasCapture) {
    play::AkaoBank::StreamedSampleCaptureSummary capture;
    capture.title = in.str();
    capture.game = in.str();
    capture.framesCovered = in.u32();
    capture.samples = in.u32();
    capture.playedSlots = in.u16();
    capture.staticPlayedSlots = in.u16();
    capture.animatedDirPayloads = static_cast<std::size_t>(in.u64());
    capture.residentPwmHz = in.f64();
    capture.residentPwmStates = static_cast<std::size_t>(in.u64());
    bank.streamedCapture = std::move(capture);
  }
  bank.percussionRows = static_cast<std::size_t>(in.u64());
  bank.percussionFirstRow = static_cast<std::size_t>(in.u64());
  bank.programMapIsPerSong = in.b();
  if (!in.ok) return false;
  // A v1-v3 payload ends exactly here; a newer payload has the Genesis tail.
  // Reading it when bytes remain keeps a version-only downgrade readable too.
  if (version >= 4 || !in.atEnd()) {
    const std::uint32_t patchCount = in.u32();
    if (!in.ok || patchCount > 1000000 || !in.canFit(patchCount, 61)) {
      in.ok = false;
      in.error = "Malformed project: implausible Genesis patch count";
      return false;
    }
    bank.genesisPatches.resize(patchCount);
    for (config::GenesisPatch& patch : bank.genesisPatches) {
      const std::uint8_t kind = in.u8();
      patch.kind = kind <= static_cast<std::uint8_t>(config::GenesisVoiceKind::Dac)
                       ? static_cast<config::GenesisVoiceKind>(kind)
                       : config::GenesisVoiceKind::Fm;
      patch.hasFm = in.b();
      if (!readFmPatch(in, patch.fm)) return false;
      patch.psgNoiseControl = in.u8();
      patch.psgEnvelope = in.u8();
      patch.sourceChannel = in.i32();
    }
    const std::uint32_t pcmCount = in.u32();
    if (!in.ok || pcmCount > 1000000) {
      in.ok = false;
      in.error = "Malformed project: implausible Genesis PCM row count";
      return false;
    }
    bank.sourcePcm.resize(pcmCount);
    for (play::AkaoBank::SourcePcm& pcm : bank.sourcePcm) {
      const std::uint32_t frames = in.u32();
      if (!in.ok || frames > 100000000u || !in.canFit(frames, 2)) {
        in.ok = false;
        in.error = "Malformed project: implausible Genesis PCM frame count";
        return false;
      }
      pcm.pcm.resize(frames);
      for (std::int16_t& sample : pcm.pcm) sample = static_cast<std::int16_t>(in.u16());
      pcm.loopStart = in.u32();
      pcm.loopEnd = in.u32();
      pcm.looped = in.b();
      pcm.pingPong = in.b();
      pcm.sustainStart = in.u32();
      pcm.sustainEnd = in.u32();
      pcm.sustainLooped = in.b();
      pcm.pingPongSustain = in.b();
      pcm.sampleRate = in.u32();
      pcm.rootKey = in.i32();
      pcm.tuneCents = in.i32();
      if (!in.ok) return false;
    }
    if (version >= 6) {
      const std::uint32_t routeCount = in.u32();
      if (!in.ok || routeCount > 1000000) {
        in.ok = false;
        in.error = "Malformed project: implausible Genesis track route count";
        return false;
      }
      bank.genesisTrackRoutes.resize(routeCount);
      for (play::AkaoBank::GenesisTrackRoute& route : bank.genesisTrackRoutes) {
        route.active = in.b();
        const std::uint8_t kind = in.u8();
        route.kind = kind <= static_cast<std::uint8_t>(config::GenesisVoiceKind::Dac)
                         ? static_cast<config::GenesisVoiceKind>(kind)
                         : config::GenesisVoiceKind::Fm;
        route.psgPatch.kind = route.kind;
        route.psgPatch.psgNoiseControl = in.u8();
        route.psgPatch.psgEnvelope = in.u8();
        route.psgPatch.sourceChannel = in.i32();
        route.psgPatch.psgPitchOffsetCents = in.i32();
        route.psgPatch.psgNoiseHz = in.f64();
        route.psgPatch.psgGain = in.f64();
        route.psgPatch.psgEnvActive = in.b();
        route.psgPatch.psgAttackSec = static_cast<float>(in.f64());
        route.psgPatch.psgDecaySec = static_cast<float>(in.f64());
        route.psgPatch.psgSustainLevel = static_cast<float>(in.f64());
        route.psgPatch.psgSustainDecaySec = static_cast<float>(in.f64());
        route.psgPatch.psgReleaseSec = static_cast<float>(in.f64());
        if (!in.ok) return false;
      }
    }
  }
  return in.ok;
}

// ---------------------------------------------------------------------------------------------
// instrument model
// ---------------------------------------------------------------------------------------------

void writeEnvelope(Writer& out, const config::InstrumentEnvelope& envelope) {
  out.i32(envelope.attack);
  out.i32(envelope.sustainRate);
  out.i32(envelope.sustainMode);
  out.i32(envelope.releaseRate);
}

void writeModel(Writer& out, const config::InstrumentModel& model, std::uint32_t version) {
  out.u32(static_cast<std::uint32_t>(model.samples.size()));
  for (const config::Sample& sample : model.samples) {
    out.i32(sample.id);
    out.str(sample.name);
    out.str(sample.source);
    out.i32(sample.generalMidiPatch);
    out.i32(sample.generalMidiBank);
    out.i32(sample.drumNote);
    out.u32(sample.spuStart);
    out.u32(sample.spuLoop);
    out.i32(sample.unityKey);
    out.i32(sample.fineTuneCents);
  }
  out.u32(static_cast<std::uint32_t>(model.instruments.size()));
  for (const config::Instrument& instrument : model.instruments) {
    out.i32(instrument.program);
    out.str(instrument.name);
    out.str(instrument.source);
    out.i32(instrument.generalMidiPatch);
    out.i32(instrument.generalMidiBank);
    out.i32(instrument.drumNote);
    out.u8(static_cast<std::uint8_t>(instrument.kind));
    out.u32(static_cast<std::uint32_t>(instrument.samples.size()));
    for (const int id : instrument.samples) out.i32(id);
    out.u32(static_cast<std::uint32_t>(instrument.regions.size()));
    for (const config::InstrumentRegion& region : instrument.regions) {
      out.i32(region.lowKey);
      out.i32(region.highKey);
      out.i32(region.sample);
      out.i32(region.volume);
      writeEnvelope(out, region.envelope);
      out.i32(region.pan);
      out.i32(region.reverb);
    }
    out.u32(static_cast<std::uint32_t>(instrument.drumRecords.size()));
    for (const config::InstrumentDrumRecord& record : instrument.drumRecords) {
      out.i32(record.key);
      out.i32(record.sample);
      out.i32(record.relUnityKey);
      out.i32(record.volume);
      out.i32(record.pan);
      out.i32(record.reverb);
      writeEnvelope(out, record.envelope);
    }
    out.b(instrument.observedDrumUse);
    if (version >= 4) {
      out.b(instrument.hasFm);
      writeFmPatch(out, instrument.fmPatch);
    }
  }
}

bool readModel(Reader& in, config::InstrumentModel& model, std::uint32_t version) {
  const std::uint32_t sampleCount = in.u32();
  if (!in.ok || sampleCount > 1000000 || !in.canFit(sampleCount, 40)) {
    in.ok = false;
    in.error = "Malformed project: implausible sample count";
    return false;
  }
  model.samples.resize(sampleCount);
  for (auto& sample : model.samples) {
    sample.id = in.i32();
    sample.name = in.str();
    sample.source = in.str();
    sample.generalMidiPatch = in.i32();
    sample.generalMidiBank = in.i32();
    sample.drumNote = in.i32();
    sample.spuStart = in.u32();
    sample.spuLoop = in.u32();
    sample.unityKey = in.i32();
    sample.fineTuneCents = in.i32();
    if (!in.ok) return false;
  }
  const std::uint32_t instrumentCount = in.u32();
  if (!in.ok || instrumentCount > 1000000 || !in.canFit(instrumentCount, 37)) {
    in.ok = false;
    in.error = "Malformed project: implausible instrument count";
    return false;
  }
  model.instruments.resize(instrumentCount);
  for (auto& instrument : model.instruments) {
    instrument.program = in.i32();
    instrument.name = in.str();
    instrument.source = in.str();
    instrument.generalMidiPatch = in.i32();
    instrument.generalMidiBank = in.i32();
    instrument.drumNote = in.i32();
    const std::uint8_t kind = in.u8();
    instrument.kind = kind == 1 ? config::InstrumentKind::Drum : config::InstrumentKind::Melodic;
    const std::uint32_t sampleIds = in.u32();
    if (!in.ok || sampleIds > 1000000 || !in.canFit(sampleIds, 4)) {
      in.ok = false;
      return false;
    }
    instrument.samples.resize(sampleIds);
    for (int& id : instrument.samples) id = in.i32();
    const std::uint32_t regionCount = in.u32();
    if (!in.ok || regionCount > 1000000 || !in.canFit(regionCount, 40)) {
      in.ok = false;
      return false;
    }
    instrument.regions.resize(regionCount);
    for (auto& region : instrument.regions) {
      region.lowKey = in.i32();
      region.highKey = in.i32();
      region.sample = in.i32();
      region.volume = in.i32();
      region.envelope.attack = in.i32();
      region.envelope.sustainRate = in.i32();
      region.envelope.sustainMode = in.i32();
      region.envelope.releaseRate = in.i32();
      region.pan = in.i32();
      region.reverb = in.i32();
    }
    const std::uint32_t recordCount = in.u32();
    if (!in.ok || recordCount > 1000000 || !in.canFit(recordCount, 40)) {
      in.ok = false;
      return false;
    }
    instrument.drumRecords.resize(recordCount);
    for (auto& record : instrument.drumRecords) {
      record.key = in.i32();
      record.sample = in.i32();
      record.relUnityKey = in.i32();
      record.volume = in.i32();
      record.pan = in.i32();
      record.reverb = in.i32();
      record.envelope.attack = in.i32();
      record.envelope.sustainRate = in.i32();
      record.envelope.sustainMode = in.i32();
      record.envelope.releaseRate = in.i32();
    }
    instrument.observedDrumUse = in.b();
    if (version >= 4 || !in.atEnd()) {
      instrument.hasFm = in.b();
      if (!readFmPatch(in, instrument.fmPatch)) return false;
    }
    if (!in.ok) return false;
  }
  return in.ok;
}

// ---------------------------------------------------------------------------------------------
// velocities
// ---------------------------------------------------------------------------------------------

void writeVelocities(Writer& out, const codec::akao::Sequence& seq, const edit::NoteVelocities& table) {
  std::vector<std::tuple<std::uint8_t, std::uint32_t, std::uint8_t>> entries;
  for (std::size_t track = 0; track < seq.tracks.size() && track <= 255; ++track) {
    for (const codec::akao::Event& event : seq.tracks[track].events) {
      if (event.category != codec::akao::Category::Note) continue;
      const int velocity = table.get(static_cast<std::uint8_t>(track), event.offset);
      if (velocity == edit::NoteVelocities::kDefault) continue;
      entries.emplace_back(static_cast<std::uint8_t>(track), event.offset,
                           static_cast<std::uint8_t>(velocity));
    }
  }
  out.u32(static_cast<std::uint32_t>(entries.size()));
  for (const auto& [track, offset, velocity] : entries) {
    out.u8(track);
    out.u32(offset);
    out.u8(velocity);
  }
}

bool readVelocities(Reader& in, const codec::akao::Sequence& seq, edit::NoteVelocities& table) {
  const std::uint32_t count = in.u32();
  if (!in.ok || count > 10'000'000 || !in.canFit(count, 6)) {
    in.ok = false;
    in.error = "Malformed project: implausible velocity count";
    return false;
  }
  for (std::uint32_t i = 0; i < count; ++i) {
    const std::uint8_t track = in.u8();
    const std::uint32_t offset = in.u32();
    const std::uint8_t velocity = in.u8();
    if (!in.ok) return false;
    if (track >= seq.tracks.size()) {
      in.ok = false;
      in.error = "Malformed project: a velocity entry names a track that does not exist";
      return false;
    }
    bool found = false;
    for (const codec::akao::Event& event : seq.tracks[track].events) {
      if (event.offset == offset && event.category == codec::akao::Category::Note) {
        found = true;
        break;
      }
    }
    if (!found) {
      in.ok = false;
      in.error = "Malformed project: a velocity entry names no note";
      return false;
    }
    table.set(track, offset, velocity);
  }
  return in.ok;
}

// ---------------------------------------------------------------------------------------------
// container
// ---------------------------------------------------------------------------------------------

struct ChunkData {
  std::string id;  // exactly 4 chars
  std::vector<std::uint8_t> bytes;
};

std::optional<std::vector<std::uint8_t>> readFileBytes(const std::string& path, std::string* error) {
  constexpr std::uintmax_t kMaxProjectFileBytes = 512ull * 1024ull * 1024ull;
  std::error_code ec;
  const std::uintmax_t fileSize = std::filesystem::file_size(std::filesystem::path(path), ec);
  if (ec) {
    if (error != nullptr) *error = "Failed to open project: " + path;
    return std::nullopt;
  }
  if (fileSize > kMaxProjectFileBytes) {
    if (error != nullptr) *error = "Project file exceeds the 512 MiB size limit: " + path;
    return std::nullopt;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    if (error != nullptr) *error = "Failed to open project: " + path;
    return std::nullopt;
  }
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(fileSize));
  if (fileSize > 0 && !in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(fileSize))) {
    if (error != nullptr) *error = "Failed to read project: " + path;
    return std::nullopt;
  }
  return bytes;
}

[[nodiscard]] play::AkaoBank stripBankSampleBytes(const play::AkaoBank& source) {
  play::AkaoBank stripped = source;
  stripped.samples.clear();
  stripped.sampleSize = 0;
  for (play::AkaoSampleCollection& col : stripped.collections) {
    col.samples.clear();
    col.sampleSize = 0;
  }
  // Genesis-family raw source PCM is sample bytes too; it follows the same
  // embedSamples switch and must not leak into a stripped save.
  for (play::AkaoBank::SourcePcm& pcm : stripped.sourcePcm) pcm.pcm.clear();
  return stripped;
}

void writeGcMaterial(Writer& out, const play::GcNativeMaterial& mat, bool embedPcm) {
  out.u32(static_cast<std::uint32_t>(mat.samples.size()));
  for (const play::GcNativeSample& sample : mat.samples) {
    out.str(sample.id);
    out.u32(sample.sampleRate);
    out.i32(static_cast<std::int32_t>(sample.rootKey));
    out.b(sample.looped);
    out.u32(static_cast<std::uint32_t>(sample.loopStart));
    out.u32(static_cast<std::uint32_t>(sample.loopEnd));
    const std::size_t pcmCount = embedPcm ? sample.pcm.size() : 0u;
    out.u32(static_cast<std::uint32_t>(pcmCount));
    for (std::size_t i = 0; i < pcmCount; ++i) {
      out.u16(static_cast<std::uint16_t>(sample.pcm[i]));
    }
  }
  out.u32(static_cast<std::uint32_t>(mat.report.size()));
  for (const std::string& line : mat.report) {
    out.str(line);
  }
}

bool readGcMaterial(Reader& in, play::GcNativeMaterial& mat) {
  const std::uint32_t count = in.u32();
  if (!in.ok || count > 65536u || !in.canFit(count, 25)) {
    in.ok = false;
    in.error = "Malformed project: implausible GC/Wii sample count";
    return false;
  }
  mat.samples.clear();
  mat.samples.reserve(count);
  for (std::uint32_t i = 0; i < count; ++i) {
    play::GcNativeSample s;
    s.id = in.str();
    s.sampleRate = in.u32();
    s.rootKey = in.i32();
    s.looped = in.b();
    s.loopStart = in.u32();
    s.loopEnd = in.u32();
    const std::uint32_t pcmCount = in.u32();
    if (!in.ok || pcmCount > (1u << 25) || !in.canFit(pcmCount, 2)) {
      in.ok = false;
      in.error = "Malformed project: implausible GC/Wii PCM length";
      return false;
    }
    s.pcm.resize(pcmCount);
    for (std::uint32_t j = 0; j < pcmCount; ++j) {
      s.pcm[j] = static_cast<std::int16_t>(in.u16());
    }
    if (!in.ok) return false;
    mat.samples.push_back(std::move(s));
  }
  mat.report.clear();
  if (in.pos < in.bytes.size()) {
    const std::uint32_t reportCount = in.u32();
    if (!in.ok || reportCount > 65536u || !in.canFit(reportCount, 4)) {
      in.ok = false;
      in.error = "Malformed project: implausible GC/Wii report count";
      return false;
    }
    mat.report.reserve(reportCount);
    for (std::uint32_t i = 0; i < reportCount; ++i) {
      mat.report.push_back(in.str());
      if (!in.ok) return false;
    }
  }
  return in.ok;
}

void writeN64NativeBank(Writer& out, const codec::n64::N64NativeBank& bank, bool embedPcm) {
  out.u32(static_cast<std::uint32_t>(bank.samples.size()));
  for (const codec::n64::N64NativeSample& sample : bank.samples) {
    out.u32(sample.loopStartSamples);
    out.u32(sample.loopEndSamples);
    out.b(sample.looped);
    out.f64(sample.sourceRateHz);
    out.i32(static_cast<std::int32_t>(sample.rootKey));
    out.f64(sample.rootKeyFull);
    const std::size_t pcmCount = embedPcm ? sample.pcm.size() : 0u;
    out.u32(static_cast<std::uint32_t>(pcmCount));
    for (std::size_t i = 0; i < pcmCount; ++i) {
      out.u16(static_cast<std::uint16_t>(sample.pcm[i]));
    }
  }
}

bool readN64NativeBank(Reader& in, codec::n64::N64NativeBank& bank) {
  const std::uint32_t count = in.u32();
  if (!in.ok || count > 65536u || !in.canFit(count, 33)) {
    in.ok = false;
    in.error = "Malformed project: implausible N64 sample count";
    return false;
  }
  bank.samples.clear();
  bank.samples.reserve(count);
  for (std::uint32_t i = 0; i < count; ++i) {
    codec::n64::N64NativeSample s;
    s.loopStartSamples = in.u32();
    s.loopEndSamples = in.u32();
    s.looped = in.b();
    s.sourceRateHz = in.f64();
    s.rootKey = in.i32();
    s.rootKeyFull = in.f64();
    const std::uint32_t pcmCount = in.u32();
    if (!in.ok || pcmCount > (1u << 25) || !in.canFit(pcmCount, 2)) {
      in.ok = false;
      in.error = "Malformed project: implausible N64 PCM length";
      return false;
    }
    s.pcm.resize(pcmCount);
    for (std::uint32_t j = 0; j < pcmCount; ++j) {
      s.pcm[j] = static_cast<std::int16_t>(in.u16());
    }
    if (!in.ok) return false;
    bank.samples.push_back(std::move(s));
  }
  return in.ok;
}

void writeSessionState(Writer& out, const std::map<std::string, std::string>& state) {
  out.u32(static_cast<std::uint32_t>(state.size()));
  for (const auto& [k, v] : state) {
    out.str(k);
    out.str(v);
  }
}

bool readSessionState(Reader& in, std::map<std::string, std::string>& state) {
  const std::uint32_t count = in.u32();
  if (!in.ok || count > 8192u || !in.canFit(count, 8)) {
    in.ok = false;
    in.error = "Malformed project: implausible SESS count";
    return false;
  }
  state.clear();
  for (std::uint32_t i = 0; i < count; ++i) {
    const std::string key = in.str();
    const std::string val = in.str();
    if (!in.ok) return false;
    state.emplace(key, val);
  }
  return in.ok;
}

void writeBaseState(Writer& out, const Project& project) {
  out.b(project.hasUnarrangedBase);
  out.str(project.unarrangedBaseHubJson);
  writeSequence(out, project.unarrangedBaseSequence);
}

bool readBaseState(Reader& in, Project& project, std::uint32_t version) {
  project.hasUnarrangedBase = in.b();
  project.unarrangedBaseHubJson = in.str();
  return readSequence(in, project.unarrangedBaseSequence, version) && in.ok;
}

}  // namespace

std::optional<std::vector<std::uint8_t>> encodeProjectWithChunkCount(const Project& project,
                                                                     std::uint32_t* outChunkCount,
                                                                     std::string* error) {
  auto fail = [error](std::string message) -> std::optional<std::vector<std::uint8_t>> {
    if (error != nullptr) *error = std::move(message);
    return std::nullopt;
  };

  std::vector<ChunkData> chunks;
  {
    Writer out;
    writeSequence(out, project.sequence);
    chunks.push_back(ChunkData{"SEQ0", std::move(out.bytes)});
  }
  {
    Writer out;
    writeBank(out, project.embedSamples ? project.bank : stripBankSampleBytes(project.bank), kProjectVersion);
    chunks.push_back(ChunkData{"BANK", std::move(out.bytes)});
  }
  if (!project.sourceBank.empty()) {
    Writer out;
    writeBank(out, project.embedSamples ? project.sourceBank
                                        : stripBankSampleBytes(project.sourceBank), kProjectVersion);
    chunks.push_back(ChunkData{"SBNK", std::move(out.bytes)});
  }
  if (project.gcNativeMaterial.has_value() && !project.gcNativeMaterial->samples.empty()) {
    Writer out;
    writeGcMaterial(out, *project.gcNativeMaterial, project.embedSamples);
    chunks.push_back(ChunkData{"SMPL", std::move(out.bytes)});
  }
  if (project.n64NativeBank.has_value() && !project.n64NativeBank->samples.empty()) {
    Writer out;
    writeN64NativeBank(out, *project.n64NativeBank, project.embedSamples);
    chunks.push_back(ChunkData{"N64B", std::move(out.bytes)});
  }
  if (!project.sessionState.empty()) {
    Writer out;
    writeSessionState(out, project.sessionState);
    chunks.push_back(ChunkData{"SESS", std::move(out.bytes)});
  }
  if (project.hasUnarrangedBase) {
    Writer out;
    writeBaseState(out, project);
    chunks.push_back(ChunkData{"BASE", std::move(out.bytes)});
  }
  {
    Writer out;
    writeModel(out, project.instrumentModel, kProjectVersion);
    chunks.push_back(ChunkData{"IMOD", std::move(out.bytes)});
  }
  {
    Writer out;
    writeVelocities(out, project.sequence, project.velocities);
    chunks.push_back(ChunkData{"NVEL", std::move(out.bytes)});
  }
  if (!project.nativeImage.empty()) {
    chunks.push_back(ChunkData{"NIMG", project.nativeImage});
  }
  if (!project.hubJson.empty()) {
    const std::span<const std::uint8_t> bytes(
        reinterpret_cast<const std::uint8_t*>(project.hubJson.data()), project.hubJson.size());
    chunks.push_back(ChunkData{"HUB0", std::vector<std::uint8_t>(bytes.begin(), bytes.end())});
  }
  if (!project.sourceSnapshot.empty()) {
    chunks.push_back(ChunkData{"SPC0", project.sourceSnapshot});
  }
  if (!project.soundFont.empty()) {
    chunks.push_back(ChunkData{"SF2F", project.soundFont});
  }
  {
    Writer out;
    out.u32(kProjectVersion);  // SIDE carries the side-table version and reserved room.
    out.u32(0);
    chunks.push_back(ChunkData{"SIDE", std::move(out.bytes)});
  }

  // MANF is fixed-size once the provenance strings and chunk ids are known: build the table with
  // placeholder offsets, measure it, then patch the real offsets.
  Writer manf;
  manf.u32(kProjectVersion);
  manf.u32((project.nativeAnchor ? 1u : 0u) | (project.nativeImage.empty() ? 0u : 2u) |
           (project.soundFont.empty() ? 0u : 4u) | (project.hubJson.empty() ? 0u : 8u) |
           (project.sourceSnapshot.empty() ? 0u : 16u) | (project.embedSamples ? 32u : 0u));
  manf.str(project.sourceDriver);
  manf.str(project.targetDriver);
  manf.str(project.sourceName);
  manf.str(project.sourceContainer);
  manf.str(project.soundFontName);
  manf.u32(static_cast<std::uint32_t>(chunks.size() + 2));  // these chunks + MANF + END
  for (const ChunkData& chunk : chunks) {
    manf.bytes.insert(manf.bytes.end(), chunk.id.begin(), chunk.id.end());
    manf.u32(0);
    manf.u32(static_cast<std::uint32_t>(chunk.bytes.size()));
    manf.u32(crc32(chunk.bytes.data(), chunk.bytes.size()));
  }
  // Two placeholder entries for MANF and END; the layout patch below fills their offset/size fields
  // (the MANF entry carries CRC 0 and the loader skips it because it cannot checksum itself).
  for (int i = 0; i < 32; ++i) manf.bytes.push_back(0);

  auto chunkEntryOffset = [&](std::size_t index) -> std::size_t {
    // Provenance strings have known lengths; recompute the fixed preamble size instead of searching.
    std::size_t preamble = 8;
    for (const std::string* text : {&project.sourceDriver, &project.targetDriver, &project.sourceName,
                                    &project.sourceContainer, &project.soundFontName}) {
      preamble += 4 + text->size();
    }
    preamble += 4;  // chunk count
    return preamble + index * 16;
  };

  // Layout: RIFF(12) + MANF(8 + manfSize padded) + chunks... + END(8).
  const std::size_t manfSize = manf.bytes.size();
  std::vector<std::pair<std::uint32_t, std::uint32_t>> layout;  // offset, size (with pad)
  std::uint64_t cursor = 12 + 8 + manfSize + (manfSize % 2);
  for (const ChunkData& chunk : chunks) {
    layout.emplace_back(static_cast<std::uint32_t>(cursor), static_cast<std::uint32_t>(chunk.bytes.size()));
    cursor += 8 + chunk.bytes.size() + (chunk.bytes.size() % 2);
  }
  const std::uint32_t endOffset = static_cast<std::uint32_t>(cursor);
  cursor += 8;
  if (cursor > 0xFFFFFFFFull) return fail("Project too large for the v1 container (> 4 GiB)");

  // Patch the chunk table offsets.
  for (std::size_t i = 0; i < chunks.size(); ++i) {
    const std::size_t entry = chunkEntryOffset(i);
    Writer patch;
    patch.u32(layout[i].first);
    std::copy(patch.bytes.begin(), patch.bytes.end(),
              manf.bytes.begin() + static_cast<std::ptrdiff_t>(entry + 4));
  }
  // Patch the MANF and END entries: MANF follows the RIFF header, END is last. Their ids are placeholders
  // (all zero) until here, and their size/offset fields become readable only after the layout is known.
  {
    const std::size_t manfEntry = chunkEntryOffset(chunks.size());
    const char manfId[4] = {'M', 'A', 'N', 'F'};
    std::copy(manfId, manfId + 4, manf.bytes.begin() + static_cast<std::ptrdiff_t>(manfEntry));
    Writer patch;
    patch.u32(12);
    patch.u32(static_cast<std::uint32_t>(manfSize));
    patch.u32(0);  // a chunk cannot checksum itself; the loader skips MANF's CRC
    std::copy(patch.bytes.begin(), patch.bytes.end(),
              manf.bytes.begin() + static_cast<std::ptrdiff_t>(manfEntry + 4));
    const std::size_t endEntry = chunkEntryOffset(chunks.size() + 1);
    const char endId[4] = {'E', 'N', 'D', ' '};
    std::copy(endId, endId + 4, manf.bytes.begin() + static_cast<std::ptrdiff_t>(endEntry));
    Writer endPatch;
    endPatch.u32(endOffset);
    endPatch.u32(0);
    endPatch.u32(0);
    std::copy(endPatch.bytes.begin(), endPatch.bytes.end(),
              manf.bytes.begin() + static_cast<std::ptrdiff_t>(endEntry + 4));
  }

  // RIFF + MANF + chunks + END.
  std::vector<std::uint8_t> out;
  out.reserve(static_cast<std::size_t>(cursor));
  out.insert(out.end(), {'R', 'I', 'F', 'F'});
  {
    Writer size;
    size.u32(static_cast<std::uint32_t>(cursor - 8));
    out.insert(out.end(), size.bytes.begin(), size.bytes.end());
  }
  out.insert(out.end(), {'8', 'C', 'T', ' '});
  appendChunk(out, "MANF", manf.bytes);
  for (const ChunkData& chunk : chunks) appendChunk(out, chunk.id.c_str(), chunk.bytes);
  appendChunk(out, "END ", {});
  if (out.size() != cursor) return fail("Internal project layout error");
  if (outChunkCount != nullptr) *outChunkCount = static_cast<std::uint32_t>(chunks.size() + 2);
  return out;
}

std::optional<std::vector<std::uint8_t>> encodeProject(const Project& project, std::string* error) {
  return encodeProjectWithChunkCount(project, nullptr, error);
}

std::optional<Project> decodeProject(const std::vector<std::uint8_t>& bytes, std::string* error) {
  auto fail = [error](std::string message) -> std::optional<Project> {
    if (error != nullptr) *error = std::move(message);
    return std::nullopt;
  };
  if (bytes.size() < 12) return fail("Not a project file: too short for a RIFF header");
  if (std::memcmp(bytes.data(), "RIFF", 4) != 0 || std::memcmp(bytes.data() + 8, "8CT ", 4) != 0) {
    return fail("Not a project file: the RIFF form is not 8CT");
  }
  const std::uint32_t riffSize = static_cast<std::uint32_t>(bytes[4]) |
                                 (static_cast<std::uint32_t>(bytes[5]) << 8) |
                                 (static_cast<std::uint32_t>(bytes[6]) << 16) |
                                 (static_cast<std::uint32_t>(bytes[7]) << 24);
  if (static_cast<std::size_t>(riffSize) + 8 > bytes.size()) {
    return fail("Malformed project: the RIFF size runs past the file");
  }
  const std::size_t fileEnd = static_cast<std::size_t>(riffSize) + 8;

  std::map<std::string, std::pair<std::size_t, std::size_t>> spans;  // id -> (payload offset, size)
  std::size_t offset = 12;
  bool sawEnd = false;
  std::vector<std::uint8_t> manfBytes;
  while (offset + 8 <= fileEnd) {
    const std::string id(reinterpret_cast<const char*>(bytes.data() + offset), 4);
    const std::uint32_t size = static_cast<std::uint32_t>(bytes[offset + 4]) |
                               (static_cast<std::uint32_t>(bytes[offset + 5]) << 8) |
                               (static_cast<std::uint32_t>(bytes[offset + 6]) << 16) |
                               (static_cast<std::uint32_t>(bytes[offset + 7]) << 24);
    const std::size_t payload = offset + 8;
    if (payload + size > fileEnd) return fail("Malformed project: chunk '" + id + "' runs past the file");
    if (id == "MANF") manfBytes.assign(bytes.begin() + static_cast<std::ptrdiff_t>(payload),
                                       bytes.begin() + static_cast<std::ptrdiff_t>(payload + size));
    else if (id == "END ") sawEnd = true;
    else spans[id] = {payload, size};
    offset = payload + size + (size % 2);
  }
  if (manfBytes.empty()) return fail("Malformed project: no MANF chunk");
  if (!sawEnd) return fail("Malformed project: no END chunk (the file is truncated)");
  if (spans.count("SEQ0") == 0) return fail("Malformed project: no sequence chunk");
  if (spans.count("BANK") == 0) return fail("Malformed project: no bank chunk");
  if (spans.count("IMOD") == 0) return fail("Malformed project: no instrument-model chunk");

  Reader manifest{manfBytes};
  const std::uint32_t version = manifest.u32();
  if (version < 1 || version > kProjectVersion) {
    return fail("Unsupported project version " + std::to_string(version) + " (this build writes " +
                std::to_string(kProjectVersion) + ")");
  }
  const std::uint32_t flags = manifest.u32();
  Project project;
  project.nativeAnchor = (flags & 1u) != 0;
  project.embedSamples = (version < 3) ? true : ((flags & 32u) != 0);
  project.samplesStrippedOnSave = (version >= 3) && !project.embedSamples;
  project.sourceDriver = manifest.str();
  project.targetDriver = manifest.str();
  project.sourceName = manifest.str();
  project.sourceContainer = manifest.str();
  project.soundFontName = manifest.str();
  const std::uint32_t chunkCount = manifest.u32();
  if (!manifest.ok || chunkCount > kMaxChunkCount) {
    return fail("Malformed project: implausible chunk count");
  }
  // Verify the declared table against the chunks actually present: every declared chunk must exist with the
  // same size and CRC. (The writer lists MANF and END too; only data chunks can be checked here.)
  for (std::uint32_t i = 0; i < chunkCount; ++i) {
    std::string id(4, '\0');
    for (char& c : id) c = static_cast<char>(manifest.u8());
    const std::uint32_t chunkOffset = manifest.u32();
    const std::uint32_t chunkSize = manifest.u32();
    const std::uint32_t chunkCrc = manifest.u32();
    if (!manifest.ok) return fail("Malformed project: the manifest's chunk table is truncated");
    const auto it = spans.find(id);
    if (it == spans.end()) {
      if (id == "MANF" || id == "END ") continue;
      return fail("Malformed project: a manifest entry names a missing chunk '" + id + "'");
    }
    if (it->second.second != chunkSize) {
      return fail("Malformed project: chunk '" + id + "' has the wrong size");
    }
    const std::uint32_t actual = crc32(bytes.data() + it->second.first, it->second.second);
    if (actual != chunkCrc) return fail("Malformed project: chunk '" + id + "' fails its CRC check");
    (void)chunkOffset;
  }

  Reader seqReader{std::span<const std::uint8_t>(bytes.data() + spans["SEQ0"].first,
                                                 spans["SEQ0"].second)};
  if (!readSequence(seqReader, project.sequence, version) || !seqReader.atEnd()) {
    return fail(seqReader.error.empty() ? "Malformed project: the sequence chunk is not fully readable"
                                        : seqReader.error);
  }
  Reader bankReader{std::span<const std::uint8_t>(bytes.data() + spans["BANK"].first,
                                                  spans["BANK"].second)};
  if (!readBank(bankReader, project.bank, version) || !bankReader.atEnd()) {
    return fail(bankReader.error.empty() ? "Malformed project: the bank chunk is not fully readable"
                                         : bankReader.error);
  }
  Reader modelReader{std::span<const std::uint8_t>(bytes.data() + spans["IMOD"].first,
                                                   spans["IMOD"].second)};
  if (!readModel(modelReader, project.instrumentModel, version) || !modelReader.atEnd()) {
    return fail(modelReader.error.empty()
                    ? "Malformed project: the instrument-model chunk is not fully readable"
                    : modelReader.error);
  }
  if (const auto it = spans.find("NVEL"); it != spans.end()) {
    Reader velocityReader{std::span<const std::uint8_t>(bytes.data() + it->second.first,
                                                        it->second.second)};
    if (!readVelocities(velocityReader, project.sequence, project.velocities) ||
        !velocityReader.atEnd()) {
      return fail(velocityReader.error.empty()
                      ? "Malformed project: the velocity chunk is not fully readable"
                      : velocityReader.error);
    }
  }
  if (const auto it = spans.find("NIMG"); it != spans.end()) {
    project.nativeImage.assign(bytes.begin() + static_cast<std::ptrdiff_t>(it->second.first),
                               bytes.begin() + static_cast<std::ptrdiff_t>(it->second.first +
                                                                           it->second.second));
  }
  if (const auto it = spans.find("HUB0"); it != spans.end()) {
    project.hubJson.assign(bytes.begin() + static_cast<std::ptrdiff_t>(it->second.first),
                           bytes.begin() + static_cast<std::ptrdiff_t>(it->second.first +
                                                                       it->second.second));
  }
  if (const auto it = spans.find("SF2F"); it != spans.end()) {
    project.soundFont.assign(bytes.begin() + static_cast<std::ptrdiff_t>(it->second.first),
                             bytes.begin() + static_cast<std::ptrdiff_t>(it->second.first +
                                                                         it->second.second));
  }
  if (const auto it = spans.find("SPC0"); it != spans.end()) {
    project.sourceSnapshot.assign(bytes.begin() + static_cast<std::ptrdiff_t>(it->second.first),
                                  bytes.begin() + static_cast<std::ptrdiff_t>(it->second.first +
                                                                              it->second.second));
  }
  if (const auto it = spans.find("SBNK"); it != spans.end()) {
    Reader r{std::span<const std::uint8_t>(bytes.data() + it->second.first, it->second.second)};
    if (!readBank(r, project.sourceBank, version) || !r.atEnd()) {
      return fail(r.error.empty() ? "Malformed project: the source-bank chunk is not fully readable"
                                  : r.error);
    }
  }
  if (const auto it = spans.find("SMPL"); it != spans.end()) {
    Reader r{std::span<const std::uint8_t>(bytes.data() + it->second.first, it->second.second)};
    play::GcNativeMaterial mat;
    if (!readGcMaterial(r, mat) || !r.atEnd()) {
      return fail(r.error.empty() ? "Malformed project: the GC/Wii sample chunk is not fully readable"
                                  : r.error);
    }
    project.gcNativeMaterial = std::move(mat);
  }
  if (const auto it = spans.find("N64B"); it != spans.end()) {
    Reader r{std::span<const std::uint8_t>(bytes.data() + it->second.first, it->second.second)};
    codec::n64::N64NativeBank n64;
    if (!readN64NativeBank(r, n64) || !r.atEnd()) {
      return fail(r.error.empty() ? "Malformed project: the N64 bank chunk is not fully readable"
                                  : r.error);
    }
    project.n64NativeBank = std::move(n64);
  }
  if (const auto it = spans.find("SESS"); it != spans.end()) {
    Reader r{std::span<const std::uint8_t>(bytes.data() + it->second.first, it->second.second)};
    if (!readSessionState(r, project.sessionState) || !r.atEnd()) {
      return fail(r.error.empty() ? "Malformed project: the SESS state chunk is not fully readable"
                                  : r.error);
    }
  }
  if (const auto it = spans.find("BASE"); it != spans.end()) {
    Reader r{std::span<const std::uint8_t>(bytes.data() + it->second.first, it->second.second)};
    if (!readBaseState(r, project, version) || !r.atEnd()) {
      return fail(r.error.empty() ? "Malformed project: the BASE state chunk is not fully readable"
                                  : r.error);
    }
  }
  return project;
}

std::optional<SaveReport> saveProject(const std::string& path, const Project& project,
                                      std::string* error) {
  std::uint32_t chunkCount = 0;
  auto bytes = encodeProjectWithChunkCount(project, &chunkCount, error);
  if (!bytes.has_value()) return std::nullopt;
  const std::filesystem::path target(path);
  const std::filesystem::path parent = target.parent_path();
  if (!parent.empty()) {
    std::error_code mkEc;
    std::filesystem::create_directories(parent, mkEc);
  }
#ifdef _WIN32
  const unsigned long pid = static_cast<unsigned long>(GetCurrentProcessId());
  const std::filesystem::path temporary =
      parent / (target.filename().string() + ".tmp-" + std::to_string(pid));
  const std::wstring tmpW = temporary.wstring();
  const std::wstring dstW = target.wstring();
  HANDLE file = CreateFileW(tmpW.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    if (error != nullptr) *error = "Failed to open the project file for writing: " + path;
    return std::nullopt;
  }
  const std::uint8_t* ptr = bytes->data();
  std::size_t remaining = bytes->size();
  while (remaining > 0) {
    const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(remaining, 1u << 24));
    DWORD written = 0;
    if (!WriteFile(file, ptr, chunk, &written, nullptr) || written != chunk) {
      CloseHandle(file);
      DeleteFileW(tmpW.c_str());
      if (error != nullptr) *error = "Failed to write the project file: " + path;
      return std::nullopt;
    }
    ptr += written;
    remaining -= written;
  }
  if (!FlushFileBuffers(file)) {
    CloseHandle(file);
    DeleteFileW(tmpW.c_str());
    if (error != nullptr) *error = "Failed to flush the project file: " + path;
    return std::nullopt;
  }
  CloseHandle(file);
  if (!MoveFileExW(tmpW.c_str(), dstW.c_str(),
                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    DeleteFileW(tmpW.c_str());
    if (error != nullptr) *error = "Failed to atomically replace the project file: " + path;
    return std::nullopt;
  }
#else
  const std::filesystem::path temporary =
      parent / (target.filename().string() + ".tmp-0");
  {
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    if (!out) {
      if (error != nullptr) *error = "Failed to open the project file for writing: " + path;
      return std::nullopt;
    }
    out.write(reinterpret_cast<const char*>(bytes->data()),
              static_cast<std::streamsize>(bytes->size()));
    out.flush();
    if (!out) {
      if (error != nullptr) *error = "Failed to write the project file: " + path;
      std::error_code ignored;
      std::filesystem::remove(temporary, ignored);
      return std::nullopt;
    }
  }
  std::error_code renameError;
  std::filesystem::rename(temporary, target, renameError);
  if (renameError) {
    if (error != nullptr) *error = "Failed to replace the project file: " + renameError.message();
    std::error_code ignored;
    std::filesystem::remove(temporary, ignored);
    return std::nullopt;
  }
#endif
  SaveReport report;
  report.path = path;
  report.bytes = bytes->size();
  report.chunks = chunkCount;
  return report;
}

std::optional<Project> loadProject(const std::string& path, std::string* error) {
  auto bytes = readFileBytes(path, error);
  if (!bytes.has_value()) return std::nullopt;
  return decodeProject(*bytes, error);
}

}  // namespace akseq::project
