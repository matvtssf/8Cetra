#include "akseq/codec/ps2/square_ps2_export.h"

#include "akseq/codec/ps2/square_ps2_wd_law.h"

#include <zlib.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::ps2 {
namespace {

using akao::Category;
using akao::Event;
using akao::Sequence;
using akao::Track;
using play::AkaoArticulation;
using play::AkaoBank;

// The FF7 model's tempo law, inverted: period = BPM x 214.998204 (kFf7TempoDivisor).
constexpr double kTempoDivisor = 214.998204;
// The Square driver allocates score slots in 2 KB units (docs/123) and the corpus's BGM/WD
// sizes are 2 KB multiples — pad both to match.
constexpr std::size_t kFilePad = 2048;
// The measured driver maximum (docs/123 §123.6). Track storage beyond it is [U], so the
// writer refuses rather than producing a file whose playback is unknown.
constexpr int kMaxPsf2Tracks = 37;

void put32(std::vector<std::uint8_t>& b, std::size_t off, std::uint32_t v) {
  b[off + 0] = static_cast<std::uint8_t>(v & 0xFF);
  b[off + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
  b[off + 2] = static_cast<std::uint8_t>((v >> 16) & 0xFF);
  b[off + 3] = static_cast<std::uint8_t>((v >> 24) & 0xFF);
}

void put16(std::vector<std::uint8_t>& b, std::size_t off, std::uint16_t v) {
  b[off + 0] = static_cast<std::uint8_t>(v & 0xFF);
  b[off + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
}

std::vector<std::uint8_t> varlen(std::uint32_t n) {
  std::vector<std::uint8_t> out{static_cast<std::uint8_t>(n & 0x7F)};
  n >>= 7;
  while (n != 0) {
    out.push_back(static_cast<std::uint8_t>(0x80 | (n & 0x7F)));
    n >>= 7;
  }
  std::reverse(out.begin(), out.end());
  return out;
}

void padTo(std::vector<std::uint8_t>& b, std::size_t unit) {
  while (b.size() % unit != 0) b.push_back(0);
}

std::string hex2(std::uint8_t v) {
  char buf[3];
  std::snprintf(buf, sizeof(buf), "%02X", v);
  return buf;
}

// ---- BGM -----------------------------------------------------------------------------------------

struct TimedFragment {
  int tick = 0;
  int order = 0;  // within a tick: 0 = note-off, 1 = note-on, 2 = control, 3 = end
  std::vector<std::uint8_t> bytes;
};

void encodeTrackPayload(const Track& track, std::vector<std::uint8_t>& out, Psf2EncodeResult& result,
                        int trackIndex) {
  std::vector<TimedFragment> frags;
  int modelEndTick = -1;  // the model's 0xA0 End, or -1 when the track has none
  // Bend state (docs/123 §123.3 importer law inverted). The model carries the writer's total
  // offset as: accumulated 0xA4 whole semitones plus the 0xD8 residual, where the Player reads a
  // 0xD8 byte as lround(byte * 1.5) sixteenths (player.cpp's tuning cue). The driver's law is
  // a1 = (value * sensitivity) >> 5 and total16 = a1 / 16, so the exact inverse is
  // value = total16 * 512 / sensitivity; the sensitivity is chosen per track so the largest
  // offset the track needs still fits the 14-bit 0x5C value (corpus bends fit sens 16, a 24-
  // semitone slide would not).
  int bendSemis = 0;
  int bendResid16 = 0;
  int emittedBendTotal16 = 0;
  bool bendSensWritten = false;
  auto d8Sixteenths = [](std::uint8_t raw) {
    return static_cast<int>(
        std::lround(static_cast<double>(static_cast<std::int8_t>(raw)) * 1.5));
  };
  int maxAbsTotal16 = 0;
  {
    int semis = 0;
    int resid = 0;
    for (const Event& e : track.events) {
      if (e.opcode == 0xA4 && e.operandBytes >= 2 && e.raw[0] == 1) {
        semis += static_cast<int>(static_cast<std::int8_t>(e.raw[1]));
      } else if (e.opcode == 0xD8) {
        resid = d8Sixteenths(e.raw[0]);
      }
      maxAbsTotal16 = std::max(maxAbsTotal16, std::abs(semis * 16 + resid));
    }
  }
  const int exportBendSens = std::clamp(
      static_cast<int>(std::ceil(512.0 * static_cast<double>(maxAbsTotal16) / 8191.0)), 1, 127);

  auto pushControl = [&](int tick, std::initializer_list<std::uint8_t> bytes) {
    TimedFragment f;
    f.tick = tick;
    f.order = 2;
    f.bytes.assign(bytes);
    frags.push_back(std::move(f));
  };

  for (const Event& e : track.events) {
    if (e.category == Category::Note && e.key >= 0) {
      // ONE ON/OFF PAIR PER NOTE, FROM THE EVENT'S OWN DURATION — not "close the previous note
      // when the next one opens". FFX tracks are POLYPHONIC (the user, 2026-10-22: "some tracks
      // have multiple notes"): the oracle shows 14 voices ringing at once on 102 In Zanarkand, and
      // the corpus has 385 note-ons against 368 explicit note-offs — the remainder close at track
      // end. The old single openNoteTick slot truncated a chord's earlier note to the gap to its
      // successor (a 1-tick blip at the same onset), so every exported piano chord came back
      // mutilated. The BGM driver keys a voice per 0x11 and releases by the 0x1A's key, so
      // interleaved pairs are exactly what the format wants. No same-key overlap is possible:
      // the decoder closes a key before re-opening it.
      const int key = std::clamp(static_cast<int>(e.key), 0, 127);
      const int dur = std::max(static_cast<int>(e.duration), 1);
      TimedFragment on;
      on.tick = e.tick;
      on.order = 1;
      // The model's Note events carry key and duration; the level rides the track's 0xA22 volume
      // (the importer emits it per note), so a fixed mid velocity matches the corpus's shape.
      on.bytes = {0x11, static_cast<std::uint8_t>(key), 100};
      frags.push_back(std::move(on));
      TimedFragment off;
      off.tick = e.tick + dur;
      off.order = 0;  // off BEFORE on when a pair coincides (the Player's measured rule)
      off.bytes = {0x1A, static_cast<std::uint8_t>(key)};
      frags.push_back(std::move(off));
      ++result.notesWritten;
      continue;
    }
    switch (e.opcode) {
      case 0xA0: {  // End -> 0x00; deferred so it lands AFTER every note-off (an off whose
                    // duration runs past the End event must still be written before it, or the
                    // driver stops reading and the re-import truncates the note).
        modelEndTick = e.tick;
        break;
      }
      case 0xA1:
        pushControl(e.tick, {0x20, static_cast<std::uint8_t>(e.operand & 0xFF)});
        break;
      case 0xA3:
        pushControl(e.tick, {0x22, static_cast<std::uint8_t>(e.operand & 0x7F)});
        break;
      case 0xA8:
        pushControl(e.tick, {0x24, static_cast<std::uint8_t>(e.operand & 0x7F)});
        break;
      case 0xAA:
        pushControl(e.tick, {0x26, static_cast<std::uint8_t>(e.operand & 0x7F)});
        break;
      case 0xE8: {  // Tempo: period -> BPM
        const std::uint32_t period =
            static_cast<std::uint32_t>(e.raw[0]) | (static_cast<std::uint32_t>(e.raw[1]) << 8);
        const int bpm = std::clamp(
            static_cast<int>(std::lround(static_cast<double>(period) / kTempoDivisor)), 1, 255);
        pushControl(e.tick, {0x08, static_cast<std::uint8_t>(bpm)});
        ++result.tempoEvents;
        break;
      }
      case 0xFD: {  // Meter: operand = ticksPerBeat | (numer << 8)
        const int numer = std::clamp((e.operand >> 8) & 0xFF, 1, 255);
        const int tpb = std::clamp(e.operand & 0xFF, 1, 48);
        const int denom = std::clamp(48 / tpb, 1, 48);
        pushControl(e.tick, {0x0C, static_cast<std::uint8_t>(numer), static_cast<std::uint8_t>(denom)});
        break;
      }
      case 0xC8:
        pushControl(e.tick, {0x02});
        break;
      case 0xCA:
        pushControl(e.tick, {0x03});
        break;
      case 0xC2:
      case 0xC3: {
        // MEASURED P3 LAW (2026-10-24): 0x60/0x61 ARE the per-track wet send. The driver's mask
        // routine turns trk+0xe8 bits 0x3C00 into VMIXEL/VMIXER = 1 (0x60) and 0x61 clears them;
        // no event means DRY. So the model's 0xC2/0xC3 map back to 0x60/0x61 EXACTLY, at the same
        // tick - the round trip preserves the send sites (tests/ffx_effects.cpp asserts the count).
        pushControl(e.tick, {static_cast<std::uint8_t>(e.opcode == 0xC2 ? 0x60 : 0x61)});
        ++result.reverbSendEvents;
        break;
      }
      case codec::akao::kSustainPedalOpcode: {
        // THE SUSTAIN PEDAL (model 0xE0; FFX driver 0x3C, operand 1=down/0=up): the import keeps the
        // source's own note lengths and carries the pedal as this event, so the inverse is one byte
        // for one byte at the same tick. A song that had no pedal gets none back.
        pushControl(e.tick, {0x3C, static_cast<std::uint8_t>(e.operand != 0 ? 1 : 0)});
        break;
      }
      case 0xA4: {  // instant PitchSlide: raw[0]==1, raw[1]=signed semitone delta
        if (e.operandBytes < 2 || e.raw[0] != 1) {
          result.diagnostics.push_back(
              "square-ps2-out: a non-instant 0xA4 PitchSlide on track " + std::to_string(trackIndex) +
              " was written as an instant step");
        }
        bendSemis += std::clamp(static_cast<int>(static_cast<std::int8_t>(e.raw[1])), -127, 127);
        break;
      }
      case 0xD8:  // absolute sixteenth-grid residual: the Player reads lround(byte * 1.5)
        bendResid16 = d8Sixteenths(e.raw[0]);
        break;
      default:
        result.diagnostics.push_back(
            "square-ps2-out: dropped model opcode 0x" + hex2(e.opcode) + " (" +
            (e.mnemonic != nullptr ? e.mnemonic : "?") + ") on track " + std::to_string(trackIndex));
        break;
    }
    // Reconstruct the bend opcode whenever the (semis, residual) state moved.
    const int total16 = bendSemis * 16 + bendResid16;
    if (total16 != emittedBendTotal16) {
      if (!bendSensWritten) {
        pushControl(e.tick, {0x5D, static_cast<std::uint8_t>(static_cast<std::int8_t>(exportBendSens))});
        bendSensWritten = true;
      }
      // EXACT INVERSE of a1 = (value * sensitivity) >> 5 with total16 = a1 / 16:
      // value = total16 * 512 / sensitivity. (The old 0.001888 slope was a low fit to the
      // oracle rows: it made the re-imported pitch-slide count drift 750 vs 400.)
      const double valueD = static_cast<double>(total16) * 512.0 /
                           static_cast<double>(exportBendSens);
      const int value = std::clamp(static_cast<int>(std::lround(valueD)), -8192, 8191);
      const int u = value + 8192;
      pushControl(e.tick, {0x5C, static_cast<std::uint8_t>(u & 0x7F),
                           static_cast<std::uint8_t>((u >> 7) & 0xFF)});
      ++result.bendEvents;
      emittedBendTotal16 = total16;
    }
  }
  // THE END MARKER LANDS LAST: every note-off is explicit now (duration-based pairs), so the only
  // reason to defer the 0x00 is to keep it after an off whose (start + duration) runs past the
  // model's own End event — the driver stops reading at 0x00, and a later off would be lost.
  // A track with no model End still gets one, at the last fragment's tick.
  {
    TimedFragment end;
    end.tick = modelEndTick;
    for (const TimedFragment& f : frags) end.tick = std::max(end.tick, f.tick);
    end.order = 3;
    end.bytes = {0x00};
    frags.push_back(std::move(end));
  }

  std::stable_sort(frags.begin(), frags.end(), [](const TimedFragment& a, const TimedFragment& b) {
    if (a.tick != b.tick) return a.tick < b.tick;
    return a.order < b.order;
  });

  int prevTick = 0;
  for (const TimedFragment& f : frags) {
    const auto v = varlen(static_cast<std::uint32_t>(std::max(f.tick - prevTick, 0)));
    out.insert(out.end(), v.begin(), v.end());
    out.insert(out.end(), f.bytes.begin(), f.bytes.end());
    prevTick = f.tick;
  }
}

Result<std::vector<std::uint8_t>> encodeBgm(const Sequence& sequence, int number,
                                            Psf2EncodeResult& result) {
  if (sequence.tracks.size() > static_cast<std::size_t>(kMaxPsf2Tracks)) {
    return Result<std::vector<std::uint8_t>>{
        {}, Error{base::Code::UnsupportedValue,
                  "the Square PS2 writer refuses more than " + std::to_string(kMaxPsf2Tracks) +
                      " tracks (the measured driver maximum, docs/123 §123.6); this model has " +
                      std::to_string(sequence.tracks.size()),
                  0}};
  }
  std::vector<std::uint8_t> body;
  int emitted = 0;
  for (std::size_t t = 0; t < sequence.tracks.size(); ++t) {
    std::vector<std::uint8_t> payload;
    encodeTrackPayload(sequence.tracks[t], payload, result, static_cast<int>(t));
    body.push_back(static_cast<std::uint8_t>(payload.size() & 0xFF));
    body.push_back(static_cast<std::uint8_t>((payload.size() >> 8) & 0xFF));
    body.push_back(static_cast<std::uint8_t>((payload.size() >> 16) & 0xFF));
    body.push_back(static_cast<std::uint8_t>((payload.size() >> 24) & 0xFF));
    body.insert(body.end(), payload.begin(), payload.end());
    ++emitted;
  }
  result.tracksWritten = emitted;

  std::vector<std::uint8_t> file(0x20, 0);
  file[0] = 'B';
  file[1] = 'G';
  file[2] = 'M';
  file[3] = ' ';
  put16(file, 4, static_cast<std::uint16_t>(number));
  put16(file, 6, static_cast<std::uint16_t>(number));  // the association law: +4 == +6 == WD+2
  file[8] = static_cast<std::uint8_t>(emitted);
  file[9] = 0x05;  // the corpus constant at +9..+B (docs/123 §123.2)
  put16(file, 0x0E, 48);
  put32(file, 0x10, static_cast<std::uint32_t>(0x20 + body.size()));
  file.insert(file.end(), body.begin(), body.end());
  padTo(file, kFilePad);
  return Result<std::vector<std::uint8_t>>{std::move(file), Error{}};
}

// ---- WD ------------------------------------------------------------------------------------------

Result<std::vector<std::uint8_t>> encodeWd(const AkaoBank& bank, int number) {
  const std::size_t n = bank.articulations.size();
  if (n == 0 || n > 255) {
    return Result<std::vector<std::uint8_t>>{
        {}, Error{base::Code::UnsupportedValue,
                  "the Square PS2 writer needs 1..255 articulations; the bank has " + std::to_string(n),
                  0}};
  }
  const std::size_t regionsOff = 0x20 + n * 4;
  const std::size_t sectionOff = regionsOff + n * 0x20;
  const std::size_t sectionSize = bank.samples.size();
  if (sectionOff + sectionSize > 0x00FFFFFFu) {
    return Result<std::vector<std::uint8_t>>{
        {},
        Error{base::Code::UnsupportedValue,
              "the WD sample section would exceed the 24-bit sample offsets", 0}};
  }
  std::vector<std::uint8_t> wd(sectionOff + sectionSize, 0);
  wd[0] = 'W';
  wd[1] = 'D';
  put16(wd, 2, static_cast<std::uint16_t>(number));
  put32(wd, 4, static_cast<std::uint32_t>(sectionSize));
  put32(wd, 8, static_cast<std::uint32_t>(n));
  put32(wd, 0x0C, static_cast<std::uint32_t>(n));
  for (std::size_t i = 0; i < n; ++i) {
    const AkaoArticulation& art = bank.articulations[i];
    put32(wd, 0x20 + i * 4, static_cast<std::uint32_t>(regionsOff + i * 0x20));
    const std::size_t r = regionsOff + i * 0x20;
    wd[r + 0] = 0x00;  // mono
    wd[r + 1] = 0x03;  // first AND last: one full-range region per instrument — the inverse of
                       // the import's key-split flattening, so program N selects region N
    put16(wd, r + 2, 0);
    // EMPTY ROWS (spuStart == 0, see the guard above) write a silent region at the section's
    // start: an offset that would otherwise underflow the u32 math below.
    const std::uint32_t artOffset =
        art.spuStart == 0 ? 0u : static_cast<std::uint32_t>(art.spuStart - bank.spuDest);
    const std::uint32_t artLoop = (art.spuStart == 0 || art.spuLoop < art.spuStart)
                                      ? artOffset
                                      : static_cast<std::uint32_t>(art.spuLoop - bank.spuDest);
    put32(wd, r + 4, artOffset);  // section-relative sample offset
    put32(wd, r + 8, artLoop);
    put16(wd, r + 0x0C, packAdsR1(art.adsr));
    put16(wd, r + 0x0E, packAdsR2(art.adsr));
    wd[r + 0x12] = finetuneIndexFor(art.fineTuneCents);
    wd[r + 0x13] = unityByteFor(art.unityKey);
    wd[r + 0x14] = 127;
    wd[r + 0x15] = 127;
    wd[r + 0x16] = 127;  // attenuation: unity
    wd[r + 0x17] = 64;   // pan: centre (docs/123 §123.5)
  }
  std::copy(bank.samples.begin(), bank.samples.end(),
            wd.begin() + static_cast<std::ptrdiff_t>(sectionOff));
  padTo(wd, kFilePad);
  return Result<std::vector<std::uint8_t>>{std::move(wd), Error{}};
}

// ---- PSF2 filesystem + container ----------------------------------------------------------------

void putDirent(std::vector<std::uint8_t>& fs, std::size_t off, const std::string& name,
               std::uint32_t offs, std::uint32_t uncomp, std::uint32_t bsize) {
  for (std::size_t i = 0; i < 36; ++i) fs[off + i] = 0;
  std::memcpy(fs.data() + off, name.data(), std::min<std::size_t>(name.size(), 35));
  put32(fs, off + 36, offs);
  put32(fs, off + 40, uncomp);
  put32(fs, off + 44, bsize);
}

bool deflateBlock(const std::vector<std::uint8_t>& in, std::vector<std::uint8_t>& out) {
  uLongf bound = compressBound(static_cast<uLong>(in.size()));
  out.resize(bound);
  if (compress2(out.data(), &bound, in.data(), static_cast<uLong>(in.size()), 9) != Z_OK) return false;
  out.resize(bound);
  return true;
}

// The filesystem: root [music/, wave/, psf2.ini], music/data/, wave/ — one zlib block per
// file, ALL offsets root-relative (eng_psf2.cc's rule; the round-trip proof in docs/123).
Result<std::vector<std::uint8_t>> buildFs(const std::string& bgmName,
                                          const std::vector<std::uint8_t>& bgm,
                                          const std::string& wdName,
                                          const std::vector<std::uint8_t>& wd,
                                          const std::string& iniText) {
  struct Payload {
    std::string name;
    const std::vector<std::uint8_t>* data;
    std::vector<std::uint8_t> deflated;
  };
  std::vector<Payload> payloads = {
      {"music000.bgm", &bgm, {}},  // names replaced by the caller's via the fixed slots below
      {"wave0000.wd", &wd, {}},
      {"psf2.ini", nullptr, {}},
  };
  payloads[0].name = bgmName;
  payloads[1].name = wdName;
  const std::vector<std::uint8_t> ini(iniText.begin(), iniText.end());
  payloads[2].data = &ini;
  for (Payload& p : payloads) {
    if (!deflateBlock(*p.data, p.deflated)) {
      return Result<std::vector<std::uint8_t>>{
          {}, Error{base::Code::Io, "zlib failed for " + p.name, 0}};
    }
  }

  const std::size_t rootCount = 3;
  const std::size_t rootSz = 4 + 48 * rootCount;
  const std::size_t musicSz = 4 + 48 * 1;
  const std::size_t dataSz = 4 + 48 * 1;
  const std::size_t waveSz = 4 + 48 * 1;
  const std::size_t musicOff = rootSz;
  const std::size_t dataOff = musicOff + musicSz;
  const std::size_t waveOff = dataOff + dataSz;
  std::size_t cursor = waveOff + waveSz;

  // Payload placement: [bgm][wd][ini], each = u32 size + block.
  std::array<std::size_t, 3> fileOff{};
  for (int i = 0; i < 3; ++i) {
    fileOff[static_cast<std::size_t>(i)] = cursor;
    cursor += 4 + payloads[static_cast<std::size_t>(i)].deflated.size();
  }

  std::vector<std::uint8_t> fs(cursor, 0);
  put32(fs, 0, static_cast<std::uint32_t>(rootCount));
  putDirent(fs, 4, "music", static_cast<std::uint32_t>(musicOff), 0, 0);
  putDirent(fs, 4 + 48, "wave", static_cast<std::uint32_t>(waveOff), 0, 0);
  putDirent(fs, 4 + 96, "psf2.ini", static_cast<std::uint32_t>(fileOff[2]),
            static_cast<std::uint32_t>(ini.size()), static_cast<std::uint32_t>(ini.size()));
  put32(fs, musicOff, 1);
  putDirent(fs, musicOff + 4, "data", static_cast<std::uint32_t>(dataOff), 0, 0);
  put32(fs, dataOff, 1);
  putDirent(fs, dataOff + 4, payloads[0].name, static_cast<std::uint32_t>(fileOff[0]),
            static_cast<std::uint32_t>(bgm.size()), static_cast<std::uint32_t>(bgm.size()));
  put32(fs, waveOff, 1);
  putDirent(fs, waveOff + 4, payloads[1].name, static_cast<std::uint32_t>(fileOff[1]),
            static_cast<std::uint32_t>(wd.size()), static_cast<std::uint32_t>(wd.size()));
  for (int i = 0; i < 3; ++i) {
    const auto& p = payloads[static_cast<std::size_t>(i)];
    put32(fs, fileOff[static_cast<std::size_t>(i)], static_cast<std::uint32_t>(p.deflated.size()));
    std::copy(p.deflated.begin(), p.deflated.end(),
              fs.begin() + static_cast<std::ptrdiff_t>(fileOff[static_cast<std::size_t>(i)] + 4));
  }
  return Result<std::vector<std::uint8_t>>{std::move(fs), Error{}};
}

}  // namespace

Result<Psf2EncodeResult> encodePsf2Container(const Sequence& sequence, const AkaoBank& bank,
                                             const Psf2EncodeOptions& options) {
  Psf2EncodeResult result;
  if (sequence.tracks.empty()) {
    return Result<Psf2EncodeResult>{
        {}, Error{base::Code::UnsupportedValue, "the Square PS2 writer needs at least one track", 0}};
  }
  if (bank.samples.empty()) {
    return Result<Psf2EncodeResult>{
        {}, Error{base::Code::UnsupportedValue, "the Square PS2 writer needs a bank with samples", 0}};
  }
  for (const AkaoArticulation& art : bank.articulations) {
    // EMPTY ROWS ARE BANK VOCABULARY, NOT AN ERROR. `spuStart == 0` is the builders' null
    // convention (percussion/noise rows and unused program slots — the ARAM meter's own rule),
    // and the FF7 host bank carries them (99 rows, many null). The first refusal here turned
    // EVERY foreign-bank export to the FFX writer away (measured 2026-11-06: FF7 "101 The
    // Prelude" -> ffx was refused before a byte was written). Empty rows are written as silent
    // WD regions below; only a row that CLAIMS a sample outside the section is a real error.
    if (art.spuStart == 0) continue;
    if (art.spuStart < bank.spuDest || art.spuStart - bank.spuDest > bank.samples.size()) {
      char why[160];
      std::snprintf(why, sizeof why,
                    "an articulation's spuStart does not sit inside the bank's sample bytes "
                    "(the WD writer needs section-relative offsets): row %zu spuStart 0x%X, "
                    "spuDest 0x%X, samples %zu byte(s)",
                    &art - bank.articulations.data(), art.spuStart, bank.spuDest,
                    bank.samples.size());
      return Result<Psf2EncodeResult>{
          {}, Error{base::Code::UnsupportedValue, why, 0}};
    }
  }
  int number = options.musicNumber;
  if (number < 0) {
    number = static_cast<int>(sequence.id % 1000);
  }
  number = std::clamp(number, 0, 999);

  auto bgm = encodeBgm(sequence, number, result);
  if (!bgm.ok()) return Result<Psf2EncodeResult>{Psf2EncodeResult{}, bgm.error};
  auto wd = encodeWd(bank, number);
  if (!wd.ok()) return Result<Psf2EncodeResult>{Psf2EncodeResult{}, wd.error};

  char bgmName[32];
  char wdName[32];
  std::snprintf(bgmName, sizeof(bgmName), "music%03d.bgm", number);
  std::snprintf(wdName, sizeof(wdName), "wave%04d.wd", number);
  std::string ini = "myhost.irx\ncdvdnul.irx\nfakesif.irx\nlibsd.irx\nffxpatch.irx\nffx.irx ";
  char num[8];
  std::snprintf(num, sizeof(num), "%03d", number);
  ini += num;
  ini += "\n";

  auto fs = buildFs(bgmName, bgm.value, wdName, wd.value, ini);
  if (!fs.ok()) return Result<Psf2EncodeResult>{Psf2EncodeResult{}, fs.error};

  std::vector<std::uint8_t> file;
  const std::uint8_t header[16] = {'P', 'S', 'F', 0x02, 0, 0, 0, 0,
                                   0, 0, 0, 0, 0, 0, 0, 0};  // version 0x02 = PSF2 (psf_file.h)
  file.insert(file.end(), header, header + 16);
  put32(file, 4, static_cast<std::uint32_t>(fs.value.size()));
  file.insert(file.end(), fs.value.begin(), fs.value.end());
  // Tags: the same record separator the corpus uses (newline), `_lib` naming the user's own
  // driver bundle — the app never emits Sony/Square code (docs/122 §122.2.8).
  std::string tags = "[TAG]utf8=1\n_lib=ffx.psf2lib\ntitle=";
  tags += options.title.empty() ? std::string("exported song") : options.title;
  tags += "\n";
  file.insert(file.end(), tags.begin(), tags.end());

  result.file = std::move(file);
  result.diagnostics.push_back(
      "square-ps2-out: music" + std::string(num) + " (" + std::to_string(result.tracksWritten) +
      " tracks, " + std::to_string(result.notesWritten) + " notes, " +
      std::to_string(result.bendEvents) + " bends, " + std::to_string(result.tempoEvents) +
      " tempos, " + std::to_string(result.reverbSendEvents) +
      " reverb-send events); place it beside your ffx.psf2lib");
  return Result<Psf2EncodeResult>{std::move(result), Error{}};
}

}  // namespace akseq::codec::ps2
