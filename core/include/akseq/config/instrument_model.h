// The instrument / sample model. See docs/12-instrument-sample-model.md.
//
// WHY THIS EXISTS. The application used to conflate three things under one word:
//
//   * `AkaoArticulation` IS the sample - it carries the SPU address, the loop point, the envelope and
//     the pitch. That is correct and this file does not replace it.
//   * `InstrumentNames` is a flat map { articulation index -> name } loaded from `names.json`. So a NAME
//     is keyed to a position, which means it cannot follow a sample if the bank is re-ordered.
//   * THE INSTRUMENT - the thing a `ProgramChange` selects - had no name and no record anywhere. The UI
//     showed sample names in the track list and called them instruments.
//
// THIS FILE SPLITS THEM. A `Sample` names and documents a thing that makes a sound; an `Instrument`
// names and documents a thing a sequence selects, and ASSIGNS samples to itself. For FF4-7 that
// assignment is one-to-one (the user's stated assumption); FF8 and FF9 need many-to-one, which is why
// the assignment is a list rather than a single index.
//
// MIGRATION IS LOSSLESS BY CONSTRUCTION: `modelFromBank` attaches each name in `names.json` to the SAMPLE
// at that index. An existing file therefore produces exactly the sample names the app shows today, and
// the instrument names default to something usable before anyone edits anything.

#ifndef AKSEQ_CONFIG_INSTRUMENT_MODEL_H
#define AKSEQ_CONFIG_INSTRUMENT_MODEL_H

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "akseq/config/instrument_names.h"

namespace akseq::config {

// WHAT A THING IS, as a classification the user owns. Not inferred at play time: the sequence's own
// 0xEC/0xED is a per-track RUNTIME state and is deliberately not folded in here, because an instrument
// one track plays as a kit and another plays melodically has no correct static value. See docs/12 7.2.
enum class InstrumentKind : std::uint8_t {
  Melodic = 0,
  Drum = 1,
};

// One sample: the bank's articulation, plus the two pieces of documentation the user asked for.
struct Sample {
  int id = -1;                 // stable: the bank's articulation index
  std::string name;            // editable; migrated from names.json
  std::string source;          // editable free text: where this sample came from
  int generalMidiPatch = -1;   // editable; -1 means "not assigned"
  int generalMidiBank = 0;     // editable: MIDI bank number (0..127)
  // Address and pitch are REPORTED here for the UI, and are the bank's values, not the user's. They are
  // copies rather than references so a view can be handed a Sample without also holding the bank.
  std::uint32_t spuStart = 0;
  std::uint32_t spuLoop = 0;
  int unityKey = 72;
  int fineTuneCents = 0;
};

// One instrument: the thing a ProgramChange selects.
struct Instrument {
  int program = 0;                     // the Akao program number, 0..127
  std::string name;                    // EDITABLE AND INDEPENDENT of any sample name
  std::string source;                  // editable free text
  int generalMidiPatch = -1;           // editable; -1 means "not assigned"
  int generalMidiBank = 0;             // editable: MIDI bank number (0..127)
  InstrumentKind kind = InstrumentKind::Melodic;
  std::vector<int> samples;            // SAMPLE IDS assigned to this instrument, in order
  // DERIVED, NOT AUTHORITATIVE: whether any sequence event selects this instrument as a drum kit.
  // Evidence, kept beside the user's `kind` rather than replacing it - where the two disagree the user's
  // value wins, and the disagreement is worth SHOWING rather than resolving. docs/12 7.2.
  bool observedDrumUse = false;
};

struct InstrumentModel {
  std::vector<Sample> samples;
  std::vector<Instrument> instruments;

  [[nodiscard]] bool empty() const noexcept { return instruments.empty() && samples.empty(); }

  [[nodiscard]] const Instrument* instrumentForProgram(int program) const noexcept;
  [[nodiscard]] const Sample* sampleById(int id) const noexcept;
  [[nodiscard]] Sample* sampleById(int id) noexcept;

  // Look up instrument / sample by GM bank and patch number
  [[nodiscard]] const Instrument* instrumentForGm(int bank, int patch) const noexcept;
  [[nodiscard]] const Sample* sampleForGm(int bank, int patch) const noexcept;

  // The name to show for a program: the instrument's own name, or a stable fallback built from the
  // program number. NEVER a sample name - that was the conflation this file exists to undo.
  [[nodiscard]] std::string labelForProgram(int program) const;

  // The name to show for a sample: its own name, or "#<id>" so an unnamed one still reads.
  [[nodiscard]] std::string labelForSample(int id) const;
};

// PERSISTENCE. The user's fields - a source note, a GM patch number, an instrument's own name, the
// melodic/drum flag and the assigned-sample list - have nowhere to live in `names.json`, which is a
// flat `{index: name}` map keyed to an articulation position and nothing more. So they go in a SECOND
// file beside the bank, and `names.json` keeps working exactly as it does today.
//
// ONE FILE, TWO WRITERS, NO COUPLING: this is a separate manifest, not a replacement. An existing
// `names.json` loads first (establishing sample names), then this manifest overlays whatever the user
// has edited. That is why the format carries a version and why an unknown key is IGNORED rather than
// fatal - a manifest written by a later build must not stop an earlier one from opening the bank.
//
// `key=value` lines, one per setting, following the same tolerant shape as `akseq::config::Settings`:
// integers are parsed strictly so a typo cannot become a silent value, and every malformed line is
// reported rather than dropped. There is no JSON dependency here on purpose.
[[nodiscard]] std::string writeManifest(const InstrumentModel& model);

// Parse into `model`, leaving fields the file does not mention untouched - so this can be applied over a
// model already built from `names.json`. Returns false only when nothing could be read at all; a file
// with a few bad lines still returns true and reports them through `error`.
bool parseManifest(const std::string& text, InstrumentModel& model, std::string* error = nullptr);

// Parse instrument JSON (such as instruments.json with GM patch and bank mappings).
// Tolerant parser: supports both { "id": "name" } and { "id": { "name": ..., "gm_patch": ..., "gm_bank": ..., "is_drum": ... } }
bool loadInstrumentJson(const std::string& jsonText, InstrumentModel& model, std::string* error = nullptr);

// Write instrument JSON representing the model's samples/instruments with GM patches and bank numbers.
[[nodiscard]] std::string writeInstrumentJson(const InstrumentModel& model);

// Build the model from a bank's articulation count plus whatever names were loaded.
//
// LOSSLESS MIGRATION: every name in `names` lands on the SAMPLE with that index, so the Samples list
// shows exactly what the instrument list shows today and nothing is lost. Each instrument defaults to
// the name of its single assigned sample while the assignment is one-to-one (FF4-7), which keeps the
// track list working before the user edits anything.
//
// `programCount` is 128 for Akao. Instruments are created for every program, because a sequence may
// select any of them and an absent record is indistinguishable from a silent one.
[[nodiscard]] InstrumentModel modelFromBank(std::size_t articulationCount, const InstrumentNames& names,
                                            int programCount = 128);

}  // namespace akseq::config

#endif  // AKSEQ_CONFIG_INSTRUMENT_MODEL_H
