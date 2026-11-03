// Akao Sequencer — SoundFont 2 (SF2) import as a SOUND LIBRARY (docs/153 §153.7).
//
// The user's request: "we can import sf2 files as a sound library". This is the reader half of the SF2
// work (the exporter exists and the audit round fixed its defects): it parses a RIFF `sfbk` file into the
// editable catalog the Instruments tab and MIDI patch matching already consume
// (`config::InstrumentModel`), and keeps the PCM samples in an `Sf2File` so the full bank can be stored in
// a project file later (the user's decision of 2026-11-03: a SoundFont's full bank goes into the project).
//
// WHAT PLAYS AND WHAT DOES NOT. The editable model carries names, GM bank/patch, sample assignments,
// key-split regions and drum pieces; the PCM is kept as 16-bit mono here. Turning SF2 PCM into the
// PlayStation SPU-ADPCM bank the Player reads is a separate codec and is NOT done by this import — the
// library is a catalog plus stored samples today, and the report says so. Nothing is silently discarded:
// stereo samples are downmixed and counted, unsupported sample types are named, and the report carries the
// sample/preset/instrument/drum counts and the PCM memory figure.
//
// Deterministic English report lines, no file I/O beyond the path. Parse-bytes entry point for tests.

#ifndef AKSEQ_SF2_SF2_IMPORT_H
#define AKSEQ_SF2_SF2_IMPORT_H

#include "akseq/config/instrument_model.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace akseq::sf2 {

struct Sf2Sample {
  std::string name;
  std::uint32_t sampleRate = 44100;
  int unityKey = 60;
  int fineTuneCents = 0;
  bool loop = false;
  std::uint32_t loopStart = 0;
  std::uint32_t loopEnd = 0;
  std::vector<std::int16_t> pcm;  // mono 16-bit frames
};

struct Sf2Zone {
  int keyLow = 0;
  int keyHigh = 127;
  int rootKey = -1;  // -1 = the sample's own unity key
  int sampleIndex = -1;
};

struct Sf2Instrument {
  std::string name;
  std::vector<Sf2Zone> zones;
};

struct Sf2PresetZone {
  int keyLow = 0;
  int keyHigh = 127;
  int instrumentIndex = -1;
};

struct Sf2Preset {
  std::string name;
  int program = 0;
  int bank = 0;
  std::vector<Sf2PresetZone> zones;
};

struct Sf2File {
  std::string name;  // the INAM library name when present, else the file name
  std::vector<Sf2Sample> samples;
  std::vector<Sf2Instrument> instruments;
  std::vector<Sf2Preset> presets;
};

// The parse + the editable instrument catalog, plus the deterministic report lines.
struct Sf2ImportResult {
  Sf2File file;
  config::InstrumentModel model;
  std::vector<std::string> report;  // English diagnostics; includes every named loss
  std::size_t pcmBytes = 0;         // PCM kept, mono 16-bit bytes
  // THE ORIGINAL FILE BYTES, copied so the `.8CT` project can embed the FULL SoundFont (the user's
  // 2026-11-03 decision) without asking for the file again. Empty only for a caller that constructed the
  // result by hand.
  std::vector<std::uint8_t> sourceBytes;
};

// Parse a RIFF/sfbk file. `error` receives one sentence on failure.
[[nodiscard]] std::optional<Sf2ImportResult> importSf2File(const std::string& path,
                                                           std::string* error = nullptr);

// The same read from memory (tests and the future `.8CT` loader).
[[nodiscard]] std::optional<Sf2ImportResult> parseSf2Bytes(const std::vector<std::uint8_t>& bytes,
                                                           std::string* error = nullptr);

// The editable model alone, for callers that already hold an Sf2File (project restore).
[[nodiscard]] config::InstrumentModel buildInstrumentModel(const Sf2File& file);

}  // namespace akseq::sf2

#endif  // AKSEQ_SF2_SF2_IMPORT_H
