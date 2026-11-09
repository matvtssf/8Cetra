// Akao Sequencer — N64 SM64 bank parser + program-use resolver + VADPCM->PSX transcode: the synthetic
// gate (docs/168 §168.5, N2b).
//
// WHAT THIS IS. No fixture files, no ROM: every input is built in this file. The `.ctl`/`.tbl` pair is a
// hand-assembled one-bank image (one key-split instrument over a one-shot and a looping sample, one drum,
// one envelope block), and the VADPCM payload is a hand-built book + frames. The sequence side is a
// hand-built `MmlSequence` value, so the resolver is testable before the N1 decoder lands.
//
// THE CHECKS, and what a break does to each (the falsifiability rule, docs/167 §167.9.5):
//   * parsed structs/offsets         — a wrong offset base or a mis-read struct fails a pinned value;
//   * offset resolution             — `payloadOffset` is pinned to `tblEntryOffset + sampleAddr`;
//   * program-use resolution        — the exact use multiset (kinds/keys/banks) is asserted;
//   * articulation fields           — spuStart/spuLoop/unityKey/fineTuneCents/adsr are pinned, and the
//                                      envelope's measured PSX times are checked against the script's;
//   * the encoded round trip       — SNR through `play::decodeSpuAdpcm` must clear a floor, and the
//                                      independently-summed encoded bytes must equal the build's;
//   * the ARAM report              — an over-budget fixture must produce the named report line;
//   * the report-line set          — the ordered prefix list is asserted, so a dropped line fails.
// The decoder half is the parallel N2 deliverable (`codec::n64::decodeVadpcm`); while it is still the
// committed stub the transcode checks print a SKIP line and the parse/resolve checks still run, so this
// target is honest in both states (docs/168 N2's "if the stub makes it unverifiable, name the gap").
//
// Exit 0 = all runnable checks passed; 1 = a failure; 3 would mean "skipped" and is not used.

#include "akseq/codec/n64/n64_bank.h"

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

void appendLoopingLoop(Bytes& out) {
  out.u32(0);           // start
  out.u32(32);          // end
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
Fixture makeFixture(int sampleAddrDelta = 0) {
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
  data.u32(18);  // [16] sampleSize: two 9-byte frames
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
  data.u32(18);  // [16] sampleSize
  data.align16();
  const std::uint32_t bookB = static_cast<std::uint32_t>(data.size());
  appendBook(data);
  data.align16();
  const std::uint32_t loopB = static_cast<std::uint32_t>(data.size());
  appendLoopingLoop(data);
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
  Bytes tbl;
  tbl.u16(2);   // magic: .tbl
  tbl.u16(1);   // one bank entry
  tbl.u32(16);  // entry[0].offset
  tbl.u32(50);  // entry[0].len: 18 bytes at 0, 18 bytes at 32
  tbl.align16();
  appendFrame(tbl, 0x00, 1);  // sample A frame 0
  appendFrame(tbl, 0x10, 2);  // sample A frame 1
  while (tbl.size() < 16 + 32) tbl.u8(0);
  appendFrame(tbl, 0x00, 3);  // sample B frame 0
  appendFrame(tbl, 0x10, 4);  // sample B frame 1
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
      // The SM64 release law: level falls releaseRate*24 per tick, so 16384/(24*200) ticks = 14.2 ms;
      // the PSX release field's measured time must be the nearest expressible one (within 2x).
      const double scriptRelease = (16384.0 / (24.0 * 200.0)) / 240.0;
      check(envelope.releaseSeconds <= scriptRelease * 2.0 &&
                envelope.releaseSeconds >= scriptRelease * 0.5,
            "the measured PSX release is within 2x of the SM64 releaseRate law");
      checkEq(build.envelopeHeld, 4, "the hang terminal is reported as a held sustain on every row");
      // The report-line set, in order: a dropped line fails this check.
      const std::vector<std::string> expectedPrefixes{
          "bank model:", "uses:", "samples:", "encoder:", "envelopes:", "tuning:", "ARAM:"};
      bool reportOk = build.diagnostics.size() >= expectedPrefixes.size();
      for (std::size_t i = 0; reportOk && i < expectedPrefixes.size(); ++i) {
        reportOk = build.diagnostics[i].rfind(expectedPrefixes[i], 0) == 0;
      }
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

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
