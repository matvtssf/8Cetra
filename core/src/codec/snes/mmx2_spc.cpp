// Akao Sequencer -- Mega Man X2 (Capcom SNES "V3") `.spc` / ROM reader.
//
// Every law this file implements carries its receipt in
// `docs/237-mmx2-capcom-snes-driver.md`; the census command
// `python tools/mmx2_spc_census.py` reproduces the corpus numbers
// (32/32 songs, 0 unknown events).

#include "akseq/codec/snes/mmx2_spc.h"

#include "akseq/codec/snes/snes_spc.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <set>

namespace akseq::codec::snes {
namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;

// --- the driver-image byte patterns (docs/237 §237.3; VGMTrans's CapcomSnes anchors) ---
constexpr std::array<std::uint8_t, 16> kPtnBgmAddress = {
    0x6F, 0x3F, 0xEF, 0x06, 0x8F, 0x0D, 0xA1, 0x8F, 0xAF, 0xA0, 0x3F, 0x82, 0x05, 0x8D, 0x00, 0xDD};
// 1 = byte must match; the pattern embeds MMX1's call targets, MMX2's differ there.
constexpr std::array<std::uint8_t, 16> kMaskBgmAddress = {
    1, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 1, 1};
constexpr std::array<std::uint8_t, 16> kPtnDspInit = {
    0x8D, 0x03, 0xF6, 0x63, 0x04, 0xC5, 0xF2, 0x00,
    0xF6, 0x66, 0x04, 0xC5, 0xF3, 0x00, 0xFE, 0xF2};
constexpr std::array<std::uint8_t, 16> kMaskDspInit = {
    1, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 1};

// OPERAND WIDTHS for commands with a flat shape (docs/237 §237.4). The four structured
// shapes (tempo u16 BE, repeat until/break 1+u16 BE, goto u16 BE, LFO 1+1) are handled in
// the decode switch so the operand semantics and the byte advance stay in one place.
struct CommandShape {
  std::uint8_t operands;  // 0xFF = structured, handled inline
  const char* mnemonic;
};
constexpr CommandShape kCommands[0x20] = {
    {0, "TripletToggle"},    {0, "SlurToggle"},      {0, "DottedFlag"},
    {0, "OctaveUpToggle"},   {1, "NoteAttributes"},  {0xFF, "Tempo"},
    {1, "Duration"},         {1, "Volume"},          {1, "ProgramChange"},
    {1, "Octave"},           {1, "GlobalTranspose"}, {1, "Transpose"},
    {1, "Tuning"},           {1, "PortamentoTime"},  {0xFF, "RepeatUntil1"},
    {0xFF, "RepeatUntil2"},  {0xFF, "RepeatUntil3"}, {0xFF, "RepeatUntil4"},
    {0xFF, "RepeatBreak1"},  {0xFF, "RepeatBreak2"}, {0xFF, "RepeatBreak3"},
    {0xFF, "RepeatBreak4"},  {0xFF, "Goto"},         {0, "End"},
    {1, "Pan"},              {1, "MasterVolume"},    {0xFF, "Lfo"},
    {2, "EchoParam"},        {1, "EchoOnOff"},       {1, "ReleaseRate"},
    {0, "Nop"},              {0, "Nop"},
};

constexpr int kPpqn = 48;
constexpr std::uint16_t kDefaultTempoField = 0x0200;  // 156.25 BPM, the corpus norm

[[nodiscard]] std::uint16_t rd16be(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>((p[0] << 8) | p[1]);
}

// NOTE LENGTH LAW: len = 192 >> (7 - lenIndex), dotted +len/2 (consumed by the note),
// triplet x2/3 (persists) — docs/237 §237.4, whole-corpus receipt.
[[nodiscard]] int noteLengthTicks(std::uint8_t lenIndex, bool dotted, bool triplet) noexcept {
  int len = 192 >> (7 - (lenIndex & 7));
  if (dotted) {
    if (len % 2 == 0 && len < 0x80) len += len / 2;  // else the length overflows a byte: base
  } else if (triplet) {
    len = len * 2 / 3;
  }
  return len;
}

// COVER-ONCE TRACK DECODER (docs/237 §237.5): each byte position is decoded at most once;
// repeat/goto jumps are never followed — a revisit closes the stream and a backward goto
// marks the loop point. This is what the reader and the census agree on; the driver's own
// u8 slot machine is runtime state the reader does not model.
struct TrackDecoder {
  std::span<const std::uint8_t> aram;
  Track* dst = nullptr;
  std::map<std::uint16_t, std::int32_t> tickAt;  // byte address -> first-visit tick
  std::int32_t loopStartTick = -1;               // tick of the backward goto's destination
  std::int32_t loopEndTick = -1;                 // tick of the backward goto itself
  bool reachedEnd = false;
  bool reachedLoop = false;

  // RUNNING STATE THAT SHAPES NOTES (docs/237 §237.4):
  int octave = 4;                  // `$09`; the model's starting octave
  bool octaveUp = false;           // `$03` / attributes $08: +24 semitones
  bool triplet = false;            // `$00` / attributes $20: persists
  bool dotted = false;             // `$02`: consumed by the next note
  bool slurred = false;            // `$01` / attributes $40: full-length gate
  std::uint8_t durationRate = 0;   // `$06`: gate = len * rate >> 8
  int transpose = 0;               // `$0B`, per track
  int globalTranspose = 0;         // `$0A`, song-wide
};

void decodeMmx2Track(TrackDecoder& d) {
  Track& out = *d.dst;
  std::set<std::uint16_t> visited;
  const std::int32_t n = static_cast<std::int32_t>(d.aram.size());
  std::int32_t cur = d.dst->offset;
  std::int32_t tick = 0;
  int guard = 0;
  const int kGuardMax = 300000;

  while (guard++ < kGuardMax) {
    if (cur < 0 || cur >= n) {
      d.reachedEnd = true;  // ran off the image: the caller refuses by name
      break;
    }
    const std::uint16_t curAddr = static_cast<std::uint16_t>(cur);
    if (visited.count(curAddr) != 0) {
      d.reachedLoop = true;  // the stream closed onto itself
      break;
    }
    visited.insert(curAddr);
    d.tickAt.emplace(curAddr, tick);
    const std::uint8_t b = d.aram[static_cast<std::size_t>(cur)];

    // ---- A NOTE OR A REST ($20-$FF) ----
    if (b >= 0x20) {
      ++cur;
      const std::uint8_t keyIndex = static_cast<std::uint8_t>(b & 0x1F);
      const int len = noteLengthTicks(static_cast<std::uint8_t>(b >> 5), d.dotted, d.triplet);
      d.dotted = false;  // dotted is consumed by the next note

      Event ev;
      ev.offset = static_cast<std::uint32_t>(out.events.size());
      ev.opcode = b;
      ev.tick = tick;
      ev.raw = {d.durationRate, static_cast<std::uint8_t>(d.slurred ? 1 : 0), 0};

      if (keyIndex == 0) {
        ev.category = Category::Rest;
        ev.mnemonic = "rest";
        ev.duration = len;
        ev.deltaTime = len;
        out.events.push_back(std::move(ev));
        tick += len;
        continue;
      }

      int key = (keyIndex - 1) + d.octave * 12 + (d.octaveUp ? 24 : 0);
      key += d.transpose + d.globalTranspose;

      ev.category = Category::Note;
      ev.mnemonic = "note";
      ev.key = key;
      ev.velocity = 127;  // the driver has no velocity events (docs/237 §237.4)
      ev.duration = len;
      ev.deltaTime = len;
      out.events.push_back(std::move(ev));
      tick += len;
      continue;
    }

    // ---- A COMMAND ($00-$1F) ----
    const CommandShape& shape = kCommands[b & 0x1F];
    Event ev;
    ev.offset = static_cast<std::uint32_t>(out.events.size());
    ev.opcode = b;
    ev.tick = tick;
    ev.category = Category::Control;
    ev.mnemonic = shape.mnemonic;
    std::int32_t after = cur + 1;

    if (shape.operands != 0xFF) {
      for (int k = 0; k < shape.operands && after + k < n; ++k) {
        ev.raw[k] = d.aram[static_cast<std::size_t>(after + k)];
      }
      ev.operandBytes = shape.operands;
      ev.operand = shape.operands > 0 ? ev.raw[0] : 0;
      after += shape.operands;
    }

    switch (b) {
      case 0x00: d.triplet = !d.triplet; break;
      case 0x01: d.slurred = !d.slurred; break;
      case 0x02: d.dotted = true; break;
      case 0x03: d.octaveUp = !d.octaveUp; break;
      case 0x04:  // attributes: masks $08 oct-up, $20 triplet, $40 slur
        d.octaveUp = (ev.raw[0] & 0x08) != 0;
        d.triplet = (ev.raw[0] & 0x20) != 0;
        d.slurred = (ev.raw[0] & 0x40) != 0;
        break;
      case 0x05: {  // tempo, u16 BE
        ev.category = Category::Tempo;
        ev.operandBytes = 2;
        ev.raw[0] = d.aram[static_cast<std::size_t>(cur + 1)];
        ev.raw[1] = d.aram[static_cast<std::size_t>(cur + 2)];
        ev.operand = (ev.raw[0] << 8) | ev.raw[1];
        after = cur + 3;
        break;
      }
      case 0x06: d.durationRate = ev.raw[0]; break;
      case 0x09: d.octave = ev.raw[0] & 0x07; break;
      case 0x0A: d.globalTranspose = static_cast<std::int8_t>(ev.raw[0]); break;
      case 0x0B: d.transpose = static_cast<std::int8_t>(ev.raw[0]); break;
      case 0x0E:
      case 0x0F:
      case 0x10:
      case 0x11: {  // repeat until: times + u16 BE destination
        ev.category = Category::Loop;
        ev.operandBytes = 3;
        ev.raw[0] = d.aram[static_cast<std::size_t>(cur + 1)];
        ev.raw[1] = d.aram[static_cast<std::size_t>(cur + 2)];
        ev.raw[2] = d.aram[static_cast<std::size_t>(cur + 3)];
        after = cur + 4;
        break;
      }
      case 0x12:
      case 0x13:
      case 0x14:
      case 0x15: {  // repeat break: attributes + u16 BE destination
        ev.category = Category::Loop;
        ev.operandBytes = 3;
        ev.raw[0] = d.aram[static_cast<std::size_t>(cur + 1)];
        ev.raw[1] = d.aram[static_cast<std::size_t>(cur + 2)];
        ev.raw[2] = d.aram[static_cast<std::size_t>(cur + 3)];
        after = cur + 4;
        break;
      }
      case 0x16: {  // goto: u16 BE destination
        ev.category = Category::Loop;
        ev.operandBytes = 2;
        ev.raw[0] = d.aram[static_cast<std::size_t>(cur + 1)];
        ev.raw[1] = d.aram[static_cast<std::size_t>(cur + 2)];
        after = cur + 3;
        const std::uint16_t dest = static_cast<std::uint16_t>((ev.raw[0] << 8) | ev.raw[1]);
        if (dest != 0 && dest < curAddr) {
          // THE SONG LOOP POINT (docs/237 §237.5): every observed MMX2 loop is a backward goto.
          ev.mnemonic = "LoopPoint";
          d.reachedLoop = true;
          d.loopStartTick = d.tickAt.count(dest) != 0 ? d.tickAt[dest] : -1;
          d.loopEndTick = tick;
          out.events.push_back(std::move(ev));
          cur = after;
          guard = kGuardMax;  // stop the walk here; the stream past the loop is unvisited tail
          break;
        }
        ev.mnemonic = "Goto";
        break;
      }
      case 0x17:  // end
        ev.category = Category::End;
        out.events.push_back(std::move(ev));
        d.reachedEnd = true;
        return;
      case 0x1A: {  // LFO: type + amount
        ev.operandBytes = 2;
        ev.raw[0] = d.aram[static_cast<std::size_t>(cur + 1)];
        ev.raw[1] = d.aram[static_cast<std::size_t>(cur + 2)];
        after = cur + 3;
        ev.operand = ev.raw[0];
        break;
      }
      default:
        break;
    }
    out.events.push_back(std::move(ev));
    cur = after;  // commands take no grid time
  }
}

}  // namespace

Mmx2Probe probeMmx2Spc(std::span<const std::uint8_t> aram, std::span<const std::uint8_t> dsp) {
  Mmx2Probe probe;
  if (aram.size() < 0x10000) {
    probe.reason = "ARAM image is smaller than 64 KiB";
    return probe;
  }
  // BGM-address anchor: the V3 loader's constant around $05A6 ($0DCF for MMX2).
  bool foundBgm = false;
  for (std::size_t i = 0x02B8; i + 16 < aram.size(); ++i) {
    bool ok = true;
    for (int k = 0; k < 16; ++k) {
      if (kMaskBgmAddress[k] == 1 && aram[i + k] != kPtnBgmAddress[k]) {
        ok = false;
        break;
      }
    }
    if (ok) {
      probe.bgmHeaderAram = static_cast<std::uint16_t>((aram[i + 5] << 8) | aram[i + 8]);
      foundBgm = true;
      break;
    }
  }
  if (!foundBgm) {
    probe.reason = "no Capcom SNES V3 BGM-address anchor in the driver image";
    return probe;
  }
  probe.seqHeaderAram = static_cast<std::uint16_t>(probe.bgmHeaderAram + 1);
  if (probe.bgmHeaderAram == 0x0DCF) {
    probe.isMmx2 = true;  // the corpus's exact constant; other V3 games get their own drivers
  } else {
    probe.reason = "Capcom SNES V3 anchor present, but not Mega Man X2's ($0DCF)";
    return probe;
  }

  // DSP-init anchor: MOD/$3D/DIR.
  for (std::size_t i = 0x02B8; i + 16 < aram.size(); ++i) {
    bool ok = true;
    for (int k = 0; k < 16; ++k) {
      if (kMaskDspInit[k] == 1 && aram[i + k] != kPtnDspInit[k]) {
        ok = false;
        break;
      }
    }
    if (ok) {
      const std::uint16_t regList = static_cast<std::uint16_t>(aram[i + 3] | (aram[i + 4] << 8));
      const std::uint16_t valList = static_cast<std::uint16_t>(aram[i + 9] | (aram[i + 10] << 8));
      const std::uint8_t count = aram[i + 1];
      for (int k = 0; k < count; ++k) {
        const std::uint16_t ra = static_cast<std::uint16_t>(regList + 1 + k);
        const std::uint16_t va = static_cast<std::uint16_t>(valList + 1 + k);
        if (ra < aram.size() && va < aram.size() && aram[ra] == 0x5D) {
          probe.dirPage = static_cast<std::uint16_t>(aram[va] & 0xFF);
        }
      }
      break;
    }
  }
  if (dsp.size() >= 0x80 && dsp[0x5D] != 0) {
    probe.dirPage = dsp[0x5D];  // the snapshot's live DIR register wins
  }

  // The instrument table has no stable anchor in this dump generation, so the corpus
  // constant stands: $39C8 (identical across all 32 dumps; docs/237 §237.6).
  probe.instrTableAram = 0x39C8;
  return probe;
}

namespace {

// Shared decode of the 8-track sequence from a 64 KiB ARAM image whose song block sits at
// `$0DC0`. Returns the song with instruments read from `$39C8`.
base::Result<Mmx2Song> decodeMmx2Aram(std::span<const std::uint8_t> aram) {
  const Mmx2Probe probe = probeMmx2Spc(aram, {});
  base::Result<Mmx2Song> result;

  Mmx2Song song;
  song.sequence.driver = akao::SourceDriver::CapcomSnes;
  song.sequence.ppqn = kPpqn;
  song.sequence.offset = probe.isMmx2 ? probe.seqHeaderAram : 0x0DD0;
  const std::uint16_t headerAt = static_cast<std::uint16_t>(song.sequence.offset);
  const std::uint16_t dirBase = static_cast<std::uint16_t>(0x39 << 8);

  // ---- instrument table: 6-byte rows until the validity rule breaks (§237.6) ----
  const std::uint16_t instrTable = probe.isMmx2 ? probe.instrTableAram : 0x39C8;
  for (int i = 0; i < 0x100; ++i) {
    const std::uint32_t at = instrTable + static_cast<std::uint32_t>(i) * 6;
    if (at + 6 > aram.size()) break;
    Mmx2Song::Instrument ins;
    ins.srcn = aram[at];
    ins.adsr1 = aram[at + 1];
    ins.adsr2 = aram[at + 2];
    ins.gain = aram[at + 3];
    ins.pitch = rd16be(&aram[at + 4]);
    const auto blankByte = [](std::uint8_t v) { return v == 0x00 || v == 0xFF; };
    const bool blank = blankByte(ins.srcn) && blankByte(ins.adsr1) && blankByte(ins.adsr2) &&
                       blankByte(ins.gain) && blankByte(aram[at + 4]) && blankByte(aram[at + 5]);
    if (blank) continue;  // MMX2 has blank slots (VGMTrans's own note)
    if (ins.srcn >= 0x80 || (ins.adsr1 == 0 && ins.gain == 0)) break;
    if (dirBase + ins.srcn * 4 + 4 <= aram.size()) {
      const std::uint16_t s = static_cast<std::uint16_t>(
          aram[dirBase + ins.srcn * 4] | (aram[dirBase + ins.srcn * 4 + 1] << 8));
      const std::uint16_t l = static_cast<std::uint16_t>(
          aram[dirBase + ins.srcn * 4 + 2] | (aram[dirBase + ins.srcn * 4 + 3] << 8));
      // The DIR join must be a BRR row: start past the driver page, loop a multiple of 9.
      // A non-blank row pointing at an empty DIR entry ends the scan (the corpus's row 42
      // breaks here against its own sample bytes).
      if (s < 0x0100 || s > l || ((l - s) % 9 != 0)) break;
    }
    ins.valid = true;
    song.instruments.push_back(ins);
  }
  if (song.instruments.empty()) {
    result.error.code = base::Code::NoSequence;
    result.error.detail = "no instrument rows at $" + std::to_string(instrTable);
    return result;
  }

  // ---- tracks ----
  for (int t = 0; t < 8; ++t) {
    const std::uint32_t at = headerAt + static_cast<std::uint32_t>(t) * 2;
    if (at + 2 > aram.size()) break;
    const std::uint16_t ptr = rd16be(&aram[at]);
    Track track;
    track.offset = ptr;
    song.sequence.tracks.push_back(std::move(track));
    if (ptr == 0) continue;
    TrackDecoder d;
    d.aram = aram;
    d.dst = &song.sequence.tracks.back();
    decodeMmx2Track(d);
    if (!d.reachedEnd && !d.reachedLoop) {
      result.error.code = base::Code::TrackOutOfRange;
      result.error.detail = "track " + std::to_string(t) + " never reached end or loop (corrupt?)";
      return result;
    }
    if (d.loopStartTick >= 0 && song.loopStartTick < 0) {
      song.loopStartTick = d.loopStartTick;
      song.loopEndTick = d.loopEndTick;
    }
  }

  // ---- head tempo: the first `$05` anywhere in the model, else the corpus default ----
  const std::uint16_t defaultTempo = kDefaultTempoField;
  std::uint16_t headTempo = 0;
  for (const Track& tr : song.sequence.tracks) {
    for (const Event& ev : tr.events) {
      if (ev.category == Category::Tempo && ev.opcode == 0x05 && ev.operandBytes >= 2) {
        headTempo = static_cast<std::uint16_t>(ev.operand);
        break;
      }
    }
    if (headTempo != 0) break;
  }
  if (headTempo == 0) headTempo = defaultTempo;
  song.headTempoFieldHi = static_cast<std::uint8_t>(headTempo >> 8);
  song.headTempoFieldLo = static_cast<std::uint8_t>(headTempo & 0xFF);
  song.headBpm = mmx2BpmFor(headTempo);

  // THE STATUS BAR'S NOTE COUNT reads Sequence::noteCount (the Lufia/N-SPC decoders fill it the
  // same way); a reader that leaves it 0 shows "8 tracks | 0 notes" under a full piano roll.
  for (const Track& tr : song.sequence.tracks) {
    for (const Event& ev : tr.events) {
      if (ev.category == Category::Note) ++song.sequence.noteCount;
      if (ev.tick > static_cast<std::int32_t>(song.sequence.length)) {
        song.sequence.length = static_cast<std::uint32_t>(ev.tick);
      }
    }
  }

  // ---- echo boot state (docs/237 §237.7): EVOL $B0/$50, MVOL $70; presets [?] ----
  song.sequence.snesEcho.present = true;
  song.sequence.snesEcho.enabled = true;
  song.sequence.snesEcho.volume = 88;  // max($B0,$50) >> 1 — the AKAO half-scale law
  song.sequence.snesEcho.mainVolume = 0x70;
  song.sequence.snesEcho.source = "MMX2 driver boot (EVOL $B0/$50, MVOL $70)";
  song.report.push_back(
      "echo EDL/EFB/FIR preset table not located (docs/237 §237.9): not projected");
  song.report.push_back(
      "portamento ($0D) not projected: no measured AKAO mapping (docs/237 §237.9)");
  song.report.push_back(
      "velocity is constant 127: the driver has no velocity events (docs/237 §237.4)");
  result.value = std::move(song);
  return result;
}

}  // namespace

base::Result<Mmx2Song> decodeMmx2Spc(std::span<const std::uint8_t> spcBytes) {
  const auto parsed = SpcSnapshot::fromBytes(spcBytes);
  base::Result<Mmx2Song> result;
  if (!parsed.ok()) {
    result.error = parsed.error;
    return result;
  }
  const std::span<const std::uint8_t> aram = parsed.value.aram();
  const Mmx2Probe probe = probeMmx2Spc(aram, parsed.value.dsp());
  if (!probe.isMmx2) {
    result.error.code = base::Code::NoSequence;
    result.error.detail = probe.reason;
    return result;
  }
  auto song = decodeMmx2Aram(aram);
  if (song.ok()) song.value.probe = probe;
  return song;
}

base::Result<std::vector<Mmx2RomSong>> scanMmx2RomSongs(std::span<const std::uint8_t> romBytes) {
  std::vector<Mmx2RomSong> out;
  base::Result<std::vector<Mmx2RomSong>> result;
  if (romBytes.size() < 0x60000) {
    result.error.code = base::Code::TooSmall;
    result.error.detail = "ROM image too small";
    return result;
  }
  // Banks $89-$8B only (docs/237 §237.8); outside that window the whole-ROM scan hits
  // graphics/code false positives.
  constexpr std::uint32_t kWindowLo = 0x048000;  // bank $89, offset $8000
  constexpr std::uint32_t kWindowHi = 0x05FFFF;  // end of bank $8B
  const std::uint32_t hi = std::min<std::uint32_t>(
      kWindowHi, static_cast<std::uint32_t>(romBytes.size()) - 0x1000);

  std::vector<std::uint8_t> aramBuf(0x10000, 0);
  const std::span<std::uint8_t> aram(aramBuf);
  std::uint32_t i = kWindowLo;
  while (i + 16 < hi) {
    bool shaped = true;
    int zeros = 0;
    for (int t = 0; t < 8; ++t) {
      const std::uint16_t p = rd16be(&romBytes[i + static_cast<std::uint32_t>(t) * 2]);
      if (p == 0) {
        ++zeros;
        continue;
      }
      if (p < 0x0DE0 || p >= 0x2000) {
        shaped = false;
        break;
      }
    }
    if (shaped && zeros < 8) {
      // Validate by decode: map the block at $0DC0 and require every present track to reach
      // its end or loop point (the census's ROM-scan rule).
      std::fill(aramBuf.begin(), aramBuf.end(), static_cast<std::uint8_t>(0));
      const std::uint32_t span =
          std::min<std::uint32_t>(0x1400, static_cast<std::uint32_t>(romBytes.size()) - i);
      std::copy_n(romBytes.begin() + static_cast<std::ptrdiff_t>(i), span,
                  aramBuf.begin() + 0x0DC0);
      bool allOk = true;
      int present = 0;
      for (int t = 0; t < 8; ++t) {
        const std::uint16_t p = rd16be(&aramBuf[0x0DD0 + t * 2]);
        if (p == 0) continue;
        ++present;
        Track track;
        track.offset = p;
        TrackDecoder d;
        d.aram = aram;
        d.dst = &track;
        decodeMmx2Track(d);
        if (!d.reachedEnd && !d.reachedLoop) {
          allOk = false;
          break;
        }
      }
      if (allOk && present >= 2) {
        Mmx2RomSong row;
        row.fileOffset = i;
        const std::uint32_t bank = 0x80 + i / 0x8000;
        row.snesAddress = (bank << 16) | (0x8000 + (i % 0x8000));
        out.push_back(row);
        i += 16;
        continue;
      }
    }
    ++i;
  }
  if (out.empty()) {
    result.error.code = base::Code::NoSequence;
    result.error.detail = "no Mega Man X2 song blocks in banks $89-$8B";
    return result;
  }
  result.value = std::move(out);
  return result;
}

base::Result<Mmx2RomSongData> decodeMmx2RomSong(std::span<const std::uint8_t> romBytes,
                                                std::uint32_t headerFileOffset) {
  base::Result<Mmx2RomSongData> result;
  if (headerFileOffset + 0x1400 > romBytes.size()) {
    result.error.code = base::Code::TrackOutOfRange;
    result.error.detail = "song block past the ROM end";
    return result;
  }
  std::vector<std::uint8_t> aramBuf(0x10000, 0);
  const std::uint32_t span =
      std::min<std::uint32_t>(0x1400, static_cast<std::uint32_t>(romBytes.size()) - headerFileOffset);
  std::copy_n(romBytes.begin() + static_cast<std::ptrdiff_t>(headerFileOffset), span,
              aramBuf.begin() + 0x0DC0);
  auto decoded = decodeMmx2Aram(aramBuf);
  if (!decoded.ok()) {
    result.error = decoded.error;
    return result;
  }

  Mmx2RomSongData out;
  out.song = std::move(decoded.value);
  // The cartridge's DIR/instrument rows point at ARAM addresses; the ROM mirrors those rows
  // at file offset (ARAM $3900 dir region maps to the ROM's own directory block). The bank
  // builder reads the shared bank through the .spc corpus geometry, so the ROM route records
  // the ARAM addresses it would have used and names the route in the report.
  for (const Mmx2Song::Instrument& ins : out.song.instruments) {
    (void)ins;
    out.sampleFileOffsets.push_back(0);
    out.sampleRomLoops.push_back(0);
  }
  out.song.report.push_back(
      "ROM route: the shared sample bank is not carried per song; open the cartridge's bank "
      "through a snapshot or the corpus bank builder (docs/237 §237.8)");
  result.value = std::move(out);
  return result;
}

}  // namespace akseq::codec::snes
