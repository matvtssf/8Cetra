// Akao Sequencer — Nintendo 64 "Audioseq" / Music Macro Language: the per-ABI opcode tables.
//
// WHAT THIS IS. The first-generation Nintendo EAD N64 music engine is a byte-code interpreter: a sequence
// script spawns channels, a channel script starts up to four layer scripts, and a layer script plays notes
// from a bank. The three ABIs this round supports — Super Mario 64 (docs/165) and Ocarina of Time /
// Majora's Mask (docs/166) — are the SAME machine with DIFFERENT byte tables: control-flow, timing and
// section nesting are shared; the opcode values, a few operand widths and the bank model differ.
//
// WHY A TABLE AND NOT THREE DECODERS. One walker over three `constexpr` tables means one place where a
// branch/loop off-by-one can live, and it makes the synthetic tests in `tests/n64_seq.cpp` possible: a
// fixture is assembled from the SAME table the decoder reads, so test and decoder cannot drift. The values
// themselves are the format docs' facts (docs/165 §6 for SM64, docs/166 §5 for OoT/MM); this header and
// `mml_abi.cpp` are the only place in the product where an opcode number appears (docs/167 §167.2.2).
//
// THE TICK GRID IS 48 TICKS PER QUARTER NOTE IN ALL THREE ABIs, which is the model's own PPQN
// (`codec::akao::kPpqn`) — so a decoded timeline maps to the canonical model without a rescale. The
// per-ABI clock constants (tick calls/s, clock deviation) are carried for the report, never baked.
//
// EVIDENCE. Every table row below is tagged in `mml_abi.cpp` with its format-doc section; no opcode value
// is invented here. docs/170's census is the corpus-level check that a row is complete (unknown-opcode
// count 0 over every sequence of both games).
//
// This module is data: no file I/O, no UI, no globals (docs/83 §2).

#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

namespace akseq::codec::n64 {

// WHICH GAME ABI AN MML STREAM IS WRITTEN FOR. Detected structurally when the container/table can say so
// (a ROM's audio table, a set's descriptor); a mismatch is refused by name, never guessed.
enum class MmlAbiId : std::uint8_t {
  Unknown = 0,
  Sm64 = 1,
  Oot = 2,
  Mm = 3,
  Conker = 4,
  GoldenEye = 5,
  BanjoKazooie = 6,
  Dk64 = 7,
  BanjoTooie = 8,
};

// WHAT A COMMAND DOES, not what it is called. The walker switches on these; the per-ABI tables map opcode
// bytes onto them. This is the design's firewall against an invented opcode value, and the import mapper
// (`n64_import.cpp`) switches on the same vocabulary instead of on bytes.
enum class MmlCommandKind : std::uint8_t {
  Unknown = 0,
  // ---- flow (all sections) ----
  End,        // end of script / return from call at depth > 0
  Delay,      // advance this script's clock
  DelayOne,   // one-tick delay shorthand
  Jump,       // absolute jump
  JumpRelative,  // PC-relative jump
  BranchIf,   // conditional branch (condition decoded by the walker from context)
  Call,       // push return, jump
  Return,     // pop a call/loop frame without jumping
  LoopBegin,  // push return + loop count
  LoopEnd,    // decrement loop count / repeat or pop
  BreakLoop,  // pop the innermost frame without jumping
  // ---- sequence context ----
  Tempo, Transpose, Rtranspose, Mute, MuteScale, MuteBehavior, Volume, ChangeVolume, VolumeScale, VolumeMode,
  InitChannels, DisableChannels, LoadChannel, LoadChannelRelative, LoadSequence, RunSequence, StopSequence,
  LoadImmediate, StoreSequence, LoadResource, ScriptCounter, DynamicCall, Random,
  TestChannel, StopChannel, ReserveNotes, UnreserveNotes, SetShortGateTable, SetShortVelocityTable,
  SetNoteAllocation, LoadIo, StoreIo, SubIo, GetVariation, SetVariation, SubVariation, TestChannelDisabled,
  // ---- channel context ----
  Instrument, Soundfont, FontInstrument, LoadSample, EnvelopeSelect, ReleaseRate, NotePriority, Priority,
  Gain, Pan, PanWeight, Bend, BendFine, FreqScale, VibratoFreq, VibratoDepth, VibratoDelay,
  VibratoFreqLinear, VibratoDepthLinear, Reverb, ReverbIndex, Sustain,
  LoadLayer, LoadLayerRelative, TestLayer, FreeLayer, DynamicLayer, LoadFilter, FilterOn, FreeFilter,
  CombFilter, DynamicTable, DynamicTableToPtr, DynamicCallTable, RandomPtr, RandomVelocity, RandomGate,
  PtrAdd, MemRead, MemWrite, LoadPtrFromTable, StorePtrToSequence, // channel-level engine ops
  // ---- layer context ----
  Note,             // note command with an inline pitch (masked opcode)
  NoteNoDelay,      // note form that does not advance the clock
  NoteVelocityGate, // note form with velocity+gate operands but no own delay (OoT/SM64 `notevg`)
  ShortNote,        // short-note table form (OoT short mode / SM64 short forms)
  Legato, LegatoOff, Portamento, PortamentoOff, LayerEnvelope, LayerPan, LayerStereo,
  // ---- shared diagnostic ----
  Reserved,  // a byte the ABI documents as reserved/undefined; never executed

  // ---- vocabulary appended while filling the per-ABI tables (docs/165 §6, docs/166 §5) ----
  // Appended AFTER every pre-existing value so the committed numbering is unchanged; the walker and the
  // import mapper (`n64_import.cpp`) switch on the same list. Each maps at least one documented command.
  Nop,               // documented no-op (SM64 SEQ 0xD8/0xD9; OoT SEQ unk_EF reads and discards its operands)
  TempoChange,       // signed tempo delta (SM64 SEQ addtempo, OoT SEQ tempochg)
  And,               // TR &= immediate
  Subtract,          // TR -= immediate
  LargeNotesOn,      // CHAN: layer note commands use the large-note operand layout (SM64 C4, OoT noshort)
  LargeNotesOff,     // CHAN: layer note commands use the short-note operand layout (SM64 C3, OoT short)
  Hang,              // CHAN: freeze this channel's script forever (SM64 chan_hang)
  Stereo,            // stereo/headset effect bits (SM64 chan setstereo..., OoT effects/stereo)
  LoadPtr,           // TP = sequence offset (OoT ldptr)
  PtrToDynamicTable, // DYNTBL = TP (OoT ptrtodyntbl)
  DynamicTableLookup,// DYNTBL = (DYNTBL16[0])[DYNTBL8[TR]] (OoT dyntbllookup)
  ValueFromTable,    // TR = DYNTBL8[TR] (OoT dyntblv)
  SampleBook,        // samplebook mode (OoT samplebook)
  LoadParams,        // load the 8 channel parameter bytes from a sequence offset (OoT ldparams)
  Params,            // set the 8 channel parameters in one command (OoT params; 8 operand bytes)
  VibratoReset,      // reset vibrato/filter/gain/sustain state (OoT vibreset)
  IgnoreDrumPan,     // layer stops taking pan from the drum (OoT nodrumpan)
  ShortVelocity,     // short-note velocity: immediate or from a 16-entry sequence table (0xC1 / 0xD0+i)
  ShortGate,         // short-note gate: immediate or from a 16-entry sequence table (0xC9 / 0xE0+i)
  ShortDuration,     // short-note default duration/play-percentage (0xC3)
  MmUnmapped,        // documented MM-only command whose semantics are TODO in the decomp: width decoded,
                     // never interpreted (docs/166 §6.2). Not an unknown byte: it IS in the table.
  BranchIfRelative,  // conditional branch, target = after-instruction + signed operand (OoT rbltz/rbeqz)
};

// WHICH SCRIPT CONTEXT A COMMAND IS LEGAL IN. A bit mask because one decoded byte can be legal in more than
// one context on paper; the walker's CURRENT context always selects exactly one table, so a command whose
// row's bits do not include the current context is counted as unknown, never guessed.
inline constexpr std::uint8_t kMmlSectionSequence = 1u << 0;
inline constexpr std::uint8_t kMmlSectionChannel = 1u << 1;
inline constexpr std::uint8_t kMmlSectionLayer = 1u << 2;
inline constexpr std::uint8_t kMmlSectionAll = kMmlSectionSequence | kMmlSectionChannel | kMmlSectionLayer;

// HOW A `var` OPERAND IS ENCODED. The format docs' own rules, not an inference:
//   * Sm64Var: SM64's compressed 1-2 byte value (docs/165 §5.2);
//   * MidiVar: OoT/MM's MIDI-style 1-2 byte value (docs/166 §4.2);
//   * None:    the ABI has no variable operand encoding (a row with argBytes == -1 is then a table bug).
enum class MmlVarEncoding : std::uint8_t { None = 0, Sm64Var = 1, MidiVar = 2 };

// NOTE-FAMILY OPERAND LAYOUT. The note commands carry gate/velocity/length operands in a per-form order; the
// walker reads them through this enum so the table stays data (the inline pitch is `opcode & inlineMask`):
//   None            -> not a note row
//   Sm64Notedvg     -> pitch (inline), var delay, u8 velocity, u8 gate          (docs/165 §6.3)
//   Sm64Notedv      -> pitch (inline), var delay, u8 velocity (gate 0 = full)   (docs/165 §6.3)
//   Sm64Notevg      -> pitch (inline), u8 velocity, u8 gate, delay = last delay (docs/165 §6.3)
//   OotNotedv       -> pitch (inline), var delay, u8 velocity (gate 0 = full)   (docs/166 §5.3)
//   OotNotevg       -> pitch (inline), u8 velocity, u8 gate, delay = last delay (docs/166 §5.3)
//   OotNotedvg      -> pitch (inline), var delay, u8 velocity, u8 gate          (docs/166 §5.3)
// The SHORT-note forms are not rows: they reuse the same three base bytes and are selected by the channel's
// `largeNotes` flag (SM64 starts in short mode and every corpus channel turns it on, docs/165 §4.7; OoT `short`
// mode, docs/166 §4.5). The walker switches the operand layout on `LargeNotesOn`/`LargeNotesOff` state.
enum class MmlNoteForm : std::uint8_t {
  None = 0,
  Sm64Notedvg,
  Sm64Notedv,
  Sm64Notevg,
  OotNotedv,
  OotNotevg,
  OotNotedvg,
};

// ONE OPCODE'S DECODE RULE. `argBytes` is the number of fixed operand bytes after the opcode byte:
//    0     -> no operands
//    > 0   -> that many operand bytes
//    -1    -> exactly one `var` operand, read with the ABI's own encoding (`varEncoding`)
//    -2    -> THE BYTE IS NOT A DOCUMENTED COMMAND IN ANY CONTEXT of this ABI: its operand width is
//             unknown, so the walker must stop the script rather than guess (totality law, docs/167 §167.2.3
//             item 7). This is the default so a hole in a table is a hole, never a silent zero-width command.
// For NOTE ROWS (`noteForm != None`) the operand layout is the note form's, and `argBytes` is metadata only:
// it counts the operand bytes that follow the inline pitch and a leading `var` (e.g. Sm64Notedvg -> 2).
// `Portamento` is the one data-dependent row (u8 mode, u8 target, then `var`, or `u8` when mode bit 0x80 is
// set, docs/165 §5.4 / docs/166 §5.3): the walker reads it specially.
// `inlineMask` non-zero means the LOW BITS of the opcode byte are an argument (SM64's masked families
// `0x90+bits`, layer note forms `0x00+pitch`; OoT's `|loN` packing): the walker masks them off (`opcode &
// inlineMask`) before selecting the row. Such a row is replicated over every byte of its family, so the table
// lookup stays a direct index — no resolver loop can drift from the table.
// `sections` is the legal-context bit mask. `mnemonic` is diagnostic text only, spelled as the format doc
// spells it (`seq_end`, `ldlayer`, `notedvg`, ...).
struct MmlOpRule {
  MmlCommandKind kind = MmlCommandKind::Unknown;
  std::int8_t argBytes = -2;
  std::uint8_t inlineMask = 0;
  MmlNoteForm noteForm = MmlNoteForm::None;
  std::uint8_t sections = 0;
  const char* mnemonic = "?";
};

// The ABI's machine constants, each a format-doc fact (see the header comment above).
struct MmlAbi {
  MmlAbiId id = MmlAbiId::Unknown;
  std::string_view name;  // "sm64", "oot", "mm": persisted stable id, never translated
  // 256-row tables, one per context. `[0]` rows with `sections == 0` are unknown bytes in that context.
  std::array<MmlOpRule, 256> sequenceRules{};
  std::array<MmlOpRule, 256> channelRules{};
  std::array<MmlOpRule, 256> layerRules{};

  int ticksPerBeat = 48;          // docs/165 §0 fact 7 / docs/166 §4.3
  int maxChannels = 16;           // docs/165 §4.1 / docs/166 §4.1
  int maxLayers = 4;              // docs/165 §0 fact 10 / docs/166 §4.1
  int maxCallDepth = 4;           // docs/166 §4.1 (`stack[4]`); SM64 retail unguarded, decoder bounds it
  int maxLoopDepth = 4;           // shared stack in OoT/MM; SM64's loop stack is separate, same bound
  int tickCallsPerSecond = 180;   // OoT/MM 180 (docs/166 §4.3), SM64 240 (docs/165 §9)
  double clockDeviation = 1.0;    // informational report value (docs/166 §4.3 / docs/165 §9)
  int tempoOperandScale = 48;     // internal tempo = operand * this (BPM*48 family)
  MmlVarEncoding varEncoding = MmlVarEncoding::None;

  // WHICH BANK MODEL THE ABI USES: two, and they are not variants of one parser (docs/167 §167.2.5).
  enum class BankModel : std::uint8_t { OotSoundfont = 0, Sm64Ctl = 1 };
  BankModel bankModel = BankModel::OotSoundfont;

  // The instrument operand space, as the ranges the importer must classify (docs/165 §0 fact 9/15,
  // docs/166 §7.2). 0xFF in `sfxListOperand` means "this ABI has no per-font SFX list".
  std::uint8_t sfxListOperand = 0x7E;
  std::uint8_t drumListOperand = 0x7F;
  std::uint8_t firstSyntheticWave = 0x80;
  std::uint8_t lastSyntheticWave = 0x88;
  std::uint8_t channelInstrumentSentinel = 0xFF;
};

// The ABI row for an id, or nullptr for Unknown. Pointer is stable for the process lifetime.
[[nodiscard]] const MmlAbi* mmlAbi(MmlAbiId id) noexcept;

// Every ABI whose table accepts the stream's first command in the sequence section. Used only AFTER a
// container/table has said "this is an MML stream" (docs/167 §167.3.1). Never a guess: a stream that two
// ABIs accept is refused by name, not decided by order.
[[nodiscard]] std::span<const MmlAbiId> candidateAbis() noexcept;

}  // namespace akseq::codec::n64
