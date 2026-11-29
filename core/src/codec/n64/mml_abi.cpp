// Akao Sequencer — N64 MML per-ABI opcode tables (implementation).
//
// THIS IS THE ONLY PLACE IN THE PRODUCT WHERE AN N64 OPCODE BYTE APPEARS. Three ABIs, three tables each
// (sequence / channel / layer context), one row per byte so a lookup is a direct index. The values are the
// format docs' own tables, transcribed row by row:
//
//   * SM64        — docs/165 §6.1 (sequence), §6.2 (channel), §6.3 (layer); encoding rules §5.1 (masked
//                   opcodes), §5.2 (`var`), §5.3 (addresses), §5.4 (operand order); machine facts §0, §4,
//                   §9 (48 ticks/beat, tempo*48, 240 tick-calls/s, comparator 14360).
//   * OoT / MM    — docs/166 §5.1 (SEQ, 49 listed rows), §5.2 (CHAN), §5.3 (LAYER); encoding rules §4.2
//                   (bit-packed `|loN`, MIDI `var`, sequence-relative u16), machine facts §4.1 (three
//                   contexts, `stack[4]`), §4.3 (48 ticks/beat, tempo = BPM*48, ~180 tick-calls/s); MM
//                   deltas §6.2 (SEQ 0xC3 mutechan; CHAN 0xA0..A8, 0xBD repurposed, 0xBE; LAYER 0xF0/0xF1).
//
// ROWS THE DOCS DO NOT LIST ARE HOLES, NOT GUESSES. A MmlOpRule built by default has `argBytes == -2`,
// `sections == 0` and mnemonic "?", which the walker reads as "not a command in any context, width unknown"
// (mml_abi.h). Two known incompletenesses, both measured as zero sites on the retail corpus, are deliberately
// NOT filled from the decompilation because the format doc is the source of truth here:
//   * docs/165 §6.3 omits SM64 layer 0xCB (envelope), 0xCC (ignore drum pan), 0xCD (reverb bits) and 0xCE
//     (freqScale multiplier), although the US layer switch implements them; docs/165 §13.6 lists no sites
//     for them either. They stay holes.
//   * docs/165 §6.5 says 0xF4 is not a valid US opcode (the relative-jump family is EU/Shindou), so 0xF4
//     stays a hole in every SM64 context even though the shared control-flow switch has an unconditioned
//     case for it. The census reports zero sites (docs/165 §13.6).
//
// MASKED FAMILIES ARE REPLICATED, NOT RESOLVED. For a family with an inline argument in the low `n` bits
// (SM64 `0x90+bits`, layer `0x00+pitch`; OoT `0x00|lo4`, `0x88|lo3`, ...) the row is written to every byte
// of the family with `inlineMask = (1<<n)-1`. The walker therefore needs no "longest suffix mask" search:
// table[byte] selects the row, and `byte & inlineMask` is the inline operand. That is the same rule docs/165
// §5.1 and docs/166 §4.2 state; keeping the resolved rows in data removes the place where a resolver loop
// could drift from the tables.
//
// SECTIONS. `sections` names every context a command's meaning is legal in (the flow family is shared by all
// three in both ABIs). Where the same byte means different things in different contexts (OoT 0x00 is SEQ
// `testchan`, CHAN `cdelay`, LAYER `notedvg`; OoT 0x90 is SEQ `ldchan` and CHAN `setlayer`; SM64 0x00 is SEQ
// `testchdisabled` and CHAN `testlayerfinished`), each context gets its own row and the per-context walker
// cannot confuse them. A row is only written into a table whose context bit is set.

#include "akseq/codec/n64/mml_abi.h"

#include <array>
#include <cstddef>

namespace akseq::codec::n64 {
namespace {

constexpr std::uint8_t kSeq = kMmlSectionSequence;
constexpr std::uint8_t kChan = kMmlSectionChannel;
constexpr std::uint8_t kLayer = kMmlSectionLayer;
constexpr std::uint8_t kFlow = kSeq | kChan;          // flow commands legal in sequence and channel
constexpr std::uint8_t kAll = kMmlSectionAll;

// One row. Kept to one line per documented command so a row can be compared with the doc's table line.
constexpr MmlOpRule mk(MmlCommandKind kind, std::int8_t argBytes, std::uint8_t sections,
                       const char* mnemonic, MmlNoteForm noteForm = MmlNoteForm::None,
                       std::uint8_t inlineMask = 0) {
  MmlOpRule row;
  row.kind = kind;
  row.argBytes = argBytes;
  row.inlineMask = inlineMask;
  row.noteForm = noteForm;
  row.sections = sections;
  row.mnemonic = mnemonic;
  return row;
}

constexpr void put(std::array<MmlOpRule, 256>& table, int byte, const MmlOpRule& row) {
  table[static_cast<std::size_t>(byte)] = row;
}

// Write a row into every context table whose bit its `sections` names.
constexpr void putIn(MmlAbi& abi, int byte, const MmlOpRule& row) {
  if ((row.sections & kSeq) != 0) put(abi.sequenceRules, byte, row);
  if ((row.sections & kChan) != 0) put(abi.channelRules, byte, row);
  if ((row.sections & kLayer) != 0) put(abi.layerRules, byte, row);
}

// Replicate a masked family over `1 << bits` bytes, recording the inline-argument mask on every row.
constexpr void putMaskedIn(MmlAbi& abi, int base, int bits, MmlOpRule row) {
  row.inlineMask = static_cast<std::uint8_t>((1u << bits) - 1u);
  const int count = 1 << bits;
  for (int i = 0; i < count; ++i) putIn(abi, base + i, row);
}

// The machine facts shared by the three ABIs, each a doc fact (see the file comment).
constexpr MmlAbi makeBaseAbi(MmlAbiId id, std::string_view name) {
  MmlAbi abi;
  abi.id = id;
  abi.name = name;
  abi.ticksPerBeat = 48;      // SM64 TATUMS_PER_BEAT / OoT SEQTICKS_PER_BEAT (docs/165 §0 fact 7, 166 §4.3)
  abi.maxChannels = 16;       // docs/165 §4.1 / docs/166 §4.1
  abi.maxLayers = 4;          // docs/165 §0 fact 10 / docs/166 §4.1
  abi.maxCallDepth = 4;       // docs/166 §4.1 `stack[4]`; SM64 retail unguarded, the decoder bounds it
  abi.maxLoopDepth = 4;       // same stack (OoT/MM shared); SM64's loop stack is separate, same bound
  abi.tempoOperandScale = 48; // internal tempo = operand * 48 (docs/165 §0 fact 7, docs/166 §4.3)
  return abi;
}

// ==========================================================================================================
// SUPER MARIO 64 (US). docs/165 §6.1: sequence context. Legend: byte | operands | semantics | census n.
// The three notes below the table are the rows whose doc line covers more than one byte or context.
// ==========================================================================================================
constexpr void fillSm64Sequence(MmlAbi& abi) {
  // docs/165 §6.1 — control flow (shared with channel/layer where the doc says so; see fillSm64Flow).
  // docs/165 §6.1 — sequence state, timing and tempo.
  putIn(abi, 0xDF, mk(MmlCommandKind::Transpose, 1, kSeq, "seq_transpose"));
  putIn(abi, 0xDE, mk(MmlCommandKind::Rtranspose, 1, kSeq, "seq_transposerel"));
  putIn(abi, 0xDD, mk(MmlCommandKind::Tempo, 1, kSeq, "seq_settempo"));
  putIn(abi, 0xDC, mk(MmlCommandKind::TempoChange, 1, kSeq, "seq_addtempo"));
  putIn(abi, 0xDB, mk(MmlCommandKind::Volume, 1, kSeq, "seq_setvol"));
  putIn(abi, 0xDA, mk(MmlCommandKind::ChangeVolume, 1, kSeq, "seq_changevol"));
  putIn(abi, 0xD7, mk(MmlCommandKind::InitChannels, 2, kSeq, "seq_initchannels"));
  putIn(abi, 0xD6, mk(MmlCommandKind::DisableChannels, 2, kSeq, "seq_disablechannels"));
  putIn(abi, 0xD5, mk(MmlCommandKind::MuteScale, 1, kSeq, "seq_setmutescale"));
  putIn(abi, 0xD4, mk(MmlCommandKind::Mute, 0, kSeq, "seq_mute"));
  putIn(abi, 0xD3, mk(MmlCommandKind::MuteBehavior, 1, kSeq, "seq_setmutebhv"));
  putIn(abi, 0xD2, mk(MmlCommandKind::SetShortVelocityTable, 2, kSeq, "seq_setshortnotevelocitytable"));
  putIn(abi, 0xD1, mk(MmlCommandKind::SetShortGateTable, 2, kSeq, "seq_setshortnotedurationtable"));
  putIn(abi, 0xD0, mk(MmlCommandKind::SetNoteAllocation, 1, kSeq, "seq_setnoteallocationpolicy"));
  // docs/165 §6.1: `D8`,`D9` — US/JP no-ops (cases exist in the switch, no operands).
  putIn(abi, 0xD8, mk(MmlCommandKind::Nop, 0, kSeq, "seq_nop_d8"));
  putIn(abi, 0xD9, mk(MmlCommandKind::Nop, 0, kSeq, "seq_nop_d9"));
  putIn(abi, 0xCC, mk(MmlCommandKind::LoadImmediate, 1, kSeq, "seq_setval"));
  putIn(abi, 0xC9, mk(MmlCommandKind::And, 1, kSeq, "seq_bitand"));
  putIn(abi, 0xC8, mk(MmlCommandKind::Subtract, 1, kSeq, "seq_subtract"));
  putIn(abi, 0xF2, mk(MmlCommandKind::ReserveNotes, 1, kSeq | kChan, "seq_reservenotes"));
  putIn(abi, 0xF1, mk(MmlCommandKind::UnreserveNotes, 0, kSeq | kChan, "seq_unreservenotes"));
  // docs/165 §6.1 + §5.1 masked families (bits:4, the inline argument is a channel or variation number).
  putMaskedIn(abi, 0x00, 4, mk(MmlCommandKind::TestChannelDisabled, 0, kSeq, "seq_testchdisabled"));
  putMaskedIn(abi, 0x50, 4, mk(MmlCommandKind::SubVariation, 0, kSeq, "seq_subvariation"));
  putMaskedIn(abi, 0x70, 4, mk(MmlCommandKind::SetVariation, 0, kSeq, "seq_setvariation"));
  putMaskedIn(abi, 0x80, 4, mk(MmlCommandKind::GetVariation, 0, kSeq, "seq_getvariation"));
  putMaskedIn(abi, 0x90, 4, mk(MmlCommandKind::LoadChannel, 2, kSeq, "seq_startchannel"));
}

// ==========================================================================================================
// SUPER MARIO 64 (US). docs/165 §6.2: channel context.
// ==========================================================================================================
constexpr void fillSm64Channel(MmlAbi& abi) {
  putIn(abi, 0xF6, mk(MmlCommandKind::BreakLoop, 0, kChan, "chan_break"));
  putIn(abi, 0xF3, mk(MmlCommandKind::Hang, 0, kChan, "chan_hang"));
  putIn(abi, 0xE4, mk(MmlCommandKind::DynamicCall, 0, kChan, "chan_dyncall"));
  putIn(abi, 0xE3, mk(MmlCommandKind::VibratoDelay, 1, kChan, "chan_setvibratodelay"));
  putIn(abi, 0xE2, mk(MmlCommandKind::VibratoDepthLinear, 3, kChan, "chan_setvibratoextentlinear"));
  putIn(abi, 0xE1, mk(MmlCommandKind::VibratoFreqLinear, 3, kChan, "chan_setvibratoratelinear"));
  putIn(abi, 0xE0, mk(MmlCommandKind::VolumeScale, 1, kChan, "chan_setvolscale"));
  putIn(abi, 0xDF, mk(MmlCommandKind::Volume, 1, kChan, "chan_setvol"));
  putIn(abi, 0xDE, mk(MmlCommandKind::FreqScale, 2, kChan, "chan_freqscale"));
  putIn(abi, 0xDD, mk(MmlCommandKind::Pan, 1, kChan, "chan_setpan"));
  putIn(abi, 0xDC, mk(MmlCommandKind::PanWeight, 1, kChan, "chan_setpanmix"));
  putIn(abi, 0xDB, mk(MmlCommandKind::Transpose, 1, kChan, "chan_transpose"));
  putIn(abi, 0xDA, mk(MmlCommandKind::EnvelopeSelect, 2, kChan, "chan_setenvelope"));
  putIn(abi, 0xD9, mk(MmlCommandKind::ReleaseRate, 1, kChan, "chan_setdecayrelease"));
  putIn(abi, 0xD8, mk(MmlCommandKind::VibratoDepth, 1, kChan, "chan_setvibratoextent"));
  putIn(abi, 0xD7, mk(MmlCommandKind::VibratoFreq, 1, kChan, "chan_setvibratorate"));
  putIn(abi, 0xD6, mk(MmlCommandKind::Nop, 1, kChan, "chan_setupdatesperframe_unimplemented"));
  putIn(abi, 0xD4, mk(MmlCommandKind::Reverb, 1, kChan, "chan_setreverb"));
  putIn(abi, 0xD3, mk(MmlCommandKind::Bend, 1, kChan, "chan_pitchbend"));
  putIn(abi, 0xD2, mk(MmlCommandKind::Sustain, 1, kChan, "chan_setsustain"));
  putIn(abi, 0xD1, mk(MmlCommandKind::SetNoteAllocation, 1, kChan, "chan_setnoteallocationpolicy"));
  putIn(abi, 0xD0, mk(MmlCommandKind::Stereo, 1, kChan, "chan_stereoheadseteffects"));
  putIn(abi, 0xCC, mk(MmlCommandKind::LoadImmediate, 1, kChan, "chan_setval"));
  putIn(abi, 0xCB, mk(MmlCommandKind::MemRead, 2, kChan, "chan_readseq"));
  putIn(abi, 0xCA, mk(MmlCommandKind::MuteBehavior, 1, kChan, "chan_setmutebhv"));
  putIn(abi, 0xC9, mk(MmlCommandKind::And, 1, kChan, "chan_bitand"));
  putIn(abi, 0xC8, mk(MmlCommandKind::Subtract, 1, kChan, "chan_subtract"));
  putIn(abi, 0xC7, mk(MmlCommandKind::MemWrite, 3, kChan, "chan_writeseq"));
  putIn(abi, 0xC6, mk(MmlCommandKind::Soundfont, 1, kChan, "chan_setbank"));
  putIn(abi, 0xC5, mk(MmlCommandKind::DynamicTableToPtr, 0, kChan, "chan_dynsetdyntable"));
  putIn(abi, 0xC4, mk(MmlCommandKind::LargeNotesOn, 0, kChan, "chan_largenoteson"));
  putIn(abi, 0xC3, mk(MmlCommandKind::LargeNotesOff, 0, kChan, "chan_largenotesoff"));
  putIn(abi, 0xC2, mk(MmlCommandKind::DynamicTable, 2, kChan, "chan_setdyntable"));
  putIn(abi, 0xC1, mk(MmlCommandKind::Instrument, 1, kChan, "chan_setinstr"));
  // docs/165 §5.1 + §6.2 masked families (bits:4; the inline argument is a layer/channel/IO/priority
  // number, per the doc's table).
  putMaskedIn(abi, 0xB0, 4, mk(MmlCommandKind::DynamicLayer, 0, kChan, "chan_dynsetlayer"));
  putMaskedIn(abi, 0xA0, 4, mk(MmlCommandKind::FreeLayer, 0, kChan, "chan_freelayer"));
  putMaskedIn(abi, 0x90, 4, mk(MmlCommandKind::LoadLayer, 2, kChan, "chan_setlayer"));
  putMaskedIn(abi, 0x80, 4, mk(MmlCommandKind::LoadIo, 0, kChan, "chan_ioreadval"));
  putMaskedIn(abi, 0x70, 4, mk(MmlCommandKind::StoreIo, 0, kChan, "chan_iowriteval"));
  putMaskedIn(abi, 0x60, 4, mk(MmlCommandKind::NotePriority, 0, kChan, "chan_setnotepriority"));
  putMaskedIn(abi, 0x50, 4, mk(MmlCommandKind::SubIo, 0, kChan, "chan_ioreadvalsub"));
  putMaskedIn(abi, 0x40, 4, mk(MmlCommandKind::MemRead, 1, kChan, "chan_ioreadval2"));
  putMaskedIn(abi, 0x30, 4, mk(MmlCommandKind::MemWrite, 1, kChan, "chan_iowriteval2"));
  putMaskedIn(abi, 0x20, 4, mk(MmlCommandKind::DisableChannels, 0, kChan, "chan_disablechannel"));
  putMaskedIn(abi, 0x10, 4, mk(MmlCommandKind::LoadChannel, 2, kChan, "chan_startchannel"));
  putMaskedIn(abi, 0x00, 4, mk(MmlCommandKind::TestLayer, 0, kChan, "chan_testlayerfinished"));
}

// ==========================================================================================================
// SUPER MARIO 64 (US). docs/165 §6.3: layer context (large-notes layout; the whole corpus uses large notes,
// docs/165 §4.7 — the short-note layout reuses these bytes and is switched by the channel's `largeNotes`).
// ==========================================================================================================
constexpr void fillSm64Layer(MmlAbi& abi) {
  // docs/165 §6.3 note commands: `00+p` (var delay, u8 velocity, u8 gate), `40+p` (var delay, u8 velocity),
  // `80+p` (u8 velocity, u8 gate; delay = the previous note's delay). The inline 6 bits are the pitch.
  putMaskedIn(abi, 0x00, 6,
              mk(MmlCommandKind::Note, 2, kLayer, "layer_note0", MmlNoteForm::Sm64Notedvg));
  putMaskedIn(abi, 0x40, 6,
              mk(MmlCommandKind::Note, 1, kLayer, "layer_note1", MmlNoteForm::Sm64Notedv));
  putMaskedIn(abi, 0x80, 6,
              mk(MmlCommandKind::NoteVelocityGate, 2, kLayer, "layer_note2", MmlNoteForm::Sm64Notevg));
  putIn(abi, 0xC0, mk(MmlCommandKind::Delay, -1, kLayer, "layer_delay"));
  putIn(abi, 0xC1, mk(MmlCommandKind::ShortVelocity, 1, kLayer, "layer_setshortnotevelocity"));
  putIn(abi, 0xC2, mk(MmlCommandKind::Transpose, 1, kLayer, "layer_transpose"));
  putIn(abi, 0xC3, mk(MmlCommandKind::ShortDuration, -1, kLayer,
                      "layer_setshortnotedefaultplaypercentage"));
  putIn(abi, 0xC4, mk(MmlCommandKind::Legato, 0, kLayer, "layer_somethingon"));
  putIn(abi, 0xC5, mk(MmlCommandKind::LegatoOff, 0, kLayer, "layer_somethingoff"));
  putIn(abi, 0xC6, mk(MmlCommandKind::Instrument, 1, kLayer, "layer_setinstr"));
  putIn(abi, 0xC7, mk(MmlCommandKind::Portamento, 2, kLayer, "layer_portamento"));
  putIn(abi, 0xC8, mk(MmlCommandKind::PortamentoOff, 0, kLayer, "layer_disableportamento"));
  putIn(abi, 0xC9, mk(MmlCommandKind::ShortGate, 1, kLayer, "layer_setshortnoteduration"));
  putIn(abi, 0xCA, mk(MmlCommandKind::LayerPan, 1, kLayer, "layer_setpan"));
  putMaskedIn(abi, 0xD0, 4, mk(MmlCommandKind::ShortVelocity, 0, kLayer,
                               "layer_setshortnotevelocityfromtable"));
  putMaskedIn(abi, 0xE0, 4, mk(MmlCommandKind::ShortGate, 0, kLayer,
                               "layer_setshortnotedurationfromtable"));
}

// ==========================================================================================================
// Flow control shared by every context. docs/165 §4.4 (loops/calls/branches/break/hang), §6.1-§6.3 (the same
// byte values in all three contexts: FF end, FC call, FB jump, FA beqz, F9 bltz, F8 loop, F7 loopend,
// F5 bgez, FD delay, FE delay1). Channel-only: F6 break, F3 hang. Layer has no delay/delay1/beqz/bltz/bgez
// rows (its delay is 0xC0 and it has no conditional branches, docs/165 §6.3).
// ==========================================================================================================
constexpr void fillSm64Flow(MmlAbi& abi) {
  putIn(abi, 0xFF, mk(MmlCommandKind::End, 0, kAll, "end"));
  putIn(abi, 0xFE, mk(MmlCommandKind::DelayOne, 0, kFlow, "delay1"));
  putIn(abi, 0xFD, mk(MmlCommandKind::Delay, -1, kFlow, "delay"));
  putIn(abi, 0xFC, mk(MmlCommandKind::Call, 2, kAll, "call"));
  putIn(abi, 0xFB, mk(MmlCommandKind::Jump, 2, kAll, "jump"));
  putIn(abi, 0xFA, mk(MmlCommandKind::BranchIf, 2, kFlow, "beqz"));
  putIn(abi, 0xF9, mk(MmlCommandKind::BranchIf, 2, kFlow, "bltz"));
  putIn(abi, 0xF8, mk(MmlCommandKind::LoopBegin, 1, kAll, "loop"));
  putIn(abi, 0xF7, mk(MmlCommandKind::LoopEnd, 0, kAll, "loopend"));
  putIn(abi, 0xF5, mk(MmlCommandKind::BranchIf, 2, kFlow, "bgez"));
}

constexpr MmlAbi makeSm64() {
  MmlAbi abi = makeBaseAbi(MmlAbiId::Sm64, "sm64");
  // docs/165 §0 fact 6 + §9: the sequence player ticks 240 times a second (4 audio updates per 60 Hz frame);
  // US comparator gTempoInternalToExternal = 14360, so one tick = 1246.5/BPM ms. The deviation is reported,
  // never baked (docs/165 §9.3).
  abi.tickCallsPerSecond = 240;
  abi.clockDeviation = 1.0028;
  abi.varEncoding = MmlVarEncoding::Sm64Var;  // docs/165 §5.2: <0x80 one byte, else `8x xx`
  abi.bankModel = MmlAbi::BankModel::Sm64Ctl; // docs/165 §10: .ctl bank records, not an OoT soundfont
  // docs/165 §0 fact 9: 0x00-0x7E instrument, 0x7F percussion, 0x80-0x83 synthetic wave, 0xFF release.
  // There is no per-font SFX list operand, hence 0xFF (docs/165 §6.5: "font" does not exist).
  abi.sfxListOperand = 0xFF;
  abi.drumListOperand = 0x7F;
  abi.firstSyntheticWave = 0x80;
  abi.lastSyntheticWave = 0x83;
  abi.channelInstrumentSentinel = 0xFF;
  fillSm64Sequence(abi);
  fillSm64Channel(abi);
  fillSm64Layer(abi);
  fillSm64Flow(abi);
  return abi;
}

// ==========================================================================================================
// OoT / MM (Zelda64 "Audioseq"). docs/166 §5.1 SEQ context — 49 rows in the doc's table (48 for OoT plus the
// MM-only 0xC3 mutechan; docs/166 §6.2 says "51 SEQ" counting the unusable MM reserved 0xC2 — a doc
// arithmetic inconsistency recorded in the increment report).
// ==========================================================================================================
constexpr void fillZeldaSequence(MmlAbi& abi, bool mm) {
  // docs/166 §5.1 + §4.2 bit-packed `|loN` rows.
  putMaskedIn(abi, 0x00, 4, mk(MmlCommandKind::TestChannel, 0, kSeq, "testchan"));
  putMaskedIn(abi, 0x40, 4, mk(MmlCommandKind::StopChannel, 0, kSeq, "stopchan"));
  putMaskedIn(abi, 0x50, 3, mk(MmlCommandKind::SubIo, 0, kSeq, "subio"));
  putMaskedIn(abi, 0x60, 4, mk(MmlCommandKind::LoadResource, 2, kSeq, "ldres"));
  putMaskedIn(abi, 0x70, 3, mk(MmlCommandKind::StoreIo, 0, kSeq, "stio"));
  putMaskedIn(abi, 0x80, 3, mk(MmlCommandKind::LoadIo, 0, kSeq, "ldio"));
  putMaskedIn(abi, 0x90, 4, mk(MmlCommandKind::LoadChannel, 2, kSeq, "ldchan"));
  putMaskedIn(abi, 0xA0, 4, mk(MmlCommandKind::LoadChannelRelative, 2, kSeq, "rldchan"));
  putMaskedIn(abi, 0xB0, 4, mk(MmlCommandKind::LoadSequence, 3, kSeq, "ldseq"));
  // docs/166 §5.1 fixed rows.
  if (mm) {
    // docs/166 §6.2: SEQ 0xC3 mutechan s16 exists only when MML_VERSION == MM. (0xC2 is reserved there with
    // no macro and no CMD_SPEC entry, so it is invalid in both dialects and stays a hole.)
    putIn(abi, 0xC3, mk(MmlCommandKind::Mute, 2, kSeq, "mutechan"));
  }
  putIn(abi, 0xC4, mk(MmlCommandKind::RunSequence, 2, kSeq, "runseq"));
  putIn(abi, 0xC5, mk(MmlCommandKind::ScriptCounter, 2, kSeq, "scriptctr"));
  putIn(abi, 0xC6, mk(MmlCommandKind::StopSequence, 0, kSeq, "stop"));
  putIn(abi, 0xC7, mk(MmlCommandKind::StoreSequence, 3, kSeq, "stseq"));
  putIn(abi, 0xC8, mk(MmlCommandKind::Subtract, 1, kSeq, "sub"));
  putIn(abi, 0xC9, mk(MmlCommandKind::And, 1, kSeq, "and"));
  putIn(abi, 0xCC, mk(MmlCommandKind::LoadImmediate, 1, kSeq, "ldi"));
  putIn(abi, 0xCD, mk(MmlCommandKind::DynamicCall, 2, kSeq, "dyncall"));
  putIn(abi, 0xCE, mk(MmlCommandKind::Random, 1, kSeq, "rand"));
  putIn(abi, 0xD0, mk(MmlCommandKind::SetNoteAllocation, 1, kSeq, "notealloc"));
  putIn(abi, 0xD1, mk(MmlCommandKind::SetShortGateTable, 2, kSeq, "ldshortgatearr"));
  putIn(abi, 0xD2, mk(MmlCommandKind::SetShortVelocityTable, 2, kSeq, "ldshortvelarr"));
  putIn(abi, 0xD3, mk(MmlCommandKind::MuteBehavior, 1, kSeq, "mutebhv"));
  putIn(abi, 0xD4, mk(MmlCommandKind::Mute, 0, kSeq, "mute"));
  putIn(abi, 0xD5, mk(MmlCommandKind::MuteScale, 1, kSeq, "mutescale"));
  putIn(abi, 0xD6, mk(MmlCommandKind::DisableChannels, 2, kSeq, "freechan"));
  putIn(abi, 0xD7, mk(MmlCommandKind::InitChannels, 2, kSeq, "initchan"));
  putIn(abi, 0xD9, mk(MmlCommandKind::VolumeScale, 1, kSeq, "volscale"));
  putIn(abi, 0xDA, mk(MmlCommandKind::VolumeMode, 3, kSeq, "volmode"));
  putIn(abi, 0xDB, mk(MmlCommandKind::Volume, 1, kSeq, "vol"));
  putIn(abi, 0xDC, mk(MmlCommandKind::TempoChange, 1, kSeq, "tempochg"));
  putIn(abi, 0xDD, mk(MmlCommandKind::Tempo, 1, kSeq, "tempo"));
  putIn(abi, 0xDE, mk(MmlCommandKind::Rtranspose, 1, kSeq, "rtranspose"));
  putIn(abi, 0xDF, mk(MmlCommandKind::Transpose, 1, kSeq, "transpose"));
  putIn(abi, 0xEF, mk(MmlCommandKind::Nop, 3, kSeq, "unk_EF"));  // s16, u8: read and discarded
  putIn(abi, 0xF0, mk(MmlCommandKind::UnreserveNotes, 0, kSeq, "freenotelist"));
  putIn(abi, 0xF1, mk(MmlCommandKind::ReserveNotes, 1, kSeq, "allocnotelist"));
  // docs/166 §5.1/§5.2 control flow (F2-FF): relative branches carry s8, absolute branches/jumps u16, delay
  // reads its own `var`, loop a u8 count, break/loopend/delay1/end no operand.
  putIn(abi, 0xF2, mk(MmlCommandKind::BranchIfRelative, 1, kSeq, "rbltz"));
  putIn(abi, 0xF3, mk(MmlCommandKind::BranchIfRelative, 1, kSeq, "rbeqz"));
  putIn(abi, 0xF4, mk(MmlCommandKind::JumpRelative, 1, kSeq, "rjump"));
  putIn(abi, 0xF5, mk(MmlCommandKind::BranchIf, 2, kSeq, "bgez"));
  putIn(abi, 0xF6, mk(MmlCommandKind::BreakLoop, 0, kSeq, "break"));
  putIn(abi, 0xF7, mk(MmlCommandKind::LoopEnd, 0, kSeq, "loopend"));
  putIn(abi, 0xF8, mk(MmlCommandKind::LoopBegin, 1, kSeq, "loop"));
  putIn(abi, 0xF9, mk(MmlCommandKind::BranchIf, 2, kSeq, "bltz"));
  putIn(abi, 0xFA, mk(MmlCommandKind::BranchIf, 2, kSeq, "beqz"));
  putIn(abi, 0xFB, mk(MmlCommandKind::Jump, 2, kSeq, "jump"));
  putIn(abi, 0xFC, mk(MmlCommandKind::Call, 2, kSeq, "call"));
  putIn(abi, 0xFD, mk(MmlCommandKind::Delay, -1, kSeq, "delay"));
  putIn(abi, 0xFE, mk(MmlCommandKind::DelayOne, 0, kSeq, "delay1"));
  putIn(abi, 0xFF, mk(MmlCommandKind::End, 0, kSeq, "end"));
}

// ==========================================================================================================
// OoT / MM. docs/166 §5.2 CHAN context.
// ==========================================================================================================
constexpr void fillZeldaChannel(MmlAbi& abi, bool mm) {
  // docs/166 §4.2/§5.2 bit-packed `|loN` rows. `0x00|lo4 cdelay` carries its tick count INLINE (the low 4
  // bits are the channel delay, 0..15) — the walker reads the inline argument for a Delay row.
  putMaskedIn(abi, 0x00, 4, mk(MmlCommandKind::Delay, 0, kChan, "cdelay"));
  putMaskedIn(abi, 0x10, 3, mk(MmlCommandKind::LoadSample, 0, kChan, "ldsample"));
  putMaskedIn(abi, 0x18, 3, mk(MmlCommandKind::LoadSample, 0, kChan, "ldsample"));
  putMaskedIn(abi, 0x20, 4, mk(MmlCommandKind::LoadChannel, 2, kChan, "ldchan"));
  putMaskedIn(abi, 0x30, 4, mk(MmlCommandKind::StoreIo, 1, kChan, "stcio"));
  putMaskedIn(abi, 0x40, 4, mk(MmlCommandKind::LoadIo, 1, kChan, "ldcio"));
  putMaskedIn(abi, 0x50, 3, mk(MmlCommandKind::SubIo, 0, kChan, "subio"));
  putMaskedIn(abi, 0x60, 3, mk(MmlCommandKind::LoadIo, 0, kChan, "ldio"));
  putMaskedIn(abi, 0x70, 3, mk(MmlCommandKind::StoreIo, 0, kChan, "stio"));
  putMaskedIn(abi, 0x78, 3, mk(MmlCommandKind::LoadLayerRelative, 2, kChan, "rldlayer"));
  putMaskedIn(abi, 0x80, 3, mk(MmlCommandKind::TestLayer, 0, kChan, "testlayer"));
  putMaskedIn(abi, 0x88, 3, mk(MmlCommandKind::LoadLayer, 2, kChan, "ldlayer"));
  putMaskedIn(abi, 0x90, 3, mk(MmlCommandKind::FreeLayer, 0, kChan, "dellayer"));
  putMaskedIn(abi, 0x98, 3, mk(MmlCommandKind::DynamicLayer, 0, kChan, "dynldlayer"));
  // docs/166 §6.2 MM-only channel commands A0-A8; A0-A7 are documented only as TODO DESCRIPTION, so their
  // widths are decoded and their meaning is not invented (MmUnmapped). MM 0xBD is repurposed from OoT's
  // `randptr` (u16,u16) to `samplestart` (u8).
  if (mm) {
    putIn(abi, 0xA0, mk(MmlCommandKind::MmUnmapped, 2, kChan, "unk_A0"));
    putIn(abi, 0xA1, mk(MmlCommandKind::MmUnmapped, 0, kChan, "unk_A1"));
    putIn(abi, 0xA2, mk(MmlCommandKind::MmUnmapped, 2, kChan, "unk_A2"));
    putIn(abi, 0xA3, mk(MmlCommandKind::MmUnmapped, 0, kChan, "unk_A3"));
    putIn(abi, 0xA4, mk(MmlCommandKind::MmUnmapped, 1, kChan, "unk_A4"));
    putIn(abi, 0xA5, mk(MmlCommandKind::MmUnmapped, 0, kChan, "unk_A5"));
    putIn(abi, 0xA6, mk(MmlCommandKind::MmUnmapped, 3, kChan, "unk_A6"));
    putIn(abi, 0xA7, mk(MmlCommandKind::MmUnmapped, 1, kChan, "unk_A7"));
    putIn(abi, 0xA8, mk(MmlCommandKind::RandomPtr, 4, kChan, "randptr"));
    putIn(abi, 0xBD, mk(MmlCommandKind::MmUnmapped, 1, kChan, "samplestart"));
    putIn(abi, 0xBE, mk(MmlCommandKind::MmUnmapped, 1, kChan, "unk_BE"));
  }
  // docs/166 §5.2 fixed rows.
  putIn(abi, 0xB0, mk(MmlCommandKind::LoadFilter, 2, kChan, "ldfilter"));
  putIn(abi, 0xB1, mk(MmlCommandKind::FreeFilter, 0, kChan, "freefilter"));
  putIn(abi, 0xB2, mk(MmlCommandKind::LoadPtrFromTable, 2, kChan, "ldseqtoptr"));
  putIn(abi, 0xB3, mk(MmlCommandKind::FilterOn, 1, kChan, "filter"));
  putIn(abi, 0xB4, mk(MmlCommandKind::PtrToDynamicTable, 0, kChan, "ptrtodyntbl"));
  putIn(abi, 0xB5, mk(MmlCommandKind::DynamicTableToPtr, 0, kChan, "dyntbltoptr"));
  putIn(abi, 0xB6, mk(MmlCommandKind::ValueFromTable, 0, kChan, "dyntblv"));
  putIn(abi, 0xB7, mk(MmlCommandKind::RandomPtr, 2, kChan, "randtoptr"));
  putIn(abi, 0xB8, mk(MmlCommandKind::Random, 1, kChan, "rand"));
  putIn(abi, 0xB9, mk(MmlCommandKind::RandomVelocity, 1, kChan, "randvel"));
  putIn(abi, 0xBA, mk(MmlCommandKind::RandomGate, 1, kChan, "randgate"));
  putIn(abi, 0xBB, mk(MmlCommandKind::CombFilter, 3, kChan, "combfilter"));
  putIn(abi, 0xBC, mk(MmlCommandKind::PtrAdd, 2, kChan, "ptradd"));
  if (!mm) {
    putIn(abi, 0xBD, mk(MmlCommandKind::RandomPtr, 4, kChan, "randptr"));
  }
  putIn(abi, 0xC1, mk(MmlCommandKind::Instrument, 1, kChan, "instr"));
  putIn(abi, 0xC2, mk(MmlCommandKind::DynamicTable, 2, kChan, "dyntbl"));
  putIn(abi, 0xC3, mk(MmlCommandKind::LargeNotesOff, 0, kChan, "short"));
  putIn(abi, 0xC4, mk(MmlCommandKind::LargeNotesOn, 0, kChan, "noshort"));
  putIn(abi, 0xC5, mk(MmlCommandKind::DynamicTableLookup, 0, kChan, "dyntbllookup"));
  putIn(abi, 0xC6, mk(MmlCommandKind::Soundfont, 1, kChan, "font"));
  putIn(abi, 0xC7, mk(MmlCommandKind::MemWrite, 3, kChan, "stseq"));
  putIn(abi, 0xC8, mk(MmlCommandKind::Subtract, 1, kChan, "sub"));
  putIn(abi, 0xC9, mk(MmlCommandKind::And, 1, kChan, "and"));
  putIn(abi, 0xCA, mk(MmlCommandKind::MuteBehavior, 1, kChan, "mutebhv"));
  putIn(abi, 0xCB, mk(MmlCommandKind::MemRead, 2, kChan, "ldseq"));
  putIn(abi, 0xCC, mk(MmlCommandKind::LoadImmediate, 1, kChan, "ldi"));
  putIn(abi, 0xCD, mk(MmlCommandKind::StopChannel, 1, kChan, "stopchan"));
  putIn(abi, 0xCE, mk(MmlCommandKind::LoadPtr, 2, kChan, "ldptr"));
  putIn(abi, 0xCF, mk(MmlCommandKind::StorePtrToSequence, 2, kChan, "stptrtoseq"));
  putIn(abi, 0xD0, mk(MmlCommandKind::Stereo, 1, kChan, "effects"));
  putIn(abi, 0xD1, mk(MmlCommandKind::SetNoteAllocation, 1, kChan, "notealloc"));
  putIn(abi, 0xD2, mk(MmlCommandKind::Sustain, 1, kChan, "sustain"));
  putIn(abi, 0xD3, mk(MmlCommandKind::Bend, 1, kChan, "bend"));
  putIn(abi, 0xD4, mk(MmlCommandKind::Reverb, 1, kChan, "reverb"));
  putIn(abi, 0xD7, mk(MmlCommandKind::VibratoFreq, 1, kChan, "vibfreq"));
  putIn(abi, 0xD8, mk(MmlCommandKind::VibratoDepth, 1, kChan, "vibdepth"));
  putIn(abi, 0xD9, mk(MmlCommandKind::ReleaseRate, 1, kChan, "releaserate"));
  putIn(abi, 0xDA, mk(MmlCommandKind::EnvelopeSelect, 2, kChan, "env"));
  putIn(abi, 0xDB, mk(MmlCommandKind::Transpose, 1, kChan, "transpose"));
  putIn(abi, 0xDC, mk(MmlCommandKind::PanWeight, 1, kChan, "panweight"));
  putIn(abi, 0xDD, mk(MmlCommandKind::Pan, 1, kChan, "pan"));
  putIn(abi, 0xDE, mk(MmlCommandKind::FreqScale, 2, kChan, "freqscale"));
  putIn(abi, 0xDF, mk(MmlCommandKind::Volume, 1, kChan, "vol"));
  putIn(abi, 0xE0, mk(MmlCommandKind::VolumeScale, 1, kChan, "volexp"));
  putIn(abi, 0xE1, mk(MmlCommandKind::VibratoFreqLinear, 3, kChan, "vibfreqgrad"));
  putIn(abi, 0xE2, mk(MmlCommandKind::VibratoDepthLinear, 3, kChan, "vibdepthgrad"));
  putIn(abi, 0xE3, mk(MmlCommandKind::VibratoDelay, 1, kChan, "vibdelay"));
  putIn(abi, 0xE4, mk(MmlCommandKind::DynamicCall, 0, kChan, "dyncall"));
  putIn(abi, 0xE5, mk(MmlCommandKind::ReverbIndex, 1, kChan, "reverbidx"));
  putIn(abi, 0xE6, mk(MmlCommandKind::SampleBook, 1, kChan, "samplebook"));
  putIn(abi, 0xE7, mk(MmlCommandKind::LoadParams, 2, kChan, "ldparams"));
  putIn(abi, 0xE8, mk(MmlCommandKind::Params, 8, kChan, "params"));
  putIn(abi, 0xE9, mk(MmlCommandKind::NotePriority, 1, kChan, "notepri"));
  putIn(abi, 0xEA, mk(MmlCommandKind::StopChannel, 0, kChan, "stop"));
  putIn(abi, 0xEB, mk(MmlCommandKind::FontInstrument, 2, kChan, "fontinstr"));
  putIn(abi, 0xEC, mk(MmlCommandKind::VibratoReset, 0, kChan, "vibreset"));
  putIn(abi, 0xED, mk(MmlCommandKind::Gain, 1, kChan, "gain"));
  putIn(abi, 0xEE, mk(MmlCommandKind::BendFine, 1, kChan, "bendfine"));
  putIn(abi, 0xF0, mk(MmlCommandKind::UnreserveNotes, 0, kChan, "freenotelist"));
  putIn(abi, 0xF1, mk(MmlCommandKind::ReserveNotes, 1, kChan, "allocnotelist"));
  putIn(abi, 0xF2, mk(MmlCommandKind::BranchIfRelative, 1, kChan, "rbltz"));
  putIn(abi, 0xF3, mk(MmlCommandKind::BranchIfRelative, 1, kChan, "rbeqz"));
  putIn(abi, 0xF4, mk(MmlCommandKind::JumpRelative, 1, kChan, "rjump"));
  putIn(abi, 0xF5, mk(MmlCommandKind::BranchIf, 2, kChan, "bgez"));
  putIn(abi, 0xF6, mk(MmlCommandKind::BreakLoop, 0, kChan, "break"));
  putIn(abi, 0xF7, mk(MmlCommandKind::LoopEnd, 0, kChan, "loopend"));
  putIn(abi, 0xF8, mk(MmlCommandKind::LoopBegin, 1, kChan, "loop"));
  putIn(abi, 0xF9, mk(MmlCommandKind::BranchIf, 2, kChan, "bltz"));
  putIn(abi, 0xFA, mk(MmlCommandKind::BranchIf, 2, kChan, "beqz"));
  putIn(abi, 0xFB, mk(MmlCommandKind::Jump, 2, kChan, "jump"));
  putIn(abi, 0xFC, mk(MmlCommandKind::Call, 2, kChan, "call"));
  putIn(abi, 0xFD, mk(MmlCommandKind::Delay, -1, kChan, "delay"));
  putIn(abi, 0xFE, mk(MmlCommandKind::DelayOne, 0, kChan, "delay1"));
  putIn(abi, 0xFF, mk(MmlCommandKind::End, 0, kChan, "end"));
}

// ==========================================================================================================
// OoT / MM. docs/166 §5.3 LAYER context. Note rows are the large-note (`noshort`) layout; `short` mode reuses
// the same bytes with the short-note layout, selected by the channel's largeNotes flag (docs/166 §4.5/§5.3).
// `0xFD delay` is NOT a legal layer opcode (the doc's `CMD_SPEC` declares it s16 sections SEQ, CHAN; the
// layer spelling is `0xC0 ldelay`), so the layer table leaves it a hole (docs/166 §5.3 note).
// ==========================================================================================================
constexpr void fillZeldaLayer(MmlAbi& abi, bool mm) {
  putMaskedIn(abi, 0x00, 6,
              mk(MmlCommandKind::Note, 2, kLayer, "notedvg", MmlNoteForm::OotNotedvg));
  putMaskedIn(abi, 0x40, 6,
              mk(MmlCommandKind::Note, 1, kLayer, "notedv", MmlNoteForm::OotNotedv));
  putMaskedIn(abi, 0x80, 6,
              mk(MmlCommandKind::NoteVelocityGate, 2, kLayer, "notevg", MmlNoteForm::OotNotevg));
  putIn(abi, 0xC0, mk(MmlCommandKind::Delay, -1, kLayer, "ldelay"));
  putIn(abi, 0xC1, mk(MmlCommandKind::ShortVelocity, 1, kLayer, "shortvel"));
  putIn(abi, 0xC2, mk(MmlCommandKind::Transpose, 1, kLayer, "transpose"));
  putIn(abi, 0xC3, mk(MmlCommandKind::ShortDuration, -1, kLayer, "shortdelay"));
  putIn(abi, 0xC4, mk(MmlCommandKind::Legato, 0, kLayer, "legato"));
  putIn(abi, 0xC5, mk(MmlCommandKind::LegatoOff, 0, kLayer, "nolegato"));
  putIn(abi, 0xC6, mk(MmlCommandKind::Instrument, 1, kLayer, "instr"));
  putIn(abi, 0xC7, mk(MmlCommandKind::Portamento, 2, kLayer, "portamento"));
  putIn(abi, 0xC8, mk(MmlCommandKind::PortamentoOff, 0, kLayer, "noportamento"));
  putIn(abi, 0xC9, mk(MmlCommandKind::ShortGate, 1, kLayer, "shortgate"));
  putIn(abi, 0xCA, mk(MmlCommandKind::LayerPan, 1, kLayer, "notepan"));
  putIn(abi, 0xCB, mk(MmlCommandKind::LayerEnvelope, 3, kLayer, "env"));
  putIn(abi, 0xCC, mk(MmlCommandKind::IgnoreDrumPan, 0, kLayer, "nodrumpan"));
  putIn(abi, 0xCD, mk(MmlCommandKind::Stereo, 1, kLayer, "stereo"));
  putIn(abi, 0xCE, mk(MmlCommandKind::BendFine, 1, kLayer, "bendfine"));
  putIn(abi, 0xCF, mk(MmlCommandKind::ReleaseRate, 1, kLayer, "releaserate"));
  putMaskedIn(abi, 0xD0, 4, mk(MmlCommandKind::ShortVelocity, 0, kLayer, "ldshortvel"));
  putMaskedIn(abi, 0xE0, 4, mk(MmlCommandKind::ShortGate, 0, kLayer, "ldshortgate"));
  if (mm) {
    // docs/166 §6.2 MM-only layer commands.
    putIn(abi, 0xF0, mk(MmlCommandKind::MmUnmapped, 2, kLayer, "unk_F0"));
    putIn(abi, 0xF1, mk(MmlCommandKind::MmUnmapped, 1, kLayer, "surroundeffect"));
  }
  putIn(abi, 0xF2, mk(MmlCommandKind::BranchIfRelative, 1, kLayer, "rbltz"));
  putIn(abi, 0xF3, mk(MmlCommandKind::BranchIfRelative, 1, kLayer, "rbeqz"));
  putIn(abi, 0xF4, mk(MmlCommandKind::JumpRelative, 1, kLayer, "rjump"));
  putIn(abi, 0xF5, mk(MmlCommandKind::BranchIf, 2, kLayer, "bgez"));
  putIn(abi, 0xF6, mk(MmlCommandKind::BreakLoop, 0, kLayer, "break"));
  putIn(abi, 0xF7, mk(MmlCommandKind::LoopEnd, 0, kLayer, "loopend"));
  putIn(abi, 0xF8, mk(MmlCommandKind::LoopBegin, 1, kLayer, "loop"));
  putIn(abi, 0xF9, mk(MmlCommandKind::BranchIf, 2, kLayer, "bltz"));
  putIn(abi, 0xFA, mk(MmlCommandKind::BranchIf, 2, kLayer, "beqz"));
  putIn(abi, 0xFB, mk(MmlCommandKind::Jump, 2, kLayer, "jump"));
  putIn(abi, 0xFC, mk(MmlCommandKind::Call, 2, kLayer, "call"));
  putIn(abi, 0xFE, mk(MmlCommandKind::DelayOne, 0, kLayer, "delay1"));
  putIn(abi, 0xFF, mk(MmlCommandKind::End, 0, kLayer, "end"));
}

constexpr MmlAbi makeZelda(MmlAbiId id, std::string_view name, bool mm) {
  MmlAbi abi = makeBaseAbi(id, name);
  // docs/166 §4.3: the audio frame splits into ticksPerUpdate = 3 tick calls at ~60 Hz = ~180 per second;
  // tempo is `bpm * 48` clamped to maxTempo 10770; the 1.00278 deviation compensates NTSC/PAL refresh.
  abi.tickCallsPerSecond = 180;
  abi.clockDeviation = 1.00278;
  abi.varEncoding = MmlVarEncoding::MidiVar;  // docs/166 §4.2: `(0x80|hi7), lo8`, else one byte
  abi.bankModel = MmlAbi::BankModel::OotSoundfont;
  // docs/166 §7.2/§9.2: 0x7E SFX list, 0x7F drums, 0x80..0x88 synthetic waves, 0xFF "no instrument".
  abi.sfxListOperand = 0x7E;
  abi.drumListOperand = 0x7F;
  abi.firstSyntheticWave = 0x80;
  abi.lastSyntheticWave = 0x88;
  abi.channelInstrumentSentinel = 0xFF;
  fillZeldaSequence(abi, mm);
  fillZeldaChannel(abi, mm);
  fillZeldaLayer(abi, mm);
  return abi;
}

constexpr MmlAbi kSm64 = makeSm64();
constexpr MmlAbi kOot = makeZelda(MmlAbiId::Oot, "oot", false);
constexpr MmlAbi kMm = makeZelda(MmlAbiId::Mm, "mm", true);

constexpr std::array<MmlAbiId, 3> kCandidateAbis{MmlAbiId::Sm64, MmlAbiId::Oot, MmlAbiId::Mm};

}  // namespace

const MmlAbi* mmlAbi(MmlAbiId id) noexcept {
  switch (id) {
    case MmlAbiId::Sm64: return &kSm64;
    case MmlAbiId::Oot: return &kOot;
    case MmlAbiId::Mm: return &kMm;
    case MmlAbiId::Conker:       // not an MML machine: conker.h/csq own its byte stream
    case MmlAbiId::GoldenEye:    // (goldeneye.h)
    case MmlAbiId::BanjoKazooie: // (banjo.h)
    case MmlAbiId::Dk64:         // (dk64.h)
    case MmlAbiId::BanjoTooie:   // (banjo_tooie.h)
    case MmlAbiId::Unknown: break;
  }
  return nullptr;
}

std::span<const MmlAbiId> candidateAbis() noexcept { return kCandidateAbis; }

}  // namespace akseq::codec::n64
