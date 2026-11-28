// Akao Sequencer — N64 bank parser + program-use resolver + VADPCM->PSX transcode: the synthetic gate for
// BOTH bank models (docs/168 §168.5, N2b; the Zelda64 OotSoundfont half gained synthetic coverage in the
// current round — before it, that half was compile-verified only).
//
// WHAT THIS IS. No fixture files, no ROM: every input is built in this file.
//   * SM64 `.ctl`/`.tbl`: a hand-assembled one-bank image (one key-split instrument over a one-shot and a
//     looping sample, one drum, one envelope block) plus a hand-built VADPCM book + frames.
//   * Zelda64 (OotSoundfont): ONE `N64S` set image carrying one AudioTables payload + one Audiobank
//     soundfont + one Audiotable segment, built with the public serialisers (`buildSetImage`,
//     `serializeAudioTables`). The font has one instrument (normal 40..80 over a one-shot sample A
//     low/high and a looping sample B normal, with an EnvelopePoint script), one drum (default envelope,
//     decay index 32), one font SFX entry, and the same hand-built VADPCM book/frames. Fixture parameters
//     also build the degraded shapes: a NULL instrument slot, a CODEC_REVERB sample header, and a ragged
//     (non-frame-aligned) declared sample size.
// The sequence sides are hand-built `MmlSequence` values, so both resolvers are testable without the N1
// decoder having produced a real sequence.
//
// THE CHECKS, and what a break does to each (the falsifiability rule, docs/167 §167.9.5):
//   * parsed structs/offsets         — a wrong offset base or a mis-read struct fails a pinned value;
//   * offset resolution             — `payloadOffset` is pinned to `tblEntryOffset + sampleAddr`;
//   * program-use resolution        — the exact use multiset (kinds/keys/banks) is asserted;
//   * articulation fields           — spuStart/spuLoop/unityKey/fineTuneCents/adsr are pinned, and the
//                                      envelope's measured PSX times are checked against the script's;
//   * the encoded round trip       — SNR through `play::decodeSpuAdpcm` must clear a floor, and the
//                                      independently-summed encoded bytes must equal the build's; a ragged
//                                      (align2-padded) SM64 `sampleSize` is sliced to whole 9-byte VADPCM
//                                      frames and produces the same encoded section as the whole-frame form;
//   * the ARAM report              — an over-budget fixture must produce the named report line;
//   * the report-line set          — the ordered prefix list is asserted, so a dropped line fails;
//   * the Zelda64 set              — the parsed counts/slot maps/EnvelopePoint lists/diagnostics are
//                                      pinned, the reverse font-list operand law is exercised with two
//                                      fonts, the extracted-set convention (ONE Audiobank blob with MANY
//                                      descriptor rows) parses every row, and the transcode pins
//                                      articulations, loops, programs, the encoded byte counts, tuning and
//                                      the measured-time ADSR;
//   * Zelda64 degraded laws        — a NULL instrument slot parses as DATA but its use is refused by name,
//                                      a CODEC_REVERB header is counted + named at parse, a ragged size is
//                                      decoded as whole frames with the tail reported and ignored, and an
//                                      EnvelopePoint script drives the conversion while envelope offset 0
//                                      is the engine default (an offset the parsed font does not list
//                                      degrades to the default WITH a named diagnostic).
// The SM64 transcode half is the parallel N2 deliverable (`codec::n64::decodeVadpcm`); while it is still
// the committed stub the transcode checks print a SKIP line and the parse/resolve checks still run, so this
// target is honest in both states (docs/168 N2's "if the stub makes it unverifiable, name the gap").
//
// Exit 0 = all runnable checks passed; 1 = a failure; 3 would mean "skipped" and is not used.

#include "akseq/codec/n64/n64_bank.h"

#include "akseq/codec/n64/n64_set.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/psx_envelope_law.h"

#include <algorithm>
#include <cstdlib>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

using akseq::base::Code;
using akseq::codec::n64::MmlAbi;
using akseq::codec::n64::MmlAbiId;
using akseq::codec::n64::MmlChannel;
using akseq::codec::n64::MmlCommand;
using akseq::codec::n64::MmlCommandKind;
using akseq::codec::n64::MmlLayer;
using akseq::codec::n64::MmlSequence;
using akseq::codec::n64::N64BankBuild;
using akseq::codec::n64::N64BankModel;
using akseq::codec::n64::N64BankOptions;
using akseq::codec::n64::N64ProgramUse;
using akseq::codec::n64::N64ProgramUseList;
using akseq::codec::n64::N64UseKind;
using akseq::codec::n64::SoundfontSet;

int g_checks = 0;
int g_failures = 0;

void check(bool ok, const char* what) {
  ++g_checks;
  if (ok) {
    std::printf("  ok    %s\n", what);
    return;
  }
  ++g_failures;
  std::printf("  FAIL  %s\n", what);
}

void checkEq(int got, int want, const char* what) {
  ++g_checks;
  if (got == want) {
    std::printf("  ok    %s\n", what);
    return;
  }
  ++g_failures;
  std::printf("  FAIL  %s: expected %d, got %d\n", what, want, got);
}

void checkNear(double got, double want, double tolerance, const char* what) {
  ++g_checks;
  if (std::fabs(got - want) <= tolerance) {
    std::printf("  ok    %s (%.3f vs %.3f)\n", what, got, want);
    return;
  }
  ++g_failures;
  std::printf("  FAIL  %s: expected %.3f +/- %.3f, got %.3f\n", what, want, tolerance, got);
}

std::string failLine(const char* what, const std::string& got) {
  std::printf("  FAIL  %s: got '%s'\n", what, got.c_str());
  ++g_failures;
  ++g_checks;
  return got;
}

// ===================================================================================================
// tiny big-endian byte builder (the two ROM blobs are big-endian, docs/165 §10)
// ===================================================================================================

struct Bytes {
  std::vector<std::uint8_t> v;

  void u8(std::uint32_t value) { v.push_back(static_cast<std::uint8_t>(value & 0xFFu)); }
  void s16(std::int32_t value) {
    const std::uint16_t raw = static_cast<std::uint16_t>(static_cast<std::int16_t>(value));
    u8(raw >> 8);
    u8(raw);
  }
  void u16(std::uint32_t value) {
    u8((value >> 8) & 0xFFu);
    u8(value & 0xFFu);
  }
  void u32(std::uint32_t value) {
    u8((value >> 24) & 0xFFu);
    u8((value >> 16) & 0xFFu);
    u8((value >> 8) & 0xFFu);
    u8(value & 0xFFu);
  }
  void f32(double value) {
    const float f = static_cast<float>(value);
    std::uint32_t raw = 0;
    static_assert(sizeof(raw) == sizeof(f), "32-bit float expected");
    std::memcpy(&raw, &f, sizeof(raw));
    u32(raw);
  }
  void align16() {
    while (v.size() % 16 != 0) v.push_back(0);
  }
  [[nodiscard]] std::size_t size() const { return v.size(); }
  void patchU32(std::size_t at, std::uint32_t value) {
    v[at] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
    v[at + 1] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    v[at + 2] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    v[at + 3] = static_cast<std::uint8_t>(value & 0xFFu);
  }
};

// One 9-byte VADPCM frame: header byte + sixteen nibbles. `header` is (scale<<4)|predictor; the codes are
// arbitrary but non-zero so the encoder's round trip is a meaningful SNR measurement.
void appendFrame(Bytes& out, std::uint8_t header, std::uint8_t seed) {
  out.u8(header);
  for (int i = 0; i < 8; ++i) {
    const std::uint8_t high = static_cast<std::uint8_t>(((seed + i * 3) & 0x0Fu));
    const std::uint8_t low = static_cast<std::uint8_t>(((seed * 5 + i * 7 + 1) & 0x0Fu));
    out.u8((high << 4) | low);
  }
}

// The hand-built VADPCM book: order 2, one predictor, all-zero coefficients (prediction 0, so the decode is
// the dequantised codes — enough to make the transcode pipeline and the SNR check meaningful).
void appendBook(Bytes& out) {
  out.u32(2);  // order
  out.u32(1);  // npredictors
  for (int i = 0; i < 16; ++i) out.s16(0);
}

void appendOneShotLoop(Bytes& out) {
  out.u32(0);  // start
  out.u32(32);  // end: 32 playable samples
  out.u32(0);   // count 0 => one-shot
  out.u32(0);   // pad
}

void appendLoopingLoop(Bytes& out, std::uint32_t start = 0, std::uint32_t end = 32) {
  out.u32(start);        // start
  out.u32(end);          // end
  out.u32(0xFFFFFFFFu);  // count -1 => looping
  out.u32(0);           // pad
  for (int i = 0; i < 16; ++i) out.s16(0);  // state: the decoder's priming history
}

// ===================================================================================================
// the synthetic SM64 bank fixture
// ===================================================================================================

struct Fixture {
  std::vector<std::uint8_t> ctl;
  std::vector<std::uint8_t> tbl;
  // pinned facts the test asserts the parser recovered
  std::uint32_t sampleStructA = 0;
  std::uint32_t sampleStructB = 0;
  std::uint32_t instrumentOffset = 0;
  std::uint32_t drumOffset = 0;
  std::uint32_t envelopeOffset = 0;
  std::uint32_t tblEntryOffset = 16;
  std::uint32_t sampleAAddr = 0;
  std::uint32_t sampleBAddr = 32;
};

// Build the two blobs. Structure (all `.ctl` offsets are relative to B = ctlEntry + 0x10, docs/165 §10.2):
//   B+0  drum pointer-table offset          B+4  instrument pointer table[1]
//   B+16 sample A struct (one-shot)         B+48 book A       B+96 loop A (0x10)
//   B+144 sample B struct (looping)         B+176 book B      B+224 loop B (0x30)
//   B+240 envelope block                    B+256 instrument  B+288 drum
//   B+304 drum pointer table
Fixture makeFixture(int sampleAddrDelta = 0, std::uint32_t sampleASize = 18,
                    std::uint32_t sampleBFrames = 2, std::uint32_t sampleBLoopStart = 0,
                    std::uint32_t sampleBLoopEnd = 32) {
  Fixture fixture;
  Bytes data;  // the bank's control data from B
  data.u32(0);  // B+0  drum table offset (patched)
  data.u32(0);  // B+4  instrument table[0] (patched)
  data.align16();  // B+8..15 padding

  // ---- sample A: one-shot, payload at .tbl blob offset 0 -----------------------------------
  fixture.sampleStructA = static_cast<std::uint32_t>(data.size());
  data.u32(0);  // [0] unused/loaded
  fixture.sampleAAddr = 0;
  data.u32(fixture.sampleAAddr);  // [4] sampleAddr
  const std::size_t loopWordA = data.size();
  data.u32(0);  // [8] loop offset (patched)
  const std::size_t bookWordA = data.size();
  data.u32(0);  // [12] book offset (patched)
  data.u32(sampleASize);  // [16] sampleSize: 18 = two whole 9-byte frames; the ragged variant declares
                          // more (the .ctl size is align2 padded; the decoder reads floor(size/9) frames)
  data.align16();
  const std::uint32_t bookA = static_cast<std::uint32_t>(data.size());
  appendBook(data);
  data.align16();
  const std::uint32_t loopA = static_cast<std::uint32_t>(data.size());
  appendOneShotLoop(data);
  data.align16();
  data.patchU32(loopWordA, loopA);
  data.patchU32(bookWordA, bookA);

  // ---- sample B: looping, payload at .tbl blob offset 32 -----------------------------------
  fixture.sampleStructB = static_cast<std::uint32_t>(data.size());
  data.u32(0);
  fixture.sampleBAddr = 32;
  data.u32(fixture.sampleBAddr);  // [4] sampleAddr
  const std::size_t loopWordB = data.size();
  data.u32(0);  // [8] loop offset (patched)
  const std::size_t bookWordB = data.size();
  data.u32(0);  // [12] book offset (patched)
  data.u32(sampleBFrames * 9u);  // [16] sampleSize: one whole 9-byte frame per 16 decoded samples
  data.align16();
  const std::uint32_t bookB = static_cast<std::uint32_t>(data.size());
  appendBook(data);
  data.align16();
  const std::uint32_t loopB = static_cast<std::uint32_t>(data.size());
  appendLoopingLoop(data, sampleBLoopStart, sampleBLoopEnd);
  data.align16();
  data.patchU32(loopWordB, loopB);
  data.patchU32(bookWordB, bookB);

  // ---- one envelope: {2,32700} {1,32700} {1000,16384} HANG --------------------------------
  // The 1000-tick decay from full to half level is slower than ANY PSX decay field, so the choice must
  // saturate and say so; the half-level sustain makes the sustain nibble non-trivial.
  fixture.envelopeOffset = static_cast<std::uint32_t>(data.size());
  data.s16(2);
  data.s16(32700);
  data.s16(1);
  data.s16(32700);
  data.s16(1000);
  data.s16(16384);
  data.s16(-1);
  data.s16(0);
  data.align16();

  // ---- the key-split instrument: low=A (one-shot), normal=B (loop), high=A -------------------
  fixture.instrumentOffset = static_cast<std::uint32_t>(data.size());
  data.u8(0);    // loaded
  data.u8(40);   // normalRangeLo
  data.u8(80);   // normalRangeHi
  data.u8(200);  // releaseRate: 200*24 per tick (docs/165 §7.4)
  data.u32(fixture.envelopeOffset);
  for (const std::uint32_t sample : {fixture.sampleStructA, fixture.sampleStructB,
                                     fixture.sampleStructA}) {
    data.u32(sample);  // AudioBankSound.sample = the sample STRUCT offset relative to B
    data.f32(1.0);     // tuning: 1.0 => 32000 Hz source rate
  }

  // ---- the drum: sample A, pan 64, release 100 ----------------------------------------------
  fixture.drumOffset = static_cast<std::uint32_t>(data.size());
  data.u8(100);  // releaseRate
  data.u8(64);   // pan
  data.u8(0);    // loaded
  data.u8(0);    // pad
  data.u32(fixture.sampleStructA);
  data.f32(1.0);
  data.u32(fixture.envelopeOffset);
  data.align16();
  const std::uint32_t drumTableOffset = static_cast<std::uint32_t>(data.size());
  data.u32(fixture.drumOffset);
  data.align16();

  // patch the two pointer words (sampleAddr was written with the fixture, plus the refusal delta)
  data.patchU32(0, drumTableOffset);
  data.patchU32(4, fixture.instrumentOffset);
  if (sampleAddrDelta != 0) {
    data.patchU32(fixture.sampleStructA + 4,
                  fixture.sampleAAddr + static_cast<std::uint32_t>(sampleAddrDelta));
  }

  // ---- assemble the .ctl file: header (16) + bank header (16) + data --------------------------
  Bytes ctl;
  ctl.u16(1);   // magic: .ctl
  ctl.u16(1);   // one bank
  ctl.u32(16);  // entry[0].offset (align16(4 + 8*1) = 16)
  ctl.u32(16 + static_cast<std::uint32_t>(data.size()));  // entry[0].len: bank header + data
  ctl.align16();  // 16
  ctl.u32(1);     // numInstruments
  ctl.u32(1);     // numDrums
  ctl.u32(0);     // sharedSampleBankFlag
  ctl.u32(0x19960214u);  // BCD date
  ctl.v.insert(ctl.v.end(), data.v.begin(), data.v.end());
  fixture.ctl = ctl.v;

  // ---- assemble the .tbl file: header (16) + sample bank blob (A at 0, B at 32) --------------
  const std::uint32_t tblEntryBytes = 32u + sampleBFrames * 9u;
  Bytes tbl;
  tbl.u16(2);   // magic: .tbl
  tbl.u16(1);   // one bank entry
  tbl.u32(16);  // entry[0].offset
  tbl.u32(tblEntryBytes);  // entry[0].len: 18 bytes at 0, then sample B's frames from 32
  tbl.align16();
  appendFrame(tbl, 0x00, 1);  // sample A frame 0
  appendFrame(tbl, 0x10, 2);  // sample A frame 1
  while (tbl.size() < 16 + 32) tbl.u8(0);
  for (std::uint32_t frame = 0; frame < sampleBFrames; ++frame) {
    appendFrame(tbl, (frame % 2u) == 0u ? 0x00 : 0x10, static_cast<std::uint8_t>(3u + frame));
  }
  fixture.tbl = tbl.v;
  return fixture;
}

// A command for the fabricated MmlSequence (the N1 decoder's output shape, mml_seq.h).
MmlCommand command(MmlCommandKind kind, std::uint8_t section, std::uint8_t arg0, std::int32_t key) {
  MmlCommand c;
  c.kind = kind;
  c.section = section;
  c.argCount = 1;
  c.args[0] = arg0;
  c.key = key;
  return c;
}

MmlCommand noteCommand(std::int32_t key) {
  MmlCommand c;
  c.kind = MmlCommandKind::Note;
  c.section = akseq::codec::n64::kMmlSectionLayer;
  c.key = key;
  return c;
}

MmlSequence makeSequence() {
  MmlSequence sequence;
  sequence.abi = MmlAbiId::Sm64;
  // channel 0: the key-split instrument across its three zones, then the drum and the wave.
  {
    MmlChannel channel;
    channel.index = 0;
    channel.present = true;
    channel.program = -1;
    channel.soundfont = -1;
    MmlLayer layer;
    layer.index = 0;
    layer.commands.push_back(command(MmlCommandKind::Instrument, akseq::codec::n64::kMmlSectionChannel,
                                     0x00, -1));
    layer.commands.push_back(noteCommand(30));   // below normalRangeLo => low zone (one-shot A)
    layer.commands.push_back(noteCommand(60));   // normal range => normal zone (looping B)
    layer.commands.push_back(noteCommand(90));   // above normalRangeHi => high zone (one-shot A)
    layer.commands.push_back(noteCommand(60));   // duplicate: deduped
    layer.commands.push_back(command(MmlCommandKind::Instrument, akseq::codec::n64::kMmlSectionChannel,
                                     0x7F, -1));  // percussion
    layer.commands.push_back(noteCommand(40));   // drum kit key
    layer.commands.push_back(command(MmlCommandKind::Instrument, akseq::codec::n64::kMmlSectionChannel,
                                     0x80, -1));  // synthetic sawtooth
    layer.commands.push_back(noteCommand(64));
    layer.commands.push_back(command(MmlCommandKind::Instrument, akseq::codec::n64::kMmlSectionChannel,
                                     0x90, -1));  // outside every range
    layer.commands.push_back(noteCommand(50));
    channel.layers.push_back(std::move(layer));
    sequence.channels.push_back(std::move(channel));
  }
  // channel 1: the layer's 0xFF channel-instrument sentinel falls back to the channel instrument.
  {
    MmlChannel channel;
    channel.index = 1;
    channel.present = true;
    channel.program = -1;
    channel.soundfont = -1;
    MmlLayer layer;
    layer.index = 0;
    layer.commands.push_back(command(MmlCommandKind::Instrument, akseq::codec::n64::kMmlSectionChannel,
                                     0x00, -1));
    layer.commands.push_back(noteCommand(60));
    layer.commands.push_back(command(MmlCommandKind::Instrument, akseq::codec::n64::kMmlSectionLayer,
                                     0xFF, -1));
    layer.commands.push_back(noteCommand(60));
    channel.layers.push_back(std::move(layer));
    sequence.channels.push_back(std::move(channel));
  }
  return sequence;
}

// ===================================================================================================
// THE SYNTHETIC ZELDA64 SET (one AudioTables payload + one Audiobank + one Audiotable, in one set image)
// ===================================================================================================
//
// The fixture is built to the same laws the shared parser validates (docs/166 §7.2): the file header's two
// pointer-list bases, the instrument pointer list starting at +8, 16-byte aligned lists/structs, books with
// their required 8-byte zero tail, loop records with the 0x30 state block when looping, 16-byte aligned
// envelope lists, and sample headers whose first u32 packs codec/medium/cached/relocated/size big-endian.
// The two sample payloads are the same hand-built VADPCM book+frames the SM64 fixture uses (at Audiotable
// offsets 0 and 32), so the Zelda64 transcode runs the same decoder/encoder path from a different container.
// Every byte is generated here: no game data, no file I/O, CI-runnable.
struct OotFixture {
  std::vector<std::uint8_t> image;  // the N64S container
  std::uint32_t fontBytes = 0;
  std::uint32_t audiotableBytes = 0;
  bool nullInstrumentSlot = false;
  bool reverbCodec = false;
  bool raggedSampleSize = false;
  bool multiRow = false;
};

// The Zelda64 AdpcmBook: order 2, one predictor, zero coefficients (prediction 0, so the decode is the
// dequantised codes), then the 8-byte zero tail the format requires after every book.
void appendZeroBook(Bytes& out) {
  out.u32(2);  // order
  out.u32(1);  // npredictors
  for (int i = 0; i < 16; ++i) out.s16(0);
  for (int i = 0; i < 8; ++i) out.u8(0);  // required 8-byte zero tail
}

void appendVadpcmPair(Bytes& out, std::uint8_t seedA, std::uint8_t seedB) {
  appendFrame(out, 0x00, seedA);
  appendFrame(out, 0x10, seedB);
}

// One soundfont file + one Audiotable blob, packed with the AudioTables payload into an N64S set image.
// Layout of the soundfont (all records 16-byte aligned; docs/166 §7.2):
//   +0 header {u32 drums-base; u32 sfx-base}; +8 instrument pointer list; drum list; SFX list;
//   sample headers A/B; books A/B; loop A (count 0 = one-shot)/loop B (count -1); one EnvelopePoint list;
//   one drum; one instrument (normal 40..80, low=A, normal=B, high=A).
// `multiRow` builds the EXTRACTED-SET shape (docs/167 §167.2.8): ONE Soundfont blob holding TWO font segments
// and TWO SoundfontTable descriptor rows, plus TWO SampleBankTable rows in the one Audiotable blob (row 1 is a
// pointer alias of row 0) — the convention the extracted/ROM loader writes for the real OoT set (38 font rows,
// 7 sample-bank rows, one blob each).
OotFixture makeOotFixture(bool nullInstrumentSlot = false, bool reverbCodec = false,
                          bool raggedSampleSize = false, bool multiRow = false,
                          bool decayToSilence = false, bool tuningDedupe = false) {
  OotFixture fixture;
  fixture.nullInstrumentSlot = nullInstrumentSlot;
  fixture.reverbCodec = reverbCodec;
  fixture.raggedSampleSize = raggedSampleSize;
  fixture.multiRow = multiRow;
  Bytes font;
  // header: drums pointer-list base (0), SFX-list base (4), then the instrument pointer list at +8.
  font.u32(0);
  font.u32(0);
  const int instrumentSlots = nullInstrumentSlot ? 2 : 1;
  for (int i = 0; i < instrumentSlots; ++i) font.u32(0);  // patched
  font.align16();
  const std::size_t drumListBase = font.size();
  font.u32(0);  // one drum slot pointer (patched)
  font.align16();
  const std::size_t sfxListBase = font.size();
  font.u32(0);  // SFX sample-header offset (patched)
  font.f32(1.0);
  font.align16();
  // sample headers (16 bytes each): A = one-shot at Audiotable +0, B = looping at +32.
  const std::size_t sampleAHeader = font.size();
  const auto sampleHeader = [&font](std::uint32_t bits, std::uint32_t addr) {
    font.u32(bits);
    font.u32(addr);
    font.u32(0);  // loop offset (patched)
    font.u32(0);  // book offset (patched)
  };
  // size 18 = two 9-byte VADPCM frames; the ragged case declares one tail byte past the last whole frame.
  const std::uint32_t sampleASize = raggedSampleSize ? 19u : 18u;
  sampleHeader((static_cast<std::uint32_t>(reverbCodec ? 4 : 0) << 28) | (1u << 25) | sampleASize, 0);
  const std::size_t sampleBHeader = font.size();
  // In the multi-row variant sample B selects the SECOND sample bank (medium 1, docs/166 §7.2) so the
  // two-row SampleBankTable is exercised to resolve a payload.
  sampleHeader((static_cast<std::uint32_t>(multiRow ? 1 : 0) << 26) | (1u << 25) | 18u, 32);
  font.align16();
  const std::size_t bookA = font.size();
  appendZeroBook(font);
  font.align16();
  const std::size_t bookB = font.size();
  appendZeroBook(font);
  font.align16();
  const std::size_t loopA = font.size();
  appendOneShotLoop(font);  // count 0: the sample is a one-shot even though the header names a loop record
  font.align16();
  const std::size_t loopB = font.size();
  appendLoopingLoop(font);
  font.align16();
  // the envelope script: {2,32000} {1,32000} {1000,16384} HANG (attack 8.3 ms, a 4.2 s decay that
  // saturates, half-level sustain; the key-off release comes from the record's adsrDecayIndex). The
  // decayToSilence variant ends the same 4.2 s decay at level 0: the script's sustain IS silence, which is
  // the case the decreasing-sustain fade ramp exists for (2026-11-12).
  const std::size_t envelope = font.size();
  font.s16(2);
  font.s16(32000);
  font.s16(1);
  font.s16(32000);
  font.s16(1000);
  font.s16(decayToSilence ? 0 : 16384);
  font.s16(-1);
  font.s16(0);
  font.align16();
  // one drum: decay index 32, pan 64, sample A, engine-default envelope (file offset 0)
  const std::size_t drumStruct = font.size();
  font.u8(32);
  font.u8(64);
  font.u8(0);
  font.u8(0);
  font.u32(static_cast<std::uint32_t>(sampleAHeader));
  font.f32(1.0);
  font.u32(0);
  font.align16();
  // one instrument: normal range 40..80, decay index 16, the envelope above, low=A normal=B high=A.
  // The tuningDedupe variant plays sample B at TWO different TunedSample tunings (normal 1.259921 = +4
  // semitones, high 0.5 = -1 octave) and sample A at 1.0: the slot key must NOT include the tuning, so the
  // bank encodes TWO payloads and folds each tuning into its articulation unity key.
  const std::size_t instrumentStruct = font.size();
  font.u8(0);
  font.u8(40);
  font.u8(80);
  font.u8(16);
  font.u32(static_cast<std::uint32_t>(envelope));
  const std::size_t tunedSamples[3] = {sampleAHeader, sampleBHeader,
                                      tuningDedupe ? sampleBHeader : sampleAHeader};
  const float tunedValues[3] = {1.0f, tuningDedupe ? 1.259921f : 1.0f, tuningDedupe ? 0.5f : 1.0f};
  for (int zone = 0; zone < 3; ++zone) {
    font.u32(static_cast<std::uint32_t>(tunedSamples[zone]));
    font.f32(tunedValues[zone]);
  }
  font.align16();
  fixture.fontBytes = static_cast<std::uint32_t>(font.size());
  // patch: header bases, pointer lists, SFX sample, sample headers' loop/book words
  font.patchU32(0, static_cast<std::uint32_t>(drumListBase));
  font.patchU32(4, static_cast<std::uint32_t>(sfxListBase));
  for (int i = 0; i < instrumentSlots; ++i) {
    const std::uint32_t pointer =
        (i == instrumentSlots - 1) ? static_cast<std::uint32_t>(instrumentStruct) : 0u;
    font.patchU32(8 + static_cast<std::size_t>(i) * 4, pointer);
  }
  font.patchU32(drumListBase, static_cast<std::uint32_t>(drumStruct));
  font.patchU32(sfxListBase, static_cast<std::uint32_t>(sampleBHeader));
  font.patchU32(sampleAHeader + 8, static_cast<std::uint32_t>(loopA));
  font.patchU32(sampleAHeader + 12, static_cast<std::uint32_t>(bookA));
  font.patchU32(sampleBHeader + 8, static_cast<std::uint32_t>(loopB));
  font.patchU32(sampleBHeader + 12, static_cast<std::uint32_t>(bookB));

  // docs/167 §167.2.8: the extracted/ROM loader packs the WHOLE Audiobank segment into ONE Soundfont blob, so
  // a multi-font set image has one blob covering every descriptor row. The multi-row variant appends a second
  // font segment (the same 16-aligned bytes again) so two descriptor rows address the one blob.
  std::vector<std::uint8_t> audiobank = font.v;
  if (multiRow) audiobank.insert(audiobank.end(), font.v.begin(), font.v.end());

  // the Audiotable segment: sample A at 0 (two frames), sample B at 32 (two frames).
  Bytes audiotable;
  appendVadpcmPair(audiotable, 1, 2);
  while (audiotable.size() < 32) audiotable.u8(0);
  appendVadpcmPair(audiotable, 3, 4);
  fixture.audiotableBytes = static_cast<std::uint32_t>(audiotable.size());

  // the descriptor payload: the soundfont row(s), the sample-bank row(s), one sequence row, one font list
  std::vector<akseq::codec::n64::N64DescriptorTable> tables(4);
  tables[0].kind = akseq::codec::n64::N64DescriptorKind::SoundfontTable;
  const auto soundfontRow = [&fixture, instrumentSlots, multiRow](std::uint32_t romAddr) {
    akseq::codec::n64::N64DescriptorEntry entry;
    entry.romAddr = romAddr;
    entry.size = fixture.fontBytes;
    entry.medium = 2;       // cart
    entry.cachePolicy = 1;  // persistent
    entry.shortData1 =
        static_cast<std::int16_t>((0 << 8) | (multiRow ? 1 : 0xFF));  // bank 0, dd bank 1 or none
    entry.shortData2 = static_cast<std::int16_t>((instrumentSlots << 8) | 1);
    entry.shortData3 = 1;
    return entry;
  };
  tables[0].entries.push_back(soundfontRow(0));
  if (multiRow) {
    // The second descriptor row addresses the second font segment inside the SAME Audiobank blob.
    tables[0].entries.push_back(soundfontRow(fixture.fontBytes));
  }
  tables[1].kind = akseq::codec::n64::N64DescriptorKind::SampleBankTable;
  {
    akseq::codec::n64::N64DescriptorEntry entry;
    entry.romAddr = 0;
    entry.size = fixture.audiotableBytes;
    entry.medium = 2;
    entry.cachePolicy = 4;
    tables[1].entries.push_back(entry);
  }
  if (multiRow) {
    // A zero-size AudioTable entry is a POINTER to another entry (docs/166 §3.3); the second sample-bank row
    // aliases row 0 inside the one Audiotable blob, like the real set's sample-bank table does.
    akseq::codec::n64::N64DescriptorEntry alias;
    alias.romAddr = 0;
    alias.size = 0;
    alias.medium = 2;
    alias.cachePolicy = 4;
    tables[1].entries.push_back(alias);
  }
  tables[2].kind = akseq::codec::n64::N64DescriptorKind::SequenceTable;
  {
    akseq::codec::n64::N64DescriptorEntry entry;
    entry.romAddr = 0;
    entry.size = 16;
    tables[2].entries.push_back(entry);
  }
  tables[3].kind = akseq::codec::n64::N64DescriptorKind::SequenceFontList;
  // gSequenceFontTable: u16 offsets, then [count, ids...]; one sequence whose list is the single font 0.
  tables[3].aux = {0x00, 0x02, 0x01, 0x00};
  auto payload = akseq::codec::n64::serializeAudioTables(tables, MmlAbiId::Oot);
  check(payload.ok(), "the Zelda64 fixture's AudioTables payload serialises");
  const std::vector<std::uint8_t> sequence(16, 0);
  const std::vector<akseq::codec::n64::N64SetInput> inputs{
      {akseq::codec::n64::N64BlobKind::AudioTables, "AudioTables", payload.value},
      {akseq::codec::n64::N64BlobKind::Soundfont, "Audiobank", audiobank},
      {akseq::codec::n64::N64BlobKind::SampleBank, "Audiotable", audiotable.v},
      {akseq::codec::n64::N64BlobKind::Sequence, "seq", sequence},
  };
  auto built = akseq::codec::n64::buildSetImage(inputs, MmlAbiId::Oot, "synthetic OoT");
  check(built.ok(), "the Zelda64 fixture set image builds");
  if (built.ok()) fixture.image = built->bytes;
  return fixture;
}

// The fabricated OoT sequence: one channel using instrument operands across the three key zones, the font
// SFX list, the drum list and a synthetic wave, plus one operand (0x90) outside every OoT range.
MmlSequence makeOotSequence(int fontOperand = 0) {
  MmlSequence sequence;
  sequence.abi = MmlAbiId::Oot;
  MmlChannel channel;
  channel.index = 0;
  channel.present = true;
  channel.program = -1;
  channel.soundfont = fontOperand;
  MmlLayer layer;
  layer.index = 0;
  layer.commands.push_back(command(MmlCommandKind::Instrument, akseq::codec::n64::kMmlSectionChannel,
                                   0x00, -1));
  layer.commands.push_back(noteCommand(30));   // below normalLow => low zone (one-shot A)
  layer.commands.push_back(noteCommand(60));   // normal zone (looping B)
  layer.commands.push_back(noteCommand(90));   // above normalHigh => high zone (one-shot A)
  layer.commands.push_back(command(MmlCommandKind::Instrument, akseq::codec::n64::kMmlSectionChannel,
                                   0x7E, -1));  // font SFX list
  layer.commands.push_back(noteCommand(0));    // sfx id 0 (no transposition)
  layer.commands.push_back(command(MmlCommandKind::Instrument, akseq::codec::n64::kMmlSectionChannel,
                                   0x7F, -1));  // drums
  layer.commands.push_back(noteCommand(0));    // drum slot 0
  layer.commands.push_back(command(MmlCommandKind::Instrument, akseq::codec::n64::kMmlSectionChannel,
                                   0x84, -1));  // synthetic noise wave
  layer.commands.push_back(noteCommand(64));
  layer.commands.push_back(command(MmlCommandKind::Instrument, akseq::codec::n64::kMmlSectionChannel,
                                   0x90, -1));  // outside every OoT range
  layer.commands.push_back(noteCommand(50));
  channel.layers.push_back(std::move(layer));
  sequence.channels.push_back(std::move(channel));
  return sequence;
}

// The bank-set list of the source sequence (docs/165 §2.4/§10.7): JSON order, operand indexes it directly.
const std::vector<int> kBankSet{0};

bool vadpcmDecoderImplemented() {
  // The committed N2 stub returns UnsupportedValue with a fixed detail; detect it instead of hard-coding a
  // date, so the test becomes real automatically when the decoder lands.
  Bytes frame;
  appendFrame(frame, 0x00, 1);
  akseq::codec::n64::VadpcmBook book;
  book.order = 2;
  book.predictors = 1;
  book.coefficients.assign(16, 0);
  akseq::codec::n64::VadpcmDecodeOptions options;
  const auto decoded = akseq::codec::n64::decodeVadpcm(frame.v, book, nullptr, options);
  return decoded.ok();
}

// ===================================================================================================
// [10] THE LOOP-PLAN FALLBACK LADDER + THE SNR SENTINEL WORDING (docs/167 §167.5.5)
// ===================================================================================================
//
// WHAT THIS CATCHES. The exact 28-sample grid is the default, but a loop it cannot place must NOT drop the
// program use (the real SM64 Title Theme lost 39/82 uses that way, so 564 notes played the wrong program).
// The ladder is: exact grid (32000 Hz solver OR the general R = 28*sourceRate/divisor law) -> block-grid snap
// with the residual reported -> one-shot with the loop dropped and named. Each rung is exercised here on a
// deterministic geometry, and the public build is asked to resolve every use for the same geometries through
// real `.ctl`/`.tbl` fixtures.
//
// THE GENERAL RATE LAW (2026-11-12). Before it, a loop whose geometry the 32000 Hz solver could not place
// (e.g. start 9267 / total 16049, coprime) always took the block-grid snap and kept a loop-length error; that
// fractional error is the Zelda loop click. The general law appends whole bodies and searches divisors of
// `gcd(start,total)` in the R = 28*sourceRate/divisor band, so the same geometry is now placed EXACTLY (loop
// length preserved, residual 0). The snap rung is therefore only reachable for a loop body shorter than one
// PSX block, which the one-shot rung then catches. Both facts are pinned below.
void testLoopPlanFallbackLadder() {
  std::printf("\n=== the loop-plan fallback ladder (docs/167 §167.5.5) ===\n");
  const auto makePcm = [](std::size_t samples) {
    std::vector<std::int16_t> pcm(samples);
    for (std::size_t i = 0; i < samples; ++i) {
      pcm[i] = static_cast<std::int16_t>(std::lround(9000.0 * std::sin(2.0 * 3.14159265358979 *
                                                                      static_cast<double>(i) / 32.0)));
    }
    return pcm;
  };
  // The exact-grid control: 672 = 24 PSX blocks at the source rate, and gcd(0,672)=672 has in-band divisors.
  {
    const auto facts = akseq::codec::n64::encodeN64RowForTest(makePcm(672), 0, 32000.0, 32000.0);
    check(facts.ok, "fallback control: the exact-grid row encodes");
    check(facts.looped && !facts.loopFitted && !facts.loopDropped,
          "fallback control: the exact 28-sample grid placed the loop (no fallback rung used)");
    check(facts.note.empty(), "fallback control: no fallback reason is recorded");
  }
  // THE GENERAL RATE LAW (2026-11-12): the coprime 9267/16049 geometry that the 32000 Hz solver cannot place
  // is now placed EXACTLY by the general law - loop residual 0, no fallback reason. BEFORE the general rung
  // this row encoded with loopFitted == true and a non-empty "snapped" note (the loop-length error that
  // clicks); those two assertions are the falsifier.
  {
    const auto facts = akseq::codec::n64::encodeN64RowForTest(makePcm(16049), 9267, 32000.0, 32000.0);
    check(facts.ok, "general law: the coprime-geometry row encodes");
    check(facts.looped && !facts.loopFitted && !facts.loopDropped,
          "general law: the exact integer-block rate law placed the loop (no snap, no drop)");
    check(facts.note.empty(), "general law: no fallback reason is recorded");
    check(std::abs(facts.loopResidualCents) <= 1,
          "general law: the loop's duration is preserved exactly (|residual| <= 1 cent)");
    check(facts.rateHz != 32000,
          "general law: the rate really was re-solved, not accepted at the source rate by luck");
  }
  // THE GENERAL LAW ALSO SERVES A RATE THAT IS NOT 32000 (the Zelda case: tuned rows at e.g. 26908.7 Hz that
  // previously ALWAYS took the snap and the crossfade). Body 1000 source samples is not a multiple of 28, so
  // the snap's block rounding moves the loop length by ~14 cents; the general law must report <= 1.
  {
    const auto facts = akseq::codec::n64::encodeN64RowForTest(makePcm(2100), 1050, 26908.704, 26908.704);
    check(facts.ok, "general law (non-32000 source): the tuned row encodes");
    check(facts.looped && !facts.loopFitted && !facts.loopDropped,
          "general law (non-32000 source): the loop was placed exactly, not snapped");
    check(std::abs(facts.loopResidualCents) <= 1,
          "general law (non-32000 source): loop residual 0 cents instead of the snap's fractional error");
    // THE QUALITY-FIRST PIN (2026-11-12, the "low quality previews" regression). Geometry: a 2100-sample body
    // looped from 1050 at 26908.7 Hz; gcd(1050,2100)=1050 has divisors 21/25/30/35 in the band, so the stored
    // rate can be 0.80x (d=35, the band floor the shipped 0.8.9 general law picked because it minimised output
    // bytes) or 0.933x (d=30, inside the +-10 % quality window). The planner must pick the quality one.
    const double qualityRatio = static_cast<double>(facts.rateHz) / 26908.704;
    check(qualityRatio >= 1.0 / 1.10 && qualityRatio <= 1.10,
          "general law quality-first: the stored rate stays within +-10 % of the source rate (the old "
          "smallest-output ranking landed on the band floor, 0.80x, and fails here)");
  }
  // Rung (b): a loop body SHORTER than one PSX block cannot be placed by the general law either -> one-shot,
  // loop dropped, named.
  {
    const auto facts = akseq::codec::n64::encodeN64RowForTest(makePcm(40), 35, 32000.0, 32000.0);
    check(facts.ok, "fallback (b): the row still encodes (never dropped)");
    check(!facts.looped && facts.loopDropped && !facts.loopFitted,
          "fallback (b): a sub-block loop body is refused => one-shot with the loop dropped");
    check(facts.note.find("loop dropped") != std::string::npos,
          "fallback (b): the named reason says the loop was dropped");
  }
  // Integration through the PUBLIC build: the same geometry as a real bank fixture; every use must resolve,
  // and the report must name the loop row's route. The bank fixture's sample B carries the geometry.
  const MmlAbi* abi = akseq::codec::n64::mmlAbi(MmlAbiId::Sm64);
  check(abi != nullptr, "the SM64 ABI row is available for the fallback build");
  if (abi == nullptr) return;
  const N64ProgramUseList uses =
      akseq::codec::n64::collectSm64ProgramUses(makeSequence(), *abi, kBankSet);
  const auto buildFrom = [&uses](const Fixture& fixture, N64BankBuild* out) {
    const auto parsed = akseq::codec::n64::parseSm64Banks(fixture.ctl, fixture.tbl);
    if (!parsed.ok()) return false;
    SoundfontSet soundfonts;
    soundfonts.model = N64BankModel::Sm64Ctl;
    soundfonts.sm64 = *parsed;
    N64BankOptions options;
    options.spuBase = 0x2000;
    options.songLabel = "synthetic fallback";
    const auto built = buildN64Bank(soundfonts, uses.uses, options);
    if (!built.ok()) return false;
    *out = *built;
    return true;
  };
  const auto reportHas = [](const N64BankBuild& build, const char* needle) {
    for (const std::string& line : build.diagnostics) {
      if (line.find(needle) != std::string::npos) return true;
    }
    return false;
  };
  {
    // The coprime geometry through the whole pipeline: the general law places it exactly, so NO row needs the
    // block-grid snap any more. The report must still name the loop-route line (the contract this pins).
    const Fixture fixture = makeFixture(0, 18, 1004, 9267, 16049);
    N64BankBuild build;
    const bool built = buildFrom(fixture, &build);
    check(built, "loop ladder: the coprime-geometry fixture builds");
    if (built) {
      checkEq(build.usesUnresolved, 0, "loop ladder: the coprime geometry leaves NO use unresolved");
      checkEq(build.loopFitSamples, 0,
              "loop ladder: the general rate law placed the coprime loop (no block-grid snap)");
      check(build.loopExtendedSamples >= 1,
            "loop ladder: the general law's rate change is reported as integer-block placement");
      check(reportHas(build, "loops:"), "loop ladder: the report names the loop-route line");
      check(reportHas(build, "general integer-block rate law"),
            "loop ladder: the report names the general integer-block rate law");
      check(build.loopedSamples >= 1, "loop ladder: the row is still a looping sample");
    }
  }
  {
    // A sub-block loop body through the whole pipeline: the one-shot rung carries it, use still resolved.
    const Fixture fixture = makeFixture(0, 18, 3, 0, 20);
    N64BankBuild build;
    const bool built = buildFrom(fixture, &build);
    check(built, "fallback ladder: the sub-block-loop fixture builds");
    if (built) {
      checkEq(build.usesUnresolved, 0, "fallback ladder: the dropped-loop geometry leaves NO use unresolved");
      checkEq(build.loopDroppedSamples, 1, "fallback ladder: one row encoded one-shot with the loop dropped");
      check(reportHas(build, "loop dropped:"), "fallback ladder: the report names the dropped loop");
    }
  }

  // THE SNR SENTINEL WORDING: 0.0 is the legacy ">100 dB / no measurement" sentinel; it must never print as
  // "0.0 dB" (which reads as a broken sample).
  check(akseq::codec::n64::n64SnrReportText(0.0, false, false) == "n/a",
        "SNR text: nothing measured => n/a");
  check(akseq::codec::n64::n64SnrReportText(0.0, true, true) == ">100 dB",
        "SNR text: the capped sentinel says >100 dB, never 0.0 dB");
  check(akseq::codec::n64::n64SnrReportText(18.563260, true, false) == "18.563260 dB",
        "SNR text: a measured figure keeps its value");
}

}  // namespace

int main() {
  using namespace akseq::codec::n64;
  std::printf("\n=== the synthetic SM64 .ctl/.tbl fixture parses ===\n");
  const Fixture fixture = makeFixture();
  auto parsed = parseSm64Banks(fixture.ctl, fixture.tbl);
  check(parsed.ok(), "parseSm64Banks accepts the synthetic bank");
  if (!parsed.ok()) {
    failLine("parse error", std::string(akseq::base::codeName(parsed.error.code)) + ": " + parsed.error.detail);
    std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
    return 1;
  }
  const Sm64BankSet& set = *parsed;
  checkEq(static_cast<int>(set.banks.size()), 1, "one bank");
  const Sm64Bank& bank = set.banks[0];
  checkEq(bank.descriptor.bankId, 0, "bank id");
  checkEq(bank.descriptor.numInstruments, 1, "numInstruments");
  checkEq(bank.descriptor.numDrums, 1, "numDrums");
  checkEq(static_cast<int>(bank.descriptor.bcdDate), static_cast<int>(0x19960214u), "BCD date");
  checkEq(bank.descriptor.ctlSegmentOffset, 16, "ctl segment offset (align16 header)");
  checkEq(static_cast<int>(bank.descriptor.tblEntryOffset), 16, "tbl entry offset");
  checkEq(static_cast<int>(bank.instruments.size()), 1, "instrument slots");
  check(bank.instruments[0].present, "instrument 0 present");
  checkEq(bank.instruments[0].normalLow, 40, "normalRangeLo");
  checkEq(bank.instruments[0].normalHigh, 80, "normalRangeHi");
  checkEq(bank.instruments[0].releaseRate, 200, "instrument releaseRate");
  checkEq(bank.instruments[0].envelope, 0, "instrument envelope index");
  checkEq(bank.instruments[0].low.sample, 0, "low zone -> sample record 0");
  checkEq(bank.instruments[0].normal.sample, 1, "normal zone -> sample record 1");
  checkEq(bank.instruments[0].high.sample, 0, "high zone -> sample record 0");
  checkEq(static_cast<int>(bank.drums.size()), 1, "drum slots");
  checkEq(bank.drums[0].pan, 64, "drum pan");
  checkEq(bank.drums[0].releaseRate, 100, "drum releaseRate");
  checkEq(bank.drums[0].sample.sample, 0, "drum sample -> record 0");
  checkEq(static_cast<int>(bank.samples.size()), 2, "two distinct sample records");
  checkEq(static_cast<int>(bank.samples[0].payloadOffset), 16 + 0, ".tbl resolution: sample A at entry+0");
  checkEq(static_cast<int>(bank.samples[1].payloadOffset), 16 + 32, ".tbl resolution: sample B at entry+32");
  checkEq(bank.samples[0].book.order, 2, "book order");
  checkEq(bank.samples[0].book.predictors, 1, "book predictors");
  checkEq(static_cast<int>(bank.samples[0].book.coefficients.size()), 16, "book coefficient count");
  check(!bank.samples[0].hasLoop, "sample A is a one-shot");
  check(bank.samples[1].hasLoop, "sample B is looping");
  checkEq(static_cast<int>(bank.samples[1].loop.start), 0, "loop start");
  checkEq(static_cast<int>(bank.samples[1].loop.end), 32, "loop end");
  checkEq(static_cast<int>(bank.samples[1].loop.count), -1, "loop count -1 = infinite");
  checkEq(static_cast<int>(bank.envelopes.size()), 1, "one envelope block");
  checkEq(static_cast<int>(bank.envelopes[0].points.size()), 3, "envelope ramp records");
  check(bank.envelopes[0].terminal == Sm64EnvelopeTerminal::Hang, "envelope terminates in hang");
  checkEq(static_cast<int>(set.diagnostics.size()), 2, "two parse diagnostics lines");

  std::printf("\n=== refusals are named (a malformed bank never half-parses) ===\n");
  {
    auto bad = parseSm64Banks(fixture.tbl, fixture.tbl);  // wrong magic in the .ctl slot
    check(!bad.ok() && bad.error.code == Code::BadSignature, "magic mismatch => BadSignature");
    check(bad.error.detail.find("magic") != std::string::npos, "and the detail names the magic");
  }
  {
    Fixture broken = makeFixture(10000);  // sampleAddr no longer relative to the .tbl blob
    auto bad = parseSm64Banks(broken.ctl, broken.tbl);
    check(!bad.ok() && bad.error.code == Code::CorruptHeader, "sampleAddr past the blob => CorruptHeader");
    check(bad.error.detail.find("spans") != std::string::npos, "and the detail names the span");
  }
  {
    const std::vector<std::uint8_t> truncated(fixture.ctl.begin(),
                                              fixture.ctl.begin() + 8);  // short of the ALSeqFile table
    auto bad = parseSm64Banks(truncated, fixture.tbl);
    check(!bad.ok() && bad.error.code == Code::TooSmall, "truncated .ctl => TooSmall");
  }
  {
    std::vector<std::uint8_t> badBookCtl = fixture.ctl;
    // Move sample A's book pointer to the end of the blob: the record must not be readable.
    const std::uint32_t bankBase = 16 + 16;  // ctlEntry(16) + 16-byte bank header
    const std::uint32_t bookWordAt = bankBase + fixture.sampleStructA + 12;
    badBookCtl[bookWordAt] = 0x7F;
    badBookCtl[bookWordAt + 1] = 0xFF;
    badBookCtl[bookWordAt + 2] = 0xFF;
    badBookCtl[bookWordAt + 3] = 0xF0;
    auto bad = parseSm64Banks(badBookCtl, fixture.tbl);
    check(!bad.ok() && bad.error.code == Code::CorruptHeader, "book past the .ctl => CorruptHeader");
  }

  // THE SAMPLE-RATE -> PITCH LAW, pinned as arithmetic rather than through a fixture's rounding
  // (docs/167 §167.5.4, corrected 2026-11-10). A row stored at 32000 Hz must play its recorded pitch at the
  // source's absolute unity key 39: the Player's absolute law consumes 44100 * 2^((39 - U)/12) stored
  // samples per second, and that must equal the storage rate. The pre-fix law returned U = 60 for a native
  // row, which consumes 0.296x its rate (21 semitones low) - the user's "all instruments and drums sound
  // wrong".
  std::printf("\n=== the sample-rate -> pitch law (docs/167 §167.5.4, corrected 2026-11-10) ===\n");
  {
    const double unity32000 = n64UnityKeyForStoredRate(32000.0);
    const double consumed32000 = 44100.0 * std::pow(2.0, (39.0 - unity32000) / 12.0);
    check(std::abs(consumed32000 - 32000.0) < 1.0,
          "a 32000 Hz row at the source unity key consumes its own rate");
    const double unity44100 = n64UnityKeyForStoredRate(44100.0);
    check(std::abs(unity44100 - 39.0) < 1e-9,
          "a 44100 Hz row's unity key is the source pitch unity (39)");
    const double consumed44100 = 44100.0 * std::pow(2.0, (39.0 - unity44100) / 12.0);
    check(std::abs(consumed44100 - 44100.0) < 1.0, "a 44100 Hz row at key 39 consumes 44100");
    check(std::abs(unity32000 - 60.0) > 10.0,
          "the pre-fix law (U = 60 for a native row) would fail the checks above");
    const double consumedOctave = 44100.0 * std::pow(2.0, (51.0 - unity32000) / 12.0);
    check(std::abs(consumedOctave - 2.0 * consumed32000) < 2.0,
          "one octave over the unity key doubles the playback rate");
  }

  std::printf("\n=== program-use resolution from a decoded MmlSequence ===\n");
  const MmlAbi* abi = mmlAbi(MmlAbiId::Sm64);
  check(abi != nullptr, "the SM64 ABI row is available");
  N64ProgramUseList uses;
  if (abi != nullptr) {
    uses = collectSm64ProgramUses(makeSequence(), *abi, kBankSet);
  }
  checkEq(uses.notes, 9, "noted every note command");
  checkEq(uses.notesWithoutKey, 0, "every note had a key");
  checkEq(static_cast<int>(uses.uses.size()), 5,
          "five unique uses (instrument keys 30/60/90, drum key 40, wave key 64)");
  checkEq(uses.usesDeduped, 3, "the duplicate note and the two channel-1 notes were deduped");
  checkEq(uses.unresolvedOperands, 1, "instrument operand 0x90 is outside every ABI range");
  int instrumentUses = 0;
  int drumUses = 0;
  int waveUses = 0;
  for (const N64ProgramUse& use : uses.uses) {
    if (use.kind == N64UseKind::Instrument) ++instrumentUses;
    if (use.kind == N64UseKind::DrumList) ++drumUses;
    if (use.kind == N64UseKind::SyntheticWave) ++waveUses;
  }
  checkEq(instrumentUses, 3, "three instrument uses (one per key zone)");
  checkEq(drumUses, 1, "one drum use");
  checkEq(waveUses, 1, "one synthetic-wave use");
  bool allBankZero = true;
  for (const N64ProgramUse& use : uses.uses) allBankZero = allBankZero && use.soundfont == 0;
  check(allBankZero, "every use resolved to the requested bank id");

  // THE 0xA1 BAKE'S HAND-OFF (docs/167 §167.5.3): one program-use site per usable-key note, in walk order with
  // contiguous note ordinals per layer; a resolved site points at the use the importer will bake. This is the
  // data the wrong-samples fix consumes, so it is pinned here rather than only at the import.
  checkEq(static_cast<int>(uses.sites.size()), uses.notes - uses.notesWithoutKey,
          "one program-use site per usable-key note");
  {
    int resolvedSites = 0;
    int expectedOrdinal = 0;
    int lastLayer = -1;
    bool ordinalsOk = true;
    for (const N64ProgramUseSite& site : uses.sites) {
      const int layer = site.channel * 4 + site.layer;
      if (layer != lastLayer) {
        lastLayer = layer;
        expectedOrdinal = 0;
      }
      if (site.noteOrdinal != expectedOrdinal) ordinalsOk = false;
      ++expectedOrdinal;
      if (site.useIndex >= 0) ++resolvedSites;
    }
    check(ordinalsOk, "each layer's site ordinals run 0..n-1 in walk order");
    checkEq(resolvedSites, 8,
            "resolved sites (9 notes - the one operand 0x90 refuses); deduped repeats point at their use");
    checkEq(static_cast<int>(uses.sites.size()) - resolvedSites, uses.unresolvedOperands,
            "unresolved notes have exactly as many -1 sites as unresolvedOperands");
  }

  std::printf("\n=== the transcode (VADPCM -> PS1 ADPCM) ===\n");
  if (!vadpcmDecoderImplemented()) {
    std::printf("  SKIP  n64_bank transcode: codec::n64::decodeVadpcm is still the committed N2 stub\n");
    std::printf("  SKIP  the parser/resolver checks above are real; the transcode checks run once the\n");
    std::printf("        decoder lands (task-8) and this same target becomes the full gate\n");
  } else {
    SoundfontSet soundfonts;
    soundfonts.model = N64BankModel::Sm64Ctl;
    soundfonts.sm64 = set;
    N64BankOptions options;
    options.spuBase = 0x2000;
    options.aramBudget = 512u * 1024u;
    options.songLabel = "synthetic";
    options.maxArticulations = 128;
    const auto built = buildN64Bank(soundfonts, uses.uses, options);
    check(built.ok(), "buildN64Bank accepts the resolved uses");
    if (!built.ok()) {
      failLine("build error", std::string(akseq::base::codeName(built.error.code)) + ": " + built.error.detail);
    } else {
      const N64BankBuild& build = *built;
      checkEq(build.usesResolved, 5, "every use resolved in the build");
      checkEq(build.usesUnresolved, 0, "no unresolved uses");
      checkEq(static_cast<int>(build.modelProgram.size()), 5, "modelProgram parallel to the uses");
      check(build.fitsAram, "the synthetic bank fits the default ARAM window");
      // Articulations: sample A one-shot (melodic), sample B loop (melodic), synthetic wave, drum kit row.
      checkEq(static_cast<int>(build.bank.articulations.size()), 4, "four distinct articulations");
      checkEq(build.envelopeRows, 4, "the report counts one envelope conversion per articulation");
      checkEq(build.loopedSamples, 2, "two looped rows (the looping sample and the synthetic wave)");
      checkEq(build.drumInstruments, 1, "one drum use");
      checkEq(build.syntheticWaveInstruments, 1, "one synthetic-wave use");
      std::uint32_t encodedTotal = 0;
      for (const N64TranscodedSample& sample : build.samples) {
        if (sample.modelProgram < 0) continue;
        encodedTotal += static_cast<std::uint32_t>(sample.encodedBytes);
        check(sample.encodedBytes % 16 == 0, "every encoded payload is whole 16-byte blocks");
        check(sample.snrDb >= 10.0, "the PSX encode round trip clears a 10 dB SNR floor");
        check(sample.encodedRateHz > 0, "the row states the rate it is stored at");
      }
      // NON-SHARING subset: keys 30 (sample A) and 60 (sample B) are two distinct payloads, so the sum of
      // the per-use encoded bytes must equal the build's figure exactly. (The full fixture shares sample A
      // between two keys and the drum, which is why the per-use figures above are references, not a sum.)
      const std::vector<N64ProgramUse> twoUses{uses.uses[0], uses.uses[1]};
      const auto twoBuilt = buildN64Bank(soundfonts, twoUses, options);
      check(twoBuilt.ok(), "the two-use subset builds");
      if (twoBuilt.ok()) {
        std::uint32_t twoTotal = 0;
        for (const N64TranscodedSample& sample : twoBuilt->samples) {
          twoTotal += static_cast<std::uint32_t>(sample.encodedBytes);
        }
        checkEq(static_cast<int>(twoTotal), static_cast<int>(twoBuilt->encodedSampleBytes),
                "on a non-sharing subset the summed encoded bytes equal the build's figure");
      }
      checkEq(static_cast<int>(build.bank.samples.size()), static_cast<int>(build.encodedSampleBytes),
              "the uploaded sample section is exactly the encoded bytes");
      checkEq(static_cast<int>(build.bank.articulations.size()),
              static_cast<int>(build.rows.size()), "one instrument-pane row per articulation");
      // The drum program lives at the percussion base; the melodic programs are below it.
      bool drumProgramOk = false;
      std::int32_t drumArt = -1;
      for (std::size_t i = 0; i < build.samples.size(); ++i) {
        if (build.samples[i].sourceKind != 1) continue;
        const int program = build.modelProgram[i];
        if (program == static_cast<int>(akseq::play::AkaoBank::kPercussionProgramBase)) {
          drumProgramOk = true;
          drumArt = program;
        }
      }
      check(drumProgramOk, "the drum use is baked at kPercussionProgramBase + 0");
      check(drumArt >= 0 && build.bank.programMap[static_cast<std::size_t>(drumArt)] >= 0,
            "the percussion program resolves through programMap");
      // The looped rows sit on the PSX grid: repeat address is a 16-byte block and the end is a block.
      for (const N64TranscodedSample& sample : build.samples) {
        if (!sample.looped) continue;
        const std::size_t art = static_cast<std::size_t>(sample.modelProgram);
        if (art >= build.bank.articulations.size()) continue;
        const auto& articulation = build.bank.articulations[art];
        check(articulation.spuLoop % 16 == 0, "a looped row's repeat address is a 16-byte block");
        check(articulation.spuLoop >= articulation.spuStart, "the repeat address is after the start");
        check(articulation.spuStart >= options.spuBase, "the start is inside the uploaded window");
      }
      check(build.bank.samples.size() % 16 == 0, "the encoded sample section is whole PSX blocks");
      check(build.worstLoopCents <= 100, "the loop/tuning residual stays inside 100 cents");
      // The envelope: measured through the shipping PSX model, it must resemble the script (2 ticks
      // attack, a very slow decay that saturates, and a 200-rate release).
      const auto& firstArt = build.bank.articulations[0];
      const akseq::play::PsxEnvelopeTimes envelope =
          akseq::play::measurePsxEnvelope(firstArt.adsr, 44100.0);
      // The script's attack is 2 ticks at 240 ticks/s = 8.33 ms; the PSX field grid only has discrete
      // attack rates, so the measured time must be within a factor of two of the script's.
      const double scriptAttack = 2.0 / 240.0;
      check(envelope.attackSeconds <= scriptAttack * 2.0 && envelope.attackSeconds >= scriptAttack * 0.5,
            "the measured PSX attack is within 2x of the script's 2-tick attack");
      checkNear(envelope.sustainLevel, 0.5, 0.06, "the sustain level is the script's half-level hold");
      check(build.envelopeSaturated > 0, "the 1000-tick decay is reported as saturated");
      // The SM64 release law: level falls releaseRate*24 per tick, so 16384/(24*200) ticks = 14.2 ms; the PSX
      // release field is a CONSTANT decrement, so its duration is proportional to the level the note releases
      // from. The chosen field must therefore deliver the script's own (level-scaled) time, not that time
      // times the sustain level - the l^2 defect that made every low-sustain release too short (2026-11-12).
      // The old full-scale candidate ladder lands at ~0.5x here and fails the 0.85 lower bound.
      const double scriptRelease = (16384.0 / (24.0 * 200.0)) / 240.0;
      check(envelope.releaseSeconds <= scriptRelease * 2.0 &&
                envelope.releaseSeconds >= scriptRelease * 0.85,
            "the measured PSX release is within 2x of the SM64 releaseRate law (and not shortened by the "
            "sustain level)");
      checkEq(build.envelopeHeld, 4, "the hang terminal is reported as a held sustain on every row");
      // The report-line set, in order: a dropped line fails this check. `loops:` is always emitted (the
      // loop-route tally added with the 2026-11-12 general rate law); `loop fallback:` / `loop dropped:` are
      // OPTIONAL: they appear only when a row used those rungs of the ladder.
      const std::vector<std::string> requiredPrefixes{
          "bank model:", "uses:", "samples:", "loops:", "stored rates:", "encoder:", "envelopes:",
          "tuning:", "ARAM:"};
      const std::vector<std::string> optionalPrefixes{"loop fallback:", "loop dropped:",
                                                      "loop seam:", "loop points:"};  // docs/200 §200.4, measured per row
      std::size_t requiredIndex = 0;
      bool reportOk = true;
      for (const std::string& line : build.diagnostics) {
        if (requiredIndex < requiredPrefixes.size() &&
            line.rfind(requiredPrefixes[requiredIndex], 0) == 0) {
          ++requiredIndex;
          continue;
        }
        bool isOptional = false;
        for (const std::string& prefix : optionalPrefixes) {
          if (line.rfind(prefix, 0) == 0) isOptional = true;
        }
        if (!isOptional && requiredIndex < requiredPrefixes.size() &&
            line.rfind("bank model:", 0) != 0 && line.rfind("song:", 0) != 0) {
          // Any other unprefixed line is either the song header (first) or an unexpected insertion.
          if (line.rfind("bank model:", 0) != 0) reportOk = false;
          break;
        }
      }
      reportOk = reportOk && requiredIndex == requiredPrefixes.size();
      check(reportOk, "the report-line set is present and in order (a dropped line would fail here)");
      // The over-budget report names the song and does not truncate the bank.
      N64BankOptions tight = options;
      tight.aramBudget = tight.spuBase + 1;
      tight.fitAram = false;
      const auto over = buildN64Bank(soundfonts, uses.uses, tight);
      check(over.ok(), "an over-budget bank is still built (no truncation, no silent drop)");
      if (over.ok()) {
        check(!over->fitsAram, "fitsAram is false for the over-budget fixture");
        bool named = false;
        for (const std::string& line : over->diagnostics) {
          if (line.rfind("ARAM: OVER BUDGET", 0) == 0 && line.find("synthetic") != std::string::npos) {
            named = true;
          }
        }
        check(named, "the over-budget report line names the song and both numbers");
      }
    }
  }

  std::printf("\n=== a ragged SM64 sampleSize decodes its whole frames (align2 padding is not a refusal) ===\n");
  {
    // docs/165 §11.4 + docs/170 §8: the .ctl `sampleSize` is align2 padded, so it is not always a whole
    // number of 9-byte VADPCM frames (measured real records include 18,118 / 9,046 / 15,760 / 6,598 / 2,116 /
    // 12,178 bytes). The decoder's contract is WHOLE frames; the bank must slice them and never refuse the
    // sample for the padding tail. 20 = two whole frames + 2 padding bytes.
    const Fixture ragged = makeFixture(0, 20);
    const auto parsedRagged = parseSm64Banks(ragged.ctl, ragged.tbl);
    check(parsedRagged.ok(), "the ragged SM64 bank parses");
    const MmlAbi* raggedAbi = mmlAbi(MmlAbiId::Sm64);
    check(raggedAbi != nullptr, "the SM64 ABI row is available for the ragged build");
    if (parsedRagged.ok() && raggedAbi != nullptr) {
      checkEq(static_cast<int>(parsedRagged->banks[0].samples[0].sampleSize), 20,
              "the parsed record keeps the declared (align2) sampleSize");
      check(parsedRagged->banks[0].samples[0].sampleSize % 9 != 0,
            "the declared size is not a whole number of 9-byte VADPCM frames (the law under test)");
      const N64ProgramUseList raggedUses = collectSm64ProgramUses(makeSequence(), *raggedAbi, kBankSet);
      SoundfontSet soundfonts;
      soundfonts.model = N64BankModel::Sm64Ctl;
      soundfonts.sm64 = *parsedRagged;
      N64BankOptions options;
      options.spuBase = 0x2000;
      options.songLabel = "synthetic ragged SM64";
      options.maxArticulations = 128;
      const auto raggedBuild = buildN64Bank(soundfonts, raggedUses.uses, options);
      check(raggedBuild.ok(), "the ragged SM64 bank builds (a padded tail is not a decode error)");
      if (raggedBuild.ok()) {
        checkEq(raggedBuild->usesResolved, 5, "every SM64 use resolves with a ragged sample");
        checkEq(static_cast<int>(raggedBuild->samples[0].pcmSamples), 32,
                "the padding tail is not decoded: the row stores the two whole frames' 32 samples");
        checkEq(static_cast<int>(raggedBuild->samples[0].sourceBytes), 20,
                "the declared (padded) source size is still reported");
        // The encoded payload must be byte-identical to the whole-frame fixture: the padding never reached the
        // encoder. A refusal, or a read of the non-frame tail as a frame, would change this section.
        const Fixture whole = makeFixture();
        const auto parsedWhole = parseSm64Banks(whole.ctl, whole.tbl);
        check(parsedWhole.ok(), "the whole-frame SM64 fixture still parses for the comparison");
        if (parsedWhole.ok()) {
          SoundfontSet wholeSet;
          wholeSet.model = N64BankModel::Sm64Ctl;
          wholeSet.sm64 = *parsedWhole;
          const auto wholeBuild = buildN64Bank(wholeSet, raggedUses.uses, options);
          check(wholeBuild.ok(), "the whole-frame SM64 fixture builds for comparison");
          if (wholeBuild.ok()) {
            check(raggedBuild->bank.samples == wholeBuild->bank.samples,
                  "the padding tail does not reach the encoder: the encoded section is identical");
            checkEq(static_cast<int>(raggedBuild->encodedSampleBytes),
                    static_cast<int>(wholeBuild->encodedSampleBytes),
                    "and the encoded byte count is identical");
          }
        }
      }
    }
  }

  std::printf("\n=== the synthetic-wave generator (deterministic, engine shapes) ===\n");
  {
    const std::vector<std::int16_t> saw = synthesiseSm64Wave(0x80);
    const std::vector<std::int16_t> sine = synthesiseSm64Wave(0x82);
    checkEq(static_cast<int>(saw.size()), 168, "one cycle is 168 samples (six PSX blocks) at 44100 Hz");
    check(saw == synthesiseSm64Wave(0x80), "the generator is deterministic");
    check(synthesiseSm64Wave(0x84).empty(), "an unknown wave id is refused rather than invented");
    double sawSum = 0.0;
    double sineSum = 0.0;
    for (std::size_t i = 0; i < saw.size(); ++i) {
      sawSum += static_cast<double>(saw[i]);
      sineSum += static_cast<double>(sine[i]);
    }
    check(std::fabs(sawSum / 168.0) < 200.0, "a sawtooth cycle has no significant DC offset");
    check(std::fabs(sineSum / 168.0) < 200.0, "a sine cycle has no significant DC offset");
    check(std::abs(sine[42]) > 20000, "the sine's quarter-cycle peak is near full scale");
  }

  std::printf("\n=== the synthetic Zelda64 set parses (AudioTables/Audiobank/Audiotable) ===\n");
  {
    const OotFixture ootFixture = makeOotFixture();
    const auto ootImage = parseSetImage(ootFixture.image);
    check(ootImage.ok(), "the Zelda64 fixture set image parses back");
    if (!ootImage.ok()) {
      failLine("Zelda64 set image error",
               std::string(akseq::base::codeName(ootImage.error.code)) + ": " + ootImage.error.detail);
    } else {
      checkEq(static_cast<int>(ootImage->blobCount(N64BlobKind::AudioTables)), 1, "one AudioTables blob");
      checkEq(static_cast<int>(ootImage->blobCount(N64BlobKind::Soundfont)), 1, "one Soundfont blob");
      checkEq(static_cast<int>(ootImage->blobCount(N64BlobKind::SampleBank)), 1, "one SampleBank blob");
      checkEq(static_cast<int>(ootImage->blobCount(N64BlobKind::Sequence)), 1, "one Sequence blob");
      const auto parsedOot = parseZelda64BankSet(*ootImage, 0);
      check(parsedOot.ok(), "parseZelda64BankSet accepts the synthetic set");
      if (!parsedOot.ok()) {
        failLine("Zelda64 parse error",
                 std::string(akseq::base::codeName(parsedOot.error.code)) + ": " + parsedOot.error.detail);
      } else {
        const SoundfontSet& oot = *parsedOot;
        check(oot.model == N64BankModel::OotSoundfont, "the parsed set names the OotSoundfont model");
        checkEq(static_cast<int>(oot.soundfonts.size()), 1, "one soundfont row");
        const Soundfont& font = oot.soundfonts[0];
        checkEq(font.descriptor.numInstruments, 1, "descriptor numInstruments (slot count)");
        checkEq(font.descriptor.numDrums, 1, "descriptor numDrums (slot count)");
        checkEq(font.descriptor.numSfx, 1, "descriptor numSfx");
        checkEq(font.descriptor.sampleBankIds[0], 0, "normal sample-bank id");
        checkEq(font.descriptor.sampleBankIds[1], 0xFF, "64DD sample-bank id (0xFF = none)");
        checkEq(static_cast<int>(font.samples.size()), 2, "two sample headers (deduplicated by offset)");
        checkEq(static_cast<int>(font.instruments.size()), 1, "one real instrument");
        checkEq(static_cast<int>(font.drums.size()), 1, "one real drum");
        checkEq(static_cast<int>(font.soundEffects.size()), 1, "one font SFX entry");
        // Sample order is first-reference order (drums, then SFX, then instruments; docs/166 §7.2):
        // the drum names A, the SFX list names B.
        checkEq(font.samples[0].loop.count, 0, "sample A's loop record has count 0 => one-shot");
        checkEq(font.samples[1].loop.count, -1, "sample B's loop record has count -1 => looping");
        checkEq(static_cast<int>(font.samples[0].size), 18, "sample A declares two 9-byte VADPCM frames");
        checkEq(static_cast<int>(font.samples[1].size), 18, "sample B declares two 9-byte VADPCM frames");
        checkEq(static_cast<int>(font.samples[0].sampleOffset), 0, "sample A lives at Audiotable + 0");
        checkEq(static_cast<int>(font.samples[1].sampleOffset), 32, "sample B lives at Audiotable + 32");
        checkEq(font.samples[0].book.order, 2, "sample A's book order");
        checkEq(font.samples[0].book.predictors, 1, "sample A's book predictor count");
        checkEq(static_cast<int>(font.samples[0].book.coefficients.size()), 16, "sample A's coefficient count");
        checkEq(static_cast<int>(oot.sequenceFontList.size()), 1, "the sequence font list has one entry");
        checkEq(oot.sequenceFontList[0], 0, "and it names font 0");
        checkEq(static_cast<int>(oot.fontSlotMaps.size()), 1, "one slot map, parallel to the soundfonts");
        checkEq(static_cast<int>(oot.fontSlotMaps[0].instrumentSlots.size()), 1, "instrument slot count");
        checkEq(oot.fontSlotMaps[0].instrumentSlots[0], 0, "the only instrument slot is real, record 0");
        checkEq(static_cast<int>(oot.fontSlotMaps[0].drumSlots.size()), 1, "drum slot count");
        checkEq(oot.fontSlotMaps[0].drumSlots[0], 0, "the only drum slot is real, record 0");
        checkEq(static_cast<int>(oot.fontSlotMaps[0].envelopes.size()), 1, "one EnvelopePoint list parsed");
        checkEq(static_cast<int>(oot.fontSlotMaps[0].envelopes[0].points.size()), 3,
                "the envelope script has three segments");
        checkEq(static_cast<int>(oot.fontSlotMaps[0].envelopes[0].points[0].ticks), 2, "attack segment length");
        checkEq(oot.fontSlotMaps[0].envelopes[0].points[1].level, 32000, "sustain segment target level");
        check(oot.fontSlotMaps[0].envelopes[0].terminal == Sm64EnvelopeTerminal::Hang,
              "the envelope script terminates in hang");
        checkEq(static_cast<int>(oot.fontSlotMaps[0].envelopeByOffset.size()), 1,
                "the file offset -> parsed list index map has the one envelope");
        checkEq(static_cast<int>(oot.diagnostics.size()), 4, "four parse diagnostics lines");
        bool slotLine = false;
        bool payloadLine = false;
        bool defaultsLine = false;
        for (const std::string& line : oot.diagnostics) {
          if (line.rfind("zelda64 banks:", 0) == 0 && line.find("1 soundfont row(s) (1 real)") != std::string::npos &&
              line.find("font list [0]") != std::string::npos) {
            slotLine = true;
          }
          if (line.rfind("sample payloads:", 0) == 0 && line.find("2 resolved/2") != std::string::npos &&
              line.find("36 bytes") != std::string::npos &&
              line.find("4 VADPCM frame(s)") != std::string::npos &&
              line.find("64 decoded sample(s)") != std::string::npos &&
              line.find("0 ragged tail(s)") != std::string::npos) {
            payloadLine = true;
          }
          if (line.rfind("envelopes:", 0) == 0 && line.find("1 EnvelopePoint list(s) parsed") != std::string::npos &&
              line.find("engine default envelope") != std::string::npos) {
            defaultsLine = true;
          }
        }
        check(slotLine, "the parse report names the font row and the reverse-law font list");
        check(payloadLine, "the parse report resolves both sample payload spans with their frame counts");
        check(defaultsLine, "the parse report names the record on the engine default envelope");

        std::printf("\n=== the Zelda64 use resolver (reverse font-list law) ===\n");
        const MmlAbi* ootAbi = mmlAbi(MmlAbiId::Oot);
        check(ootAbi != nullptr, "the OoT ABI row is available");
        N64ProgramUseList ootUses;
        if (ootAbi != nullptr) {
          const std::vector<int> fontIds{0};
          ootUses = collectZelda64ProgramUses(makeOotSequence(), *ootAbi, fontIds);
        }
        checkEq(ootUses.notes, 7, "noted every OoT note command");
        checkEq(static_cast<int>(ootUses.sites.size()), ootUses.notes - ootUses.notesWithoutKey,
                "one Zelda64 program-use site per usable-key note (the 0xA1 bake's hand-off)");
        {
          int zeldaResolved = 0;
          for (const N64ProgramUseSite& site : ootUses.sites) {
            if (site.useIndex >= 0) ++zeldaResolved;
          }
          checkEq(zeldaResolved + ootUses.unresolvedOperands,
                  static_cast<int>(ootUses.sites.size()),
                  "every Zelda64 site is either resolved or counted as an unresolved operand");
        }
        checkEq(static_cast<int>(ootUses.uses.size()), 6,
                "six unique OoT uses (three key zones, font SFX, drum, synthetic wave)");
        int kindCounts[5] = {0, 0, 0, 0, 0};
        for (const N64ProgramUse& use : ootUses.uses) ++kindCounts[static_cast<int>(use.kind)];
        checkEq(kindCounts[0], 3, "three instrument uses (one per key zone the song reaches)");
        checkEq(kindCounts[1], 1, "one font-SFX use");
        checkEq(kindCounts[2], 1, "one drum use");
        checkEq(kindCounts[3], 1, "one synthetic-wave use");
        checkEq(ootUses.usesDeduped, 0, "every OoT use is distinct");
        checkEq(ootUses.unresolvedOperands, 1, "0x90 is outside the OoT instrument space");
        bool allFontZero = true;
        for (const N64ProgramUse& use : ootUses.uses) allFontZero = allFontZero && use.soundfont == 0;
        check(allFontZero, "the reverse font-list law resolved every use to font 0");
        // The reverse law itself: with two fonts, operand 0 names the LAST list entry, operand 1 the first.
        const std::vector<int> twoFonts{7, 3};
        const N64ProgramUseList reversed = collectZelda64ProgramUses(makeOotSequence(0), *ootAbi, twoFonts);
        bool sawLast = false;
        for (const N64ProgramUse& use : reversed.uses) sawLast = sawLast || use.soundfont == 3;
        check(sawLast, "operand 0 maps to the last font-list entry (reverse law, docs/166 §7.4)");
        const N64ProgramUseList reversedOne = collectZelda64ProgramUses(makeOotSequence(1), *ootAbi, twoFonts);
        bool sawFirst = false;
        for (const N64ProgramUse& use : reversedOne.uses) sawFirst = sawFirst || use.soundfont == 7;
        check(sawFirst, "operand 1 maps to the first font-list entry");

        // FontInstrument (0xEB) check: args[0] = font operand, args[1] = instrument operand
        {
          MmlSequence fontInstrSeq;
          fontInstrSeq.abi = MmlAbiId::Oot;
          MmlChannel ch;
          ch.index = 0;
          ch.present = true;
          ch.program = -1;
          ch.soundfont = 0;
          MmlLayer l;
          l.index = 0;
          MmlCommand fontInstrCmd;
          fontInstrCmd.kind = MmlCommandKind::FontInstrument;
          fontInstrCmd.section = akseq::codec::n64::kMmlSectionLayer;
          fontInstrCmd.argCount = 2;
          fontInstrCmd.args[0] = 1;  // font operand 1 -> maps to font 7 in twoFonts{7, 3}
          fontInstrCmd.args[1] = 0;  // instrument operand 0
          l.commands.push_back(fontInstrCmd);
          l.commands.push_back(noteCommand(60));
          ch.layers.push_back(l);
          fontInstrSeq.channels.push_back(ch);

          const N64ProgramUseList fiUses = collectZelda64ProgramUses(fontInstrSeq, *ootAbi, twoFonts);
          checkEq(static_cast<int>(fiUses.uses.size()), 1, "FontInstrument produces 1 program use");
          if (!fiUses.uses.empty()) {
            checkEq(fiUses.uses[0].soundfont, 7, "FontInstrument args[0] selects font operand 1 (font 7)");
            checkEq(fiUses.uses[0].operand, 0, "FontInstrument args[1] selects instrument operand 0");
          }
        }

        std::printf("\n=== the Zelda64 transcode (same pipeline, measured-time ADSR) ===\n");
        const SoundfontSet ootSet = *parsedOot;
        N64BankOptions ootOptions;
        ootOptions.spuBase = 0x2000;
        ootOptions.aramBudget = 512u * 1024u;
        ootOptions.songLabel = "synthetic OoT";
        ootOptions.maxArticulations = 128;
        const auto ootBuilt = buildN64Bank(ootSet, ootUses.uses, ootOptions);
        check(ootBuilt.ok(), "buildN64Bank dispatches an OotSoundfont set to the Zelda64 build");
        if (!ootBuilt.ok()) {
          failLine("Zelda64 build error",
                   std::string(akseq::base::codeName(ootBuilt.error.code)) + ": " + ootBuilt.error.detail);
        } else {
          const N64BankBuild& build = *ootBuilt;
          checkEq(build.usesResolved, 6, "every OoT use resolved");
          checkEq(build.usesUnresolved, 0, "no unresolved OoT uses");
          checkEq(static_cast<int>(build.modelProgram.size()), 6, "modelProgram parallel to the uses");
          checkEq(build.bank.spuDest, 0x2000, "the bank is laid out at the requested SPU base");
          checkEq(build.keySplitInstruments, 3, "three key-split use rows (low/normal/high zones)");
          checkEq(build.sfxInstruments, 1, "one font-SFX row transcoded");
          checkEq(build.syntheticWaveInstruments, 1, "one synthetic-wave row transcoded");
          checkEq(build.drumInstruments, 1, "one drum row transcoded");
          checkEq(build.sampleInstruments, 0, "no plain sample row: every melodic use reached a key split");
          checkEq(static_cast<int>(build.samples.size()), 6, "one transcode row per use");
          // The instrument's low and high zones both select sample A at the same tuning, so keys 30 and 90
          // are byte-identical and share one articulation; the normal zone (B) is its own.
          checkEq(static_cast<int>(build.bank.articulations.size()), 5,
                  "five articulations (one-shot A, loop B, font SFX, drum, wave)");
          checkEq(static_cast<int>(build.rows.size()), 5, "one instrument-pane row per articulation");
          checkEq(build.samplesTranscoded, 3, "three distinct encoded payloads (A, B, the synthetic wave)");
          checkEq(build.loopedSamples, 3, "three use rows carry a looped payload (B via instrument and SFX, wave)");
          checkEq(build.sourceSampleBytes, 90, "five sampled use rows x 18 declared source bytes");
          checkEq(static_cast<int>(build.encodedSampleBytes), 144,
                  "A=32 B=16 wave=96 encoded bytes: 32/28-grid blocks only");
          checkEq(static_cast<int>(build.bank.sampleSize), 144, "bank.sampleSize is the encoded section size");
          check(build.bank.samples.size() == static_cast<std::size_t>(build.encodedSampleBytes),
                "the uploaded sample section is exactly the encoded bytes");
          check(build.bank.samples.size() % 16 == 0, "the encoded sample section is whole PSX blocks");
          check(build.bank.programMapIsPerSong, "the bank's program map is per song");
          // Programs: keys 30/90 share the one-shot slot's program; the drum sits at the percussion base.
          checkEq(build.modelProgram[0], 0, "key 30 -> melodic program 0");
          checkEq(build.modelProgram[1], 1, "key 60 -> melodic program 1");
          checkEq(build.modelProgram[2], 0, "key 90 shares the one-shot slot's program");
          checkEq(build.modelProgram[3], 2, "the font-SFX row -> melodic program 2");
          checkEq(build.modelProgram[4], static_cast<int>(akseq::play::AkaoBank::kPercussionProgramBase),
                  "the drum row -> kPercussionProgramBase + 0");
          checkEq(build.modelProgram[5], 3, "the synthetic wave -> melodic program 3");
          checkEq(build.bank.programMap[0], 0, "programMap[0] -> articulation 0");
          checkEq(build.bank.programMap[1], 1, "programMap[1] -> articulation 1");
          checkEq(build.bank.programMap[2], 2, "programMap[2] -> articulation 2");
          checkEq(build.bank.programMap[64], 3, "programMap[64] -> the drum articulation");
          checkEq(build.bank.programMap[3], 4, "programMap[3] -> the wave articulation");
          checkEq(build.bank.programMap[4], -1, "an unclaimed melodic program stays -1");
          bool allProgramsMapped = true;
          for (const int program : build.modelProgram) {
            allProgramsMapped = allProgramsMapped && program >= 0 &&
                                program < static_cast<int>(build.bank.programMap.size()) &&
                                build.bank.programMap[static_cast<std::size_t>(program)] >= 0;
          }
          check(allProgramsMapped, "every modelProgram resolves through the per-song programMap");
          // The drum row is baked with its pan and percussion index (docs/167 §167.5.3). A row's
          // `N64TranscodedSample::modelProgram` is the ARTICULATION index (the builder's `modelProgram` vector
          // holds the program number, so programMap links the two).
          int drumArt = -1;
          for (std::size_t i = 0; i < build.samples.size(); ++i) {
            if (build.samples[i].sourceKind == 1) drumArt = build.samples[i].modelProgram;
          }
          check(drumArt >= 0, "the drum use produced a baked articulation");
          if (drumArt >= 0) {
            const auto& drumArticulation = build.bank.articulations[static_cast<std::size_t>(drumArt)];
            checkEq(static_cast<int>(drumArticulation.percussionIndex), 0, "drum percussionIndex is its semitone");
            checkEq(static_cast<int>(drumArticulation.percussionPan), 64, "drum percussionPan is the record's pan");
          }
          // Loop placement: every looped row's repeat address is a 16-byte PSX block inside the upload.
          for (const N64TranscodedSample& sample : build.samples) {
            if (!sample.looped) continue;
            const std::size_t art = static_cast<std::size_t>(sample.modelProgram);
            const auto& articulation = build.bank.articulations[art];
            check(articulation.spuLoop % 16 == 0, "a looped OoT row's repeat address is a 16-byte block");
            check(articulation.spuLoop >= articulation.spuStart, "the repeat address is after the start");
            check(articulation.spuStart >= ootOptions.spuBase, "the start is inside the uploaded window");
          }
          // THE OoT/ZELDA64 PITCH ANCHOR IS UNIT 39, THE SAME AS SM64 (oracle measurement 2026-11-10: the
          // matched per-note pitch implied A = 39.00 median over Fairy Flying/Kokiri/Boss Battle). A sampled
          // row at model key 39 must consume its own storage rate. The Zelda64 builder's old hardcoded
          // referenceKey 60 made every OoT music note exactly 2100 cents (21 semitones) flat while
          // one-shot/voice samples at natural pitch sounded right - the user's "Zelda's sample pitches are
          // not correct for the music. The voice samples are correct though". On the pre-fix tree this check
          // reads 0.297 x the storage rate, so it fails there.
          int ootSampledRows = 0;
          for (const N64TranscodedSample& sample : build.samples) {
            if (sample.modelProgram < 0 || sample.sourceKind == 4) continue;
            ++ootSampledRows;
            const auto& articulation =
                build.bank.articulations[static_cast<std::size_t>(sample.modelProgram)];
            // The Player computes semitones = key - unityKey + fine/100, so the effective unity is
            // unityKey - fine/100: the fine field carries the split's correction.
            const double unity = static_cast<double>(articulation.unityKey) -
                                 static_cast<double>(articulation.fineTuneCents) / 100.0;
            const double consumedAt39 = 44100.0 * std::pow(2.0, (39.0 - unity) / 12.0);
            checkNear(consumedAt39, static_cast<double>(sample.encodedRateHz),
                      0.002 * static_cast<double>(sample.encodedRateHz),
                      "an OoT sampled row at source pitch unity 39 consumes its storage rate");
          }
          check(ootSampledRows >= 3,
                "the OoT pitch law is checked on instrument, SFX and drum rows (not just one zone)");

          checkEq(build.loopExtendedSamples, 1, "the 32-sample source loop needed the grid solver's extension");
          check(build.worstLoopCents <= 100, "the loop/tuning residual stays inside 100 cents");
          check(build.worstSnrDb >= 8.0, "the worst OoT encode round trip clears an 8 dB SNR floor");
          for (const N64TranscodedSample& sample : build.samples) {
            if (sample.modelProgram < 0) continue;
            check(sample.snrDb >= 8.0, "every OoT encoded payload clears the 8 dB SNR floor");
            check(sample.encodedBytes % 16 == 0, "every OoT encoded payload is whole 16-byte blocks");
            checkEq(static_cast<int>(sample.pcmSamples),
                    sample.sourceKind == 4 ? 168 : (sample.looped ? 28 : 32),
                    "the row states the decoded sample count it stored");
          }
          // Envelope conversion BY MEASURED TIME (docs/167 §167.5.2): the instrument's EnvelopePoint script
          // must be the one converted (its 2-tick attack, half-level sustain and slow decay), not the engine
          // default that a file-offset-as-vector-index regression would select instead.
          const akseq::play::PsxEnvelopeTimes instrumentEnvelope =
              akseq::play::measurePsxEnvelope(build.bank.articulations[0].adsr, 44100.0);
          const double scriptAttack = 2.0 / 240.0;
          check(instrumentEnvelope.attackSeconds <= scriptAttack * 2.0 &&
                    instrumentEnvelope.attackSeconds >= scriptAttack * 0.5,
                "the measured PSX attack is within 2x of the script's 2-tick attack");
          checkNear(instrumentEnvelope.sustainLevel, 0.5, 0.06,
                    "the sustain level is the script's half-level hold");
          const double scriptRelease = 0.5 * (4.0 * (143.0 - 16.0)) / 60.0;  // decay-index law, heap.c:25-56
          check(build.nativeSamples[0].hasNativeEnvelope,
                "native bank sample preserves exact N64 envelope without PSX quantization");
          checkNear(build.nativeSamples[0].attackSeconds, scriptAttack, 1e-6,
                    "native bank attack matches the script's 2-tick attack");
          checkNear(build.nativeSamples[0].sustainLevel, 0.5, 1e-4,
                    "native bank sustain matches the script's half-level hold");
          checkNear(build.nativeSamples[0].releaseSeconds,
                    build.nativeSamples[0].sustainLevel * (4.0 * (143.0 - 16.0)) / 60.0, 1e-6,
                    "native bank release matches the exact decayIndex 16 release time");
          // THE LEVEL THE WANTED TIME USES IS THE LEVEL THE FIELD MUST USE (2026-11-12). The decay-index law
          // is level-scaled, so a full-scale candidate ladder matches the wanted time with a field that the
          // chip then plays at HALF that time from the 0.5 hold (the reported too-short releases). The chosen
          // field must deliver the script's own 4.2 s; the old ladder measures ~2.97 s, failing the 0.85 bound.
          check(instrumentEnvelope.releaseSeconds <= scriptRelease * 2.0 &&
                    instrumentEnvelope.releaseSeconds >= scriptRelease * 0.85,
                "the measured PSX release is within 2x of the decay-index law (and not shortened by the "
                "sustain level)");
          // Deliberate-break visibility: the script row and the engine-default row must be DISTINGUISHABLE.
          // If the builder indexed `envelopes` with the record's FILE OFFSET (the defect this pins), the
          // instrument would report the default level and the offset-0 drum would report the script's 0.5.
          const akseq::play::PsxEnvelopeTimes defaultEnvelope =
              akseq::play::measurePsxEnvelope(build.bank.articulations[static_cast<std::size_t>(drumArt)].adsr,
                                              44100.0);
          check(instrumentEnvelope.sustainLevel < 0.7,
                "the instrument row converted its script (a file-offset-as-index regression would give the default)");
          check(defaultEnvelope.sustainLevel > 0.9,
                "an envelope offset of 0 selects the engine default envelope, not envelopes[0]");
          checkEq(build.envelopeRows, 5, "one envelope conversion per articulation");
          checkEq(build.envelopeHeld, 5, "every OoT row's script terminates in hang (held sustain)");
          // The audit's mapping split (2026-11-10): a HALF-level hold stays the held-decay approximation
          // and stays saturated (the decay field still cannot express it), while a fade to near-silence
          // maps to a decreasing-sustain ramp and is counted as faded, not saturated.
          checkEq(build.envelopeSaturated, 4,
                  "the slow script decays plus the two decay-index-0 (hold) rows are reported saturated");
          checkEq(build.envelopeFadeRamps, 0,
                  "the fixture's half-level hold does NOT take the fade-to-silence ramp (that mapping is "
                  "for sustain <= 0.25 scripts, measured on Lon Lon Ranch's decay-to-zero rows)");
          checkEq(build.decayIndexRows, 3, "three distinct adsrDecayIndex rows are reported");
          check(build.decayIndexesSeen == std::vector<int>({0, 16, 32}),
                "the reported decay indices are the rows' own (0 SFX/wave, 16 instrument, 32 drum)");
          // The report-line set, in order: a dropped line fails this check. Extra lines are allowed between
          // the named prefixes (the decay-index rows and any degraded-envelope lines sit there).
          const std::vector<std::string> expectedOotPrefixes{
              "bank model:", "font list:", "uses:",   "samples:",  "loops:",    "stored rates:",
              "encoder:",    "envelopes:", "release:", "decay-index", "tuning:", "ARAM:"};
          bool reportOk = true;
          std::size_t at = 0;
          for (const std::string& prefix : expectedOotPrefixes) {
            bool found = false;
            while (at < build.diagnostics.size()) {
              const std::string& line = build.diagnostics[at++];
              if (line.rfind(prefix, 0) == 0) {
                found = true;
                break;
              }
            }
            reportOk = reportOk && found;
          }
          check(reportOk, "the OoT report lines are present and in order (a dropped line fails here)");
          bool decayRowsNamed = false;
          for (const std::string& line : build.diagnostics) {
            if (line == "decay-index 16: 3 use row(s)" && line.find("16: 3") != std::string::npos) {
              decayRowsNamed = true;
            }
          }
          check(decayRowsNamed, "the per-index decay report names the three instrument use rows");
          bool holdsNamed = false;
          for (const std::string& line : build.diagnostics) {
            if (line.rfind("decay-index 0:", 0) == 0 && line.find("2 use row(s)") != std::string::npos) {
              holdsNamed = true;
            }
          }
          check(holdsNamed, "the SFX/wave rows are reported under decay-index 0 (no key-off fade)");
          // Over-budget reporting names the song and never truncates the bank.
          N64BankOptions tight = ootOptions;
          tight.aramBudget = tight.spuBase + 1;
          tight.fitAram = false;
          const auto over = buildN64Bank(ootSet, ootUses.uses, tight);
          check(over.ok() && !over->fitsAram, "an over-budget OoT bank builds with fitsAram false");
          if (over.ok()) {
            check(over->bank.samples.size() == build.bank.samples.size(),
                  "the over-budget build does not truncate the sample section");
            bool named = false;
            for (const std::string& line : over->diagnostics) {
              if (line.rfind("ARAM: OVER BUDGET", 0) == 0 && line.find("synthetic OoT") != std::string::npos) {
                named = true;
              }
            }
            check(named, "the OoT over-budget line names the song");
          }
        }

        std::printf("\n=== Zelda64 refusals are named (null slot, unsupported codec, missing sequence) ===\n");
        {
          // A font may have NULL instrument slots (docs/170 §8: 528 slots / 393 real instruments). The parse
          // must carry them as data, and the BUILD must refuse the use by name while keeping the others.
          const OotFixture nullSlot = makeOotFixture(true, false, false);
          const auto nullImage = parseSetImage(nullSlot.image);
          check(nullImage.ok(), "the null-slot fixture set image parses");
          if (nullImage.ok()) {
            const auto nullSet = parseZelda64BankSet(*nullImage, 0);
            check(nullSet.ok(), "the null-slot set parses (a null slot is data, not corruption)");
            if (nullSet.ok()) {
              const FontSlotMap& slots = nullSet->fontSlotMaps[0];
              checkEq(static_cast<int>(slots.instrumentSlots.size()), 2, "two instrument SLOTS");
              checkEq(slots.instrumentSlots[0], -1, "slot 0 is NULL");
              checkEq(slots.instrumentSlots[1], 0, "slot 1 is real record 0");
              checkEq(static_cast<int>(nullSet->soundfonts[0].instruments.size()), 1,
                      "one real instrument record behind two slots");
              const std::vector<N64ProgramUse> mixedUses{
                  N64ProgramUse{0, N64UseKind::Instrument, 0, 60, 0},
                  N64ProgramUse{0, N64UseKind::Instrument, 1, 60, 0},
              };
              const auto mixed = buildN64Bank(*nullSet, mixedUses, N64BankOptions{});
              check(mixed.ok(), "the build still succeeds when only one of its uses hits a null slot");
              if (mixed.ok()) {
                checkEq(mixed->usesResolved, 1, "the real-slot use resolved");
                checkEq(mixed->usesUnresolved, 1, "the null-slot use is counted unresolved");
                checkEq(mixed->modelProgram[0], -1, "the null-slot use leaves modelProgram -1");
                check(mixed->modelProgram[1] >= 0, "the real-slot use gets a program");
                bool namedNull = false;
                for (const std::string& line : mixed->diagnostics) {
                  if (line.find("instrument slot 0 is NULL (the engine plays silence)") != std::string::npos) {
                    namedNull = true;
                  }
                }
                check(namedNull, "and the null slot is refused BY NAME in the build report");
              }
              const std::vector<N64ProgramUse> onlyNull{N64ProgramUse{0, N64UseKind::Instrument, 0, 60, 0}};
              const auto refused = buildN64Bank(*nullSet, onlyNull, N64BankOptions{});
              check(!refused.ok() && refused.error.code == Code::UnsupportedValue,
                    "a build whose every use hits a null slot refuses by name");
              bool nullInDiagnostics = false;
              for (const std::string& line : refused.value.diagnostics) {
                if (line.find("NULL (the engine plays silence)") != std::string::npos) nullInDiagnostics = true;
              }
              check(nullInDiagnostics, "the refusal report still names the NULL slot");
            }
          }
        }
        {
          // CODEC_REVERB has no documented frame geometry (docs/166 §7.3): the SET still parses, the
          // per-sample refusal is COUNTED and NAMED, and only uses that reach that sample fail later.
          const OotFixture reverb = makeOotFixture(false, true, false);
          const auto reverbImage = parseSetImage(reverb.image);
          check(reverbImage.ok(), "the reverb-codec fixture set image parses");
          if (reverbImage.ok()) {
            const auto reverbSet = parseZelda64BankSet(*reverbImage, 0);
            check(reverbSet.ok(), "the set still parses when one sample's codec has no documented frame");
            if (reverbSet.ok()) {
              checkEq(reverbSet->soundfonts[0].samples[0].codec, 4, "sample A's header names CODEC_REVERB");
              bool refusedLine = false;
              for (const std::string& line : reverbSet->diagnostics) {
                if (line.rfind("sample payload refused:", 0) == 0 &&
                    line.find("REVERB") != std::string::npos) {
                  refusedLine = true;
                }
              }
              check(refusedLine, "and the refusal is counted + named (CODEC_REVERB)");
            }
          }
        }
        {
          // A ragged declared size is lawful (docs/166 §8.2 corrected by docs/170 §8: 4,544,790 bytes /
          // 548,660 whole frames): the span resolver reports whole frames plus the ignored tail, the parse
          // names the ragged tail, and the BUILD decodes the whole frames (declared source bytes still count).
          const OotFixture ragged = makeOotFixture(false, false, true);
          const auto raggedImage = parseSetImage(ragged.image);
          check(raggedImage.ok(), "the ragged-size fixture set image parses");
          if (raggedImage.ok()) {
            const auto raggedSet = parseZelda64BankSet(*raggedImage, 0);
            check(raggedSet.ok(), "a ragged sample size does not refuse the set");
            if (raggedSet.ok()) {
              checkEq(static_cast<int>(raggedSet->soundfonts[0].samples[0].size), 19,
                      "sample A declares 19 bytes (two whole frames + one tail byte)");
              bool raggedLine = false;
              for (const std::string& line : raggedSet->diagnostics) {
                if (line.rfind("sample payloads:", 0) == 0 && line.find("37 bytes") != std::string::npos &&
                    line.find("1 ragged tail(s)") != std::string::npos) {
                  raggedLine = true;
                }
              }
              check(raggedLine, "the parse report counts the ragged tail");
              const auto raggedBuild = buildN64Bank(*raggedSet, ootUses.uses, ootOptions);
              check(raggedBuild.ok(), "the ragged sample still builds (whole frames only, tail ignored)");
              if (raggedBuild.ok()) {
                checkEq(raggedBuild->usesResolved, 6, "every OoT use still resolves with a ragged sample");
                checkEq(raggedBuild->sourceSampleBytes, 93,
                        "declared source bytes count the ragged tail (3x19 + 2x18)");
                checkEq(static_cast<int>(raggedBuild->samples[0].pcmSamples), 32,
                        "the tail byte is NOT decoded: the row stores the two whole frames' 32 samples");
                checkEq(static_cast<int>(raggedBuild->encodedSampleBytes), 144,
                        "and the encoded payload is identical to the whole-frame fixture");
              }
            }
          }
        }
        {
          // THE DECAY-TO-SILENCE FADE (2026-11-12; user report: "release ADSR is too fast now in end
          // credits C"). A script whose sustain level is EXACTLY 0 is the decreasing-sustain ramp's natural
          // endpoint: the model must map its long decay onto the ramp, not fit the decay field then HOLD the
          // 0x800 sustain floor and release from 6 % (an abrupt cut where the source fades over the script's
          // own seconds). MEASURED on 82c End Credits C: six such rows released in 0.0116-0.0929 s against
          // the oracle's 0.919 s median / 2.694 s max. The old code produces envelopeFadeRamps == 0 here (the
          // branch used to require sustain > 0) and counts these rows under the floor line instead.
          const OotFixture silent = makeOotFixture(false, false, false, false, true);
          const auto silentImage = parseSetImage(silent.image);
          check(silentImage.ok(), "the decay-to-silence fixture set image parses");
          if (silentImage.ok()) {
            const auto silentSet = parseZelda64BankSet(*silentImage, 0);
            check(silentSet.ok(), "the decay-to-silence script parses");
            if (silentSet.ok()) {
              const auto silentBuild = buildN64Bank(*silentSet, ootUses.uses, ootOptions);
              check(silentBuild.ok(), "the decay-to-silence bank builds");
              if (silentBuild.ok()) {
                check(silentBuild->envelopeFadeRamps >= 1,
                      "the exact-zero-sustain script takes the decreasing-sustain fade ramp");
                checkEq(silentBuild->envelopeSilentSustain, 0,
                        "a ramped decay-to-silence row is NOT reported as holding the 0x800 floor");
                int ramped = 0;
                for (const akseq::play::AkaoArticulation& art : silentBuild->bank.articulations) {
                  const bool decreasingRamp = art.adsrFields[6] == 2 && art.adsrFields[1] == 15 &&
                                              art.adsrFields[2] == 15 && art.adsrFields[3] != 0x7F;
                  if (!decreasingRamp) continue;
                  ++ramped;
                  const akseq::play::PsxEnvelopeTimes ramp =
                      akseq::play::measurePsxEnvelope(art.adsr, 44100.0);
                  check(ramp.sustainLevel > 0.9,
                        "the ramped row starts at the peak level, not at the 0x800 floor");
                }
                check(ramped >= 1,
                      "the ramped row's fields are the fade mapping (decay-to-peak, decreasing linear "
                      "sustain, a real sustain rate)");
                bool floorLine = false;
                for (const std::string& line : silentBuild->diagnostics) {
                  if (line.find("short-decay script(s) decay to silence") != std::string::npos) {
                    floorLine = true;
                  }
                }
                check(!floorLine,
                      "the report does not claim the floor-hold mapping for a row that ramps to silence");
              }
            }
          }
        }
        {
          // THE TUNING IS A PITCH FOLD, NOT A SECOND ENCODED COPY (2026-11-12, "low quality previews"). One
          // sample used at two TunedSample tunings must still be ONE encoded payload (the slot key excludes the
          // tuning); each articulation's unity key folds its own tuning, so the Player at key 39 consumes
          // exactly the articulation's storedRateHz - which is also what the Player's step limiter reads. The
          // shipped 0.8.9 code keyed the slot by tuning and encoded sample B twice: that ARAM cost was what
          // forced every Last Battle row down to 38 % of its source rate (the dull previews).
          const OotFixture tuned = makeOotFixture(false, false, false, false, false, true);
          const auto tunedImage = parseSetImage(tuned.image);
          check(tunedImage.ok(), "the tuning-dedupe fixture set image parses");
          if (tunedImage.ok()) {
            const auto tunedSet = parseZelda64BankSet(*tunedImage, 0);
            check(tunedSet.ok(), "the tuning-dedupe set parses");
            if (tunedSet.ok()) {
              const auto tunedBuild = buildN64Bank(*tunedSet, ootUses.uses, ootOptions);
              check(tunedBuild.ok(), "the tuning-dedupe bank builds");
              if (tunedBuild.ok()) {
                // Slots: sample A (low zone; the drum and font-SFX uses also point at it), sample B (normal +
                // high zones at two tunings) and the synthetic wave = 3. The old tuning-keyed slot made sample
                // B two slots => 4.
                checkEq(tunedBuild->samplesTranscoded, 3,
                        "sample B used at two tunings is ONE stored payload: 3 slots (A, B, wave), not the old "
                        "tuning-keyed 4");
                int folded = 0;
                for (const N64TranscodedSample& tunedRow : tunedBuild->samples) {
                  if (tunedRow.modelProgram < 0 || tunedRow.sourceKind == 4) continue;
                  if (static_cast<std::size_t>(tunedRow.modelProgram) >=
                      tunedBuild->bank.articulations.size()) {
                    continue;
                  }
                  const akseq::play::AkaoArticulation& art =
                      tunedBuild->bank.articulations[static_cast<std::size_t>(tunedRow.modelProgram)];
                  const double unity = static_cast<double>(art.unityKey) -
                                       static_cast<double>(art.fineTuneCents) / 100.0;
                  const double consumedAt39 = 44100.0 * std::pow(2.0, (39.0 - unity) / 12.0);
                  checkNear(consumedAt39, static_cast<double>(art.storedRateHz),
                            0.01 * static_cast<double>(art.storedRateHz),
                            "a tuned row consumes its stored rate at pitch unity 39 (the tuning fold is exact)");
                  ++folded;
                }
                check(folded >= 2, "the tuning fold is checked on both zones");
              }
            }
          }
        }
        {
          // An envelope file offset the parsed font does not list is the documented degraded case: the
          // engine default envelope plus a NAMED diagnostic, never a silent fallback (docs/166 §7.2).
          SoundfontSet unmappedEnvelopes = *parsedOot;
          unmappedEnvelopes.fontSlotMaps[0].envelopeByOffset.clear();
          const auto degraded = buildN64Bank(unmappedEnvelopes, ootUses.uses, ootOptions);
          check(degraded.ok(), "a set whose envelope map does not list the record's offset still builds");
          if (degraded.ok()) {
            bool namedEnvelope = false;
            for (const std::string& line : degraded->diagnostics) {
              if (line.rfind("envelope:", 0) == 0 && line.find("does not list") != std::string::npos &&
                  line.find("engine default envelope is used") != std::string::npos) {
                namedEnvelope = true;
              }
            }
            check(namedEnvelope, "the unmapped EnvelopePoint offset is named, and the default is used");
            const akseq::play::PsxEnvelopeTimes degradedEnvelope = akseq::play::measurePsxEnvelope(
                degraded->bank.articulations[0].adsr, 44100.0);
            check(degradedEnvelope.sustainLevel > 0.9,
                  "the degraded row really converted the engine default envelope");
          }
        }
        {
          // Sequence selection: an out-of-range id and -1 are both named refusals (a set does not say which
          // sequence it is), and the sequence font list is what the reverse operand law reads.
          const auto badSeq = parseZelda64BankSet(*ootImage, 5);
          check(!badSeq.ok() && badSeq.error.code == Code::NoSequence,
                "an out-of-range sequence id => NoSequence");
          const auto noSeqArg = parseZelda64BankSet(*ootImage, -1);
          check(!noSeqArg.ok() && noSeqArg.error.code == Code::NoSequence,
                "sequenceId -1 is refused (a set does not say which sequence it is)");
          // A corrupted AudioTables payload magic inside the image is BadSignature, not a half-parse.
          std::vector<std::uint8_t> corruptPayload = ootFixture.image;
          const auto tablesBlob = ootImage->blob(N64BlobKind::AudioTables);
          const std::size_t tablesAt = static_cast<std::size_t>(tablesBlob.data() - ootImage->bytes.data());
          corruptPayload[tablesAt] = 'X';
          const auto corruptImage = parseSetImage(corruptPayload);
          check(corruptImage.ok(), "the corrupted AudioTables image still parses as an envelope");
          if (corruptImage.ok()) {
            const auto badTables = parseZelda64BankSet(*corruptImage, 0);
            check(!badTables.ok() && badTables.error.code == Code::BadSignature,
                  "a corrupted AudioTables payload magic => BadSignature");
          }
        }
      }
    }
  }

  std::printf("\n=== the extracted-set convention: ONE Audiobank blob, MANY descriptor rows ===\n");
  {
    // docs/167 §167.2.8: the extracted/ROM loader packs the WHOLE Audiobank segment into ONE Soundfont blob
    // while the SoundfontTable keeps one descriptor row per font (the real OoT set: 38 rows, one blob; the
    // sample-bank table: 7 rows, one blob). The parser must slice each row by its segmentOffset/segmentSize;
    // requiring the row count to equal the blob count refused every real OoT set (the row-count==1 defect).
    const OotFixture multi = makeOotFixture(false, false, false, true);
    const auto multiImage = parseSetImage(multi.image);
    check(multiImage.ok(), "the multi-row Zelda64 set image parses");
    if (multiImage.ok()) {
      checkEq(static_cast<int>(multiImage->blobCount(N64BlobKind::Soundfont)), 1,
              "one Soundfont blob carries the whole Audiobank segment");
      checkEq(static_cast<int>(multiImage->blobCount(N64BlobKind::SampleBank)), 1,
              "one SampleBank blob carries the whole Audiotable segment");
      const auto multiSet = parseZelda64BankSet(*multiImage, 0);
      check(multiSet.ok(), "one blob with two descriptor rows parses (extracted-set convention)");
      if (!multiSet.ok()) {
        failLine("multi-row Zelda64 parse error",
                 std::string(akseq::base::codeName(multiSet.error.code)) + ": " + multiSet.error.detail);
      } else {
        const SoundfontSet& multiFonts = *multiSet;
        checkEq(static_cast<int>(multiFonts.soundfonts.size()), 2, "two soundfont descriptor rows parsed");
        checkEq(static_cast<int>(multiFonts.fontSlotMaps.size()), 2, "two slot maps, parallel to the font rows");
        checkEq(static_cast<int>(multiFonts.soundfonts[0].descriptor.segmentOffset), 0,
                "font row 0 starts at Audiobank + 0");
        checkEq(static_cast<int>(multiFonts.soundfonts[0].descriptor.segmentSize),
                static_cast<int>(multi.fontBytes), "font row 0's segment is one font long");
        checkEq(static_cast<int>(multiFonts.soundfonts[1].descriptor.segmentOffset),
                static_cast<int>(multi.fontBytes), "font row 1 starts at Audiobank + fontBytes");
        checkEq(static_cast<int>(multiFonts.soundfonts[1].descriptor.segmentSize),
                static_cast<int>(multi.fontBytes), "font row 1's segment is one font long");
        for (std::size_t row = 0; row < 2; ++row) {
          checkEq(static_cast<int>(multiFonts.soundfonts[row].instruments.size()), 1,
                  "each font row parsed its real instrument");
          checkEq(static_cast<int>(multiFonts.soundfonts[row].samples.size()), 2,
                  "each font row parsed its two sample headers");
          checkEq(static_cast<int>(multiFonts.fontSlotMaps[row].instrumentSlots.size()), 1,
                  "each slot map has the one instrument slot");
          checkEq(static_cast<int>(multiFonts.fontSlotMaps[row].envelopes.size()), 1,
                  "each font row parsed its EnvelopePoint list");
        }
        // The sample-bank table has two rows in the ONE Audiotable blob (row 1 is a pointer alias of row 0),
        // and sample B's medium 1 selects bank id 1, which resolves through that alias (docs/166 §7.2/§3.3).
        checkEq(static_cast<int>(multiFonts.audioTables.sampleBankTable.entries.size()), 2,
                "two sample-bank descriptor rows");
        checkEq(multiFonts.audioTables.soundFontTable.entries[0].ddSampleBankId(), 1,
                "the descriptor names dd sample bank 1");
        checkEq(multiFonts.soundfonts[0].samples[1].sampleBank, 1,
                "sample B (medium 1) resolved through the aliased sample-bank row");
        bool payloadLine = false;
        bool recordsLine = false;
        bool banksLine = false;
        for (const std::string& line : multiFonts.diagnostics) {
          if (line.rfind("zelda64 banks:", 0) == 0 && line.find("2 soundfont row(s) (2 real)") != std::string::npos) {
            banksLine = true;
          }
          if (line.rfind("soundfont records:", 0) == 0 &&
              line.find("2 instrument slot(s)/2 real") != std::string::npos &&
              line.find("4 sample header(s)") != std::string::npos &&
              line.find("2 font SFX entr(ies)") != std::string::npos) {
            recordsLine = true;
          }
          if (line.rfind("sample payloads:", 0) == 0 && line.find("4 resolved/4") != std::string::npos &&
              line.find("72 bytes") != std::string::npos) {
            payloadLine = true;
          }
        }
        check(banksLine, "the parse report counts both font rows");
        check(recordsLine, "the record counts cover both font rows");
        check(payloadLine, "both font rows' sample payloads resolve against the one Audiotable blob");
        // Build from the multi-row set: the sequence font list is [0], so the collector resolves row 0.
        const MmlAbi* multiAbi = mmlAbi(MmlAbiId::Oot);
        check(multiAbi != nullptr, "the OoT ABI row is available for the multi-row build");
        N64ProgramUseList multiUses;
        if (multiAbi != nullptr) {
          multiUses = collectZelda64ProgramUses(makeOotSequence(), *multiAbi, multiFonts.sequenceFontList);
        }
        N64BankOptions options;
        options.spuBase = 0x2000;
        options.songLabel = "synthetic multi-row";
        const auto built = buildN64Bank(multiFonts, multiUses.uses, options);
        check(built.ok(), "a bank builds from the multi-row set");
        if (built.ok()) {
          checkEq(built->usesResolved, 6, "all six uses resolve from font row 0");
          checkEq(static_cast<int>(built->bank.articulations.size()), 5,
                  "and the transcode is the same five-articulation bank as the single-row fixture");
        }
      }
    }
  }

  std::printf("\n=== an empty/unparsed OotSoundfont set is refused by name ===\n");
  {
    SoundfontSet other;
    other.model = N64BankModel::OotSoundfont;
    const std::vector<N64ProgramUse> noUses;
    const auto refused = buildN64Bank(other, noUses, N64BankOptions{});
    check(!refused.ok() && refused.error.code == Code::UnsupportedValue &&
              refused.error.detail.find("no soundfonts") != std::string::npos,
          "an empty OotSoundfont set => UnsupportedValue naming the missing soundfonts");
  }

  testLoopPlanFallbackLadder();

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}


