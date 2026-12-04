// Akao Sequencer — Impulse Tracker (.it) OUTPUT writer: the canonical model back to a module.
//
// =============================================================================
// WHY THIS FILE EXISTS, AND WHAT IT IS NOT
// =============================================================================
//
// The user asked for Impulse Tracker input AND output (2026-10-24). `it_module.h` is the byte-level
// container, `it_import.h` maps a module into the canonical song model, `it_bank.h` turns a module's
// samples into the bank/instrument model — and this header is the opposite direction: it builds a
// `codec::it::Module` from `codec::akao::Sequence` + `play::AkaoBank` (+ optionally the
// `config::InstrumentModel` and `edit::NoteVelocities` the session holds) and serialises that Module to
// IT 2.14 bytes.
//
// THE SPLIT IS DELIBERATE, and it is the same split the other writers use. Stage 1 (`moduleFromSong`)
// is the semantic mapping: timeline, tempo, patterns, sample decode, instruments. Stage 2
// (`writeItFile`) is the container serialiser: header, offset tables, packed cells, sample data. The
// serialiser is a pure function of a `Module` (docs/83 §2: no file I/O, no globals), so it can be tested
// on a hand-built Module and used for a pass-through re-save of a parsed file without a song. Stage 1 is
// where every judgement call lives, and it reports all of them through `ExportReport`.
//
// `exportItFile` is the one-call convenience the driver adapter / tool uses; it is exactly
// `moduleFromSong` followed by `writeItFile`.
//
// =============================================================================
// THE FORMAT IS ITTECH.TXT
// =============================================================================
//
// Every field written here is from Jeffrey Lim's ITTECH.TXT (2.14), cross-checked against the OpenMPT
// structure definition (`ITTools.h`, which is the same layout as `MPT_BINARY_STRUCT`s) and against the
// independent Python writer `I:\music work\spc\it2amk\pyIT.py` (read for section ORDER only — see the
// notes on the sample/instrument header sizes below). Nothing here is copied from either.
//
//   * file header           192 bytes, "IMPM" at 0, channel pan/volume tables at 0x40/0x80
//   * order list            u8 entries: pattern number, 254 = skip, 255 = end
//   * offset tables         instrument, sample and pattern parapointers (absolute file offsets)
//   * pattern               u16 packedLength + u16 rows + 4 reserved, then S3M-style cells
//   * instrument (modern)   554 bytes, "IMPI", keyboard map, three envelopes
//   * sample                80 bytes, "IMPS", decoded PCM at the end of the file
//
// THE TWO HEADER SIZES THAT LOOK WRONG AND ARE RIGHT. ITTECH.TXT says the modern instrument is "547
// bytes, but 554 are written", and the sample header is 80 bytes including a DOS filename of 12
// characters + NUL. The instrument's 7 spare bytes are the `filename[13]`'s NUL (1) + the two tracker
// fields `trkvers`/`nos` (3) + the 4-byte tail IT saves to keep the size identical to the old 554-byte
// instrument (4) + the reserved byte (1) — i.e. the 554 is fully laid out in `ITTools.h` and this file
// writes it field by field. Nothing is guessed.
//
// =============================================================================
// THE TIMING LAW (the part that makes an export sound like the song)
// =============================================================================
//
// An IT tick lasts 2.5/IT_tempo seconds and 24 ticks make a beat, so an IT row at speed S (S ticks)
// lasts S * 2.5 / IT_tempo seconds. The model's tick at ppqn P and tempo B lasts 60 / (P*B) seconds.
// One IT tick is therefore m model ticks when
//
//     IT_tempo = 2.5 * P * B / (60 * m)        i.e.  P * B / (24 * m)
//
// with m = 1 (one IT tick == one model tick) unless that tempo would exceed the format's ceiling of 255.
// Consequences, both documented in docs/141 §2:
//
//   * an imported .it has ppqn = 24, so its own tempo round-trips to itself;
//   * an FF7-shaped song has ppqn = 48, so it gets IT_tempo = 2 * modelBpm — a 120 BPM song writes
//     T=240, which is the same musical speed, not a double-speed export;
//   * m > 1 only happens for very fast songs (P*B > 24*255), and halves/divides the tick resolution;
//   * the IT tempo field is a whole number in 32..255, so a fractional BPM is rounded (reported).
//
// ROWS. A song of T model ticks needs T / (S*m) rows. Axx is ticks per row and does NOT change the
// musical tempo (Txx is per IT tick), so the speed is a readability/resolution trade, not a pitch of
// playback. The user's 2026-11-06 law: prefer a coarse, readable grid and hold sub-row events at their
// exact ticks with the note delay (SDx) and note cut (SCx) commands, each of which reaches 15 IT ticks
// into the row. Candidates from {1,2,3,4,6,8,12} are tried coarsest-first (even before odd), kept only
// when EVERY event tick lands inside that 15-tick reach, and the grid must keep at least 4 rows per beat
// (relaxed to 2, then to any fitting speed) before the law falls back to the old smallest-speed export —
// the case that genuinely needs per-tick rows. Non-note cells (volume/pan/tempo) still quantise to the
// rounded row; the largest |row*(S*m) - tick| over them is reported in ticks (and milliseconds). Notes
// and note-ends are exact whenever SDx/SCx could reach them.
//
// =============================================================================
// WHAT THE MAPPING DOES, AND WHAT IT CANNOT
// =============================================================================
//
// Notes: `key - 12` (ITTECH C-0..B-9 is the model's key 12..131), so an AKAO/FF7 middle-C key of 72
// becomes IT note 60, which is exactly the "C-5" that `C5Speed` is defined at. A tie or rest emits no
// cell (IT notes last until the next note/note-off), and `writeNoteOffs` emits a `===` Note Off cell at
// the tick where the model's note actually ends (including its ties), which is what preserves staccato
// lengths through an export. A `^^^` Note Cut is written where an instantaneous-release command ends the
// note; `~~~` Note Fade is never invented (the model bakes a fade as a volume ramp).
//
// Volume — THE TWO CONCEPTS THE MODEL KEEPS APART: a `NoteVelocities` table is the editor's per-note
// velocity, while 0xA3 Volume / 0xA8 Expression are the sequence's own amplitude automation. IT has ONE
// volume-column byte and an importer reads it as both, so folding them together turns automation into
// velocity on re-import (measured on the corpus: 312 -> 699 velocity entries). When the table is passed,
// a note row carries ONLY `round(velocity * 64 / 127)` (empty at the default 127) and the automation stays
// on its own rows as Set Volume cells; when it is not passed (the FF7-shaped export) the note row carries
// the effective level, because IT's channel-volume state does not survive an instrument change. 0xA9 fades
// are expanded to one cell per row with the Player's own linear law. Pan: 0xAA Set Pan / 0xAB Pan Fade
// become `Xxx` cells; a row whose effect column is already taken uses the volume column's Pan command
// instead. 0xB4/0xB5 vibrato, 0xB8/0xB9 tremolo and 0xBC/0xBD pan LFO become `Hxy`/`Rxy`/`Yxy` —
// re-set on EVERY row the effect sounds (IT's LFOs run only while the command is set), with a non-default
// waveform planted as S3x/S4x/S5x on the row before the run starts (the AKAO sine maps to IT's power-on
// sine and needs no cell; the rate is converted through `play::lfoRateHzForCode` and the depth linearly
// rescaled to IT's 0..15 field; both are reported). 0xCC SlurOn / 0xCD SlurOff: the first note of a run
// attacks, later notes become `G FF` glide targets with no instrument column and no note-off inside the
// run — the AKAO slur's "retune, do not re-attack".
//
// Tempo: timeline tempo events (0xE8, a 16-bit SPU period read back through `edit::bpmForPeriod`) become
// header tempo + `Txx` cells at their rows. A song loop the model carries as an uncounted loop region
// (`0xCA LoopAgain`) becomes a `Bxx` (and, when the loop does not start on a pattern boundary, a
// `Cxx`) at the song's last row; a looping track is written as ONE PASS (its model events, cut at its own
// LoopAgain tick), because `Bxx` performs the repeat and the expanded timeline's padding would otherwise
// duplicate the body's first note on the loop-end row. Envelopes: every instrument carries its bank
// articulation's SPU ADSR as its volume envelope — attack, decay, a sustain loop and the release a
// note-off (`===`) follows, measured by simulating the Player's own envelope generator — so a note-off
// releases instead of sounding forever; a 128 fadeout is the backstop. The Module serialiser (stage 2)
// round-trips whatever envelopes a parsed module carries. Samples: ONLY the articulations the song's
// notes play are written (the user's 2026-11-06 item 3 — a full AKAO bank goes far past what IT can
// load), each decoded from its PSX ADPCM run.
//
// The PSX ADPCM run is decoded with the project's own
// `chip::spu::decodeBlock` (the same decoder the player and the SF2 exporter use), the end is the
// articulation run delimited by its own end-flagged block (bounded by the next articulation's start /
// the section end), and the loop comes from the SPU addresses (`spuLoop - spuStart`, block aligned). The
// C-5 rate is the model's own pitch law made explicit:
//
//     C5Speed = kPitchRegisterRate * 2^((72 - unityKey)/12 + fineTuneCents/1200)
//
// which is `AkaoBank::pitchFor`'s semitone law evaluated at the key the IT note mapping calls C-5. The
// `storedRateHz` field is NOT multiplied in: the bank builders fold the difference between the stored
// rate and the chip's 44100 into `unityKey`/`fineTuneCents` (`play::rateTuningShift`), so multiplying it
// again would detune the sample by that same offset. A test pins this against a folded 32 kHz row.
//
// Instruments: with a `config::InstrumentModel` (the IT import path) every model instrument becomes an
// `IMPI` header, so the instrument list/names/count survive; the PATTERN's instrument column, however, is
// chosen by PROGRAM: the canonical model selects sound by 0xA1 program, and a source IT keyboard map
// (with transposition) cannot be inverted from the model. The writer proves the chosen model instrument's
// written-key entry names the program's articulation, fills an unassigned key in (a transposed map's
// blank), and appends a synthesised 1:1 instrument only on a genuine conflict — all counted. Without a
// model there is one IT instrument per bank program with a 1:1 keyboard map, which is the FF7-shaped
// export. The AKAO per-instrument autovibrato and the baked ADSR events have no home in an envelope-off
// module and are reported, not invented.
//
// =============================================================================
// NEVER PRODUCE A FILE OUR OWN PARSER REJECTS
// =============================================================================
//
// Every field is clamped to the format's ranges before it is written: orders <= 256, patterns <= 240,
// instruments and samples <= 255 (the instrument keyboard map's sample byte is 1..255, so 256 samples
// could not be addressed from an instrument), pattern rows 1..65535, pan 0..64/0..255, volume 0..64,
// tempo 32..255, speed 1..255, loop points inside the sample. A caller that hands in more than the
// format holds gets a diagnostic and a clamped module, never a silently malformed one; the acceptance
// test re-reads every produced file through `readItFile`.
//
// The report's `diagnostics` is deterministic, English and untranslated (drivers emit diagnostics; the
// shell localises presentation — it_module.h's rule).

#ifndef AKSEQ_CODEC_IT_IT_WRITE_H
#define AKSEQ_CODEC_IT_IT_WRITE_H

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/it/it_module.h"
#include "akseq/config/instrument_model.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/hub/hub_score.h"
#include "akseq/play/akao_bank.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace akseq::codec::it {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// THE FORMAT'S OWN LIMITS, in the units the writer has to clamp to.
inline constexpr int kMinItTempo = 32;    // ITTECH: tempo 32..255
inline constexpr int kMaxItTempo = 255;
inline constexpr int kMinItSpeed = 1;
inline constexpr int kMaxItSpeed = 255;
// The rows-per-pattern values the writer will choose from: the standard tracker set. Not every integer
// from 1 to 12 is here for the same reason a tracker's "speed" menu is not: these are the divisions
// that keep a beat on a row boundary (a 12-tick row is two rows per beat at 24 ticks/beat, and so on).
inline constexpr int kSpeedChoices[] = {1, 2, 3, 4, 6, 8, 12};
inline constexpr int kSpeedChoiceCount = static_cast<int>(sizeof(kSpeedChoices) / sizeof(kSpeedChoices[0]));

// =============================================================================
// ONE EXPORT'S OPTIONS
// =============================================================================
struct WriteOptions {
  // The song name in the header (26 bytes). The canonical model carries no title, so the caller
  // supplies one; the default is a stable label rather than an empty name.
  std::string songName = "Akao Sequencer export";
  // An optional song message (special flag bit 0). Stored with CR line endings and a terminating NUL,
  // exactly as ITTECH.TXT describes. Empty writes no message and leaves the special flag clear.
  std::string message;
  // The BPM used when the sequence carries no tempo event at tick 0, and the BPM a transport would show
  // before any tempo event. Matching `PlayerOptions::defaultBpm` keeps an export at the same speed as
  // the app's own playback of the same model.
  double defaultBpm = 120.0;
  // Rows in every pattern. 64 is the tracker norm, is what an empty pattern's null offset means, and is
  // what the row/speed choice budgets against.
  int rowsPerPattern = kDefaultRows;
  // Format ceilings in the writer's own units; defaulted to the format's, but a caller doing a
  // deliberately small export may lower them.
  std::size_t maxPatterns = static_cast<std::size_t>(kMaxPatterns);
  std::size_t maxOrders = static_cast<std::size_t>(kMaxOrders);
  std::size_t maxInstruments = 255;  // the keyboard map's sample byte is 1..255, so 256 is unusable
  std::size_t maxSamples = 255;
  // Emit a Note Off cell at the end of every note whose model duration ends before the next note on
  // that track. Without it a tracker holds every note to the next onset (the format has no duration
  // field), which flattens staccato. An imported module's own `===` cells arrive as model events and
  // are written from those, not from this flag.
  bool writeNoteOffs = true;
  // THE SOURCE'S FILTER COMMANDS ARE KEY-TRACKED, NOT TRACKER VALUES (docs/220 §6d, docs/221 §9).
  //
  // Both a module and Conker BFD's compact-sequence driver reach this writer through the model's `0xE1`
  // command, and the two mean different things. Impulse Tracker's `Zxx` is an ABSOLUTE value on its own
  // curve, `fc = 130.813 * 2^(x/24)` Hz (calibrated against IT 2.14's FLTRCAL.WAV). Conker's `n_cspctrl.c`
  // states `CC34` as an offset in semitones from 64 at the sounding sample's base key:
  //
  //     fc = 440 * 2^((key - keyBase + CC34 - 64) / 12) Hz
  //
  // so the same byte `64` means 130.8 Hz as a `Zxx` and 440 Hz on a note at its base key, and the note's own
  // key moves the corner by two Z units per semitone. Copying the byte is therefore a miscalibration that
  // grows with the distance from the base key (measured on `Rock Solid`: a bass note three octaves down came
  // out two octaves bright). When this flag is set the writer resolves each command against the note it
  // applies to and writes the equivalent `Zxx`; the conversion is per note because `Zxx` cannot key-track.
  //
  // The N64 family's only filter source is Conker's naudio driver, so the IT driver sets this from
  // `OutputRequest::sourceDriverId == "n64"`. A future N64 source with a different filter unit must state it
  // here rather than inherit this one.
  bool filterCutoffKeyTracked = false;
};

// =============================================================================
// WHAT THE EXPORT DID
// =============================================================================
//
// Every number a report, a test or a tool needs to state what happened, in the writer's own units.
// `ok` is false only when stage 1 refused; a success with non-empty `diagnostics` is the normal case for
// a real song (something always cannot be represented).
struct ExportReport {
  bool ok = false;
  std::string error;

  // --- timing ---
  int ppqn = 0;              // the model's ppqn
  int speed = 1;             // IT Axx initial speed: IT ticks per row
  int tickScale = 1;         // model ticks per IT tick (m above; 1 unless the tempo needed it)
  int rowsPerPattern = kDefaultRows;
  std::int32_t songEndTick = 0;  // the last model tick the export covers
  int totalRows = 0;             // rows of music written
  double initialBpm = 0.0;       // the model's opening BPM
  int initialTempo = 0;          // the header's IT tempo for that BPM
  int tempoChanges = 0;          // Txx cells written
  int tickScaleReason = 0;       // 1 = m raised for the tempo ceiling
  // The largest distance between an event's model tick and the row it landed on, in model ticks, and
  // the same figure in milliseconds at the opening tempo.
  int quantiseErrorTicks = 0;
  double quantiseErrorMs = 0.0;
  bool truncated = false;  // the song did not fit even at the fastest allowed speed

  // --- what was written ---
  int patternCount = 0;
  int orderCount = 0;
  int instrumentCount = 0;
  int sampleCount = 0;      // samples with data
  std::int64_t noteCells = 0;
  std::int64_t noteOffCells = 0;
  std::int64_t volumeCells = 0;
  std::int64_t panCells = 0;
  std::int64_t effectCells = 0;   // Hxy/Ixy/Yxy/Xxx/Txx/Axx total
  std::int64_t lfoCells = 0;      // subset of effectCells: H/I/Y
  std::int64_t velocitiesFolded = 0;  // per-note velocities written into Set Volume cells
  int glideCells = 0;             // `G FF` slur-target cells (they are effect cells too)
  int glideApproximations = 0;    // slur targets that could not glide (program change / column taken)
  int noteDelays = 0;             // SDx cells: sub-row note onsets at their exact tick (item 2)
  int delayedCuts = 0;            // SCx cells: sub-row instant-release ends cut at their exact tick
  int retriggerRuns = 0;          // Qxy drum-roll runs written (the user's 2026-11-07 item)
  int retriggerCells = 0;         // Q0y cells written across those runs
  int retriggerOverriddenEffects = 0;  // Q cells that displaced a command in the effect column
  int cutsOverriddenEffects = 0;  // SCx cells that displaced a command in the effect column
  int panCellsFoldedToHeader = 0;  // constant-pan Xxx cells replaced by the channel's default pan
  int instrumentsDeduplicated = 0;  // byte-identical written instruments merged into their first copy
  int pitchBendRuns = 0;            // 0xA4 bends written as Exx/Fxx portamento runs
  int shortInstruments = 0;         // "short" instrument copies created (envelope ends the note)
  int shortInstrumentNotes = 0;     // notes ended by a short copy instead of a cut cell
  // NOTES ENDED BY A CUT THE SOURCE ITSELF STATED. Only an .it module can state one (its `^^^` row), which
  // the import carries as a `0xB2` marker; every other source's note end is a `===` release, because the
  // instrument's own envelope is what says how the note ends. A non-zero count from a non-IT source is a
  // defect, not a setting.
  int sourceCutNotes = 0;
  // INSTRUMENTS WHOSE SOURCE ENVELOPE FADES TO SILENCE WHILE THE KEY IS STILL DOWN. A tracker envelope has one
  // sustain point and cannot say "release from wherever you are", so such a note is ended by a per-length
  // "short" copy; a note held past the source's fade sounds longer than the source in the module.
  int heldFadeInstruments = 0;
  // THE SEQUENCE'S OWN ENVELOPE (docs/229 §229.5 item 7): the AKAO track patches its ADSR register with 0xAD..0xBF
  // commands, which the writer used to drop. A note whose track register differs from its bank row's envelope is
  // written through a COPY of the instrument carrying that register. `trackEnvelopeCapped` counts notes that could
  // not get a copy (the variant cap or the instrument ceiling) and therefore kept the row's envelope.
  int trackEnvelopeVariants = 0;
  int trackEnvelopeNotes = 0;
  int trackEnvelopeCapped = 0;
  int drumInstruments = 0;          // per-drum-key instruments built from 0EC kit records
  int drumNotes = 0;                // notes placed through a kit record
  int glideOverriddenEffects = 0;   // G FF cells that displaced a command on a slur-target row
  int bendsOverriddenEffects = 0;   // Exx/Fxx cells that displaced a command on a bend row
  int samplesUnused = 0;          // bank samples the song never plays; not written (item 3)
  std::size_t sampleDataBytes = 0;
  std::size_t fileBytes = 0;

  // --- the song loop ---
  bool looped = false;
  int loopRow = -1;

  // --- everything that was approximated or dropped, one line per class ---
  std::vector<std::string> diagnostics;
};

// =============================================================================
// THE ONE-CALL EXPORT
// =============================================================================

// Build the module and serialise it. `model` and `velocities` are optional (null is the FF7-shaped
// export). `bank` may be an empty bank for a song with no notes; a note without a bank articulation
// gets no instrument column and is counted in the diagnostics.
[[nodiscard]] Result<std::vector<std::uint8_t>> exportItFile(
    const codec::akao::Sequence& sequence, const play::AkaoBank& bank,
    const config::InstrumentModel* model = nullptr,
    const edit::NoteVelocities* velocities = nullptr, const WriteOptions& options = {},
    ExportReport* report = nullptr, const hub::HubScore* hub = nullptr);

// =============================================================================
// STAGE 1 — the canonical model to a container module
// =============================================================================

// Build the in-memory module. This is the semantic half: timeline expansion, tempo map, pattern cells,
// sample decode and tuning, instruments. It never fails on a song that cannot be fully represented —
// that is what `report.diagnostics` is for — only when an input makes no valid module possible (an
// empty/absurd sequence or a ceiling that cannot be honoured at all).
[[nodiscard]] Result<Module> moduleFromSong(const codec::akao::Sequence& sequence,
                                           const play::AkaoBank& bank,
                                           const config::InstrumentModel* model = nullptr,
                                           const edit::NoteVelocities* velocities = nullptr,
                                           const WriteOptions& options = {},
                                           ExportReport* report = nullptr,
                                           const hub::HubScore* hub = nullptr);

// =============================================================================
// STAGE 2 — the container module to bytes
// =============================================================================

// Serialise a module. Pure: same Module in, same bytes out. Sanitises everything the format bounds
// (orders <= 256, patterns <= 240, instruments/samples <= 255, loop points inside the sample, tempo and
// flags ranges) and writes the fields the Module carries — including envelopes a parsed module holds,
// which the model -> module path leaves off. Extra diagnostics (a clamped count, a coerced empty
// pattern) go to `diagnostics` when it is non-null.
//
// The bytes are a complete IT 2.14 module. Errors: `UnsupportedValue` when the module cannot be
// represented inside the format's ceilings (more than 240 patterns, or more than 256 orders);
// `CorruptHeader` when there is no usable content at all (an order list that is empty AND patterns that
// are empty would produce a file with no way in — the writer emits one empty pattern + one order
// instead, so this cannot fire today).
[[nodiscard]] Result<std::vector<std::uint8_t>> writeItFile(
    const Module& module, std::vector<std::string>* diagnostics = nullptr);

// =============================================================================
// THE LAWS, EXPOSED SO A TEST CAN ASSERT THEM SEPARATELY FROM THE BYTES
// =============================================================================

// The C-5 rate an IT sample must carry so that a bank articulation plays at the model's pitch. This is
// `AkaoBank::pitchFor`'s law at IT note 60, which is model key 72:
//
//     kPitchRegisterRate * 2^((72 - unityKey)/12 + fineTuneCents/1200)
//
// clamped to the sample header's 1..9,999,999 field. `storedRateHz` is deliberately not an argument: it
// is folded into the two tuning fields by the bank builders, and applying it twice is a detune.
[[nodiscard]] std::uint32_t c5SpeedForUnity(int unityKey, int fineTuneCents) noexcept;

// The IT tempo that makes one IT tick last exactly `tickScale` model ticks of a BPM at `ppqn`:
// round(ppqn * bpm / (24 * tickScale)), clamped to the format's 32..255.
[[nodiscard]] int itTempoForBpm(double bpm, int ppqn, int tickScale) noexcept;

// The IT-note <-> model-key mapping (IT note + 12 == model key) is defined ONCE, in `it_bank.h`:
// `modelKeyForItNote` / `itNoteForModelKey` / `kItNoteModelKeyOffset`. This header deliberately does not
// declare a second copy — one law in one place, and a TU that includes both headers and `it_import.h` must
// keep compiling (the driver adapters and tools do exactly that).

}  // namespace akseq::codec::it

#endif  // AKSEQ_CODEC_IT_IT_WRITE_H
