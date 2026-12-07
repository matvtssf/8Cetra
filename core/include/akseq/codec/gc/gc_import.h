// Akao Sequencer — GameCube JAudio: the input's projection into the central hub.
//
// WHAT THIS IS. The input driver's job (docs/189 D189-1/D189-2) is to hand the hub a `hub::HubScore`: the
// song's events in the hub's neutral vocabulary, the instrument map, and the source's samples KEPT IN THEIR
// SOURCE ENCODING. This module does exactly that from a `GcSetImage` plus one sequence slot: the BMS bytecode
// is decoded (`gc_bms.h`), the bank/wave systems give the instrument→sample map (`gc_audio_archive.h` +
// `gc_hub_material.h`), and the result is a `HubScore` + the `GcHubMaterial` whose frames a target engine
// consumes. NO sample conversion happens here (no PSX ADPCM encode): that is the output target's bake
// (`gc_bake_to_psx.h` for the named PS1 fallback, docs/189 D189-6).
//
// WHAT IS PROJECTED, MEASURED: notes (pitch + source transpose, velocity/127, gate-tick duration), track ids,
// program changes (0xE3) and bank select (0xE2) as `HubProgramChange`, tempo (0xE0 BPM values at their ticks),
// ticks-per-quarter from the timebase register 0x62, the loop (the measured back-edge: start tick from the
// command at the loop-start offset, end tick at the jump), the instrument regions and the source-encoded
// samples with their loop/rate/root key.
//
// WHAT IS NOT PROJECTED (named in the report, never defaulted, S-13): the GC envelope/oscillator material
// (`[?]` law), velocity-layer volume/pitch scaling beyond the first layer, percussion maps, and the sections
// of the BAA this increment does not read (sound-table rows, BSC sound effects). A document whose command
// stream contains an unobserved opcode fails by name (UnknownOpcode with its offset).
//
// Pure function of bytes: no file I/O, no UI, no globals (docs/83 §2).

#pragma once

#include "akseq/codec/gc/gc_bms.h"
#include "akseq/codec/gc/gc_hub_material.h"
#include "akseq/codec/gc/gc_set.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/hub/hub_score.h"

#include <cstddef>
#include <string>
#include <vector>

namespace akseq::codec::gc {

struct GcImportOptions {
  // The bank to use (-1 = the one the document's first 0xE2 bank-select names, else the first bank).
  int bankId = -1;
};

// ONE PLAYABLE INSTRUMENT OF THE DOCUMENT: the source's own (bank, program) pair, numbered by the order the
// document first uses it. A TP song selects banks PER TRACK (`0xE2`), so one song can need rows from several
// IBNK banks; the fallback bake numbers these pairs 0..N-1 and the display model's 0xA1 events carry that
// slot, which keeps a single AKAO program byte meaningful across banks.
struct GcInstrumentSlot {
  int bankId = -1;
  int program = -1;
};

struct GcImportResult {
  hub::HubScore score;             // AUTHORITATIVE: the hub projection the target engine plays
  GcHubMaterial material;          // the source-encoded samples a target engine converts; never PSX bytes here
  // THE DOCUMENT THE EDITOR VIEWS DRAW (2026-11-14). This family has no AKAO-shaped source stream, so the
  // canonical model is BUILT from the projected notes for display only: one note event per hub note (tick,
  // key, written span and sounding duration), one canonical track per source track id, the measured
  // ticks-per-quarter. It is not a decodable source and must never be re-encoded as one; playback reads
  // `score` (docs/189 D189-1/D189-2), and the report says so.
  codec::akao::Sequence sequence;
  std::vector<std::string> report;
  std::string documentName;
  std::vector<int> banksUsed;             // every bank the document's per-track 0xE2 selects, first-use order
  std::vector<GcInstrumentSlot> instrumentSlots;  // slot order === the display model's 0xA1 operand
  int bankId = -1;                        // the first bank (the report's primary)
  std::size_t noteCount = 0;
  std::size_t trackCount = 0;
};

// Import the set's sequence slot `sourceSlot` into the hub. Named refusals: out-of-range slot, a set with no
// JAudio v2 audio archive (the Wind Waker demo's JAI v1 container), an unobserved BMS command (with offset),
// a bank that does not resolve, a document with no notes.
[[nodiscard]] Result<GcImportResult> importGcSong(const GcSetImage& set, std::size_t sourceSlot,
                                                  const GcImportOptions& options = {});

// THE TEMPO MAP THE IMPORT PROJECTS (docs/236). A JAS document states its tempo with `0xE0 <BPM>` and the
// engine plays ONE path through the document, but the static walker records BOTH sides of every conditional
// branch it cannot evaluate. A position-dispatch document (Twilight Princess `field_link_day.bms`) therefore
// hands the import the tempos of every position handler on one clock, each at the tick of whichever
// conditional jump reached it first, and a map keyed by tick keeps whichever the walk visited last. So the
// map is built from the path that takes NO conditional branch - the sequence's own default playback - and the
// branch tempos are counted, not projected.
//
// `conditionalCommands` counts the 0xE0 commands that sat on a conditional branch. When the default path
// states no tempo at all the branch tempos ARE used (the pre-2026-12-06 behaviour, kept rather than inventing
// a tempo for a document whose default path is unknowable) and `fallbackCommands` says how many.
struct GcTempoProjection {
  std::vector<hub::HubTempoPoint> points;  // ascending tick; never empty (the engine default is 120 BPM)
  std::size_t conditionalCommands = 0;     // 0xE0 commands on a conditional branch
  std::size_t fallbackCommands = 0;        // ... of which were projected because there is no other tempo
  std::int32_t conditionalFirstTick = 0;
  std::int32_t conditionalLastTick = 0;
  double conditionalSlowestBpm = 0.0;
  double conditionalFastestBpm = 0.0;
};

// Pure function of a decoded sequence: the projection `importGcSong` writes into `HubTiming::tempoMap`.
[[nodiscard]] GcTempoProjection projectTempoMap(const GcBmsSequence& sequence);

}  // namespace akseq::codec::gc
