// Akao Sequencer — Impulse Tracker (.it) module container: the decoded SOURCE structure.
//
// =============================================================================
// WHY THIS FILE EXISTS, AND WHAT IT IS NOT
// =============================================================================
//
// The user asked for Impulse Tracker input AND output support (2026-10-24). That is two drivers and one
// container, and this header is the container: it is the byte-level .it file, decoded into plain data —
// header, orders, patterns, instruments, samples (with their PCM already decoded) — and NOTHING about the
// canonical song model. Mapping this into `codec::akao::Sequence` + `play::AkaoBank` is `it_import.h`'s
// job, and turning the canonical model back into a module is `it_write.h`'s. Keeping the three apart is
// the same split the DS/SFC/NES codecs use, and it is what lets the parser be tested against an
// independent implementation without a player.
//
// WHAT A DRIVER OWNS. `looksLikeItFile` is the cheap structural predicate an `InputDriver::canRead`
// needs; `readItFile` is the whole parse. Both are PURE functions of the bytes (docs/83 §2): no file I/O,
// no UI, no globals.
//
// =============================================================================
// SOURCES OF TRUTH (there is no ambiguity left to research)
// =============================================================================
//
//   * ITTECH.TXT, Jeffrey Lim's own format reference for Impulse Tracker 2.14/2.15. It defines every
//     field offset, the pattern cell packing, the volume-column and effect-column value spaces, the
//     sample compression schemes and the instrument envelope layout.
//   * The official 1990s source the user pointed us at, https://github.com/herrnst/impulsetracker —
//     IT's own Pascal/assembler code, which is the authority for EFFECT SEMANTICS (what a vibrato
//     speed/depth/waveform actually does per tick, NNA/DCT/DCA, envelope carry). The importer cites it
//     where semantics matter.
//   * Two independent implementations on this machine, used as cross-checks, never copied:
//     `I:\music work\spc\it2amk\pyIT.py` (+ `pyitcompress.py`, which is a reference decompressor) and
//     the OpenMPT/ModPlug sources under `I:\music work\Trackers`.
//   * A 469-file real corpus under `I:\music work` — FF remixes, OpenMPT autosaves, 2.00-era files —
//     which is what "supported" has to mean in practice. Fixtures are NOT committed (dossier D9).
//
// WHERE THE SEMANTICS LIVE. A cell's `effect`/`volume` bytes are stored RAW here, exactly as the file
// says. Their meaning (letters, memory rules, per-tick behaviour) belongs to the importer, because the
// same raw value means different things under the header flags (`oldEffects`, `linearSlides`,
// `linkEffectMemory`) and because the model it maps into is the importer's target, not the container's.
//
// =============================================================================
// WHAT "DECODED" MEANS HERE
// =============================================================================
//
//   * Pattern cells are resolved THROUGH the file's "last value" memory: a cell carries the effective
//     note/instrument/volume/effect a tracker would show, not the repeat bit that produced it. A writer
//     can always write every value explicitly, so nothing is lost in that direction.
//   * Sample PCM is decoded to canonical signed 16-bit samples, MONO-INTERLEAVED with `channels` 1 or 2,
//     at the sample's OWN rate (`c5Speed`): 8-bit unsigned/signed, delta encodings, IT 2.14 and IT 2.15
//     compression and stereo all become plain frames here so no consumer has to know the schemes.
//   * The instrument envelopes are decoded to their 25 node points with their own value ranges
//     (volume 0..64, pan 0..64, pitch signed env value).
//
// A parser that cannot decode a PART must not fail the whole module: the fields it could not establish
// are reported in `diagnostics` and left at their defaults, because a 1990s corpus is full of slightly
// malformed files and the user's requirement is that the music plays. Only a file that is not an IT
// module at all fails.

#ifndef AKSEQ_CODEC_IT_IT_MODULE_H
#define AKSEQ_CODEC_IT_IT_MODULE_H

#include "akseq/base/error.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::it {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// --- the format's own ceilings (ITTECH.TXT) ---------------------------------
inline constexpr int kMaxChannels = 64;       // 64 pattern channels; the user's "it supports 64 tracks"
inline constexpr int kDefaultRows = 64;       // a pattern's rows field is u16 but 64 is the norm
inline constexpr int kMaxPatterns = 240;      // order entries are u8: 0..239 are pattern numbers
inline constexpr int kMaxOrders = 256;        // the order list length field is u16, IT sticks to 256
inline constexpr int kMaxInstruments = 256;   // insNum is u16, but the usable range is 1..255
inline constexpr int kMaxSamples = 256;       // smpNum likewise
inline constexpr int kEnvelopePoints = 25;    // every IT envelope has exactly 25 node slots
inline constexpr int kKeyboardKeys = 120;     // the instrument keyboard table: C-0..B-9

// --- note column values (ITTECH.TXT "Pattern data / note") -------------------
// 0..119 are C-0..B-9. IT's player also accepts 120..127 as pitches above B-9 (the editor does not
// offer them, but converted files contain them: 136 cells in one corpus module); the parser preserves
// those, so a consumer should test `note <= kNoteMax` rather than assume it. The three high values are
// commands, not pitches; any other byte >= 0x80 is IT's note fade (the parser normalises it to
// kNoteFade).
inline constexpr int kNoteMin = 0;
inline constexpr int kNoteMax = 119;
inline constexpr std::uint8_t kNoteFade = 253;  // "~~~": let the envelope's release run, no cut
inline constexpr std::uint8_t kNoteCut = 254;   // "^^^": cut the note (fast release)
inline constexpr std::uint8_t kNoteOff = 255;   // "===": key off (envelope release)

// In every cell, a field that the file's channel-mask did not carry (or a repeat with no history) is
// "none". The struct uses a signed value so that no valid raw byte can collide with "absent".
inline constexpr int kNone = -1;

// --- order-list entries ------------------------------------------------------
inline constexpr std::uint8_t kOrderEnd = 255;   // the song ends here
inline constexpr std::uint8_t kOrderSkip = 254;  // skip this order position (an unplayed slot)

// =============================================================================
// THE MIDI MACRO CONFIGURATION (docs/221)
// =============================================================================
//
// IT's pattern `Zxx` / `SFx` commands are not fixed effects: they execute strings from the module's own
// MIDI macro configuration, which the file may embed (Special bit 3, 4896 bytes = 153 fields x 32: nine
// global macros, sixteen parametered macros SF0-SFF, then 128 fixed macros Z80-ZFF). When nothing is
// embedded IT's DEFAULT configuration applies: SF0 is `F0F000z` (set the resonant filter's cutoff) and
// Z80-Z8F are `F0F001xx` with xx stepping 00,08,..78 (resonance in 16 steps); everything else is empty.
//
// The default is applied at construction, so a module with no embedded block still answers every Zxx with
// the command IT itself would run. `embedded` records which of the two states the file was in.
struct MidiMacroConfig {
  static constexpr int kGlobalCount = 9;
  static constexpr int kParameteredCount = 16;
  static constexpr int kFixedCount = 128;
  static constexpr int kFieldBytes = 32;

  std::array<std::string, kGlobalCount> global;
  std::array<std::string, kParameteredCount> parametered;
  std::array<std::string, kFixedCount> fixed;
  bool embedded = false;

  MidiMacroConfig();  // IT's default configuration (see the comment above)
};

// =============================================================================
// PATTERNS
// =============================================================================

// One channel of one row: the effective values a tracker shows. `effect` and `volume` are RAW (see the
// header comment) — the importer is the only consumer that interprets them, together with the header's
// flags, and it does so once.
struct Cell {
  // 0..127 (C-0..B-9 for 0..119, and 120..127 are pitches IT's player accepts above B-9), one of the
  // three command bytes above (128..253 are normalised to kNoteFade), or kNone = no note.
  std::int16_t note = kNone;
  std::int16_t instrument = kNone;  // 1-based instrument/sample number as the file stores it
  std::int16_t volume = kNone;      // raw volume-column byte (0..64 set volume, above = commands)
  std::int16_t effect = kNone;      // raw effect-column byte (1..26 = A..Z; 0 = no effect but a column)
  std::uint8_t param = 0;           // the effect column's parameter byte

  [[nodiscard]] bool empty() const noexcept {
    return note == kNone && instrument == kNone && volume == kNone && effect == kNone;
  }
};

struct Row {
  // Sized to the pattern's channel count (the highest channel the pattern actually addresses).
  std::vector<Cell> cells;

  [[nodiscard]] bool silent() const noexcept {
    for (const Cell& cell : cells) {
      if (!cell.empty()) return false;
    }
    return true;
  }
};

struct Pattern {
  // False for an order-list position whose pattern offset was 0 (an empty pattern slot). IT stores such
  // positions as null offsets and they still occupy a pattern number, so the index space is preserved.
  bool present = false;
  int rows = kDefaultRows;
  int channels = 0;  // highest channel whose mask was set anywhere in the pattern, +1
  std::vector<Row> rowsData;

  // The cell at (row, channel), or a shared empty cell when either index is outside the pattern. A
  // present pattern always has `rows` rows; each row's cells are `channels` long (Row::cells is sized to
  // the pattern's own channel count, see Pattern::channels), so asking for a channel the pattern never
  // addresses yields the empty cell rather than reading out of bounds.
  [[nodiscard]] const Cell& cell(int row, int channel) const noexcept {
    static constexpr Cell kEmptyCell{};
    if (row < 0 || channel < 0) return kEmptyCell;
    const auto r = static_cast<std::size_t>(row);
    const auto c = static_cast<std::size_t>(channel);
    if (r >= rowsData.size() || c >= rowsData[r].cells.size()) return kEmptyCell;
    return rowsData[r].cells[c];
  }
};

// =============================================================================
// SAMPLE INSTRUMENTS (the modern format, IT 2.04 and later)
// =============================================================================

// One envelope node: `tick` is the envelope's own tick counter, `value` is in the envelope kind's units
// (volume 0..64, pan 0..64, pitch -32..+32).
struct EnvelopePoint {
  int tick = 0;
  int value = 0;
};

enum class EnvelopeKind : std::uint8_t {
  Volume = 0,
  Panning = 1,
  Pitch = 2,
};

struct Envelope {
  EnvelopeKind kind = EnvelopeKind::Volume;
  bool enabled = false;
  bool loopEnabled = false;
  bool sustainEnabled = false;
  // IT 2.14+: the envelope's "carry" bit (bit 3, 0x08, of the flags byte): the node values are stored
  // as signed differences from the previous node. The parser normalises the NODES to absolute values (so
  // a consumer never has to apply it) and records the flag for a writer that wants to reproduce the file.
  // (Bit 7, 0x80, is not carry: on the PITCH envelope it marks a filter envelope instead — see `filter`.)
  bool carry = false;
  // Pitch envelope only: bit 7 of its flags byte turns it into an IT 2.14 filter envelope (its values are
  // then filter coefficients, not pitch). Recorded so a consumer does not misread it as pitch.
  bool filter = false;
  int loopBegin = 0;
  int loopEnd = 0;
  int sustainBegin = 0;
  int sustainEnd = 0;
  int pointCount = 0;
  std::array<EnvelopePoint, kEnvelopePoints> points{};
};

// ONE instrument: the thing a pattern cell's instrument column selects. It carries the keyboard map (the
// thing the user's requirement 6 is about: "instruments that use those samples and mapped") and the three
// envelopes plus the per-instrument autovibrato, all of which the importer bakes into the sequence where
// the canonical model cannot carry them.
struct Instrument {
  bool present = false;
  std::string filename;  // 12 bytes in the file, informational
  std::string name;      // 26 bytes, informational (shown in the instrument list)
  // New Note Action / Duplicate Check. The importer reports these where the model cannot express them.
  int nna = 0;   // 0 cut, 1 continue, 2 note off, 3 note fade
  int dct = 0;   // duplicate check type
  int dca = 0;   // duplicate check action
  std::uint16_t fadeOut = 0;  // volume fade-out in ticks, per the NNA
  // Pitch pan separation / centre / volume: IT's own panning model around the sample.
  int pitchPanSeparation = 0;  // PPS
  int pitchPanCentre = 60;     // PPC
  int globalVolume = 128;      // 0..128
  int defaultPan = 128;        // 0..64 with 128 = "off/derive", or 0..64 from bit 7 of the flags
  int randomVolume = 0;
  int randomPanning = 0;
  // Initial filter state. `filterCutoffSet`/`filterResonanceSet` are bit 7 of the file's IFC/IFR byte:
  // IT's "use this value" bit (the value itself is 0..127). They are kept separate from the value so a
  // writer can reproduce the byte: a parsed 0x7F without the bit is "no setting", not "cutoff 127".
  int filterCutoff = 0;        // IFC, 0..127
  int filterResonance = 0;     // IFR, 0..127
  bool filterCutoffSet = false;
  bool filterResonanceSet = false;
  int midiChannel = 0;
  int midiProgram = 0;
  int midiBank = 0;
  // THE KEYBOARD MAP, indexed by the WRITTEN key (0..119). `keyboardNote` is the pitch the sample is
  // played at (key transposition); `keyboardSample` is the 1-based sample number, 0 for "no sample".
  std::array<int, kKeyboardKeys> keyboardNote{};
  std::array<int, kKeyboardKeys> keyboardSample{};
  Envelope volumeEnvelope{EnvelopeKind::Volume};
  Envelope panEnvelope{EnvelopeKind::Panning};
  Envelope pitchEnvelope{EnvelopeKind::Pitch};
  // The four bytes after the pitch envelope (header offset 0x226). They are NOT IT auto-vibrato — in an
  // IT module auto-vibrato is a SAMPLE property (see Sample::vibrato*). IT writes padding there, and
  // OpenMPT stores its extended-sample-map marker "XTPM"/"MPTX" in them. They are decoded raw in file
  // order so a writer can reproduce the bytes; a consumer must not treat them as musical vibrato.
  int vibratoSpeed = 0;
  int vibratoDepth = 0;
  int vibratoSweep = 0;
  int vibratoWaveform = 0;  // raw fourth byte
};

// =============================================================================
// SAMPLES
// =============================================================================

// One sample: its header fields and its decoded PCM. `pcm` is canonical signed 16-bit, interleaved when
// `channels == 2`, `lengthFrames * channels` values long. Rate is `c5Speed` (the rate at which the sample
// sounds at C-5); the importer is what decides whether to trust or rescale that.
struct Sample {
  bool present = false;  // the "sample associated with this header" flag (bit 0)
  std::string filename;  // 12 bytes, informational
  std::string name;      // 26 bytes, the sample list's label
  int globalVolume = 64;  // 0..64
  int volume = 64;        // default volume, 0..64
  // Storage shape as the file declares it. For files older than IT 2.14 the stereo bit is a known-bogus
  // flag (old IT versions failed to clear it when importing samples); such a sample is decoded as MONO,
  // `stereo` is cleared to match the PCM, and a diagnostic records the workaround. `channels` is the
  // authority on the decoded interleave.
  bool sixteenBit = false;
  bool stereo = false;
  bool compressed = false;     // IT sample compression (2.14 or 2.15 — the schemes differ; both decoded)
  bool looped = false;
  bool sustainLooped = false;
  bool pingPongLoop = false;
  bool pingPongSustain = false;
  // Conversion flags byte, kept raw for the writer; the PCM above is already normalised.
  std::uint8_t convert = 1;
  bool hasDefaultPan = false;
  int defaultPan = 32;  // 0 = left, 32 = centre, 64 = right
  // Sizes and loop points are in FRAMES (not bytes, not stereo pairs).
  std::uint32_t lengthFrames = 0;
  std::uint32_t loopBegin = 0;
  std::uint32_t loopEnd = 0;
  std::uint32_t c5Speed = 8363;
  std::uint32_t sustainBegin = 0;
  std::uint32_t sustainEnd = 0;
  // The sample header's own vibrato (used in sample mode; ITTECH "Vibrato" on a sample header).
  int vibratoSpeed = 0;
  int vibratoDepth = 0;
  int vibratoSweep = 0;
  int vibratoWaveform = 0;
  int channels = 1;  // 1 or 2: the decoded PCM's interleave
  std::vector<std::int16_t> pcm;
  // The raw bytes as stored, for a writer that wants to re-emit a sample verbatim: the plain PCM bytes for
  // an uncompressed sample (file byte order, before the conversion the PCM above already applied) and the
  // COMPRESSED byte stream (block headers included) for a compressed one. Empty when the sample did not
  // come from a file (a writer that built the module in memory).
  std::vector<std::uint8_t> rawBytes;

  [[nodiscard]] std::size_t frameCount() const noexcept { return lengthFrames; }
};

// =============================================================================
// THE MODULE
// =============================================================================

struct Header {
  std::string songName;   // 26 bytes
  std::string message;    // the song message, when the special bit says one is attached
  // Counts as stored. The vectors below are authoritative after a parse: an order entry may point past
  // patNum in a malformed file, and the parser reports that rather than resizing the pattern list.
  int orderCount = 0;
  int instrumentCount = 0;
  int sampleCount = 0;
  int patternCount = 0;
  int createdWithVersion = 0;     // Cwtv: 0x0214 = IT 2.14, 0x0215 = IT 2.15, 0x4101 = OpenMPT ...
  int compatibleWithVersion = 0;  // Cmwt: the format generation the file actually uses
  // Flags word: bit 0 stereo, 1 "vol0 optimisations" (unused), 2 use instruments, 3 linear slides,
  // 4 old effects, 5 link effect memory (Gxx to E/F), 6 MIDI pitch controller, 7 request embedded MIDI
  // configuration. (Bits 8+ are not IT's; some trackers use them, so they are preserved in `flags` only.)
  bool stereo = false;
  bool useInstruments = false;
  bool linearSlides = false;
  bool oldEffects = false;
  bool linkEffectMemory = false;
  bool midiPitchControllers = false;
  std::uint16_t flags = 0;
  // Special word: bit 0 message attached, 1 edit history present, 2 row highlights valid, 3 MIDI macro
  // configuration embedded. Only the message and the MIDI configuration are decoded here.
  std::uint16_t special = 0;
  bool hasMessage = false;
  bool hasMidiConfig = false;
  int globalVolume = 128;   // 0..128
  int mixVolume = 48;       // 0..128
  int initialSpeed = 6;     // ticks per row
  int initialTempo = 125;   // BPM
  int separation = 128;     // 0..128 stereo separation
  int pitchWheelDepth = 0;  // PWD
  int highlightMinor = 4;   // rows per beat highlight
  int highlightMajor = 16;  // rows per measure highlight
  // Channel panning with the "disabled channel" bit MASKED OFF: 0 (left) .. 64 (right), 32 = centre,
  // 100 = surround. A header byte of 0xFF means "channel not configured" and becomes the IT default
  // centre. The muted state of the file's byte is in `channelMuted`. (channelVolume is clamped 0..64.)
  std::array<std::uint8_t, kMaxChannels> channelPan{};
  std::array<std::uint8_t, kMaxChannels> channelVolume{};
  // Bit 7 of the file's channel-pan byte: the channel is disabled (notes are not played; effects in it
  // still run). Kept apart from channelPan so a consumer can mute without re-deriving it.
  std::array<bool, kMaxChannels> channelMuted{};
};

struct Module {
  Header header;
  std::vector<std::uint8_t> orders;  // raw entries: pattern number, kOrderEnd or kOrderSkip
  std::vector<Pattern> patterns;
  std::vector<Instrument> instruments;
  std::vector<Sample> samples;
  // The embedded (or default) MIDI macro configuration: what `Zxx`/`SFx` actually execute in this
  // module. Never empty: construction fills IT's defaults, and a parsed block replaces them.
  MidiMacroConfig midiMacros;
  // Everything the parser wants the user to know: a sample whose compression it had to approximate, an
  // order entry past the pattern list, an instrument in the pre-2.04 format. Deterministic order, English
  // (the shell localises presentation; drivers emit diagnostics).
  std::vector<std::string> diagnostics;
};

// =============================================================================
// API
// =============================================================================

// THE STRUCTURAL PREDICATE for an InputDriver::canRead. Cheap and total: "IMPM" at offset 0, a plausible
// header size, and count/offset fields that fit the buffer. It does NOT parse patterns or samples.
[[nodiscard]] bool looksLikeItFile(std::span<const std::uint8_t> bytes) noexcept;

// THE PARSE. Fails only when the bytes are not an IT module that can be walked at all (too small, wrong
// magic, an offset table that leaves the buffer). Everything recoverable lands in `diagnostics`.
[[nodiscard]] Result<Module> readItFile(std::span<const std::uint8_t> bytes);

// "IT 2.15" / "OpenMPT 1.29" etc., from the Cwtv field, for a provenance line in the UI and the report.
// Untranslated, like a format version everywhere else in this project.
[[nodiscard]] std::string itVersionText(const Module& module);

// A compact deterministic text rendering of the container (counts, patterns, instruments, samples) for a
// headless report and for a test digest. Never includes sample PCM or a full pattern dump.
[[nodiscard]] std::string toText(const Module& module);

}  // namespace akseq::codec::it

#endif  // AKSEQ_CODEC_IT_IT_MODULE_H
